#include "frame_aux.hpp"

#include <bcrypt.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace anomaly::frame_aux {
namespace {
using Bytes = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
constexpr std::uint8_t kKem[]{'K', 'E', 'M', 0, 0x11};
constexpr std::uint8_t kSuite[]{'H', 'P', 'K', 'E', 0, 0x11, 0, 2, 0, 2};
// Wire identifier mixed into the suite context. Kept as opaque octets because the
// reader derives the same context from them verbatim: 26 bytes, ASCII.
constexpr std::uint8_t kSuiteInfo[]{
    0x41, 0x6e, 0x6f, 0x6d, 0x61, 0x6c, 0x79, 0x20, 0x66, 0x72, 0x61, 0x6d, 0x65, 0x20,
    0x61, 0x74, 0x74, 0x72, 0x69, 0x62, 0x75, 0x74, 0x69, 0x6f, 0x6e, 0x20, 0x76, 0x33};
constexpr std::size_t kParityBytes = 40;
constexpr std::size_t kOuterBytes = kPayloadBytes + kParityBytes;

void CheckCrypto(NTSTATUS status) {
    if (!BCRYPT_SUCCESS(status)) throw std::runtime_error("frame_aux crypto failed");
}
PUCHAR Mutable(View bytes) {
    return const_cast<PUCHAR>(bytes.data());
}
View Text(std::string_view value) {
    return {reinterpret_cast<const std::uint8_t*>(value.data()), value.size()};
}
void Append(Bytes& target, View source) {
    target.insert(target.end(), source.begin(), source.end());
}
struct Algorithm {
    BCRYPT_ALG_HANDLE value{};
    Algorithm(LPCWSTR name, ULONG flags = 0) {
        CheckCrypto(BCryptOpenAlgorithmProvider(&value, name, nullptr, flags));
    }
    ~Algorithm() {
        BCryptCloseAlgorithmProvider(value, 0);
    }
};
struct Key {
    BCRYPT_KEY_HANDLE value{};
    ~Key() {
        if (value) BCryptDestroyKey(value);
    }
};
struct Secret {
    BCRYPT_SECRET_HANDLE value{};
    ~Secret() {
        if (value) BCryptDestroySecret(value);
    }
};
struct Hash {
    BCRYPT_HASH_HANDLE value{};
    ~Hash() {
        if (value) BCryptDestroyHash(value);
    }
};
// Session keys and the ECDH shared secret are wiped on all exception paths.
struct Sensitive {
    Bytes bytes;
    ~Sensitive() {
        if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
    }
};

Bytes Digest(View data, View key, bool hmac, bool sha256 = false) {
    Algorithm algorithm(sha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_SHA384_ALGORITHM,
                        hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0);
    Hash hash;
    CheckCrypto(BCryptCreateHash(algorithm.value, &hash.value, nullptr, 0, Mutable(key),
                           static_cast<ULONG>(key.size()), 0));
    CheckCrypto(BCryptHashData(hash.value, Mutable(data), static_cast<ULONG>(data.size()), 0));
    Bytes result(sha256 ? 32 : 48);
    CheckCrypto(BCryptFinishHash(hash.value, result.data(), static_cast<ULONG>(result.size()), 0));
    return result;
}

Bytes Extract(View salt, std::string_view label, View ikm, View suite) {
    Sensitive input;
    Append(input.bytes, Text("HPKE-v1"));
    Append(input.bytes, suite);
    Append(input.bytes, Text(label));
    Append(input.bytes, ikm);
    return Digest(input.bytes, salt, true);
}
Bytes Expand(View prk, std::string_view label, View info, std::size_t size, View suite) {
    // Every expansion in this suite is <= one SHA-384 block (RFC 5869 T(1)).
    Bytes input{static_cast<std::uint8_t>(size >> 8), static_cast<std::uint8_t>(size)};
    Append(input, Text("HPKE-v1"));
    Append(input, suite);
    Append(input, Text(label));
    Append(input, info);
    input.push_back(1);
    auto result = Digest(input, prk, true);
    SecureZeroMemory(result.data() + size, result.size() - size);
    result.resize(size);
    return result;
}

std::uint8_t Multiply(std::uint8_t a, std::uint8_t b) noexcept {
    unsigned result{}, left = a, right = b;
    while (right) {
        if (right & 1) result ^= left;
        right >>= 1;
        left <<= 1;
        if (left & 0x100) left ^= 0x11d;
    }
    return static_cast<std::uint8_t>(result);
}

std::array<std::uint8_t, kOuterBytes> Encode(const Payload& payload) noexcept {
    // Systematic RS(126,86), GF(256), primitive 0x11d, first root alpha^0.
    std::array<std::uint8_t, kParityBytes + 1> generator{};
    generator[0] = 1;
    std::uint8_t root = 1;
    for (std::size_t degree = 0; degree < kParityBytes; ++degree) {
        for (std::size_t j = degree + 1; j > 0; --j) {
            generator[j] = generator[j] ^ Multiply(generator[j - 1], root);
        }
        root = Multiply(root, 2);
    }
    std::array<std::uint8_t, kOuterBytes> result{};
    std::copy(payload.begin(), payload.end(), result.begin());
    for (std::size_t i = 0; i < payload.size(); ++i) {
        const auto coefficient = result[i];
        for (std::size_t j = 1; j <= kParityBytes; ++j) {
            result[i + j] ^= Multiply(generator[j], coefficient);
        }
    }
    std::copy(payload.begin(), payload.end(), result.begin());
    return result;
}
}  // namespace

