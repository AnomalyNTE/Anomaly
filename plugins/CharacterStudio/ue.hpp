#pragma once

#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/localization.hpp"
#include "function_contracts.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace character_studio {
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;

inline bool Same(Handle a, Handle b) {
    return a.id == b.id && a.generation == b.generation;
}
struct Name {
    std::uint32_t index{}, number{};
    bool operator==(const Name&) const = default;
};
inline std::uint64_t Key(Name n) {
    return (std::uint64_t(n.number) << 32) | n.index;
}
struct Vector {
    double x{}, y{}, z{};
    bool finite() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
};
struct Transform {
    double rotation[4]{0, 0, 0, 1};
    Vector translation{};
    double padding{};
    Vector scale{1, 1, 1};
    double padding2{};
};
static_assert(sizeof(Name) == 8 && sizeof(Vector) == 24 && sizeof(Transform) == 96);

// Public SDK services implement this boundary. No production UE type crosses it.
// In particular Invoke is Game-domain only; Read has no write counterpart.
struct Process {
    virtual ~Process() = default;
    virtual bool Read(Address address, void* data, std::size_t size) = 0;
    virtual std::string ResolveName(std::uint32_t index) = 0;
    virtual std::string ResolveText(Address address) = 0;
    virtual Handle Find(std::string_view path) = 0;
    virtual std::uint64_t Generation() = 0;
    virtual bool Invoke(Address object, Address function, void* data, std::size_t size) = 0;
};

struct Property {
    Address field{}, structure{};
    std::int32_t offset{}, size{}, dimension{};
    std::string type;
};

struct ResourceLayout {
    std::size_t text_size{}, soft_object_size{}, instanced_size{};
    std::size_t array_size{}, array_data{}, array_count{}, array_capacity{};
    std::size_t map_size{}, child_stride{}, child_value{}, inline_flag_bits{};
};

