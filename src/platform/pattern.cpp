#include "pattern.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <intrin.h>
#include <immintrin.h>
#include <stdexcept>
#include <string>

namespace ue5mem {
namespace {

// Cached runtime AVX2 probe (plain atomic, TLS-free for manual-mapped Core).
std::atomic<int> g_avx2_support{-1};

bool HasAvx2() noexcept {
    int cached = g_avx2_support.load(std::memory_order_relaxed);
    if (cached >= 0) {
        return cached != 0;
    }
    int regs[4]{};
    __cpuid(regs, 0);
    bool supported = false;
    if (regs[0] >= 7) {
        __cpuid(regs, 1);
        const bool osxsave = (regs[2] & (1 << 27)) != 0;
        const bool avx = (regs[2] & (1 << 28)) != 0;
        if (osxsave && avx) {
            const unsigned long long xcr0 = _xgetbv(0);
            if ((xcr0 & 0x6ULL) == 0x6ULL) {
                __cpuidex(regs, 7, 0);
                supported = (regs[1] & (1 << 5)) != 0;
            }
        }
    }
    g_avx2_support.store(supported ? 1 : 0, std::memory_order_relaxed);
    return supported;
}

unsigned CountTrailingZeros32(std::uint32_t mask) noexcept {
    unsigned long index = 0;
    _BitScanForward(&index, mask);
    return static_cast<unsigned>(index);
}

// Heuristic x86-64 byte frequency penalty to choose rarer SIMD anchor bytes.
std::uint8_t ByteCommonness(std::uint8_t value) noexcept {
    switch (value) {
        case 0x00: case 0xCC: case 0xFF: return 10;
        case 0x48: case 0x89: case 0x8B: case 0x24: case 0x90: return 8;
        case 0x4C: case 0xE8: case 0x0F: case 0x83: case 0x85: case 0x01: case 0x08: return 6;
        case 0x40: case 0x41: case 0x44: case 0x74: case 0x75: case 0xC3: case 0x33: return 4;
        default: return 1;
    }
}

bool MatchesPatternAt(
    const std::uint8_t* haystack,
    const PatternByte* expected,
    std::size_t pattern_size) noexcept {
    for (std::size_t index = 0; index < pattern_size; ++index) {
        if ((haystack[index] & expected[index].mask) != expected[index].value) {
            return false;
        }
    }
    return true;
}

__declspec(noinline) void FindAllTwoAnchorAvx2(
    const std::uint8_t* data,
    std::size_t data_size,
    const PatternByte* expected,
    std::size_t pattern_size,
    std::size_t pos_a,
    std::uint8_t val_a,
    std::size_t pos_b,
    std::uint8_t val_b,
    std::size_t limit,
    std::vector<std::size_t>& matches) {
    const std::size_t max_offset = data_size - pattern_size;
    const std::size_t max_anchor = (std::max)(pos_a, pos_b);
    const std::size_t simd_limit = (data_size >= 32 + max_anchor)
        ? (std::min)(max_offset + 1, data_size - max_anchor - 31)
        : 0;
    const __m256i va = _mm256_set1_epi8(static_cast<char>(val_a));
    const __m256i vb = _mm256_set1_epi8(static_cast<char>(val_b));
    std::size_t offset = 0;
    for (; offset < simd_limit; offset += 32) {
        const __m256i ca = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + offset + pos_a));
        const __m256i cb = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + offset + pos_b));
        const __m256i eq = _mm256_and_si256(_mm256_cmpeq_epi8(ca, va), _mm256_cmpeq_epi8(cb, vb));
        std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(eq));
        while (mask != 0) {
            const unsigned bit = CountTrailingZeros32(mask);
            mask &= mask - 1;
            const std::size_t candidate = offset + bit;
            if (candidate <= max_offset && MatchesPatternAt(data + candidate, expected, pattern_size)) {
                matches.push_back(candidate);
                if (matches.size() == limit) return;
            }
        }
    }
    for (; offset <= max_offset; ++offset) {
        if (data[offset + pos_a] == val_a && data[offset + pos_b] == val_b &&
            MatchesPatternAt(data + offset, expected, pattern_size)) {
            matches.push_back(offset);
            if (matches.size() == limit) return;
        }
    }
}

