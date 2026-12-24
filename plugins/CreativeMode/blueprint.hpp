#pragma once
#include "model.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <lzma.h>
#include <map>
#include <span>
#include <unordered_map>

namespace creative_mode {
struct Blueprint {
    std::vector<Item> items;
    Vector origin{};
    std::string world;
    GroupNames group_names;
    Pose LocalPose(std::size_t index) const {
        auto pose = items[index].pose;
        for (std::size_t axis = 0; axis < 3; ++axis) pose.position[axis] -= origin[axis];
        return pose;
    }
};

namespace blueprint_file {
inline constexpr std::array<std::uint8_t, 8> Magic{'A', 'N', 'O', 'B', 'P', '\r', '\n', 0x1a};
inline constexpr std::uint16_t Version = 1;
inline constexpr std::size_t HeaderSize = 24, MaximumBytes = Limits::LayoutBytes;
inline constexpr std::uint64_t DecodeMemoryLimit = 256ULL * 1024 * 1024;
inline constexpr std::uint64_t SummaryMemoryLimit = 16ULL * 1024 * 1024;

// Fixed-point quantization scales (seam-exact and idempotent on repeated saves).
inline constexpr double PosScale = 100.0;      // 0.01 cm (0.1 mm)
inline constexpr double RotScale = 1000.0;     // 0.001 deg
inline constexpr double SclScale = 10000.0;    // 0.0001
inline constexpr double TerrainScale = 10.0;   // 0.1 cm (1 mm)
inline constexpr double StripScale = 100.0;    // 0.01 cm (0.1 mm)
inline constexpr double MaxPoseAbs = 1e13;

enum class Failure { invalid, version, compression };
struct Error { Failure reason; };
inline void Require(bool condition) { if (!condition) throw Error{Failure::invalid}; }

inline constexpr std::array<std::array<std::uint32_t, 256>, 8> Crc32Slice = [] {
    std::array<std::array<std::uint32_t, 256>, 8> tables{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t crc = i;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1)));
        tables[0][i] = crc;
    }
    for (std::size_t t = 1; t < 8; ++t) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            const auto prev = tables[t - 1][i];
            tables[t][i] = (prev >> 8) ^ tables[0][prev & 0xffu];
        }
    }
    return tables;
}();

inline std::uint32_t Checksum(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = ~0u;
    const auto* p = bytes.data();
    std::size_t len = bytes.size();
    while (len >= 8) {
        std::uint32_t lo{}, hi{};
        std::memcpy(&lo, p, 4);
        std::memcpy(&hi, p + 4, 4);
        crc ^= lo;
        crc = Crc32Slice[7][crc & 0xffu] ^ Crc32Slice[6][(crc >> 8) & 0xffu] ^
              Crc32Slice[5][(crc >> 16) & 0xffu] ^ Crc32Slice[4][(crc >> 24) & 0xffu] ^
              Crc32Slice[3][hi & 0xffu] ^ Crc32Slice[2][(hi >> 8) & 0xffu] ^
              Crc32Slice[1][(hi >> 16) & 0xffu] ^ Crc32Slice[0][(hi >> 24) & 0xffu];
        p += 8;
        len -= 8;
    }
    while (len--) crc = (crc >> 8) ^ Crc32Slice[0][(crc ^ *p++) & 0xffu];
    return ~crc;
}

inline std::uint64_t ZigZagEncode(std::int64_t v) noexcept {
    return (static_cast<std::uint64_t>(v) << 1) ^ static_cast<std::uint64_t>(v >> 63);
}
inline std::int64_t ZigZagDecode(std::uint64_t v) noexcept {
    return static_cast<std::int64_t>((v >> 1) ^ (0ULL - (v & 1ULL)));
}

// Apply the same materialization limit on export: a successful layout save
// must never replace a readable layout with one that cannot be loaded.
struct DecodeBudget {
    // Nine quantized pose columns, one scratch column, asset indices, flags and sparse indices.
    static constexpr auto ItemBytes = sizeof(Item) + 10 * sizeof(std::uint64_t) + sizeof(std::uint32_t) + 1 + sizeof(std::size_t);
    static constexpr auto NameBytes = sizeof(GroupNames::value_type) + 4 * sizeof(void*);
    std::uint64_t remaining{DecodeMemoryLimit};
    // Wire bytes alone do not bound constant columns, prefix strings or palette copies.
    void Charge(std::uint64_t count, std::size_t stride = 1) {
        Require(count <= remaining / stride);
        remaining -= count * stride;
    }
};

struct Writer {
    DecodeBudget budget;
    std::vector<std::uint8_t> bytes;
    void Byte(std::uint8_t v) { bytes.push_back(v); }
    void Integer(std::uint64_t value, unsigned size) {
        const std::size_t off = bytes.size();
        bytes.resize(off + size);
        std::memcpy(bytes.data() + off, &value, size);
    }
    void Double(double value) {
        const std::size_t off = bytes.size();
        bytes.resize(off + sizeof(double));
        std::memcpy(bytes.data() + off, &value, sizeof(double));
    }
    void Float(float value) {
        const std::size_t off = bytes.size();
        bytes.resize(off + sizeof(float));
        std::memcpy(bytes.data() + off, &value, sizeof(float));
    }
    void VarUint(std::uint64_t v) {
        while (v >= 0x80u) {
            bytes.push_back(static_cast<std::uint8_t>(v | 0x80u));
            v >>= 7;
        }
        bytes.push_back(static_cast<std::uint8_t>(v));
    }
    void VarInt(std::int64_t v) { VarUint(ZigZagEncode(v)); }
    void CompactInt(std::int64_t v) {
        const auto z = ZigZagEncode(v);
        if (z < 251u) {
            bytes.push_back(static_cast<std::uint8_t>(z));
        } else if (z < 251u + 256u) {
            bytes.push_back(251u);
            bytes.push_back(static_cast<std::uint8_t>(z - 251u));
        } else if (z < 65536u) {
            bytes.push_back(252u);
            Integer(z, 2);
        } else if (z < (1ULL << 32)) {
            bytes.push_back(253u);
            Integer(z, 4);
        } else {
            bytes.push_back(254u);
            Integer(z, 8);
        }
    }
    void String(std::string_view s) {
        budget.Charge(s.size());
        VarUint(s.size());
        bytes.insert(bytes.end(), s.begin(), s.end());
    }
    void PrefixStrings(const std::vector<std::string_view>& sorted) {
        budget.Charge(sorted.size(), sizeof(std::string));
        VarUint(sorted.size());
        std::string_view prev;
        for (const auto s : sorted) {
            budget.Charge(s.size());
            std::size_t common = 0;
            const std::size_t limit = std::min(prev.size(), s.size());
            while (common < limit && prev[common] == s[common]) ++common;
            VarUint(common);
            VarUint(s.size() - common);
            bytes.insert(bytes.end(), s.begin() + common, s.end());
            prev = s;
        }
    }
    void DeltaIndices(const std::vector<std::size_t>& indices) {
        VarUint(indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            VarUint(i == 0 ? indices[0] : indices[i] - indices[i - 1] - 1);
        }
    }
};

struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset{};
    DecodeBudget budget;
    std::size_t Remaining() const noexcept { return bytes.size() - offset; }
    std::uint8_t Byte() {
        Require(offset < bytes.size());
        return bytes[offset++];
    }
    std::uint64_t Integer(unsigned size) {
        Require(size <= Remaining());
        std::uint64_t result{};
        std::memcpy(&result, bytes.data() + offset, size);
        offset += size;
        return result;
    }
    double Double() {
        Require(sizeof(double) <= Remaining());
        double value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(double));
        offset += sizeof(double);
        return value;
    }
    float Float() {
        Require(sizeof(float) <= Remaining());
        float value{};
        std::memcpy(&value, bytes.data() + offset, sizeof(float));
        offset += sizeof(float);
        return value;
    }
    std::uint64_t VarUint() {
        std::uint64_t value{};
        unsigned shift = 0;
        for (unsigned i = 0; i < 10; ++i) {
            const auto b = Byte();
            if (i == 9 && b > 1u) throw Error{Failure::invalid};
            value |= static_cast<std::uint64_t>(b & 0x7fu) << shift;
            if ((b & 0x80u) == 0) return value;
            shift += 7;
        }
        throw Error{Failure::invalid};
    }
    std::int64_t VarInt() { return ZigZagDecode(VarUint()); }
    std::int64_t CompactInt() {
        const auto tag = Byte();
        if (tag < 251u) return ZigZagDecode(tag);
        if (tag == 251u) return ZigZagDecode(251u + Byte());
        if (tag == 252u) return ZigZagDecode(Integer(2));
        if (tag == 253u) return ZigZagDecode(Integer(4));
        if (tag == 254u) return ZigZagDecode(Integer(8));
        throw Error{Failure::invalid};
    }
    std::string RawString(std::size_t max_len) {
        const auto len = VarUint();
        Require(len > 0 && len <= max_len && len <= Remaining());
        budget.Charge(len);
        std::string s(reinterpret_cast<const char*>(bytes.data() + offset), static_cast<std::size_t>(len));
        offset += static_cast<std::size_t>(len);
        Require(s.find('\0') == std::string::npos);
        return s;
    }
    std::vector<std::string> PrefixStrings(std::size_t max_count, std::size_t max_len, bool require_nonempty = true) {
        const auto count = VarUint();
        Require((!require_nonempty || count > 0) && count <= max_count && count <= Remaining() / 2);
        budget.Charge(count, sizeof(std::string));
        std::vector<std::string> out;
        out.reserve(static_cast<std::size_t>(count));
        std::string prev;
        for (std::size_t i = 0; i < count; ++i) {
            const auto common = VarUint(), suffix = VarUint();
            Require(common <= prev.size() && suffix <= max_len - common && common + suffix > 0 && suffix <= Remaining());
            budget.Charge(common + suffix);
            std::string cur;
            cur.reserve(static_cast<std::size_t>(common + suffix));
            cur.append(prev.data(), static_cast<std::size_t>(common));
            cur.append(reinterpret_cast<const char*>(bytes.data() + offset), static_cast<std::size_t>(suffix));
            offset += static_cast<std::size_t>(suffix);
            Require(cur.find('\0') == std::string::npos);
            prev = cur;
            out.push_back(std::move(cur));
        }
        return out;
    }
    std::vector<std::size_t> DeltaIndices(std::size_t max_index) {
        const auto count = VarUint();
        Require(count > 0 && count <= max_index && count <= Remaining());
        std::vector<std::size_t> out;
        out.reserve(static_cast<std::size_t>(count));
        std::uint64_t next = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto d = VarUint();
            Require(d < max_index - next);
            next += d;
            out.push_back(static_cast<std::size_t>(next++));
        }
        return out;
    }
};

namespace detail {
inline constexpr std::uint16_t FeatGroups       = 1u << 0;
inline constexpr std::uint16_t FeatCustomData   = 1u << 1;
inline constexpr std::uint16_t FeatLights       = 1u << 2;
inline constexpr std::uint16_t FeatFurniture    = 1u << 3;
inline constexpr std::uint16_t FeatSourceLights = 1u << 4;
inline constexpr std::uint16_t FeatSourceMesh   = 1u << 5;
inline constexpr std::uint16_t FeatTerrain      = 1u << 6;
inline constexpr std::uint16_t FeatStrip        = 1u << 7;
inline constexpr std::uint16_t FeatFlags        = 1u << 8;
inline constexpr std::uint16_t FeatAllMask      = (1u << 9) - 1u;

inline std::int64_t QuantizePos(double v) {
    Require(std::isfinite(v) && std::abs(v) <= MaxPoseAbs);
    return static_cast<std::int64_t>(std::llround(v * PosScale));
}
inline std::int64_t QuantizeRot(double v) {
    Require(std::isfinite(v) && std::abs(v) <= MaxPoseAbs);
    return static_cast<std::int64_t>(std::llround(v * RotScale));
}
inline std::int64_t QuantizeScl(double v) {
    Require(std::isfinite(v) && v >= 0.01 && v <= 1000.0);
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(v * SclScale)), 100, 10000000);
}
inline std::int64_t QuantizeTerrain(float v) {
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(static_cast<double>(v) * TerrainScale)), -100000000LL, 100000000LL);
}
inline std::int64_t QuantizeStrip(float v) {
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::llround(static_cast<double>(v) * StripScale)), -1000000000LL, 1000000000LL);
}

inline void WriteTransposedColumn(Writer& w, const std::vector<std::uint64_t>& vals) {
    std::uint64_t max_v = 0;
    for (const auto v : vals) max_v = std::max(max_v, v);
    const std::uint8_t width = max_v == 0 ? 0u : max_v <= 0xffu ? 1u : max_v <= 0xffffu ? 2u : max_v <= 0xffffffffu ? 4u : 8u;
    w.Byte(width);
    if (width == 0) return;
    const std::size_t n = vals.size();
    const std::size_t base = w.bytes.size();
    w.bytes.resize(base + n * width);
    auto* dst = w.bytes.data() + base;
    for (unsigned b = 0; b < width; ++b) {
        const unsigned shift = b * 8;
        auto* plane = dst + static_cast<std::size_t>(b) * n;
        for (std::size_t i = 0; i < n; ++i) plane[i] = static_cast<std::uint8_t>(vals[i] >> shift);
    }
}

inline void ReadTransposedColumn(Reader& r, std::size_t n, std::vector<std::uint64_t>& out) {
    const auto width = r.Byte();
    Require(width == 0 || width == 1 || width == 2 || width == 4 || width == 8);
    out.assign(n, 0);
    if (width == 0) return;
    Require(static_cast<std::size_t>(width) <= r.Remaining() / std::max<std::size_t>(n, 1));
    const auto* src = r.bytes.data() + r.offset;
    for (unsigned b = 0; b < width; ++b) {
        const unsigned shift = b * 8;
        const auto* plane = src + static_cast<std::size_t>(b) * n;
        for (std::size_t i = 0; i < n; ++i) out[i] |= static_cast<std::uint64_t>(plane[i]) << shift;
    }
    r.offset += static_cast<std::size_t>(width) * n;
}