class Engine {
    static constexpr std::size_t ObjectBufferSize = 64;
    struct ObjectLayout {
        std::size_t chunks{}, count{}, chunk_count{}, chunk_size{}, item_stride{}, object{}, serial{};
        std::size_t internal_index{};
        std::size_t header_begin{}, header_size{}, slot_begin{}, slot_size{};
    };
    struct ObjectHeader {
        Address chunks{};
        std::int32_t count{}, chunk_count{};
    };
public:
    class ObjectBatch;
    // Proof of a live identity, used only within the synchronous Game operation
    // that obtained it. This does not retain a UObject or survive a callback.
    class ObjectRef {
        friend class Engine;
        friend class ObjectBatch;
        explicit ObjectRef(Address address) : address_(address) {}
        Address address_{};
    public:
        ObjectRef() = default;
        Address get() const { return address_; }
        explicit operator bool() const { return address_ != 0; }
    };
    Engine(Process& process, anomaly::sdk::Profile resource, Address registry,
           const anomaly::sdk::Localizer& l10n)
        : process_(process), resource_(std::move(resource)), registry_(registry),
          localizer(l10n) {
        contracts_ = LoadFunctionContracts(resource_.layout);
        if (!resource_.Matches({"nte", "HTGame.exe", ".text", "character-studio-v1"}))
            throw std::runtime_error(
                localizer.Text("error.layout_unsupported", "Unsupported model layout data"));
        data_layout_ = {Offset("text.size"), Offset("softObject.size"),
            Offset("instancedStruct.size"), Offset("array.size"), Offset("array.data"),
            Offset("array.count"), Offset("array.capacity"), Offset("map.size"),
            Offset("childMesh.elementStride"), Offset("childMesh.valueOffset"),
            Offset("dataTable.rowMapInlineBits")};
        objects_ = {Offset("objects.itemsOffset"), Offset("objects.countOffset"),
            Offset("objects.numChunksOffset"), Offset("objects.chunkSize"),
            Offset("objects.itemStride"), Offset("objects.objectOffset"),
            Offset("objects.serialOffset"), Offset("object.internalIndex")};
        objects_.header_begin = std::min({objects_.chunks, objects_.count, objects_.chunk_count});
        objects_.header_size = std::max({objects_.chunks + sizeof(Address),
            objects_.count + sizeof(std::int32_t), objects_.chunk_count + sizeof(std::int32_t)}) -
            objects_.header_begin;
        objects_.slot_begin = std::min(objects_.object, objects_.serial);
        objects_.slot_size = std::max(objects_.object + sizeof(Address),
            objects_.serial + sizeof(std::uint32_t)) - objects_.slot_begin;
        const auto fits = [](std::size_t offset, std::size_t size, std::size_t total) {
            return offset <= total && size <= total - offset;
        };
        const auto& d = data_layout_;
        if (!objects_.chunk_size || objects_.header_size > ObjectBufferSize ||
            objects_.slot_size > ObjectBufferSize ||
            !fits(objects_.slot_begin, objects_.slot_size, objects_.item_stride) ||
            !d.text_size || !d.soft_object_size || !d.map_size || !d.child_stride ||
            !d.inline_flag_bits || d.inline_flag_bits % 32 ||
            d.soft_object_size != contracts_.at("/Script/Engine.KismetSystemLibrary.LoadAsset_Blocking")
                                     .fields.front().size ||
            !fits(d.array_data, sizeof(Address), d.array_size) ||
            d.array_count < d.array_data + sizeof(Address) ||
            !fits(d.array_count, sizeof(std::int32_t), d.array_size) ||
            d.array_capacity < d.array_count + sizeof(std::int32_t) ||
            !fits(d.array_capacity, sizeof(std::int32_t), d.array_size) ||
            !fits(Offset("instancedStruct.scriptStruct"), sizeof(Address), d.instanced_size) ||
            Offset("instancedStruct.memory") < Offset("instancedStruct.scriptStruct") + sizeof(Address) ||
            !fits(Offset("instancedStruct.memory"), sizeof(Address), d.instanced_size) ||
            d.child_value < sizeof(Name) || d.child_value >= d.child_stride)
            throw std::runtime_error(
                localizer.Text("error.layout_unsupported", "Unsupported model layout data"));
    }
    const FunctionContracts& contracts() const { return contracts_; }
    const ResourceLayout& data_layout() const { return data_layout_; }
    std::size_t Offset(std::string_view key) const {
        return resource_.Value(key, 65536);
    }
    template<class T> T Read(Address address) {
        T value{};
        if (!address || !process_.Read(address, &value, sizeof(value)))
            throw std::runtime_error(
                localizer.Text("error.object_memory_unreadable", "Object memory is unreadable"));
        return value;
    }
    void Bytes(Address address, void* data, std::size_t size) {
        if (size && (!address || !process_.Read(address, data, size)))
            throw std::runtime_error(
                localizer.Text("error.resource_unreadable", "Resource data is unreadable"));
    }
    template<class T> T Layout(Address object, std::string_view field) {
        return Read<T>(object + Offset(field));
    }
    std::string Text(Address address) { return process_.ResolveText(address); }
    std::string Spelling(Name name) {
        auto found = names_.find(name.index);
        if (found == names_.end()) {
            auto value = process_.ResolveName(name.index);
            if (value.empty()) return {};
            found = names_.emplace(name.index, std::move(value)).first;
        }
        auto value = found->second;
        if (name.number) value += "_" + std::to_string(name.number - 1);
        return value;
    }
    std::string ObjectName(Address object) {
        return Spelling(Layout<Name>(object, "object.nameOffset"));
    }
    Address Class(Address object) { return Layout<Address>(object, "object.class"); }
    bool Derived(Address type, std::string_view expected) {
        for (unsigned depth = 0; type && depth < 64; ++depth) {
            if (ObjectName(type) == expected) return true;
            type = Layout<Address>(type, "ustruct.superStruct");
        }
        return false;
    }
    bool IsA(Address object, std::string_view type) {
        return object && Derived(Class(object), type);
    }
    Address Resolve(Handle handle) {
        if (!handle.id || !static_cast<std::uint32_t>(handle.id) ||
            !handle.generation || handle.generation != process_.Generation())
            return 0;
        const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle);
        std::uint32_t serial{};
        const auto object = ObjectAt(index, serial);
        if (!object || serial != ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle) ||
            Read<std::int32_t>(object + objects_.internal_index) !=
                static_cast<std::int32_t>(index)) return 0;
        return object;
    }
    Handle Pin(Address object) {
        if (!object) return {};
        const auto generation = process_.Generation();
        if (!generation) return {};
        const auto index = Read<std::int32_t>(object + objects_.internal_index);
        if (index < 0) return {};
        std::uint32_t serial{};
        if (ObjectAt(static_cast<std::uint32_t>(index), serial) != object) return {};
        return {(std::uint64_t(serial) << 32) | (std::uint64_t(index) + 1), generation};
    }
    ObjectRef ResolveObject(Handle handle) { return ObjectRef(Resolve(handle)); }
    Address Find(std::string_view path) {
        auto object = Resolve(process_.Find(path));
        // Host exact paths use ':' between an owner and its function in some versions.
        if (!object) {
            std::string alternate(path);
            if (const auto at = alternate.rfind('.'); at != std::string::npos) {
                alternate[at] = ':';
                object = Resolve(process_.Find(alternate));
            }
        }
        if (!object) {
            const std::array arguments{std::string_view(path)};
            throw std::runtime_error(localizer.Format("error.reflection_object_missing",
                "Reflection object not found: {0}", arguments));
        }
        return object;
    }
    Property PropertyAt(Address type, std::string_view name) {
        // FFields belong to their reflected owner. Cache only under a validated
        // UObject identity, so recycled classes/functions cannot reuse offsets.
        const auto owner = Pin(type);
        if (!owner.id)
            throw std::runtime_error(localizer.Text("error.reflection_owner_stale",
                "The reflection owner is no longer valid"));
        const auto key = std::make_tuple(owner.generation, owner.id, std::string(name));
        if (const auto cached = properties_.find(key); cached != properties_.end()) return cached->second;
        auto field = Layout<Address>(type, "ustruct.propertyLink");
        for (unsigned seen = 0; field && seen < 4096; ++seen) {
            if (Spelling(Layout<Name>(field, "ffield.name")) == name) {
                Property result;
                result.field = field;
                const auto field_class = Layout<Address>(field, "ffield.class");
                result.type = Spelling(Layout<Name>(field_class, "ffieldClass.name"));
                result.offset = Layout<std::int32_t>(field, "fproperty.offsetInternal");
                result.size = Layout<std::int32_t>(field, "fproperty.elementSize");
                result.dimension = Layout<std::int32_t>(field, "fproperty.arrayDim");
                if (result.offset < 0 || result.offset > 1024 * 1024 ||
                    result.size <= 0 || result.size > 1024 * 1024 || result.dimension != 1) {
                    const std::array arguments{std::string_view(name)};
                    throw std::runtime_error(localizer.Format("error.property_layout_invalid",
                        "Property layout is invalid: {0}", arguments));
                }
                if (result.type == "StructProperty")
                    result.structure = Layout<Address>(field, "fstructProperty.struct");
                properties_.emplace(key, result);
                return result;
            }
            field = Layout<Address>(field, "fproperty.propertyLinkNext");
        }
        const std::array arguments{std::string_view(name)};
        throw std::runtime_error(localizer.Format("error.property_missing",
            "Property not found: {0}", arguments));
    }
    Property Expect(Address type, std::string_view name, std::string_view kind,
                    std::size_t size, std::string_view structure = {}) {
        auto field = PropertyAt(type, name);
        const auto kinds = "|" + std::string(kind) + "|";
        if (kinds.find("|" + field.type + "|") == std::string::npos ||
            static_cast<std::size_t>(field.size) != size ||
            (!structure.empty() && (!field.structure ||
                 ObjectName(field.structure) != structure))) {
            const std::array arguments{std::string_view(name)};
            throw std::runtime_error(localizer.Format("error.property_contract_mismatch",
                "Property contract mismatch: {0}", arguments));
        }
        return field;
    }
    Property ExpectStruct(Address type, std::string_view name, std::string_view structure) {
        auto field = PropertyAt(type, name);
        if (field.type != "StructProperty" || !field.structure ||
            ObjectName(field.structure) != structure ||
            Layout<std::int32_t>(field.structure, "ustruct.propertiesSize") != field.size) {
            const std::array arguments{std::string_view(name)};
            throw std::runtime_error(localizer.Format("error.property_contract_mismatch",
                "Property contract mismatch: {0}", arguments));
        }
        return field;
    }
    Property ExpectMember(const Property& parent, std::string_view name,
                          std::string_view kind, std::size_t size) {
        auto field = Expect(parent.structure, name, kind, size);
        // Only these members are read; unrelated additions may grow the struct.
        if (field.offset > parent.size || field.size > parent.size - field.offset) {
            const std::array arguments{std::string_view(name)};
            throw std::runtime_error(localizer.Format("error.property_layout_invalid",
                "Property layout is invalid: {0}", arguments));
        }
        return field;
    }
    template<class T> T Value(Address object, Address type, std::string_view name,
                              std::string_view kind) {
        return Read<T>(object + Expect(type, name, kind, sizeof(T)).offset);
    }
    Address ObjectField(Address object, std::string_view field) {
        return Value<Address>(object, Class(object), field, "ObjectProperty");
    }
    struct Instance { Address type{}, data{}; };
    Instance Instanced(Address object, Address type, std::string_view name,
                       std::string_view expected) {
        const auto field = Expect(type, name, "StructProperty", data_layout_.instanced_size, "InstancedStruct");
        const auto address = object + field.offset;
        Instance value{Layout<Address>(address, "instancedStruct.scriptStruct"),
                       Layout<Address>(address, "instancedStruct.memory")};
        if (!value.type || !value.data || !Derived(value.type, expected)) {
            const std::array arguments{std::string_view(expected)};
            throw std::runtime_error(localizer.Format("error.instanced_struct_mismatch",
                "Instanced struct mismatch: {0}", arguments));
        }
        return value;
    }
    // TMap is a sparse array, NOT a packed list. Respect holes and allocation flags.
    std::vector<Address> Sparse(Address map, std::size_t stride) {
        const auto data = Layout<Address>(map, "dataTable.rowMapData");
        const auto count = Layout<std::int32_t>(map, "dataTable.rowMapNum");
        const auto capacity = Layout<std::int32_t>(map, "dataTable.rowMapMax");
        const auto free = Layout<std::int32_t>(map, "dataTable.rowMapNumFree");
        const auto bits = Layout<std::int32_t>(map, "dataTable.rowMapFlagsNum");
        const auto maximum = Layout<std::int32_t>(map, "dataTable.rowMapFlagsMax");
        auto flags = Layout<Address>(map, "dataTable.rowMapFlagsData");
        if (count < 0 || count > 65536 || capacity < count || capacity > 65536 ||
            free < 0 || free > count || bits < count || bits > 65536 || maximum < bits ||
            (!flags && static_cast<std::size_t>(bits) > data_layout_.inline_flag_bits) || (count && !data))
            throw std::runtime_error(
                localizer.Text("error.sparse_table_layout", "Sparse table layout is invalid"));
        if (!flags) flags = map + Offset("dataTable.rowMapInlineFlags");
        std::vector<std::uint32_t> allocation((count + 31) / 32);
        Bytes(flags, allocation.data(), allocation.size() * sizeof(std::uint32_t));
        std::vector<Address> result;
        result.reserve(count - free);
        for (std::int32_t i = 0; i < count; ++i)
            if (allocation[i / 32] & (1u << (i % 32))) result.push_back(data + i * stride);
        if (result.size() != static_cast<std::size_t>(count - free))
            throw std::runtime_error(
                localizer.Text("error.table_allocation_count", "Table allocation count does not match"));
        return result;
    }
    struct Table {
        Address type{};
        std::map<std::uint64_t, Address> rows;
    };
    Table Rows(Address table, std::string_view row_type) {
        if (!IsA(table, "DataTable"))
            throw std::runtime_error(
                localizer.Text("error.not_data_table", "The object is not a DataTable"));
        Table result;
        result.type = Layout<Address>(table, "dataTable.rowStruct");
        if (!result.type || ObjectName(result.type) != row_type) {
            const std::array arguments{std::string_view(row_type)};
            throw std::runtime_error(localizer.Format("error.row_type_mismatch",
                "Data table row type mismatch: {0}", arguments));
        }
        for (auto pair : Sparse(table + Offset("dataTable.rowMap"),
                                Offset("dataTable.rowMapElementStride"))) {
            const auto key = Read<Name>(pair);
            const auto row = Read<Address>(pair + Offset("dataTable.rowMapRowOffset"));
            if (!key.index || !row || !result.rows.emplace(Key(key), row).second)
                throw std::runtime_error(localizer.Text("error.row_key_invalid",
                    "The character table contains an invalid or duplicate row key"));
        }
        return result;
    }
    struct Function {
        Handle handle{};
        std::size_t size{};
        std::string path;
        std::map<std::string, Property, std::less<>> fields;
    };
    Function& Bind(const std::string& path, Address* target = nullptr) {
        if (auto found = functions_.find(path); found != functions_.end()) {
            if (const auto address = Resolve(found->second.handle)) {
                if (target) *target = address;
                return found->second;
            }
        }
        const auto& spec = contracts_.at(path);
        const auto function = Find(path);
        if (!IsA(function, "Function"))
            throw std::runtime_error(
                localizer.Text("error.not_ufunction", "The target is not a UFunction"));
        Function result;
        result.handle = Pin(function);
        result.size = spec.size;
        result.path = path;
        const auto count = Layout<std::uint8_t>(function, "ufunction.numParms");
        const auto size = Layout<std::uint16_t>(function, "ufunction.parmsSize");
        const auto ret = Layout<std::uint16_t>(function, "ufunction.returnValueOffset");
        const auto flags = Layout<std::uint32_t>(function, "ufunction.flags");
        // Dumper C++ parameter structs include trailing alignment padding.
        // UFunction::ParmsSize may stop at the last reflected parameter instead.
        std::size_t parameter_end{};
        for (const auto& param : spec.fields)
            parameter_end = std::max(parameter_end,
                static_cast<std::size_t>(param.offset) + static_cast<std::size_t>(param.size));
        if (!result.handle.id || result.size > 1024 || parameter_end > result.size ||
            (size != parameter_end && size != result.size) ||
            count != spec.fields.size() || (flags & 0x40u)) {
            const std::string params = std::to_string(count);
            const std::string declared = std::to_string(spec.fields.size());
            const std::string parms_size = std::to_string(size);
            const std::string parameter_tail = std::to_string(parameter_end);
            const std::string storage = std::to_string(result.size);
            const std::string function_flags = std::to_string(flags);
            const std::array<std::string_view, 7> arguments{path, params, declared, parms_size,
                                                            parameter_tail, storage, function_flags};
            throw std::runtime_error(localizer.Format("error.function_contract_mismatch",
                "Function ABI or native call contract mismatch: {0} (params={1}/{2}, ParmsSize={3}, end={4}, storage={5}, flags={6})",
                arguments));
        }
        std::uint16_t expected_return = 0xffff;
        for (const auto& param : spec.fields) {
            const auto name = param.name;
            auto field = Expect(function, name, param.type,
                                static_cast<std::size_t>(param.size));
            if (field.offset != static_cast<std::int32_t>(param.offset) ||
                field.offset + field.size > size) {
                const std::array arguments{std::string_view(path), std::string_view(name)};
                throw std::runtime_error(localizer.Format("error.parameter_offset_mismatch",
                    "Function parameter offset mismatch: {0}.{1}", arguments));
            }
            if (name == "ReturnValue") expected_return = static_cast<std::uint16_t>(field.offset);
            result.fields.emplace(name, std::move(field));
        }
        if (ret != expected_return) {
            const std::array arguments{std::string_view(path)};
            throw std::runtime_error(localizer.Format("error.return_offset_mismatch",
                "Return value offset mismatch: {0}", arguments));
        }
        result.size = size;
        if (target) *target = function;
        return functions_.insert_or_assign(path, std::move(result)).first->second;
    }
    struct ReflectedParam {
        const char* name;
        const char* type;
        std::size_t size;
    };
    Function& BindReflected(const std::string& path, std::initializer_list<ReflectedParam> specs) {
        if (auto found = functions_.find(path); found != functions_.end()) {
            if (Resolve(found->second.handle)) return found->second;
        }
        const auto function = Find(path);
        if (!IsA(function, "Function"))
            throw std::runtime_error(
                localizer.Text("error.not_ufunction", "The target is not a UFunction"));
        Function result;
        result.handle = Pin(function);
        result.path = path;
        const auto count = Layout<std::uint8_t>(function, "ufunction.numParms");
        const auto size = Layout<std::uint16_t>(function, "ufunction.parmsSize");
        const auto ret = Layout<std::uint16_t>(function, "ufunction.returnValueOffset");
        const auto flags = Layout<std::uint32_t>(function, "ufunction.flags");
        if (!result.handle.id || size > 1024 || count != specs.size() ||
            !(flags & Offset("ufunction.nativeFlag")) || (flags & 0x40u))
            throw std::runtime_error(
                localizer.Text("error.not_ufunction", "The target is not a UFunction"));
        std::size_t end{};
        std::uint16_t expected_return = 0xffff;
        for (const auto& param : specs) {
            auto field = Expect(function, param.name, param.type, param.size);
            if (field.offset < 0 || static_cast<std::size_t>(field.offset) > size ||
                static_cast<std::size_t>(field.size) > size - static_cast<std::size_t>(field.offset))
                throw std::runtime_error(
                    localizer.Text("error.not_ufunction", "The target is not a UFunction"));
            for (const auto& [unused, previous] : result.fields) {
                static_cast<void>(unused);
                if (field.offset < previous.offset + previous.size && previous.offset < field.offset + field.size)
                    throw std::runtime_error(
                        localizer.Text("error.not_ufunction", "The target is not a UFunction"));
            }
            if (std::string_view(param.name) == "ReturnValue")
                expected_return = static_cast<std::uint16_t>(field.offset);
            end = std::max(end, static_cast<std::size_t>(field.offset) + static_cast<std::size_t>(field.size));
            result.fields.emplace(param.name, std::move(field));
        }
        if (end != size || ret != expected_return)
            throw std::runtime_error(
                localizer.Text("error.not_ufunction", "The target is not a UFunction"));
        result.size = size;
        return functions_.insert_or_assign(path, std::move(result)).first->second;
    }
    template<class Visitor> void ForEachNamedObject(std::uint32_t nameIndex, Visitor&& visit) {
        if (!nameIndex) return;
        const auto header = ReadObjectHeader();
        if (header.count <= 0 || header.chunk_count <= 0 || !header.chunks) return;
        const auto& o = objects_;
        const auto nameOff = Offset("object.nameOffset");
        const std::uint32_t total = static_cast<std::uint32_t>(std::min<std::int32_t>(header.count, 2000000));
        std::vector<std::uint8_t> chunkBuf(o.chunk_size * o.item_stride);
        for (std::uint32_t c = 0; c < static_cast<std::uint32_t>(header.chunk_count); ++c) {
            const std::uint32_t start = c * static_cast<std::uint32_t>(o.chunk_size);
            if (start >= total) break;
            const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(o.chunk_size), total - start);
            const auto chunkAddr = Read<Address>(header.chunks + c * sizeof(Address));
            if (!chunkAddr) continue;
            if (!process_.Read(chunkAddr, chunkBuf.data(), n * o.item_stride)) continue;
            for (std::uint32_t i = 0; i < n; ++i) {
                const auto obj = Buffered<Address>(chunkBuf.data(), i * o.item_stride + o.object);
                if (!obj) continue;
                std::uint32_t idx{};
                if (!process_.Read(obj + nameOff, &idx, sizeof(idx)) || idx != nameIndex) continue;
                if (!visit(obj)) return;
            }
        }
    }
    class Parameters {
    public:
        Parameters(Function& function, const anomaly::sdk::Localizer& l10n)
            : function_(function), localizer(l10n) {}
        template<class T> void Put(std::string_view name, const T& value) {
            PutBytes(name, &value, sizeof(T));
        }
        void PutBytes(std::string_view name, const void* value, std::size_t size) {
            const auto& f = function_.fields.at(std::string(name));
            if (size != static_cast<std::size_t>(f.size))
                throw std::runtime_error(
                    localizer.Text("error.argument_size_mismatch", "Argument type size mismatch"));
            std::memcpy(data.data() + f.offset, value, size);
        }
        template<class T> T Get(std::string_view name) const {
            const auto& f = function_.fields.at(std::string(name));
            if (sizeof(T) != static_cast<std::size_t>(f.size))
                throw std::runtime_error(
                    localizer.Text("error.return_size_mismatch", "Return type size mismatch"));
            T value{};
            std::memcpy(&value, data.data() + f.offset, sizeof(T));
            return value;
        }
        alignas(16) std::array<std::uint8_t, 1024> data{};
    private:
        Function& function_;
        const anomaly::sdk::Localizer& localizer;
    };
    class PreparedCall {
        friend class Engine;
        PreparedCall(Engine& engine, Function& function, Address target)
            : engine_(&engine), function_(&function), target_(target) {}
        Engine* engine_{};
        Function* function_{};
        Address target_{};
    public:
        PreparedCall() = default;
        template<class Fill> Parameters operator()(ObjectRef object, Fill fill) const {
            Parameters params(*function_, engine_->localizer);
            fill(params);
            if (!object || !engine_->process_.Invoke(object.get(), target_, params.data.data(), function_->size)) {
                const std::array arguments{std::string_view(function_->path)};
                throw std::runtime_error(engine_->localizer.Format("error.reflection_call_failed",
                    "Native reflection call failed: {0}", arguments));
            }
            return params;
        }
    };
    PreparedCall Prepare(const std::string& path) {
        Address target{};
        auto& function = Bind(path, &target);
        return PreparedCall(*this, function, target);
    }
    // FChunkedFixedUObjectArray growth preserves existing chunks. A batch shares
    // only the registry header/chunk addresses; every object slot and internal
    // index is still read live. Newly spawned objects use the ordinary live path.
    class ObjectBatch {
    public:
        explicit ObjectBatch(Engine& engine)
            : engine_(engine), generation_(engine.process_.Generation()) {}
        ObjectRef Resolve(Handle handle) {
            if (!handle.id || !static_cast<std::uint32_t>(handle.id) ||
                !generation_ || handle.generation != generation_) return {};
            const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle);
            std::uint32_t serial{};
            const auto object = At(index, serial);
            if (!object || serial != ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle) ||
                engine_.Read<std::int32_t>(object + engine_.objects_.internal_index) !=
                    static_cast<std::int32_t>(index)) return {};
            return ObjectRef(object);
        }
        ObjectRef Pin(Address object) {
            if (!object || !generation_) return {};
            const auto index = engine_.Read<std::int32_t>(object + engine_.objects_.internal_index);
            if (index < 0) return {};
            std::uint32_t serial{};
            return At(static_cast<std::uint32_t>(index), serial) == object ? ObjectRef(object) : ObjectRef{};
        }
    private:
        Address At(std::uint32_t index, std::uint32_t& serial) {
            if (!sampled_) { header_ = engine_.ReadObjectHeader(); sampled_ = true; }
            if (!engine_.ValidObjectIndex(header_, index)) return 0;
            const auto chunk_index = index / engine_.objects_.chunk_size;
            auto chunk = chunks_.find(chunk_index);
            if (chunk == chunks_.end())
                chunk = chunks_.emplace(chunk_index,
                    engine_.Read<Address>(header_.chunks + chunk_index * sizeof(Address))).first;
            return engine_.ReadObjectSlot(chunk->second, index, serial);
        }
        Engine& engine_;
        std::uint64_t generation_{};
        ObjectHeader header_{};
        bool sampled_{};
        std::map<std::size_t, Address> chunks_;
    };
    template<class Fill> Parameters Call(const std::string& path, Address object, Fill fill) {
        Address target{};
        auto& function = Bind(path, &target);
        Parameters params(function, localizer);
        fill(params);
        // Pin checks both the live slot and its internal index. Resolving that
        // just-created handle again adds no validation in this synchronous call.
        const auto receiver = Pin(object);
        if (!receiver.id || !target ||
            !process_.Invoke(object, target, params.data.data(), function.size)) {
            const std::array arguments{std::string_view(path)};
            throw std::runtime_error(localizer.Format("error.reflection_call_failed",
                "Native reflection call failed: {0}", arguments));
        }
        return params;
    }
    Parameters Call(const std::string& path, Address object) {
        return Call(path, object, [](Parameters&) {});
    }
    template<class T> void Set(Address object, const char* function, const char* param,
                               const T& value) {
        Call(std::string("/Script/Engine.") + function, object,
             [&](Parameters& p) { p.Put(param, value); });
    }
    void Reset() { functions_.clear(); properties_.clear(); names_.clear(); }
