#pragma once
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace object_inspector {
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;
using Vector = std::array<double, 3>;
using Quaternion = std::array<double, 4>;
struct Transform {
    Quaternion rotation{0, 0, 0, 1};
    Vector translation{};
    Vector scale{1, 1, 1};
};
static_assert(sizeof(Transform) == 80);
inline Vector Sub(const Vector& a, const Vector& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline double Dot(const Vector& a, const Vector& b) noexcept { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline Vector Rotated(const Quaternion& q, const Vector& v) noexcept {
    const Vector u{q[0], q[1], q[2]};
    const Vector cx{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
    const Vector c2{u[1] * cx[2] - u[2] * cx[1], u[2] * cx[0] - u[0] * cx[2], u[0] * cx[1] - u[1] * cx[0]};
    return {v[0] + 2.0 * (q[3] * cx[0] + c2[0]), v[1] + 2.0 * (q[3] * cx[1] + c2[1]), v[2] + 2.0 * (q[3] * cx[2] + c2[2])};
}
inline Vector TransformPoint(const Transform& t, Vector v) noexcept {
    for (std::size_t i = 0; i < 3; ++i) v[i] *= t.scale[i];
    const auto r = Rotated(t.rotation, v);
    return {t.translation[0] + r[0], t.translation[1] + r[1], t.translation[2] + r[2]};
}
inline bool RayIntersectsAABB(const Vector& ro, const Vector& rd, const Vector& lo, const Vector& hi,
                              double max_t, double& out_enter, double& out_exit) noexcept {
    double tmin = 0.0, tmax = max_t;
    for (std::size_t a = 0; a < 3; ++a) {
        if (std::abs(rd[a]) < 1e-9) {
            if (ro[a] < lo[a] || ro[a] > hi[a]) return false;
        } else {
            double t1 = (lo[a] - ro[a]) / rd[a];
            double t2 = (hi[a] - ro[a]) / rd[a];
            if (t1 > t2) std::swap(t1, t2);
            tmin = std::max(tmin, t1);
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    out_enter = tmin;
    out_exit = tmax;
    return tmax >= 0.0 && tmin <= max_t;
}
inline bool RayIntersectsOBB(const Vector& ro, const Vector& rd, const Transform& tf,
                             const Vector& lmin, const Vector& lmax, double max_t,
                             double& out_enter, double& out_exit) noexcept {
    if (std::abs(tf.scale[0]) < 1e-6 || std::abs(tf.scale[1]) < 1e-6 || std::abs(tf.scale[2]) < 1e-6) return false;
    const Quaternion inv{-tf.rotation[0], -tf.rotation[1], -tf.rotation[2], tf.rotation[3]};
    auto lo_r = Rotated(inv, Sub(ro, tf.translation));
    auto ld_r = Rotated(inv, rd);
    for (std::size_t a = 0; a < 3; ++a) { lo_r[a] /= tf.scale[a]; ld_r[a] /= tf.scale[a]; }
    return RayIntersectsAABB(lo_r, ld_r, lmin, lmax, max_t, out_enter, out_exit);
}
using NativeName = std::array<std::uint32_t, 2>;
struct NativeArray { Address data{}; std::int32_t count{}, capacity{}; };
static_assert(sizeof(NativeArray) == 16);
struct NativeAssetPath { NativeName package, asset; };
struct SoftAssetPath { NativeAssetPath asset; NativeArray subpath; };
struct SoftAssetReference { std::uint64_t weak{}; SoftAssetPath path; };
static_assert(sizeof(SoftAssetPath) == 32 && sizeof(SoftAssetReference) == 40);

inline bool Same(Handle a, Handle b) noexcept { return a.id == b.id && a.generation == b.generation; }
inline bool Finite(const Vector& v) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool InvokeNative(Address entry, Address receiver, Address function, void* parameters, std::uint32_t* fault_code) noexcept;
bool WriteNativeBytes(Address destination, const void* source, std::size_t size) noexcept;
bool ReadU32Raw(Address address, std::uint32_t* out) noexcept;
bool ReadBytesRaw(Address address, void* out, std::size_t size) noexcept;
bool CollectObjectsByClassAndOutersRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                                       std::uint32_t chunk_size, std::uint32_t item_stride,
                                       std::uint32_t object_offset, std::uint32_t class_offset,
                                       std::uint32_t outer_offset, Address target_class,
                                       const Address* outers, std::size_t outer_count,
                                       Address* out, std::size_t capacity,
                                       std::size_t* out_count) noexcept;
bool FreeNativeMemory(Address free_memory, Address allocation) noexcept;
std::wstring NativeWide(std::string_view text);
std::string NativeUtf8(std::wstring_view text);

struct FieldSpec { const char* name; const char* type; std::size_t size; const char* structure{}; };
struct Field {
    std::size_t offset{}, size{};
    std::array<std::uint32_t, 2> name{};
    std::uint8_t bool_byte{}, bool_mask{255};
};
struct Function { Handle handle; std::size_t size{}; std::map<std::string, Field, std::less<>> fields; };
struct Parameters {
    Parameters(const Function& f, const anomaly::sdk::Localizer& localizer) : function(f), localizer(localizer) {}
    template<class T> void Put(std::string_view name, const T& value) {
        const auto& f = function.fields.at(std::string(name));
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        std::memcpy(bytes.data() + f.offset, &value, sizeof(T));
    }
    template<class T> T Get(std::string_view name) const {
        const auto& f = function.fields.at(std::string(name));
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        T value{};
        std::memcpy(&value, bytes.data() + f.offset, sizeof(T));
        return value;
    }
    alignas(16) std::array<std::uint8_t, 1024> bytes{};
    const Function& function;
    const anomaly::sdk::Localizer& localizer;
};

class Engine {
public:
    Engine(const AnomalyCoreServiceV1& core, const AnomalyUe5ObjectsServiceV1& objects,
           const AnomalyUe5NamesServiceV1& names, const AnomalyUe5FrameworkServiceV1& framework,
           const anomaly::sdk::Localizer& localizer)
        : core_(core), objects_(objects), names_(names), framework_(framework), l10n_(localizer) {}

    void Initialize(const AnomalyHostApiV1* host) {
        if (!profile_.Load(host, "compatibility.profile.json", {"nte", "HTGame.exe", ".text", "object-inspector-v1"},
                           {"ue5.ProcessEvent.prologue"}))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        registry_ = Rip("ue5.GObjects");
        const auto* selected = profile_.Selected("ue5.ProcessEvent");
        if (!selected || !profile_.Address("ue5.ProcessEvent") || selected->values.at("entryOffset") != 5)
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        entry_ = profile_.Address("ue5.ProcessEvent") - selected->values.at("entryOffset");
        if (!profile_.MatchesEntry(&core_, "ue5.ProcessEvent.prologue", entry_, true))
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        if (Offset("objects.itemStride") < sizeof(Address) || !Offset("objects.chunkSize") ||
            Offset("objects.objectOffset") + sizeof(Address) > Offset("objects.itemStride") ||
            Offset("objects.serialOffset") + sizeof(std::uint32_t) > Offset("objects.itemStride"))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        initialized_ = true;
    }

    bool Initialized() const noexcept { return initialized_ && !faulted_; }
    bool Faulted() const noexcept { return faulted_; }
    void ClearBindings() {
        functions_.clear();
        is_valid_state_ = 0;
        str_to_name_state_ = 0;
        concat_str_state_ = 0;
        get_comps_by_class_state_ = 0;
        ui_mouse_pos_state_ = 0;
        ui_visible_state_ = 0;
        ui_hovered_state_ = 0;
        ui_geom_state_ = 0;
        ui_to_local_state_ = 0;
        ui_local_size_state_ = 0;
        ui_all_widgets_state_ = 0;
        ui_child_count_state_ = 0;
        ui_child_at_state_ = 0;
        deproject_screen_state_ = 0;
        deproject_mouse_state_ = 0;
        actor_bounds_state_ = 0;
        smc_local_bounds_state_ = 0;
        comp_to_world_state_ = 0;
        ism_get_tf_state_ = 0;
        comp_visible_state_ = 0;
        comp_col_state_ = 0;
        get_all_actors_state_ = 0;
        line_trace_state_ = 0;
        line_trace_objects_state_ = 0;
        line_trace_profile_state_ = 0;
        break_hit_state_ = 0;
        get_owner_state_ = 0;
        get_pc_state_ = 0;
        level_ = 0;
        level_world_ = {};
    }

    template<class T> T Read(Address address) const {
        T value{};
        if (!address || core_.read_memory(core_.user, address,
                {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}).code != 0)
            LocalizedStatus("error.memory", "Engine object memory is unavailable");
        return value;
    }
    std::uint32_t Offset(std::string_view key) const { return profile_.Value(key, 1048576); }
    bool HasOffset(std::string_view key) const noexcept {
        const auto& layout = profile_.Document().layout;
        return layout.find(key) != layout.end();
    }
    template<class T> T Member(Address object, std::string_view key) const { return Read<T>(object + Offset(key)); }

    Address ObjectAt(std::uint32_t index, std::uint32_t& serial) const {
        const auto count = Member<std::int32_t>(registry_, "objects.countOffset");
        const auto chunk_count = Member<std::int32_t>(registry_, "objects.numChunksOffset");
        const auto chunk_size = Offset("objects.chunkSize");
        if (count <= 0 || index >= static_cast<std::uint32_t>(count) || chunk_count <= 0 ||
            index / chunk_size >= static_cast<std::uint32_t>(chunk_count)) return 0;
        const auto chunks = Member<Address>(registry_, "objects.itemsOffset");
        const auto chunk = Read<Address>(chunks + (index / chunk_size) * sizeof(Address));
        if (!chunk) return 0;
        const auto item = chunk + (index % chunk_size) * Offset("objects.itemStride");
        serial = Member<std::uint32_t>(item, "objects.serialOffset");
        return Member<Address>(item, "objects.objectOffset");
    }
    Handle Pin(Address object) const {
        if (!object) return {};
        const auto index = Member<std::int32_t>(object, "object.internalIndex");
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
            Member<std::int32_t>(object, "object.internalIndex") ==
                static_cast<std::int32_t>(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle)) ? object : 0;
    }
    Address Find(std::string_view path) const {
        Handle handle{};
        if (objects_.find_exact(objects_.user, anomaly::sdk::StringView(path), &handle).code != 0) return 0;
        return Resolve(handle);
    }
    Address Require(std::string_view path) const {
        const auto result = Find(path);
        if (!result) LocalizedStatus("error.missing", "Engine object not found: {0}", path);
        return result;
    }
    std::string Name(Address object) const { return NameValue(Member<NativeName>(object, "object.name")); }
    std::string ReadName(Address field) const { return NameValue(Read<NativeName>(field)); }
    std::string FormatName(NativeName value) const { return NameValue(value); }
    std::optional<std::string> ReadFText(Address address) const {
        if (!address || names_.struct_size < offsetof(AnomalyUe5NamesServiceV1, resolve_ftext_utf8) + sizeof(names_.resolve_ftext_utf8) ||
            !names_.resolve_ftext_utf8) return std::nullopt;
        std::array<char, 512> buf{};
        std::size_t size = buf.size();
        if (names_.resolve_ftext_utf8(names_.user, address, buf.data(), &size).code != 0 || !size || size > buf.size())
            return std::nullopt;
        return std::string(buf.data(), size - 1);
    }
    std::optional<NativeName> FindNameId(std::string_view text) const {
        if (text.empty() || names_.struct_size < offsetof(AnomalyUe5NamesServiceV1, find_utf8) + sizeof(names_.find_utf8) ||
            !names_.find_utf8) return std::nullopt;
        std::uint32_t id{};
        if (names_.find_utf8(names_.user, anomaly::sdk::StringView(text), &id).code != 0) return std::nullopt;
        return NativeName{id, 0};
    }
    NativeName MakeNativeName(const std::wstring& wide) {
        const auto lib = Require("/Script/Engine.Default__KismetStringLibrary");
        const auto count = static_cast<std::int32_t>(wide.size() + 1);
        return Call("/Script/Engine.KismetStringLibrary:Conv_StringToName", lib, [&](Parameters& p) {
            p.Put("InString", NativeArray{reinterpret_cast<Address>(wide.c_str()), count, count});
        }).Get<NativeName>("ReturnValue");
    }
    std::optional<NativeName> ConvertStringToName(std::string_view text) {
        if (text.empty()) return NativeName{};
        if (!TryBindOptional(str_to_name_state_, "/Script/Engine.KismetStringLibrary:Conv_StringToName", {
            {"InString", "StrProperty", 16},
            {"ReturnValue", "NameProperty", sizeof(NativeName)}
        })) return std::nullopt;
        const auto wide = NativeWide(text);
        if (wide.empty()) return std::nullopt;
        try {
            const auto n = MakeNativeName(wide);
            if (n[0] == 0 && n[1] == 0) return std::nullopt;
            return n;
        } catch (...) { return std::nullopt; }
    }
    std::optional<NativeArray> AllocEngineFString(std::string_view text) {
        if (text.empty()) return NativeArray{};
        const auto wide = NativeWide(text);
        if (wide.empty()) return std::nullopt;
        if (!TryBindOptional(concat_str_state_, "/Script/Engine.KismetStringLibrary:Concat_StrStr", {
            {"A", "StrProperty", sizeof(NativeArray)},
            {"B", "StrProperty", sizeof(NativeArray)},
            {"ReturnValue", "StrProperty", sizeof(NativeArray)}
        })) return std::nullopt;
        const auto lib = Find("/Script/Engine.Default__KismetStringLibrary");
        if (!lib) return std::nullopt;
        try {
            const auto count = static_cast<std::int32_t>(wide.size() + 1);
            const auto src_ptr = reinterpret_cast<Address>(wide.c_str());
            const auto out = Call("/Script/Engine.KismetStringLibrary:Concat_StrStr", lib, [&](Parameters& p) {
                p.Put("A", NativeArray{src_ptr, count, count});
                p.Put("B", NativeArray{});
            }).Get<NativeArray>("ReturnValue");
            if (!out.data || out.data == src_ptr || out.count <= 0 || out.count > out.capacity) return std::nullopt;
            return out;
        } catch (...) { return std::nullopt; }
    }
    std::int32_t ObjectsCount() const {
        if (!registry_) return 0;
        try { return Member<std::int32_t>(registry_, "objects.countOffset"); } catch (...) { return 0; }
    }
    std::uint64_t ObjectsGeneration() const { return objects_.generation(objects_.user); }
    std::uint64_t TickSequence() const {
        return framework_.tick_sequence ? framework_.tick_sequence(framework_.user) : 0;
    }
    Address FreeFn() const { return profile_.Address("ue5.FMemory.Free"); }

    Handle WorldForActor(Handle actor) {
        const auto object = Resolve(actor);
        if (!object) return {};
        const auto level = Member<Address>(object, "object.outer");
        if (!level) return {};
        if (level != level_) {
            if (!IsA(level, "Level")) return {};
            level_world_ = Property(Class(level), {"OwningWorld", "ObjectProperty", sizeof(Address)});
            level_ = level;
        }
        const auto world = Read<Address>(level + level_world_.offset);
        if (!world || !IsA(world, "World")) return {};
        return Pin(world);
    }
    void SetWorld(Handle world) { active_world_ = world; }
    void SetController(Handle controller) { active_controller_ = controller; }
    Address World() const { return Resolve(active_world_); }
    Address Controller() const { return Resolve(active_controller_); }

    bool ValidObject(Address object) {
        if (!object) return false;
        if (TryBindOptional(is_valid_state_, "/Script/Engine.KismetSystemLibrary:IsValid", {
                {"Object", "ObjectProperty", 8}, {"ReturnValue", "BoolProperty", 1}
            })) {
            const auto kismet = Find("/Script/Engine.Default__KismetSystemLibrary");
            if (kismet) {
                try {
                    return Call("/Script/Engine.KismetSystemLibrary:IsValid", kismet,
                        [&](Parameters& p) { p.Put("Object", object); }).Get<bool>("ReturnValue");
                } catch (...) { return false; }
            }
        }
        try { return Resolve(Pin(object)) == object; } catch (...) { return false; }
    }

    void InspectComponents(Address actor, std::vector<Address>& components) {
        const auto free_fn = FreeFn();
        if (!free_fn) return;
        if (!TryBindOptional(get_comps_by_class_state_, "/Script/Engine.Actor:K2_GetComponentsByClass", {
            {"ComponentClass", "ClassProperty", 8},
            {"ReturnValue", "ArrayProperty", 16}
        })) return;
        const auto component_class = Find("/Script/Engine.ActorComponent");
        if (!component_class) return;
        NativeArray array{};
        try {
            array = Call("/Script/Engine.Actor:K2_GetComponentsByClass", actor, [&](Parameters& p) {
                p.Put("ComponentClass", component_class);
            }).Get<NativeArray>("ReturnValue");
        } catch (...) { return; }
        if (!array.data) return;
        struct Release {
            Address fn, data;
            ~Release() { FreeNativeMemory(fn, data); }
        } release{free_fn, array.data};
        if (array.count < 0 || array.count > array.capacity) return;
        std::unordered_set<Address> seen(components.begin(), components.end());
        for (int i = 0; i < array.count; ++i) {
            const auto component = Read<Address>(array.data + static_cast<std::size_t>(i) * sizeof(Address));
            if (component && seen.insert(component).second) components.push_back(component);
        }
    }

    std::string Path(Address object) const {
        std::string path = Name(object);
        auto outer = Member<Address>(object, "object.outer");
        for (unsigned depth = 0; outer && depth < 32; ++depth) {
            path = Name(outer) + "." + path;
            outer = Member<Address>(outer, "object.outer");
        }
        return outer ? std::string{} : path;
    }

    bool InvokeReflected(Address receiver, Address function, void* parameters, std::size_t size,
                         std::uint32_t* fault_code) const noexcept {
        if (fault_code) *fault_code = 0;
        if (faulted_ || !entry_ || !receiver || !function || !framework_.is_game_thread(framework_.user))
            return false;
        try {
            if (Resolve(Pin(receiver)) != receiver || Resolve(Pin(function)) != function) return false;
        } catch (...) { return false; }
        return InvokeNative(entry_, receiver, function, size ? parameters : nullptr, fault_code);
    }

    std::optional<std::string> ReadFString(Address address) const {
        if (!address) return std::nullopt;
        NativeArray arr{};
        if (core_.read_memory(core_.user, address, {reinterpret_cast<std::uint8_t*>(&arr), sizeof(arr)}).code != 0)
            return std::nullopt;
        if (arr.count <= 0) return std::string{};
        if (!arr.data || arr.count > arr.capacity || arr.count > 257) return std::nullopt;
        const std::size_t chars = static_cast<std::size_t>(arr.count);
        std::vector<wchar_t> wide(chars);
        if (core_.read_memory(core_.user, arr.data, {reinterpret_cast<std::uint8_t*>(wide.data()), chars * sizeof(wchar_t)}).code != 0)
            return std::nullopt;
        std::size_t len = chars;
        while (len > 0 && wide[len - 1] == L'\0') --len;
        if (len == 0) return std::string{};
        return NativeUtf8(std::wstring_view(wide.data(), len));
    }

    std::vector<Address> CollectClassFunctions(Address type, std::vector<Address>& chain, bool& truncated) const {
        chain.clear();
        truncated = false;
        if (!type || !registry_) return {};
        std::unordered_set<Address> seen;
        for (auto cur = type; cur && chain.size() < 64 && seen.insert(cur).second; cur = Member<Address>(cur, "struct.super"))
            chain.push_back(cur);
        if (chain.empty()) return {};
        constexpr std::size_t kMaxFunctions = 8192;
        std::vector<Address> result;
        if (HasOffset("struct.children") && HasOffset("ufield.next")) {
            std::unordered_set<Address> seen_fn;
            for (const auto cls : chain) {
                try {
                    auto child = Member<Address>(cls, "struct.children");
                    for (unsigned guard = 0; child && guard < 16384 && seen_fn.insert(child).second; ++guard) {
                        if (IsA(child, "Function")) {
                            if (result.size() >= kMaxFunctions) { truncated = true; break; }
                            result.push_back(child);
                        }
                        child = Member<Address>(child, "ufield.next");
                    }
                    if (truncated) break;
                } catch (...) {}
            }
            if (!result.empty()) return result;
        }
        const auto total = Member<std::int32_t>(registry_, "objects.countOffset");
        const auto chunks_count = Member<std::int32_t>(registry_, "objects.numChunksOffset");
        const auto chunks_ptr = Member<Address>(registry_, "objects.itemsOffset");
        if (total <= 0 || chunks_count <= 0 || !chunks_ptr) return {};
        const auto fn_class = Find("/Script/CoreUObject.Function");
        if (fn_class) {
            result.resize(kMaxFunctions);
            std::size_t found{};
            if (!CollectObjectsByClassAndOutersRaw(
                    chunks_ptr, static_cast<std::uint32_t>(total), static_cast<std::uint32_t>(chunks_count),
                    Offset("objects.chunkSize"), Offset("objects.itemStride"),
                    Offset("objects.objectOffset"), Offset("object.class"), Offset("object.outer"),
                    fn_class, chain.data(), chain.size(), result.data(), result.size(), &found))
                return {};
            truncated = found >= kMaxFunctions;
            result.resize(found);
            return result;
        }
        if (total <= 1024) {
            for (std::int32_t i = 0; i < total; ++i) {
                std::uint32_t serial{};
                const auto obj = ObjectAt(static_cast<std::uint32_t>(i), serial);
                if (!obj) continue;
                try {
                    if (!IsA(obj, "Function")) continue;
                    const auto outer = Member<Address>(obj, "object.outer");
                    if (seen.contains(outer)) {
                        if (result.size() >= kMaxFunctions) { truncated = true; break; }
                        result.push_back(obj);
                    }
                } catch (...) {}
            }
        }
        return result;
    }

    Address Class(Address object) const { return Member<Address>(object, "object.class"); }
    bool IsA(Address object, std::string_view wanted) const {
        if (!object) return false;
        auto type = Class(object);
        for (unsigned depth = 0; type && depth < 64; ++depth) {
            if (Name(type) == wanted) return true;
            type = Member<Address>(type, "struct.super");
        }
        return false;
    }

    Field Property(Address type, const FieldSpec& spec, bool native_bool = true) const {
        auto field = Member<Address>(type, "struct.propertyLink");
        for (unsigned count = 0; field && count < 4096; ++count) {
            const auto name = Member<NativeName>(field, "field.name");
            if (NameValue(name) == spec.name) {
                const auto field_class = Member<Address>(field, "field.class");
                const auto kind = NameValue(Member<NativeName>(field_class, "fieldClass.name"));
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
                Field result{static_cast<std::size_t>(offset), spec.size, name};
                if (kind == "BoolProperty") {
                    result.bool_byte = Member<std::uint8_t>(field, "bool.byteOffset");
                    result.bool_mask = Member<std::uint8_t>(field, "bool.fieldMask");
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
        return Read<Address>(object + Property(Class(object), {name, "ObjectProperty", sizeof(Address)}).offset);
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

    template<class Fill> Parameters Call(const std::string& path, Address receiver, Fill fill) {
        auto& function = functions_.at(path);
        Parameters parameters(function, l10n_);
        fill(parameters);
        const auto target = Resolve(function.handle);
        std::string guard = faulted_ ? "previous-native-fault" : !framework_.is_game_thread(framework_.user) ? "game-thread" : "";
        if (guard.empty()) {
            const auto pinned = Pin(receiver);
            if (!pinned.id) guard = receiver ? "receiver-unregistered" : "receiver-null";
            else if (!pinned.generation) guard = "receiver-generation";
            else if (!Resolve(pinned)) guard = "receiver-stale";
            else if (!target) guard = "function";
        }
        if (!guard.empty()) {
            const std::array<std::string_view, 2> arguments{path, guard};
            throw std::runtime_error(l10n_.Format("error.call_guard", "Engine call failed: {0}, stage {1}", arguments));
        }
        std::uint32_t exception{};
        if (!InvokeNative(entry_, receiver, target, function.size ? parameters.bytes.data() : nullptr, &exception)) {
            faulted_ = true;
            const auto stage = "native-exception-" + std::to_string(exception);
            const std::array<std::string_view, 2> arguments{path, stage};
            throw std::runtime_error(l10n_.Format("error.call_guard", "Engine call failed: {0}, stage {1}", arguments));
        }
        return parameters;
    }
    Parameters Call(const std::string& path, Address receiver) { return Call(path, receiver, [](Parameters&) {}); }

    struct UiPickHit {
        std::int32_t index{-1};
        std::string name, type, outer;
        double width{}, height{}, local_x{}, local_y{};
        bool hovered{};
    };
    struct UiPickResult {
        bool available{};
        double mouse_x{}, mouse_y{};
        int scanned{}, visible{};
        std::vector<UiPickHit> hits;
    };

    UiPickResult PickUiWidgets(bool all_visible = false) {
        UiPickResult res;
        const bool ok_mouse = TryBindOptional(ui_mouse_pos_state_, "/Script/UMG.WidgetLayoutLibrary:GetMousePositionOnPlatform", {
            {"ReturnValue", "StructProperty", 16}
        });
        const bool ok_vis = TryBindOptional(ui_visible_state_, "/Script/UMG.Widget:IsVisible", {
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_geom = TryBindOptional(ui_geom_state_, "/Script/UMG.Widget:GetCachedGeometry", {
            {"ReturnValue", "StructProperty", 56}
        });
        const bool ok_local = TryBindOptional(ui_to_local_state_, "/Script/UMG.SlateBlueprintLibrary:AbsoluteToLocal", {
            {"Geometry", "StructProperty", 56},
            {"AbsoluteCoordinate", "StructProperty", 16},
            {"ReturnValue", "StructProperty", 16}
        });
        const bool ok_size = TryBindOptional(ui_local_size_state_, "/Script/UMG.SlateBlueprintLibrary:GetLocalSize", {
            {"Geometry", "StructProperty", 56},
            {"ReturnValue", "StructProperty", 16}
        });
        const bool ok_hov = TryBindOptional(ui_hovered_state_, "/Script/UMG.Widget:IsHovered", {
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_all = TryBindOptional(ui_all_widgets_state_, "/Script/UMG.WidgetBlueprintLibrary:GetAllWidgetsOfClass", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"FoundWidgets", "ArrayProperty", 16},
            {"WidgetClass", "ClassProperty", 8},
            {"TopLevelOnly", "BoolProperty", 1}
        });
        const bool ok_cnt = TryBindOptional(ui_child_count_state_, "/Script/UMG.PanelWidget:GetChildrenCount", {
            {"ReturnValue", "IntProperty", 4}
        });
        const bool ok_at = TryBindOptional(ui_child_at_state_, "/Script/UMG.PanelWidget:GetChildAt", {
            {"Index", "IntProperty", 4},
            {"ReturnValue", "ObjectProperty", 8}
        });
        const auto layout_lib = Find("/Script/UMG.Default__WidgetLayoutLibrary");
        const auto slate_lib = Find("/Script/UMG.Default__SlateBlueprintLibrary");
        const auto widget_lib = Find("/Script/UMG.Default__WidgetBlueprintLibrary");
        const auto user_widget_cls = Find("/Script/UMG.UserWidget");
        const auto widget_cls = Find("/Script/UMG.Widget");
        if (!ok_mouse || !ok_vis || !ok_geom || !ok_local || !ok_size || !layout_lib || !slate_lib || !widget_cls)
            return res;
        std::array<double, 2> mouse_pos{};
        try {
            mouse_pos = Call("/Script/UMG.WidgetLayoutLibrary:GetMousePositionOnPlatform", layout_lib)
                .Get<std::array<double, 2>>("ReturnValue");
        } catch (...) { return res; }
        if (!std::isfinite(mouse_pos[0]) || !std::isfinite(mouse_pos[1])) return res;
        res.available = true;
        res.mouse_x = mouse_pos[0];
        res.mouse_y = mouse_pos[1];

        std::vector<Address> queue;
        std::unordered_set<Address> visited;
        const auto enqueue = [&](Address w) {
            if (!w || visited.size() >= 4096) return;
            try { if (Resolve(Pin(w)) != w) return; } catch (...) { return; }
            if (visited.insert(w).second) queue.push_back(w);
        };

        const auto world = World();
        if (ok_all && widget_lib && user_widget_cls && world && FreeFn()) {
            try {
                const auto found = Call("/Script/UMG.WidgetBlueprintLibrary:GetAllWidgetsOfClass", widget_lib, [&](Parameters& p) {
                    p.Put("WorldContextObject", world);
                    p.Put("FoundWidgets", NativeArray{});
                    p.Put("WidgetClass", user_widget_cls);
                    p.Put("TopLevelOnly", false);
                }).Get<NativeArray>("FoundWidgets");
                struct FoundRelease {
                    Address free_fn{};
                    Address data{};
                    ~FoundRelease() { if (data && free_fn) FreeNativeMemory(free_fn, data); }
                } release{FreeFn(), found.data};
                if (found.data && found.count > 0 && found.count <= found.capacity && found.count <= 4096) {
                    for (int k = 0; k < found.count; ++k) {
                        try { enqueue(Read<Address>(found.data + static_cast<std::size_t>(k) * sizeof(Address))); } catch (...) {}
                    }
                }
            } catch (...) {}
        }

        if (queue.empty()) {
            const auto total = ObjectsCount();
            std::unordered_map<Address, bool> is_widget_cls;
            const auto check_widget_cls = [&](Address cls) -> bool {
                if (!cls) return false;
                if (const auto it = is_widget_cls.find(cls); it != is_widget_cls.end()) return it->second;
                bool match = false;
                std::unordered_set<Address> seen;
                for (auto cur = cls; cur && seen.size() < 64 && seen.insert(cur).second;) {
                    if (cur == widget_cls) { match = true; break; }
                    try { cur = Member<Address>(cur, "struct.super"); } catch (...) { break; }
                }
                is_widget_cls.emplace(cls, match);
                return match;
            };
            const auto scan_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
            for (std::int32_t i = total - 1; i >= 0 && visited.size() < 2048; --i) {
                if ((i & 255) == 0 && std::chrono::steady_clock::now() >= scan_deadline) break;
                std::uint32_t serial{};
                Address obj{};
                try { obj = ObjectAt(static_cast<std::uint32_t>(i), serial); } catch (...) { continue; }
                if (!obj) continue;
                Address cls{};
                try { cls = Class(obj); } catch (...) { continue; }
                if (!check_widget_cls(cls)) continue;
                try {
                    const auto nm = Name(obj);
                    if (nm.empty() || nm.starts_with("Default__")) continue;
                    const auto outer = Member<Address>(obj, "object.outer");
                    if (!outer || IsA(outer, "Class") || IsA(outer, "Package")) continue;
                } catch (...) { continue; }
                enqueue(obj);
            }
        }

        const auto eval_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(30);
        for (std::size_t qi = 0; qi < queue.size(); ++qi) {
            if ((qi & 63) == 0 && qi > 0 && std::chrono::steady_clock::now() >= eval_deadline) break;
            const auto obj = queue[qi];
            ++res.scanned;
            bool visible = false;
            try { visible = Call("/Script/UMG.Widget:IsVisible", obj).Get<bool>("ReturnValue"); } catch (...) { continue; }
            if (!visible) continue;
            ++res.visible;

            try {
                if (const auto tree = ObjectField(obj, "WidgetTree")) {
                    if (const auto root = ObjectField(tree, "RootWidget")) enqueue(root);
                }
            } catch (...) {}
            if (ok_cnt && ok_at) {
                try {
                    if (IsA(obj, "PanelWidget")) {
                        const int n = Call("/Script/UMG.PanelWidget:GetChildrenCount", obj).Get<int>("ReturnValue");
                        const int capped = std::min(n, 256);
                        for (int ci = 0; ci < capped; ++ci) {
                            const auto ch = Call("/Script/UMG.PanelWidget:GetChildAt", obj, [&](Parameters& p) {
                                p.Put("Index", ci);
                            }).Get<Address>("ReturnValue");
                            if (ch) enqueue(ch);
                        }
                    }
                } catch (...) {}
            }

            std::array<std::uint8_t, 56> geom{};
            std::array<double, 2> wsize{}, local{};
            try {
                geom = Call("/Script/UMG.Widget:GetCachedGeometry", obj).Get<std::array<std::uint8_t, 56>>("ReturnValue");
                wsize = Call("/Script/UMG.SlateBlueprintLibrary:GetLocalSize", slate_lib, [&](Parameters& p) {
                    p.Put("Geometry", geom);
                }).Get<std::array<double, 2>>("ReturnValue");
                if (!std::isfinite(wsize[0]) || !std::isfinite(wsize[1]) || wsize[0] < 1.0 || wsize[1] < 1.0) continue;
                local = Call("/Script/UMG.SlateBlueprintLibrary:AbsoluteToLocal", slate_lib, [&](Parameters& p) {
                    p.Put("Geometry", geom);
                    p.Put("AbsoluteCoordinate", mouse_pos);
                }).Get<std::array<double, 2>>("ReturnValue");
            } catch (...) { continue; }
            if (!all_visible) {
                if (!std::isfinite(local[0]) || !std::isfinite(local[1]) ||
                    local[0] < 0.0 || local[1] < 0.0 || local[0] > wsize[0] || local[1] > wsize[1]) continue;
            } else if (res.hits.size() >= 512) {
                break;
            }
            bool hovered = false;
            if (ok_hov) {
                try { hovered = Call("/Script/UMG.Widget:IsHovered", obj).Get<bool>("ReturnValue"); } catch (...) {}
            }
            std::int32_t obj_idx = -1;
            std::string name, type_name, outer_name;
            try { obj_idx = Member<std::int32_t>(obj, "object.internalIndex"); } catch (...) {}
            try { name = Name(obj); } catch (...) {}
            try { type_name = Name(Class(obj)); } catch (...) {}
            try {
                const auto outer = Member<Address>(obj, "object.outer");
                if (outer && Resolve(Pin(outer)) == outer) outer_name = Name(outer);
            } catch (...) {}
            if (obj_idx < 0 || name.empty()) continue;
            res.hits.push_back({obj_idx, std::move(name), std::move(type_name), std::move(outer_name),
                                wsize[0], wsize[1], local[0], local[1], hovered});
        }
        std::sort(res.hits.begin(), res.hits.end(), [](const UiPickHit& a, const UiPickHit& b) {
            const double area_a = a.width * a.height;
            const double area_b = b.width * b.height;
            if (std::abs(area_a - area_b) > 1.0) return area_a < area_b;
            if (a.hovered != b.hovered) return a.hovered;
            return a.index < b.index;
        });
        if (!all_visible && res.hits.size() > 64) res.hits.resize(64);
        return res;
    }

    struct WorldPickHit {
        std::int32_t actor_index{-1};
        std::string actor_name, actor_type, actor_outer;
        std::int32_t comp_index{-1};
        std::string comp_name, comp_type;
        double distance{};
        std::int32_t hit_item{-1};
        std::string bone_name;
        Vector impact_point{};
        bool is_volume{};
        bool has_corners{};
        std::array<Vector, 8> corners{};
    };
    struct WorldPickResult {
        bool available{};
        bool fastgeo_hit{};
        double fastgeo_distance{};
        float screen_x{}, screen_y{};
        std::vector<WorldPickHit> hits;
    };

    bool ReadBoolField(Address object, const char* name, bool fallback) const {
        if (!object) return fallback;
        try {
            const auto f = Property(Class(object), {name, "BoolProperty", 1}, false);
            return (Read<std::uint8_t>(object + f.offset + f.bool_byte) & f.bool_mask) != 0;
        } catch (...) { return fallback; }
    }

    WorldPickResult PickWorldAtScreen(float screen_x, float screen_y, bool has_screen_pos,
                                      bool include_obb_fallback = true, bool filter_junk = true) {
        WorldPickResult res;
        res.screen_x = screen_x;
        res.screen_y = screen_y;
        const auto world = World();
        if (!world) return res;
        const auto kismet = Find("/Script/Engine.Default__KismetSystemLibrary");
        const auto statics = Find("/Script/Engine.Default__GameplayStatics");
        if (!kismet || !statics) return res;

        const bool ok_deproj_screen = TryBindOptional(deproject_screen_state_, "/Script/Engine.PlayerController:DeprojectScreenPositionToWorld", {
            {"ScreenX", "FloatProperty", 4}, {"ScreenY", "FloatProperty", 4},
            {"WorldLocation", "StructProperty", sizeof(Vector), "Vector"},
            {"WorldDirection", "StructProperty", sizeof(Vector), "Vector"},
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_deproj_mouse = TryBindOptional(deproject_mouse_state_, "/Script/Engine.PlayerController:DeprojectMousePositionToWorld", {
            {"WorldLocation", "StructProperty", sizeof(Vector), "Vector"},
            {"WorldDirection", "StructProperty", sizeof(Vector), "Vector"},
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_bounds = TryBindOptional(actor_bounds_state_, "/Script/Engine.Actor:GetActorBounds", {
            {"bOnlyCollidingComponents", "BoolProperty", 1},
            {"Origin", "StructProperty", sizeof(Vector), "Vector"},
            {"BoxExtent", "StructProperty", sizeof(Vector), "Vector"},
            {"bIncludeFromChildActors", "BoolProperty", 1}
        });
        const bool ok_local_bounds = TryBindOptional(smc_local_bounds_state_, "/Script/Engine.StaticMeshComponent:GetLocalBounds", {
            {"Min", "StructProperty", sizeof(Vector), "Vector"},
            {"Max", "StructProperty", sizeof(Vector), "Vector"}
        });
        const bool ok_comp_tf = TryBindOptional(comp_to_world_state_, "/Script/Engine.SceneComponent:K2_GetComponentToWorld", {
            {"ReturnValue", "StructProperty", sizeof(Transform), "Transform"}
        });
        const bool ok_ism_tf = TryBindOptional(ism_get_tf_state_, "/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", {
            {"InstanceIndex", "IntProperty", 4},
            {"OutInstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bWorldSpace", "BoolProperty", 1},
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_comp_vis = TryBindOptional(comp_visible_state_, "/Script/Engine.SceneComponent:IsVisible", {
            {"ReturnValue", "BoolProperty", 1}
        });
        const bool ok_comp_col = TryBindOptional(comp_col_state_, "/Script/Engine.PrimitiveComponent:GetCollisionEnabled", {
            {"ReturnValue", "EnumProperty|ByteProperty", 1}
        });
        const bool ok_all_actors = TryBindOptional(get_all_actors_state_, "/Script/Engine.GameplayStatics:GetAllActorsOfClass", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"ActorClass", "ClassProperty", 8},
            {"OutActors", "ArrayProperty", 16}
        });
        const bool ok_comps_by_cls = TryBindOptional(get_comps_by_class_state_, "/Script/Engine.Actor:K2_GetComponentsByClass", {
            {"ComponentClass", "ClassProperty", 8},
            {"ReturnValue", "ArrayProperty", 16}
        });
        const bool ok_trace = TryBindOptional(line_trace_state_, "/Script/Engine.KismetSystemLibrary:LineTraceSingle", {
            {"WorldContextObject", "ObjectProperty", 8},
            {"Start", "StructProperty", sizeof(Vector), "Vector"},
            {"End", "StructProperty", sizeof(Vector), "Vector"},
            {"TraceChannel", "EnumProperty|ByteProperty", 1},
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
        const bool ok_trace_obj = TryBindOptional(line_trace_objects_state_, "/Script/Engine.KismetSystemLibrary:LineTraceSingleForObjects", {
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
        const bool ok_trace_prof = TryBindOptional(line_trace_profile_state_, "/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile", {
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
        const bool ok_break = TryBindOptional(break_hit_state_, "/Script/Engine.GameplayStatics:BreakHitResult", {
            {"Hit", "StructProperty", 264, "HitResult"},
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
        const bool ok_owner = TryBindOptional(get_owner_state_, "/Script/Engine.ActorComponent:GetOwner", {
            {"ReturnValue", "ObjectProperty", 8}
        });
        if (!ok_break || (!ok_trace && !ok_trace_obj) || (!ok_deproj_screen && !ok_deproj_mouse)) return res;

        Address pc = Controller();
        if (!pc && TryBindOptional(get_pc_state_, "/Script/Engine.GameplayStatics:GetPlayerController", {
                {"WorldContextObject", "ObjectProperty", 8},
                {"PlayerIndex", "IntProperty", 4},
                {"ReturnValue", "ObjectProperty", 8}
            })) {
            try {
                pc = Call("/Script/Engine.GameplayStatics:GetPlayerController", statics, [&](Parameters& p) {
                    p.Put("WorldContextObject", world);
                    p.Put("PlayerIndex", std::int32_t{0});
                }).Get<Address>("ReturnValue");
            } catch (...) { pc = 0; }
        }
        if (!pc) return res;

        Vector start{}, dir{};
        bool deproj_ok = false;
        if (has_screen_pos && ok_deproj_screen && std::isfinite(screen_x) && std::isfinite(screen_y)) {
            try {
                const auto ray = Call("/Script/Engine.PlayerController:DeprojectScreenPositionToWorld", pc, [&](Parameters& p) {
                    p.Put("ScreenX", screen_x);
                    p.Put("ScreenY", screen_y);
                });
                if (ray.Get<bool>("ReturnValue")) {
                    start = ray.Get<Vector>("WorldLocation");
                    dir = ray.Get<Vector>("WorldDirection");
                    deproj_ok = Finite(start) && Finite(dir);
                }
            } catch (...) {}
        }
        if (!deproj_ok && ok_deproj_mouse) {
            try {
                const auto ray = Call("/Script/Engine.PlayerController:DeprojectMousePositionToWorld", pc);
                if (ray.Get<bool>("ReturnValue")) {
                    start = ray.Get<Vector>("WorldLocation");
                    dir = ray.Get<Vector>("WorldDirection");
                    deproj_ok = Finite(start) && Finite(dir);
                }
            } catch (...) {}
        }
        if (!deproj_ok) return res;

        const double len = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (!std::isfinite(len) || len <= 1e-6) return res;
        dir = {dir[0] / len, dir[1] / len, dir[2] / len};
        const Vector end{start[0] + dir[0] * 100000.0, start[1] + dir[1] * 100000.0, start[2] + dir[2] * 100000.0};
        res.available = true;

        std::array<std::uint8_t, 32> all_object_types{};
        for (std::uint8_t i = 0; i < 32; ++i) all_object_types[i] = i;
        NativeName pawn_profile{}, blockall_profile{};
        if (ok_trace_prof) {
            if (const auto n = ConvertStringToName("Pawn")) pawn_profile = *n;
            if (const auto n = ConvertStringToName("BlockAll")) blockall_profile = *n;
        }

        std::unordered_map<std::int32_t, Address> actor_addrs;
        std::unordered_map<std::int32_t, Address> comp_addrs;
        const auto is_junk_actor = [&](Address actor, const std::string& actor_type) -> bool {
            if (!actor) return false;
            if (IsA(actor, "Volume") || IsA(actor, "Brush") ||
                IsA(actor, "OnlyCollisionStaticMeshActor") ||
                IsA(actor, "OnlyCollisionRoadWorldPartitionActor") ||
                IsA(actor, "NiagaraActor") || IsA(actor, "WorldPartitionHLOD") ||
                IsA(actor, "Light") || IsA(actor, "DecalActor") || IsA(actor, "Info"))
                return true;
            for (const std::string_view blocked : {
                "HLOD", "Trigger", "Volume", "OnlyCollision", "ProxyMesh", "Sound",
                "Audio", "Fog", "Sky", "Light", "Camera", "Start", "SpawnManager",
                "NavMesh", "Water", "Decal", "Spline", "LevelBounds", "Brush"}) {
                if (actor_type.find(blocked) != std::string::npos) return true;
            }
            if (ReadBoolField(actor, "bHidden", false)) return true;
            return false;
        };
        const auto record_hit = [&](Address actor, Address comp, double dist, std::int32_t hit_item,
                                    const std::string& bone, const Vector& impact, bool initial_overlap) {
            std::int32_t actor_idx = -1, comp_idx = -1;
            std::string actor_name, actor_type, actor_outer, comp_name, comp_type;
            bool deprioritize = initial_overlap || dist < 1.0;
            bool is_landscape = false;
            if (actor) {
                try {
                    if (Resolve(Pin(actor)) == actor) {
                        actor_idx = Member<std::int32_t>(actor, "object.internalIndex");
                        actor_name = Name(actor);
                        actor_type = Name(Class(actor));
                        is_landscape = IsA(actor, "LandscapeProxy") || actor_type.find("Landscape") != std::string::npos;
                        if (is_junk_actor(actor, actor_type)) deprioritize = true;
                        const auto outer = Member<Address>(actor, "object.outer");
                        if (outer && Resolve(Pin(outer)) == outer) actor_outer = Name(outer);
                        actor_addrs[actor_idx] = actor;
                    }
                } catch (...) {}
            }
            if (comp) {
                try {
                    if (Resolve(Pin(comp)) == comp) {
                        comp_idx = Member<std::int32_t>(comp, "object.internalIndex");
                        comp_name = Name(comp);
                        comp_type = Name(Class(comp));
                        if (IsA(comp, "HLODInstancedStaticMeshComponent") || IsA(comp, "SplineMeshComponent"))
                            deprioritize = true;
                        if (ReadBoolField(comp, "bHiddenInGame", false)) deprioritize = true;
                        if (ok_comp_vis && IsA(comp, "SceneComponent")) {
                            try {
                                if (!Call("/Script/Engine.SceneComponent:IsVisible", comp).Get<bool>("ReturnValue"))
                                    deprioritize = true;
                            } catch (...) {}
                        }
                        comp_addrs[comp_idx] = comp;
                    }
                } catch (...) {}
            }
            if (actor_idx < 0 && comp_idx < 0) return;
            if (filter_junk && deprioritize) return;
            if (is_landscape) deprioritize = true; // Keep Landscape behind real objects; only keep if nothing else was hit.
            for (auto& existing : res.hits) {
                const bool same = filter_junk
                    ? (actor_idx >= 0 ? existing.actor_index == actor_idx : existing.comp_index == comp_idx)
                    : (existing.actor_index == actor_idx && existing.comp_index == comp_idx && existing.hit_item == hit_item);
                if (same) {
                    if (dist < existing.distance) {
                        existing.distance = dist;
                        existing.comp_index = comp_idx;
                        existing.comp_name = std::move(comp_name);
                        existing.comp_type = std::move(comp_type);
                        existing.hit_item = hit_item;
                        existing.impact_point = impact;
                        if (!bone.empty()) existing.bone_name = bone;
                    }
                    if (!deprioritize) existing.is_volume = false;
                    return;
                }
            }
            WorldPickHit hit;
            hit.actor_index = actor_idx;
            hit.actor_name = std::move(actor_name);
            hit.actor_type = std::move(actor_type);
            hit.actor_outer = std::move(actor_outer);
            hit.comp_index = comp_idx;
            hit.comp_name = std::move(comp_name);
            hit.comp_type = std::move(comp_type);
            hit.distance = dist;
            hit.hit_item = hit_item;
            hit.bone_name = bone;
            hit.impact_point = impact;
            hit.is_volume = deprioritize;
            res.hits.push_back(std::move(hit));
        };

        float terrain_limit = 1e30f;
        const auto run_pass = [&](int mode, bool trace_complex) {
            if ((mode == 0 || mode == 1) && !ok_trace) return;
            if (mode == 2 && !ok_trace_obj) return;
            if (mode == 3 && (!ok_trace_prof || (!pawn_profile[0] && !pawn_profile[1]))) return;
            if (mode == 4 && (!ok_trace_prof || (!blockall_profile[0] && !blockall_profile[1]))) return;
            std::vector<Address> ignored;
            const int max_hops = (mode == 2) ? 14 : 8;
            for (int hop = 0; hop < max_hops; ++hop) {
                std::array<std::uint8_t, 264> raw_hit{};
                bool hit_ok = false;
                try {
                    if (mode == 2) {
                        const auto tr = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingleForObjects", kismet, [&](Parameters& p) {
                            p.Put("WorldContextObject", world);
                            p.Put("Start", start);
                            p.Put("End", end);
                            p.Put("ObjectTypes", NativeArray{reinterpret_cast<Address>(all_object_types.data()),
                                                             static_cast<std::int32_t>(all_object_types.size()),
                                                             static_cast<std::int32_t>(all_object_types.size())});
                            p.Put("bTraceComplex", trace_complex);
                            p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(ignored.data()),
                                                                static_cast<std::int32_t>(ignored.size()),
                                                                static_cast<std::int32_t>(ignored.size())});
                            p.Put("DrawDebugType", std::uint8_t{0});
                            p.Put("bIgnoreSelf", true);
                        });
                        hit_ok = tr.Get<bool>("ReturnValue");
                        if (hit_ok) raw_hit = tr.Get<std::array<std::uint8_t, 264>>("OutHit");
                    } else if (mode == 3 || mode == 4) {
                        const auto tr = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingleByProfile", kismet, [&](Parameters& p) {
                            p.Put("WorldContextObject", world);
                            p.Put("Start", start);
                            p.Put("End", end);
                            p.Put("ProfileName", mode == 3 ? pawn_profile : blockall_profile);
                            p.Put("bTraceComplex", trace_complex);
                            p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(ignored.data()),
                                                                static_cast<std::int32_t>(ignored.size()),
                                                                static_cast<std::int32_t>(ignored.size())});
                            p.Put("DrawDebugType", std::uint8_t{0});
                            p.Put("bIgnoreSelf", true);
                        });
                        hit_ok = tr.Get<bool>("ReturnValue");
                        if (hit_ok) raw_hit = tr.Get<std::array<std::uint8_t, 264>>("OutHit");
                    } else {
                        const auto tr = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingle", kismet, [&](Parameters& p) {
                            p.Put("WorldContextObject", world);
                            p.Put("Start", start);
                            p.Put("End", end);
                            p.Put("TraceChannel", static_cast<std::uint8_t>(mode == 1 ? 1 : 0));
                            p.Put("bTraceComplex", trace_complex);
                            p.Put("ActorsToIgnore", NativeArray{reinterpret_cast<Address>(ignored.data()),
                                                                static_cast<std::int32_t>(ignored.size()),
                                                                static_cast<std::int32_t>(ignored.size())});
                            p.Put("DrawDebugType", std::uint8_t{0});
                            p.Put("bIgnoreSelf", true);
                        });
                        hit_ok = tr.Get<bool>("ReturnValue");
                        if (hit_ok) raw_hit = tr.Get<std::array<std::uint8_t, 264>>("OutHit");
                    }
                } catch (...) { break; }
                if (!hit_ok) break;

                Address actor{}, comp{};
                float dist{};
                bool init_overlap{};
                std::int32_t hit_item{-1};
                Vector impact{};
                std::string bone;
                try {
                    const auto broken = Call("/Script/Engine.GameplayStatics:BreakHitResult", statics, [&](Parameters& p) {
                        p.Put("Hit", raw_hit);
                    });
                    actor = broken.Get<Address>("HitActor");
                    comp = broken.Get<Address>("HitComponent");
                    dist = broken.Get<float>("Distance");
                    init_overlap = broken.Get<bool>("bInitialOverlap");
                    hit_item = broken.Get<std::int32_t>("HitItem");
                    impact = broken.Get<Vector>("ImpactPoint");
                    try {
                        const auto bn = broken.Get<NativeName>("BoneName");
                        if (bn[0] || bn[1]) {
                            const auto s = FormatName(bn);
                            if (s != "None") bone = s;
                        }
                    } catch (...) {}
                    if (!actor && comp && ok_owner) {
                        try { actor = Call("/Script/Engine.ActorComponent:GetOwner", comp).Get<Address>("ReturnValue"); } catch (...) {}
                    }
                } catch (...) { break; }

                if (!actor && !comp) {
                    if (dist > 1.0f) {
                        if (!res.fastgeo_hit || dist < res.fastgeo_distance) res.fastgeo_distance = dist;
                        res.fastgeo_hit = true;
                    }
                    break;
                }
                const bool is_landscape = actor && IsA(actor, "LandscapeProxy");
                if (is_landscape && dist > 1.0f) terrain_limit = std::min(terrain_limit, dist);
                record_hit(actor, comp, std::isfinite(dist) ? static_cast<double>(dist) : 0.0, hit_item, bone, impact, init_overlap);
                if (is_landscape || !actor) break;
                if (std::find(ignored.begin(), ignored.end(), actor) != ignored.end()) break;
                ignored.push_back(actor);
            }
        };

        // Match CreativeMode: run BOTH simple collision (meshes without cooked complex TriMesh) AND complex collision passes!
        for (const auto [mode, complex] : std::array<std::pair<int, bool>, 7>{
            {{3, false}, {0, false}, {1, false}, {2, false}, {4, false}, {3, true}, {1, true}}}) {
            run_pass(mode, complex);
        }

        // Fast fallback for visible NoCollision StaticMeshComponents (decorative props, visual SnappyRoad meshes):
        // always run on explicit click/capture, or on hover when physics passes found no visible Tier-0 hit.
        const bool has_tier0_phys = std::any_of(res.hits.begin(), res.hits.end(), [](const WorldPickHit& h) { return !h.is_volume; });
        if ((include_obb_fallback || !has_tier0_phys) &&
            ok_all_actors && ok_comps_by_cls && ok_bounds && ok_local_bounds && ok_comp_tf && FreeFn()) {
            const auto actor_cls = Find("/Script/Engine.Actor");
            const auto smc_cls = Find("/Script/Engine.StaticMeshComponent");
            if (actor_cls && smc_cls) {
                struct ArrayGuard {
                    Address fn{};
                    NativeArray arr{};
                    ~ArrayGuard() { if (arr.data && fn) FreeNativeMemory(fn, arr.data); }
                };
                ArrayGuard actors_guard{FreeFn()};
                try {
                    actors_guard.arr = Call("/Script/Engine.GameplayStatics:GetAllActorsOfClass", statics, [&](Parameters& p) {
                        p.Put("WorldContextObject", world);
                        p.Put("ActorClass", actor_cls);
                    }).Get<NativeArray>("OutActors");
                } catch (...) {}
                const double search_limit = std::clamp(terrain_limit < 1e20f ? static_cast<double>(terrain_limit) + 40.0 : 12000.0, 10.0, 12000.0);
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
                const auto count = std::max<std::int32_t>(0, actors_guard.arr.count);
                for (std::int32_t i = 0; i < count; ++i) {
                    if ((i & 255) == 0 && i > 0 && std::chrono::steady_clock::now() >= deadline) break;
                    Address actor{};
                    try { actor = Read<Address>(actors_guard.arr.data + static_cast<std::size_t>(i) * sizeof(Address)); } catch (...) { continue; }
                    if (!actor || IsA(actor, "Volume") || IsA(actor, "Brush") || IsA(actor, "LandscapeProxy") ||
                        IsA(actor, "WorldPartitionHLOD") || IsA(actor, "OnlyCollisionStaticMeshActor") ||
                        IsA(actor, "OnlyCollisionRoadWorldPartitionActor")) continue;
                    Vector origin{}, extent{};
                    try {
                        const auto bres = Call("/Script/Engine.Actor:GetActorBounds", actor, [&](Parameters& p) {
                            p.Put("bOnlyCollidingComponents", false);
                            p.Put("bIncludeFromChildActors", true);
                        });
                        origin = bres.Get<Vector>("Origin");
                        extent = bres.Get<Vector>("BoxExtent");
                    } catch (...) { continue; }
                    if (!Finite(origin) || !Finite(extent) || (extent[0] <= 0.5 && extent[1] <= 0.5 && extent[2] <= 0.5)) continue;
                    double a_en{}, a_ex{};
                    if (!RayIntersectsAABB(start, dir, {origin[0] - extent[0], origin[1] - extent[1], origin[2] - extent[2]},
                                           {origin[0] + extent[0], origin[1] + extent[1], origin[2] + extent[2]},
                                           search_limit, a_en, a_ex)) continue;
                    ArrayGuard comps_guard{FreeFn()};
                    try {
                        comps_guard.arr = Call("/Script/Engine.Actor:K2_GetComponentsByClass", actor, [&](Parameters& p) {
                            p.Put("ComponentClass", smc_cls);
                        }).Get<NativeArray>("ReturnValue");
                    } catch (...) { continue; }
                    const auto cc = std::min<std::int32_t>(std::max<std::int32_t>(0, comps_guard.arr.count), 32);
                    for (std::int32_t ci = 0; ci < cc; ++ci) {
                        Address comp{};
                        try { comp = Read<Address>(comps_guard.arr.data + static_cast<std::size_t>(ci) * sizeof(Address)); } catch (...) { continue; }
                        if (!comp || IsA(comp, "HLODInstancedStaticMeshComponent") || IsA(comp, "InstancedStaticMeshComponent")) continue;
                        if (ok_comp_col) {
                            try { if (Call("/Script/Engine.PrimitiveComponent:GetCollisionEnabled", comp).Get<std::uint8_t>("ReturnValue") != 0) continue; } catch (...) {}
                        }
                        if (ok_comp_vis) {
                            try { if (!Call("/Script/Engine.SceneComponent:IsVisible", comp).Get<bool>("ReturnValue")) continue; } catch (...) {}
                        }
                        try {
                            const auto tf = Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld", comp).Get<Transform>("ReturnValue");
                            const auto lb = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", comp);
                            const auto lo = lb.Get<Vector>("Min"), hi_v = lb.Get<Vector>("Max");
                            if (!Finite(tf.translation) || !Finite(tf.scale) || !Finite(lo) || !Finite(hi_v)) continue;
                            double t_en{}, t_ex{};
                            if (RayIntersectsOBB(start, dir, tf, lo, hi_v, search_limit, t_en, t_ex) && t_en > 1.0) {
                                const Vector imp{start[0] + dir[0] * t_en, start[1] + dir[1] * t_en, start[2] + dir[2] * t_en};
                                record_hit(actor, comp, t_en, -1, {}, imp, false);
                            }
                        } catch (...) {}
                    }
                }
            }
        }

        if (terrain_limit < 1e20f) {
            std::erase_if(res.hits, [&](const WorldPickHit& h) { return !h.is_volume && h.distance > static_cast<double>(terrain_limit) + 30.0; });
        }

        std::sort(res.hits.begin(), res.hits.end(), [](const WorldPickHit& a, const WorldPickHit& b) {
            if (a.is_volume != b.is_volume) return !a.is_volume;
            if (std::abs(a.distance - b.distance) > 0.5) return a.distance < b.distance;
            if (a.actor_index != b.actor_index) return a.actor_index < b.actor_index;
            return a.comp_index < b.comp_index;
        });
        if (filter_junk && !res.hits.empty()) {
            const bool has_primary = !res.hits.front().is_volume;
            if (has_primary) {
                const double cutoff = res.hits.front().distance + 400.0;
                std::erase_if(res.hits, [&](const WorldPickHit& h) { return h.is_volume || h.distance > cutoff; });
            }
            if (res.hits.size() > 6) res.hits.resize(6);
        } else if (res.hits.size() > 32) {
            res.hits.resize(32);
        }

        // Compute exact 3D world-space corners (rotated OBB for StaticMesh/ISM components, AABB fallback for other actors)
        // so AHUD::Project renders pixel-accurate wireframes on every frame with zero lag and zero DPI drift.
        const std::size_t box_limit = std::min<std::size_t>(res.hits.size(), 10);
        for (std::size_t hi = 0; hi < box_limit; ++hi) {
            auto& h = res.hits[hi];
            // 1) Exact rotated OBB via StaticMeshComponent / InstancedStaticMeshComponent
            if (ok_local_bounds && h.comp_index >= 0) {
                const auto cit = comp_addrs.find(h.comp_index);
                if (cit != comp_addrs.end() && cit->second && IsA(cit->second, "StaticMeshComponent")) {
                    try {
                        Transform tf{};
                        bool have_tf = false;
                        if (h.hit_item >= 0 && ok_ism_tf && IsA(cit->second, "InstancedStaticMeshComponent")) {
                            const auto ir = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceTransform", cit->second, [&](Parameters& p) {
                                p.Put("InstanceIndex", h.hit_item);
                                p.Put("bWorldSpace", true);
                            });
                            if (ir.Get<bool>("ReturnValue")) {
                                tf = ir.Get<Transform>("OutInstanceTransform");
                                have_tf = Finite(tf.translation) && Finite(tf.scale);
                            }
                        } else if (ok_comp_tf) {
                            tf = Call("/Script/Engine.SceneComponent:K2_GetComponentToWorld", cit->second).Get<Transform>("ReturnValue");
                            have_tf = Finite(tf.translation) && Finite(tf.scale);
                        }
                        if (have_tf) {
                            const auto lb = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds", cit->second);
                            const auto lo = lb.Get<Vector>("Min"), hi_v = lb.Get<Vector>("Max");
                            if (Finite(lo) && Finite(hi_v) &&
                                (hi_v[0] - lo[0] > 0.5 || hi_v[1] - lo[1] > 0.5 || hi_v[2] - lo[2] > 0.5)) {
                                for (std::size_t ci = 0; ci < 8; ++ci) {
                                    const Vector local{
                                        (ci & 1u) ? hi_v[0] : lo[0],
                                        (ci & 2u) ? hi_v[1] : lo[1],
                                        (ci & 4u) ? hi_v[2] : lo[2]
                                    };
                                    h.corners[ci] = TransformPoint(tf, local);
                                }
                                h.has_corners = true;
                            }
                        }
                    } catch (...) {}
                }
            }
            // 2) Fallback: Actor AABB via GetActorBounds
            if (!h.has_corners && ok_bounds && h.actor_index >= 0) {
                const auto ait = actor_addrs.find(h.actor_index);
                if (ait != actor_addrs.end() && ait->second) {
                    try {
                        const auto bres = Call("/Script/Engine.Actor:GetActorBounds", ait->second, [&](Parameters& p) {
                            p.Put("bOnlyCollidingComponents", false);
                            p.Put("bIncludeFromChildActors", true);
                        });
                        const auto origin = bres.Get<Vector>("Origin");
                        const auto extent = bres.Get<Vector>("BoxExtent");
                        if (Finite(origin) && Finite(extent) &&
                            (extent[0] > 0.5 || extent[1] > 0.5 || extent[2] > 0.5)) {
                            for (std::size_t ci = 0; ci < 8; ++ci) {
                                h.corners[ci] = {
                                    origin[0] + ((ci & 1u) ? extent[0] : -extent[0]),
                                    origin[1] + ((ci & 2u) ? extent[1] : -extent[1]),
                                    origin[2] + ((ci & 4u) ? extent[2] : -extent[2])
                                };
                            }
                            h.has_corners = true;
                        }
                    } catch (...) {}
                }
            }
        }
        return res;
    }

private:
    bool TryBindOptional(std::int8_t& state, const std::string& path, std::initializer_list<FieldSpec> specs) {
        if (state < 0) return false;
        try { Bind(path, specs); state = 1; return true; }
        catch (...) { state = -1; return false; }
    }
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback) const { throw std::runtime_error(l10n_.Text(key, fallback)); }
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback, std::string_view detail) const {
        const std::array args{detail};
        throw std::runtime_error(l10n_.Format(key, fallback, args));
    }
    std::string NameValue(NativeName value) const {
        std::array<char, 1024> bytes{};
        std::size_t size = bytes.size();
        if (names_.resolve_utf8(names_.user, value[0], bytes.data(), &size).code != 0 || !size || size > bytes.size())
            LocalizedStatus("error.name", "An engine object name could not be resolved");
        std::string name(bytes.data(), size - 1);
        if (value[1]) name += "_" + std::to_string(value[1] - 1);
        return name;
    }
    Address Rip(std::string_view name) const {
        const auto address = profile_.Address(name);
        const auto* selected = profile_.Selected(name);
        if (!address || !selected) LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        const auto& values = selected->values;
        const auto displacement = values.at("displacementOffset"), length = values.at("instructionSize");
        if (displacement > length || length - displacement < 4 || length > 16 || values.at("subtract") > 256)
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        return address + length + Read<std::int32_t>(address + displacement) - values.at("subtract");
    }

    const AnomalyCoreServiceV1& core_;
    const AnomalyUe5ObjectsServiceV1& objects_;
    const AnomalyUe5NamesServiceV1& names_;
    const AnomalyUe5FrameworkServiceV1& framework_;
    const anomaly::sdk::Localizer& l10n_;
    anomaly::sdk::ProfileSnapshot profile_;
    bool initialized_{};
    bool faulted_{};
    Address registry_{}, entry_{}, level_{};
    Field level_world_{};
    Handle active_world_{}, active_controller_{};
    std::int8_t is_valid_state_{}, str_to_name_state_{}, concat_str_state_{}, get_comps_by_class_state_{};
    std::int8_t ui_mouse_pos_state_{}, ui_visible_state_{}, ui_hovered_state_{}, ui_geom_state_{}, ui_to_local_state_{}, ui_local_size_state_{};
    std::int8_t ui_all_widgets_state_{}, ui_child_count_state_{}, ui_child_at_state_{};
    std::int8_t deproject_screen_state_{}, deproject_mouse_state_{}, actor_bounds_state_{};
    std::int8_t smc_local_bounds_state_{}, comp_to_world_state_{}, ism_get_tf_state_{};
    std::int8_t comp_visible_state_{}, comp_col_state_{}, get_all_actors_state_{};
    std::int8_t line_trace_state_{}, line_trace_objects_state_{}, line_trace_profile_state_{};
    std::int8_t break_hit_state_{}, get_owner_state_{}, get_pc_state_{};
    std::map<std::string, Function, std::less<>> functions_;
};
}