void FindAllTwoAnchorSse2(
    const std::uint8_t* data,
    std::size_t data_size,
    const PatternByte* expected,
    std::size_t pattern_size,
    std::size_t pos_a,
    std::uint8_t val_a,
    std::size_t pos_b,
    std::uint8_t val_b,
    std::size_t limit,
    std::vector<std::size_t>& matches) {
    const std::size_t max_offset = data_size - pattern_size;
    const std::size_t max_anchor = (std::max)(pos_a, pos_b);
    const std::size_t simd_limit = (data_size >= 16 + max_anchor)
        ? (std::min)(max_offset + 1, data_size - max_anchor - 15)
        : 0;
    const __m128i va = _mm_set1_epi8(static_cast<char>(val_a));
    const __m128i vb = _mm_set1_epi8(static_cast<char>(val_b));
    std::size_t offset = 0;
    for (; offset < simd_limit; offset += 16) {
        const __m128i ca = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + offset + pos_a));
        const __m128i cb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data + offset + pos_b));
        const __m128i eq = _mm_and_si128(_mm_cmpeq_epi8(ca, va), _mm_cmpeq_epi8(cb, vb));
        std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(eq));
        while (mask != 0) {
            const unsigned bit = CountTrailingZeros32(mask);
            mask &= mask - 1;
            const std::size_t candidate = offset + bit;
            if (candidate <= max_offset && MatchesPatternAt(data + candidate, expected, pattern_size)) {
                matches.push_back(candidate);
                if (matches.size() == limit) return;
            }
        }
    }
    for (; offset <= max_offset; ++offset) {
        if (data[offset + pos_a] == val_a && data[offset + pos_b] == val_b &&
            MatchesPatternAt(data + offset, expected, pattern_size)) {
            matches.push_back(offset);
            if (matches.size() == limit) return;
        }
    }
}

struct BatchEntry {
    std::size_t pattern{};
    std::size_t anchor_offset{};
    int next{-1};
};

struct BatchTables {
    std::array<std::uint64_t, 1024> bigram_bitset{};
    std::vector<int> heads;
    std::vector<BatchEntry> entries;
    std::array<std::uint8_t, 16> lo0{};
    std::array<std::uint8_t, 16> hi0{};
    std::array<std::uint8_t, 16> lo1{};
    std::array<std::uint8_t, 16> hi1{};
};

void VerifyBatchPosition(
    const std::uint8_t* data,
    std::size_t data_size,
    std::size_t pos,
    const BatchTables& tables,
    std::span<const Pattern> patterns,
    std::size_t limit,
    std::vector<std::vector<std::size_t>>& results,
    std::size_t& remaining_active) {
    const auto key = static_cast<std::uint16_t>(data[pos] | (data[pos + 1] << 8));
    if ((tables.bigram_bitset[key >> 6] & (1ULL << (key & 63))) == 0) {
        return;
    }
    for (int entry = tables.heads[key]; entry >= 0; entry = tables.entries[entry].next) {
        const auto& selected = tables.entries[entry];
        auto& matches = results[selected.pattern];
        if (matches.size() == limit || pos < selected.anchor_offset) continue;
        const auto& pattern = patterns[selected.pattern];
        const std::size_t offset = pos - selected.anchor_offset;
        if (offset > data_size - pattern.Size()) continue;
        if (MatchesPatternAt(data + offset, pattern.Bytes().data(), pattern.Size())) {
            matches.push_back(offset);
            if (matches.size() == limit) {
                --remaining_active;
            }
        }
    }
}