struct FloatVecHash {
    std::size_t operator()(const std::vector<float>& v) const noexcept {
        std::size_t h = v.size();
        for (float f : v) h ^= std::hash<std::uint32_t>{}(std::bit_cast<std::uint32_t>(f)) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};
struct FloatVecEqual {
    bool operator()(const std::vector<float>& a, const std::vector<float>& b) const noexcept {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i)
            if (std::bit_cast<std::uint32_t>(a[i]) != std::bit_cast<std::uint32_t>(b[i])) return false;
        return true;
    }
};
// Encode against the immutable source grids. Keep exact quantized offsets only
// for dictionary entries that another tile actually references during decode.
struct TileView {
    int w{}, h{};
    std::span<const float> heights;
    bool operator==(const TileView& other) const {
        if (w != other.w || h != other.h) return false;
        const auto dz = QuantizeTerrain(heights[0]) - QuantizeTerrain(other.heights[0]);
        for (std::size_t i = 1; i < heights.size(); ++i)
            if (QuantizeTerrain(heights[i]) - QuantizeTerrain(other.heights[i]) != dz) return false;
        return true;
    }
};
struct TileViewHash {
    std::size_t operator()(const TileView& k) const noexcept {
        std::size_t h = (static_cast<std::size_t>(k.w) << 16) ^ static_cast<std::size_t>(k.h);
        const auto base = QuantizeTerrain(k.heights[0]);
        for (const auto v : k.heights)
            h ^= static_cast<std::size_t>(QuantizeTerrain(v) - base) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};
struct TileOffsets {
    int w{}, h{};
    std::vector<std::uint64_t> rel;
};
inline constexpr auto GridBytes = sizeof(Terrain) + sizeof(TileOffsets) + 6 + 3 * sizeof(float) + 3 * sizeof(std::int64_t);

inline std::vector<std::uint8_t> CompressLzma2(std::span<const std::uint8_t> raw) {
    lzma_options_lzma opt{};
    const std::uint32_t preset = raw.size() > 8u * 1024u * 1024u ? 5u : 6u;
    if (lzma_lzma_preset(&opt, preset)) throw Error{Failure::compression};
    opt.pb = 0;
    lzma_filter filters[2] = {{LZMA_FILTER_LZMA2, &opt}, {LZMA_VLI_UNKNOWN, nullptr}};
    std::vector<std::uint8_t> packed(lzma_stream_buffer_bound(raw.size()));
    std::size_t out_pos = 0;
    const auto rc = lzma_stream_buffer_encode(filters, LZMA_CHECK_NONE, nullptr, raw.data(), raw.size(), packed.data(), &out_pos, packed.size());
    if (rc != LZMA_OK) throw Error{Failure::compression};
    packed.resize(out_pos);
    return packed;
}

inline std::vector<std::uint8_t> DecompressLzma2(std::span<const std::uint8_t> packed, std::size_t raw_size, std::uint64_t memlimit) {
    std::vector<std::uint8_t> unpacked(raw_size);
    std::size_t in_pos = 0, out_pos = 0;
    const auto rc = lzma_stream_buffer_decode(&memlimit, 0, nullptr, packed.data(), &in_pos, packed.size(), unpacked.data(), &out_pos, unpacked.size());
    Require(rc == LZMA_OK && in_pos == packed.size() && out_pos == raw_size);
    return unpacked;
}
} // namespace detail

