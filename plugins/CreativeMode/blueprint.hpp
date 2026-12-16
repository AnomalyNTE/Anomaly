#pragma once
#include <unordered_map>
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
    GroupNames group_names;
    Pose LocalPose(std::size_t index) const {
        auto pose = items[index].pose;
        for (std::size_t axis = 0; axis < 3; ++axis) pose.position[axis] -= origin[axis];
        return pose;
    }
};

namespace blueprint_file {
inline constexpr std::array<std::uint8_t,8> Magic{'A','N','O','B','P','\r','\n',0x1a};
inline constexpr std::size_t HeaderSize = 24, MaximumBytes = Limits::LayoutBytes;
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
    void Float(float value) { Integer(std::bit_cast<std::uint32_t>(value),4); }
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
    float Float() { return std::bit_cast<float>(static_cast<std::uint32_t>(Integer(4))); }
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
// v4 is section-based: adding an optional section does not alter the object
// records. Counts, asset indices and group IDs always use 32-bit wire fields.
enum class Section : std::uint32_t { scene = 1,assets = 2,objects = 3,groups = 4,locks = 5,hidden = 6,custom_data = 7,mirrors = 8,lights = 9,furniture = 10,source_lights = 11,source_mesh = 12 };
inline void AppendSection(Writer& output,Section kind,const Writer& body) {
    Require(body.bytes.size() <= MaximumBytes);
    output.Integer(static_cast<std::uint32_t>(kind),4); output.Integer(body.bytes.size(),4);
    output.bytes.insert(output.bytes.end(),body.bytes.begin(),body.bytes.end());
}
inline std::vector<std::uint8_t> Encode(const Blueprint& blueprint) {
    Require(!blueprint.items.empty() && blueprint.items.size() <= Limits::MaximumSceneItems && Finite(blueprint.origin) &&
        !blueprint.world.empty() && blueprint.world.size() <= 1024);
    std::vector<std::string_view> paths; std::vector<std::uint32_t> indices;
    std::unordered_map<std::string_view,std::uint32_t> path_indices;
    for (const auto& item : blueprint.items) {
        Require(AssetPath(item.asset) && item.pose.Valid() && (!item.light || ValidPointLight(*item.light)) &&
            (item.furniture_class.empty() || FurnitureClassPath(item.furniture_class)) && item.source_lights.size() <= MaxSourceLights &&
            std::all_of(item.source_lights.begin(),item.source_lights.end(),ValidLightSource) && (!item.source_mesh || ValidMeshSource(*item.source_mesh)));
        auto [found,inserted] = path_indices.try_emplace(item.asset,static_cast<std::uint32_t>(paths.size()));
        if (inserted) paths.push_back(item.asset);
        indices.push_back(found->second);
    }
    Writer raw,scene,assets,objects;
    scene.Integer(blueprint.world.size(),2); scene.bytes.insert(scene.bytes.end(),blueprint.world.begin(),blueprint.world.end());
    for (const auto axis : blueprint.origin) scene.Double(axis);
    AppendSection(raw,Section::scene,scene);
    assets.Integer(paths.size(),4);
    for (const auto path : paths) { assets.Integer(path.size(),2); assets.bytes.insert(assets.bytes.end(),path.begin(),path.end()); }
    AppendSection(raw,Section::assets,assets);
    objects.Integer(blueprint.items.size(),4);
    for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
        const auto& item = blueprint.items[i]; const auto& p = item.pose;
        const std::array values{p.position[0],p.position[1],p.position[2],p.rotation[0],p.rotation[1],p.rotation[2],p.scale[0],p.scale[1],p.scale[2]};
        std::uint16_t mask = item.collision ? 1u<<9 : 0;
        for (unsigned n = 0; n < values.size(); ++n) if (values[n] != (n < 6 ? 0.0 : 1.0)) mask |= 1u<<n;
        objects.Integer(indices[i],4); objects.Integer(mask,2);
        for (unsigned n = 0; n < values.size(); ++n) if (mask&(1u<<n)) objects.Double(values[n]);
    }
    AppendSection(raw,Section::objects,objects);
    const auto grouped = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const auto& item) { return item.group || !item.subgroups.empty(); });
    if (grouped || !blueprint.group_names.empty()) {
        Writer groups; groups.Integer(static_cast<std::uint64_t>(grouped),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
            const auto& item = blueprint.items[i]; if (!item.group && item.subgroups.empty()) continue;
            Require(item.group && item.subgroups.size() <= Limits::HierarchyDepth);
            groups.Integer(i,4); groups.Integer(item.group,4); groups.Integer(item.subgroups.size(),4);
            for (const auto id : item.subgroups) { Require(id); groups.Integer(id,4); }
        }
        groups.Integer(blueprint.group_names.size(),4);
        for (const auto& [id,name] : blueprint.group_names) {
            Require(id && !name.empty() && name.size() <= 128 && name.find('\0') == std::string::npos);
            groups.Integer(id,4); groups.Integer(name.size(),2); groups.bytes.insert(groups.bytes.end(),name.begin(),name.end());
        }
        AppendSection(raw,Section::groups,groups);
    }
    const auto locked_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const auto& item) { return item.locked; });
    if (locked_count) {
        Writer locks; locks.Integer(static_cast<std::uint64_t>(locked_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) if (blueprint.items[i].locked) locks.Integer(i,4);
        AppendSection(raw,Section::locks,locks);
    }
    const auto hidden_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const auto& item) { return item.hidden; });
    if (hidden_count) {
        Writer hidden; hidden.Integer(static_cast<std::uint64_t>(hidden_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) if (blueprint.items[i].hidden) hidden.Integer(i,4);
        AppendSection(raw,Section::hidden,hidden);
    }
    Writer mirrors;
    for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
        const auto axes = blueprint.items[i].mirror_axes;
        if (!axes) continue;
        Require(axes <= 7);
        mirrors.Integer(i,4);
        mirrors.Integer(axes,1);
    }
    if (!mirrors.bytes.empty()) AppendSection(raw,Section::mirrors,mirrors);
    std::vector<std::pair<std::uint32_t,std::vector<float>>> cdata_records;
    for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
        auto cd = blueprint.items[i].custom_data;
        Require(ValidCustomData(cd));
        NormalizeCustomData(cd);
        if (!cd.empty()) cdata_records.emplace_back(static_cast<std::uint32_t>(i),std::move(cd));
    }
    if (!cdata_records.empty()) {
        Writer cdata;
        cdata.Integer(cdata_records.size(),4);
        for (const auto& [item_index,values] : cdata_records) {
            cdata.Integer(item_index,4);
            cdata.Integer(values.size(),2);
            for (const float v : values) cdata.Float(v);
        }
        AppendSection(raw,Section::custom_data,cdata);
    }
    const auto light_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const Item& item) { return item.light.has_value(); });
    if (light_count) {
        // uint32 count; each record is uint32 item index, eight IEEE-754 binary64
        // values (intensity, radius, RGB, local XYZ), then uint8 flags.
        // Flag bit 0 enables the light and bit 1 enables shadows.
        Writer lights; lights.Integer(static_cast<std::uint64_t>(light_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) if (const auto& light = blueprint.items[i].light) {
            lights.Integer(i,4); lights.Double(light->intensity); lights.Double(light->radius);
            for (const auto value : light->color) lights.Double(value);
            for (const auto value : light->offset) lights.Double(value);
            lights.Integer((light->enabled ? 1u : 0u)|(light->shadows ? 2u : 0u),1);
        }
        AppendSection(raw,Section::lights,lights);
    }
    const auto furniture_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const Item& item) { return !item.furniture_class.empty(); });
    if (furniture_count) {
        // uint32 count; each record is uint32 item index, uint16 UTF-8 byte
        // length, then the top-level generated class path bytes.
        Writer furniture; furniture.Integer(static_cast<std::uint64_t>(furniture_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
            const auto& path = blueprint.items[i].furniture_class;
            if (path.empty()) continue;
            furniture.Integer(i,4); furniture.Integer(path.size(),2);
            furniture.bytes.insert(furniture.bytes.end(),path.begin(),path.end());
        }
        AppendSection(raw,Section::furniture,furniture);
    }
    const auto source_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const Item& item) { return !item.source_lights.empty(); });
    if (source_count) {
        // uint32 item count; each item has a uint32 index and uint8 source count.
        // Each source stores two uint16-length UTF-8 paths, six binary64 local
        // transform values, and one enabled byte (0 or 1).
        Writer sources; sources.Integer(static_cast<std::uint64_t>(source_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) {
            const auto& lights = blueprint.items[i].source_lights;
            if (lights.empty()) continue;
            sources.Integer(i,4); sources.Integer(lights.size(),1);
            for (const auto& light : lights) {
                for (const auto* path : {&light.asset,&light.object}) {
                    sources.Integer(path->size(),2); sources.bytes.insert(sources.bytes.end(),path->begin(),path->end());
                }
                for (const auto value : light.offset) sources.Double(value);
                for (const auto value : light.rotation) sources.Double(value);
                sources.Integer(light.enabled ? 1 : 0,1);
            }
        }
        AppendSection(raw,Section::source_lights,sources);
    }
    const auto mesh_count = std::count_if(blueprint.items.begin(),blueprint.items.end(),[](const Item& item) { return item.source_mesh.has_value(); });
    if (mesh_count) {
        // uint32 count; each record has a uint32 item index and two
        // uint16-length UTF-8 paths identifying the original mesh component.
        Writer meshes; meshes.Integer(static_cast<std::uint64_t>(mesh_count),4);
        for (std::size_t i = 0; i < blueprint.items.size(); ++i) if (const auto& mesh = blueprint.items[i].source_mesh) {
            meshes.Integer(i,4);
            for (const auto* path : {&mesh->asset,&mesh->object}) {
                meshes.Integer(path->size(),2); meshes.bytes.insert(meshes.bytes.end(),path->begin(),path->end());
            }
        }
        AppendSection(raw,Section::source_mesh,meshes);
    }
    Require(raw.bytes.size() <= MaximumBytes);
    Compressor compressor; SIZE_T size{};
    static_cast<void>(Compress(compressor.handle,raw.bytes.data(),raw.bytes.size(),nullptr,0,&size));
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) throw Error{Failure::compression};
    std::vector<std::uint8_t> packed(size);
    if (!Compress(compressor.handle,raw.bytes.data(),raw.bytes.size(),packed.data(),packed.size(),&size)) throw Error{Failure::compression};
    packed.resize(size);
    const bool compressed = packed.size() < raw.bytes.size(); const auto& body = compressed ? packed : raw.bytes;
    Writer result; result.bytes.insert(result.bytes.end(),Magic.begin(),Magic.end());
    result.Integer(4,2); result.Integer(compressed ? 1 : 0,2); result.Integer(raw.bytes.size(),4);
    result.Integer(body.size(),4); result.Integer(Checksum(raw.bytes),4);
    result.bytes.insert(result.bytes.end(),body.begin(),body.end()); return result.bytes;
}
inline Blueprint Decode(std::span<const std::uint8_t> file) {
    Require(file.size() >= HeaderSize && file.size() <= MaximumBytes+HeaderSize && std::equal(Magic.begin(),Magic.end(),file.begin()));
    Reader header{file,8}; if (header.Integer(2) != 4) throw Error{Failure::version};
    const auto codec = header.Integer(2),raw_size = header.Integer(4),packed_size = header.Integer(4),checksum = header.Integer(4);
    Require(codec <= 1 && raw_size && raw_size <= MaximumBytes && packed_size == file.size()-HeaderSize);
    auto payload = file.subspan(HeaderSize); std::vector<std::uint8_t> unpacked;
    if (codec == 1) {
        unpacked.resize(static_cast<std::size_t>(raw_size)); Decompressor decompressor; SIZE_T size{};
        Require(Decompress(decompressor.handle,payload.data(),payload.size(),unpacked.data(),unpacked.size(),&size) && size == raw_size);
        payload = unpacked;
    } else Require(payload.size() == raw_size);
    Require(Checksum(payload) == checksum);
    std::array<std::span<const std::uint8_t>,12> sections; Reader directory{payload};
    while (directory.offset < payload.size()) {
        const auto kind = directory.Integer(4),length = directory.Integer(4);
        Require(length <= payload.size()-directory.offset);
        if (kind >= 1 && kind <= sections.size()) {
            auto& section = sections[static_cast<std::size_t>(kind-1)]; Require(section.empty() && length);
            section = payload.subspan(directory.offset,static_cast<std::size_t>(length));
        }
        directory.offset += static_cast<std::size_t>(length);
    }
    Require(!sections[0].empty() && !sections[1].empty() && !sections[2].empty());
    Blueprint result;
    Reader scene{sections[0]}; const auto world_length = scene.Integer(2); Require(world_length && world_length <= 1024 && world_length <= scene.bytes.size()-scene.offset);
    result.world.assign(reinterpret_cast<const char*>(scene.bytes.data()+scene.offset),static_cast<std::size_t>(world_length)); scene.offset += static_cast<std::size_t>(world_length);
    for (auto& axis : result.origin) axis = scene.Double();
    Require(Finite(result.origin) && result.world.find('\0') == std::string::npos && scene.offset == scene.bytes.size());
    Reader objects{sections[2]}; const auto count = objects.Integer(4);
    // Every object has a 32-bit asset index and a 16-bit property mask.
    Require(count && count <= (objects.bytes.size()-objects.offset)/6);
    Reader assets{sections[1]}; const auto paths_count = assets.Integer(4);
    Require(paths_count && paths_count <= count && paths_count <= (assets.bytes.size()-assets.offset)/2);
    std::vector<std::string> paths;
    for (std::size_t i = 0; i < paths_count; ++i) paths.push_back(assets.Path());
    Require(assets.offset == assets.bytes.size());
    // Grow only after valid records are decoded, rather than allocating from
    // an untrusted count before its records have been checked.
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = objects.Integer(4),mask = objects.Integer(2); Require(index < paths.size() && mask < (1u<<10));
        Item item; item.asset = paths[static_cast<std::size_t>(index)]; item.collision = (mask&(1u<<9)) != 0;
        const std::array<Vector*,3> vectors{&item.pose.position,&item.pose.rotation,&item.pose.scale};
        for (unsigned n = 0; n < 9; ++n) if (mask&(std::uint64_t{1}<<n)) (*vectors[n/3])[n%3] = objects.Double();
        Require(item.pose.Valid()); result.items.push_back(std::move(item));
    }
    Require(objects.offset == objects.bytes.size());
    if (!sections[3].empty()) {
        Reader groups{sections[3]}; const auto grouped = groups.Integer(4); Require(grouped <= count);
        std::vector<bool> seen(static_cast<std::size_t>(count));
        for (std::size_t n = 0; n < grouped; ++n) {
            const auto index = groups.Integer(4),group = groups.Integer(4),depth = groups.Integer(4);
            Require(index < count && group && depth <= Limits::HierarchyDepth && !seen[static_cast<std::size_t>(index)]);
            seen[static_cast<std::size_t>(index)] = true; auto& item = result.items[static_cast<std::size_t>(index)]; item.group = static_cast<std::uint32_t>(group);
            for (std::size_t d = 0; d < depth; ++d) { const auto id = groups.Integer(4); Require(id); item.subgroups.push_back(static_cast<std::uint32_t>(id)); }
        }
        const auto names = groups.Integer(4); Require(names <= (groups.bytes.size()-groups.offset)/6);
        for (std::size_t n = 0; n < names; ++n) {
            const auto id = groups.Integer(4),length = groups.Integer(2); Require(id && length && length <= 128 && length <= groups.bytes.size()-groups.offset);
            std::string name(reinterpret_cast<const char*>(groups.bytes.data()+groups.offset),static_cast<std::size_t>(length)); groups.offset += static_cast<std::size_t>(length);
            Require(name.find('\0') == std::string::npos && result.group_names.emplace(static_cast<std::uint32_t>(id),std::move(name)).second);
        }
        Require(groups.offset == groups.bytes.size());
    }
    if (!sections[4].empty()) {
        Reader locks{sections[4]}; const auto locked_count = locks.Integer(4); Require(locked_count <= count);
        std::vector<bool> seen(static_cast<std::size_t>(count));
        for (std::size_t n = 0; n < locked_count; ++n) {
            const auto index = locks.Integer(4);
            Require(index < count && !seen[static_cast<std::size_t>(index)]);
            seen[static_cast<std::size_t>(index)] = true;
            result.items[static_cast<std::size_t>(index)].locked = true;
        }
        Require(locks.offset == locks.bytes.size());
    }
    if (!sections[5].empty()) {
        Reader hidden{sections[5]}; const auto hidden_count = hidden.Integer(4); Require(hidden_count <= count);
        std::vector<bool> seen(static_cast<std::size_t>(count));
        for (std::size_t n = 0; n < hidden_count; ++n) {
            const auto index = hidden.Integer(4);
            Require(index < count && !seen[static_cast<std::size_t>(index)]);
            seen[static_cast<std::size_t>(index)] = true;
            result.items[static_cast<std::size_t>(index)].hidden = true;
        }
        Require(hidden.offset == hidden.bytes.size());
    }
    if (!sections[6].empty()) {
        Reader cdata{sections[6]};
        const auto rec_count = cdata.Integer(4);
        Require(rec_count <= count);
        std::vector<bool> seen(static_cast<std::size_t>(count));
        for (std::size_t n = 0; n < rec_count; ++n) {
            const auto item_index = cdata.Integer(4);
            const auto val_count = cdata.Integer(2);
            Require(item_index < count && !seen[static_cast<std::size_t>(item_index)] && val_count && val_count <= MaxCustomDataFloats);
            seen[static_cast<std::size_t>(item_index)] = true;
            auto& target = result.items[static_cast<std::size_t>(item_index)].custom_data;
            target.resize(static_cast<std::size_t>(val_count));
            for (std::size_t v = 0; v < val_count; ++v) {
                const float f = cdata.Float();
                Require(std::isfinite(f));
                target[v] = f;
            }
            NormalizeCustomData(target);
        }
        Require(cdata.offset == cdata.bytes.size());
    }
    Reader mirrors{sections[7]};
    while (mirrors.offset < mirrors.bytes.size()) {
        const auto index = mirrors.Integer(4), axes = mirrors.Integer(1);
        Require(index < count && axes && axes <= 7 && !result.items[index].mirror_axes);
        result.items[index].mirror_axes = static_cast<std::uint8_t>(axes);
    }
    if (!sections[8].empty()) {
        Reader lights{sections[8]}; const auto light_count = lights.Integer(4);
        constexpr std::size_t LightRecordBytes = 4+8*8+1;
        Require(light_count <= count && light_count <= (lights.bytes.size()-lights.offset)/LightRecordBytes);
        for (std::size_t n = 0; n < light_count; ++n) {
            const auto index = lights.Integer(4);
            Require(index < count && !result.items[static_cast<std::size_t>(index)].light);
            PointLightSettings light;
            light.intensity = lights.Double(); light.radius = lights.Double();
            for (auto& value : light.color) value = lights.Double();
            for (auto& value : light.offset) value = lights.Double();
            const auto flags = lights.Integer(1); Require(flags <= 3);
            light.enabled = (flags&1) != 0; light.shadows = (flags&2) != 0;
            Require(ValidPointLight(light)); result.items[static_cast<std::size_t>(index)].light = light;
        }
        Require(lights.offset == lights.bytes.size());
    }
    if (!sections[9].empty()) {
        Reader furniture{sections[9]}; const auto furniture_count = furniture.Integer(4);
        Require(furniture_count <= count && furniture_count <= (furniture.bytes.size()-furniture.offset)/7);
        for (std::size_t n = 0; n < furniture_count; ++n) {
            const auto index = furniture.Integer(4);
            Require(index < count && result.items[static_cast<std::size_t>(index)].furniture_class.empty());
            auto path = furniture.Path(); Require(FurnitureClassPath(path));
            result.items[static_cast<std::size_t>(index)].furniture_class = std::move(path);
        }
        Require(furniture.offset == furniture.bytes.size());
    }
    if (!sections[10].empty()) {
        Reader sources{sections[10]}; const auto source_count = sources.Integer(4);
        constexpr std::size_t MinimumSourceBytes = 2+1+2+1+6*8+1;
        Require(source_count && source_count <= count && source_count <= (sources.bytes.size()-sources.offset)/(4+1+MinimumSourceBytes));
        for (std::size_t n = 0; n < source_count; ++n) {
            const auto index = sources.Integer(4),light_count = sources.Integer(1);
            Require(index < count && result.items[static_cast<std::size_t>(index)].source_lights.empty() &&
                light_count && light_count <= MaxSourceLights && light_count <= (sources.bytes.size()-sources.offset)/MinimumSourceBytes);
            auto& lights = result.items[static_cast<std::size_t>(index)].source_lights;
            lights.reserve(static_cast<std::size_t>(light_count));
            for (std::size_t i = 0; i < light_count; ++i) {
                LightSource light; light.asset = sources.Path();
                const auto length = sources.Integer(2);
                Require(length && length <= 1024 && length <= sources.bytes.size()-sources.offset);
                light.object.assign(reinterpret_cast<const char*>(sources.bytes.data()+sources.offset),static_cast<std::size_t>(length));
                sources.offset += static_cast<std::size_t>(length);
                for (auto& value : light.offset) value = sources.Double();
                for (auto& value : light.rotation) value = sources.Double();
                const auto enabled = sources.Integer(1); Require(enabled <= 1); light.enabled = enabled != 0;
                Require(ValidLightSource(light)); lights.push_back(std::move(light));
            }
        }
        Require(sources.offset == sources.bytes.size());
    }
    if (!sections[11].empty()) {
        Reader meshes{sections[11]}; const auto mesh_count = meshes.Integer(4);
        constexpr std::size_t MinimumMeshBytes = 4+2+1+2+1;
        Require(mesh_count && mesh_count <= count && mesh_count <= (meshes.bytes.size()-meshes.offset)/MinimumMeshBytes);
        for (std::size_t n = 0; n < mesh_count; ++n) {
            const auto index = meshes.Integer(4);
            Require(index < count && !result.items[static_cast<std::size_t>(index)].source_mesh);
            MeshSource mesh; mesh.asset = meshes.Path();
            const auto length = meshes.Integer(2);
            Require(length && length <= 1024 && length <= meshes.bytes.size()-meshes.offset);
            mesh.object.assign(reinterpret_cast<const char*>(meshes.bytes.data()+meshes.offset),static_cast<std::size_t>(length));
            meshes.offset += static_cast<std::size_t>(length);
            Require(ValidMeshSource(mesh)); result.items[static_cast<std::size_t>(index)].source_mesh = std::move(mesh);
        }
        Require(meshes.offset == meshes.bytes.size());
    }
    return result;
}
}
}