__declspec(noinline) void FindAllBatchTeddyAvx2(
    const std::uint8_t* data,
    std::size_t data_size,
    const BatchTables& tables,
    std::span<const Pattern> patterns,
    std::size_t limit,
    std::vector<std::vector<std::size_t>>& results,
    std::size_t& remaining_active) {
    const __m256i lo0 = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(tables.lo0.data())));
    const __m256i hi0 = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(tables.hi0.data())));
    const __m256i lo1 = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(tables.lo1.data())));
    const __m256i hi1 = _mm256_broadcastsi128_si256(
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(tables.hi1.data())));
    const __m256i nibble_mask = _mm256_set1_epi8(0x0F);
    const __m256i zero = _mm256_setzero_si256();

    std::size_t pos = 0;
    const std::size_t simd_limit = data_size >= 33 ? data_size - 32 : 0;
    for (; pos < simd_limit && remaining_active > 0; pos += 32) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + pos));
        const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data + pos + 1));

        const __m256i m0 = _mm256_and_si256(
            _mm256_shuffle_epi8(lo0, _mm256_and_si256(v0, nibble_mask)),
            _mm256_shuffle_epi8(hi0, _mm256_and_si256(_mm256_srli_epi16(v0, 4), nibble_mask)));
        const __m256i m1 = _mm256_and_si256(
            _mm256_shuffle_epi8(lo1, _mm256_and_si256(v1, nibble_mask)),
            _mm256_shuffle_epi8(hi1, _mm256_and_si256(_mm256_srli_epi16(v1, 4), nibble_mask)));
        const __m256i hit = _mm256_and_si256(m0, m1);

        std::uint32_t mask = ~static_cast<std::uint32_t>(_mm256_movemask_epi8(_mm256_cmpeq_epi8(hit, zero)));
        while (mask != 0) {
            const unsigned bit = CountTrailingZeros32(mask);
            mask &= mask - 1;
            VerifyBatchPosition(data, data_size, pos + bit, tables, patterns, limit, results, remaining_active);
            if (remaining_active == 0) return;
        }
    }
    for (; pos + 1 < data_size && remaining_active > 0; ++pos) {
        VerifyBatchPosition(data, data_size, pos, tables, patterns, limit, results, remaining_active);
    }
}

void FindAllBatchBitsetScan(
    const std::uint8_t* data,
    std::size_t data_size,
    const BatchTables& tables,
    std::span<const Pattern> patterns,
    std::size_t limit,
    std::vector<std::vector<std::size_t>>& results,
    std::size_t& remaining_active) {
    for (std::size_t pos = 0; pos + 1 < data_size && remaining_active > 0; ++pos) {
        const auto key = static_cast<std::uint16_t>(data[pos] | (data[pos + 1] << 8));
        if ((tables.bigram_bitset[key >> 6] & (1ULL << (key & 63))) != 0) {
            VerifyBatchPosition(data, data_size, pos, tables, patterns, limit, results, remaining_active);
        }
    }
}

int HexValue(char value) {
    const auto ch = static_cast<unsigned char>(value);
    if (std::isdigit(ch)) {
        return value - '0';
    }
    if (value >= 'a' && value <= 'f') {
        return value - 'a' + 10;
    }
    if (value >= 'A' && value <= 'F') {
        return value - 'A' + 10;
    }
    return -1;
}

PatternByte ParseToken(std::string_view token) {
    if (token.size() != 2) {
        throw std::invalid_argument("pattern tokens must contain two nibbles");
    }
    PatternByte result{};
    for (std::size_t index = 0; index < 2; ++index) {
        if (token[index] == '?') {
            continue;
        }
        const int nibble = HexValue(token[index]);
        if (nibble < 0) {
            throw std::invalid_argument("pattern contains a non-hex nibble");
        }
        const auto shift = static_cast<unsigned>((1 - index) * 4);
        result.value |= static_cast<std::uint8_t>(nibble << shift);
        result.mask |= static_cast<std::uint8_t>(0x0f << shift);
    }
    return result;
}

}  // namespace

