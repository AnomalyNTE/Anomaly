#pragma once
#include "model.hpp"
#include "gizmo.hpp"
#include "catalog_names.hpp"
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>
#include <chrono>
#include <atomic>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iterator>
#include <map>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace creative_mode {
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;
inline bool Same(Handle a, Handle b) { return a.id == b.id && a.generation == b.generation; }
bool InvokeNative(Address entry, Address receiver, Address function, void* parameters,std::uint32_t* fault_code) noexcept;
bool InvokeAccessor(Address entry, Address receiver, Address* result) noexcept;
bool InvokeDeferredCapture(Address entry, Address receiver) noexcept;
bool InvokeVoid1(Address entry, Address receiver) noexcept;
bool InvokeVoid2(Address entry, Address receiver, Address arg1) noexcept;
bool WriteNativeBytes(Address destination, const void* source, std::size_t size) noexcept;
bool CollectObjectsByClassRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                              std::uint32_t chunk_size, std::uint32_t item_stride,
                              std::uint32_t object_offset, std::uint32_t class_offset,
                              Address target_class, Address* out, std::size_t capacity,
                              std::size_t* out_count) noexcept;
bool ExportSharedNative(Address resource, Address* shared_handle) noexcept;
void CloseSharedNative(Address shared_handle) noexcept;
struct NativeArray { Address data{}; std::int32_t count{}, capacity{}; };
static_assert(sizeof(NativeArray) == 16);
using NativeName = std::array<std::uint32_t,2>;
enum class CaptureSource : std::uint8_t { FinalColorLDR = 2 };
enum class CaptureUnlitViewmode : std::uint8_t { Capture = 1 };
enum class LightIntensityUnits : std::uint8_t { Lumens = 2 };
struct NativeAssetPath { NativeName package,asset; };
struct SoftAssetPath { NativeAssetPath asset; NativeArray subpath; };
struct SoftAssetReference { std::uint64_t weak{}; SoftAssetPath path; };
struct LatentAction { std::int32_t linkage{-1},uuid{}; NativeName function{}; Address target{}; };
static_assert(sizeof(SoftAssetPath) == 32 && sizeof(SoftAssetReference) == 40 && sizeof(LatentAction) == 24);
std::wstring NativeWide(std::string_view text);
std::string NativeContentVersion();
bool QueryAssetRecords(Address entry,Address registry,const NativeAssetPath& type,NativeArray& records) noexcept;
bool ReleaseAssetRecords(Address destroy,Address free_memory,NativeArray records) noexcept;
bool FreeNativeMemory(Address free_memory,Address allocation) noexcept;
struct ShowFlagSetting { NativeArray name; bool enabled{}; std::array<std::uint8_t,7> padding{}; };
static_assert(sizeof(ShowFlagSetting) == 24 && offsetof(ShowFlagSetting,enabled) == 16);

struct FieldSpec { const char* name; const char* type; std::size_t size; const char* structure{}; };
struct Field {
    std::size_t offset{}, size{};
    std::array<std::uint32_t,2> name{};
    std::uint8_t bool_byte{},bool_mask{255};
    Address definition{};
};
struct Function { Handle handle; std::size_t size{}; std::map<std::string, Field, std::less<>> fields; };
struct Parameters {
    Parameters(const Function& f, const anomaly::sdk::Localizer& localizer) : function(f), localizer(localizer) {}
    template<class T> void Put(std::string_view name, const T& value) {
        const auto found = function.fields.find(name);
        if (found == function.fields.end()) throw std::out_of_range("Missing parameter");
        const auto& f = found->second;
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        std::memcpy(bytes.data() + f.offset, &value, sizeof(T));
    }
    template<class T> T Get(std::string_view name) const {
        const auto found = function.fields.find(name);
        if (found == function.fields.end()) throw std::out_of_range("Missing parameter");
        const auto& f = found->second;
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        T value{}; std::memcpy(&value, bytes.data() + f.offset, sizeof(T)); return value;
    }
    alignas(16) std::array<std::uint8_t, 1024> bytes{};
    const Function& function;
    const anomaly::sdk::Localizer& localizer;
};
struct Asset { std::string path; bool skeletal{}; AssetName name; std::string search; };
inline std::string SearchText(std::string text) {
    for (auto& c : text) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c+'a'-'A');
    return text;
}
class AssetFilter {
public:
    explicit AssetFilter(std::string_view text) {
        while (!text.empty()) {
            const auto comma = text.find(','); auto term = text.substr(0,comma);
            while (!term.empty() && term.front() == ' ') term.remove_prefix(1);
            while (!term.empty() && term.back() == ' ') term.remove_suffix(1);
            if (!term.empty()) {
                const bool exclude = term.front() == '-'; if (exclude) term.remove_prefix(1);
                if (!term.empty()) terms_.push_back({SearchText(std::string(term)),exclude});
            }
            if (comma == std::string_view::npos) break; text.remove_prefix(comma+1);
        }
    }
    bool Match(const Asset& asset) const {
        if (terms_.empty()) return true;
        const auto temporary = asset.search.empty() ? SearchText(asset.name.label+" "+asset.path) : std::string{};
        const std::string_view text = asset.search.empty() ? temporary : asset.search;
        bool included{},positive{};
        for (const auto& [term,exclude] : terms_) {
            const bool match = text.find(term) != std::string_view::npos;
            if (exclude && match) return false;
            if (!exclude) { positive = true; included |= match; }
        }
        return !positive || included;
    }
private:
    std::vector<std::pair<std::string,bool>> terms_;
};
struct RegistryBinding {
    Address registry{},query{};
    NativeAssetPath static_mesh,skeletal_mesh;
    std::size_t stride{},package_offset{},name_offset{};
};
struct SourceLightActor { Handle actor; bool source_visible{true},source_hidden{}; };
struct FurnitureActorState { Handle actor; bool hidden{},collision{true}; };
struct LiveItem {
    std::uint64_t id{};
    Item item;
    Handle actor{};
    Vector center{}, extent{};
    Vector local_anchor{}, anchor{};
    bool has_local_anchor{};
    bool has_collision_data{};
    std::array<Vector,8> corners{};
    Handle light_actor{};
    Handle primary_component{};
    Handle terrain_component{};
    bool ism_managed{};
    std::uint32_t asset_id{};
    std::uint64_t ism_pool_id{};
    std::int32_t ism_instance_index{-1};
    Transform furniture_mesh_local;
    std::vector<FurnitureActorState> furniture_actors;
    std::vector<SourceLightActor> source_light_actors;
};
inline bool IsFastGeo(NativeKind kind) noexcept {
    return kind == NativeKind::fastgeo_static_mesh || kind == NativeKind::fastgeo_ism_instance;
}
inline bool IsIsmNative(NativeKind kind) noexcept {
    return kind == NativeKind::ism_instance || kind == NativeKind::fastgeo_ism_instance;
}
struct NativeEdit {
    std::uint64_t id{};
    NativeKind kind{NativeKind::static_mesh};
    Handle actor{};
    Handle component{};
    Handle container{};
    Address fastgeo_comp{};
    bool fastgeo_has_physics{};
    Transform fastgeo_comp_tf{};
    editor::Matrix44 original_instance_matrix{};
    std::int32_t instance_index{-1};
    std::string asset;
    std::string actor_name;
    std::vector<float> custom_data;
    std::vector<float> original_custom_data;
    std::optional<std::size_t> color_slots;
    bool can_color{};
    bool can_transform{true};
    std::uint32_t group{};
    Pose original_pose;
    Pose pose;
    Vector scale_signs{1, 1, 1};
    std::uint8_t MirrorAxes() const {
        return static_cast<std::uint8_t>((scale_signs[0] < 0 ? 1 : 0) |
                                         (scale_signs[1] < 0 ? 2 : 0) |
                                         (scale_signs[2] < 0 ? 4 : 0));
    }
    bool hidden{};
    bool mobility_changed{};
    std::uint8_t original_mobility{};
    std::uint8_t original_collision{3};
    Vector local_min{-50, -50, -50}, local_max{50, 50, 50};
    Vector center{}, extent{}, anchor{};
    std::array<Vector, 8> corners{};
};

inline std::size_t WritableColorSlots(const NativeEdit& edit) {
    if (!edit.can_color) return 0;
    if (edit.kind == NativeKind::static_mesh) return MaxCustomDataFloats;
    return std::min(MaxCustomDataFloats,edit.color_slots.value_or(0));
}

class Engine {
public:
    Engine(const AnomalyCoreServiceV1& core, const AnomalyUe5ObjectsServiceV1& objects,
           const AnomalyUe5NamesServiceV1& names, const AnomalyUe5FrameworkServiceV1& framework,
           const anomaly::sdk::Localizer& localizer, const CatalogNames& catalog_names)
        : core_(core), objects_(objects), names_(names), framework_(framework), l10n_(localizer), catalog_names_(catalog_names) {}