inline std::vector<std::uint8_t> Encode(const Blueprint& blueprint) {
    const std::size_t n = blueprint.items.size();
    Require(n > 0 && n <= Limits::MaximumSceneItems && Finite(blueprint.origin) &&
            !blueprint.world.empty() && blueprint.world.size() <= 1024 &&
            blueprint.world.find('\0') == std::string::npos);

    Writer raw;
    raw.budget.Charge(n, DecodeBudget::ItemBytes);
    std::uint16_t features = 0;
    std::unordered_map<std::string_view, std::uint32_t> asset_set;
    asset_set.reserve(std::min<std::size_t>(n, 4096));
    std::vector<std::string_view> sorted_assets;

    std::vector<std::size_t> cdata_items, light_items, furn_items, src_light_items, src_mesh_items, terrain_items, strip_items;
    bool has_groups = !blueprint.group_names.empty();

    for (std::size_t i = 0; i < n; ++i) {
        const auto& item = blueprint.items[i];
        Require(AssetPath(item.asset) && item.pose.Valid() && ValidTerrainItem(item) &&
                (!item.light || ValidPointLight(*item.light)) &&
                (item.furniture_class.empty() || FurnitureClassPath(item.furniture_class)) &&
                item.source_lights.size() <= MaxSourceLights &&
                std::all_of(item.source_lights.begin(), item.source_lights.end(), ValidLightSource) &&
                (!item.source_mesh || ValidMeshSource(*item.source_mesh)) &&
                item.mirror_axes <= 7);
        raw.budget.Charge(item.asset.size() + item.furniture_class.size());
        raw.budget.Charge(item.subgroups.size(), sizeof(std::uint32_t));
        raw.budget.Charge(item.source_lights.size(), sizeof(LightSource));
        for (const auto& light : item.source_lights) raw.budget.Charge(light.asset.size() + light.object.size());
        if (item.source_mesh) raw.budget.Charge(item.source_mesh->asset.size() + item.source_mesh->object.size());
        if (asset_set.try_emplace(item.asset, 0).second) sorted_assets.push_back(item.asset);
        if (!item.collision || item.locked || item.hidden || item.dry_surface || item.mirror_axes != 0)
            features |= detail::FeatFlags;
        if (item.group || !item.subgroups.empty()) {
            Require(item.group && item.subgroups.size() <= Limits::HierarchyDepth);
            for (const auto id : item.subgroups) Require(id != 0);
            has_groups = true;
        }
        if (!item.custom_data.empty()) {
            Require(ValidCustomData(item.custom_data));
            auto norm = item.custom_data;
            NormalizeCustomData(norm);
            raw.budget.Charge(norm.size(), sizeof(float));
            if (!norm.empty()) cdata_items.push_back(i);
        }
        if (item.light) light_items.push_back(i);
        if (!item.furniture_class.empty()) furn_items.push_back(i);
        if (!item.source_lights.empty()) src_light_items.push_back(i);
        if (item.source_mesh) src_mesh_items.push_back(i);
        if (item.terrain) {
            if (item.terrain->IsStrip()) strip_items.push_back(i);
            else terrain_items.push_back(i);
        }
    }
    if (has_groups) features |= detail::FeatGroups;
    if (!cdata_items.empty()) features |= detail::FeatCustomData;
    if (!light_items.empty()) features |= detail::FeatLights;
    if (!furn_items.empty()) features |= detail::FeatFurniture;
    if (!src_light_items.empty()) features |= detail::FeatSourceLights;
    if (!src_mesh_items.empty()) features |= detail::FeatSourceMesh;
    if (!terrain_items.empty()) features |= detail::FeatTerrain;
    if (!strip_items.empty()) features |= detail::FeatStrip;

    std::sort(sorted_assets.begin(), sorted_assets.end());
    for (std::size_t i = 0; i < sorted_assets.size(); ++i) asset_set[sorted_assets[i]] = static_cast<std::uint32_t>(i);

    raw.bytes.reserve(std::min<std::size_t>(MaximumBytes, n * 24 + 4096));

    // Scene header
    raw.String(blueprint.world);
    for (const auto axis : blueprint.origin) raw.Double(axis);
    raw.VarUint(n);
    raw.Integer(features, 2);

    // Prefix-coded asset palette
    raw.PrefixStrings(sorted_assets);

    // Asset index column (omitted if single unique asset)
    if (sorted_assets.size() > 1) {
        std::int64_t prev_a = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto idx = static_cast<std::int64_t>(asset_set.at(blueprint.items[i].asset));
            raw.VarInt(idx - prev_a);
            prev_a = idx;
        }
    }

    // Flags column
    if (features & detail::FeatFlags) {
        const std::size_t base = raw.bytes.size();
        raw.bytes.resize(base + n);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& it = blueprint.items[i];
            raw.bytes[base + i] = static_cast<std::uint8_t>(
                (it.collision ? 1u : 0u) | (it.locked ? 2u : 0u) | (it.hidden ? 4u : 0u) |
                (it.dry_surface ? 8u : 0u) | ((it.mirror_axes & 7u) << 4));
        }
    }

    // Quantized pose columns (SoA + delta + byte-plane transpose)
    std::vector<std::uint64_t> col(n);
    std::vector<std::int64_t> sx_q(n);
    for (int axis = 0; axis < 9; ++axis) {
        std::int64_t prev1 = (axis == 6) ? 10000 : 0;
        std::int64_t prev_d = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto& p = blueprint.items[i].pose;
            std::int64_t q = 0;
            if (axis < 3) q = detail::QuantizePos(p.position[axis]);
            else if (axis < 6) q = detail::QuantizeRot(p.rotation[axis - 3]);
            else if (axis == 6) { q = detail::QuantizeScl(p.scale[0]); sx_q[i] = q; }
            else q = detail::QuantizeScl(p.scale[axis - 6]) - sx_q[i];

            const std::int64_t d = q - prev1;
            const std::int64_t r = (axis < 3) ? (d - prev_d) : d;
            prev_d = d;
            prev1 = q;
            col[i] = ZigZagEncode(r);
        }
        detail::WriteTransposedColumn(raw, col);
    }

    // Optional: Groups (palette + delta index column + names)
    if (features & detail::FeatGroups) {
        std::vector<std::vector<std::uint32_t>> palette;
        std::map<std::vector<std::uint32_t>, std::uint32_t> gmap;
        std::vector<std::uint32_t> gidx(n, 0);
        for (std::size_t i = 0; i < n; ++i) {
            const auto& it = blueprint.items[i];
            if (!it.group && it.subgroups.empty()) continue;
            std::vector<std::uint32_t> key;
            key.reserve(1 + it.subgroups.size());
            key.push_back(it.group);
            key.insert(key.end(), it.subgroups.begin(), it.subgroups.end());
            auto [found, inserted] = gmap.try_emplace(key, static_cast<std::uint32_t>(palette.size() + 1));
            if (inserted) palette.push_back(std::move(key));
            gidx[i] = found->second;
        }
        raw.VarUint(palette.size());
        for (const auto& entry : palette) {
            raw.budget.Charge(sizeof(entry) + entry.size() * sizeof(std::uint32_t));
            raw.VarUint(entry.size());
            for (const auto id : entry) raw.VarUint(id);
        }
        if (!palette.empty()) {
            std::int64_t prev_g = 0;
            for (std::size_t i = 0; i < n; ++i) {
                raw.VarInt(static_cast<std::int64_t>(gidx[i]) - prev_g);
                prev_g = gidx[i];
            }
        }
        raw.budget.Charge(blueprint.group_names.size(), DecodeBudget::NameBytes);
        raw.VarUint(blueprint.group_names.size());
        for (const auto& [id, name] : blueprint.group_names) {
            Require(id != 0 && !name.empty() && name.size() <= 128 && name.find('\0') == std::string::npos);
            raw.VarUint(id);
            raw.String(name);
        }
    }

    // Optional: Custom Data (deduplicated float-vector palette)
    if (features & detail::FeatCustomData) {
        std::vector<std::vector<float>> palette;
        std::unordered_map<std::vector<float>, std::uint32_t, detail::FloatVecHash, detail::FloatVecEqual> cmap;
        std::vector<std::uint32_t> pidx;
        pidx.reserve(cdata_items.size());
        for (const auto i : cdata_items) {
            auto cd = blueprint.items[i].custom_data;
            NormalizeCustomData(cd);
            auto [found, inserted] = cmap.try_emplace(cd, static_cast<std::uint32_t>(palette.size()));
            if (inserted) palette.push_back(std::move(cd));
            pidx.push_back(found->second);
        }
        raw.VarUint(palette.size());
        for (const auto& v : palette) {
            raw.budget.Charge(sizeof(v) + v.size() * sizeof(float));
            raw.VarUint(v.size());
            for (const float f : v) raw.Float(f);
        }
        raw.DeltaIndices(cdata_items);
        if (palette.size() > 1) {
            for (const auto id : pidx) raw.VarUint(id);
        }
    }

    // Optional: Point Lights
    if (features & detail::FeatLights) {
        raw.DeltaIndices(light_items);
        for (const auto i : light_items) {
            const auto& l = *blueprint.items[i].light;
            raw.Double(l.intensity);
            raw.Double(l.radius);
            for (const auto v : l.color) raw.Double(v);
            for (const auto v : l.offset) raw.Double(v);
            raw.Byte(static_cast<std::uint8_t>((l.enabled ? 1u : 0u) | (l.shadows ? 2u : 0u)));
        }
    }

    // Optional: Furniture (sorted prefix-coded class palette)
    if (features & detail::FeatFurniture) {
        std::vector<std::string_view> fpaths;
        std::unordered_map<std::string_view, std::uint32_t> fmap;
        for (const auto i : furn_items) {
            if (fmap.try_emplace(blueprint.items[i].furniture_class, 0).second)
                fpaths.push_back(blueprint.items[i].furniture_class);
        }
        std::sort(fpaths.begin(), fpaths.end());
        for (std::size_t i = 0; i < fpaths.size(); ++i) fmap[fpaths[i]] = static_cast<std::uint32_t>(i);
        raw.PrefixStrings(fpaths);
        raw.DeltaIndices(furn_items);
        if (fpaths.size() > 1) {
            for (const auto i : furn_items) raw.VarUint(fmap.at(blueprint.items[i].furniture_class));
        }
    }

    // Optional: Source Lights (shared prefix-coded string pool)
    if (features & detail::FeatSourceLights) {
        std::vector<std::string_view> pool;
        std::unordered_map<std::string_view, std::uint32_t> smap;
        for (const auto i : src_light_items) {
            for (const auto& l : blueprint.items[i].source_lights) {
                if (smap.try_emplace(l.asset, 0).second) pool.push_back(l.asset);
                if (smap.try_emplace(l.object, 0).second) pool.push_back(l.object);
            }
        }
        std::sort(pool.begin(), pool.end());
        for (std::size_t i = 0; i < pool.size(); ++i) smap[pool[i]] = static_cast<std::uint32_t>(i);
        raw.PrefixStrings(pool);
        raw.DeltaIndices(src_light_items);
        for (const auto i : src_light_items) {
            const auto& lights = blueprint.items[i].source_lights;
            raw.Byte(static_cast<std::uint8_t>(lights.size()));
            for (const auto& l : lights) {
                raw.VarUint(smap.at(l.asset));
                raw.VarUint(smap.at(l.object));
                for (const auto v : l.offset) raw.Double(v);
                for (const auto v : l.rotation) raw.Double(v);
                raw.Byte(l.enabled ? 1u : 0u);
            }
        }
    }

    // Optional: Source Mesh (shared prefix-coded string pool)
    if (features & detail::FeatSourceMesh) {
        std::vector<std::string_view> pool;
        std::unordered_map<std::string_view, std::uint32_t> smap;
        for (const auto i : src_mesh_items) {
            const auto& m = *blueprint.items[i].source_mesh;
            if (smap.try_emplace(m.asset, 0).second) pool.push_back(m.asset);
            if (smap.try_emplace(m.object, 0).second) pool.push_back(m.object);
        }
        std::sort(pool.begin(), pool.end());
        for (std::size_t i = 0; i < pool.size(); ++i) smap[pool[i]] = static_cast<std::uint32_t>(i);
        raw.PrefixStrings(pool);
        raw.DeltaIndices(src_mesh_items);
        for (const auto i : src_mesh_items) {
            const auto& m = *blueprint.items[i].source_mesh;
            raw.VarUint(smap.at(m.asset));
            raw.VarUint(smap.at(m.object));
        }
    }

    // Optional: Terrain Grids (flat/planar + tile dedup + 1mm seam-exact 2D Paeth)
    if (features & detail::FeatTerrain) {
        const std::size_t tc = terrain_items.size();
        raw.budget.Charge(tc, detail::GridBytes);
        raw.DeltaIndices(terrain_items);
        for (const auto i : terrain_items) raw.Byte(static_cast<std::uint8_t>(blueprint.items[i].terrain->columns));
        for (const auto i : terrain_items) raw.Byte(static_cast<std::uint8_t>(blueprint.items[i].terrain->rows));
        for (const auto i : terrain_items) raw.Byte(static_cast<std::uint8_t>(blueprint.items[i].terrain->border));
        for (const auto i : terrain_items) raw.Byte(static_cast<std::uint8_t>(blueprint.items[i].terrain->material_slot));

        // Spacing & UV scale palettes
        auto writeFloatPalette = [&](auto getter) {
            std::vector<float> vals;
            std::unordered_map<std::uint32_t, std::uint32_t> map;
            std::vector<std::uint32_t> idx;
            idx.reserve(tc);
            for (const auto i : terrain_items) {
                const float f = getter(*blueprint.items[i].terrain);
                const auto bits = std::bit_cast<std::uint32_t>(f);
                auto [found, ins] = map.try_emplace(bits, static_cast<std::uint32_t>(vals.size()));
                if (ins) vals.push_back(f);
                idx.push_back(found->second);
            }
            raw.VarUint(vals.size());
            for (const float f : vals) raw.Float(f);
            if (vals.size() > 1) {
                std::int64_t prev = 0;
                for (const auto id : idx) { raw.VarInt(static_cast<std::int64_t>(id) - prev); prev = id; }
            }
        };
        writeFloatPalette([](const Terrain& t) { return t.spacing; });
        writeFloatPalette([](const Terrain& t) { return t.uv_scale; });

        std::vector<std::uint8_t> kinds(tc, 0);
        std::vector<std::int64_t> q0s(tc, 0);
        std::vector<std::pair<std::int64_t, std::int64_t>> planar_slopes;
        std::vector<std::uint32_t> dict_refs;
        Writer residuals;
        struct TileId { std::uint32_t id; bool referenced{}; };
        std::unordered_map<detail::TileView, TileId, detail::TileViewHash> tile_dict;
        std::uint32_t next_dict_id = 0;

        for (std::size_t ti = 0; ti < tc; ++ti) {
            const auto& t = *blueprint.items[terrain_items[ti]].terrain;
            const int w = t.columns + 2 * t.border;
            const int h = t.rows + 2 * t.border;
            const std::size_t sc = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
            raw.budget.Charge(sc, sizeof(float));
            std::vector<std::int64_t> q(sc);
            bool flat = true;
            for (std::size_t k = 0; k < sc; ++k) {
                q[k] = detail::QuantizeTerrain(t.heights[k]);
                if (q[k] != q[0]) flat = false;
            }
            q0s[ti] = q[0];
            if (flat) {
                kinds[ti] = 0;
                continue;
            }
            // Check exact planar surface: q[y, x] == q0 + dx * x + dy * y
            const std::int64_t dx = q[1] - q[0];
            const std::int64_t dy = q[w] - q[0];
            bool planar = true;
            for (int y = 0; y < h && planar; ++y) {
                const std::int64_t row_base = q[0] + dy * y;
                for (int x = 0; x < w; ++x) {
                    if (q[static_cast<std::size_t>(y) * w + x] != row_base + dx * x) { planar = false; break; }
                }
            }
            if (planar) {
                kinds[ti] = 1;
                planar_slopes.emplace_back(dx, dy);
                continue;
            }
            auto [found, ins] = tile_dict.try_emplace(detail::TileView{w, h, t.heights}, TileId{next_dict_id});
            if (!ins) {
                kinds[ti] = 2;
                auto& entry = found->second;
                if (!entry.referenced) {
                    raw.budget.Charge(sc, sizeof(std::uint64_t));
                    entry.referenced = true;
                }
                dict_refs.push_back(entry.id);
                continue;
            }
            ++next_dict_id;
            kinds[ti] = 3;
            Require(raw.bytes.size() + residuals.bytes.size() + sc <= MaximumBytes);
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    if (x == 0 && y == 0) continue;
                    std::int64_t pred = 0;
                    if (x > 0 && y > 0)
                        pred = q[static_cast<std::size_t>(y) * w + (x - 1)] +
                               q[static_cast<std::size_t>(y - 1) * w + x] -
                               q[static_cast<std::size_t>(y - 1) * w + (x - 1)];
                    else if (x > 0) pred = q[static_cast<std::size_t>(y) * w + (x - 1)];
                    else pred = q[static_cast<std::size_t>(y - 1) * w + x];
                    residuals.CompactInt(q[static_cast<std::size_t>(y) * w + x] - pred);
                }
            }
        }
        raw.bytes.insert(raw.bytes.end(), kinds.begin(), kinds.end());
        std::int64_t prev_q0 = 0;
        for (const auto q0 : q0s) { raw.VarInt(q0 - prev_q0); prev_q0 = q0; }
        for (const auto& [dx, dy] : planar_slopes) { raw.VarInt(dx); raw.VarInt(dy); }
        for (const auto ref : dict_refs) raw.VarUint(ref);
        raw.bytes.insert(raw.bytes.end(), residuals.bytes.begin(), residuals.bytes.end());
    }

    // Optional: Terrain Strips (0.1mm 2nd-order delta, with exact-float fallback if needed for Valid())
    if (features & detail::FeatStrip) {
        raw.DeltaIndices(strip_items);
        for (const auto i : strip_items) {
            const auto& t = *blueprint.items[i].terrain;
            raw.budget.Charge(sizeof(Terrain) + t.strip.size() * sizeof(t.strip.front()));
            raw.Byte(static_cast<std::uint8_t>(t.columns));
            raw.Byte(static_cast<std::uint8_t>(t.rows));
            raw.Byte(static_cast<std::uint8_t>(t.border));
            raw.Byte(static_cast<std::uint8_t>(t.material_slot));
            raw.Float(t.uv_scale);
            const bool has_uv = t.strip_uv != std::array<float, 4>{};
            raw.Byte(has_uv ? 1u : 0u);
            if (has_uv) for (const float v : t.strip_uv) raw.Float(v);

            Terrain test = t;
            const std::size_t nr = t.strip.size();
            std::vector<std::array<std::int64_t, 6>> qs(nr);
            for (std::size_t r = 0; r < nr; ++r) {
                for (int c = 0; c < 6; ++c) {
                    qs[r][c] = detail::QuantizeStrip(t.strip[r][c]);
                    test.strip[r][c] = static_cast<float>(static_cast<double>(qs[r][c]) / StripScale);
                }
            }
            if (test.Valid()) {
                raw.Byte(0u);
                for (int c = 0; c < 6; ++c) {
                    std::int64_t p1 = 0, pd = 0;
                    for (std::size_t r = 0; r < nr; ++r) {
                        const std::int64_t d = qs[r][c] - p1;
                        raw.CompactInt(d - pd);
                        pd = d;
                        p1 = qs[r][c];
                    }
                }
            } else {
                raw.Byte(1u);
                for (const auto& row : t.strip) for (const float v : row) raw.Float(v);
            }
        }
    }

    Require(raw.bytes.size() > 0 && raw.bytes.size() <= MaximumBytes);
    raw.budget.Charge(raw.bytes.size());
    const auto packed = detail::CompressLzma2(raw.bytes);
    const bool compressed = packed.size() < raw.bytes.size();
    const auto& body = compressed ? packed : raw.bytes;

    Writer result;
    result.bytes.reserve(HeaderSize + body.size());
    result.bytes.insert(result.bytes.end(), Magic.begin(), Magic.end());
    result.Integer(Version, 2);
    result.Integer(compressed ? 1u : 0u, 2);
    result.Integer(raw.bytes.size(), 4);
    result.Integer(body.size(), 4);
    result.Integer(Checksum(raw.bytes), 4);
    result.bytes.insert(result.bytes.end(), body.begin(), body.end());
    return result.bytes;
}