Pattern Pattern::Parse(std::string_view text) {
    Pattern result;
    std::size_t cursor = 0;
    while (cursor < text.size()) {
        while (cursor < text.size() && std::isspace(static_cast<unsigned char>(text[cursor]))) {
            ++cursor;
        }
        if (cursor == text.size()) {
            break;
        }
        const auto end = text.find_first_of(" \t\r\n", cursor);
        const auto token = text.substr(cursor, end == std::string_view::npos ? text.size() - cursor : end - cursor);
        result.bytes_.push_back(ParseToken(token));
        cursor = end == std::string_view::npos ? text.size() : end;
    }
    if (result.bytes_.empty()) {
        throw std::invalid_argument("pattern is empty");
    }

    std::size_t best_offset{};
    std::size_t best_size{};
    for (std::size_t anchor_cursor{}; anchor_cursor < result.bytes_.size();) {
        if (result.bytes_[anchor_cursor].mask != 0xffU) {
            ++anchor_cursor;
            continue;
        }
        const std::size_t offset = anchor_cursor;
        while (anchor_cursor < result.bytes_.size() &&
               result.bytes_[anchor_cursor].mask == 0xffU) {
            ++anchor_cursor;
        }
        const std::size_t size = anchor_cursor - offset;
        if (size > best_size) {
            best_offset = offset;
            best_size = size;
        }
    }
    if (best_size != 0) {
        result.anchor_offset_ = best_offset;
        result.anchor_.reserve(best_size);
        for (std::size_t index{}; index < best_size; ++index) {
            result.anchor_.push_back(result.bytes_[best_offset + index].value);
        }
    }
    return result;
}

std::vector<std::size_t> Pattern::FindAll(
    std::span<const std::uint8_t> bytes,
    std::size_t limit) const {
    std::vector<std::size_t> matches;
    if (bytes_.size() > bytes.size() || limit == 0) {
        return matches;
    }

    // Select the two rarest fully-specified bytes anywhere in the pattern for SIMD filtering.
    std::size_t pos_a = bytes_.size();
    std::size_t pos_b = bytes_.size();
    unsigned score_a = 255;
    unsigned score_b = 255;
    for (std::size_t i = 0; i < bytes_.size(); ++i) {
        if (bytes_[i].mask != 0xffU) continue;
        const unsigned score = ByteCommonness(bytes_[i].value);
        if (score < score_a) {
            pos_b = pos_a;
            score_b = score_a;
            pos_a = i;
            score_a = score;
        } else if (score < score_b ||
                   (score == score_b && pos_b < bytes_.size() &&
                    bytes_[i].value != bytes_[pos_a].value &&
                    bytes_[pos_b].value == bytes_[pos_a].value)) {
            pos_b = i;
            score_b = score;
        }
    }

    if (pos_a == bytes_.size()) {
        for (std::size_t offset = 0; offset <= bytes.size() - bytes_.size(); ++offset) {
            if (MatchesPatternAt(bytes.data() + offset, bytes_.data(), bytes_.size())) {
                matches.push_back(offset);
                if (matches.size() == limit) break;
            }
        }
        return matches;
    }
    if (pos_b == bytes_.size()) {
        pos_b = pos_a;
    }
    if (HasAvx2()) {
        FindAllTwoAnchorAvx2(
            bytes.data(), bytes.size(), bytes_.data(), bytes_.size(),
            pos_a, bytes_[pos_a].value, pos_b, bytes_[pos_b].value, limit, matches);
    } else {
        FindAllTwoAnchorSse2(
            bytes.data(), bytes.size(), bytes_.data(), bytes_.size(),
            pos_a, bytes_[pos_a].value, pos_b, bytes_[pos_b].value, limit, matches);
    }
    return matches;
}