    void Initialize(const AnomalyHostApiV1* host) {
        if (!profile_.Load(host, "compatibility.profile.json", {"nte", "HTGame.exe", ".text", "creative-mode-v1"},
                           {"ue5.ProcessEvent.prologue","ue5.RenderTarget.RhiRef.entry","ue5.RHITexture.NativeResource.entry","ue5.AssetRegistry.Query.entry",
                            "interaction.LocalOnly.entry",
                            "fastgeo.DestroyRenderState.entry","fastgeo.Subobj.CreateRenderState.entry",
                            "fastgeo.SM.CreatePhysicsState.entry","fastgeo.SM.FinalizeCreatePhysicsState.entry",
                            "fastgeo.SM.DestroyPhysicsState.entry","fastgeo.FinalizeDestroyPhysicsState.entry",
                            "fastgeo.ISM.CreatePhysicsState.entry","fastgeo.ISM.FinalizeCreatePhysicsState.entry",
                            "fastgeo.ISM.DestroyPhysicsState.entry","fastgeo.SM.GetDynProps.entry","fastgeo.ISM.GetDynProps.entry"},
                           true, "layout", nullptr, false))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        registry_ = Rip("ue5.GObjects");
        const auto* selected = profile_.Selected("ue5.ProcessEvent");
        if (!selected || !profile_.Address("ue5.ProcessEvent") || selected->values.at("entryOffset") != 5)
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        entry_ = profile_.Address("ue5.ProcessEvent") - selected->values.at("entryOffset");
        if (!profile_.MatchesEntry(&core_, "ue5.ProcessEvent.prologue", entry_, true))
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        LoadObjectLayout();
        LoadFurnitureStates();
        LoadFastGeoLayout();
    }
    template<class T> T Read(Address address) const {
        T value{};
        if (!address || core_.read_memory(core_.user, address,
                {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}).code != 0)
            LocalizedStatus("error.memory", "Engine object memory is unavailable");
        return value;
    }
    std::uint32_t Offset(std::string_view key) const { return profile_.Value(key, 1048576); }
    template<class T> T Member(Address object, std::string_view key) const { return Read<T>(object + Offset(key)); }
    Address ObjectAt(std::uint32_t index, std::uint32_t& serial) const {
        const auto& layout = object_layout_;
        const auto count = Read<std::int32_t>(registry_ + layout.count);
        const auto chunk_count = Read<std::int32_t>(registry_ + layout.num_chunks);
        if (count <= 0 || index >= static_cast<std::uint32_t>(count) || chunk_count <= 0 ||
            index / layout.chunk_size >= static_cast<std::uint32_t>(chunk_count)) return 0;
        const auto chunks = Read<Address>(registry_ + layout.items);
        const auto chunk = Read<Address>(chunks + (index / layout.chunk_size) * sizeof(Address));
        if (!chunk) return 0;
        const auto item = chunk + (index % layout.chunk_size) * layout.item_stride;
        serial = Read<std::uint32_t>(item + layout.serial);
        return Read<Address>(item + layout.object);
    }
    Handle Pin(Address object) const {
        if (!object) return {};
        const auto index = Read<std::int32_t>(object + object_layout_.internal_index);
        if (index < 0) return {};
        std::uint32_t serial{};
        if (ObjectAt(static_cast<std::uint32_t>(index), serial) != object) return {};
        return {(std::uint64_t(serial) << 32) | (std::uint64_t(index) + 1), objects_.generation(objects_.user)};
    }
    Address Resolve(Handle handle) const {
        if (!handle.id || !static_cast<std::uint32_t>(handle.id) || !handle.generation ||
            handle.generation != objects_.generation(objects_.user)) return 0;
        std::uint32_t serial{};
        const auto object = ObjectAt(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle), serial);
        return object && serial == ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle) &&
            Read<std::int32_t>(object + object_layout_.internal_index) ==
                static_cast<std::int32_t>(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle)) ? object : 0;
    }
    Handle FindHandle(std::string_view path) const {
        Handle handle{};
        if (objects_.find_exact(objects_.user, anomaly::sdk::StringView(path), &handle).code != 0) return {};
        return handle;
    }
    Address Find(std::string_view path) const { return Resolve(FindHandle(path)); }
    Address Require(std::string_view path) const {
        const auto result = Find(path);
        if (!result) LocalizedStatus("error.missing", "Engine object not found: {0}", path);
        return result;
    }
    std::string Name(Address object) const { return NameValue(Member<std::array<std::uint32_t, 2>>(object, "object.name")); }
    std::string Path(Address object) const {
        std::string path = Name(object);
        auto outer = Member<Address>(object, "object.outer");
        for (unsigned depth = 0; outer && depth < 32; ++depth) {
            path = Name(outer) + "." + path; outer = Member<Address>(outer, "object.outer");
        }
        return outer ? std::string{} : path;
    }
    Address Class(Address object) const { return Member<Address>(object, "object.class"); }
    bool IsA(Address object, std::string_view wanted) const {
        if (!object) return false;
        const auto type = Class(object);
        if (!type) return false;
        EnsureGenCache();
        const auto key = std::pair<Address, std::string_view>{type, wanted};
        if (const auto found = isa_cache_.find(key); found != isa_cache_.end()) return found->second;
        auto cur = type;
        bool matched{};
        for (unsigned depth = 0; cur && depth < 64; ++depth) {
            if (Name(cur) == wanted) { matched = true; break; }
            cur = Member<Address>(cur, "struct.super");
        }
        if (isa_cache_.size() < 4096) isa_cache_.emplace(std::pair<Address, std::string>{type, std::string(wanted)}, matched);
        return matched;
    }
    Field Property(Address type, const FieldSpec& spec, bool native_bool = true) const {
        auto field = Member<Address>(type, "struct.propertyLink");
        for (unsigned count = 0; field && count < 4096; ++count) {
            const auto name = Member<std::array<std::uint32_t,2>>(field,"field.name");
            if (NameValue(name) == spec.name) {
                const auto field_class = Member<Address>(field, "field.class");
                const auto kind = NameValue(Member<std::array<std::uint32_t, 2>>(field_class, "fieldClass.name"));
                const auto offset = Member<std::int32_t>(field, "property.offset");
                const auto size = Member<std::int32_t>(field, "property.size");
                const auto kinds = "|" + std::string(spec.type) + "|";
                if (offset < 0 || offset > 1048576 || size != static_cast<std::int32_t>(spec.size) ||
                    Member<std::int32_t>(field, "property.arrayDim") != 1 ||
                    kinds.find("|" + kind + "|") == std::string::npos)
                    LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                if (spec.structure) {
                    const auto structure = Member<Address>(field, "property.struct");
                    if (!structure || Name(structure) != spec.structure ||
                        Member<std::int32_t>(structure, "struct.size") != size)
                        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                }
                Field result{static_cast<std::size_t>(offset),spec.size,name};
                result.definition = field;
                if (kind == "BoolProperty") {
                    result.bool_byte = Member<std::uint8_t>(field,"bool.byteOffset");
                    result.bool_mask = Member<std::uint8_t>(field,"bool.fieldMask");
                    if (result.bool_byte >= result.size || !result.bool_mask ||
                        (native_bool && (result.bool_byte != 0 || result.bool_mask != 255)))
                        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                }
                return result;
            }
            field = Member<Address>(field, "property.next");
        }
        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
    }
    Address ObjectField(Address object, const char* name) const {
        const auto type = Class(object);
        EnsureGenCache();
        const auto key = std::pair<Address, std::string_view>{type, name};
        if (const auto found = object_field_cache_.find(key); found != object_field_cache_.end()) {
            return Read<Address>(object + found->second);
        }
        const auto offset = Property(type, {name, "ObjectProperty", sizeof(Address)}).offset;
        if (object_field_cache_.size() < 4096) object_field_cache_.emplace(std::pair<Address, std::string>{type, name}, offset);
        return Read<Address>(object + offset);
    }
    nlohmann::json InspectObject(std::string_view path) const {
        using Json = nlohmann::json;
        Json result{{"requested_path",path},{"found",false}};
        const auto object = Find(path);
        if (!object) return result;
        const auto type = Class(object);
        const auto outer = Member<Address>(object,"object.outer");
        result["found"] = true;
        result["path"] = Path(object);
        result["class"] = Path(type);
        result["outer"] = outer ? Json(Path(outer)) : Json(nullptr);
        auto& values = result["properties"] = Json::object();
        auto& unavailable = result["unavailable"] = Json::array();
        const auto object_size = Member<std::int32_t>(type,"struct.size");
        // Inspect only the declared fields below. Every read uses the current
        // runtime FProperty contract rather than cooked-package schema guesses.
        const auto inspect = [&](const FieldSpec& spec,const auto& decode) {
            try {
                const auto field = Property(type,spec,false);
                if (object_size <= 0 || field.offset > static_cast<std::size_t>(object_size) ||
                    field.size > static_cast<std::size_t>(object_size)-field.offset)
                    throw std::runtime_error("field_bounds");
                values[spec.name] = decode(object+field.offset,field);
            } catch (const std::exception&) { unavailable.push_back(spec.name); }
        };
        const auto reference = [&](const char* name,const char* kind = "ObjectProperty") {
            inspect({name,kind,sizeof(Address)},[&](Address address,const Field&) -> Json {
                const auto value = Read<Address>(address);
                return value ? Json(Path(value)) : Json(nullptr);
            });
        };
        const auto number = [&](const char* name) {
            inspect({name,"FloatProperty",sizeof(float)},[&](Address address,const Field&) {
                const auto value = Read<float>(address);
                if (!std::isfinite(value)) throw std::runtime_error("non_finite");
                return value;
            });
        };
        const auto boolean = [&](const char* name) {
            inspect({name,"BoolProperty",sizeof(std::uint8_t)},[&](Address address,const Field& field) {
                return (Read<std::uint8_t>(address+field.bool_byte)&field.bool_mask) != 0;
            });
        };
        const auto byte = [&](const char* name) {
            inspect({name,"EnumProperty|ByteProperty",sizeof(std::uint8_t)},[&](Address address,const Field&) {
                return Read<std::uint8_t>(address);
            });
        };
        const auto vector = [&](const char* name,const char* structure) {
            inspect({name,"StructProperty",sizeof(Vector),structure},[&](Address address,const Field&) {
                const auto value = Read<Vector>(address);
                if (!Finite(value)) throw std::runtime_error("non_finite");
                return value;
            });
        };
        const auto color = [&](const char* name) {
            inspect({name,"StructProperty",4,"Color"},[&](Address address,const Field&) {
                return Json{{"format","BGRA8"},{"bytes",Read<std::array<std::uint8_t,4>>(address)}};
            });
        };
        const auto lighting_channels = [&] {
            inspect({"LightingChannels","StructProperty",1,"LightingChannels"},[&](Address address,const Field& container) {
                const auto channel_type = Require("/Script/Engine.LightingChannels");
                Json channels = Json::object();
                for (const char* name : {"bChannel0","bChannel1","bChannel2"}) {
                    const auto field = Property(channel_type,{name,"BoolProperty",1},false);
                    if (field.offset >= container.size || field.size > container.size-field.offset)
                        throw std::runtime_error("field_bounds");
                    channels[name] = (Read<std::uint8_t>(address+field.offset+field.bool_byte)&field.bool_mask) != 0;
                }
                return channels;
            });
        };
        if (IsA(object,"StaticMesh")) {
            inspect({"StaticMaterials","ArrayProperty",sizeof(NativeArray)},[&](Address address,const Field& field) {
                const auto entries = [&](Address data,const Field& array,const char* structure,const auto& visit) {
                    const auto inner = Member<Address>(array.definition,"property.arrayInner");
                    if (!inner || Member<std::int32_t>(inner,"property.arrayDim") != 1 ||
                        NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name")) != "StructProperty")
                        throw std::runtime_error("material_array");
                    const auto entry = Member<Address>(inner,"property.struct");
                    const auto stride = Member<std::int32_t>(inner,"property.size");
                    const auto list = Read<NativeArray>(data);
                    if (!entry || Name(entry) != structure || stride <= 0 || Member<std::int32_t>(entry,"struct.size") != stride ||
                        list.count < 0 || list.count > list.capacity || list.count > 1024 || (list.count && !list.data))
                        throw std::runtime_error("material_layout");
                    visit(entry,list,static_cast<std::size_t>(stride));
                };
                const auto member = [&](Address entry,std::size_t size,const FieldSpec& spec) {
                    const auto f = Property(entry,spec);
                    if (f.offset+f.size > size) throw std::runtime_error("material_field");
                    return f.offset;
                };
                Json slots = Json::array();
                entries(address,field,"StaticMaterial",[&](Address entry,NativeArray list,std::size_t stride) {
                    const auto offset = member(entry,stride,{"MaterialInterface","ObjectProperty",sizeof(Address)});
                    for (int i=0;i<list.count;++i) {
                        auto mat = Read<Address>(list.data+i*stride+offset);
                        if (!mat) { slots.push_back(nullptr); continue; }
                        Json slot{{"material",Path(mat)}};
                        // Resolve instance overrides nearest first, without changing shared materials.
                        try {
                            auto& params = slot["scalar_overrides"] = Json::object();
                            for (int depth=0;mat && depth<8 && IsA(mat,"MaterialInstance");++depth) {
                                const auto cls = Class(mat);
                                const auto arr = Property(cls,{"ScalarParameterValues","ArrayProperty",sizeof(NativeArray)});
                                const auto size = Member<std::int32_t>(cls,"struct.size");
                                if (size<=0 || arr.offset+arr.size>static_cast<std::size_t>(size)) throw std::runtime_error("material_instance");
                                entries(mat+arr.offset,arr,"ScalarParameterValue",[&](Address row,NativeArray values,std::size_t step) {
                                    if (!values.count) return;
                                    const auto info = Require("/Script/Engine.MaterialParameterInfo");
                                    const auto bytes = static_cast<std::size_t>(Member<std::int32_t>(info,"struct.size"));
                                    const auto key = member(row,step,{"ParameterInfo","StructProperty",bytes,"MaterialParameterInfo"})
                                        +member(info,bytes,{"Name","NameProperty",sizeof(NativeName)});
                                    const auto value = member(row,step,{"ParameterValue","FloatProperty",sizeof(float)});
                                    for (int j=0;j<values.count;++j) {
                                        const auto at = values.data+j*step;
                                        const auto name = NameValue(Read<NativeName>(at+key));
                                        if (!params.contains(name)) params[name] = Read<float>(at+value);
                                    }
                                });
                                mat = ObjectField(mat,"Parent");
                            }
                        } catch (const std::exception&) { slot["scalar_overrides"] = nullptr; }
                        slots.push_back(std::move(slot));
                    }
                });
                return slots;
            });
        }
        if (IsA(object,"SceneComponent")) {
            vector("RelativeLocation","Vector"); vector("RelativeRotation","Rotator"); vector("RelativeScale3D","Vector");
            reference("AttachParent"); byte("Mobility");
            for (const char* name : {"bVisible","bHiddenInGame","bAbsoluteLocation","bAbsoluteRotation","bAbsoluteScale"}) boolean(name);
        }
        if (IsA(object,"Actor")) reference("RootComponent");
        if (IsA(object,"StaticMeshActor")) reference("StaticMeshComponent");
        if (IsA(object,"StaticMeshComponent")) reference("StaticMesh");
        if (IsA(object,"PrimitiveComponent")) {
            for (const char* name : {"bEmissiveLightSource","bAffectDynamicIndirectLighting","bAffectDistanceFieldLighting",
                                    "CastShadow","bVisibleInRayTracing"}) boolean(name);
            for (const char* name : {"MinDrawDistance","LDMaxDrawDistance","CachedMaxDrawDistance"}) number(name);
            lighting_channels();
        }
        if (IsA(object,"Light")) reference("LightComponent");
        if (IsA(object,"PointLight")) reference("PointLightComponent");
        if (IsA(object,"SpotLight")) reference("SpotLightComponent");
        if (IsA(object,"RectLight")) reference("RectLightComponent");
        if (IsA(object,"ChildActorComponent")) {
            reference("ChildActorClass","ClassProperty|ObjectProperty"); reference("ChildActorTemplate");
        }
        if (IsA(object,"LightComponentBase")) {
            for (const char* name : {"Brightness","Intensity","IndirectLightingIntensity","VolumetricScatteringIntensity"}) number(name);
            color("LightColor");
            for (const char* name : {"bAffectsWorld","CastShadows","CastStaticShadows","CastDynamicShadows",
                                    "bAffectTranslucentLighting","bTransmission","bCastVolumetricShadow","bCastDeepShadow",
                                    "bCastRaytracedShadow","bAffectReflection","bAffectGlobalIllumination","bLowImpactShadow"}) boolean(name);
            byte("CastRaytracedShadow");
        }
        if (IsA(object,"LightComponent")) {
            for (const char* name : {"Temperature","MaxDrawDistance","MaxDistanceFadeRange","SpecularScale","DiffuseScale",
                                    "ShadowResolutionScale","ShadowBias","ShadowSlopeBias","ShadowSharpen","ContactShadowLength",
                                    "IESBrightnessScale","LightFunctionFadeDistance","DisabledBrightness"}) number(name);
            for (const char* name : {"bUseTemperature","ContactShadowLengthInWS","CastTranslucentShadows","bUseIESBrightness",
                                    "bCastShadowsInLevelInstanceOnly"}) boolean(name);
            reference("IESTexture"); reference("LightFunctionMaterial");
            lighting_channels();
        }
        if (IsA(object,"LocalLightComponent")) {
            byte("IntensityUnits"); number("AttenuationRadius"); number("InverseExposureBlend");
        }
        if (IsA(object,"PointLightComponent")) {
            result["light_type"] = IsA(object,"SpotLightComponent") ? "spot" : "point";
            boolean("bUseInverseSquaredFalloff");
            for (const char* name : {"LightFalloffExponent","SourceRadius","SoftSourceRadius","SourceLength"}) number(name);
        }
        if (IsA(object,"SpotLightComponent")) { number("InnerConeAngle"); number("OuterConeAngle"); }
        if (IsA(object,"RectLightComponent")) {
            result["light_type"] = "rect";
            for (const char* name : {"SourceWidth","SourceHeight","BarnDoorAngle","BarnDoorLength","LightFunctionConeAngle"}) number(name);
            reference("SourceTexture");
            for (const char* name : {"SourceTextureScale","SourceTextureOffset"})
                inspect({name,"StructProperty",sizeof(std::array<float,2>),"Vector2f"},[&](Address address,const Field&) {
                    const auto value = Read<std::array<float,2>>(address);
                    if (!std::isfinite(value[0]) || !std::isfinite(value[1])) throw std::runtime_error("non_finite");
                    return value;
                });
        }
        if (IsA(object,"HTFurnitureActor")) {
            for (const char* name : {"ItemID","UsedItemID","DefaultUsedItemId"})
                inspect({name,"NameProperty",sizeof(NativeName)},[&](Address address,const Field&) { return NameValue(Read<NativeName>(address)); });
            for (const char* name : {"bWorldLayout","IsOnlineActor","IsStatic","bIsInRoomVolume","bIsChildFurniture","bIsClaimed"}) boolean(name);
            reference("mStaticMesh");
        }
        return result;
    }
    Function& Bind(const std::string& path, std::initializer_list<FieldSpec> specs) {
        auto found = functions_.find(path);
        if (found != functions_.end() && Resolve(found->second.handle)) return found->second;
        const auto function = Require(path);
        if (!IsA(function, "Function")) LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        Function bound{Pin(function), Member<std::uint16_t>(function, "function.size"), {}};
        if (!bound.handle.id || bound.size > 1024 ||
            Member<std::uint8_t>(function, "function.count") != specs.size() ||
            !(Member<std::uint32_t>(function, "function.flags") & Offset("function.nativeFlag")))
            LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        std::size_t end{};
        std::uint16_t returned = 0xffff;
        for (const auto& spec : specs) {
            const auto field = Property(function, spec);
            if (field.offset > bound.size || field.size > bound.size - field.offset)
                LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
            for (const auto& [unused, previous] : bound.fields) {
                static_cast<void>(unused);
                if (field.offset < previous.offset + previous.size && previous.offset < field.offset + field.size)
                    LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
            }
            bound.fields.emplace(spec.name, field);
            end = std::max(end, field.offset + field.size);
            if (std::string_view(spec.name) == "ReturnValue") returned = static_cast<std::uint16_t>(field.offset);
        }
        if (end != bound.size || returned != Member<std::uint16_t>(function, "function.return"))
            LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        return functions_.insert_or_assign(path, std::move(bound)).first->second;
    }
    template<class Fill> Parameters Call(std::string_view path, Address receiver, Fill fill) {
        const auto found = functions_.find(path);
        if (found == functions_.end()) throw std::out_of_range("Missing bound function");
        auto& function = found->second;
        Parameters parameters(function, l10n_); fill(parameters);
        const auto target = Resolve(function.handle);
        std::string guard = faulted_ ? "previous-native-fault" : !framework_.is_game_thread(framework_.user) ? "game-thread" : "";
        if (guard.empty()) {
            // Pin() already validates internal_index, live GObjects slot == receiver, and generation.
            const auto pinned = Pin(receiver);
            if (!pinned.id) guard = receiver ? "receiver-unregistered-"+std::to_string(Member<std::int32_t>(receiver,"object.internalIndex")) : "receiver-null";
            else if (!pinned.generation) guard = "receiver-generation";
            else if (!target) guard = "function";
        }
        if (!guard.empty()) {
            const std::array<std::string_view,2> arguments{path,guard};
            throw std::runtime_error(l10n_.Format("error.call_guard","Engine call failed: {0}, stage {1}",arguments));
        }
        std::uint32_t exception{};
        if (!InvokeNative(entry_, receiver, target, function.size ? parameters.bytes.data() : nullptr,&exception)) {
            faulted_ = true;
            const auto stage = "native-exception-"+std::to_string(exception);
            const std::array<std::string_view,2> arguments{path,stage};
            throw std::runtime_error(l10n_.Format("error.call_guard","Engine call failed: {0}, stage {1}",arguments));
        }
        return parameters;
    }
    Parameters Call(std::string_view path, Address receiver) { return Call(path, receiver, [](Parameters&) {}); }
    template<class T> void Set(Address object, const char* method, const char* argument, T value) {
        constexpr std::string_view prefix = "/Script/Engine.";
        const std::string_view suffix(method);
        if (prefix.size() + suffix.size() <= 128) {
            char buffer[128];
            std::memcpy(buffer, prefix.data(), prefix.size());
            std::memcpy(buffer + prefix.size(), suffix.data(), suffix.size());
            Call(std::string_view(buffer, prefix.size() + suffix.size()), object, [&](Parameters& p) { p.Put(argument, value); });
        } else {
            Call(std::string(prefix) + method, object, [&](Parameters& p) { p.Put(argument, value); });
        }
    }
    void Preflight() {
        const auto gen = objects_.generation(objects_.user);
        if (preflight_generation_ && preflight_generation_ == gen) return;
        Bind("/Script/Engine.KismetSystemLibrary:MakeSoftObjectPath",{{"PathString","StrProperty",16},{"ReturnValue","StructProperty",sizeof(SoftAssetPath),"SoftObjectPath"}});
        Bind("/Script/Engine.KismetSystemLibrary:LoadAsset",{{"WorldContextObject","ObjectProperty",8},{"Asset","SoftObjectProperty",sizeof(SoftAssetReference)},
            {"OnLoaded","DelegateProperty",16},{"LatentInfo","StructProperty",sizeof(LatentAction),"LatentActionInfo"}});
        Bind("/Script/Engine.Actor:K2_DestroyActor", {});
        Bind("/Script/Engine.Actor:IsActorBeingDestroyed", {{"ReturnValue", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetLifeSpan", {{"InLifespan", "FloatProperty", 4}});
        Bind("/Script/Engine.Actor:SetReplicates", {{"bInReplicates", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetReplicateMovement", {{"bInReplicateMovement", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetActorEnableCollision", {{"bNewActorEnableCollision", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:GetTransform", {{"ReturnValue", "StructProperty", sizeof(Transform), "Transform"}});
        Bind("/Script/Engine.Actor:K2_SetActorTransform", {{"NewTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bSweep", "BoolProperty", 1}, {"SweepHitResult", "StructProperty", 264, "HitResult"},
            {"bTeleport", "BoolProperty", 1}, {"ReturnValue", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:GetActorBounds", {{"bOnlyCollidingComponents", "BoolProperty", 1},
            {"Origin", "StructProperty", sizeof(Vector), "Vector"}, {"BoxExtent", "StructProperty", sizeof(Vector), "Vector"},
            {"bIncludeFromChildActors", "BoolProperty", 1}});
        Bind("/Script/Engine.SceneComponent:SetMobility", {{"NewMobility", "EnumProperty|ByteProperty", 1}});
        Bind("/Script/Engine.PrimitiveComponent:SetSimulatePhysics", {{"bSimulate", "BoolProperty", 1}});
        Bind("/Script/Engine.PrimitiveComponent:SetCollisionEnabled", {{"NewType", "EnumProperty|ByteProperty", 1}});
        Bind("/Script/Engine.PrimitiveComponent:SetCollisionResponseToAllChannels", {{"NewResponse", "EnumProperty|ByteProperty", 1}});
        Bind("/Script/Engine.StaticMeshComponent:SetStaticMesh", {{"NewMesh", "ObjectProperty", 8}, {"ReturnValue", "BoolProperty", 1}});
        Bind("/Script/Engine.StaticMeshComponent:GetLocalBounds", {{"Min", "StructProperty", sizeof(Vector), "Vector"},
            {"Max", "StructProperty", sizeof(Vector), "Vector"}});
        Bind("/Script/Engine.SkeletalMeshComponent:SetSkeletalMeshAsset", {{"NewMesh", "ObjectProperty", 8}});
        Bind("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", {{"WorldContextObject", "ObjectProperty", 8},
            {"ActorClass", "ClassProperty", 8}, {"SpawnTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"CollisionHandlingOverride", "EnumProperty|ByteProperty", 1}, {"Owner", "ObjectProperty", 8},
            {"TransformScaleMethod", "EnumProperty|ByteProperty", 1}, {"ReturnValue", "ObjectProperty", 8}});
        Bind("/Script/Engine.GameplayStatics:FinishSpawningActor", {{"Actor", "ObjectProperty", 8},
            {"SpawnTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"TransformScaleMethod", "EnumProperty|ByteProperty", 1}, {"ReturnValue", "ObjectProperty", 8}});
        Bind("/Script/Engine.PlayerController:DeprojectScreenPositionToWorld",{{"ScreenX","FloatProperty",4},{"ScreenY","FloatProperty",4},
            {"WorldLocation","StructProperty",sizeof(Vector),"Vector"},{"WorldDirection","StructProperty",sizeof(Vector),"Vector"},{"ReturnValue","BoolProperty",1}});
        Bind("/Script/Engine.KismetSystemLibrary:LineTraceSingle",{{"WorldContextObject","ObjectProperty",8},
            {"Start","StructProperty",sizeof(Vector),"Vector"},{"End","StructProperty",sizeof(Vector),"Vector"},
            {"TraceChannel","EnumProperty|ByteProperty",1},{"bTraceComplex","BoolProperty",1},{"ActorsToIgnore","ArrayProperty",16},
            {"DrawDebugType","EnumProperty|ByteProperty",1},{"OutHit","StructProperty",264,"HitResult"},{"bIgnoreSelf","BoolProperty",1},
            {"TraceColor","StructProperty",16,"LinearColor"},{"TraceHitColor","StructProperty",16,"LinearColor"},
            {"DrawTime","FloatProperty",4},{"ReturnValue","BoolProperty",1}});
        // Validate reflected actor/component ownership before any allocation.
        Property(Require("/Script/Engine.StaticMeshActor"), {"StaticMeshComponent", "ObjectProperty", 8});
        Property(Require("/Script/Engine.SkeletalMeshActor"), {"SkeletalMeshComponent", "ObjectProperty", 8});
        preflight_generation_ = gen;
    }
    void RequestMesh(std::string_view path,Handle owner,std::int32_t uuid) {
        const auto wide = NativeWide(path);
        if (wide.empty()) LocalizedStatus("error.asset_encoding","The asset path has invalid text encoding");
        const auto receiver = Require("/Script/Engine.Default__KismetSystemLibrary");
        const auto soft = Call("/Script/Engine.KismetSystemLibrary:MakeSoftObjectPath",receiver,[&](Parameters& p) {
            const auto count = static_cast<std::int32_t>(wide.size()+1);
            p.Put("PathString",NativeArray{reinterpret_cast<Address>(wide.c_str()),count,count});
        }).Get<SoftAssetPath>("ReturnValue");
        if (soft.subpath.data) {
            FreeNativeMemory(profile_.Address("ue5.FMemory.Free"),soft.subpath.data);
            LocalizedStatus("error.mesh","The engine did not accept this mesh");
        }
        // Engine-owned latent action; its callback target is our live actor.
        // No delegate or function pointer back into this DLL is retained.
        Call("/Script/Engine.KismetSystemLibrary:LoadAsset",receiver,[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Asset",SoftAssetReference{0,soft});
            p.Put("OnLoaded",std::array<std::uint8_t,16>{});
            LatentAction latent; latent.uuid = uuid; latent.target = Resolve(owner); p.Put("LatentInfo",latent);
        });
    }
    Address ResolveLoadedAsset(std::string_view path) const {
        EnsureGenCache();
        if (const auto found = mesh_handle_cache_.find(path); found != mesh_handle_cache_.end()) {
            // An unloaded asset's slot can be reused between blueprint imports.
            // Never satisfy a path lookup with a different object in that slot.
            if (const auto object = Resolve(found->second); object && Path(object) == path) return object;
            mesh_handle_cache_.erase(found);
        }
        const auto handle = FindHandle(path);
        const auto resolved = Resolve(handle);
        if (resolved && mesh_handle_cache_.size() < 8192) mesh_handle_cache_.emplace(std::string(path), handle);
        return resolved;
    }
    bool MeshLoaded(std::string_view path) const { return ResolveLoadedAsset(path) != 0; }
    RegistryBinding PrepareRegistry() {
        Bind("/Script/AssetRegistry.AssetRegistryHelpers:GetAssetRegistry",{{"ReturnValue","InterfaceProperty",16}});
        struct Interface { Address object{},pointer{}; };
        const auto result = Call("/Script/AssetRegistry.AssetRegistryHelpers:GetAssetRegistry",Require("/Script/AssetRegistry.Default__AssetRegistryHelpers")).Get<Interface>("ReturnValue");
        if (!result.pointer)
            LocalizedStatus("error.catalog_api","The asset registry is unavailable");
        RegistryBinding binding; binding.registry = result.pointer;
        binding.query = Read<Address>(Read<Address>(result.pointer)+Offset("registry.queryVtableOffset"));
        if (!profile_.MatchesEntry(&core_,"ue5.AssetRegistry.Query.entry",binding.query,true))
            LocalizedStatus("error.catalog_api","The asset registry is unavailable");
        const auto class_path = [&](const char* path) {
            const auto type = Require(path);
            return NativeAssetPath{Member<NativeName>(Member<Address>(type,"object.outer"),"object.name"),Member<NativeName>(type,"object.name")};
        };
        binding.static_mesh = class_path("/Script/Engine.StaticMesh"); binding.skeletal_mesh = class_path("/Script/Engine.SkeletalMesh");
        const auto data = Require("/Script/CoreUObject.AssetData");
        binding.stride = Offset("assetData.size"); binding.package_offset = Offset("assetData.package"); binding.name_offset = Offset("assetData.name");
        if (Member<std::int32_t>(data,"struct.size") != binding.stride ||
            Property(data,{"PackageName","NameProperty",8}).offset != binding.package_offset ||
            Property(data,{"AssetName","NameProperty",8}).offset != binding.name_offset ||
            binding.package_offset+8 > binding.stride || binding.name_offset+8 > binding.stride)
            LocalizedStatus("error.catalog_api","The asset registry is unavailable");
        return binding;
    }
    // Worker only. Native registry synchronization and allocations stay inside
    // the engine. Copy names, release every asset-data record, then decode them.
    std::vector<Asset> RegistryAssets(const RegistryBinding& binding,const std::atomic<bool>& stop) const {
        std::vector<Asset> result;
        for (const bool skeletal : {false,true}) {
            NativeArray records;
            const auto ok = QueryAssetRecords(binding.query,binding.registry,skeletal ? binding.skeletal_mesh : binding.static_mesh,records);
            struct Release {
                Address destroy,free_memory; NativeArray& data;
                ~Release() { ReleaseAssetRecords(destroy,free_memory,data); }
            } release{profile_.Address("ue5.AssetData.DestroyRange"),profile_.Address("ue5.FMemory.Free"),records};
            if (!ok || records.count < 0 || records.capacity < records.count || records.capacity > 1000000 ||
                (records.count && !records.data)) LocalizedStatus("error.catalog_api","The asset registry is unavailable");
            std::vector<NativeAssetPath> paths; paths.reserve(records.count);
            std::vector<std::uint8_t> block(binding.stride*512);
            for (std::int32_t at = 0; at < records.count && !stop.load(); at += 512) {
                const auto count = std::min(512,records.count-at); const auto size = binding.stride*count;
                if (core_.read_memory(core_.user,records.data+binding.stride*at,{block.data(),size}).code != 0)
                    LocalizedStatus("error.catalog_api","The asset registry is unavailable");
                for (int i = 0; i < count; ++i) {
                    NativeAssetPath path;
                    std::memcpy(&path.package,block.data()+i*binding.stride+binding.package_offset,8);
                    std::memcpy(&path.asset,block.data()+i*binding.stride+binding.name_offset,8); paths.push_back(path);
                }
            }
            ReleaseAssetRecords(release.destroy,release.free_memory,records); records = {};
            for (const auto& path : paths) {
                if (stop.load()) return {};
                auto text = NameValue(path.package)+"."+NameValue(path.asset);
                if (AssetPath(text)) result.push_back({std::move(text),skeletal,{}});
            }
        }
        return result;
    }
    void PreviewPreflight() {
        if (!core_.write_memory || !profile_.Address("ue5.Texture.GetResource") || !profile_.Address("ue5.SceneCapture.Deferred"))
            LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        Bind("/Script/Engine.GameplayStatics:SpawnObject",{{"ObjectClass","ClassProperty",8},{"Outer","ObjectProperty",8},{"ReturnValue","ObjectProperty",8}});
        Bind("/Script/Engine.KismetRenderingLibrary:ResizeRenderTarget2D",{{"TextureRenderTarget","ObjectProperty",8},{"Width","IntProperty",4},{"Height","IntProperty",4}});
        Bind("/Script/Engine.KismetRenderingLibrary:ReleaseRenderTarget2D",{{"TextureRenderTarget","ObjectProperty",8}});
        Bind("/Script/Engine.SceneCaptureComponent:ClearShowOnlyComponents",{});
        Bind("/Script/Engine.SceneCaptureComponent:ShowOnlyActorComponents",{{"InActor","ObjectProperty",8},{"bIncludeFromChildActors","BoolProperty",1}});
        Bind("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",{{"InShowFlagSettings","ArrayProperty",16}});
        Bind("/Script/Engine.PrimitiveComponent:SetVisibleInSceneCaptureOnly",{{"bValue","BoolProperty",1}});
        Bind("/Script/Engine.KismetSystemLibrary:SetObjectPropertyByName",{{"Object","ObjectProperty",8},{"PropertyName","NameProperty",8},{"Value","ObjectProperty",8}});
        Bind("/Script/Engine.KismetSystemLibrary:SetBoolPropertyByName",{{"Object","ObjectProperty",8},{"PropertyName","NameProperty",8},{"Value","BoolProperty",1}});
        const auto flags = Require("/Script/Engine.EngineShowFlagsSetting");
        if (Member<std::int32_t>(flags,"struct.size") != sizeof(ShowFlagSetting) ||
            Property(flags,{"ShowFlagName","StrProperty",sizeof(NativeArray)}).offset != offsetof(ShowFlagSetting,name) ||
            Property(flags,{"Enabled","BoolProperty",sizeof(bool)}).offset != offsetof(ShowFlagSetting,enabled))
            LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
    }
    void ConfigureCapture(Address component) {
        SetNamed(component,"bCaptureEveryFrame","SetBoolPropertyByName",false);
        SetNamed(component,"bCaptureOnMovement","SetBoolPropertyByName",false);
        // One-shot captures still need a view state for their own exposure.
        // Persisting it does not enable continuous capture.
        SetNamed(component,"bAlwaysPersistRenderingState","SetBoolPropertyByName",true);
        SetNamed(component,"bUseRayTracingIfEnabled","SetBoolPropertyByName",false);
        WriteProperty(component,{"PrimitiveRenderMode","EnumProperty|ByteProperty",1},std::uint8_t{2});
        // Unlit capture sends a lit material's base color to emissive, while
        // retaining the game's emissive materials in the normal color pass.
        WriteProperty(component,{"CaptureSource","EnumProperty|ByteProperty",1},CaptureSource::FinalColorLDR);
        WriteProperty(component,{"UnlitViewmode","EnumProperty|ByteProperty",1},CaptureUnlitViewmode::Capture);
        WriteProperty(component,{"FOVAngle","FloatProperty",4},45.0f);
        WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},3.0f);
        ConfigureCapturePostProcess(component,CaptureLighting::Studio);
        // Engine show-flag identifiers are runtime data, not UI text. Only the
        // capture's view is affected; the world's rendering stays unchanged.
        const std::wstring_view disabled[]{L"Fog",L"Atmosphere",L"VolumetricFog",L"VolumetricCloud",
            L"Lighting",L"DirectLighting",L"DynamicShadows",L"AmbientOcclusion",L"GlobalIllumination",L"LumenGlobalIllumination",
            L"LumenReflections",L"ScreenSpaceReflections",L"ReflectionEnvironment",L"PathTracing",
            L"MotionBlur",L"TemporalAA",L"DepthOfField",L"Bloom",L"ScreenPercentage",L"LocalExposure",
            L"ColorGrading",L"PostProcessMaterial"};
        const std::wstring_view enabled[]{L"PostProcessing",L"EyeAdaptation",L"Tonemapper"};
        std::array<ShowFlagSetting,std::size(disabled)+std::size(enabled)> flags{};
        for (std::size_t i = 0; i < flags.size(); ++i) {
            const bool on = i >= std::size(disabled);
            const auto name = on ? enabled[i-std::size(disabled)] : disabled[i];
            const auto count = static_cast<std::int32_t>(name.size()+1);
            flags[i].name = {reinterpret_cast<Address>(name.data()),count,count};
            flags[i].enabled = on;
        }
        Call("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",component,[&](Parameters& p) {
            p.Put("InShowFlagSettings",NativeArray{reinterpret_cast<Address>(flags.data()),
                static_cast<std::int32_t>(flags.size()),static_cast<std::int32_t>(flags.size())});
        });
    }
    enum class CaptureLighting { Scene, Studio };
    void ConfigureCapturePostProcess(Address component,CaptureLighting lighting) {
        const auto type = Require("/Script/Engine.PostProcessSettings");
        const auto size = Member<std::int32_t>(type,"struct.size");
        if (size <= 0 || size > 65536) LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        const auto container = Property(Class(component),{"PostProcessSettings","StructProperty",static_cast<std::size_t>(size),"PostProcessSettings"});
        if (container.offset+size > Member<std::int32_t>(Class(component),"struct.size"))
            LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        const auto write = [&]<class T>(const FieldSpec& spec,const T& value) {
            const auto field = Property(type,spec,false);
            if (field.offset+field.size > static_cast<std::size_t>(size))
                LocalizedStatus("error.property","Engine field contract mismatch: {0}",spec.name);
            auto address = component+container.offset+field.offset;
            if constexpr (std::is_same_v<T,bool>) {
                address += field.bool_byte;
                const auto bits = static_cast<std::uint8_t>((Read<std::uint8_t>(address)&~field.bool_mask)|(value ? field.bool_mask : 0));
                if (core_.write_memory(core_.user,address,{&bits,1}).code != 0)
                    LocalizedStatus("error.property","Engine field contract mismatch: {0}",spec.name);
            } else if (field.size != sizeof(value) ||
                core_.write_memory(core_.user,address,{reinterpret_cast<const std::uint8_t*>(&value),sizeof(value)}).code != 0)
                LocalizedStatus("error.property","Engine field contract mismatch: {0}",spec.name);
        };
        // Only the asset preview needs fixed exposure. World photos retain
        // the current lighting and grading when suppressing lens falloff.
        if (lighting == CaptureLighting::Studio) {
            write({"bOverride_AutoExposureMethod","BoolProperty",1},true);
            write({"AutoExposureMethod","EnumProperty|ByteProperty",1},std::uint8_t{2});
            write({"bOverride_AutoExposureApplyPhysicalCameraExposure","BoolProperty",1},true);
            write({"AutoExposureApplyPhysicalCameraExposure","BoolProperty",1},false);
            write({"bOverride_AutoExposureBias","BoolProperty",1},true);
            write({"AutoExposureBias","FloatProperty",4},1.0f);
            write({"bOverride_AutoExposureBiasCurve","BoolProperty",1},true);
            write({"AutoExposureBiasCurve","ObjectProperty",8},Address{});
            write({"bOverride_SceneColorTint","BoolProperty",1},true);
            write({"SceneColorTint","StructProperty",16,"LinearColor"},std::array<float,4>{1,1,1,1});
        }
        write({"bOverride_VignetteIntensity","BoolProperty",1},true);
        write({"VignetteIntensity","FloatProperty",4},0.0f);
        WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},1.0f);
    }
    void CaptureDeferred(Handle component) {
        const auto object = Resolve(component);
        if (faulted_ || !framework_.is_game_thread(framework_.user) || !IsA(object,"SceneCaptureComponent2D") ||
            !InvokeDeferredCapture(profile_.Address("ue5.SceneCapture.Deferred"),object)) {
            faulted_ = true;
            LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        }
    }
    void PreviewOnly(const LiveItem& model) {
        const auto actor = Resolve(model.actor);
        const auto body = ObjectField(actor,IsA(actor,"SkeletalMeshActor") ? "SkeletalMeshComponent" : "StaticMeshComponent");
        Set(body,"PrimitiveComponent:SetVisibleInSceneCaptureOnly","bValue",true);
    }
    LiveItem SpawnAuxiliary(const char* class_path,const Pose& pose) {
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
        const auto transform = NativeTransform(pose);
        const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass",statics,[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("ActorClass",Require(class_path)); p.Put("SpawnTransform",transform);
            p.Put("CollisionHandlingOverride",std::uint8_t{1}); p.Put("Owner",Address{}); p.Put("TransformScaleMethod",std::uint8_t{0});
        }).Get<Address>("ReturnValue");
        if (!actor) LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        try {
            // Complete deferred construction before invoking actor/component
            // instance methods: capture actors are not usable before this step.
            if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor",statics,[&](Parameters& p) {
                p.Put("Actor",actor); p.Put("SpawnTransform",transform); p.Put("TransformScaleMethod",std::uint8_t{0});
            }).Get<Address>("ReturnValue") != actor) LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
            Set(actor,"Actor:SetReplicates","bInReplicates",false);
            Set(actor,"Actor:SetReplicateMovement","bInReplicateMovement",false);
            Set(actor,"Actor:SetActorEnableCollision","bNewActorEnableCollision",false);
            Set(ObjectField(actor,"RootComponent"),"SceneComponent:SetMobility","NewMobility",std::uint8_t{2});
            Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
            const auto handle = Pin(actor);
            if (!handle.id) LocalizedStatus("error.spawn", "The engine could not create this object");
            return {0,Item{{},pose,false},handle};
        } catch (...) { try { Call("/Script/Engine.Actor:K2_DestroyActor",actor); } catch (...) {} throw; }
    }
    template<class T> void SetNamed(Address object,const char* property,const char* method,const T& value) {
        const auto field = Property(Class(object),{property,std::is_same_v<T,bool> ? "BoolProperty" : "ObjectProperty",sizeof(T)},false);
        Call(std::string("/Script/Engine.KismetSystemLibrary:")+method,Require("/Script/Engine.Default__KismetSystemLibrary"),[&](Parameters& p) {
            p.Put("Object",object); p.Put("PropertyName",field.name); p.Put("Value",value);
        });
    }
    template<class T> void WriteProperty(Address object,const FieldSpec& spec,const T& value) {
        const auto type = Class(object); const auto field = Property(type,spec);
        const auto size = Member<std::int32_t>(type,"struct.size");
        if (field.size != sizeof(value) || size <= 0 || field.offset+sizeof(value) > static_cast<std::size_t>(size) ||
            core_.write_memory(core_.user,object+field.offset,{reinterpret_cast<const std::uint8_t*>(&value),sizeof(value)}).code != 0)
            LocalizedStatus("error.property","Engine field contract mismatch: {0}",spec.name);
    }
    void ConfigureSceneCapture(Address component,float fov,bool inherit_vignette) {
        SetNamed(component,"bCaptureEveryFrame","SetBoolPropertyByName",false);
        SetNamed(component,"bCaptureOnMovement","SetBoolPropertyByName",false);
        SetNamed(component,"bAlwaysPersistRenderingState","SetBoolPropertyByName",true);
        SetNamed(component,"bUseRayTracingIfEnabled","SetBoolPropertyByName",false);
        WriteProperty(component,{"PrimitiveRenderMode","EnumProperty|ByteProperty",1},std::uint8_t{1});
        WriteProperty(component,{"CaptureSource","EnumProperty|ByteProperty",1},CaptureSource::FinalColorLDR);
        WriteProperty(component,{"FOVAngle","FloatProperty",4},fov);
        WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},1.0f);
        if (inherit_vignette) WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},0.0f);
        else ConfigureCapturePostProcess(component,CaptureLighting::Scene);
        // Engine show-flag names are runtime data. Screen HUDs and host ImGui
        // are never part of this scene view; in-world widgets are disabled too.
        const std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA"};
        std::array<ShowFlagSetting,std::size(hidden)> flags{};
        for (std::size_t i = 0; i < flags.size(); ++i) {
            const auto count = static_cast<std::int32_t>(hidden[i].size()+1);
            flags[i].name = {reinterpret_cast<Address>(hidden[i].data()),count,count};
        }
        const auto count = static_cast<std::int32_t>(flags.size());
        Call("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",component,[&](Parameters& p) {
            p.Put("InShowFlagSettings",NativeArray{reinterpret_cast<Address>(flags.data()),
                count,count});
        });
    }
    Handle CreateSharedTarget(Address capture_component,std::uint32_t size,std::uint32_t height = 0) {
        const auto target = Call("/Script/Engine.GameplayStatics:SpawnObject",Require("/Script/Engine.Default__GameplayStatics"),[&](Parameters& p) {
            p.Put("ObjectClass",Require("/Script/Engine.TextureRenderTarget2D")); p.Put("Outer",World());
        }).Get<Address>("ReturnValue");
        if (!IsA(target,"TextureRenderTarget2D")) LocalizedStatus("error.preview_api","The native model preview interfaces are unavailable");
        // Set sharing before the first RHI allocation. Resize enqueues creation;
        // there is no ReadPixels, FlushRenderingCommands or CPU readback here.
        SetNamed(target,"bGPUSharedFlag","SetBoolPropertyByName",true);
        SetNamed(target,"bAutoGenerateMips","SetBoolPropertyByName",false);
        WriteProperty(target,{"RenderTargetFormat","EnumProperty|ByteProperty",1},std::uint8_t{2});
        WriteProperty(target,{"TargetGamma","FloatProperty",4},2.2f);
        WriteProperty(target,{"ClearColor","StructProperty",16,"LinearColor"},std::array<float,4>{0.04f,0.045f,0.055f,1});
        SetNamed(capture_component,"TextureTarget","SetObjectPropertyByName",target);
        Call("/Script/Engine.KismetRenderingLibrary:ResizeRenderTarget2D",Require("/Script/Engine.Default__KismetRenderingLibrary"),[&](Parameters& p) {
            p.Put("TextureRenderTarget",target); p.Put("Width",static_cast<std::int32_t>(size)); p.Put("Height",static_cast<std::int32_t>(height ? height : size));
        });
        return Pin(target);
    }
    void ReleaseSharedTarget(Handle component,Handle target) {
        const auto texture = Resolve(target);
        if (!texture) return;
        if (const auto receiver = Resolve(component)) SetNamed(receiver,"TextureTarget","SetObjectPropertyByName",Address{});
        Call("/Script/Engine.KismetRenderingLibrary:ReleaseRenderTarget2D",Require("/Script/Engine.Default__KismetRenderingLibrary"),[&](Parameters& p) {
            p.Put("TextureRenderTarget",texture);
        });
    }
    // Render-domain access to this plugin's pinned capture target. Both virtual
    // getters are validated at their controlled entries; only the native D3D12
    // resource is exported to a temporary shared NT handle, never to the SDK.
    Address ShareTarget(Handle target,std::uint32_t& pending_stage) const {
        pending_stage = 0;
        const auto texture = Resolve(target);
        if (!texture || !IsA(texture,"TextureRenderTarget2D")) return 0;
        pending_stage = 1; Address resource{};
        if (!InvokeAccessor(profile_.Address("ue5.Texture.GetResource"),texture,&resource))
            LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        if (!resource) return 0;
        const auto base = resource+Offset("renderTarget.baseOffset");
        const auto getter = Read<Address>(Read<Address>(base)+Offset("renderTarget.rhiRefVtableOffset"));
        if (!profile_.MatchesEntry(&core_,"ue5.RenderTarget.RhiRef.entry",getter,true))
            LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        Address reference{};
        if (!InvokeAccessor(getter,base,&reference) || !reference)
            LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        pending_stage = 2; const auto rhi = Read<Address>(reference);
        if (!rhi) return 0;
        const auto native_getter = Read<Address>(Read<Address>(rhi)+Offset("rhiTexture.nativeResourceVtableOffset"));
        if (!profile_.MatchesEntry(&core_,"ue5.RHITexture.NativeResource.entry",native_getter,true))
            LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        pending_stage = 3; Address native{},shared{};
        if (!InvokeAccessor(native_getter,rhi,&native)) LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        if (!native) return 0;
        if (!ExportSharedNative(native,&shared)) LocalizedStatus("error.preview_gpu","The model preview GPU resource is unavailable");
        return shared;
    }
    Handle WorldForActor(Handle actor) {
        const auto object = Resolve(actor); if (!object) return {};
        const auto level = Member<Address>(object,"object.outer"); if (!level) return {};
        if (level != level_) {
            if (!IsA(level,"Level")) return {};
            level_world_ = Property(Class(level),{"OwningWorld","ObjectProperty",sizeof(Address)});
            level_ = level;
        }
        const auto world = Read<Address>(level+level_world_.offset);
        if (!world || !IsA(world,"World")) return {};
        return Pin(world);
    }
    void SetWorld(Handle world,Handle controller) {
        if (active_world_.id != world.id || active_world_.generation != world.generation) {
            kismet_system_library_ = {};
            source_lighting_cache_.clear(); source_mesh_lighting_cache_.clear();
            ResetIsmPools();
        }
        active_world_ = world;
        active_controller_ = controller;
    }
    Address World() const {
        const auto world = Resolve(active_world_);
        if (!world) LocalizedStatus("error.changed","The world changed; submit the action again");
        return world;
    }
    std::pair<Vector,Vector> CursorRay(Handle controller,editor::Point screen) {
        const auto ray = Call("/Script/Engine.PlayerController:DeprojectScreenPositionToWorld",Resolve(controller),[&](Parameters& p) {
            p.Put("ScreenX",screen[0]); p.Put("ScreenY",screen[1]);
        });
        if (!ray.Get<bool>("ReturnValue")) LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        return {ray.Get<Vector>("WorldLocation"),ray.Get<Vector>("WorldDirection")};
    }
    std::pair<Vector,Vector> DropPoint(Handle controller,Handle pawn,editor::Point screen,double distance) {
        const auto [start,direction] = CursorRay(controller,screen);
        const auto end = editor::geometry::Add(start,editor::geometry::Scale(direction,100000));
        std::array<Address,1> ignored{Resolve(pawn)};
        const auto hit = TraceRay(start,end,std::span<Address>(ignored.data(),ignored[0] ? 1 : 0));
        return hit.value_or(std::pair{editor::geometry::Add(start,editor::geometry::Scale(direction,distance)),Vector{0,0,1}});
    }
    std::optional<std::pair<Vector,Vector>> TraceRay(const Vector& start,const Vector& end,std::span<Address> ignored,Address* component = nullptr,bool complex = true) {
        const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingle",KismetSystemLibrary(),[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Start",start); p.Put("End",end); p.Put("TraceChannel",std::uint8_t{0});
            p.Put("bTraceComplex",complex); p.Put("ActorsToIgnore",NativeArray{reinterpret_cast<Address>(ignored.data()),static_cast<std::int32_t>(ignored.size()),static_cast<std::int32_t>(ignored.size())});
            p.Put("DrawDebugType",std::uint8_t{0}); p.Put("bIgnoreSelf",true);
        });
        if (!trace.Get<bool>("ReturnValue")) return {};
        const auto hit = trace.Get<std::array<std::uint8_t,264>>("OutHit");
        EnsureGenCache();
        if (!hit_result_fields_cached_) {
            const auto structure = CachedRequire(hit_result_struct_, "/Script/Engine.HitResult");
            hit_impact_point_ = Property(structure,{"ImpactPoint","StructProperty",sizeof(Vector),"Vector_NetQuantize"});
            hit_impact_normal_ = Property(structure,{"ImpactNormal","StructProperty",sizeof(Vector),"Vector_NetQuantizeNormal"});
            hit_result_fields_cached_ = true;
        }
        if (hit_impact_point_.offset+sizeof(Vector) > hit.size() || hit_impact_normal_.offset+sizeof(Vector) > hit.size())
            LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        Vector point{},up{}; std::memcpy(point.data(),hit.data()+hit_impact_point_.offset,sizeof(Vector)); std::memcpy(up.data(),hit.data()+hit_impact_normal_.offset,sizeof(Vector));
        if (!Finite(point) || !Finite(up)) LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        if (component) {
            if (!EnsureBreakHit()) TerrainUnavailable();
            const auto broken = Call("/Script/Engine.GameplayStatics:BreakHitResult",CachedRequire(gameplay_statics_, "/Script/Engine.Default__GameplayStatics"),
                [&](Parameters& p) { p.Put("Hit",hit); });
            *component = broken.Get<Address>("HitComponent");
        }
        return std::pair{point,up};
    }
    bool PuddlesDisabled() const { return puddles_.front().collection.id != 0; }
    void RestorePuddles() {
        const auto saved = std::exchange(puddles_,{});
        if (!Resolve(active_world_)) return;
        for (const auto& p : saved) {
            // Leave a newer weather update alone if it already replaced our zero.
            if (p.saved && Resolve(p.collection) && PuddleCoverage(p) == 0.f) PuddleCoverage(p,p.saved);
        }
    }
    void SyncPuddles(bool disable) {
        if (!disable) {
            if (PuddlesDisabled()) RestorePuddles();
            return;
        }
        if (!PuddlesDisabled()) BindPuddles();
        // Both weather collections can be refreshed by the game. Keep the latest
        // nonzero coverage for restoration; do not touch wetness or rainfall.
        try {
            for (auto& p : puddles_) {
                const float current = PuddleCoverage(p);
                if (current == 0.f) continue;
                p.saved = current;
                PuddleCoverage(p,0.f);
                if (PuddleCoverage(p) != 0.f) PuddlesUnavailable();
            }
        } catch (...) {
            RestorePuddles();
            throw;
        }
    }
    // A Pawn profile sweep does not use the character's movement filters.
    // Ask its movement component about a hypothetical position without moving it.
    nlohmann::json CharacterFloor(Handle pawn,const Vector& start,float distance) {
        const auto actor = Resolve(pawn);
        const auto movement = actor && IsA(actor,"Character") ? ObjectField(actor,"CharacterMovement") : Address{};
        const auto capsule = movement ? ObjectField(actor,"CapsuleComponent") : Address{};
        if (!movement || !IsA(movement,"CharacterMovementComponent") || !capsule ||
            !IsA(capsule,"CapsuleComponent") || !EnsureBreakHit())
            LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        constexpr auto get_size = "/Script/Engine.CapsuleComponent:GetScaledCapsuleSize";
        constexpr auto compute = "/Script/Engine.CharacterMovementComponent:K2_ComputeFloorDist";
        Bind(get_size,{{"OutRadius","FloatProperty",sizeof(float)},{"OutHalfHeight","FloatProperty",sizeof(float)}});
        const auto size = Call(get_size,capsule);
        const auto radius = size.Get<float>("OutRadius");
        const auto type = Require("/Script/Engine.FindFloorResult");
        const auto bytes = static_cast<std::size_t>(Member<std::int32_t>(type,"struct.size"));
        Bind(compute,{{"CapsuleLocation","StructProperty",sizeof(Vector),"Vector"},{"LineDistance","FloatProperty",sizeof(float)},
            {"SweepDistance","FloatProperty",sizeof(float)},{"SweepRadius","FloatProperty",sizeof(float)},
            {"FloorResult","StructProperty",bytes,"FindFloorResult"}});
        const auto walkable = Property(type,{"bWalkableFloor","BoolProperty",1},false);
        const auto impact = Property(type,{"HitResult","StructProperty",sizeof(TraceHit),"HitResult"});
        if (impact.offset+impact.size>bytes || walkable.offset+walkable.bool_byte>=bytes)
            LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        const auto result = Call(compute,movement,[&](Parameters& p) {
            p.Put("CapsuleLocation",start); p.Put("LineDistance",distance);
            p.Put("SweepDistance",distance); p.Put("SweepRadius",radius);
        });
        const auto floor = result.bytes.data()+result.function.fields.at("FloorResult").offset;
        TraceHit raw{};
        std::memcpy(raw.data(),floor+impact.offset,sizeof(raw));
        const auto hit = Call("/Script/Engine.GameplayStatics:BreakHitResult",CachedRequire(gameplay_statics_, "/Script/Engine.Default__GameplayStatics"),
            [&](Parameters& p) { p.Put("Hit",raw); });
        nlohmann::json info{{"hit",hit.Get<bool>("bBlockingHit")},{"walkable",(floor[walkable.offset+walkable.bool_byte]&walkable.bool_mask)!=0},
            {"radius",radius},{"half_height",size.Get<float>("OutHalfHeight")},{"initial_overlap",hit.Get<bool>("bInitialOverlap")}};
        if (const auto component = hit.Get<Address>("HitComponent")) {
            info["component"] = Name(Class(component));
            info["position"] = hit.Get<Vector>("ImpactPoint");
            info["normal"] = hit.Get<Vector>("ImpactNormal");
            if (IsA(component,"StaticMeshComponent"))
                if (const auto mesh = ObjectField(component,"StaticMesh")) info["asset"] = Path(mesh);
        }
        return info;
    }
    struct PawnHit { Vector point,normal,center; float distance; bool initial; };
    std::optional<PawnHit> TracePawn(const Vector& start,const Vector& end,std::span<Address> ignored,
                                    float radius,float half_height,bool complex) {
        if (!EnsureBreakHit() || !EnsureNameConversion()) LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        const auto profile = MakeNativeName(L"Pawn");
        if (profile == NativeName{}) LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        constexpr auto sweep = "/Script/Engine.KismetSystemLibrary:CapsuleTraceSingleByProfile";
        Bind(sweep,{{"WorldContextObject","ObjectProperty",sizeof(Address)},
            {"Start","StructProperty",sizeof(Vector),"Vector"},{"End","StructProperty",sizeof(Vector),"Vector"},
            {"Radius","FloatProperty",sizeof(float)},{"HalfHeight","FloatProperty",sizeof(float)},
            {"ProfileName","NameProperty",sizeof(NativeName)},{"bTraceComplex","BoolProperty",1},
            {"ActorsToIgnore","ArrayProperty",sizeof(NativeArray)},{"DrawDebugType","EnumProperty|ByteProperty",1},
            {"OutHit","StructProperty",sizeof(TraceHit),"HitResult"},{"bIgnoreSelf","BoolProperty",1},
            {"TraceColor","StructProperty",16,"LinearColor"},{"TraceHitColor","StructProperty",16,"LinearColor"},
            {"DrawTime","FloatProperty",sizeof(float)},{"ReturnValue","BoolProperty",1}});
        const auto trace = Call(sweep,KismetSystemLibrary(),[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Start",start); p.Put("End",end);
            p.Put("Radius",radius); p.Put("HalfHeight",half_height); p.Put("ProfileName",profile);
            p.Put("bTraceComplex",complex); p.Put("bIgnoreSelf",true); p.Put("DrawDebugType",std::uint8_t{0});
            const auto count = static_cast<std::int32_t>(ignored.size());
            p.Put("ActorsToIgnore",NativeArray{reinterpret_cast<Address>(ignored.data()),count,count});
        });
        if (!trace.Get<bool>("ReturnValue")) return {};
        const auto hit = Call("/Script/Engine.GameplayStatics:BreakHitResult",CachedRequire(gameplay_statics_, "/Script/Engine.Default__GameplayStatics"),
            [&](Parameters& p) { p.Put("Hit",trace.Get<TraceHit>("OutHit")); });
        return PawnHit{hit.Get<Vector>("ImpactPoint"),hit.Get<Vector>("ImpactNormal"),hit.Get<Vector>("Location"),
                       hit.Get<float>("Distance"),hit.Get<bool>("bInitialOverlap")};
    }
    struct BoxHit { bool blocked{},initial{}; float depth{}; Vector point{},normal{}; };
    BoxHit TraceBox(const Vector& center,const Vector& extent,std::span<Address> ignored) {
        Bind("/Script/Engine.KismetSystemLibrary:BoxTraceSingle",{{"WorldContextObject","ObjectProperty",8},
            {"Start","StructProperty",sizeof(Vector),"Vector"},{"End","StructProperty",sizeof(Vector),"Vector"},
            {"HalfSize","StructProperty",sizeof(Vector),"Vector"},{"orientation","StructProperty",sizeof(Vector),"Rotator"},
            {"TraceChannel","EnumProperty|ByteProperty",1},{"bTraceComplex","BoolProperty",1},{"ActorsToIgnore","ArrayProperty",16},
            {"DrawDebugType","EnumProperty|ByteProperty",1},{"OutHit","StructProperty",264,"HitResult"},
            {"bIgnoreSelf","BoolProperty",1},{"TraceColor","StructProperty",16,"LinearColor"},{"TraceHitColor","StructProperty",16,"LinearColor"},
            {"DrawTime","FloatProperty",4},{"ReturnValue","BoolProperty",1}});
        auto half = extent; for (auto& value : half) value = std::max(.1,value-.1);
        auto end = center; end[2] += .1;
        const auto trace = Call("/Script/Engine.KismetSystemLibrary:BoxTraceSingle",Require("/Script/Engine.Default__KismetSystemLibrary"),[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Start",center); p.Put("End",end); p.Put("HalfSize",half); p.Put("orientation",Vector{});
            p.Put("TraceChannel",std::uint8_t{0}); p.Put("bTraceComplex",true);
            p.Put("ActorsToIgnore",NativeArray{reinterpret_cast<Address>(ignored.data()),static_cast<std::int32_t>(ignored.size()),static_cast<std::int32_t>(ignored.size())});
            p.Put("DrawDebugType",std::uint8_t{0}); p.Put("bIgnoreSelf",true);
        });
        BoxHit result; result.blocked = trace.Get<bool>("ReturnValue"); if (!result.blocked) return result;
        const auto hit = trace.Get<std::array<std::uint8_t,264>>("OutHit");
        const auto type = Require("/Script/Engine.HitResult");
        const auto point = Property(type,{"ImpactPoint","StructProperty",sizeof(Vector),"Vector_NetQuantize"});
        const auto normal = Property(type,{"ImpactNormal","StructProperty",sizeof(Vector),"Vector_NetQuantizeNormal"});
        const auto depth = Property(type,{"PenetrationDepth","FloatProperty",sizeof(float)});
        const auto initial = Property(type,{"bStartPenetrating","BoolProperty",sizeof(bool)},false);
        if (point.offset+sizeof(Vector) > hit.size() || normal.offset+sizeof(Vector) > hit.size() || depth.offset+sizeof(float) > hit.size() || initial.offset+initial.bool_byte >= hit.size())
            LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        std::memcpy(result.point.data(),hit.data()+point.offset,sizeof(Vector)); std::memcpy(result.normal.data(),hit.data()+normal.offset,sizeof(Vector));
        std::memcpy(&result.depth,hit.data()+depth.offset,sizeof(float)); result.initial = (hit[initial.offset+initial.bool_byte]&initial.bool_mask) != 0;
        return result;
    }
    Address LoadedMesh(std::string_view path) {
        if (!AssetPath(path)) LocalizedStatus("error.path", "Use a complete /Game or /Engine mesh asset path");
        const auto loaded = ResolveLoadedAsset(path);
        if (!loaded) LocalizedStatus("error.unloaded", "This model is not loaded. Visit its area and refresh the catalog before placing it.");
        return Mesh(loaded);
    }
    Pose PreviewMeshPose(std::string_view path,const Pose& stage) {
        const auto mesh = LoadedMesh(path);
        const std::string function = IsA(mesh,"SkeletalMesh") ? "/Script/Engine.SkeletalMesh:GetBounds" : "/Script/Engine.StaticMesh:GetBounds";
        Bind(function,{{"ReturnValue","StructProperty",sizeof(MeshBounds),"BoxSphereBounds"}});
        const auto bounds = Call(function,mesh).Get<MeshBounds>("ReturnValue");
        if (!Finite(bounds.origin) || !Finite(bounds.extent)) LocalizedStatus("error.preview_bounds","The model has invalid bounds");
        return ModelPreviewPose(bounds,stage);
    }
    Address PrimaryComponent(const LiveItem& item) const {
        if (item.item.terrain) return Resolve(item.terrain_component);
        if (item.primary_component.id) return Resolve(item.primary_component);
        const auto actor = Resolve(item.actor);
        if (!actor) return 0;
        return ObjectField(actor,IsA(actor,"SkeletalMeshActor") ? "SkeletalMeshComponent" : "StaticMeshComponent");
    }
    Transform VisibleTransform(const LiveItem& item) {
        if (item.primary_component.id)
            return Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld",PrimaryComponent(item)).Get<Transform>("ReturnValue");
        return Call("/Script/Engine.Actor:GetTransform",Resolve(item.actor)).Get<Transform>("ReturnValue");
    }
    Pose ActorPose(const LiveItem& item) {
        const auto transform = VisibleTransform(item);
        Pose result{transform.translation,editor::Euler(transform.rotation),transform.scale};
        for (auto& scale : result.scale) scale = std::abs(scale);
        return result;
    }
    static Transform FurnitureMeshRelative(const Transform& mesh,const Transform& actor) {
        Transform result;
        result.rotation = editor::Multiply(editor::Inverse(actor.rotation),mesh.rotation);
        result.translation = editor::Rotated(editor::Inverse(actor.rotation),editor::geometry::Sub(mesh.translation,actor.translation));
        for (std::size_t axis = 0; axis < 3; ++axis) {
            result.translation[axis] /= actor.scale[axis];
            result.scale[axis] = mesh.scale[axis]/actor.scale[axis];
        }
        return result;
    }
    static Transform FurnitureRootTransform(const Transform& mesh,const Transform& local) {
        Transform result;
        result.rotation = editor::Multiply(mesh.rotation,editor::Inverse(local.rotation));
        Vector offset = local.translation;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            result.scale[axis] = mesh.scale[axis]/local.scale[axis];
            offset[axis] *= result.scale[axis];
        }
        result.translation = editor::geometry::Sub(mesh.translation,editor::Rotated(result.rotation,offset));
        return result;
    }
    void RefreshFurniture(const LiveItem& item) {
        if (item.primary_component.id)
            Call("/Script/HTGame.HTFurnitureActor:RefreshSmartObjectTransform",Resolve(item.actor));
    }
    void CaptureFurnitureActors(LiveItem& item) {
        const auto free_memory = profile_.Address("ue5.FMemory.Free");
        if (!free_memory) LocalizedStatus("error.furniture_class","The furniture class is unavailable or incompatible");
        struct ArrayGuard {
            NativeArray array; Address free_memory;
            ~ArrayGuard() { if (array.data) FreeNativeMemory(free_memory,array.data); }
        } children{Call("/Script/Engine.Actor:GetAllChildActors",Resolve(item.actor),[](Parameters& p) {
            p.Put("bIncludeDescendants",true);
        }).Get<NativeArray>("ChildActors"),free_memory};
        if (children.array.count < 0 || children.array.capacity < children.array.count ||
            children.array.count > static_cast<std::int32_t>(Limits::SpawnBatch) || (children.array.count && !children.array.data))
            LocalizedStatus("error.furniture_class","The furniture class is unavailable or incompatible");
        const auto add = [&](Address actor) {
            const auto handle = Pin(actor);
            if (!handle.id || !IsA(actor,"Actor")) LocalizedStatus("error.furniture_class","The furniture class is unavailable or incompatible");
            const auto hidden = Property(Class(actor),{"bHidden","BoolProperty",1},false);
            const bool original_hidden = (Read<std::uint8_t>(actor+hidden.offset+hidden.bool_byte)&hidden.bool_mask) != 0;
            const bool original_collision = Call("/Script/Engine.Actor:GetActorEnableCollision",actor).Get<bool>("ReturnValue");
            Set(actor,"Actor:SetReplicates","bInReplicates",false);
            Set(actor,"Actor:SetReplicateMovement","bInReplicateMovement",false);
            item.furniture_actors.push_back({handle,original_hidden,original_collision});
        };
        add(Resolve(item.actor));
        for (std::int32_t index = 0; index < children.array.count; ++index)
            add(Read<Address>(children.array.data+static_cast<std::size_t>(index)*sizeof(Address)));
    }
    void SetFurnitureFlags(const LiveItem& item,bool hidden,bool collision) {
        for (const auto& state : item.furniture_actors) if (const auto actor = Resolve(state.actor)) {
            Set(actor,"Actor:SetActorHiddenInGame","bNewHidden",hidden || state.hidden);
            Set(actor,"Actor:SetActorEnableCollision","bNewActorEnableCollision",!hidden && collision && state.collision);
        }
        Call("/Script/HTGame.HTFurnitureActor:SetSmartObjectComponentsEnabled",Resolve(item.actor),[&](Parameters& p) {
            p.Put("bEnabled",!hidden);
        });
    }
    LiveItem SpawnFurniture(const Item& item,std::uint64_t id) {
        if (!FurnitureClassPath(item.furniture_class)) LocalizedStatus("error.furniture_class","The furniture class is unavailable or incompatible");
        const auto type = Find(item.furniture_class);
        bool furniture_type{};
        auto base = type;
        for (unsigned depth = 0; base && depth < 64 && !furniture_type; ++depth) {
            furniture_type = Name(base) == "HTFurnitureActor";
            base = Member<Address>(base,"struct.super");
        }
        if (!type || !IsA(type,"BlueprintGeneratedClass") || !furniture_type)
            LocalizedStatus("error.furniture_class","The furniture class is unavailable or incompatible");
        const auto mesh = LoadedMesh(item.asset);
        if (!IsA(mesh,"StaticMesh")) LocalizedStatus("error.furniture_mesh","The furniture blueprint does not match this mesh");
        Bind("/Script/HTGame.HTFurnitureActor:GetStaticMeshComp",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/HTGame.HTFurnitureActor:GetItemId",{{"ReturnValue","NameProperty",sizeof(NativeName)}});
        Bind("/Script/HTGame.HTFurnitureActor:SetLayout",{});
        Bind("/Script/HTGame.HTFurnitureActor:RefreshSmartObjectTransform",{});
        Bind("/Script/HTGame.HTFurnitureActor:SetSmartObjectComponentsEnabled",{{"bEnabled","BoolProperty",1}});
        Bind("/Script/Engine.Actor:GetAllChildActors",{{"ChildActors","ArrayProperty",sizeof(NativeArray)},{"bIncludeDescendants","BoolProperty",1}});
        Bind("/Script/Engine.Actor:GetActorEnableCollision",{{"ReturnValue","BoolProperty",1}});
        Bind("/Script/Engine.Actor:SetActorHiddenInGame",{{"bNewHidden","BoolProperty",1}});
        Bind("/Script/Engine.SceneComponent:K2_GetComponentToWorld",{{"ReturnValue","StructProperty",sizeof(Transform),"Transform"}});
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
        const auto world = World();
        if (!world || !IsA(world,"World")) LocalizedStatus("error.world","The current world is unavailable");
        const auto transform = PlacedTransform(item,item.pose);
        const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass",statics,[&](Parameters& p) {
            p.Put("WorldContextObject",world); p.Put("ActorClass",type); p.Put("SpawnTransform",transform);
            p.Put("CollisionHandlingOverride",std::uint8_t{1}); p.Put("Owner",Address{}); p.Put("TransformScaleMethod",std::uint8_t{0});
        }).Get<Address>("ReturnValue");
        if (!actor) LocalizedStatus("error.spawn","The engine could not create this object");
        LiveItem record{id,item};
        try {
            Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
            Set(actor,"Actor:SetReplicates","bInReplicates",false);
            Set(actor,"Actor:SetReplicateMovement","bInReplicateMovement",false);
            if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor",statics,[&](Parameters& p) {
                p.Put("Actor",actor); p.Put("SpawnTransform",transform); p.Put("TransformScaleMethod",std::uint8_t{0});
            }).Get<Address>("ReturnValue") != actor) LocalizedStatus("error.spawn","The engine could not create this object");
            record.actor = Pin(actor);
            if (!record.actor.id) LocalizedStatus("error.spawn","The engine could not create this object");
            Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
            const auto body = Call("/Script/HTGame.HTFurnitureActor:GetStaticMeshComp",actor).Get<Address>("ReturnValue");
            if (!IsA(body,"StaticMeshComponent") || ObjectField(body,"StaticMesh") != mesh)
                LocalizedStatus("error.furniture_mesh","The furniture blueprint does not match this mesh");
            record.primary_component = Pin(body);
            if (!record.primary_component.id) LocalizedStatus("error.furniture_mesh","The furniture blueprint does not match this mesh");
            Set(ObjectField(actor,"RootComponent"),"SceneComponent:SetMobility","NewMobility",std::uint8_t{2});
            Set(body,"SceneComponent:SetMobility","NewMobility",std::uint8_t{2});
            Call("/Script/HTGame.HTFurnitureActor:SetLayout",actor);
            const auto root_transform = Call("/Script/Engine.Actor:GetTransform",actor).Get<Transform>("ReturnValue");
            record.furniture_mesh_local = FurnitureMeshRelative(VisibleTransform(record),root_transform);
            if (!Finite(record.furniture_mesh_local.translation) || !Finite(record.furniture_mesh_local.scale) ||
                std::any_of(record.furniture_mesh_local.scale.begin(),record.furniture_mesh_local.scale.end(),[](double scale) { return std::abs(scale) < 1e-8; }))
                LocalizedStatus("error.furniture_mesh","The furniture blueprint does not match this mesh");
            record.has_collision_data = ObjectField(mesh,"BodySetup") != 0;
            Move(record,item.pose);
            CaptureFurnitureActors(record);
            InitializeFurnitureClientSeats(record);
            if (!item.custom_data.empty()) ApplyCustomDataToBody(body,item.custom_data);
            SetFurnitureFlags(record,item.hidden,item.collision);
            if (item.source_mesh) ApplySourceMesh(record,*item.source_mesh);
            if (item.light) SetLight(record,item.light);
            if (!item.source_lights.empty()) SetSourceLights(record,item.source_lights);
            return record;
        } catch (...) {
            try { if (record.actor.id) Destroy(record); else Call("/Script/Engine.Actor:K2_DestroyActor",actor); } catch (...) {}
            throw;
        }
    }
    static bool RoadSurface(std::string_view asset) {
        return asset.ends_with("/SM_CR_1Lane_Road01_01.SM_CR_1Lane_Road01_01") ||
               asset.ends_with("/SM_CR_ParkRoad02.SM_CR_ParkRoad02");
    }
    void ApplyDrySurface(Address component) {
        constexpr auto set = "/Script/Engine.MeshComponent:SetScalarParameterValueOnMaterials";
        Bind(set,{{"ParameterName","NameProperty",sizeof(NativeName)},{"ParameterValue","FloatProperty",sizeof(float)}});
        if (!EnsureNameConversion()) TerrainUnavailable();
        const auto name = MakeNativeName(L"PuddleAmount");
        if (name == NativeName{}) TerrainUnavailable();
        Call(set,component,[&](Parameters& p) {
            p.Put("ParameterName",name); p.Put("ParameterValue",0.f);
        });
    }