inline Blueprint Decode(std::span<const std::uint8_t> file, std::uint64_t budget = DecodeMemoryLimit) {
    Require(file.size() >= HeaderSize && file.size() <= MaximumBytes + HeaderSize &&
            std::equal(Magic.begin(), Magic.end(), file.begin()));
    Reader header{file, 8};
    const auto version = header.Integer(2);
    if (version != Version) throw Error{Failure::version};
    const auto codec = header.Integer(2);
    const auto raw_size = header.Integer(4);
    const auto packed_size = header.Integer(4);
    const auto checksum = header.Integer(4);
    Require(codec <= 1 && raw_size > 0 && raw_size <= MaximumBytes && raw_size <= budget && packed_size == file.size() - HeaderSize);

    auto payload = file.subspan(HeaderSize);
    std::vector<std::uint8_t> unpacked;
    if (codec == 1) {
        unpacked = detail::DecompressLzma2(payload, static_cast<std::size_t>(raw_size), budget - raw_size);
        payload = unpacked;
    } else {
        Require(payload.size() == raw_size);
    }
    Require(Checksum(payload) == checksum);

    Reader r{payload, 0, {budget - raw_size}};
    Blueprint result;
    result.world = r.RawString(1024);
    for (auto& axis : result.origin) axis = r.Double();
    Require(Finite(result.origin));

    const auto count_u64 = r.VarUint();
    Require(count_u64 > 0 && count_u64 <= Limits::MaximumSceneItems);
    r.budget.Charge(count_u64, DecodeBudget::ItemBytes);
    const auto features = static_cast<std::uint16_t>(r.Integer(2));
    Require((features & ~detail::FeatAllMask) == 0);

    const auto paths = r.PrefixStrings(static_cast<std::size_t>(count_u64), 512, true);
    for (const auto& p : paths) Require(AssetPath(p));

    if (paths.size() > 1) Require(count_u64 <= r.Remaining());
    if (features & detail::FeatFlags) Require(count_u64 <= r.Remaining());
    const std::size_t n = static_cast<std::size_t>(count_u64);

    std::vector<std::uint32_t> asset_idx(n, 0);
    if (paths.size() > 1) {
        std::uint64_t prev_a = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto cur = static_cast<std::int64_t>(prev_a + static_cast<std::uint64_t>(r.VarInt()));
            Require(cur >= 0 && static_cast<std::size_t>(cur) < paths.size());
            asset_idx[i] = static_cast<std::uint32_t>(cur);
            prev_a = static_cast<std::uint64_t>(cur);
        }
    }

    std::vector<std::uint8_t> flags;
    if (features & detail::FeatFlags) {
        Require(n <= r.Remaining());
        flags.assign(r.bytes.begin() + r.offset, r.bytes.begin() + r.offset + n);
        r.offset += n;
        for (const auto f : flags) Require((f & 0x80u) == 0);
    }

    // Read pose columns before materializing items (checks byte widths before allocating Item vector)
    std::array<std::vector<std::int64_t>, 9> pose_q;
    std::vector<std::uint64_t> col;
    for (int axis = 0; axis < 9; ++axis) {
        detail::ReadTransposedColumn(r, n, col);
        pose_q[axis].resize(n);
        std::uint64_t prev1 = (axis == 6) ? 10000ULL : 0ULL;
        std::uint64_t prev_d = 0;
        for (std::size_t i = 0; i < n; ++i) {
            const auto rv = static_cast<std::uint64_t>(ZigZagDecode(col[i]));
            const std::uint64_t d = (axis < 3) ? (prev_d + rv) : rv;
            const std::uint64_t q = prev1 + d;
            prev_d = d;
            prev1 = q;
            pose_q[axis][i] = static_cast<std::int64_t>(
                (axis >= 7) ? (static_cast<std::uint64_t>(pose_q[6][i]) + q) : q);
        }
    }

    result.items.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        auto& item = result.items[i];
        r.budget.Charge(paths[asset_idx[i]].size());
        item.asset = paths[asset_idx[i]];
        if (!flags.empty()) {
            const auto f = flags[i];
            item.collision = (f & 1u) != 0;
            item.locked = (f & 2u) != 0;
            item.hidden = (f & 4u) != 0;
            item.dry_surface = (f & 8u) != 0;
            item.mirror_axes = static_cast<std::uint8_t>((f >> 4) & 7u);
        } else {
            item.collision = true;
        }
        for (int a = 0; a < 3; ++a) {
            item.pose.position[a] = static_cast<double>(pose_q[a][i]) / PosScale;
            item.pose.rotation[a] = static_cast<double>(pose_q[3 + a][i]) / RotScale;
            item.pose.scale[a] = static_cast<double>(pose_q[6 + a][i]) / SclScale;
        }
        Require(item.pose.Valid());
    }

    // Optional: Groups
    if (features & detail::FeatGroups) {
        const auto palette_count = r.VarUint();
        Require(palette_count <= n && palette_count <= r.Remaining() / 2);
        std::vector<std::vector<std::uint32_t>> palette;
        r.budget.Charge(palette_count, sizeof(palette.front()));
        palette.reserve(static_cast<std::size_t>(palette_count));
        for (std::size_t p = 0; p < palette_count; ++p) {
            const auto len = r.VarUint();
            Require(len >= 1 && len <= Limits::HierarchyDepth + 1 && len <= r.Remaining());
            std::vector<std::uint32_t> entry;
            r.budget.Charge(len, sizeof(std::uint32_t));
            entry.reserve(static_cast<std::size_t>(len));
            for (std::size_t k = 0; k < len; ++k) {
                const auto id = r.VarUint();
                Require(id >= 1 && id <= Limits::GroupId);
                entry.push_back(static_cast<std::uint32_t>(id));
            }
            palette.push_back(std::move(entry));
        }
        if (!palette.empty()) {
            Require(n <= r.Remaining());
            std::uint64_t prev_g = 0;
            for (std::size_t i = 0; i < n; ++i) {
                const auto cur = static_cast<std::int64_t>(prev_g + static_cast<std::uint64_t>(r.VarInt()));
                Require(cur >= 0 && static_cast<std::size_t>(cur) <= palette.size());
                prev_g = static_cast<std::uint64_t>(cur);
                if (cur > 0) {
                    const auto& entry = palette[static_cast<std::size_t>(cur - 1)];
                    result.items[i].group = entry[0];
                    r.budget.Charge(entry.size() - 1, sizeof(std::uint32_t));
                    if (entry.size() > 1) result.items[i].subgroups.assign(entry.begin() + 1, entry.end());
                }
            }
        }
        const auto names_count = r.VarUint();
        Require(names_count <= r.Remaining() / 3);
        r.budget.Charge(names_count, DecodeBudget::NameBytes);
        for (std::size_t k = 0; k < names_count; ++k) {
            const auto id = r.VarUint();
            Require(id >= 1 && id <= Limits::GroupId);
            auto name = r.RawString(128);
            Require(result.group_names.emplace(static_cast<std::uint32_t>(id), std::move(name)).second);
        }
    }

    // Optional: Custom Data
    if (features & detail::FeatCustomData) {
        const auto palette_count = r.VarUint();
        Require(palette_count >= 1 && palette_count <= n && palette_count <= r.Remaining() / 5);
        std::vector<std::vector<float>> palette;
        r.budget.Charge(palette_count, sizeof(palette.front()));
        palette.reserve(static_cast<std::size_t>(palette_count));
        for (std::size_t p = 0; p < palette_count; ++p) {
            const auto len = r.VarUint();
            Require(len >= 1 && len <= MaxCustomDataFloats && len <= r.Remaining() / sizeof(float));
            r.budget.Charge(len, sizeof(float));
            std::vector<float> vals(static_cast<std::size_t>(len));
            for (auto& f : vals) { f = r.Float(); Require(std::isfinite(f)); }
            NormalizeCustomData(vals);
            Require(!vals.empty());
            palette.push_back(std::move(vals));
        }
        const auto indices = r.DeltaIndices(n);
        for (const auto idx : indices) {
            const std::size_t pid = palette.size() > 1 ? static_cast<std::size_t>(r.VarUint()) : 0;
            Require(pid < palette.size());
            r.budget.Charge(palette[pid].size(), sizeof(float));
            result.items[idx].custom_data = palette[pid];
        }
    }

    // Optional: Point Lights
    if (features & detail::FeatLights) {
        const auto indices = r.DeltaIndices(n);
        Require(indices.size() <= r.Remaining() / (8 * sizeof(double) + 1));
        for (const auto idx : indices) {
            PointLightSettings l;
            l.intensity = r.Double();
            l.radius = r.Double();
            for (auto& v : l.color) v = r.Double();
            for (auto& v : l.offset) v = r.Double();
            const auto f = r.Byte();
            Require(f <= 3u);
            l.enabled = (f & 1u) != 0;
            l.shadows = (f & 2u) != 0;
            Require(ValidPointLight(l));
            result.items[idx].light = l;
        }
    }

    // Optional: Furniture
    if (features & detail::FeatFurniture) {
        const auto fpaths = r.PrefixStrings(n, 512, true);
        for (const auto& p : fpaths) Require(FurnitureClassPath(p));
        const auto indices = r.DeltaIndices(n);
        for (const auto idx : indices) {
            const std::size_t pid = fpaths.size() > 1 ? static_cast<std::size_t>(r.VarUint()) : 0;
            Require(pid < fpaths.size());
            r.budget.Charge(fpaths[pid].size());
            result.items[idx].furniture_class = fpaths[pid];
        }
    }

    // Optional: Source Lights
    if (features & detail::FeatSourceLights) {
        const auto pool = r.PrefixStrings(MaximumBytes / 2, 1024, true);
        const auto indices = r.DeltaIndices(n);
        for (const auto idx : indices) {
            const auto lc = r.Byte();
            Require(lc >= 1 && lc <= MaxSourceLights);
            r.budget.Charge(lc, sizeof(LightSource));
            auto& dst = result.items[idx].source_lights;
            dst.reserve(lc);
            for (unsigned k = 0; k < lc; ++k) {
                const auto aid = r.VarUint(), oid = r.VarUint();
                Require(aid < pool.size() && oid < pool.size());
                r.budget.Charge(pool[aid].size() + pool[oid].size());
                LightSource l;
                l.asset = pool[static_cast<std::size_t>(aid)];
                l.object = pool[static_cast<std::size_t>(oid)];
                for (auto& v : l.offset) v = r.Double();
                for (auto& v : l.rotation) v = r.Double();
                const auto en = r.Byte();
                Require(en <= 1u);
                l.enabled = en != 0;
                Require(ValidLightSource(l));
                dst.push_back(std::move(l));
            }
        }
    }

    // Optional: Source Mesh
    if (features & detail::FeatSourceMesh) {
        const auto pool = r.PrefixStrings(MaximumBytes / 2, 1024, true);
        const auto indices = r.DeltaIndices(n);
        for (const auto idx : indices) {
            const auto aid = r.VarUint(), oid = r.VarUint();
            Require(aid < pool.size() && oid < pool.size());
            r.budget.Charge(pool[aid].size() + pool[oid].size());
            MeshSource m{pool[static_cast<std::size_t>(aid)], pool[static_cast<std::size_t>(oid)]};
            Require(ValidMeshSource(m));
            result.items[idx].source_mesh = std::move(m);
        }
    }

    // Optional: Terrain Grids
    if (features & detail::FeatTerrain) {
        const auto indices = r.DeltaIndices(n);
        const std::size_t tc = indices.size();
        Require(tc * 5 <= r.Remaining());
        r.budget.Charge(tc, detail::GridBytes);
        std::vector<std::uint8_t> cols(tc), rows(tc), borders(tc), slots(tc);
        std::memcpy(cols.data(), r.bytes.data() + r.offset, tc); r.offset += tc;
        std::memcpy(rows.data(), r.bytes.data() + r.offset, tc); r.offset += tc;
        std::memcpy(borders.data(), r.bytes.data() + r.offset, tc); r.offset += tc;
        std::memcpy(slots.data(), r.bytes.data() + r.offset, tc); r.offset += tc;

        auto readFloatPalette = [&]() {
            const auto pc = r.VarUint();
            Require(pc >= 1 && pc <= tc && pc <= r.Remaining() / sizeof(float));
            std::vector<float> vals(static_cast<std::size_t>(pc));
            for (auto& f : vals) f = r.Float();
            std::vector<float> out(tc, vals[0]);
            if (pc > 1) {
                std::uint64_t prev = 0;
                for (std::size_t i = 0; i < tc; ++i) {
                    const auto cur = prev + static_cast<std::uint64_t>(r.VarInt());
                    Require(cur < pc);
                    out[i] = vals[static_cast<std::size_t>(cur)];
                    prev = cur;
                }
            }
            return out;
        };
        const auto spacings = readFloatPalette();
        const auto uvs = readFloatPalette();

        Require(tc <= r.Remaining());
        std::vector<std::uint8_t> kinds(tc);
        std::memcpy(kinds.data(), r.bytes.data() + r.offset, tc);
        r.offset += tc;

        std::size_t n_planar = 0, n_dict = 0;
        for (const auto k : kinds) {
            Require(k <= 3u);
            if (k == 1u) ++n_planar;
            else if (k == 2u) ++n_dict;
        }
        std::vector<std::int64_t> q0s(tc);
        std::uint64_t prev_q0 = 0;
        for (std::size_t i = 0; i < tc; ++i) {
            prev_q0 += static_cast<std::uint64_t>(r.VarInt());
            q0s[i] = static_cast<std::int64_t>(prev_q0);
        }

        std::vector<std::pair<std::int64_t, std::int64_t>> planar_slopes(n_planar);
        for (auto& [dx, dy] : planar_slopes) { dx = r.VarInt(); dy = r.VarInt(); }

        const auto unique_tiles = std::count(kinds.begin(), kinds.end(), 3u);
        std::vector<std::uint8_t> referenced(unique_tiles);
        std::vector<std::uint32_t> dict_refs(n_dict);
        for (auto& ref : dict_refs) {
            const auto v = r.VarUint();
            Require(v < referenced.size());
            ref = static_cast<std::uint32_t>(v);
            referenced[ref] = 1;
        }

        std::vector<detail::TileOffsets> dict;
        dict.reserve(referenced.size());
        std::size_t p_cursor = 0, d_cursor = 0, total_samples = 0;
        for (std::size_t ti = 0; ti < tc; ++ti) {
            auto t = std::make_shared<Terrain>();
            t->columns = cols[ti];
            t->rows = rows[ti];
            t->border = borders[ti];
            t->material_slot = slots[ti];
            t->spacing = spacings[ti];
            t->uv_scale = uvs[ti];
            Require(t->ValidDimensions());
            const int w = t->columns + 2 * t->border;
            const int h = t->rows + 2 * t->border;
            const std::size_t sc = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
            total_samples += sc;
            Require(total_samples <= MaximumBytes / 2);
            r.budget.Charge(sc, sizeof(float));
            t->heights.resize(sc);

            const std::uint64_t q0u = static_cast<std::uint64_t>(q0s[ti]);
            if (kinds[ti] == 0u) {
                const float z = static_cast<float>(static_cast<double>(q0s[ti]) / TerrainScale);
                std::fill(t->heights.begin(), t->heights.end(), z);
            } else if (kinds[ti] == 1u) {
                const auto [dx, dy] = planar_slopes[p_cursor++];
                const auto dxu = static_cast<std::uint64_t>(dx);
                const auto dyu = static_cast<std::uint64_t>(dy);
                for (int y = 0; y < h; ++y) {
                    const std::uint64_t row_base = q0u + dyu * static_cast<std::uint64_t>(y);
                    for (int x = 0; x < w; ++x)
                        t->heights[static_cast<std::size_t>(y) * w + x] = static_cast<float>(
                            static_cast<double>(static_cast<std::int64_t>(row_base + dxu * static_cast<std::uint64_t>(x))) / TerrainScale);
                }
            } else if (kinds[ti] == 2u) {
                const auto ref = dict_refs[d_cursor++];
                Require(ref < dict.size() && dict[ref].w == w && dict[ref].h == h);
                const auto& rel = dict[ref].rel;
                for (std::size_t k = 0; k < sc; ++k)
                    t->heights[k] = static_cast<float>(
                        static_cast<double>(static_cast<std::int64_t>(q0u + static_cast<std::uint64_t>(rel[k]))) / TerrainScale);
            } else {
                Require(sc - 1 <= r.Remaining());
                const bool keep = referenced[dict.size()] != 0;
                if (keep) r.budget.Charge(sc, sizeof(std::uint64_t));
                std::vector<std::uint64_t> qu(sc);
                qu[0] = q0u;
                for (int y = 0; y < h; ++y) {
                    for (int x = 0; x < w; ++x) {
                        if (x == 0 && y == 0) continue;
                        std::uint64_t pred = 0;
                        if (x > 0 && y > 0)
                            pred = qu[static_cast<std::size_t>(y) * w + (x - 1)] +
                                   qu[static_cast<std::size_t>(y - 1) * w + x] -
                                   qu[static_cast<std::size_t>(y - 1) * w + (x - 1)];
                        else if (x > 0) pred = qu[static_cast<std::size_t>(y) * w + (x - 1)];
                        else pred = qu[static_cast<std::size_t>(y - 1) * w + x];
                        qu[static_cast<std::size_t>(y) * w + x] = pred + static_cast<std::uint64_t>(r.CompactInt());
                    }
                }
                auto& entry = dict.emplace_back();
                for (std::size_t k = 0; k < sc; ++k) {
                    t->heights[k] = static_cast<float>(static_cast<double>(static_cast<std::int64_t>(qu[k])) / TerrainScale);
                    if (keep) qu[k] -= q0u;
                }
                if (keep) entry = {w, h, std::move(qu)};
            }
            result.items[indices[ti]].terrain = std::move(t);
            Require(ValidTerrainItem(result.items[indices[ti]]));
        }
    }

    // Optional: Terrain Strips
    if (features & detail::FeatStrip) {
        const auto indices = r.DeltaIndices(n);
        for (const auto idx : indices) {
            Require(!result.items[idx].terrain);
            auto t = std::make_shared<Terrain>();
            t->columns = r.Byte();
            t->rows = r.Byte();
            t->border = r.Byte();
            t->material_slot = r.Byte();
            t->spacing = 1;
            t->uv_scale = r.Float();
            const auto has_uv = r.Byte();
            Require(has_uv <= 1u);
            if (has_uv) for (auto& v : t->strip_uv) v = r.Float();
            Require(t->ValidDimensions());
            const std::size_t nr = static_cast<std::size_t>(t->rows + 2 * t->border);
            r.budget.Charge(sizeof(Terrain) + nr * sizeof(t->strip.front()));
            t->strip.resize(nr);
            const auto mode = r.Byte();
            Require(mode <= 1u);
            if (mode == 0u) {
                for (int c = 0; c < 6; ++c) {
                    std::uint64_t p1 = 0, pd = 0;
                    for (std::size_t row = 0; row < nr; ++row) {
                        const std::uint64_t d = pd + static_cast<std::uint64_t>(r.CompactInt());
                        const std::uint64_t q = p1 + d;
                        pd = d;
                        p1 = q;
                        t->strip[row][c] = static_cast<float>(static_cast<double>(static_cast<std::int64_t>(q)) / StripScale);
                    }
                }
            } else {
                Require(nr * 6 <= r.Remaining() / sizeof(float));
                for (auto& row : t->strip) for (auto& v : row) v = r.Float();
            }
            result.items[idx].terrain = std::move(t);
            Require(ValidTerrainItem(result.items[idx]));
        }
    }

    Require(r.offset == r.bytes.size());
    return result;
}
} // namespace blueprint_file
} // namespace creative_mode