std::vector<std::vector<std::size_t>> Pattern::FindAllBatch(
    std::span<const std::uint8_t> bytes,
    std::span<const Pattern> patterns,
    std::size_t limit) {
    std::vector<std::vector<std::size_t>> results(patterns.size());
    if (limit == 0 || patterns.empty() || bytes.empty()) return results;
    if (patterns.size() == 1) {
        results[0] = patterns[0].FindAll(bytes, limit);
        return results;
    }

    // Estimate two-byte frequencies via strided sampling (~64 KB) instead of
    // touching every byte of a ~200 MB section with random writes.
    std::vector<std::uint32_t> frequencies(65536);
    if (bytes.size() <= 65536) {
        for (std::size_t offset = 0; offset + 1 < bytes.size(); ++offset) {
            const auto key = static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
            ++frequencies[key];
        }
    } else {
        constexpr std::size_t kWindows = 64;
        constexpr std::size_t kWindowBytes = 1024;
        const std::size_t stride = (bytes.size() - kWindowBytes) / kWindows;
        for (std::size_t w = 0; w < kWindows; ++w) {
            const std::size_t start = w * stride;
            const std::size_t end = (std::min)(start + kWindowBytes, bytes.size() - 1);
            for (std::size_t offset = start; offset < end; ++offset) {
                const auto key = static_cast<std::uint16_t>(bytes[offset] | (bytes[offset + 1] << 8));
                ++frequencies[key];
            }
        }
    }

    BatchTables tables;
    tables.heads.assign(65536, -1);
    tables.entries.reserve(patterns.size());
    std::size_t remaining_active = 0;

    for (std::size_t index = 0; index < patterns.size(); ++index) {
        const auto& pattern = patterns[index];
        if (pattern.Size() > bytes.size()) {
            continue;
        }
        // Consider every adjacent fully-specified bigram anywhere in the pattern.
        std::size_t best_pos = pattern.Size();
        std::uint64_t best_cost = UINT64_MAX;
        for (std::size_t pos = 0; pos + 1 < pattern.bytes_.size(); ++pos) {
            if (pattern.bytes_[pos].mask != 0xffU || pattern.bytes_[pos + 1].mask != 0xffU) {
                continue;
            }
            const auto key = static_cast<std::uint16_t>(
                pattern.bytes_[pos].value | (pattern.bytes_[pos + 1].value << 8));
            const std::uint64_t cost = (static_cast<std::uint64_t>(frequencies[key]) << 8) +
                ByteCommonness(pattern.bytes_[pos].value) + ByteCommonness(pattern.bytes_[pos + 1].value);
            if (cost < best_cost) {
                best_cost = cost;
                best_pos = pos;
            }
        }
        if (best_pos == pattern.Size()) {
            results[index] = pattern.FindAll(bytes, limit);
            continue;
        }
        const std::uint8_t b0 = pattern.bytes_[best_pos].value;
        const std::uint8_t b1 = pattern.bytes_[best_pos + 1].value;
        const auto key = static_cast<std::uint16_t>(b0 | (b1 << 8));
        tables.bigram_bitset[key >> 6] |= (1ULL << (key & 63));
        const std::uint8_t bucket_bit = static_cast<std::uint8_t>(1U << (tables.entries.size() & 7U));
        tables.lo0[b0 & 0x0FU] |= bucket_bit;
        tables.hi0[(b0 >> 4) & 0x0FU] |= bucket_bit;
        tables.lo1[b1 & 0x0FU] |= bucket_bit;
        tables.hi1[(b1 >> 4) & 0x0FU] |= bucket_bit;
        tables.entries.push_back({index, best_pos, tables.heads[key]});
        tables.heads[key] = static_cast<int>(tables.entries.size() - 1);
        ++remaining_active;
    }

    if (remaining_active == 0) {
        return results;
    }

    // Use AVX2 2-byte Teddy when pattern count fits well in 8 buckets (<= 48 patterns);
    // otherwise use the L1-resident 8 KB bigram bitset single-pass scan.
    if (HasAvx2() && tables.entries.size() <= 48 && bytes.size() >= 33) {
        FindAllBatchTeddyAvx2(
            bytes.data(), bytes.size(), tables, patterns, limit, results, remaining_active);
    } else {
        FindAllBatchBitsetScan(
            bytes.data(), bytes.size(), tables, patterns, limit, results, remaining_active);
    }
    return results;
}

}  // namespace ue5mem