#include "terrain_engine.hpp"
#include "ism_pool.hpp"
public:
    LiveItem SpawnActorDirect(const Item& item, std::uint64_t id, bool preview, bool probe_anchor = true) {
        if (!item.pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        Preflight();
        if (!preview && !item.furniture_class.empty()) return SpawnFurniture(item,id);
        const auto mesh = LoadedMesh(item.asset);
        const bool skeletal = IsA(mesh, "SkeletalMesh");
        if (item.terrain && skeletal) TerrainUnavailable();
        const bool has_collision_data = ObjectField(mesh, skeletal ? "PhysicsAsset" : "BodySetup") != 0;
        const auto type = CachedRequire(skeletal ? skeletal_mesh_actor_class_ : static_mesh_actor_class_,
            skeletal ? "/Script/Engine.SkeletalMeshActor" : "/Script/Engine.StaticMeshActor");
        const auto statics = CachedRequire(gameplay_statics_, "/Script/Engine.Default__GameplayStatics");
        const auto world = World();
        if (!world || !IsA(world, "World")) LocalizedStatus("error.world", "The current world is unavailable");
        const auto transform = PlacedTransform(item, item.pose);
        const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", statics,
            [&](Parameters& p) {
                p.Put("WorldContextObject", world); p.Put("ActorClass", type); p.Put("SpawnTransform", transform);
                p.Put("CollisionHandlingOverride", std::uint8_t{1}); p.Put("Owner", Address{});
                p.Put("TransformScaleMethod", std::uint8_t{0});
            }).Get<Address>("ReturnValue");
        if (!actor) LocalizedStatus("error.spawn", "The engine could not create this object");
        LiveItem record{id,item};
        try {
            // Engine-owned expiry survives plugin stop. No delegate or callback
            // into this DLL is ever installed on a generated actor.
            Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
            Set(actor, "Actor:SetReplicates", "bInReplicates", false);
            Set(actor, "Actor:SetReplicateMovement", "bInReplicateMovement", false);
            auto body = ObjectField(actor, skeletal ? "SkeletalMeshComponent" : "StaticMeshComponent");
            if (!IsA(body, skeletal ? "SkeletalMeshComponent" : "StaticMeshComponent"))
                LocalizedStatus("error.mesh", "The engine did not accept this mesh");
            Set(body, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{2});
            if (skeletal) Set(body, "SkeletalMeshComponent:SetSkeletalMeshAsset", "NewMesh", mesh);
            else if (!Call("/Script/Engine.StaticMeshComponent:SetStaticMesh", body,
                [&](Parameters& p) { p.Put("NewMesh", mesh); }).Get<bool>("ReturnValue"))
                LocalizedStatus("error.mesh", "The engine did not accept this mesh");
            Set(body, "PrimitiveComponent:SetSimulatePhysics", "bSimulate", false);
            Set(body, "PrimitiveComponent:SetCollisionResponseToAllChannels", "NewResponse", std::uint8_t{2});
            Collision(actor, body, false);
            if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor", statics,
                [&](Parameters& p) { p.Put("Actor", actor); p.Put("SpawnTransform", transform);
                    p.Put("TransformScaleMethod", std::uint8_t{0}); }).Get<Address>("ReturnValue") != actor)
                LocalizedStatus("error.spawn", "The engine could not create this object");
            if (actor_tick_enabled_state_ > 0) {
                try { Set(actor, "Actor:SetActorTickEnabled", "bEnabled", false); } catch (...) {}
            }
            record.actor = Pin(actor);
            if (!record.actor.id) LocalizedStatus("error.spawn", "The engine could not create this object");
            if (item.terrain) body = CreateTerrainComponent(record,actor,body);
            if (item.dry_surface) ApplyDrySurface(body);
            if (!item.custom_data.empty()) ApplyCustomDataToBody(body, item.custom_data);
            record.has_collision_data = item.terrain || has_collision_data;
            MoveAfterSpawn(record, actor, body, item.pose, skeletal);
            // Furniture keeps the primary mesh bounds center as its anchor. Use
            // that same point on the temporary mesh so committing cannot lift it.
            bool col_enabled = false;
            if (probe_anchor && !item.terrain && item.furniture_class.empty() && !skeletal && has_collision_data) {
                const bool already_cached = surface_anchors_.contains(record.item.asset);
                ApplySurfaceAnchor(actor, body, record);
                if (!already_cached) col_enabled = true;
            }
            if (!preview && item.hidden) ApplyHidden(actor, body, true, item.collision);
            else {
                const bool want_col = item.collision && !preview;
                if (want_col != col_enabled) Collision(actor, body, want_col);
            }
            if (item.source_mesh) ApplySourceMesh(record,*item.source_mesh);
            // A furniture preview is discarded on promotion. Only its final actor owns lights.
            if (item.furniture_class.empty()) {
                if (item.light) SetLight(record,item.light);
                if (!item.source_lights.empty()) SetSourceLights(record,item.source_lights);
            }
            return record;
        } catch (...) {
            try { if (record.actor.id) Destroy(record); else Call("/Script/Engine.Actor:K2_DestroyActor", actor); } catch (...) {}
            throw;
        }
    }
    LiveItem Spawn(const Item& item, std::uint64_t id, bool preview, bool probe_anchor = true, bool prefer_ism = false) {
        if (!item.pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        Preflight();
        if ((!preview || prefer_ism) && item.furniture_class.empty() && !item.terrain &&
            !item.source_mesh && !item.light && item.source_lights.empty() &&
            HasEvenMirrorParity(item.mirror_axes) && EnsureIsmApi()) {
            const auto mesh = LoadedMesh(item.asset);
            if (mesh && IsA(mesh, "StaticMesh")) {
                const bool has_collision_data = ObjectField(mesh, "BodySetup") != 0;
                return SpawnInstanced(item, id, mesh, has_collision_data, preview);
            }
        }
        return SpawnActorDirect(item, id, preview, probe_anchor);
    }
    bool ValidObject(Address object) {
        if (!object) return false;
        if (TryBindOptional(is_valid_state_, "/Script/Engine.KismetSystemLibrary:IsValid", {
                {"Object", "ObjectProperty", 8}, {"ReturnValue", "BoolProperty", 1}
            })) {
            return Call("/Script/Engine.KismetSystemLibrary:IsValid", KismetSystemLibrary(),
                [&](Parameters& p) { p.Put("Object", object); }).Get<bool>("ReturnValue");
        }
        return true;
    }
    bool ActorAlive(Handle handle) {
        const auto actor = Resolve(handle);
        return ValidObject(actor) && !Call("/Script/Engine.Actor:IsActorBeingDestroyed", actor).Get<bool>("ReturnValue");
    }
    bool Alive(const LiveItem& item) {
        if (item.ism_managed) return IsmAlive(item);
        return ActorAlive(item.actor);
    }
    void Destroy(LiveItem& item, bool batch_dirty = false) {
        if (item.ism_managed) {
            DetachFromIsmPool(item, batch_dirty);
            item.ism_managed = false;
            return;
        }
        Destroy(static_cast<const LiveItem&>(item));
    }
    void Destroy(const LiveItem& item) {
        if (item.ism_managed) {
            LiveItem copy = item;
            DetachFromIsmPool(copy, false);
            return;
        }
        std::exception_ptr failure;
        auto source_lights = item.source_light_actors;
        try { DestroySourceLights(source_lights); } catch (...) { failure = std::current_exception(); }
        for (const auto handle : {item.light_actor,item.actor}) {
            try {
                if (const auto actor = Resolve(handle); actor && ActorAlive(handle)) Call("/Script/Engine.Actor:K2_DestroyActor", actor);
            } catch (...) { if (!failure) failure = std::current_exception(); }
        }
        if (failure) std::rethrow_exception(failure);
    }
    bool AliveAndRenew(const LiveItem& item) {
        if (item.ism_managed) return IsmAlive(item);
        const auto actor = Resolve(item.actor);
        if (!ValidObject(actor) || Call("/Script/Engine.Actor:IsActorBeingDestroyed", actor).Get<bool>("ReturnValue"))
            return false;
        Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
        if (item.light_actor.id) if (const auto light = Resolve(item.light_actor)) Set(light, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
        if (!item.source_light_actors.empty()) RenewSourceLights(item);
        return true;
    }
    void Renew(const LiveItem& item) {
        if (item.ism_managed) return;
        if (const auto actor = Resolve(item.actor)) Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
        if (item.light_actor.id) if (const auto actor = Resolve(item.light_actor)) Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
        if (!item.source_light_actors.empty()) RenewSourceLights(item);
    }
    void SetSceneSize(std::size_t count) { lease_seconds_ = SceneLeaseSeconds(count); }
    static bool TransformMatches(const Transform& requested, const Transform& actual) noexcept {
        double quaternion_dot{};
        for (std::size_t i = 0; i < 4; ++i) quaternion_dot += requested.rotation[i] * actual.rotation[i];
        if (!std::isfinite(quaternion_dot) || std::abs(std::abs(quaternion_dot) - 1) > 0.0001) return false;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (!std::isfinite(actual.translation[axis]) || !std::isfinite(actual.scale[axis]) ||
                std::abs(actual.translation[axis] - requested.translation[axis]) > 0.1 ||
                std::abs(actual.scale[axis] - requested.scale[axis]) > 0.001)
                return false;
        }
        return true;
    }
    std::pair<Vector, Vector> StaticLocalBounds(const LiveItem& item, Address component) {
        if (!item.primary_component.id && !item.item.terrain && !item.item.source_mesh) {
            EnsureGenCache();
            if (const auto found = mesh_bounds_cache_.find(item.item.asset); found != mesh_bounds_cache_.end())
                return found->second;
            const auto local = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", component);
            const std::pair<Vector, Vector> bounds{local.Get<Vector>("Min"), local.Get<Vector>("Max")};
            if (mesh_bounds_cache_.size() < 8192) mesh_bounds_cache_.emplace(item.item.asset, bounds);
            return bounds;
        }
        const auto local = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", component);
        return {local.Get<Vector>("Min"), local.Get<Vector>("Max")};
    }
    void ComputeLiveBounds(LiveItem& item, Address actor, Address body, const Transform& actual, bool is_static_mesh) {
        if (item.primary_component.id || is_static_mesh) {
            Vector minimum{}, maximum{};
            if (const auto& t = item.item.terrain; t && t->IsStrip()) {
                const auto& first = t->strip[t->border];
                minimum = maximum = {first[0],first[1],first[2]};
                for (int i=t->border;i<t->rows+t->border;++i) for (int j=0;j<6;++j) {
                    const double v = t->strip[i][j];
                    minimum[j%3] = std::min(minimum[j%3],v); maximum[j%3] = std::max(maximum[j%3],v);
                }
            } else if (t) {
                maximum = {(t->columns-1)*double(t->spacing),(t->rows-1)*double(t->spacing),t->Height(0,0)};
                minimum[2] = maximum[2];
                for (int y=0;y<t->rows;++y) for (int x=0;x<t->columns;++x) {
                    const double z = t->Height(x,y);
                    minimum[2] = std::min(minimum[2],z); maximum[2] = std::max(maximum[2],z);
                }
            } else {
                const auto [lo, hi] = StaticLocalBounds(item, body ? body : PrimaryComponent(item));
                minimum = lo; maximum = hi;
            }
            for (std::size_t i = 0; i < 8; ++i) {
                Vector point{};
                for (std::size_t axis = 0; axis < 3; ++axis) point[axis] = (i & (std::size_t{1} << axis)) ? maximum[axis] : minimum[axis];
                item.corners[i] = editor::TransformPoint(actual, point);
            }
        } else {
            const auto bounds = Call("/Script/Engine.Actor:GetActorBounds", actor, [&](Parameters& p) {
                p.Put("bOnlyCollidingComponents", false); p.Put("bIncludeFromChildActors", false);
            });
            item.center = bounds.Get<Vector>("Origin"); item.extent = bounds.Get<Vector>("BoxExtent");
            for (std::size_t i = 0; i < 8; ++i)
                for (std::size_t axis = 0; axis < 3; ++axis)
                    item.corners[i][axis] = item.center[axis] + ((i & (std::size_t{1} << axis)) ? 1 : -1)*item.extent[axis];
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            double low = item.corners[0][axis], high = low;
            for (const auto& point : item.corners) { low = std::min(low,point[axis]); high = std::max(high,point[axis]); }
            item.center[axis] = (low+high)/2; item.extent[axis] = (high-low)/2;
        }
        item.anchor = item.has_local_anchor ? editor::TransformPoint(actual, item.local_anchor) : item.center;
    }
    void MoveAfterSpawn(LiveItem& item, Address actor, Address body, const Pose& pose, bool skeletal) {
        const auto requested = PlacedTransform(item.item, pose);
        auto actual = Call("/Script/Engine.Actor:GetTransform", actor).Get<Transform>("ReturnValue");
        if (!TransformMatches(requested, actual)) {
            Move(item, pose);
            return;
        }
        item.item.pose = pose;
        ComputeLiveBounds(item, actor, body, actual, !skeletal);
    }
    void Move(LiveItem& item, const Pose& pose,bool update_bounds = true) {
        if (item.ism_managed) { IsmMove(item, pose, update_bounds); return; }
        if (!pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto requested = PlacedTransform(item.item, pose);
        const auto actor_transform = item.primary_component.id ? FurnitureRootTransform(requested,item.furniture_mesh_local) : requested;
        const auto moved = Call("/Script/Engine.Actor:K2_SetActorTransform", actor, [&](Parameters& p) {
            p.Put("NewTransform", actor_transform); p.Put("bSweep", false); p.Put("bTeleport", true);
        }).Get<bool>("ReturnValue");
        const auto actual = VisibleTransform(item);
        if (!TransformMatches(requested, actual)) {
            double quaternion_dot{};
            for (std::size_t i = 0; i < 4; ++i) quaternion_dot += requested.rotation[i] * actual.rotation[i];
            if (core_.log) {
                const auto vector = [](const Vector& v) { return std::to_string(v[0])+","+std::to_string(v[1])+","+std::to_string(v[2]); };
                const auto result = std::to_string(moved),position = vector(requested.translation),actual_position = vector(actual.translation),scale = vector(requested.scale),actual_scale = vector(actual.scale),rotation = std::to_string(quaternion_dot);
                const std::array args{std::string_view(item.item.asset),std::string_view(result),std::string_view(position),std::string_view(actual_position),std::string_view(scale),std::string_view(actual_scale),std::string_view(rotation)};
                core_.log(core_.user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,anomaly::sdk::StringView(l10n_.Format("diagnostic.transform","Transform check failed: asset={0}, moved={1}, position={2} -> {3}, scale={4} -> {5}, rotation dot={6}",args)));
            }
            LocalizedStatus("error.move", "The engine rejected this transform");
        }
        item.item.pose = pose;
        RefreshFurniture(item);
        if (!update_bounds) return;
        ComputeLiveBounds(item, actor, 0, actual, item.primary_component.id || IsA(actor, "StaticMeshActor"));
    }
    bool EnsureCustomDataApi() {
        return TryBindOptional(cpd_set_state_, "/Script/Engine.PrimitiveComponent:SetCustomPrimitiveDataFloat", {
            {"DataIndex", "IntProperty", 4},
            {"Value", "FloatProperty", 4}
        });
    }
    bool ApplyCustomDataToBody(Address body, const std::vector<float>& data, std::size_t clear_up_to = 0) {
        if (!body || !EnsureCustomDataApi()) return false;
        const std::size_t count = std::min(std::max(data.size(), clear_up_to), MaxCustomDataFloats);
        for (std::size_t i = 0; i < count; ++i) {
            const float val = (i < data.size() && std::isfinite(data[i])) ? data[i] : 0.0f;
            Call("/Script/Engine.PrimitiveComponent:SetCustomPrimitiveDataFloat", body, [&](Parameters& p) {
                p.Put("DataIndex", static_cast<std::int32_t>(i));
                p.Put("Value", val);
            });
        }
        return true;
    }
    bool SetCustomData(LiveItem& item, const std::vector<float>& data, bool batch_dirty = false) {
        if (item.ism_managed) return IsmSetCustomData(item, data, batch_dirty);
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto body = PrimaryComponent(item);
        if (!body) return false;
        auto normalized = data;
        NormalizeCustomData(normalized);
        const auto prev_count = item.item.custom_data.size();
        if (!ApplyCustomDataToBody(body, normalized, prev_count)) return false;
        item.item.custom_data = std::move(normalized);
        return true;
    }
    void SetLight(LiveItem& item,const std::optional<PointLightSettings>& settings) {
        if (settings && !ValidPointLight(*settings)) LocalizedStatus("error.light_settings","Point lighting settings are invalid");
        if (item.ism_managed) {
            if (!settings) { item.item.light.reset(); return; }
            EnsureActor(item);
        }
        if (!settings) {
            if (item.light_actor.id) {
                LiveItem light; light.actor = item.light_actor;
                Destroy(light);
                item.light_actor = {};
            }
            item.item.light.reset();
            return;
        }
        if (!Resolve(item.actor)) LocalizedStatus("error.stale", "This placed object no longer exists");
        try {
            Property(Require("/Script/Engine.PointLight"),{"PointLightComponent","ObjectProperty",sizeof(Address)});
            Bind("/Script/Engine.Light:SetBrightness",{{"NewBrightness","FloatProperty",4}});
            Bind("/Script/Engine.Light:SetEnabled",{{"bSetEnabled","BoolProperty",1}});
            Bind("/Script/Engine.Light:SetLightColor",{{"NewLightColor","StructProperty",16,"LinearColor"}});
            Bind("/Script/Engine.PointLight:SetRadius",{{"NewRadius","FloatProperty",4}});
            Bind("/Script/Engine.LocalLightComponent:SetIntensityUnits",{{"NewIntensityUnits","EnumProperty|ByteProperty",1}});
            Bind("/Script/Engine.LightComponentBase:SetCastShadows",{{"bNewValue","BoolProperty",1}});
            Bind("/Script/Engine.SceneComponent:SetAbsolute",{{"bNewAbsoluteLocation","BoolProperty",1},
                {"bNewAbsoluteRotation","BoolProperty",1},{"bNewAbsoluteScale","BoolProperty",1}});
            Bind("/Script/Engine.SceneComponent:K2_SetRelativeTransform",{{"NewTransform","StructProperty",sizeof(Transform),"Transform"},
                {"bSweep","BoolProperty",1},{"SweepHitResult","StructProperty",264,"HitResult"},{"bTeleport","BoolProperty",1}});
        } catch (...) { LocalizedStatus("error.light","Point lighting is unavailable"); }
        LiveItem light; light.actor = item.light_actor;
        const bool created = !Resolve(light.actor);
        if (created) light = SpawnAuxiliary("/Script/Engine.PointLight",Pose{});
        try {
            const auto actor = Resolve(light.actor);
            const auto component = ObjectField(actor,"PointLightComponent");
            if (!IsA(component,"PointLightComponent")) LocalizedStatus("error.light","Point lighting is unavailable");
            AttachLightToMesh(light.actor,item,settings->offset,{});
            Set(component,"LocalLightComponent:SetIntensityUnits","NewIntensityUnits",LightIntensityUnits::Lumens);
            Set(actor,"Light:SetBrightness","NewBrightness",static_cast<float>(settings->intensity));
            Set(actor,"PointLight:SetRadius","NewRadius",static_cast<float>(settings->radius));
            Set(actor,"Light:SetLightColor","NewLightColor",std::array<float,4>{static_cast<float>(settings->color[0]),
                static_cast<float>(settings->color[1]),static_cast<float>(settings->color[2]),1});
            Set(component,"LightComponentBase:SetCastShadows","bNewValue",settings->shadows);
            Set(actor,"Light:SetEnabled","bSetEnabled",settings->enabled && !item.item.hidden);
        } catch (...) {
            if (created) { try { Destroy(light); } catch (...) {} }
            throw;
        }
        item.light_actor = light.actor;
        item.item.light = settings;
    }
private:
#include "source_lighting.hpp"
private:
#include "source_mesh.hpp"
#include "furniture_interaction.hpp"
private:
#include "furniture_bed.hpp"
#include "furniture_piano.hpp"
#include "furniture_ui.hpp"
public:
#include "furniture_capabilities.hpp"
    void SetCollision(LiveItem& item, bool enabled, bool batch_dirty = false) {
        if (item.ism_managed) { IsmSetCollision(item, enabled, batch_dirty); return; }
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        if (item.primary_component.id) SetFurnitureFlags(item,item.item.hidden,enabled);
        else Collision(actor,PrimaryComponent(item),item.item.hidden ? false : enabled);
        item.item.collision = enabled;
    }
    void SetHidden(LiveItem& item, bool hidden, bool batch_dirty = false) {
        if (item.ism_managed) { IsmSetHidden(item, hidden, batch_dirty); return; }
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        if (item.primary_component.id) SetFurnitureFlags(item,hidden,item.item.collision);
        else ApplyHidden(actor,PrimaryComponent(item),hidden,item.item.collision);
        if (item.item.light) if (const auto light = Resolve(item.light_actor))
            Set(light,"Light:SetEnabled","bSetEnabled",item.item.light->enabled && !hidden);
        ApplySourceVisibility(item,hidden);
        item.item.hidden = hidden;
    }
    bool EnsureFreeCamera() {
        if (!Find("/Script/Engine.CameraActor")) return false;
        const bool ok_set = TryBindOptional(view_target_set_state_, "/Script/Engine.PlayerController:SetViewTargetWithBlend", {
            {"NewViewTarget", "ObjectProperty", 8},
            {"BlendTime", "FloatProperty", 4},
            {"BlendFunc", "EnumProperty|ByteProperty", 1},
            {"BlendExp", "FloatProperty", 4},
            {"bLockOutgoing", "BoolProperty", 1}
        });
        if (!ok_set) return false;
        if (!TryBindOptional(view_target_get_state_, "/Script/Engine.Controller:GetViewTarget", {
            {"ReturnValue", "ObjectProperty", 8}
        })) {
            TryBindOptional(view_target_get_pc_state_, "/Script/Engine.PlayerController:GetViewTarget", {
                {"ReturnValue", "ObjectProperty", 8}
            });
        }
        return true;
    }
    LiveItem SpawnFreeCamera(const Pose& pose, float fov) {
        auto camera = SpawnAuxiliary("/Script/Engine.CameraActor", pose);
        try {
            const auto actor = Resolve(camera.actor);
            if (actor) {
                const auto component = ObjectField(actor, "CameraComponent");
                if (component) {
                    if (fov >= 20.0f && fov <= 150.0f) {
                        try { WriteProperty(component, {"FieldOfView", "FloatProperty", 4}, fov); } catch (...) {}
                    }
                    try {
                        if (TryBindOptional(set_bool_prop_state_, "/Script/Engine.KismetSystemLibrary:SetBoolPropertyByName", {
                            {"Object", "ObjectProperty", 8}, {"PropertyName", "NameProperty", 8}, {"Value", "BoolProperty", 1}
                        })) SetNamed(component, "bConstrainAspectRatio", "SetBoolPropertyByName", false);
                    } catch (...) {}
                }
            }
        } catch (...) { try { Destroy(camera); } catch (...) {} throw; }
        return camera;
    }
    Handle GetViewTarget(Handle controller) {
        if (!EnsureFreeCamera()) return {};
        const auto pc = Resolve(controller);
        if (!pc) return {};
        const char* fn = view_target_get_state_ > 0 ? "/Script/Engine.Controller:GetViewTarget"
            : (view_target_get_pc_state_ > 0 ? "/Script/Engine.PlayerController:GetViewTarget" : nullptr);
        if (!fn) return {};
        const auto target = Call(fn, pc).Get<Address>("ReturnValue");
        return target ? Pin(target) : Handle{};
    }
    bool SetViewTarget(Handle controller, Handle target) {
        if (!EnsureFreeCamera()) return false;
        const auto pc = Resolve(controller);
        const auto actor = Resolve(target);
        if (!pc || !actor) return false;
        Call("/Script/Engine.PlayerController:SetViewTargetWithBlend", pc, [&](Parameters& p) {
            p.Put("NewViewTarget", actor);
            p.Put("BlendTime", 0.0f);
            p.Put("BlendFunc", std::uint8_t{0});
            p.Put("BlendExp", 0.0f);
            p.Put("bLockOutgoing", false);
        });
        return true;
    }
    using TraceHit = std::array<std::uint8_t,264>;
    bool EnsureNameConversion() {
        return TryBindOptional(str_to_name_state_, "/Script/Engine.KismetStringLibrary:Conv_StringToName", {
            {"InString", "StrProperty", sizeof(NativeArray)},
            {"ReturnValue", "NameProperty", sizeof(NativeName)}
        });
    }
    bool EnsureBreakHit() {
        return TryBindOptional(break_hit_state_, "/Script/Engine.GameplayStatics:BreakHitResult", {
            {"Hit", "StructProperty", sizeof(TraceHit), "HitResult"},
            {"bBlockingHit", "BoolProperty", 1},
            {"bInitialOverlap", "BoolProperty", 1},
            {"Time", "FloatProperty", 4},
            {"Distance", "FloatProperty", 4},
            {"Location", "StructProperty", sizeof(Vector), "Vector"},
            {"ImpactPoint", "StructProperty", sizeof(Vector), "Vector"},
            {"Normal", "StructProperty", sizeof(Vector), "Vector"},
            {"ImpactNormal", "StructProperty", sizeof(Vector), "Vector"},
            {"PhysMat", "ObjectProperty", 8},
            {"HitActor", "ObjectProperty", 8},
            {"HitComponent", "ObjectProperty", 8},
            {"HitBoneName", "NameProperty", sizeof(NativeName)},
            {"BoneName", "NameProperty", sizeof(NativeName)},
            {"HitItem", "IntProperty", 4},
            {"ElementIndex", "IntProperty", 4},
            {"FaceIndex", "IntProperty", 4},
            {"TraceStart", "StructProperty", sizeof(Vector), "Vector"},
            {"TraceEnd", "StructProperty", sizeof(Vector), "Vector"}
        });
    }
    bool EnsureNativeEdit() {
        const bool ok_break = EnsureBreakHit();
        const bool ok_get_tf = TryBindOptional(comp_get_tf_state_, "/Script/Engine.SceneComponent:K2_GetComponentToWorld", {
            {"ReturnValue", "StructProperty", sizeof(Transform), "Transform"}
        });
        const bool ok_set_tf = TryBindOptional(comp_set_tf_state_, "/Script/Engine.SceneComponent:K2_SetWorldTransform", {
            {"NewTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bSweep", "BoolProperty", 1},
            {"SweepHitResult", "StructProperty", 264, "HitResult"},
            {"bTeleport", "BoolProperty", 1}
        });
        const bool ok_vis = TryBindOptional(visibility_state_, "/Script/Engine.SceneComponent:SetVisibility", {
            {"bNewVisibility", "BoolProperty", 1},
            {"bPropagateToChildren", "BoolProperty", 1}
        });
        const bool ok_col = TryBindOptional(get_col_state_, "/Script/Engine.PrimitiveComponent:GetCollisionEnabled", {
            {"ReturnValue", "EnumProperty|ByteProperty", 1}
        });
        const bool ok_owner = TryBindOptional(get_owner_state_, "/Script/Engine.ActorComponent:GetOwner", {
            {"ReturnValue", "ObjectProperty", 8}
        });
        TryBindOptional(ism_get_tf_state_, "/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", {
            {"InstanceIndex", "IntProperty", 4},
            {"OutInstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bWorldSpace", "BoolProperty", 1},
            {"ReturnValue", "BoolProperty", 1}
        });
        TryBindOptional(ism_upd_tf_state_, "/Script/Engine.InstancedStaticMeshComponent:UpdateInstanceTransform", {
            {"InstanceIndex", "IntProperty", 4},
            {"NewInstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bWorldSpace", "BoolProperty", 1},
            {"bMarkRenderStateDirty", "BoolProperty", 1},
            {"bTeleport", "BoolProperty", 1},
            {"ReturnValue", "BoolProperty", 1}
        });
        TryBindOptional(trace_objects_state_, "/Script/Engine.KismetSystemLibrary:LineTraceSingleForObjects", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"Start", "StructProperty", sizeof(Vector), "Vector"},
            {"End", "StructProperty", sizeof(Vector), "Vector"},
            {"ObjectTypes", "ArrayProperty", 16},
            {"bTraceComplex", "BoolProperty", 1},
            {"ActorsToIgnore", "ArrayProperty", 16},
            {"DrawDebugType", "EnumProperty|ByteProperty", 1},
            {"OutHit", "StructProperty", 264, "HitResult"},
            {"bIgnoreSelf", "BoolProperty", 1},
            {"TraceColor", "StructProperty", 16, "LinearColor"},
            {"TraceHitColor", "StructProperty", 16, "LinearColor"},
            {"DrawTime", "FloatProperty", 4},
            {"ReturnValue", "BoolProperty", 1}
        });
        TryBindOptional(get_comp_by_class_state_, "/Script/Engine.Actor:GetComponentByClass", {
            {"ComponentClass", "ClassProperty|ObjectProperty", 8},
            {"ReturnValue", "ObjectProperty", 8}
        });
        TryBindOptional(static_mesh_bounds_state_, "/Script/Engine.StaticMesh:GetBounds", {
            {"ReturnValue", "StructProperty", sizeof(MeshBounds), "BoxSphereBounds"}
        });
        TryBindOptional(is_visible_state_, "/Script/Engine.SceneComponent:IsVisible", {
            {"ReturnValue", "BoolProperty", 1}
        });
        TryBindOptional(actor_owner_state_, "/Script/Engine.Actor:GetOwner", {
            {"ReturnValue", "ObjectProperty", 8}
        });
        TryBindOptional(trace_profile_state_, "/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"Start", "StructProperty", sizeof(Vector), "Vector"},
            {"End", "StructProperty", sizeof(Vector), "Vector"},
            {"ProfileName", "NameProperty", sizeof(NativeName)},
            {"bTraceComplex", "BoolProperty", 1},
            {"ActorsToIgnore", "ArrayProperty", 16},
            {"DrawDebugType", "EnumProperty|ByteProperty", 1},
            {"OutHit", "StructProperty", 264, "HitResult"},
            {"bIgnoreSelf", "BoolProperty", 1},
            {"TraceColor", "StructProperty", 16, "LinearColor"},
            {"TraceHitColor", "StructProperty", 16, "LinearColor"},
            {"DrawTime", "FloatProperty", 4},
            {"ReturnValue", "BoolProperty", 1}
        });
        EnsureNameConversion();
        TryBindOptional(get_all_actors_state_, "/Script/Engine.GameplayStatics:GetAllActorsOfClass", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"ActorClass", "ClassProperty|ObjectProperty", 8},
            {"OutActors", "ArrayProperty", 16}
        });
        TryBindOptional(get_comps_by_class_state_, "/Script/Engine.Actor:K2_GetComponentsByClass", {
            {"ComponentClass", "ClassProperty|ObjectProperty", 8},
            {"ReturnValue", "ArrayProperty", 16}
        });
        TryBindOptional(ism_count_state_, "/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", {
            {"ReturnValue", "IntProperty", 4}
        });
        TryBindOptional(ism_overlap_sphere_state_, "/Script/Engine.InstancedStaticMeshComponent:GetInstancesOverlappingSphere", {
            {"Center", "StructProperty", sizeof(Vector), "Vector"},
            {"Radius", "FloatProperty", 4},
            {"bSphereInWorldSpace", "BoolProperty", 1},
            {"ReturnValue", "ArrayProperty", 16}
        });
        if (!native_fields_cached_) {
            native_fields_cached_ = true;
            try { actor_hidden_field_ = Property(Require("/Script/Engine.Actor"), {"bHidden", "BoolProperty", 1}, false); has_actor_hidden_ = true; } catch (...) {}
            try { actor_root_field_ = Property(Require("/Script/Engine.Actor"), {"RootComponent", "ObjectProperty", sizeof(Address)}); has_actor_root_ = true; } catch (...) {}
            try { comp_hidden_field_ = Property(Require("/Script/Engine.SceneComponent"), {"bHiddenInGame", "BoolProperty", 1}, false); has_comp_hidden_ = true; } catch (...) {}
            try { smc_mesh_field_ = Property(Require("/Script/Engine.StaticMeshComponent"), {"StaticMesh", "ObjectProperty", sizeof(Address)}); has_smc_mesh_ = true; } catch (...) {}
        }
        return ok_break && ok_get_tf && ok_set_tf && ok_vis && ok_col && ok_owner;
    }
    bool ReadCachedBool(Address object, const Field& field, bool enabled) const {
        if (!enabled || !object) return false;
        try { return (Read<std::uint8_t>(object + field.offset + field.bool_byte) & field.bool_mask) != 0; }
        catch (...) { return false; }
    }
    static bool RayIntersectsAABB(const Vector& origin, const Vector& dir, const Vector& lo, const Vector& hi, double max_t, double& out_enter, double& out_exit) {
        double tmin = -1e30, tmax = max_t;
        for (std::size_t a = 0; a < 3; ++a) {
            if (std::abs(dir[a]) < 1e-9) {
                if (origin[a] < lo[a] || origin[a] > hi[a]) return false;
            } else {
                const double inv = 1.0 / dir[a];
                double t1 = (lo[a] - origin[a]) * inv;
                double t2 = (hi[a] - origin[a]) * inv;
                if (t1 > t2) std::swap(t1, t2);
                tmin = std::max(tmin, t1);
                tmax = std::min(tmax, t2);
                if (tmin > tmax) return false;
            }
        }
        if (tmax < 0.0 || tmin > max_t) return false;
        out_enter = tmin;
        out_exit = tmax;
        return true;
    }
    static bool RayIntersectsOBB(const Vector& world_start, const Vector& world_dir, const Transform& tf, const Vector& local_min, const Vector& local_max, double max_dist, double& out_enter, double& out_exit) {
        for (std::size_t a = 0; a < 3; ++a) {
            if (!std::isfinite(tf.scale[a]) || std::abs(tf.scale[a]) < 1e-5) return false;
        }
        constexpr double unit = 1000.0;
        const Vector local_start = WorldToLocal(tf, world_start);
        const Vector local_end = WorldToLocal(tf, editor::geometry::Add(world_start, editor::geometry::Scale(world_dir, unit)));
        const Vector local_dir = editor::geometry::Sub(local_end, local_start);
        double u_enter{}, u_exit{};
        if (!RayIntersectsAABB(local_start, local_dir, local_min, local_max, max_dist / unit, u_enter, u_exit)) return false;
        out_enter = u_enter * unit;
        out_exit = u_exit * unit;
        return out_exit > 1.0 && out_enter <= max_dist;
    }
    NativeName MakeNativeName(std::wstring_view text) {
        if (str_to_name_state_ <= 0) return {};
        const auto lib = Find("/Script/Engine.Default__KismetStringLibrary");
        if (!lib) return {};
        std::wstring buf(text);
        const auto count = static_cast<std::int32_t>(buf.size() + 1);
        return Call("/Script/Engine.KismetStringLibrary:Conv_StringToName", lib, [&](Parameters& p) {
            p.Put("InString", NativeArray{reinterpret_cast<Address>(buf.c_str()), count, count});
        }).Get<NativeName>("ReturnValue");
    }
    bool ReadBoolField(Address object, const char* name, bool fallback = false) const {
        try {
            const auto field = Property(Class(object), {name, "BoolProperty", 1}, false);
            return (Read<std::uint8_t>(object + field.offset + field.bool_byte) & field.bool_mask) != 0;
        } catch (...) { return fallback; }
    }
    static bool IsIgnoredNativeMesh(std::string_view mesh_path) {
        if (mesh_path.starts_with("/Engine/") ||
            mesh_path.find("/_Generated_/") != std::string_view::npos ||
            mesh_path.find("HLOD") != std::string_view::npos) return true;
        const auto lower = SearchText(std::string(mesh_path));
        for (const std::string_view token : {
                "/snow/", "onlysnow", "decal", "shadowproxy",
                "airwall", "onlycollision", "collisionbox", "blockvolume", "roadmark", "roadline", "puddle"}) {
            if (lower.find(token) != std::string::npos) return true;
        }
        return false;
    }
    static void RefreshNativeBounds(NativeEdit& edit, const Transform& world_tf) {
        for (std::size_t i = 0; i < 8; ++i) {
            Vector local{};
            for (std::size_t a = 0; a < 3; ++a) local[a] = (i & (std::size_t{1} << a)) ? edit.local_max[a] : edit.local_min[a];
            edit.corners[i] = editor::TransformPoint(world_tf, local);
        }
        for (std::size_t a = 0; a < 3; ++a) {
            double low = edit.corners[0][a], high = low;
            for (const auto& pt : edit.corners) { low = std::min(low, pt[a]); high = std::max(high, pt[a]); }
            edit.center[a] = (low + high) * 0.5;
            edit.extent[a] = (high - low) * 0.5;
        }
        edit.anchor = edit.center;
    }
    static Transform NativeWorldTransform(const NativeEdit& edit, const Pose& pose) {
        Pose signed_pose = pose;
        for (std::size_t a = 0; a < 3; ++a) signed_pose.scale[a] *= edit.scale_signs[a];
        return NativeTransform(signed_pose);
    }
    static Pose NativePoseUnderDelta(const Pose& start_pose, const Pose& root_start, const Pose& root_cur) {
        const auto q_start = NativeTransform(root_start).rotation;
        const auto q_cur = NativeTransform(root_cur).rotation;
        const auto q_delta = editor::Multiply(q_cur, editor::Inverse(q_start));
        const double sx = root_start.scale[0] > 1e-9 ? root_cur.scale[0] / root_start.scale[0] : 1.0;
        const double sy = root_start.scale[1] > 1e-9 ? root_cur.scale[1] / root_start.scale[1] : 1.0;
        const double sz = root_start.scale[2] > 1e-9 ? root_cur.scale[2] / root_start.scale[2] : 1.0;
        const double s_delta = std::max(1e-6, (sx + sy + sz) / 3.0);
        Pose pose;
        const auto offset = editor::geometry::Sub(start_pose.position, root_start.position);
        pose.position = editor::geometry::Add(root_cur.position, editor::Rotated(q_delta, editor::geometry::Scale(offset, s_delta)));
        pose.rotation = editor::Euler(editor::Multiply(q_delta, NativeTransform(start_pose).rotation));
        for (std::size_t a = 0; a < 3; ++a) pose.scale[a] = std::clamp(start_pose.scale[a] * s_delta, 0.01, 1000.0);
        return pose;
    }
    bool NativeAlive(const NativeEdit& edit) {
        if (IsFastGeo(edit.kind)) return FastGeoAliveComp(edit) != 0;
        return ValidObject(Resolve(edit.component)) && (!edit.actor.id || ActorAlive(edit.actor));
    }
    void UpdateInstance(Address comp, std::int32_t index, const Transform& tf, bool dirty) {
        if (ism_upd_tf_state_ <= 0 || !Call("/Script/Engine.InstancedStaticMeshComponent:UpdateInstanceTransform", comp, [&](Parameters& p) {
            p.Put("InstanceIndex", index);
            p.Put("NewInstanceTransform", tf);
            p.Put("bWorldSpace", true);
            p.Put("bMarkRenderStateDirty", dirty);
            p.Put("bTeleport", true);
        }).Get<bool>("ReturnValue")) LocalizedStatus("error.native_write", "Could not apply native object changes");
    }
    std::optional<std::pair<Vector, Vector>> TraceGroundForNative(NativeEdit& edit, std::span<Address> extra_ignored) {
        if (!EnsureNativeEdit() || !NativeAlive(edit)) return std::nullopt;
        const bool is_fg = IsFastGeo(edit.kind);
        const auto comp = is_fg ? edit.fastgeo_comp : Resolve(edit.component);
        if (!comp) return std::nullopt;
        std::vector<Address> ignored(extra_ignored.begin(), extra_ignored.end());
        if (edit.kind == NativeKind::static_mesh) {
            if (const auto actor = Resolve(edit.actor)) ignored.push_back(actor);
        }
        struct TempExclude {
            Engine* engine{};
            NativeEdit* edit{};
            Address comp{};
            bool parked_ism{};
            bool disabled_col{};
            bool disabled_fg_phys{};
            std::uint8_t prev_col{};
            ~TempExclude() {
                if (parked_ism) {
                    try {
                        engine->UpdateInstance(comp, edit->instance_index, NativeWorldTransform(*edit, edit->pose), false);
                    } catch (...) {}
                }
                if (disabled_col) {
                    try { engine->Set(comp, "PrimitiveComponent:SetCollisionEnabled", "NewType", prev_col); } catch (...) {}
                }
                if (disabled_fg_phys) {
                    try {
                        if (const auto* vt = engine->ValidateFastGeoVtable(comp)) engine->FastGeoCreatePhysics(comp, *vt);
                    } catch (...) {}
                }
            }
        } exclude{this, &edit, comp};
        if (is_fg) {
            if (edit.fastgeo_has_physics) {
                if (const auto* vt = ValidateFastGeoVtable(comp); vt && vt->physics_valid &&
                    Read<std::uint32_t>(comp + fg_.physics_state_offset) == fg_.physics_state_created) {
                    FastGeoDestroyPhysics(comp, *vt);
                    exclude.disabled_fg_phys = true;
                }
            }
        } else if (edit.kind == NativeKind::ism_instance && ism_upd_tf_state_ > 0) {
            Pose parked = edit.pose;
            parked.position[2] -= 50000.0;
            parked.scale = {0.0001, 0.0001, 0.0001};
            UpdateInstance(comp, edit.instance_index, NativeTransform(parked), false);
            exclude.parked_ism = true;
        } else if (edit.kind == NativeKind::static_mesh) {
            try {
                exclude.prev_col = Call("/Script/Engine.PrimitiveComponent:GetCollisionEnabled", comp).Get<std::uint8_t>("ReturnValue");
                if (exclude.prev_col != 0) {
                    Set(comp, "PrimitiveComponent:SetCollisionEnabled", "NewType", std::uint8_t{0});
                    exclude.disabled_col = true;
                }
            } catch (...) {}
        }
        const auto result = TraceNativeSurface(edit, ignored);
        if (exclude.disabled_fg_phys) {
            exclude.disabled_fg_phys = false;
            const auto* vt = ValidateFastGeoVtable(comp);
            if (!vt || !vt->physics_valid) LocalizedStatus("error.native_write", "Could not apply native object changes");
            FastGeoCreatePhysics(comp, *vt);
        }
        if (exclude.parked_ism) {
            UpdateInstance(comp, edit.instance_index, NativeWorldTransform(edit, edit.pose), false);
            exclude.parked_ism = false;
        }
        return result;
    }
    std::optional<std::pair<Vector, Vector>> TraceNativeSurface(const NativeEdit& edit, std::vector<Address>& ignored) {
        double top_z = edit.corners[0][2], bottom_z = edit.corners[0][2];
        for (const auto& pt : edit.corners) {
            top_z = std::max(top_z, pt[2]);
            bottom_z = std::min(bottom_z, pt[2]);
        }
        const double start_z = std::min(top_z + 20.0, bottom_z + 120.0);
        const Vector start{edit.anchor[0], edit.anchor[1], start_z};
        const Vector end{edit.anchor[0], edit.anchor[1], bottom_z - 10000.0};
        const auto kismet = Require("/Script/Engine.Default__KismetSystemLibrary");
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
        for (int hop = 0; hop < 8; ++hop) {
            const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingle", kismet, [&](Parameters& p) {
                p.Put("WorldContextObject", World()); p.Put("Start", start); p.Put("End", end); p.Put("TraceChannel", std::uint8_t{0});
                p.Put("bTraceComplex", true);
                p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(ignored.data()), static_cast<std::int32_t>(ignored.size()), static_cast<std::int32_t>(ignored.size())});
                p.Put("DrawDebugType", std::uint8_t{0}); p.Put("bIgnoreSelf", true);
            });
            if (!trace.Get<bool>("ReturnValue")) return std::nullopt;
            const auto raw_hit = trace.Get<std::array<std::uint8_t, 264>>("OutHit");
            const auto broken = Call("/Script/Engine.GameplayStatics:BreakHitResult", statics, [&](Parameters& p) {
                p.Put("Hit", raw_hit);
            });
            auto actor = broken.Get<Address>("HitActor");
            const auto hit_comp = broken.Get<Address>("HitComponent");
            if (!actor && hit_comp) actor = Call("/Script/Engine.ActorComponent:GetOwner", hit_comp).Get<Address>("ReturnValue");
            bool skip = false;
            if (actor) {
                if (IsA(actor, "Pawn") || IsA(actor, "Volume") || IsA(actor, "OnlyCollisionStaticMeshActor") || IsA(actor, "NiagaraActor")) {
                    skip = true;
                } else {
                    const auto cls = Name(Class(actor));
                    for (const std::string_view blocked : {"NPC", "Vehicle", "Water", "Trigger"}) {
                        if (cls.find(blocked) != std::string::npos) { skip = true; break; }
                    }
                }
            }
            if (skip && actor && std::find(ignored.begin(), ignored.end(), actor) == ignored.end()) {
                ignored.push_back(actor);
                continue;
            }
            const auto point = broken.Get<Vector>("ImpactPoint");
            const auto normal = broken.Get<Vector>("ImpactNormal");
            if (Finite(point) && Finite(normal)) return std::pair{point, normal};
            return std::nullopt;
        }
        return std::nullopt;
    }
    struct NativePickResult {
        std::vector<NativeEdit> candidates;
        bool hit_fastgeo{};
    };
    NativePickResult PickNativeAtScreen(Handle controller, editor::Point screen, std::span<Address> ignored) {
        if (!EnsureNativeEdit()) return {};
        const auto pc = Resolve(controller);
        if (!pc) return {};
        const auto ray = Call("/Script/Engine.PlayerController:DeprojectScreenPositionToWorld", pc, [&](Parameters& p) {
            p.Put("ScreenX", screen[0]); p.Put("ScreenY", screen[1]);
        });
        if (!ray.Get<bool>("ReturnValue")) return {};
        return PickNativeAlongRay(ray.Get<Vector>("WorldLocation"), ray.Get<Vector>("WorldDirection"), 100000.0, ignored);
    }
    NativePickResult PickNativeAlongRay(const Vector& start, Vector direction, double max_distance, std::span<Address> ignored) {
        if (!EnsureNativeEdit() || !Finite(start) || !Finite(direction) || !std::isfinite(max_distance) || max_distance <= 1.0) return {};
        const double dir_len = editor::geometry::Length(direction);
        if (dir_len <= 1e-6) return {};
        direction = editor::geometry::Scale(direction, 1.0 / dir_len);
        const double clamped_dist = std::min(max_distance, 100000.0);
        const auto end = editor::geometry::Add(start, editor::geometry::Scale(direction, clamped_dist));
        const auto kismet = Require("/Script/Engine.Default__KismetSystemLibrary");
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
        const auto smc_class = Find("/Script/Engine.StaticMeshComponent");
        struct Candidate {
            Address actor{};
            Address comp{};
            std::int32_t hit_item{-1};
            double enter{1e30};
            double exit{1e30};
            double radius{1e30};
            bool from_physics{};
        };
        const auto resolve_editable = [&](Address actor, Address comp, std::int32_t hit_item) -> std::optional<std::tuple<Address, Address, std::int32_t>> {
            if (!actor || !comp) return std::nullopt;
            if (IsA(actor, "Pawn") || IsA(actor, "Controller") || IsA(actor, "LandscapeProxy") ||
                IsA(actor, "Volume") || IsA(actor, "OnlyCollisionStaticMeshActor") || IsA(actor, "NiagaraActor")) return std::nullopt;
            const auto actor_class = Name(Class(actor));
            for (const std::string_view blocked : {"NPC", "Vehicle", "Water", "Player", "Monster", "Trigger"}) {
                if (actor_class.find(blocked) != std::string::npos) return std::nullopt;
            }
            if (ReadBoolField(actor, "bHidden", false)) return std::nullopt;
            if (IsA(comp, "HLODInstancedStaticMeshComponent") || IsA(comp, "SplineMeshComponent")) return std::nullopt;
            if (!IsA(comp, "StaticMeshComponent")) {
                Address resolved_comp{};
                Address resolved_actor = actor;
                if (get_comp_by_class_state_ > 0 && smc_class) {
                    resolved_comp = Call("/Script/Engine.Actor:GetComponentByClass", actor, [&](Parameters& p) {
                        p.Put("ComponentClass", smc_class);
                    }).Get<Address>("ReturnValue");
                    if (!resolved_comp && actor_owner_state_ > 0) {
                        if (const auto owner = Call("/Script/Engine.Actor:GetOwner", actor).Get<Address>("ReturnValue")) {
                            if (!IsA(owner, "Pawn") && !IsA(owner, "Controller") && !ReadBoolField(owner, "bHidden", false)) {
                                resolved_comp = Call("/Script/Engine.Actor:GetComponentByClass", owner, [&](Parameters& p) {
                                    p.Put("ComponentClass", smc_class);
                                }).Get<Address>("ReturnValue");
                                if (resolved_comp) resolved_actor = owner;
                            }
                        }
                    }
                }
                if (!resolved_comp || !IsA(resolved_comp, "StaticMeshComponent") || IsA(resolved_comp, "HLODInstancedStaticMeshComponent") || IsA(resolved_comp, "InstancedStaticMeshComponent")) {
                    return std::nullopt;
                }
                actor = resolved_actor;
                comp = resolved_comp;
                hit_item = -1;
            }
            if (ReadBoolField(comp, "bHiddenInGame", false)) return std::nullopt;
            if (is_visible_state_ > 0) {
                try {
                    if (!Call("/Script/Engine.SceneComponent:IsVisible", comp).Get<bool>("ReturnValue")) return std::nullopt;
                } catch (...) {}
            }
            const bool is_ism = IsA(comp, "InstancedStaticMeshComponent");
            // WorldPartitionHLOD actors named HLOD_Foliage1_* host real per-instance foliage/prop ISMs;
            // allow non-HLOD ISM components on them while still blocking merged static HLOD proxies.
            const auto final_class = Name(Class(actor));
            if (!is_ism && (IsA(actor, "WorldPartitionHLOD") || final_class.find("HLOD") != std::string::npos)) return std::nullopt;
            if (is_ism && (hit_item < 0 || ism_get_tf_state_ <= 0 || ism_upd_tf_state_ <= 0)) return std::nullopt;
            const auto mesh = ObjectField(comp, "StaticMesh");
            if (!mesh) return std::nullopt;
            const auto mesh_path = Path(mesh);
            if (IsIgnoredNativeMesh(mesh_path)) return std::nullopt;
            return std::tuple{actor, comp, hit_item};
        };
        std::array<std::uint8_t, 32> prop_object_types{};
        for (std::uint8_t i = 0; i < 32; ++i) prop_object_types[i] = i;
        const NativeName pawn_profile = (trace_profile_state_ > 0 && str_to_name_state_ > 0) ? MakeNativeName(L"Pawn") : NativeName{};
        const NativeName blockall_profile = (trace_profile_state_ > 0 && str_to_name_state_ > 0) ? MakeNativeName(L"BlockAll") : NativeName{};
        float terrain_limit = 1e30f;
        float fastgeo_dist = 1e30f;
        float road_collider_dist = 1e30f;
        std::vector<Candidate> phys_hits;
        const auto add_phys_hit = [&](Candidate c) {
            for (auto& existing : phys_hits) {
                if (existing.comp == c.comp && existing.hit_item == c.hit_item) {
                    if (c.enter < existing.enter) { existing.enter = c.enter; existing.exit = c.exit; }
                    return;
                }
            }
            phys_hits.push_back(c);
        };
        const auto run_pass = [&](int mode, bool trace_complex) {
            if (mode == 2 && trace_objects_state_ <= 0) return;
            if ((mode == 3 || mode == 4) && (trace_profile_state_ <= 0 || str_to_name_state_ <= 0)) return;
            std::vector<Address> pass_ignored(ignored.begin(), ignored.end());
            const int max_hops = (mode == 2) ? 64 : 16;
            int collected = 0;
            for (int hop = 0; hop < max_hops && collected < 4; ++hop) {
                std::array<std::uint8_t, 264> raw_hit{};
                bool hit_ok{};
                if (mode == 2) {
                    const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingleForObjects", kismet, [&](Parameters& p) {
                        p.Put("WorldContextObject", World()); p.Put("Start", start); p.Put("End", end);
                        p.Put("ObjectTypes", NativeArray{reinterpret_cast<Address>(prop_object_types.data()), static_cast<std::int32_t>(prop_object_types.size()), static_cast<std::int32_t>(prop_object_types.size())});
                        p.Put("bTraceComplex", trace_complex);
                        p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(pass_ignored.data()), static_cast<std::int32_t>(pass_ignored.size()), static_cast<std::int32_t>(pass_ignored.size())});
                        p.Put("DrawDebugType", std::uint8_t{0}); p.Put("bIgnoreSelf", true);
                    });
                    hit_ok = trace.Get<bool>("ReturnValue");
                    if (hit_ok) raw_hit = trace.Get<std::array<std::uint8_t, 264>>("OutHit");
                } else if (mode == 3 || mode == 4) {
                    const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile", kismet, [&](Parameters& p) {
                        p.Put("WorldContextObject", World()); p.Put("Start", start); p.Put("End", end);
                        p.Put("ProfileName", mode == 3 ? pawn_profile : blockall_profile);
                        p.Put("bTraceComplex", trace_complex);
                        p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(pass_ignored.data()), static_cast<std::int32_t>(pass_ignored.size()), static_cast<std::int32_t>(pass_ignored.size())});
                        p.Put("DrawDebugType", std::uint8_t{0}); p.Put("bIgnoreSelf", true);
                    });
                    hit_ok = trace.Get<bool>("ReturnValue");
                    if (hit_ok) raw_hit = trace.Get<std::array<std::uint8_t, 264>>("OutHit");
                } else {
                    const std::uint8_t channel = mode == 1 ? 1 : 0;
                    const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingle", kismet, [&](Parameters& p) {
                        p.Put("WorldContextObject", World()); p.Put("Start", start); p.Put("End", end); p.Put("TraceChannel", channel);
                        p.Put("bTraceComplex", trace_complex);
                        p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(pass_ignored.data()), static_cast<std::int32_t>(pass_ignored.size()), static_cast<std::int32_t>(pass_ignored.size())});
                        p.Put("DrawDebugType", std::uint8_t{0}); p.Put("bIgnoreSelf", true);
                    });
                    hit_ok = trace.Get<bool>("ReturnValue");
                    if (hit_ok) raw_hit = trace.Get<std::array<std::uint8_t, 264>>("OutHit");
                }
                if (!hit_ok) break;
                const auto broken = Call("/Script/Engine.GameplayStatics:BreakHitResult", statics, [&](Parameters& p) {
                    p.Put("Hit", raw_hit);
                });
                const auto comp = broken.Get<Address>("HitComponent");
                auto actor = broken.Get<Address>("HitActor");
                const auto distance = broken.Get<float>("Distance");
                if (!actor && comp) actor = Call("/Script/Engine.ActorComponent:GetOwner", comp).Get<Address>("ReturnValue");
                if (!actor) {
                    // UE 5.6 FastGeoStreaming static geometry has a Chaos physics body without an AActor/UPrimitiveComponent.
                    if (!comp && distance > 1.0f) fastgeo_dist = std::min(fastgeo_dist, distance);
                    break;
                }
                const auto hit_item = broken.Get<std::int32_t>("HitItem");
                if (IsA(actor, "Volume")) {
                    if (std::find(pass_ignored.begin(), pass_ignored.end(), actor) != pass_ignored.end()) break;
                    pass_ignored.push_back(actor);
                    continue;
                }
                if (IsA(actor, "OnlyCollisionRoadWorldPartitionActor")) {
                    if (distance > 1.0f) road_collider_dist = std::min(road_collider_dist, distance);
                    if (std::find(pass_ignored.begin(), pass_ignored.end(), actor) != pass_ignored.end()) break;
                    pass_ignored.push_back(actor);
                    continue;
                }
                // Do not punch through terrain to pick buried props behind the ground.
                if (IsA(actor, "LandscapeProxy")) {
                    terrain_limit = std::min(terrain_limit, distance);
                    break;
                }
                const bool inside_trigger = distance < 1.0f && comp && !IsA(comp, "StaticMeshComponent");
                if (!inside_trigger) {
                    if (const auto resolved = resolve_editable(actor, comp, hit_item)) {
                        const auto [res_actor, res_comp, res_item] = *resolved;
                        add_phys_hit(Candidate{res_actor, res_comp, res_item, static_cast<double>(distance), static_cast<double>(distance), 1e12, true});
                        ++collected;
                    }
                }
                if (std::find(pass_ignored.begin(), pass_ignored.end(), actor) != pass_ignored.end()) break;
                pass_ignored.push_back(actor);
            }
        };
        // Try both simple collision (meshes without cooked complex TriMesh) and complex collision.
        for (const auto [mode, complex] : std::array<std::pair<int, bool>, 6>{
            {{3, false}, {0, false}, {1, false}, {2, false}, {3, true}, {1, true}}}) {
            run_pass(mode, complex);
        }
        std::erase_if(phys_hits, [&](const Candidate& c) { return c.enter > static_cast<double>(terrain_limit) + 20.0; });
        std::vector<Candidate> regular_hits = phys_hits;
        const auto add_regular_hit = [&](Candidate c) {
            for (auto& existing : regular_hits) {
                if (existing.comp == c.comp && existing.hit_item == c.hit_item) {
                    if (!existing.from_physics && c.enter < existing.enter) existing = c;
                    return;
                }
            }
            regular_hits.push_back(c);
        };
        // Fallback / overlapping-prop pass for visual StaticMesh/ISM props that have CollisionEnabled == NoCollision
        // (e.g. decorative furniture, foliage, breakable props, SnappyRoad visual meshes).
        if (get_all_actors_state_ > 0 && get_comps_by_class_state_ > 0 && smc_class) {
            const auto actor_class_obj = Find("/Script/Engine.Actor");
            const auto free_fn = profile_.Address("ue5.FMemory.Free");
            if (actor_class_obj && free_fn) {
                struct ArrayGuard {
                    Address free_fn{};
                    NativeArray arr{};
                    ~ArrayGuard() { if (arr.data && free_fn) FreeNativeMemory(free_fn, arr.data); }
                };
                const double max_obb = std::min(clamped_dist, 15000.0);
                const double depth_cap = terrain_limit < 1e20f ? static_cast<double>(terrain_limit) + 40.0 : max_obb;
                const double search_limit = std::clamp(depth_cap, 10.0, max_obb);
                std::unordered_set<Address> ignored_set(ignored.begin(), ignored.end());
                // Cache per-UClass classification so IsA + Name(Class) runs once per class (~80) instead of 3000+ times.
                // 0 = blocked, 1 = normal editable actor class, 2 = HLOD actor class (ISM-only), 3 = SnappyRoad visual actor (only when ray hit road collider).
                std::unordered_map<Address, std::uint8_t> class_kind;
                const auto classify_actor_class = [&](Address actor) -> std::uint8_t {
                    const auto cls = Class(actor);
                    if (!cls) return 0;
                    if (const auto it = class_kind.find(cls); it != class_kind.end()) return it->second;
                    std::uint8_t verdict = 1;
                    if (IsA(actor, "Pawn") || IsA(actor, "Controller") || IsA(actor, "LandscapeProxy") ||
                        IsA(actor, "Volume") || IsA(actor, "OnlyCollisionStaticMeshActor") || IsA(actor, "OnlyCollisionRoadWorldPartitionActor") ||
                        IsA(actor, "NiagaraActor")) {
                        verdict = 0;
                    } else if (IsA(actor, "SnappyRoadWorldPartitionActor")) {
                        verdict = 3;
                    } else {
                        const auto acls = Name(cls);
                        for (const std::string_view blocked : {"NPC", "Vehicle", "Water", "Player", "Monster", "Trigger", "Sound", "Camera", "Start", "SpawnManager", "ProxyMesh"}) {
                            if (acls.find(blocked) != std::string::npos) { verdict = 0; break; }
                        }
                        if (verdict && (IsA(actor, "WorldPartitionHLOD") || acls.find("HLOD") != std::string::npos)) verdict = 2;
                    }
                    class_kind.emplace(cls, verdict);
                    return verdict;
                };
                ArrayGuard actors_guard{free_fn};
                const auto all_res = Call("/Script/Engine.GameplayStatics:GetAllActorsOfClass", statics, [&](Parameters& p) {
                    p.Put("WorldContextObject", World());
                    p.Put("ActorClass", actor_class_obj);
                });
                actors_guard.arr = all_res.Get<NativeArray>("OutActors");
                const auto count = std::max<std::int32_t>(0, actors_guard.arr.count);
                struct ObbHit {
                    Address actor{}, comp{};
                    std::int32_t hit_item{-1};
                    double enter{}, exit{}, radius{};
                };
                std::vector<ObbHit> obb_hits;
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                for (std::int32_t i = 0; i < count; ++i) {
                    if ((i & 511) == 0 && i > 0 && std::chrono::steady_clock::now() >= deadline) break;
                    const auto actor = Read<Address>(actors_guard.arr.data + static_cast<std::size_t>(i) * sizeof(Address));
                    if (!actor || ignored_set.contains(actor)) continue;
                    const auto verdict = classify_actor_class(actor);
                    if (verdict == 0) continue;
                    const bool is_snappy_road = (verdict == 3);
                    if (is_snappy_road && road_collider_dist >= 1e20f) continue;
                    if (ReadCachedBool(actor, actor_hidden_field_, has_actor_hidden_)) continue;
                    if (has_actor_root_ && !Read<Address>(actor + actor_root_field_.offset)) continue;
                    Vector origin{}, extent{};
                    try {
                        const auto bres = Call("/Script/Engine.Actor:GetActorBounds", actor, [&](Parameters& p) {
                            p.Put("bOnlyCollidingComponents", false);
                            p.Put("bIncludeFromChildActors", true);
                        });
                        origin = bres.Get<Vector>("Origin");
                        extent = bres.Get<Vector>("BoxExtent");
                    } catch (...) { continue; }
                    if (!Finite(origin) || !Finite(extent) || (extent[0] <= 0.1 && extent[1] <= 0.1 && extent[2] <= 0.1)) continue;
                    const Vector aabb_lo{origin[0] - extent[0], origin[1] - extent[1], origin[2] - extent[2]};
                    const Vector aabb_hi{origin[0] + extent[0], origin[1] + extent[1], origin[2] + extent[2]};
                    double aabb_enter{}, aabb_exit{};
                    if (!RayIntersectsAABB(start, direction, aabb_lo, aabb_hi, search_limit, aabb_enter, aabb_exit)) continue;
                    ArrayGuard comps_guard{free_fn};
                    try {
                        comps_guard.arr = Call("/Script/Engine.Actor:K2_GetComponentsByClass", actor, [&](Parameters& p) {
                            p.Put("ComponentClass", smc_class);
                        }).Get<NativeArray>("ReturnValue");
                    } catch (...) { continue; }
                    const auto comp_count = std::max<std::int32_t>(0, comps_guard.arr.count);
                    const bool is_hlod_actor = (verdict == 2);
                    for (std::int32_t ci = 0; ci < comp_count; ++ci) {
                        const auto comp = Read<Address>(comps_guard.arr.data + static_cast<std::size_t>(ci) * sizeof(Address));
                        if (!comp || IsA(comp, "HLODInstancedStaticMeshComponent") || IsA(comp, "SplineMeshComponent")) continue;
                        const bool is_ism = IsA(comp, "InstancedStaticMeshComponent");
                        if (!is_ism && is_hlod_actor) continue;
                        if (ReadCachedBool(comp, comp_hidden_field_, has_comp_hidden_)) continue;
                        if (get_col_state_ > 0) {
                            try {
                                // Colliding components are already tested accurately by the physics raycast passes;
                                // skip them in the coarse OBB fallback so clicking empty air inside a curved road or archway doesn't false-hit.
                                if (Call("/Script/Engine.PrimitiveComponent:GetCollisionEnabled", comp).Get<std::uint8_t>("ReturnValue") != 0) continue;
                            } catch (...) {}
                        }
                        if (is_visible_state_ > 0) {
                            try { if (!Call("/Script/Engine.SceneComponent:IsVisible", comp).Get<bool>("ReturnValue")) continue; } catch (...) {}
                        }
                        const auto mesh = has_smc_mesh_ ? Read<Address>(comp + smc_mesh_field_.offset) : ObjectField(comp, "StaticMesh");
                        if (!mesh) continue;
                        const auto mesh_path = Path(mesh);
                        if (IsIgnoredNativeMesh(mesh_path)) continue;
                        Vector lmin{-50.0, -50.0, -50.0}, lmax{50.0, 50.0, 50.0};
                        bool got_bounds{};
                        if (static_mesh_bounds_state_ > 0) {
                            try {
                                const auto mb = Call("/Script/Engine.StaticMesh:GetBounds", mesh).Get<MeshBounds>("ReturnValue");
                                if (Finite(mb.origin) && Finite(mb.extent) && (mb.extent[0] > 0.0 || mb.extent[1] > 0.0 || mb.extent[2] > 0.0)) {
                                    for (std::size_t a = 0; a < 3; ++a) { lmin[a] = mb.origin[a] - mb.extent[a]; lmax[a] = mb.origin[a] + mb.extent[a]; }
                                    got_bounds = true;
                                }
                            } catch (...) {}
                        }
                        if (!got_bounds) {
                            try {
                                const auto loc = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", comp);
                                const auto lo = loc.Get<Vector>("Min"), hi = loc.Get<Vector>("Max");
                                if (Finite(lo) && Finite(hi) && (hi[0] > lo[0] || hi[1] > lo[1] || hi[2] > lo[2])) { lmin = lo; lmax = hi; }
                            } catch (...) {}
                        }
                        const double local_radius = 0.5 * editor::geometry::Length(editor::geometry::Sub(lmax, lmin));
                        if (is_ism) {
                            if (ism_count_state_ <= 0 || ism_get_tf_state_ <= 0 || ism_upd_tf_state_ <= 0) continue;
                            const auto inst_count = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", comp).Get<std::int32_t>("ReturnValue");
                            if (inst_count <= 0) continue;
                            std::vector<std::int32_t> indices;
                            if (inst_count <= 64) {
                                indices.reserve(static_cast<std::size_t>(inst_count));
                                for (std::int32_t k = 0; k < inst_count; ++k) indices.push_back(k);
                            } else if (ism_overlap_sphere_state_ > 0) {
                                const double seg_start = std::max(0.0, aabb_enter);
                                const double seg_end = std::min(search_limit, aabb_exit);
                                const double seg_len = std::max(1.0, seg_end - seg_start);
                                const int steps = std::clamp(static_cast<int>(std::ceil(seg_len / 600.0)), 1, 10);
                                const double step_len = seg_len / steps;
                                const float sphere_r = static_cast<float>(std::clamp(step_len * 0.75 + local_radius * 2.0 + 150.0, 200.0, 3000.0));
                                std::unordered_set<std::int32_t> seen_idx;
                                for (int s = 0; s < steps; ++s) {
                                    const double dist_mid = seg_start + (s + 0.5) * step_len;
                                    const Vector center = editor::geometry::Add(start, editor::geometry::Scale(direction, dist_mid));
                                    ArrayGuard idx_guard{free_fn};
                                    try {
                                        idx_guard.arr = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstancesOverlappingSphere", comp, [&](Parameters& p) {
                                            p.Put("Center", center);
                                            p.Put("Radius", sphere_r);
                                            p.Put("bSphereInWorldSpace", true);
                                        }).Get<NativeArray>("ReturnValue");
                                    } catch (...) { continue; }
                                    const auto ic = std::min<std::int32_t>(std::max<std::int32_t>(0, idx_guard.arr.count), 256);
                                    for (std::int32_t k = 0; k < ic; ++k) {
                                        const auto idx = Read<std::int32_t>(idx_guard.arr.data + static_cast<std::size_t>(k) * sizeof(std::int32_t));
                                        if (idx >= 0 && idx < inst_count && seen_idx.insert(idx).second) indices.push_back(idx);
                                    }
                                }
                            }
                            if (indices.empty() && inst_count <= 512) {
                                indices.reserve(static_cast<std::size_t>(inst_count));
                                for (std::int32_t k = 0; k < inst_count; ++k) indices.push_back(k);
                            }
                            for (const auto idx : indices) {
                                Transform itf{};
                                try {
                                    const auto res = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", comp, [&](Parameters& p) {
                                        p.Put("InstanceIndex", idx); p.Put("bWorldSpace", true);
                                    });
                                    if (!res.Get<bool>("ReturnValue")) continue;
                                    itf = res.Get<Transform>("OutInstanceTransform");
                                } catch (...) { continue; }
                                double t_en{}, t_ex{};
                                if (RayIntersectsOBB(start, direction, itf, lmin, lmax, search_limit, t_en, t_ex) && t_en > 1.0) {
                                    const double max_s = std::max({std::abs(itf.scale[0]), std::abs(itf.scale[1]), std::abs(itf.scale[2])});
                                    obb_hits.push_back({actor, comp, idx, t_en, t_ex, local_radius * max_s});
                                }
                            }
                        } else {
                            Transform ctf{};
                            try { ctf = Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld", comp).Get<Transform>("ReturnValue"); }
                            catch (...) { continue; }
                            double t_en{}, t_ex{};
                            if (RayIntersectsOBB(start, direction, ctf, lmin, lmax, search_limit, t_en, t_ex) && (is_snappy_road || t_en > 1.0)) {
                                if (is_snappy_road) {
                                    if (t_en > static_cast<double>(road_collider_dist) + 50.0 ||
                                        t_ex < static_cast<double>(road_collider_dist) - 50.0) continue;
                                    t_en = std::max(1.0, std::max(t_en, static_cast<double>(road_collider_dist) - 5.0));
                                }
                                const double max_s = std::max({std::abs(ctf.scale[0]), std::abs(ctf.scale[1]), std::abs(ctf.scale[2])});
                                obb_hits.push_back({actor, comp, -1, t_en, t_ex, local_radius * max_s});
                            }
                        }
                    }
                }
                for (const auto& h : obb_hits) {
                    add_regular_hit(Candidate{h.actor, h.comp, h.hit_item, h.enter, h.exit, h.radius, false});
                }
            }
        }
        struct UnifiedHit {
            bool is_fastgeo{};
            Candidate regular{};
            NativeEdit fg_edit{};
            double enter{1e30};
            double exit{1e30};
            double radius{1e30};
            bool preferred_phys{};
            Address key_comp{};
            std::int32_t key_item{-1};
        };
        std::vector<UnifiedHit> unified;
        for (const auto& r : regular_hits) {
            UnifiedHit u;
            u.is_fastgeo = false;
            u.regular = r;
            u.enter = r.enter;
            u.exit = r.exit;
            u.radius = r.radius;
            u.preferred_phys = r.from_physics;
            u.key_comp = r.comp;
            u.key_item = r.hit_item;
            unified.push_back(std::move(u));
        }
        // UE 5.6 FastGeoStreaming pass: pick cooked static meshes & ISM instances inside active UFastGeoContainers.
        if (fastgeo_ready_) {
            const double max_fg = std::min(clamped_dist, 30000.0);
            const double fg_limit = std::clamp(
                terrain_limit < 1e20f ? static_cast<double>(terrain_limit) + 40.0 : max_fg, 10.0, max_fg);
            const double fg_phys_hint = (fastgeo_dist < terrain_limit + 20.0f && fastgeo_dist < 1e20f)
                ? static_cast<double>(fastgeo_dist) : -1.0;
            for (auto& fg : PickFastGeoAtRay(start, direction, fg_limit, fg_phys_hint)) {
                UnifiedHit u;
                u.is_fastgeo = true;
                u.key_comp = fg.edit.fastgeo_comp;
                u.key_item = fg.edit.instance_index;
                u.enter = fg.enter;
                u.exit = fg.exit;
                u.radius = fg.radius;
                u.preferred_phys = fg.phys_matched;
                u.fg_edit = std::move(fg.edit);
                unified.push_back(std::move(u));
            }
        }
        if (unified.empty()) return {{}, fastgeo_dist < terrain_limit && fastgeo_dist < 1e20f};
        std::sort(unified.begin(), unified.end(), [](const UnifiedHit& a, const UnifiedHit& b) {
            if (std::abs(a.enter - b.enter) > 10.0) return a.enter < b.enter;
            if (a.preferred_phys != b.preferred_phys) return a.preferred_phys;
            if (std::abs(a.radius - b.radius) > 1.0) return a.radius < b.radius;
            if (a.key_comp != b.key_comp) return a.key_comp < b.key_comp;
            return a.key_item < b.key_item;
        });
        // Promote the smallest inner object nested inside the front enclosing hit while preserving the outer hit right behind it for click-cycling.
        if (unified.size() > 1 && !unified[0].preferred_phys) {
            std::size_t best_idx = 0;
            for (std::size_t k = 1; k < unified.size(); ++k) {
                if (unified[k].enter <= unified[best_idx].exit + 5.0 &&
                    unified[k].radius < unified[best_idx].radius * 0.85) {
                    best_idx = k;
                }
            }
            if (best_idx != 0) {
                auto promoted = std::move(unified[best_idx]);
                unified.erase(unified.begin() + static_cast<std::ptrdiff_t>(best_idx));
                unified.insert(unified.begin(), std::move(promoted));
            }
        }
        NativePickResult result;
        constexpr std::size_t max_candidates = 8;
        for (auto& u : unified) {
            if (result.candidates.size() >= max_candidates) break;
            if (u.is_fastgeo) {
                result.candidates.push_back(std::move(u.fg_edit));
            } else if (auto built = BuildRegularNativeEdit(u.regular.actor, u.regular.comp, u.regular.hit_item)) {
                result.candidates.push_back(std::move(*built));
            }
        }
        result.hit_fastgeo = result.candidates.empty() && fastgeo_dist < terrain_limit && fastgeo_dist < 1e20f;
        return result;
    }
    struct NativeAreaScanResult {
        std::vector<NativeEdit> items;
        std::size_t total_matched{};
        bool truncated{};
    };
    // Only generation-checked handles survive a Game tick. Component addresses
    // and engine-owned arrays remain local to the current slice.
    struct AreaCursor {
        enum class Phase { actors, containers, done } phase{Phase::actors};
        std::vector<Handle> owners;
        std::optional<NativeKind> kind;
        std::unordered_set<std::string> assets;
        std::size_t next{};
        bool initialized{};
        void Advance(Phase target) {
            phase = target;
            owners.clear();
            next = 0;
            initialized = false;
        }
    };
    NativeAreaScanResult ScanNativeInArea(const Vector& center, double radius, std::string_view query,
                                          std::size_t limit, std::span<const Address> ignored, AreaCursor* cursor = nullptr) {
        NativeAreaScanResult result;
        if (!EnsureNativeEdit() || !Finite(center) || !std::isfinite(radius) || radius <= 0.0) {
            if (cursor) cursor->Advance(AreaCursor::Phase::done);
            return result;
        }
        const double clamped_r = std::clamp(radius, 10.0, 20000.0);
        const double r_sq = clamped_r * clamped_r;
        const std::size_t max_items = std::clamp<std::size_t>(limit, 1, cursor ? Limits::SpawnBatch : 128);
        const std::string query_lower = SearchText(std::string(query));
        const auto matches_query = [&](std::string_view asset_path, std::string_view actor_name) -> bool {
            if (cursor && !cursor->assets.empty() && !cursor->assets.contains(std::string(asset_path))) return false;
            if (query_lower.empty()) return true;
            if (SearchText(std::string(asset_path)).find(query_lower) != std::string::npos) return true;
            if (!actor_name.empty() && SearchText(std::string(actor_name)).find(query_lower) != std::string::npos) return true;
            if (AssetPath(asset_path) && SearchText(catalog_names_.Name(asset_path).label).find(query_lower) != std::string::npos) return true;
            return false;
        };
        const auto sphere_hits_aabb = [&](const Vector& lo, const Vector& hi) -> bool {
            double dist_sq = 0.0;
            for (std::size_t a = 0; a < 3; ++a) {
                const double v = std::clamp(center[a], lo[a], hi[a]) - center[a];
                dist_sq += v * v;
            }
            return dist_sq <= r_sq;
        };
        const auto dist_sq_to = [&](const Vector& pt) -> double {
            const double dx = pt[0] - center[0], dy = pt[1] - center[1], dz = pt[2] - center[2];
            return dx * dx + dy * dy + dz * dz;
        };
        struct AreaEntry {
            double dist_sq{};
            bool is_fastgeo{};
            Address actor{}, comp{}, container{}, mesh{};
            std::int32_t hit_item{-1};
            bool is_ism{}, has_collider{};
            Transform comp_tf{}, world_tf{};
            editor::Matrix44 local_matrix{};
            Vector lmin{}, lmax{};
        };
        std::vector<AreaEntry> found;
        const auto smc_class = Find("/Script/Engine.StaticMeshComponent");
        const auto statics = Find("/Script/Engine.Default__GameplayStatics");
        const auto free_fn = profile_.Address("ue5.FMemory.Free");
        std::unordered_set<Address> ignored_set(ignored.begin(), ignored.end());
        // Pass 1: Regular UE StaticMesh / ISM actors within sphere.
        if (cursor && cursor->kind && IsFastGeo(*cursor->kind) && cursor->phase == AreaCursor::Phase::actors)
            cursor->Advance(AreaCursor::Phase::containers);
        const bool actor_pass = !cursor || cursor->phase == AreaCursor::Phase::actors;
        if (actor_pass && statics && smc_class && free_fn && get_all_actors_state_ > 0 && get_comps_by_class_state_ > 0) {
            if (const auto actor_class_obj = Find("/Script/Engine.Actor")) {
                struct ArrayGuard {
                    Address free_fn{};
                    NativeArray arr{};
                    ~ArrayGuard() { if (arr.data && free_fn) FreeNativeMemory(free_fn, arr.data); }
                };
                std::unordered_map<Address, std::uint8_t> class_kind;
                const auto classify = [&](Address actor) -> std::uint8_t {
                    const auto cls = Class(actor);
                    if (!cls) return 0;
                    if (const auto it = class_kind.find(cls); it != class_kind.end()) return it->second;
                    std::uint8_t v = 1;
                    if (IsA(actor, "Pawn") || IsA(actor, "Controller") || IsA(actor, "LandscapeProxy") ||
                        IsA(actor, "Volume") || IsA(actor, "OnlyCollisionStaticMeshActor") || IsA(actor, "OnlyCollisionRoadWorldPartitionActor") ||
                        IsA(actor, "NiagaraActor")) {
                        v = 0;
                    } else {
                        const auto acls = Name(cls);
                        for (const std::string_view blocked : {"NPC", "Vehicle", "Water", "Player", "Monster", "Trigger", "Sound", "Camera", "Start", "SpawnManager", "ProxyMesh"}) {
                            if (acls.find(blocked) != std::string::npos) { v = 0; break; }
                        }
                        if (v && (IsA(actor, "WorldPartitionHLOD") || acls.find("HLOD") != std::string::npos)) v = 2;
                    }
                    class_kind.emplace(cls, v);
                    return v;
                };
                ArrayGuard actors_guard{free_fn};
                if (!cursor || !cursor->initialized) {
                    try {
                        actors_guard.arr = Call("/Script/Engine.GameplayStatics:GetAllActorsOfClass", statics, [&](Parameters& p) {
                            p.Put("WorldContextObject", World());
                            p.Put("ActorClass", actor_class_obj);
                        }).Get<NativeArray>("OutActors");
                    } catch (...) { if (cursor) throw; }
                    if (cursor) {
                        std::vector<Address> actors(static_cast<std::size_t>(std::max(0,actors_guard.arr.count)));
                        if (!actors.empty() && (!actors_guard.arr.data || core_.read_memory(core_.user,actors_guard.arr.data,
                                {reinterpret_cast<std::uint8_t*>(actors.data()),actors.size()*sizeof(Address)}).code != 0))
                            LocalizedStatus("error.memory","Engine object memory is unavailable");
                        PinAreaOwners(actors,ignored_set,cursor->owners);
                        cursor->initialized = true;
                        return result;
                    }
                }
                const auto count = cursor ? cursor->owners.size() : static_cast<std::size_t>(std::max(0, actors_guard.arr.count));
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(cursor ? 2 : 60);
                const auto first = cursor ? cursor->next : 0;
                for (std::size_t i = first; i < count; ++i) {
                    if (i > first && (cursor || (i & 255) == 0) && std::chrono::steady_clock::now() >= deadline) {
                        if (!cursor) result.truncated = true;
                        break;
                    }
                    if (cursor) cursor->next = i + 1;
                    const auto actor = cursor ? Resolve(cursor->owners[i]) : Read<Address>(actors_guard.arr.data + i * sizeof(Address));
                    if (!actor || ignored_set.contains(actor)) continue;
                    if (cursor && !ValidObject(actor)) continue;
                    const auto verdict = classify(actor);
                    if (verdict == 0) continue;
                    if (ReadCachedBool(actor, actor_hidden_field_, has_actor_hidden_)) continue;
                    if (has_actor_root_ && !Read<Address>(actor + actor_root_field_.offset)) continue;
                    Vector origin{}, extent{};
                    try {
                        const auto bres = Call("/Script/Engine.Actor:GetActorBounds", actor, [&](Parameters& p) {
                            p.Put("bOnlyCollidingComponents", false);
                            p.Put("bIncludeFromChildActors", true);
                        });
                        origin = bres.Get<Vector>("Origin");
                        extent = bres.Get<Vector>("BoxExtent");
                    } catch (...) { continue; }
                    if (!Finite(origin) || !Finite(extent) || (extent[0] <= 0.1 && extent[1] <= 0.1 && extent[2] <= 0.1)) continue;
                    if (!sphere_hits_aabb(editor::geometry::Sub(origin, extent), editor::geometry::Add(origin, extent))) continue;
                    ArrayGuard comps_guard{free_fn};
                    try {
                        comps_guard.arr = Call("/Script/Engine.Actor:K2_GetComponentsByClass", actor, [&](Parameters& p) {
                            p.Put("ComponentClass", smc_class);
                        }).Get<NativeArray>("ReturnValue");
                    } catch (...) { continue; }
                    const auto cc = std::min<std::int32_t>(std::max<std::int32_t>(0, comps_guard.arr.count), 64);
                    const std::string actor_name = query_lower.empty() ? std::string{} : Name(actor);
                    for (std::int32_t j = 0; j < cc; ++j) {
                        const auto comp = Read<Address>(comps_guard.arr.data + static_cast<std::size_t>(j) * sizeof(Address));
                        if (!comp || IsA(comp, "HLODInstancedStaticMeshComponent") || IsA(comp, "SplineMeshComponent")) continue;
                        const bool is_ism = IsA(comp, "InstancedStaticMeshComponent");
                        if (cursor && cursor->kind && IsIsmNative(*cursor->kind) != is_ism) continue;
                        if (verdict == 2 && !is_ism) continue;
                        if (ReadCachedBool(comp, comp_hidden_field_, has_comp_hidden_)) continue;
                        if (is_visible_state_ > 0) {
                            try { if (!Call("/Script/Engine.SceneComponent:IsVisible", comp).Get<bool>("ReturnValue")) continue; } catch (...) {}
                        }
                        const auto mesh = has_smc_mesh_ ? Read<Address>(comp + smc_mesh_field_.offset) : ObjectField(comp, "StaticMesh");
                        if (!mesh) continue;
                        const auto mesh_path = Path(mesh);
                        if (IsIgnoredNativeMesh(mesh_path) || !matches_query(mesh_path, actor_name)) continue;
                        if (is_ism) {
                            if (ism_count_state_ <= 0 || ism_get_tf_state_ <= 0 || ism_upd_tf_state_ <= 0) continue;
                            const auto inst_count = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", comp).Get<std::int32_t>("ReturnValue");
                            if (inst_count <= 0) continue;
                            std::vector<std::int32_t> indices;
                            if (inst_count <= 64) {
                                indices.reserve(static_cast<std::size_t>(inst_count));
                                for (std::int32_t k = 0; k < inst_count; ++k) indices.push_back(k);
                            } else if (ism_overlap_sphere_state_ > 0) {
                                ArrayGuard idx_guard{free_fn};
                                try {
                                    idx_guard.arr = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstancesOverlappingSphere", comp, [&](Parameters& p) {
                                        p.Put("Center", center);
                                        p.Put("Radius", static_cast<float>(clamped_r));
                                        p.Put("bSphereInWorldSpace", true);
                                    }).Get<NativeArray>("ReturnValue");
                                } catch (...) { continue; }
                                const auto ic = std::min<std::int32_t>(std::max<std::int32_t>(0, idx_guard.arr.count), 512);
                                for (std::int32_t k = 0; k < ic; ++k) {
                                    const auto idx = Read<std::int32_t>(idx_guard.arr.data + static_cast<std::size_t>(k) * sizeof(std::int32_t));
                                    if (idx >= 0 && idx < inst_count) indices.push_back(idx);
                                }
                            } else if (inst_count <= 512) {
                                indices.reserve(static_cast<std::size_t>(inst_count));
                                for (std::int32_t k = 0; k < inst_count; ++k) indices.push_back(k);
                            }
                            for (const auto idx : indices) {
                                try {
                                    const auto res = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", comp, [&](Parameters& p) {
                                        p.Put("InstanceIndex", idx); p.Put("bWorldSpace", true);
                                    });
                                    if (!res.Get<bool>("ReturnValue")) continue;
                                    const auto itf = res.Get<Transform>("OutInstanceTransform");
                                    if (!Finite(itf.translation)) continue;
                                    const double d2 = dist_sq_to(itf.translation);
                                    if (d2 <= r_sq) found.push_back({d2, false, actor, comp, 0, mesh, idx, true});
                                } catch (...) {}
                            }
                        } else {
                            try {
                                const auto ctf = Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld", comp).Get<Transform>("ReturnValue");
                                if (!Finite(ctf.translation)) continue;
                                const double d2 = dist_sq_to(ctf.translation);
                                if (d2 <= r_sq) found.push_back({d2, false, actor, comp, 0, mesh, -1, false});
                            } catch (...) {}
                        }
                    }
                }
            }
        }
        // Pass 2: FastGeo containers within sphere.
        if (cursor && actor_pass && (!cursor->initialized || cursor->next == cursor->owners.size()))
            cursor->Advance(cursor->kind ? AreaCursor::Phase::done : AreaCursor::Phase::containers);
        if ((!cursor || !actor_pass) && fastgeo_ready_ && level_world_.size) {
            const auto current_world = World();
            const auto fg_class = Find("/Script/FastGeoStreaming.FastGeoContainer");
            if (current_world && fg_class) {
                const auto total = Member<std::int32_t>(registry_, "objects.countOffset");
                const auto chunks_count = Member<std::int32_t>(registry_, "objects.numChunksOffset");
                const auto chunks_ptr = Member<Address>(registry_, "objects.itemsOffset");
                if (total > 0 && chunks_count > 0 && chunks_ptr) {
                    std::vector<Address> containers;
                    std::size_t found_count{};
                    if (!cursor || !cursor->initialized) containers.resize(4096);
                    if ((cursor && cursor->initialized) || CollectObjectsByClassRaw(chunks_ptr, static_cast<std::uint32_t>(total),
                            static_cast<std::uint32_t>(chunks_count), Offset("objects.chunkSize"),
                            Offset("objects.itemStride"), Offset("objects.objectOffset"), Offset("object.class"),
                            fg_class, containers.data(), containers.size(), &found_count)) {
                        if (found_count && found_count == containers.size()) result.truncated = true;
                        if (cursor && !cursor->initialized) {
                            PinAreaOwners(std::span<const Address>(containers.data(),found_count),{},cursor->owners);
                            cursor->initialized = true;
                            return result;
                        }
                        std::unordered_map<Address, std::pair<Vector, Vector>> mesh_bounds_cache;
                        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(cursor ? 2 : 60);
                        const auto first = cursor ? cursor->next : 0;
                        const auto count = cursor ? cursor->owners.size() : found_count;
                        for (std::size_t ci = first; ci < count; ++ci) {
                            if (ci > first && (cursor || (ci & 31) == 0) && std::chrono::steady_clock::now() >= deadline) {
                                if (!cursor) result.truncated = true;
                                break;
                            }
                            if (cursor) cursor->next = ci + 1;
                            const auto container = cursor ? Resolve(cursor->owners[ci]) : containers[ci];
                            if (!container) continue;
                            Address outer{};
                            try { outer = Member<Address>(container, "object.outer"); } catch (...) { continue; }
                            if (!outer || (outer != level_ && !IsA(outer, "Level"))) continue;
                            try { if (Read<Address>(outer + level_world_.offset) != current_world) continue; } catch (...) { continue; }
                            NativeArray render_arr{};
                            try { render_arr = Read<NativeArray>(container + fg_.render_components_offset); } catch (...) { continue; }
                            if (!render_arr.data || render_arr.count <= 0 || render_arr.count > 65536) continue;
                            std::vector<Address> subobjs(static_cast<std::size_t>(render_arr.count));
                            if (core_.read_memory(core_.user, render_arr.data, {reinterpret_cast<std::uint8_t*>(subobjs.data()),
                                    subobjs.size() * sizeof(Address)}).code != 0) continue;
                            std::vector<Address> phys_comps;
                            try {
                                const auto phys_arr = Read<NativeArray>(container + fg_.physics_components_offset);
                                if (phys_arr.data && phys_arr.count > 0 && phys_arr.count <= 65536) {
                                    phys_comps.resize(static_cast<std::size_t>(phys_arr.count));
                                    if (core_.read_memory(core_.user, phys_arr.data, {reinterpret_cast<std::uint8_t*>(phys_comps.data()),
                                            phys_comps.size() * sizeof(Address)}).code == 0) {
                                        std::sort(phys_comps.begin(), phys_comps.end());
                                    } else {
                                        phys_comps.clear();
                                    }
                                }
                            } catch (...) { phys_comps.clear(); }
                            const std::string cont_name = query_lower.empty() ? std::string{} : Name(container);
                            for (const auto subobj : subobjs) {
                                if (subobj <= fg_.subobj_offset) continue;
                                const Address comp = subobj - fg_.subobj_offset;
                                try {
                                    if (Read<Address>(comp + fg_.scene_proxy_offset) == 0) continue;
                                    const auto wb = Read<MeshBounds>(comp + fg_.world_bounds_offset);
                                    if (!Finite(wb.origin) || !Finite(wb.extent)) continue;
                                    if (!sphere_hits_aabb(editor::geometry::Sub(wb.origin, wb.extent), editor::geometry::Add(wb.origin, wb.extent))) continue;
                                    const auto* vt = ValidateFastGeoVtable(comp);
                                    if (!vt || !vt->render_valid) continue;
                                    if (cursor && cursor->kind && IsIsmNative(*cursor->kind) != (vt->kind == FastGeoVtable::Kind::ism)) continue;
                                    Address dyn_props{};
                                    if (!InvokeAccessor(vt->get_dyn_props, comp, &dyn_props) || !dyn_props) continue;
                                    if ((Read<std::uint32_t>(dyn_props + fg_.dyn_render_flags_offset) & 1u) == 0u) continue;
                                    const auto mesh = Read<Address>(dyn_props + fg_.dyn_static_mesh_offset);
                                    if (!mesh || !IsA(mesh, "StaticMesh")) continue;
                                    const auto mesh_path = Path(mesh);
                                    if (IsIgnoredNativeMesh(mesh_path) || !matches_query(mesh_path, cont_name)) continue;
                                    const auto pstate = Read<std::uint32_t>(comp + fg_.physics_state_offset);
                                    const bool has_collider = pstate != 0 && std::binary_search(phys_comps.begin(), phys_comps.end(), comp);
                                    Vector lmin{-50.0, -50.0, -50.0}, lmax{50.0, 50.0, 50.0};
                                    if (const auto mit = mesh_bounds_cache.find(mesh); mit != mesh_bounds_cache.end()) {
                                        lmin = mit->second.first; lmax = mit->second.second;
                                    } else {
                                        bool got{};
                                        if (static_mesh_bounds_state_ > 0) {
                                            try {
                                                const auto mb = Call("/Script/Engine.StaticMesh:GetBounds", mesh).Get<MeshBounds>("ReturnValue");
                                                if (Finite(mb.origin) && Finite(mb.extent) && (mb.extent[0] > 0.0 || mb.extent[1] > 0.0 || mb.extent[2] > 0.0)) {
                                                    lmin = editor::geometry::Sub(mb.origin, mb.extent);
                                                    lmax = editor::geometry::Add(mb.origin, mb.extent);
                                                    got = true;
                                                }
                                            } catch (...) {}
                                        }
                                        if (!got && vt->kind == FastGeoVtable::Kind::static_mesh) {
                                            const auto lb = Read<MeshBounds>(comp + fg_.local_bounds_offset);
                                            if (Finite(lb.origin) && Finite(lb.extent) && (lb.extent[0] > 0.0 || lb.extent[1] > 0.0 || lb.extent[2] > 0.0)) {
                                                lmin = editor::geometry::Sub(lb.origin, lb.extent);
                                                lmax = editor::geometry::Add(lb.origin, lb.extent);
                                            }
                                        }
                                        mesh_bounds_cache.emplace(mesh, std::pair{lmin, lmax});
                                    }
                                    const auto comp_tf = Read<Transform>(comp + fg_.transform2_offset);
                                    const auto is_flat_overlay_strip = [&](const Transform& tf) {
                                        if (has_collider) return false;
                                        Vector lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
                                        for (std::size_t c = 0; c < 8; ++c) {
                                            const Vector pt = editor::TransformPoint(tf, {
                                                (c & 1) ? lmax[0] : lmin[0], (c & 2) ? lmax[1] : lmin[1], (c & 4) ? lmax[2] : lmin[2]
                                            });
                                            for (std::size_t a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], pt[a]); hi[a] = std::max(hi[a], pt[a]); }
                                        }
                                        const double span_xy = std::max(hi[0] - lo[0], hi[1] - lo[1]);
                                        const double height_z = hi[2] - lo[2];
                                        return span_xy >= 350.0 && height_z <= 75.0 && span_xy >= height_z * 6.0;
                                    };
                                    if (vt->kind == FastGeoVtable::Kind::static_mesh) {
                                        if (is_flat_overlay_strip(comp_tf)) continue;
                                        const double d2 = dist_sq_to(wb.origin);
                                        if (d2 <= r_sq || dist_sq_to(comp_tf.translation) <= r_sq) {
                                            found.push_back({std::min(d2, dist_sq_to(comp_tf.translation)), true, 0, comp, container, mesh, -1, false, has_collider, comp_tf, comp_tf, {}, lmin, lmax});
                                        }
                                    } else {
                                        const auto inst = Read<NativeArray>(comp + fg_.ism_instances_offset);
                                        if (!inst.data || inst.count <= 0 || inst.count > 8192) continue;
                                        std::vector<editor::Matrix44> mats(static_cast<std::size_t>(inst.count));
                                        if (core_.read_memory(core_.user, inst.data, {reinterpret_cast<std::uint8_t*>(mats.data()),
                                                mats.size() * sizeof(editor::Matrix44)}).code != 0) continue;
                                        const auto m_parent = editor::TransformToMatrix(comp_tf);
                                        for (std::int32_t idx = 0; idx < inst.count; ++idx) {
                                            const auto& m_local = mats[static_cast<std::size_t>(idx)];
                                            const auto itf = editor::MatrixToTransform(editor::MultiplyMatrix(m_local, m_parent));
                                            if (std::abs(itf.scale[0]) < 1e-3 && std::abs(itf.scale[1]) < 1e-3 && std::abs(itf.scale[2]) < 1e-3) continue;
                                            if (!Finite(itf.translation)) continue;
                                            const double d2 = dist_sq_to(itf.translation);
                                            if (d2 > r_sq || is_flat_overlay_strip(itf)) continue;
                                            found.push_back({d2, true, 0, comp, container, mesh, idx, true, has_collider, comp_tf, itf, m_local, lmin, lmax});
                                        }
                                    }
                                } catch (...) { continue; }
                            }
                        }
                    } else {
                        // A failed registry walk cannot establish a unique plan match.
                        result.truncated = true;
                    }
                }
            }
        }
        if (cursor && !actor_pass && cursor->next == cursor->owners.size()) cursor->Advance(AreaCursor::Phase::done);
        result.total_matched = found.size();
        if (cursor && found.size() > max_items) result.truncated = true;
        std::sort(found.begin(), found.end(), [](const AreaEntry& a, const AreaEntry& b) {
            if (a.dist_sq != b.dist_sq) return a.dist_sq < b.dist_sq;
            if (a.comp != b.comp) return a.comp < b.comp;
            return a.hit_item < b.hit_item;
        });
        result.items.reserve(std::min(found.size(), max_items));
        for (const auto& entry : found) {
            if (result.items.size() >= max_items) break;
            if (!entry.is_fastgeo) {
                if (auto built = BuildRegularNativeEdit(entry.actor, entry.comp, entry.hit_item)) {
                    result.items.push_back(std::move(*built));
                }
            } else {
                NativeEdit edit;
                edit.kind = entry.is_ism ? NativeKind::fastgeo_ism_instance : NativeKind::fastgeo_static_mesh;
                edit.container = Pin(entry.container);
                if (!edit.container.id) continue;
                edit.fastgeo_comp = entry.comp;
                edit.instance_index = entry.hit_item;
                edit.fastgeo_comp_tf = entry.comp_tf;
                edit.original_instance_matrix = entry.local_matrix;
                edit.actor_name = Name(entry.container);
                edit.fastgeo_has_physics = entry.has_collider;
                const auto mesh_path = Path(entry.mesh);
                if (AssetPath(mesh_path)) edit.asset = mesh_path;
                CaptureFastGeoStyle(edit);
                Pose pose;
                pose.position = entry.world_tf.translation;
                pose.rotation = editor::Euler(entry.world_tf.rotation);
                for (std::size_t a = 0; a < 3; ++a) {
                    edit.scale_signs[a] = entry.world_tf.scale[a] < 0.0 ? -1.0 : 1.0;
                    pose.scale[a] = std::clamp(std::abs(entry.world_tf.scale[a]), 0.01, 1000.0);
                }
                if (!pose.Valid()) continue;
                edit.original_pose = pose;
                edit.pose = pose;
                edit.local_min = entry.lmin;
                edit.local_max = entry.lmax;
                RefreshNativeBounds(edit, entry.world_tf);
                result.items.push_back(std::move(edit));
            }
        }
        return result;
    }
    void MoveNative(NativeEdit& edit, const Pose& pose, bool rebuild_physics = true) {
        if (!pose.Valid() || !EnsureNativeEdit()) return;
        if (edit.hidden && IsIsmNative(edit.kind)) {
            // History replay can change the pose while the instance is still parked.
            edit.pose = pose;
            RefreshNativeBounds(edit, NativeWorldTransform(edit, pose));
            return;
        }
        if (IsFastGeo(edit.kind)) {
            MoveFastGeoNative(edit, pose, rebuild_physics);
            return;
        }
        const auto comp = Resolve(edit.component);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto tf = NativeWorldTransform(edit, pose);
        if (edit.kind == NativeKind::ism_instance) {
            UpdateInstance(comp, edit.instance_index, tf, true);
        } else {
            if (!edit.mobility_changed && edit.original_mobility != 2) {
                Set(comp, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{2});
                edit.mobility_changed = true;
            }
            Call("/Script/Engine.SceneComponent:K2_SetWorldTransform", comp, [&](Parameters& p) {
                p.Put("NewTransform", tf);
                p.Put("bSweep", false);
                p.Put("bTeleport", true);
            });
        }
        edit.pose = pose;
        RefreshNativeBounds(edit, tf);
    }
    void SetNativeHidden(NativeEdit& edit, bool hidden) {
        if (edit.hidden == hidden || !EnsureNativeEdit()) return;
        if (IsFastGeo(edit.kind)) {
            SetFastGeoHidden(edit, hidden);
            return;
        }
        const auto comp = Resolve(edit.component);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        if (edit.kind == NativeKind::ism_instance) {
            Transform tf{};
            if (hidden) {
                Pose parked = edit.pose;
                parked.position[2] -= 50000.0;
                parked.scale = {0.0001, 0.0001, 0.0001};
                tf = NativeTransform(parked);
            } else {
                tf = NativeWorldTransform(edit, edit.pose);
            }
            UpdateInstance(comp, edit.instance_index, tf, true);
        } else {
            Call("/Script/Engine.SceneComponent:SetVisibility", comp, [&](Parameters& p) {
                p.Put("bNewVisibility", !hidden);
                p.Put("bPropagateToChildren", false);
            });
            Set(comp, "PrimitiveComponent:SetCollisionEnabled", "NewType", hidden ? std::uint8_t{0} : edit.original_collision);
        }
        edit.hidden = hidden;
    }
    bool SetNativeCustomData(NativeEdit& edit, const std::vector<float>& values) {
        if (!NativeAlive(edit) || !EnsureNativeEdit()) return false;
        auto next = values;
        NormalizeCustomData(next);
        if (IsFastGeo(edit.kind)) {
            const auto comp = FastGeoAliveComp(edit);
            if (!comp) return false;
            const auto* vt = ValidateFastGeoVtable(comp);
            if (!vt || !vt->render_valid) return false;
            if (edit.kind == NativeKind::fastgeo_ism_instance) {
                const auto inst_arr = Read<NativeArray>(comp + fg_.ism_instances_offset);
                const auto cd_arr = Read<NativeArray>(comp + fg_.ism_custom_data_offset);
                if (inst_arr.count <= 0 || edit.instance_index < 0 || edit.instance_index >= inst_arr.count ||
                    !cd_arr.data || cd_arr.count <= 0 || (cd_arr.count % inst_arr.count) != 0) return false;
                const auto stride = static_cast<std::size_t>(cd_arr.count / inst_arr.count);
                if (stride == 0 || stride > MaxCustomDataFloats || next.size() > stride) return false;
                std::vector<float> buf(stride, 0.0f);
                for (std::size_t i = 0; i < std::min(stride, next.size()); ++i) buf[i] = next[i];
                const auto destination = cd_arr.data + static_cast<Address>(edit.instance_index) * stride * sizeof(float);
                WriteFastGeoFields({{destination, buf.data(), stride * sizeof(float)}});
                // Only this instance is parked. Other instances share the render proxy.
                FastGeoRebuildRender(comp, *vt, true);
                NormalizeCustomData(buf);
                edit.custom_data = std::move(buf);
                return true;
            }
            const auto comp_cd = Read<NativeArray>(comp + fg_.custom_primitive_data_offset);
            if (!comp_cd.data || comp_cd.count <= 0 || comp_cd.count > static_cast<std::int32_t>(MaxCustomDataFloats)) return false;
            const auto count = static_cast<std::size_t>(comp_cd.count);
            if (next.size() > count) return false;
            std::vector<float> buf(count, 0.0f);
            for (std::size_t i = 0; i < std::min(count, next.size()); ++i) buf[i] = next[i];
            WriteFastGeoFields({{comp_cd.data, buf.data(), count * sizeof(float)}});
            FastGeoRebuildRender(comp, *vt, !edit.hidden);
            NormalizeCustomData(buf);
            edit.custom_data = std::move(buf);
            return true;
        }
        const auto comp = Resolve(edit.component);
        if (!comp) return false;
        if (edit.kind == NativeKind::ism_instance) {
            if (edit.instance_index < 0) return false;
            std::int32_t stride{};
            try {
                const auto num_f = Property(Class(comp), {"NumCustomDataFloats", "IntProperty", 4});
                stride = Read<std::int32_t>(comp + num_f.offset);
            } catch (...) { return false; }
            if (stride <= 0 || stride > static_cast<std::int32_t>(MaxCustomDataFloats)) return false;
            if (!EnsureInstanceColorApi()) return false;
            const auto count = static_cast<std::size_t>(stride);
            if (next.size() > count) return false;
            const auto write = [&](std::size_t i, float value, bool dirty) {
                return Call("/Script/Engine.InstancedStaticMeshComponent:SetCustomDataValue", comp, [&](Parameters& p) {
                    p.Put("InstanceIndex", edit.instance_index);
                    p.Put("CustomDataIndex", static_cast<std::int32_t>(i));
                    p.Put("CustomDataValue", value);
                    p.Put("bMarkRenderStateDirty", dirty);
                }).Get<bool>("ReturnValue");
            };
            std::size_t written{};
            try {
                for (; written < count; ++written)
                    if (!write(written, ColorSlot(next, written), written + 1 == count))
                        LocalizedStatus("error.native_write", "Could not apply native object changes");
            } catch (...) {
                // Keep any slot that could not be rolled back visible to history and restore.
                while (written) {
                    const auto i = --written;
                    try { if (write(i, ColorSlot(edit.custom_data, i), i == 0)) continue; }
                    catch (...) {}
                    SetColorSlot(edit.custom_data, i, ColorSlot(next, i));
                }
                throw;
            }
            edit.custom_data = std::move(next);
            return true;
        }
        if (!EnsureCustomDataApi()) return false;
        const std::size_t slots = std::max(edit.custom_data.size(), next.size());
        for (std::size_t i = 0; i < slots; ++i) {
            const float val = i < next.size() ? next[i] : 0.0f;
            Call("/Script/Engine.PrimitiveComponent:SetCustomPrimitiveDataFloat", comp, [&](Parameters& p) {
                p.Put("DataIndex", static_cast<std::int32_t>(i));
                p.Put("Value", val);
            });
        }
        if (edit.color_slots) edit.color_slots = std::max(*edit.color_slots,slots);
        edit.custom_data = std::move(next);
        return true;
    }
    bool RestoreNative(NativeEdit& edit) {
        if (!NativeAlive(edit)) return false;
        if (!EnsureNativeEdit()) LocalizedStatus("error.native_write", "Could not apply native object changes");
        if (IsFastGeo(edit.kind)) {
            RestoreFastGeoNative(edit);
            return true;
        }
        if (edit.hidden) SetNativeHidden(edit, false);
        if (edit.custom_data != edit.original_custom_data && !SetNativeCustomData(edit, edit.original_custom_data))
            LocalizedStatus("error.native_write", "Could not apply native object changes");
        MoveNative(edit, edit.original_pose);
        if (edit.kind == NativeKind::static_mesh && edit.mobility_changed) {
            if (const auto comp = Resolve(edit.component)) {
                try { Set(comp, "SceneComponent:SetMobility", "NewMobility", edit.original_mobility); } catch (...) {}
            }
            edit.mobility_changed = false;
        }
        return true;
    }
    void Attach(const LiveItem& item,const LiveItem& parent) {
        if (item.ism_managed) return;
        Bind("/Script/Engine.Actor:K2_AttachToActor",{{"ParentActor","ObjectProperty",8},{"SocketName","NameProperty",sizeof(NativeName)},
            {"LocationRule","EnumProperty|ByteProperty",1},{"RotationRule","EnumProperty|ByteProperty",1},{"ScaleRule","EnumProperty|ByteProperty",1},
            {"bWeldSimulatedBodies","BoolProperty",1},{"ReturnValue","BoolProperty",1}});
        if (!Call("/Script/Engine.Actor:K2_AttachToActor",Resolve(item.actor),[&](Parameters& p) {
            p.Put("ParentActor",Resolve(parent.actor)); p.Put("SocketName",NativeName{});
            p.Put("LocationRule",std::uint8_t{1}); p.Put("RotationRule",std::uint8_t{1}); p.Put("ScaleRule",std::uint8_t{1});
            p.Put("bWeldSimulatedBodies",false);
        }).Get<bool>("ReturnValue")) LocalizedStatus("blueprint.error_attach","The engine could not attach a blueprint object");
    }
    void Detach(const LiveItem& item) {
        if (item.ism_managed) return;
        Bind("/Script/Engine.Actor:K2_DetachFromActor",{{"LocationRule","EnumProperty|ByteProperty",1},
            {"RotationRule","EnumProperty|ByteProperty",1},{"ScaleRule","EnumProperty|ByteProperty",1}});
        Call("/Script/Engine.Actor:K2_DetachFromActor",Resolve(item.actor),[](Parameters& p) {
            p.Put("LocationRule",std::uint8_t{1}); p.Put("RotationRule",std::uint8_t{1}); p.Put("ScaleRule",std::uint8_t{1});
        });
    }
    bool Faulted() const { return faulted_; }
