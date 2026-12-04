#pragma once
#include "model.hpp"
#include <Windows.h>
#include <compressapi.h>
#include <bit>
#include <span>

namespace creative_mode {
struct Blueprint {
    std::vector<Item> items;
    Vector origin{};
    std::string world;
    bool world_coordinates{true};
    GroupNames group_names;
    Pose LocalPose(std::size_t index) const {
        auto pose = items[index].pose;
        if (world_coordinates) for (std::size_t axis = 0; axis < 3; ++axis) pose.position[axis] -= origin[axis];
        return pose;
    }
};

namespace blueprint_file {
inline constexpr std::array<std::uint8_t,8> Magic{'A','N','O','B','P','\r','\n',0x1a};
inline constexpr std::size_t HeaderSize = 24, MaximumBytes = 1024*1024;
enum class Failure { invalid, version, compression };
struct Error { Failure reason; };
inline void Require(bool condition) { if (!condition) throw Error{Failure::invalid}; }
inline std::uint32_t Checksum(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = ~0u;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u-(crc&1)));
    }
    return ~crc;
}
struct Writer {
    std::vector<std::uint8_t> bytes;
    void Integer(std::uint64_t value,unsigned size) {
        for (unsigned i = 0; i < size; ++i) bytes.push_back(static_cast<std::uint8_t>(value >> (8*i)));
    }
    void Double(double value) { Integer(std::bit_cast<std::uint64_t>(value),8); }
};
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t offset{};
    std::uint64_t Integer(unsigned size) {
        Require(size <= bytes.size()-offset);
        std::uint64_t result{};
        for (unsigned i = 0; i < size; ++i) result |= std::uint64_t{bytes[offset++]} << (8*i);
        return result;
    }
    double Double() { return std::bit_cast<double>(Integer(8)); }
    std::string Path() {
        const auto length = Integer(2); Require(length <= 512 && length <= bytes.size()-offset);
        std::string path(reinterpret_cast<const char*>(bytes.data()+offset),static_cast<std::size_t>(length));
        offset += length; Require(AssetPath(path)); return path;
    }
};
struct Compressor {
    COMPRESSOR_HANDLE handle{};
    Compressor() { if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF,nullptr,&handle)) throw Error{Failure::compression}; }
    ~Compressor() { CloseCompressor(handle); }
};
struct Decompressor {
    DECOMPRESSOR_HANDLE handle{};
    Decompressor() { if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF,nullptr,&handle)) throw Error{Failure::compression}; }
    ~Decompressor() { CloseDecompressor(handle); }
};
// v2 stores world poses; v3 additionally preserves group paths and names.
inline std::vector<std::uint8_t> Encode(const Blueprint& blueprint) {
    Require(!blueprint.items.empty() && blueprint.items.size() <= MaximumItems && blueprint.world_coordinates && Finite(blueprint.origin) && !blueprint.world.empty() && blueprint.world.size() <= 1024);
    std::vector<std::string_view> paths;
    std::vector<std::uint16_t> indices;
    for (const auto& item : blueprint.items) {
        Require(AssetPath(item.asset) && item.pose.Valid());
        auto found = std::find(paths.begin(),paths.end(),item.asset);
        if (found == paths.end()) { paths.push_back(item.asset); indices.push_back(static_cast<std::uint16_t>(paths.size()-1)); }
        else indices.push_back(static_cast<std::uint16_t>(found-paths.begin()));
    }
    Writer raw; raw.bytes.reserve(paths.size()*64+blueprint.items.size()*32);
    raw.Integer(blueprint.world.size(),2); raw.bytes.insert(raw.bytes.end(),blueprint.world.begin(),blueprint.world.end());
    for (const auto axis : blueprint.origin) raw.Double(axis);
    raw.Integer(paths.size(),2); raw.Integer(blueprint.items.size(),2);
    for (const auto path : paths) { raw.Integer(path.size(),2); raw.bytes.insert(raw.bytes.end(),path.begin(),path.end()); }
    for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
        const auto& item = blueprint.items[i]; const auto& p = item.pose;
        const std::array values{p.position[0],p.position[1],p.position[2],p.rotation[0],p.rotation[1],p.rotation[2],p.scale[0],p.scale[1],p.scale[2]};
        std::uint16_t mask = item.collision ? 1u<<9 : 0;
        for (unsigned n = 0; n < values.size(); ++n) if (values[n] != (n < 6 ? 0.0 : 1.0)) mask |= 1u<<n;
        raw.Integer(indices[i],2); raw.Integer(mask,2);
        for (unsigned n = 0; n < values.size(); ++n) if (mask&(1u<<n)) raw.Double(values[n]);
    }
    const bool grouped = !blueprint.group_names.empty() || std::any_of(blueprint.items.begin(),blueprint.items.end(),[](const auto& item) { return item.group || !item.subgroups.empty(); });
    if (grouped) {
        for (const auto& item : blueprint.items) {
            Require(item.group <= MaximumGroups && item.subgroups.size() <= MaximumItems && (item.group || item.subgroups.empty()));
            raw.Integer(item.group,2); raw.Integer(item.subgroups.size(),2);
            for (const auto id : item.subgroups) { Require(id && id <= MaximumGroups); raw.Integer(id,2); }
        }
        Require(blueprint.group_names.size() <= MaximumGroups); raw.Integer(blueprint.group_names.size(),2);
        for (const auto& [id,name] : blueprint.group_names) {
            Require(id && id <= MaximumGroups && !name.empty() && name.size() <= 128 && name.find('\0') == std::string::npos);
            raw.Integer(id,2); raw.Integer(name.size(),2); raw.bytes.insert(raw.bytes.end(),name.begin(),name.end());
        }
    }
    Require(raw.bytes.size() <= MaximumBytes);
    Compressor compressor; SIZE_T size{};
    static_cast<void>(Compress(compressor.handle,raw.bytes.data(),raw.bytes.size(),nullptr,0,&size));
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) throw Error{Failure::compression};
    std::vector<std::uint8_t> packed(size);
    if (!Compress(compressor.handle,raw.bytes.data(),raw.bytes.size(),packed.data(),packed.size(),&size)) throw Error{Failure::compression};
    packed.resize(size);
    const bool compressed = packed.size() < raw.bytes.size();
    const auto& body = compressed ? packed : raw.bytes;
    Writer result; result.bytes.insert(result.bytes.end(),Magic.begin(),Magic.end());
    result.Integer(grouped ? 3 : 2,2); result.Integer(compressed ? 1 : 0,2); result.Integer(raw.bytes.size(),4);
    result.Integer(body.size(),4); result.Integer(Checksum(raw.bytes),4);
    result.bytes.insert(result.bytes.end(),body.begin(),body.end()); return result.bytes;
}
inline Blueprint Decode(std::span<const std::uint8_t> file) {
    Require(file.size() >= HeaderSize && file.size() <= MaximumBytes+HeaderSize && std::equal(Magic.begin(),Magic.end(),file.begin()));
    Reader header{file,8};
    const auto version = header.Integer(2);
    if (version != 1 && version != 2 && version != 3) throw Error{Failure::version};
    const auto codec = header.Integer(2), raw_size = header.Integer(4), packed_size = header.Integer(4), checksum = header.Integer(4);
    Require(codec <= 1 && raw_size >= 4 && raw_size <= MaximumBytes && packed_size == file.size()-HeaderSize);
    auto payload = file.subspan(HeaderSize); std::vector<std::uint8_t> unpacked;
    if (codec == 1) {
        unpacked.resize(static_cast<std::size_t>(raw_size)); Decompressor decompressor; SIZE_T size{};
        Require(Decompress(decompressor.handle,payload.data(),payload.size(),unpacked.data(),unpacked.size(),&size) && size == raw_size);
        payload = unpacked;
    } else Require(payload.size() == raw_size);
    Require(Checksum(payload) == checksum);
    Blueprint result; result.world_coordinates = version >= 2;
    Reader reader{payload};
    if (version >= 2) {
        const auto length = reader.Integer(2); Require(length <= 1024 && length <= payload.size()-reader.offset);
        result.world.assign(reinterpret_cast<const char*>(payload.data()+reader.offset),static_cast<std::size_t>(length)); reader.offset += length;
        for (auto& axis : result.origin) axis = reader.Double();
        Require(Finite(result.origin) && !result.world.empty() && result.world.find('\0') == std::string::npos);
    }
    const auto paths_count = reader.Integer(2), count = reader.Integer(2);
    Require(count > 0 && count <= MaximumItems && paths_count > 0 && paths_count <= count);
    std::vector<std::string> paths; paths.reserve(static_cast<std::size_t>(paths_count));
    for (std::size_t i = 0; i < paths_count; ++i) paths.push_back(reader.Path());
    result.items.reserve(static_cast<std::size_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = reader.Integer(2), mask = reader.Integer(2); Require(index < paths.size() && mask < (1u<<10));
        Item item; item.asset = paths[static_cast<std::size_t>(index)]; item.collision = (mask&(1u<<9)) != 0;
        const std::array<Vector*,3> vectors{&item.pose.position,&item.pose.rotation,&item.pose.scale};
        for (unsigned n = 0; n < 9; ++n) if (mask&(std::uint64_t{1}<<n)) (*vectors[n/3])[n%3] = reader.Double();
        Require(item.pose.Valid()); result.items.push_back(std::move(item));
    }
    if (version == 3) {
        for (auto& item : result.items) {
            item.group = static_cast<std::uint32_t>(reader.Integer(2)); const auto depth = reader.Integer(2);
            Require(item.group <= MaximumGroups && depth <= MaximumItems && (item.group || !depth));
            for (std::size_t i = 0; i < depth; ++i) { const auto id = reader.Integer(2); Require(id && id <= MaximumGroups); item.subgroups.push_back(static_cast<std::uint32_t>(id)); }
        }
        const auto count_names = reader.Integer(2); Require(count_names <= MaximumGroups);
        for (std::size_t i = 0; i < count_names; ++i) {
            const auto id = reader.Integer(2),length = reader.Integer(2);
            Require(id && id <= MaximumGroups && length && length <= 128 && length <= payload.size()-reader.offset);
            std::string name(reinterpret_cast<const char*>(payload.data()+reader.offset),static_cast<std::size_t>(length)); reader.offset += length;
            Require(name.find('\0') == std::string::npos && result.group_names.emplace(static_cast<std::uint32_t>(id),std::move(name)).second);
        }
    }
    Require(reader.offset == payload.size()); return result;
}
}
}