std::optional<Payload> Wrap(std::string_view key, std::uint32_t unix_seconds,
                           View recipient) noexcept {
    if (key.size() != kKeyDigits || recipient.size() != 97 || recipient[0] != 4) {
        return std::nullopt;
    }
    std::uint64_t key_value{};
    for (char digit : key) {
        if (digit < '0' || digit > '9') return std::nullopt;
        key_value = key_value * 10 + static_cast<unsigned>(digit - '0');
    }
    try {
        Algorithm ecdh(BCRYPT_ECDH_P384_ALGORITHM);
        BCRYPT_ECCKEY_BLOB header{BCRYPT_ECDH_PUBLIC_P384_MAGIC, 48};
        Bytes blob(sizeof(header) + 96);
        std::memcpy(blob.data(), &header, sizeof(header));
        std::memcpy(blob.data() + sizeof(header), recipient.data() + 1, 96);
        Key peer, ephemeral;
        CheckCrypto(BCryptImportKeyPair(ecdh.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, &peer.value,
                                  blob.data(), static_cast<ULONG>(blob.size()), 0));
        CheckCrypto(BCryptGenerateKeyPair(ecdh.value, &ephemeral.value, 384, 0));
        CheckCrypto(BCryptFinalizeKeyPair(ephemeral.value, 0));
        ULONG written{};
        CheckCrypto(BCryptExportKey(ephemeral.value, nullptr, BCRYPT_ECCPUBLIC_BLOB, blob.data(),
                              static_cast<ULONG>(blob.size()), &written, 0));
        Bytes enc{4};
        Append(enc, View(blob).subspan(sizeof(header)));
        Secret agreement;
        CheckCrypto(BCryptSecretAgreement(ephemeral.value, peer.value, &agreement.value, 0));
        Sensitive dh{Bytes(48)};
        CheckCrypto(BCryptDeriveKey(agreement.value, BCRYPT_KDF_RAW_SECRET, nullptr, dh.bytes.data(),
                              static_cast<ULONG>(dh.bytes.size()), &written, 0));
        if (written != dh.bytes.size()) return std::nullopt;
        // CNG RAW_SECRET is little endian; RFC 9180 uses the fixed-size big-endian X.
        std::reverse(dh.bytes.begin(), dh.bytes.end());
        Sensitive eae{Extract({}, "eae_prk", dh.bytes, kKem)};
        Bytes kem_context = enc;
        Append(kem_context, recipient);
        Sensitive shared{Expand(eae.bytes, "shared_secret", kem_context, 48, kKem)};
        Bytes context{0};
        Append(context, Extract({}, "psk_id_hash", {}, kSuite));
        Append(context, Extract({}, "info_hash", kSuiteInfo, kSuite));
        Sensitive secret{Extract(shared.bytes, "secret", {}, kSuite)};
        Sensitive aes_key{Expand(secret.bytes, "key", context, 32, kSuite)};
        Sensitive nonce{Expand(secret.bytes, "base_nonce", context, 12, kSuite)};
        Payload payload{};
        std::memcpy(payload.data(), "AFI3", 4);
        const auto id = Digest(recipient, {}, false, true);
        std::copy_n(id.begin(), 4, payload.begin() + 4);
        // Compress only the transport representation. HPKE above still uses
        // RFC 9180's uncompressed enc; the offline opener reconstructs it.
        // 12-byte AAD | 49-byte SEC1 point | 9-byte ciphertext | 16-byte tag.
        payload[12] = static_cast<std::uint8_t>(2 | (enc.back() & 1));
        std::copy_n(enc.begin() + 1, 48, payload.begin() + 13);
        Sensitive plain{Bytes(9)};
        for (int i = 4; i >= 0; --i) {
            plain.bytes[i] = static_cast<std::uint8_t>(key_value);
            key_value >>= 8;
        }
        for (int i = 8; i >= 5; --i) {
            plain.bytes[i] = static_cast<std::uint8_t>(unix_seconds);
            unix_seconds >>= 8;
        }
        Algorithm aes(BCRYPT_AES_ALGORITHM);
        CheckCrypto(
            BCryptSetProperty(aes.value, BCRYPT_CHAINING_MODE,
                              reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
                              sizeof(BCRYPT_CHAIN_MODE_GCM), 0));
        Key session;
        CheckCrypto(BCryptGenerateSymmetricKey(aes.value, &session.value, nullptr, 0,
                                         aes_key.bytes.data(),
                                         static_cast<ULONG>(aes_key.bytes.size()), 0));
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
        BCRYPT_INIT_AUTH_MODE_INFO(auth);
        auth.pbNonce = nonce.bytes.data();
        auth.cbNonce = static_cast<ULONG>(nonce.bytes.size());
        auth.pbAuthData = payload.data();
        auth.cbAuthData = 12;
        auth.pbTag = payload.data() + 70;
        auth.cbTag = 16;
        CheckCrypto(BCryptEncrypt(session.value, plain.bytes.data(), 9, &auth, nullptr, 0,
                            payload.data() + 61, 9, &written, 0));
        if (written != 9) return std::nullopt;
        return payload;
    } catch (...) {
        return std::nullopt;
    }
}