private:
    bool EnsureInstanceColorApi() {
        return TryBindOptional(ism_set_cd_state_, "/Script/Engine.InstancedStaticMeshComponent:SetCustomDataValue",
            {{"InstanceIndex", "IntProperty", 4}, {"CustomDataIndex", "IntProperty", 4},
             {"CustomDataValue", "FloatProperty", 4}, {"bMarkRenderStateDirty", "BoolProperty", 1},
             {"ReturnValue", "BoolProperty", 1}});
    }
    bool CaptureColorSlots(NativeEdit& edit, NativeArray data, std::size_t slots, std::size_t index) const {
        // Normalization trims trailing zeroes, including every slot on some instances.
        if (!slots) {
            edit.color_slots = 0;
            return true;
        }
        if (!data.data || data.count <= 0 || slots > MaxCustomDataFloats ||
            index >= static_cast<std::size_t>(data.count) / slots) return false;
        std::vector<float> values(slots);
        if (core_.read_memory(core_.user, data.data + index * slots * sizeof(float),
                {reinterpret_cast<std::uint8_t*>(values.data()), slots * sizeof(float)}).code != 0) return false;
        edit.color_slots = slots;
        NormalizeCustomData(values);
        edit.custom_data = std::move(values);
        return true;
    }
    void CaptureFastGeoStyle(NativeEdit& edit) const {
        const auto comp = edit.fastgeo_comp;
        if (IsIsmNative(edit.kind))
            edit.can_transform = editor::InvertAffineMatrix(editor::TransformToMatrix(edit.fastgeo_comp_tf)).has_value();
        try {
            if (IsIsmNative(edit.kind)) {
                const auto instances = Read<NativeArray>(comp + fg_.ism_instances_offset);
                const auto values = Read<NativeArray>(comp + fg_.ism_custom_data_offset);
                if (edit.instance_index < 0 || edit.instance_index >= instances.count ||
                    values.count < 0 || values.count % instances.count != 0) return;
                CaptureColorSlots(edit, values, values.count / instances.count, edit.instance_index);
            } else {
                const auto values = Read<NativeArray>(comp + fg_.custom_primitive_data_offset);
                if (values.count >= 0) CaptureColorSlots(edit, values, values.count, 0);
            }
        } catch (...) { return; }
        edit.can_color = edit.color_slots.value_or(0) > 0;
        edit.original_custom_data = edit.custom_data;
    }
    void PinAreaOwners(std::span<const Address> objects,const std::unordered_set<Address>& ignored,std::vector<Handle>& owners) {
        if (objects.empty()) return;
        const auto count = Member<std::int32_t>(registry_,"objects.countOffset"),chunk_count = Member<std::int32_t>(registry_,"objects.numChunksOffset");
        if (count <= 0 || chunk_count <= 0) return;
        const auto chunks = Member<Address>(registry_,"objects.itemsOffset");
        if (!chunks) return;
        const auto chunk_size = Offset("objects.chunkSize"),stride = Offset("objects.itemStride"),object_offset = Offset("objects.objectOffset"),serial_offset = Offset("objects.serialOffset"),index_offset = Offset("object.internalIndex");
        const auto generation = objects_.generation(objects_.user);
        std::unordered_map<std::uint32_t,Address> chunk_pointers;
        std::vector<std::uint8_t> item(std::max(object_offset+sizeof(Address),serial_offset+sizeof(std::uint32_t)));
        owners.reserve(owners.size()+objects.size());
        for (const auto object : objects) {
            if (!object || ignored.contains(object)) continue;
            Handle handle{};
            const auto index = Read<std::int32_t>(object+index_offset);
            if (index >= 0 && index < count && static_cast<std::uint32_t>(index)/chunk_size < static_cast<std::uint32_t>(chunk_count)) {
                const auto chunk_index = static_cast<std::uint32_t>(index)/chunk_size;
                auto [position,inserted] = chunk_pointers.try_emplace(chunk_index);
                if (inserted) position->second = Read<Address>(chunks+static_cast<std::size_t>(chunk_index)*sizeof(Address));
                if (position->second) {
                    const auto address = position->second+static_cast<std::size_t>(static_cast<std::uint32_t>(index)%chunk_size)*stride;
                    if (core_.read_memory(core_.user,address,{item.data(),item.size()}).code != 0)
                        LocalizedStatus("error.memory","Engine object memory is unavailable");
                    Address registered{}; std::uint32_t serial{};
                    std::memcpy(&registered,item.data()+object_offset,sizeof(registered));
                    std::memcpy(&serial,item.data()+serial_offset,sizeof(serial));
                    if (registered == object) handle = {(std::uint64_t(serial)<<32)|(std::uint64_t(index)+1),generation};
                }
            }
            if (handle.id) owners.push_back(handle);
        }
    }
    std::optional<NativeEdit> BuildRegularNativeEdit(Address actor, Address comp, std::int32_t hit_item) {
        NativeEdit edit;
        edit.actor = Pin(actor);
        edit.component = Pin(comp);
        if (!edit.actor.id || !edit.component.id) return std::nullopt;
        edit.actor_name = Name(actor);
        bool have_bounds{};
        if (const auto mesh = ObjectField(comp, "StaticMesh")) {
            const auto mesh_path = Path(mesh);
            if (AssetPath(mesh_path)) edit.asset = mesh_path;
            if (static_mesh_bounds_state_ > 0) {
                try {
                    const auto mb = Call("/Script/Engine.StaticMesh:GetBounds", mesh).Get<MeshBounds>("ReturnValue");
                    if (Finite(mb.origin) && Finite(mb.extent) && (mb.extent[0] > 0.0 || mb.extent[1] > 0.0 || mb.extent[2] > 0.0)) {
                        for (std::size_t a = 0; a < 3; ++a) {
                            edit.local_min[a] = mb.origin[a] - mb.extent[a];
                            edit.local_max[a] = mb.origin[a] + mb.extent[a];
                        }
                        have_bounds = true;
                    }
                } catch (...) {}
            }
        }
        if (IsA(comp, "InstancedStaticMeshComponent")) {
            edit.kind = NativeKind::ism_instance;
            edit.instance_index = hit_item;
            if (hit_item >= 0) {
                try {
                    const auto num_f = Property(Class(comp), {"NumCustomDataFloats", "IntProperty", 4});
                    const auto arr_f = Property(Class(comp), {"PerInstanceSMCustomData", "ArrayProperty", 16});
                    const auto stride = Read<std::int32_t>(comp + num_f.offset);
                    const auto arr = Read<NativeArray>(comp + arr_f.offset);
                    if (stride >= 0 && CaptureColorSlots(edit, arr, stride, hit_item))
                        edit.can_color = stride > 0 && EnsureInstanceColorApi();
                } catch (...) {}
            }
        } else {
            edit.kind = NativeKind::static_mesh;
            try {
                const auto mob = Property(Class(comp), {"Mobility", "EnumProperty|ByteProperty", 1});
                edit.original_mobility = Read<std::uint8_t>(comp + mob.offset);
            } catch (...) { edit.original_mobility = 0; }
            try {
                edit.original_collision = Call("/Script/Engine.PrimitiveComponent:GetCollisionEnabled", comp).Get<std::uint8_t>("ReturnValue");
            } catch (...) { edit.original_collision = 3; }
        }
        if (edit.kind == NativeKind::static_mesh) {
            // Ordinary mesh components can grow their data array via the engine API.
            edit.can_color = EnsureCustomDataApi();
            try {
                const auto cpd_f = Property(Class(comp), {"CustomPrimitiveDataInternal", "StructProperty", 16, "CustomPrimitiveData"});
                const auto arr = Read<NativeArray>(comp + cpd_f.offset);
                if (arr.count >= 0) CaptureColorSlots(edit, arr, arr.count, 0);
            } catch (...) {}
        }
        edit.original_custom_data = edit.custom_data;
        Transform world_tf{};
        if (edit.kind == NativeKind::ism_instance) {
            const auto res = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", comp, [&](Parameters& p) {
                p.Put("InstanceIndex", edit.instance_index);
                p.Put("bWorldSpace", true);
            });
            if (!res.Get<bool>("ReturnValue")) return std::nullopt;
            world_tf = res.Get<Transform>("OutInstanceTransform");
        } else {
            world_tf = Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld", comp).Get<Transform>("ReturnValue");
        }
        Pose pose;
        pose.position = world_tf.translation;
        pose.rotation = editor::Euler(world_tf.rotation);
        for (std::size_t a = 0; a < 3; ++a) {
            edit.scale_signs[a] = world_tf.scale[a] < 0.0 ? -1.0 : 1.0;
            pose.scale[a] = std::clamp(std::abs(world_tf.scale[a]), 0.01, 1000.0);
        }
        if (!pose.Valid()) return std::nullopt;
        edit.original_pose = pose;
        edit.pose = pose;
        if (!have_bounds) {
            try {
                const auto local = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", comp);
                const auto lo = local.Get<Vector>("Min"), hi = local.Get<Vector>("Max");
                if (Finite(lo) && Finite(hi) && (hi[0] > lo[0] || hi[1] > lo[1] || hi[2] > lo[2])) {
                    edit.local_min = lo;
                    edit.local_max = hi;
                }
            } catch (...) {}
        }
        RefreshNativeBounds(edit, world_tf);
        return edit;
    }
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback) const { throw std::runtime_error(l10n_.Text(key, fallback)); }
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback, std::string_view detail) const {
        const std::array args{detail}; throw std::runtime_error(l10n_.Format(key, fallback, args));
    }
    std::string NameValue(std::array<std::uint32_t, 2> value) const {
        std::array<char, 1024> bytes{}; std::size_t size = bytes.size();
        if (names_.resolve_utf8(names_.user, value[0], bytes.data(), &size).code != 0 || !size || size > bytes.size())
            LocalizedStatus("error.name", "An engine object name could not be resolved");
        std::string name(bytes.data(), size - 1);
        if (value[1]) name += "_" + std::to_string(value[1] - 1);
        return name;
    }
    Address Rip(std::string_view name) const {
        const auto address = profile_.Address(name); const auto* selected = profile_.Selected(name);
        if (!address || !selected) LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        const auto& values = selected->values;
        const auto displacement = values.at("displacementOffset"), length = values.at("instructionSize");
        if (displacement > length || length - displacement < 4 || length > 16 || values.at("subtract") > 256)
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        return address + length + Read<std::int32_t>(address + displacement) - values.at("subtract");
    }
    Address Mesh(Address object) const {
        if (!object || (!IsA(object, "StaticMesh") && !IsA(object, "SkeletalMesh")))
            LocalizedStatus("error.mesh", "The engine did not accept this mesh");
        return object;
    }
    void SetBlockingProfile(Address body) {
        // Channel responses alone pass ray tests but miss the character's floor query.
        constexpr auto profile = "/Script/Engine.PrimitiveComponent:SetCollisionProfileName";
        Bind(profile,{{"InCollisionProfileName","NameProperty",sizeof(NativeName)},{"bUpdateOverlaps","BoolProperty",1}});
        if (!EnsureNameConversion()) LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        const auto block = MakeNativeName(L"BlockAll");
        if (block == NativeName{}) LocalizedStatus("error.pawn_trace","Pawn collision queries are unavailable");
        Call(profile,body,[&](Parameters& p) {
            p.Put("InCollisionProfileName",block); p.Put("bUpdateOverlaps",false);
        });
    }
    void Collision(Address actor, Address body, bool enabled) {
        Set(body, "PrimitiveComponent:SetCollisionEnabled", "NewType", std::uint8_t(enabled ? 3 : 0));
        Set(actor, "Actor:SetActorEnableCollision", "bNewActorEnableCollision", enabled);
    }
    void ApplyHidden(Address actor, Address body, bool hidden, bool desired_collision) {
        if (TryBindOptional(hidden_state_, "/Script/Engine.Actor:SetActorHiddenInGame", {{"bNewHidden", "BoolProperty", 1}})) {
            Set(actor, "Actor:SetActorHiddenInGame", "bNewHidden", hidden);
        } else if (TryBindOptional(visibility_state_, "/Script/Engine.SceneComponent:SetVisibility",
            {{"bNewVisibility", "BoolProperty", 1}, {"bPropagateToChildren", "BoolProperty", 1}})) {
            Call("/Script/Engine.SceneComponent:SetVisibility", body, [&](Parameters& p) {
                p.Put("bNewVisibility", !hidden);
                p.Put("bPropagateToChildren", true);
            });
        }
        Collision(actor, body, hidden ? false : desired_collision);
    }
    bool TryBindOptional(std::int8_t& state, const std::string& path, std::initializer_list<FieldSpec> specs) {
        if (state < 0) return false;
        try { Bind(path, specs); state = 1; return true; }
        catch (...) { state = -1; return false; }
    }
    static Vector WorldToLocal(const Transform& actual, const Vector& world) {
        const editor::Quaternion inv{-actual.rotation[0], -actual.rotation[1], -actual.rotation[2], actual.rotation[3]};
        auto local = editor::Rotated(inv, editor::geometry::Sub(world, actual.translation));
        for (std::size_t axis = 0; axis < 3; ++axis) local[axis] /= actual.scale[axis];
        return local;
    }
    std::optional<Vector> ProbeSurfaceAnchor(Address body, const LiveItem& record) {
        const auto actual = PlacedTransform(record.item, record.item.pose);
        if (TryBindOptional(closest_point_state_, "/Script/Engine.PrimitiveComponent:GetClosestPointOnCollision", {
            {"Point", "StructProperty", sizeof(Vector), "Vector"},
            {"OutPointOnBody", "StructProperty", sizeof(Vector), "Vector"},
            {"BoneName", "NameProperty", sizeof(NativeName)},
            {"ReturnValue", "FloatProperty", sizeof(float)}
        })) {
            const auto result = Call("/Script/Engine.PrimitiveComponent:GetClosestPointOnCollision", body, [&](Parameters& p) {
                p.Put("Point", record.center); p.Put("BoneName", NativeName{});
            });
            const auto distance = result.Get<float>("ReturnValue");
            const auto point = result.Get<Vector>("OutPointOnBody");
            if (std::isfinite(distance) && distance >= 0.0f && Finite(point)) {
                if (distance <= 1.0f) return std::nullopt;
                return WorldToLocal(actual, point);
            }
        }
        if (!TryBindOptional(line_trace_component_state_, "/Script/Engine.PrimitiveComponent:K2_LineTraceComponent", {
            {"TraceStart", "StructProperty", sizeof(Vector), "Vector"},
            {"TraceEnd", "StructProperty", sizeof(Vector), "Vector"},
            {"bTraceComplex", "BoolProperty", 1},
            {"bShowTrace", "BoolProperty", 1},
            {"bPersistentShowTrace", "BoolProperty", 1},
            {"HitLocation", "StructProperty", sizeof(Vector), "Vector"},
            {"HitNormal", "StructProperty", sizeof(Vector), "Vector"},
            {"BoneName", "NameProperty", sizeof(NativeName)},
            {"OutHit", "StructProperty", 264, "HitResult"},
            {"ReturnValue", "BoolProperty", 1}
        })) return std::nullopt;
        const auto local = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", body);
        const auto minimum = local.Get<Vector>("Min"), maximum = local.Get<Vector>("Max");
        Vector local_center{}, local_half{};
        for (std::size_t a = 0; a < 3; ++a) {
            local_center[a] = (minimum[a] + maximum[a]) / 2;
            local_half[a] = (maximum[a] - minimum[a]) / 2;
        }
        const auto trace_local = [&](const Vector& a, const Vector& b) -> std::optional<Vector> {
            const auto start = editor::TransformPoint(actual, a), end = editor::TransformPoint(actual, b);
            const auto res = Call("/Script/Engine.PrimitiveComponent:K2_LineTraceComponent", body, [&](Parameters& p) {
                p.Put("TraceStart", start); p.Put("TraceEnd", end);
                p.Put("bTraceComplex", true); p.Put("bShowTrace", false); p.Put("bPersistentShowTrace", false);
            });
            if (!res.Get<bool>("ReturnValue")) return std::nullopt;
            const auto hit = res.Get<Vector>("HitLocation");
            return Finite(hit) ? std::optional<Vector>{hit} : std::nullopt;
        };
        const double z_pad = std::max(10.0, local_half[2] * 0.1);
        const Vector top_c{local_center[0], local_center[1], maximum[2] + z_pad};
        const Vector bot_c{local_center[0], local_center[1], minimum[2] - z_pad};
        if (trace_local(top_c, bot_c)) return std::nullopt;
        double best_dist = std::numeric_limits<double>::max();
        std::optional<Vector> best_hit;
        const auto consider = [&](const std::optional<Vector>& hit) {
            if (!hit) return;
            const auto d = editor::geometry::Length(editor::geometry::Sub(*hit, record.center));
            if (d < best_dist) { best_dist = d; best_hit = *hit; }
        };
        constexpr std::array<double, 7> steps{0.0, -0.3, 0.3, -0.6, 0.6, -0.92, 0.92};
        for (const double u : steps) for (const double v : steps) {
            if (u == 0.0 && v == 0.0) continue;
            const double x = local_center[0] + u * local_half[0], y = local_center[1] + v * local_half[1];
            consider(trace_local({x, y, maximum[2] + z_pad}, {x, y, minimum[2] - z_pad}));
        }
        if (!best_hit) {
            constexpr std::array<std::array<double, 2>, 8> dirs{{{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}}};
            for (const auto& dir : dirs) {
                const Vector edge{
                    local_center[0] + dir[0] * std::max(10.0, local_half[0] * 1.1),
                    local_center[1] + dir[1] * std::max(10.0, local_half[1] * 1.1),
                    local_center[2]
                };
                consider(trace_local(local_center, edge));
            }
        }
        return best_hit ? std::optional<Vector>{WorldToLocal(actual, *best_hit)} : std::nullopt;
    }
    void ApplySurfaceAnchor(Address actor, Address body, LiveItem& record) {
        if (const auto found = surface_anchors_.find(record.item.asset); found != surface_anchors_.end()) {
            if (found->second) {
                record.local_anchor = *found->second;
                record.has_local_anchor = true;
                record.anchor = editor::TransformPoint(PlacedTransform(record.item, record.item.pose), record.local_anchor);
            }
            return;
        }
        std::optional<Vector> local;
        try {
            Set(body, "PrimitiveComponent:SetCollisionEnabled", "NewType", std::uint8_t{1});
            Set(actor, "Actor:SetActorEnableCollision", "bNewActorEnableCollision", true);
            local = ProbeSurfaceAnchor(body, record);
        } catch (...) { local.reset(); }
        surface_anchors_.emplace(record.item.asset, local);
        if (local) {
            record.local_anchor = *local;
            record.has_local_anchor = true;
            record.anchor = editor::TransformPoint(PlacedTransform(record.item, record.item.pose), record.local_anchor);
        }
    }
    struct FastGeoLayout {
        std::uint32_t render_components_offset{};
        std::uint32_t physics_components_offset{};
        std::uint32_t physics_state_offset{};
        std::uint32_t physics_state_created{};
        std::uint32_t subobj_offset{};
        std::uint32_t transform1_offset{};
        std::uint32_t transform2_offset{};
        std::uint32_t local_bounds_offset{};
        std::uint32_t world_bounds_offset{};
        std::uint32_t custom_primitive_data_offset{};
        std::uint32_t scene_proxy_offset{};
        std::uint32_t create_phys_vtable{};
        std::uint32_t fin_create_phys_vtable{};
        std::uint32_t destroy_phys_vtable{};
        std::uint32_t fin_destroy_phys_vtable{};
        std::uint32_t destroy_render_vtable{};
        std::uint32_t get_dyn_props_vtable{};
        std::uint32_t subobj_create_render_vtable{};
        std::uint32_t dyn_render_flags_offset{};
        std::uint32_t dyn_static_mesh_offset{};
        std::uint32_t ism_instances_offset{};
        std::uint32_t ism_custom_data_offset{};
        std::uint32_t ism_instance_stride{};
        std::uint32_t ism_precomputed_bounds_offset{};
    };
    struct FastGeoVtable {
        enum class Kind : std::uint8_t { invalid, static_mesh, ism };
        Kind kind{Kind::invalid};
        Address subobj_vtable{};
        Address get_dyn_props{};
        Address destroy_render{};
        Address create_render{};
        Address create_phys{};
        Address fin_create_phys{};
        Address destroy_phys{};
        Address fin_destroy_phys{};
        bool render_valid{};
        bool physics_valid{};
    };
    struct NativeBox { Vector min{}, max{}; std::uint8_t is_valid{}; };
    static_assert(sizeof(NativeBox) == 56 && offsetof(NativeBox, is_valid) == 48);
    void LoadFastGeoLayout() {
        fastgeo_ready_ = false;
        try {
            FastGeoLayout layout{};
            layout.render_components_offset = profile_.Value("fastgeo.container.renderComponentsOffset", 4096, 8);
            layout.physics_components_offset = profile_.Value("fastgeo.container.physicsComponentsOffset", 4096, 8);
            layout.physics_state_offset = profile_.Value("fastgeo.comp.physicsStateOffset", 4096, 4);
            layout.physics_state_created = profile_.Value("fastgeo.comp.physicsStateCreated", 255, 1);
            layout.subobj_offset = profile_.Value("fastgeo.comp.subobjOffset", 4096, 8);
            layout.transform1_offset = profile_.Value("fastgeo.comp.transform1Offset", 4096, 16);
            layout.transform2_offset = profile_.Value("fastgeo.comp.transform2Offset", 4096, 16);
            layout.local_bounds_offset = profile_.Value("fastgeo.comp.localBoundsOffset", 4096, 8);
            layout.world_bounds_offset = profile_.Value("fastgeo.comp.worldBoundsOffset", 4096, 8);
            layout.custom_primitive_data_offset = profile_.Value("fastgeo.comp.customPrimitiveDataOffset", 4096, 8);
            layout.scene_proxy_offset = profile_.Value("fastgeo.comp.sceneProxyOffset", 4096, 8);
            layout.create_phys_vtable = profile_.Value("fastgeo.comp.createPhysicsVtableOffset", 1024, 8);
            layout.fin_create_phys_vtable = profile_.Value("fastgeo.comp.finalizeCreatePhysicsVtableOffset", 1024, 8);
            layout.destroy_phys_vtable = profile_.Value("fastgeo.comp.destroyPhysicsVtableOffset", 1024, 8);
            layout.fin_destroy_phys_vtable = profile_.Value("fastgeo.comp.finalizeDestroyPhysicsVtableOffset", 1024, 8);
            layout.destroy_render_vtable = profile_.Value("fastgeo.comp.destroyRenderVtableOffset", 1024, 8);
            layout.get_dyn_props_vtable = profile_.Value("fastgeo.comp.getDynPropsVtableOffset", 1024, 8);
            layout.subobj_create_render_vtable = profile_.Value("fastgeo.subobj.createRenderVtableOffset", 1024, 8);
            layout.dyn_render_flags_offset = profile_.Value("fastgeo.dynProps.renderFlagsOffset", 4096, 4);
            layout.dyn_static_mesh_offset = profile_.Value("fastgeo.dynProps.staticMeshOffset", 4096, 8);
            layout.ism_instances_offset = profile_.Value("fastgeo.ism.instancesOffset", 4096, 8);
            layout.ism_custom_data_offset = profile_.Value("fastgeo.ism.customDataOffset", 4096, 8);
            layout.ism_instance_stride = profile_.Value("fastgeo.ism.instanceStride", 1024, 8);
            layout.ism_precomputed_bounds_offset = profile_.Value("fastgeo.ism.precomputedBoundsOffset", 4096, 8);
            if (layout.ism_instance_stride != sizeof(editor::Matrix44) ||
                layout.transform1_offset + sizeof(Transform) > layout.transform2_offset ||
                layout.local_bounds_offset + sizeof(MeshBounds) > layout.world_bounds_offset) return;
            fg_ = layout;
            fastgeo_ready_ = true;
        } catch (...) {
            fastgeo_ready_ = false;
        }
    }
    const FastGeoVtable* ValidateFastGeoVtable(Address comp) {
        if (!fastgeo_ready_ || !comp) return nullptr;
        Address vtable{}, subobj_vtable{};
        try {
            vtable = Read<Address>(comp);
            subobj_vtable = Read<Address>(comp + fg_.subobj_offset);
        } catch (...) { return nullptr; }
        if (!vtable || !subobj_vtable) return nullptr;
        if (const auto it = fastgeo_vtables_.find(vtable); it != fastgeo_vtables_.end()) {
            return (it->second.kind != FastGeoVtable::Kind::invalid && it->second.subobj_vtable == subobj_vtable)
                ? &it->second : nullptr;
        }
        FastGeoVtable info{};
        info.subobj_vtable = subobj_vtable;
        try {
            info.get_dyn_props = Read<Address>(vtable + fg_.get_dyn_props_vtable);
            if (profile_.MatchesEntry(&core_, "fastgeo.SM.GetDynProps.entry", info.get_dyn_props, false)) {
                info.kind = FastGeoVtable::Kind::static_mesh;
            } else if (profile_.MatchesEntry(&core_, "fastgeo.ISM.GetDynProps.entry", info.get_dyn_props, false)) {
                info.kind = FastGeoVtable::Kind::ism;
            }
            if (info.kind != FastGeoVtable::Kind::invalid) {
                info.destroy_render = Read<Address>(vtable + fg_.destroy_render_vtable);
                info.create_render = Read<Address>(subobj_vtable + fg_.subobj_create_render_vtable);
                info.render_valid =
                    profile_.MatchesEntry(&core_, "fastgeo.DestroyRenderState.entry", info.destroy_render, false) &&
                    profile_.MatchesEntry(&core_, "fastgeo.Subobj.CreateRenderState.entry", info.create_render, false);
                info.create_phys = Read<Address>(vtable + fg_.create_phys_vtable);
                info.fin_create_phys = Read<Address>(vtable + fg_.fin_create_phys_vtable);
                info.destroy_phys = Read<Address>(vtable + fg_.destroy_phys_vtable);
                info.fin_destroy_phys = Read<Address>(vtable + fg_.fin_destroy_phys_vtable);
                const bool is_ism = info.kind == FastGeoVtable::Kind::ism;
                info.physics_valid =
                    profile_.MatchesEntry(&core_, is_ism ? "fastgeo.ISM.CreatePhysicsState.entry" : "fastgeo.SM.CreatePhysicsState.entry", info.create_phys, false) &&
                    profile_.MatchesEntry(&core_, is_ism ? "fastgeo.ISM.FinalizeCreatePhysicsState.entry" : "fastgeo.SM.FinalizeCreatePhysicsState.entry", info.fin_create_phys, false) &&
                    profile_.MatchesEntry(&core_, is_ism ? "fastgeo.ISM.DestroyPhysicsState.entry" : "fastgeo.SM.DestroyPhysicsState.entry", info.destroy_phys, false) &&
                    profile_.MatchesEntry(&core_, "fastgeo.FinalizeDestroyPhysicsState.entry", info.fin_destroy_phys, false);
            }
        } catch (...) { info.kind = FastGeoVtable::Kind::invalid; }
        const auto [it, inserted] = fastgeo_vtables_.emplace(vtable, info);
        static_cast<void>(inserted);
        return it->second.kind != FastGeoVtable::Kind::invalid ? &it->second : nullptr;
    }
    Address FastGeoAliveComp(const NativeEdit& edit) {
        if (!fastgeo_ready_ || !edit.fastgeo_comp) return 0;
        const auto container = Resolve(edit.container);
        if (!container) return 0;
        try {
            const auto arr = Read<NativeArray>(container + fg_.render_components_offset);
            if (!arr.data || arr.count <= 0 || arr.count > 65536) return 0;
            std::vector<Address> entries(static_cast<std::size_t>(arr.count));
            if (core_.read_memory(core_.user, arr.data, {reinterpret_cast<std::uint8_t*>(entries.data()),
                    entries.size() * sizeof(Address)}).code != 0) return 0;
            const Address expected_sub = edit.fastgeo_comp + fg_.subobj_offset;
            if (std::find(entries.begin(), entries.end(), expected_sub) == entries.end()) return 0;
            const auto* vt = ValidateFastGeoVtable(edit.fastgeo_comp);
            if (!vt || !vt->render_valid) return 0;
            if (edit.kind == NativeKind::fastgeo_ism_instance) {
                if (vt->kind != FastGeoVtable::Kind::ism) return 0;
                const auto inst = Read<NativeArray>(edit.fastgeo_comp + fg_.ism_instances_offset);
                if (!inst.data || edit.instance_index < 0 || edit.instance_index >= inst.count) return 0;
            } else if (vt->kind != FastGeoVtable::Kind::static_mesh) {
                return 0;
            }
            return edit.fastgeo_comp;
        } catch (...) { return 0; }
    }
    [[noreturn]] void FastGeoCallFailed() {
        faulted_ = true;
        LocalizedStatus("error.native_write", "Could not apply native object changes");
    }
    void FastGeoRebuildRender(Address comp, const FastGeoVtable& vt, bool create) {
        if (!vt.render_valid) return;
        if (faulted_) FastGeoCallFailed();
        if (Read<Address>(comp + fg_.scene_proxy_offset) && !InvokeVoid2(vt.destroy_render, comp, 0))
            FastGeoCallFailed();
        if (create && !InvokeVoid1(vt.create_render, comp + fg_.subobj_offset))
            FastGeoCallFailed();
    }
    void FastGeoDestroyPhysics(Address comp, const FastGeoVtable& vt) {
        if (!vt.physics_valid) return;
        if (faulted_) FastGeoCallFailed();
        if (Read<std::uint32_t>(comp + fg_.physics_state_offset) == fg_.physics_state_created &&
            (!InvokeVoid1(vt.destroy_phys, comp) || !InvokeVoid1(vt.fin_destroy_phys, comp)))
            FastGeoCallFailed();
    }
    void FastGeoCreatePhysics(Address comp, const FastGeoVtable& vt) {
        if (!vt.physics_valid) return;
        if (faulted_) FastGeoCallFailed();
        if (Read<std::uint32_t>(comp + fg_.physics_state_offset) == 0 &&
            (!InvokeVoid1(vt.create_phys, comp) || !InvokeVoid1(vt.fin_create_phys, comp)))
            FastGeoCallFailed();
    }
    struct FastGeoField {
        Address address;
        const void* value;
        std::size_t size;
    };
    void WriteFastGeoFields(std::initializer_list<FastGeoField> fields) {
        if (faulted_) FastGeoCallFailed();
        // A transform and its bounds must be published together. Snapshot all
        // fields before touching the first one, including the packed box flag.
        std::array<std::uint8_t, sizeof(editor::Matrix44) + 2 * sizeof(MeshBounds) + sizeof(NativeBox)> previous;
        static_assert(2 * sizeof(Transform) + sizeof(MeshBounds) <= sizeof(previous));
        static_assert(MaxCustomDataFloats * sizeof(float) <= sizeof(previous));
        std::size_t offset{};
        for (const auto& field : fields) {
            if (field.size > previous.size() - offset ||
                core_.read_memory(core_.user, field.address, {previous.data() + offset, field.size}).code != 0)
                LocalizedStatus("error.memory", "Engine object memory is unavailable");
            offset += field.size;
        }
        offset = 0;
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            offset += it->size;
            if (WriteNativeBytes(it->address, it->value, it->size)) continue;
            // A failed copy may already have written part of its destination.
            for (auto undo = it + 1; undo != fields.begin();) {
                --undo;
                offset -= undo->size;
                if (!WriteNativeBytes(undo->address, previous.data() + offset, undo->size)) {
                    std::array<std::uint8_t, sizeof(previous)> actual;
                    if (core_.read_memory(core_.user, undo->address, {actual.data(), undo->size}).code != 0 ||
                        std::memcmp(actual.data(), previous.data() + offset, undo->size) != 0)
                        faulted_ = true;
                }
            }
            LocalizedStatus("error.native_write", "Could not apply native object changes");
        }
    }
    void WriteFastGeoInstance(Address comp, const NativeEdit& edit, const editor::Matrix44& matrix) {
        const auto inst = Read<NativeArray>(comp + fg_.ism_instances_offset);
        if (!inst.data || inst.count > 8192 || edit.instance_index < 0 || edit.instance_index >= inst.count)
            LocalizedStatus("error.stale", "This placed object no longer exists");
        std::vector<editor::Matrix44> mats(static_cast<std::size_t>(inst.count));
        if (core_.read_memory(core_.user, inst.data, {reinterpret_cast<std::uint8_t*>(mats.data()),
                mats.size() * sizeof(editor::Matrix44)}).code != 0)
            LocalizedStatus("error.memory", "Engine object memory is unavailable");
        mats[edit.instance_index] = matrix;
        const auto& comp_tf = edit.fastgeo_comp_tf;
        const auto& lmin = edit.local_min;
        const auto& lmax = edit.local_max;
        const auto m_parent = editor::TransformToMatrix(comp_tf);
        bool any_visible{};
        Vector loc_lo{1e30, 1e30, 1e30}, loc_hi{-1e30, -1e30, -1e30};
        Vector wld_lo{1e30, 1e30, 1e30}, wld_hi{-1e30, -1e30, -1e30};
        for (const auto& m_local : mats) {
            const auto ltf = editor::MatrixToTransform(m_local);
            if (std::abs(ltf.scale[0]) < 1e-3 && std::abs(ltf.scale[1]) < 1e-3 && std::abs(ltf.scale[2]) < 1e-3) continue;
            const auto m_world = editor::MultiplyMatrix(m_local, m_parent);
            for (std::size_t c = 0; c < 8; ++c) {
                const double lx = (c & 1) ? lmax[0] : lmin[0];
                const double ly = (c & 2) ? lmax[1] : lmin[1];
                const double lz = (c & 4) ? lmax[2] : lmin[2];
                const Vector cl{
                    lx * m_local[0] + ly * m_local[4] + lz * m_local[8] + m_local[12],
                    lx * m_local[1] + ly * m_local[5] + lz * m_local[9] + m_local[13],
                    lx * m_local[2] + ly * m_local[6] + lz * m_local[10] + m_local[14]
                };
                const Vector wl{
                    lx * m_world[0] + ly * m_world[4] + lz * m_world[8] + m_world[12],
                    lx * m_world[1] + ly * m_world[5] + lz * m_world[9] + m_world[13],
                    lx * m_world[2] + ly * m_world[6] + lz * m_world[10] + m_world[14]
                };
                if (!Finite(cl) || !Finite(wl)) continue;
                for (std::size_t a = 0; a < 3; ++a) {
                    loc_lo[a] = std::min(loc_lo[a], cl[a]);
                    loc_hi[a] = std::max(loc_hi[a], cl[a]);
                    wld_lo[a] = std::min(wld_lo[a], wl[a]);
                    wld_hi[a] = std::max(wld_hi[a], wl[a]);
                }
                any_visible = true;
            }
        }
        if (!any_visible) {
            loc_lo = {-1.0, -1.0, -1.0}; loc_hi = {1.0, 1.0, 1.0};
            wld_lo = editor::geometry::Sub(comp_tf.translation, {1.0, 1.0, 1.0});
            wld_hi = editor::geometry::Add(comp_tf.translation, {1.0, 1.0, 1.0});
        }
        const auto make_bounds = [](const Vector& lo, const Vector& hi) {
            MeshBounds b{};
            for (std::size_t a = 0; a < 3; ++a) {
                b.origin[a] = (lo[a] + hi[a]) * 0.5;
                b.extent[a] = (hi[a] - lo[a]) * 0.5;
            }
            b.radius = editor::geometry::Length(b.extent);
            return b;
        };
        const auto lb = make_bounds(loc_lo, loc_hi);
        const auto wb = make_bounds(wld_lo, wld_hi);
        const NativeBox precomp{wld_lo, wld_hi, 1};
        const auto instance = inst.data + static_cast<std::size_t>(edit.instance_index) * fg_.ism_instance_stride;
        WriteFastGeoFields({
            {instance, &matrix, sizeof(matrix)},
            {comp + fg_.local_bounds_offset, &lb, sizeof(lb)},
            {comp + fg_.world_bounds_offset, &wb, sizeof(wb)},
            {comp + fg_.ism_precomputed_bounds_offset, &precomp, offsetof(NativeBox, is_valid) + sizeof(precomp.is_valid)}
        });
    }
    struct FastGeoPickItem {
        NativeEdit edit;
        double enter{}, exit{}, radius{};
        bool phys_matched{};
    };
    std::vector<FastGeoPickItem> PickFastGeoAtRay(const Vector& start, const Vector& direction, double max_dist, double phys_hit_dist) {
        if (!fastgeo_ready_ || !level_world_.size) return {};
        const auto fg_class = Find("/Script/FastGeoStreaming.FastGeoContainer");
        if (!fg_class) return {};
        const auto current_world = World();
        if (!current_world) return {};
        const auto total = Member<std::int32_t>(registry_, "objects.countOffset");
        const auto chunks_count = Member<std::int32_t>(registry_, "objects.numChunksOffset");
        const auto chunks_ptr = Member<Address>(registry_, "objects.itemsOffset");
        if (total <= 0 || chunks_count <= 0 || !chunks_ptr) return {};
        std::vector<Address> containers(4096);
        std::size_t found_count{};
        if (!CollectObjectsByClassRaw(chunks_ptr, static_cast<std::uint32_t>(total),
                static_cast<std::uint32_t>(chunks_count), Offset("objects.chunkSize"),
                Offset("objects.itemStride"), Offset("objects.objectOffset"), Offset("object.class"),
                fg_class, containers.data(), containers.size(), &found_count)) return {};
        containers.resize(found_count);
        struct FgHit {
            Address container{};
            Address comp{};
            Address mesh{};
            std::int32_t instance_index{-1};
            bool is_ism{};
            bool has_collider{};
            Transform comp_tf{};
            Transform world_tf{};
            editor::Matrix44 local_matrix{};
            Vector lmin{}, lmax{};
            double enter{}, exit{}, radius{};
        };
        std::vector<FgHit> hits;
        std::unordered_map<Address, std::pair<Vector, Vector>> mesh_bounds_cache;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
        for (std::size_t ci = 0; ci < containers.size(); ++ci) {
            if ((ci & 31) == 0 && ci > 0 && std::chrono::steady_clock::now() >= deadline) break;
            const auto container = containers[ci];
            Address outer{};
            try { outer = Member<Address>(container, "object.outer"); } catch (...) { continue; }
            if (!outer || (outer != level_ && !IsA(outer, "Level"))) continue;
            try { if (Read<Address>(outer + level_world_.offset) != current_world) continue; } catch (...) { continue; }
            NativeArray render_arr{};
            try { render_arr = Read<NativeArray>(container + fg_.render_components_offset); } catch (...) { continue; }
            if (!render_arr.data || render_arr.count <= 0 || render_arr.count > 65536) continue;
            std::vector<Address> subobjs(static_cast<std::size_t>(render_arr.count));
            if (core_.read_memory(core_.user, render_arr.data, {reinterpret_cast<std::uint8_t*>(subobjs.data()),
                    subobjs.size() * sizeof(Address)}).code != 0) continue;
            std::vector<Address> phys_comps;
            try {
                const auto phys_arr = Read<NativeArray>(container + fg_.physics_components_offset);
                if (phys_arr.data && phys_arr.count > 0 && phys_arr.count <= 65536) {
                    phys_comps.resize(static_cast<std::size_t>(phys_arr.count));
                    if (core_.read_memory(core_.user, phys_arr.data, {reinterpret_cast<std::uint8_t*>(phys_comps.data()),
                            phys_comps.size() * sizeof(Address)}).code == 0) {
                        std::sort(phys_comps.begin(), phys_comps.end());
                    } else {
                        phys_comps.clear();
                    }
                }
            } catch (...) { phys_comps.clear(); }
            for (const auto subobj : subobjs) {
                if (subobj <= fg_.subobj_offset) continue;
                const Address comp = subobj - fg_.subobj_offset;
                try {
                    if (Read<Address>(comp + fg_.scene_proxy_offset) == 0) continue;
                    const auto wb = Read<MeshBounds>(comp + fg_.world_bounds_offset);
                    if (!Finite(wb.origin) || !Finite(wb.extent)) continue;
                    const Vector aabb_lo = editor::geometry::Sub(wb.origin, wb.extent);
                    const Vector aabb_hi = editor::geometry::Add(wb.origin, wb.extent);
                    double aabb_en{}, aabb_ex{};
                    if (!RayIntersectsAABB(start, direction, aabb_lo, aabb_hi, max_dist, aabb_en, aabb_ex)) continue;
                    const auto* vt = ValidateFastGeoVtable(comp);
                    if (!vt || !vt->render_valid) continue;
                    Address dyn_props{};
                    if (!InvokeAccessor(vt->get_dyn_props, comp, &dyn_props) || !dyn_props) continue;
                    const auto render_flags = Read<std::uint32_t>(dyn_props + fg_.dyn_render_flags_offset);
                    if ((render_flags & 1u) == 0u) continue;
                    const auto mesh = Read<Address>(dyn_props + fg_.dyn_static_mesh_offset);
                    if (!mesh || !IsA(mesh, "StaticMesh")) continue;
                    const auto mesh_path = Path(mesh);
                    if (IsIgnoredNativeMesh(mesh_path)) continue;
                    const auto pstate = Read<std::uint32_t>(comp + fg_.physics_state_offset);
                    const bool has_collider = pstate != 0 && std::binary_search(phys_comps.begin(), phys_comps.end(), comp);
                    Vector lmin{-50.0, -50.0, -50.0}, lmax{50.0, 50.0, 50.0};
                    if (const auto mit = mesh_bounds_cache.find(mesh); mit != mesh_bounds_cache.end()) {
                        lmin = mit->second.first; lmax = mit->second.second;
                    } else {
                        bool got{};
                        if (static_mesh_bounds_state_ > 0) {
                            try {
                                const auto mb = Call("/Script/Engine.StaticMesh:GetBounds", mesh).Get<MeshBounds>("ReturnValue");
                                if (Finite(mb.origin) && Finite(mb.extent) && (mb.extent[0] > 0.0 || mb.extent[1] > 0.0 || mb.extent[2] > 0.0)) {
                                    lmin = editor::geometry::Sub(mb.origin, mb.extent);
                                    lmax = editor::geometry::Add(mb.origin, mb.extent);
                                    got = true;
                                }
                            } catch (...) {}
                        }
                        if (!got && vt->kind == FastGeoVtable::Kind::static_mesh) {
                            const auto lb = Read<MeshBounds>(comp + fg_.local_bounds_offset);
                            if (Finite(lb.origin) && Finite(lb.extent) && (lb.extent[0] > 0.0 || lb.extent[1] > 0.0 || lb.extent[2] > 0.0)) {
                                lmin = editor::geometry::Sub(lb.origin, lb.extent);
                                lmax = editor::geometry::Add(lb.origin, lb.extent);
                            }
                        }
                        mesh_bounds_cache.emplace(mesh, std::pair{lmin, lmax});
                    }
                    const double local_radius = 0.5 * editor::geometry::Length(editor::geometry::Sub(lmax, lmin));
                    const auto comp_tf = Read<Transform>(comp + fg_.transform2_offset);
                    const auto is_flat_overlay_strip = [&](const Transform& tf) {
                        if (has_collider) return false;
                        Vector lo{1e30, 1e30, 1e30}, hi{-1e30, -1e30, -1e30};
                        for (std::size_t c = 0; c < 8; ++c) {
                            const Vector pt = editor::TransformPoint(tf, {
                                (c & 1) ? lmax[0] : lmin[0],
                                (c & 2) ? lmax[1] : lmin[1],
                                (c & 4) ? lmax[2] : lmin[2]
                            });
                            for (std::size_t a = 0; a < 3; ++a) { lo[a] = std::min(lo[a], pt[a]); hi[a] = std::max(hi[a], pt[a]); }
                        }
                        const double span_xy = std::max(hi[0] - lo[0], hi[1] - lo[1]);
                        const double height_z = hi[2] - lo[2];
                        return span_xy >= 350.0 && height_z <= 75.0 && span_xy >= height_z * 6.0;
                    };
                    if (vt->kind == FastGeoVtable::Kind::static_mesh) {
                        if (is_flat_overlay_strip(comp_tf)) continue;
                        const double max_s = std::max({std::abs(comp_tf.scale[0]), std::abs(comp_tf.scale[1]), std::abs(comp_tf.scale[2])});
                        const double world_radius = local_radius * max_s;
                        double t_en{}, t_ex{};
                        if (RayIntersectsOBB(start, direction, comp_tf, lmin, lmax, max_dist, t_en, t_ex) && t_en > 1.0) {
                            hits.push_back({container, comp, mesh, -1, false, has_collider, comp_tf, comp_tf, {}, lmin, lmax, t_en, t_ex, world_radius});
                        }
                    } else {
                        const auto inst = Read<NativeArray>(comp + fg_.ism_instances_offset);
                        if (!inst.data || inst.count <= 0 || inst.count > 8192) continue;
                        std::vector<editor::Matrix44> mats(static_cast<std::size_t>(inst.count));
                        if (core_.read_memory(core_.user, inst.data, {reinterpret_cast<std::uint8_t*>(mats.data()),
                                mats.size() * sizeof(editor::Matrix44)}).code != 0) continue;
                        const auto m_parent = editor::TransformToMatrix(comp_tf);
                        for (std::int32_t idx = 0; idx < inst.count; ++idx) {
                            const auto& m_local = mats[static_cast<std::size_t>(idx)];
                            const auto m_world = editor::MultiplyMatrix(m_local, m_parent);
                            const auto itf = editor::MatrixToTransform(m_world);
                            if (std::abs(itf.scale[0]) < 1e-3 && std::abs(itf.scale[1]) < 1e-3 && std::abs(itf.scale[2]) < 1e-3) continue;
                            if (is_flat_overlay_strip(itf)) continue;
                            const double max_s = std::max({std::abs(itf.scale[0]), std::abs(itf.scale[1]), std::abs(itf.scale[2])});
                            const double world_radius = local_radius * max_s;
                            double t_en{}, t_ex{};
                            if (RayIntersectsOBB(start, direction, itf, lmin, lmax, max_dist, t_en, t_ex) && t_en > 1.0) {
                                hits.push_back({container, comp, mesh, idx, true, has_collider, comp_tf, itf, m_local, lmin, lmax, t_en, t_ex, world_radius});
                            }
                        }
                    }
                } catch (...) { continue; }
            }
        }
        if (hits.empty()) return {};
        // Mark colliding FastGeo hits that contain the physics raycast hit distance; keep all overlapping hits for click-cycling.
        const auto is_phys_match = [&](const FgHit& h) {
            return phys_hit_dist > 1.0 && h.has_collider &&
                h.enter <= phys_hit_dist + 30.0 && h.exit >= phys_hit_dist - 30.0;
        };
        std::sort(hits.begin(), hits.end(), [&](const FgHit& a, const FgHit& b) {
            const bool pa = is_phys_match(a), pb = is_phys_match(b);
            if (pa != pb) return pa;
            if (std::abs(a.enter - b.enter) > 10.0) return a.enter < b.enter;
            if (std::abs(a.radius - b.radius) > 1.0) return a.radius < b.radius;
            if (a.comp != b.comp) return a.comp < b.comp;
            return a.instance_index < b.instance_index;
        });
        std::vector<FastGeoPickItem> out;
        constexpr std::size_t max_fg_candidates = 10;
        for (const auto& chosen : hits) {
            if (out.size() >= max_fg_candidates) break;
            NativeEdit edit;
            edit.kind = chosen.is_ism ? NativeKind::fastgeo_ism_instance : NativeKind::fastgeo_static_mesh;
            edit.container = Pin(chosen.container);
            if (!edit.container.id) continue;
            edit.fastgeo_comp = chosen.comp;
            edit.instance_index = chosen.instance_index;
            edit.fastgeo_comp_tf = chosen.comp_tf;
            edit.original_instance_matrix = chosen.local_matrix;
            edit.actor_name = Name(chosen.container);
            edit.fastgeo_has_physics = chosen.has_collider;
            const auto mesh_path = Path(chosen.mesh);
            if (AssetPath(mesh_path)) edit.asset = mesh_path;
            CaptureFastGeoStyle(edit);
            Pose pose;
            pose.position = chosen.world_tf.translation;
            pose.rotation = editor::Euler(chosen.world_tf.rotation);
            for (std::size_t a = 0; a < 3; ++a) {
                edit.scale_signs[a] = chosen.world_tf.scale[a] < 0.0 ? -1.0 : 1.0;
                pose.scale[a] = std::clamp(std::abs(chosen.world_tf.scale[a]), 0.01, 1000.0);
            }
            if (!pose.Valid()) continue;
            edit.original_pose = pose;
            edit.pose = pose;
            edit.local_min = chosen.lmin;
            edit.local_max = chosen.lmax;
            RefreshNativeBounds(edit, chosen.world_tf);
            const bool pm = is_phys_match(chosen);
            const double eff_enter = pm ? std::max(1.0, std::max(chosen.enter, phys_hit_dist - 10.0)) : chosen.enter;
            out.push_back({std::move(edit), eff_enter, chosen.exit, chosen.radius, pm});
        }
        return out;
    }
    void MoveFastGeoNative(NativeEdit& edit, const Pose& pose, bool rebuild_physics) {
        const auto comp = FastGeoAliveComp(edit);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto* vt = ValidateFastGeoVtable(comp);
        if (!vt || !vt->render_valid) LocalizedStatus("error.native_write", "Could not apply native object changes");
        const auto tf = NativeWorldTransform(edit, pose);
        if (edit.kind == NativeKind::fastgeo_static_mesh) {
            NativeEdit updated;
            updated.local_min = edit.local_min;
            updated.local_max = edit.local_max;
            RefreshNativeBounds(updated, tf);
            const MeshBounds wb{updated.center, updated.extent, editor::geometry::Length(updated.extent)};
            WriteFastGeoFields({
                {comp + fg_.transform1_offset, &tf, sizeof(tf)},
                {comp + fg_.transform2_offset, &tf, sizeof(tf)},
                {comp + fg_.world_bounds_offset, &wb, sizeof(wb)}
            });
            FastGeoRebuildRender(comp, *vt, !edit.hidden);
            if (rebuild_physics && edit.fastgeo_has_physics) {
                FastGeoDestroyPhysics(comp, *vt);
                if (!edit.hidden) FastGeoCreatePhysics(comp, *vt);
            }
            edit.pose = pose;
            edit.center = updated.center;
            edit.extent = updated.extent;
            edit.anchor = updated.anchor;
            edit.corners = updated.corners;
        } else {
            const auto inv_parent = editor::InvertAffineMatrix(editor::TransformToMatrix(edit.fastgeo_comp_tf));
            if (!inv_parent) LocalizedStatus("error.native_write", "Could not apply native object changes");
            const auto m_local = editor::MultiplyMatrix(editor::TransformToMatrix(tf), *inv_parent);
            WriteFastGeoInstance(comp, edit, m_local);
            FastGeoRebuildRender(comp, *vt, true);
            if (rebuild_physics && edit.fastgeo_has_physics) {
                FastGeoDestroyPhysics(comp, *vt);
                FastGeoCreatePhysics(comp, *vt);
            }
            edit.pose = pose;
            RefreshNativeBounds(edit, tf);
        }
    }
    void SetFastGeoHidden(NativeEdit& edit, bool hidden) {
        const auto comp = FastGeoAliveComp(edit);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto* vt = ValidateFastGeoVtable(comp);
        if (!vt || !vt->render_valid) LocalizedStatus("error.native_write", "Could not apply native object changes");
        if (edit.kind == NativeKind::fastgeo_static_mesh) {
            if (hidden) {
                FastGeoRebuildRender(comp, *vt, false);
                if (edit.fastgeo_has_physics) FastGeoDestroyPhysics(comp, *vt);
            } else {
                FastGeoRebuildRender(comp, *vt, true);
                if (edit.fastgeo_has_physics) FastGeoCreatePhysics(comp, *vt);
            }
            edit.hidden = hidden;
        } else {
            const auto inv_parent = editor::InvertAffineMatrix(editor::TransformToMatrix(edit.fastgeo_comp_tf));
            if (!inv_parent) LocalizedStatus("error.native_write", "Could not apply native object changes");
            editor::Matrix44 m_local{};
            if (hidden) {
                Pose parked = edit.pose;
                parked.position[2] -= 50000.0;
                parked.scale = {0.0001, 0.0001, 0.0001};
                m_local = editor::MultiplyMatrix(editor::TransformToMatrix(NativeTransform(parked)), *inv_parent);
            } else {
                m_local = editor::MultiplyMatrix(editor::TransformToMatrix(NativeWorldTransform(edit, edit.pose)), *inv_parent);
            }
            WriteFastGeoInstance(comp, edit, m_local);
            FastGeoRebuildRender(comp, *vt, true);
            if (edit.fastgeo_has_physics) {
                FastGeoDestroyPhysics(comp, *vt);
                FastGeoCreatePhysics(comp, *vt);
            }
            edit.hidden = hidden;
        }
    }
    void RestoreFastGeoNative(NativeEdit& edit) {
        if (edit.custom_data != edit.original_custom_data && !SetNativeCustomData(edit, edit.original_custom_data))
            LocalizedStatus("error.native_write", "Could not apply native object changes");
        if (edit.kind == NativeKind::fastgeo_static_mesh) {
            MoveFastGeoNative(edit, edit.original_pose, true);
            if (edit.hidden) SetFastGeoHidden(edit, false);
            return;
        }
        const auto comp = FastGeoAliveComp(edit);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto* vt = ValidateFastGeoVtable(comp);
        if (!vt || !vt->render_valid) LocalizedStatus("error.native_write", "Could not apply native object changes");
        WriteFastGeoInstance(comp, edit, edit.original_instance_matrix);
        FastGeoRebuildRender(comp, *vt, true);
        if (edit.fastgeo_has_physics) {
            FastGeoDestroyPhysics(comp, *vt);
            FastGeoCreatePhysics(comp, *vt);
        }
        edit.hidden = false;
        edit.pose = edit.original_pose;
        RefreshNativeBounds(edit, NativeWorldTransform(edit, edit.original_pose));
    }
    // Only the Profile layout is immutable. ObjectAt still reads the live registry
    // and Resolve checks the generation, serial and index for every use.
    struct ObjectLayout {
        std::uint32_t count, num_chunks, items, chunk_size, item_stride, object, serial, internal_index;
    } object_layout_{};
    void LoadObjectLayout() {
        const ObjectLayout layout{
            Offset("objects.countOffset"), Offset("objects.numChunksOffset"), Offset("objects.itemsOffset"),
            Offset("objects.chunkSize"), Offset("objects.itemStride"), Offset("objects.objectOffset"),
            Offset("objects.serialOffset"), Offset("object.internalIndex")};
        if (layout.item_stride < sizeof(Address) || !layout.chunk_size ||
            layout.object + sizeof(Address) > layout.item_stride ||
            layout.serial + sizeof(std::uint32_t) > layout.item_stride)
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        object_layout_ = layout;
    }
    struct TransparentStringHash {
        using is_transparent = void;
        std::size_t operator()(std::string_view sv) const noexcept { return std::hash<std::string_view>{}(sv); }
    };
    struct TransparentStringEqual {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
    };
    struct ClassNameHash {
        using is_transparent = void;
        std::size_t operator()(const std::pair<Address, std::string_view>& p) const noexcept {
            return std::hash<Address>{}(p.first) ^ (std::hash<std::string_view>{}(p.second) * 0x9e3779b97f4a7c15ull);
        }
        std::size_t operator()(const std::pair<Address, std::string>& p) const noexcept {
            return (*this)(std::pair<Address, std::string_view>{p.first, p.second});
        }
    };
    struct ClassNameEqual {
        using is_transparent = void;
        template<class A, class B>
        bool operator()(const A& a, const B& b) const noexcept {
            return a.first == b.first && std::string_view(a.second) == std::string_view(b.second);
        }
    };
    void EnsureGenCache() const {
        const auto gen = objects_.generation(objects_.user);
        if (cache_generation_ == gen) return;
        cache_generation_ = gen;
        isa_cache_.clear();
        object_field_cache_.clear();
        mesh_handle_cache_.clear();
        mesh_bounds_cache_.clear();
        hit_result_fields_cached_ = false;
    }
    Address CachedRequire(Handle& slot, std::string_view path) {
        if (const auto resolved = Resolve(slot)) return resolved;
        slot = FindHandle(path);
        const auto resolved = Resolve(slot);
        if (!resolved) LocalizedStatus("error.missing", "Engine object not found: {0}", path);
        return resolved;
    }
    struct PuddleParameter { Handle collection{}; NativeName name{}; float saved{}; };
    std::array<PuddleParameter,2> puddles_{};
    Handle material_library_{};
    static constexpr auto GetCoverage = "/Script/Engine.KismetMaterialLibrary:GetScalarParameterValue";
    static constexpr auto SetCoverage = "/Script/Engine.KismetMaterialLibrary:SetScalarParameterValue";
    [[noreturn]] void PuddlesUnavailable() const {
        LocalizedStatus("error.puddles","Puddle parameters are unavailable in this world");
    }
    PuddleParameter PuddleParameterFor(Address collection) const {
        if (!collection || !IsA(collection,"MaterialParameterCollection")) PuddlesUnavailable();
        // The scalar getter also returns zero for missing names. Verify the actual
        // collection entry before treating a zero as successful suppression.
        const auto arr = Property(Class(collection),{"ScalarParameters","ArrayProperty",sizeof(NativeArray)});
        const auto inner = Member<Address>(arr.definition,"property.arrayInner");
        if (!inner || NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name")) != "StructProperty") PuddlesUnavailable();
        const auto type = Member<Address>(inner,"property.struct");
        const auto step = Member<std::int32_t>(inner,"property.size");
        if (!type || Name(type) != "CollectionScalarParameter" || step <= 0 || Member<std::int32_t>(type,"struct.size") != step) PuddlesUnavailable();
        const auto key = Property(type,{"ParameterName","NameProperty",sizeof(NativeName)});
        const auto list = Read<NativeArray>(collection+arr.offset);
        if (!list.data || list.count < 1 || list.count > 1024 || list.count > list.capacity ||
            key.offset+key.size > static_cast<std::size_t>(step)) PuddlesUnavailable();
        for (int i=0;i<list.count;++i) {
            const auto name = Read<NativeName>(list.data+step*i+key.offset);
            if (NameValue(name) == "DLWE_Puddle Coverage") return {Pin(collection),name};
        }
        PuddlesUnavailable();
    }
    void BindPuddles() {
        constexpr auto get = "/Script/Engine.GameplayStatics:GetActorOfClass";
        Bind(get,{{"WorldContextObject","ObjectProperty",sizeof(Address)},{"ActorClass","ClassProperty",sizeof(Address)},
            {"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto cls = Require("/Script/HTGame.UltraDynamicWeatherBase");
        const auto weather = Call(get,CachedRequire(gameplay_statics_,"/Script/Engine.Default__GameplayStatics"),
            [&](Parameters& p) { p.Put("WorldContextObject",World()); p.Put("ActorClass",cls); }).Get<Address>("ReturnValue");
        if (!weather || !IsA(weather,"UltraDynamicWeatherBase")) PuddlesUnavailable();
        Bind(GetCoverage,{{"WorldContextObject","ObjectProperty",sizeof(Address)},{"Collection","ObjectProperty",sizeof(Address)},
            {"ParameterName","NameProperty",sizeof(NativeName)},{"ReturnValue","FloatProperty",sizeof(float)}});
        Bind(SetCoverage,{{"WorldContextObject","ObjectProperty",sizeof(Address)},{"Collection","ObjectProperty",sizeof(Address)},
            {"ParameterName","NameProperty",sizeof(NativeName)},{"ParameterValue","FloatProperty",sizeof(float)}});
        puddles_ = {PuddleParameterFor(ObjectField(weather,"MPC_UltraDynamicWeatherParameters")),
                    PuddleParameterFor(ObjectField(weather,"MPC_XL"))};
    }
    float PuddleCoverage(const PuddleParameter& param,std::optional<float> value = {}) {
        const auto collection = Resolve(param.collection);
        if (!collection) PuddlesUnavailable();
        const auto library = CachedRequire(material_library_,"/Script/Engine.Default__KismetMaterialLibrary");
        const auto result = Call(value ? SetCoverage : GetCoverage,library,[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Collection",collection); p.Put("ParameterName",param.name);
            if (value) p.Put("ParameterValue",*value);
        });
        return value ? *value : result.Get<float>("ReturnValue");
    }
    Handle kismet_system_library_{};
    Handle gameplay_statics_{}, static_mesh_actor_class_{}, skeletal_mesh_actor_class_{}, hit_result_struct_{};
    mutable bool hit_result_fields_cached_{};
    mutable Field hit_impact_point_{}, hit_impact_normal_{};
    std::uint64_t preflight_generation_{};
    mutable std::uint64_t cache_generation_{};
    mutable std::unordered_map<std::pair<Address, std::string>, bool, ClassNameHash, ClassNameEqual> isa_cache_;
    mutable std::unordered_map<std::pair<Address, std::string>, std::size_t, ClassNameHash, ClassNameEqual> object_field_cache_;
    mutable std::unordered_map<std::string, Handle, TransparentStringHash, TransparentStringEqual> mesh_handle_cache_;
    mutable std::unordered_map<std::string, std::pair<Vector, Vector>, TransparentStringHash, TransparentStringEqual> mesh_bounds_cache_;
    Address KismetSystemLibrary() {
        return CachedRequire(kismet_system_library_, "/Script/Engine.Default__KismetSystemLibrary");
    }
    const AnomalyCoreServiceV1& core_;
    const AnomalyUe5ObjectsServiceV1& objects_;
    const AnomalyUe5NamesServiceV1& names_;
    const AnomalyUe5FrameworkServiceV1& framework_;
    const anomaly::sdk::Localizer& l10n_;
    const CatalogNames& catalog_names_;
    anomaly::sdk::ProfileSnapshot profile_;
    FastGeoLayout fg_{};
    bool fastgeo_ready_{};
    std::unordered_map<Address, FastGeoVtable> fastgeo_vtables_;
    float lease_seconds_{LeaseSeconds};
    Address registry_{}, entry_{}, level_{};
    Field level_world_{};
    Handle active_world_{},active_controller_{};
    bool faulted_{};
    std::int8_t closest_point_state_{}, line_trace_component_state_{}, hidden_state_{}, visibility_state_{};
    std::int8_t view_target_set_state_{}, view_target_get_state_{}, view_target_get_pc_state_{}, set_bool_prop_state_{};
    std::int8_t break_hit_state_{}, comp_get_tf_state_{}, comp_set_tf_state_{}, get_col_state_{}, get_owner_state_{}, ism_get_tf_state_{}, ism_upd_tf_state_{};
    std::int8_t trace_objects_state_{}, get_comp_by_class_state_{}, static_mesh_bounds_state_{}, is_visible_state_{}, actor_owner_state_{}, trace_profile_state_{}, str_to_name_state_{};
    std::int8_t get_all_actors_state_{}, get_comps_by_class_state_{}, ism_count_state_{}, ism_overlap_sphere_state_{};
    std::int8_t cpd_set_state_{}, ism_set_cd_state_{}, is_valid_state_{};
    bool native_fields_cached_{}, has_actor_hidden_{}, has_actor_root_{}, has_comp_hidden_{}, has_smc_mesh_{};
    Field actor_hidden_field_{}, actor_root_field_{}, comp_hidden_field_{}, smc_mesh_field_{};
    std::unordered_map<std::string, std::optional<Vector>> surface_anchors_;
    std::unordered_map<std::string, Function, TransparentStringHash, TransparentStringEqual> functions_;
};
}