private:
    template<class T> static T Buffered(const std::uint8_t* data, std::size_t offset) {
        T value;
        std::memcpy(&value, data + offset, sizeof(value));
        return value;
    }
    ObjectHeader ReadObjectHeader() {
        const auto& o = objects_;
        std::array<std::uint8_t, ObjectBufferSize> header;
        Bytes(registry_ + o.header_begin, header.data(), o.header_size);
        return {Buffered<Address>(header.data(), o.chunks - o.header_begin),
            Buffered<std::int32_t>(header.data(), o.count - o.header_begin),
            Buffered<std::int32_t>(header.data(), o.chunk_count - o.header_begin)};
    }
    bool ValidObjectIndex(const ObjectHeader& header, std::uint32_t index) const {
        return header.count > 0 && index < static_cast<std::uint32_t>(header.count) &&
            header.chunk_count > 0 && index / objects_.chunk_size < static_cast<std::size_t>(header.chunk_count);
    }
    Address ReadObjectSlot(Address chunk, std::uint32_t index, std::uint32_t& serial) {
        const auto& o = objects_;
        std::array<std::uint8_t, ObjectBufferSize> item;
        const auto slot = chunk + (index % o.chunk_size) * o.item_stride;
        Bytes(slot + o.slot_begin, item.data(), o.slot_size);
        serial = Buffered<std::uint32_t>(item.data(), o.serial - o.slot_begin);
        return Buffered<Address>(item.data(), o.object - o.slot_begin);
    }
    Address ObjectAt(std::uint32_t index, std::uint32_t& serial) {
        // Spawn/loading can grow the registry during a callback. Callers outside
        // a bounded existing-object batch always obtain the current header.
        const auto header = ReadObjectHeader();
        if (!ValidObjectIndex(header, index)) return 0;
        const auto chunk = Read<Address>(header.chunks + (index / objects_.chunk_size) * sizeof(Address));
        return ReadObjectSlot(chunk, index, serial);
    }
    Process& process_;
    anomaly::sdk::Profile resource_;
    FunctionContracts contracts_;
    ResourceLayout data_layout_;
    ObjectLayout objects_;
    Address registry_{};
    std::map<std::string, Function, std::less<>> functions_;
    std::map<std::tuple<std::uint64_t, std::uint64_t, std::string>, Property> properties_;
    std::map<std::uint32_t, std::string> names_;
    const anomaly::sdk::Localizer& localizer;
};
} // namespace character_studio