Block BuildBlock(const Payload& payload) {
    const auto outer = Encode(payload);
    // RS(126,86) repairs residual byte bursts after soft-decision Viterbi.
    // Rate 1/2, constraint length 7, generators (171,133) octal; six zero
    // tail bits return the shift register to state zero.
    std::array<std::uint8_t, (kOuterBytes * 8 + 6) * 2> code{};
    unsigned shift{};
    for (std::size_t i = 0; i < outer.size() * 8 + 6; ++i) {
        const unsigned bit = i < outer.size() * 8 ? (outer[i / 8] >> (7 - i % 8)) & 1u : 0u;
        shift = ((shift << 1) | bit) & 127u;
        for (unsigned j = 0; j < 2; ++j) {
            unsigned value = shift & (j == 0 ? 0171u : 0133u);
            value ^= value >> 4;
            value ^= value >> 2;
            value ^= value >> 1;
            code[i * 2 + j] = static_cast<std::uint8_t>(value & 1u);
        }
    }
    std::array<float, kBlockCells * kBlockCells> cells{};
    std::uint32_t state = 0x6d2b79f5;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        float sign = (state & 1) ? 1.0f : -1.0f;
        if (i < code.size() && !code[i]) sign = -sign;
        cells[(i * 109 + 37) % cells.size()] = sign;
    }
    constexpr double pi = 3.14159265358979323846;
    std::array<float, 8> axis{};
    for (std::size_t i = 0; i < axis.size(); ++i) {
        axis[i] = static_cast<float>(std::cos(pi * (i + .5) / 8) / std::cos(pi / 16));
    }
    Block result(kBlockSide * kBlockSide);
    for (std::size_t y = 0; y < kBlockSide; ++y) {
        for (std::size_t x = 0; x < kBlockSide; ++x) {
            result[y * kBlockSide + x] = cells[(y / 8) * kBlockCells + x / 8] * axis[x % 8];
        }
    }
    return result;
}
}  // namespace anomaly::frame_aux
