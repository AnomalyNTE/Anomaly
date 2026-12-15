#pragma once
#include "model.hpp"
#include "gizmo.hpp"
#include "catalog_names.hpp"
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>
#include <chrono>
#include <atomic>
#include <cstring>
#include <initializer_list>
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
bool ReadU32Raw(Address address, std::uint32_t* out) noexcept;
bool ReadBytesRaw(Address address, void* out, std::size_t size) noexcept;
bool CollectObjectsByClassRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                              std::uint32_t chunk_size, std::uint32_t item_stride,
                              std::uint32_t object_offset, std::uint32_t class_offset,
                              Address target_class, Address* out, std::size_t capacity,
                              std::size_t* out_count) noexcept;
bool CollectObjectsByClassAndOutersRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                                       std::uint32_t chunk_size, std::uint32_t item_stride,
                                       std::uint32_t object_offset, std::uint32_t class_offset,
                                       std::uint32_t outer_offset, Address target_class,
                                       const Address* outers, std::size_t outer_count,
                                       Address* out, std::size_t capacity,
                                       std::size_t* out_count) noexcept;
bool ExportSharedNative(Address resource, Address* shared_handle) noexcept;
void CloseSharedNative(Address shared_handle) noexcept;
struct NativeArray { Address data{}; std::int32_t count{}, capacity{}; };
static_assert(sizeof(NativeArray) == 16);
using NativeName = std::array<std::uint32_t,2>;
enum class CaptureSource : std::uint8_t { FinalColorLDR = 2 };
enum class CaptureUnlitViewmode : std::uint8_t { Capture = 1 };
struct NativeAssetPath { NativeName package,asset; };
struct SoftAssetPath { NativeAssetPath asset; NativeArray subpath; };
struct SoftAssetReference { std::uint64_t weak{}; SoftAssetPath path; };
struct LatentAction { std::int32_t linkage{-1},uuid{}; NativeName function{}; Address target{}; };
static_assert(sizeof(SoftAssetPath) == 32 && sizeof(SoftAssetReference) == 40 && sizeof(LatentAction) == 24);
std::wstring NativeWide(std::string_view text);
std::string NativeUtf8(std::wstring_view text);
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
struct LiveItem {
    std::uint64_t id{};
    Item item;
    Handle actor{};
    Vector center{}, extent{};
    Vector local_anchor{}, anchor{};
    bool has_local_anchor{};
    bool has_collision_data{};
    std::array<Vector,8> corners{};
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
                            "fastgeo.DestroyRenderState.entry","fastgeo.Subobj.CreateRenderState.entry",
                            "fastgeo.SM.CreatePhysicsState.entry","fastgeo.SM.FinalizeCreatePhysicsState.entry",
                            "fastgeo.SM.DestroyPhysicsState.entry","fastgeo.FinalizeDestroyPhysicsState.entry",
                            "fastgeo.ISM.CreatePhysicsState.entry","fastgeo.ISM.FinalizeCreatePhysicsState.entry",
                            "fastgeo.ISM.DestroyPhysicsState.entry","fastgeo.SM.GetDynProps.entry","fastgeo.ISM.GetDynProps.entry"}))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        registry_ = Rip("ue5.GObjects");
        const auto* selected = profile_.Selected("ue5.ProcessEvent");
        if (!selected || !profile_.Address("ue5.ProcessEvent") || selected->values.at("entryOffset") != 5)
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        entry_ = profile_.Address("ue5.ProcessEvent") - selected->values.at("entryOffset");
        if (!profile_.MatchesEntry(&core_, "ue5.ProcessEvent.prologue", entry_, true))
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        // All offsets come from the package Profile. Structural constraints are
        // implementation contracts; there is no numeric layout fallback.
        if (Offset("objects.itemStride") < sizeof(Address) || !Offset("objects.chunkSize") ||
            Offset("objects.objectOffset") + sizeof(Address) > Offset("objects.itemStride") ||
            Offset("objects.serialOffset") + sizeof(std::uint32_t) > Offset("objects.itemStride"))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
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
    std::string Name(Address object) const { return NameValue(Member<std::array<std::uint32_t, 2>>(object, "object.name")); }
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
    UiPickResult PickUiWidgets() {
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
            try {
                if (Resolve(Pin(w)) != w) return;
            } catch (...) { return; }
            if (visited.insert(w).second) queue.push_back(w);
        };

        // Fast path: GetAllWidgetsOfClass returns only live UUserWidgets in the current UWorld (~0.2 ms),
        // then we walk each visible widget's WidgetTree and PanelWidget children.
        const auto world = World();
        if (ok_all && widget_lib && user_widget_cls && world) {
            try {
                const auto found = Call("/Script/UMG.WidgetBlueprintLibrary:GetAllWidgetsOfClass", widget_lib, [&](Parameters& p) {
                    p.Put("WorldContextObject", world);
                    p.Put("FoundWidgets", NativeArray{});
                    p.Put("WidgetClass", user_widget_cls);
                    p.Put("TopLevelOnly", false);
                }).Get<NativeArray>("FoundWidgets");
                if (found.data && found.count > 0 && found.count <= found.capacity && found.count <= 4096) {
                    for (int k = 0; k < found.count; ++k) {
                        try { enqueue(Read<Address>(found.data + static_cast<std::size_t>(k) * sizeof(Address))); } catch (...) {}
                    }
                }
                if (found.data && FreeFn()) FreeNativeMemory(FreeFn(), found.data);
            } catch (...) {}
        }

        // Fallback for offline tests or worlds without GetAllWidgetsOfClass: scan GObjects backwards
        // (runtime widgets live at high indices).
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
            try {
                visible = Call("/Script/UMG.Widget:IsVisible", obj).Get<bool>("ReturnValue");
            } catch (...) { continue; }
            if (!visible) continue;
            ++res.visible;

            // Expand UserWidget::WidgetTree -> RootWidget
            try {
                if (const auto tree = ObjectField(obj, "WidgetTree")) {
                    if (const auto root = ObjectField(tree, "RootWidget")) enqueue(root);
                }
            } catch (...) {}
            // Expand PanelWidget children (covers CanvasPanel, Box, Overlay, Border, Button, SizeBox, Switcher, etc.)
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
            if (!std::isfinite(local[0]) || !std::isfinite(local[1]) ||
                local[0] < 0.0 || local[1] < 0.0 || local[0] > wsize[0] || local[1] > wsize[1]) continue;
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
        if (res.hits.size() > 64) res.hits.resize(64);
        return res;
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
    std::uint64_t TickSequence() const {
        return framework_.tick_sequence ? framework_.tick_sequence(framework_.user) : 0;
    }
    Address FreeFn() const { return profile_.Address("ue5.FMemory.Free"); }
    // Include dynamically attached components that have no named actor property.
    void InspectComponents(Address actor, std::vector<Address>& components) {
        const auto free_fn = profile_.Address("ue5.FMemory.Free");
        if (!free_fn || !EnsureNativeEdit() || get_comps_by_class_state_ <= 0) return;
        const auto component_class = Find("/Script/Engine.ActorComponent");
        if (!component_class) return;
        const auto array = Call("/Script/Engine.Actor:K2_GetComponentsByClass",actor,[&](Parameters& p) {
            p.Put("ComponentClass",component_class);
        }).Get<NativeArray>("ReturnValue");
        if (!array.data) return;
        struct Release {
            Address fn, data;
            ~Release() { FreeNativeMemory(fn,data); }
        } release{free_fn,array.data};
        if (array.count < 0 || array.count > array.capacity) return;
        std::unordered_set<Address> seen(components.begin(),components.end());
        for (int i = 0; i < array.count; ++i) {
            const auto component = Read<Address>(array.data + i*sizeof(Address));
            if (component && seen.insert(component).second) components.push_back(component);
        }
    }
    std::string Path(Address object) const {
        std::string path = Name(object);
        auto outer = Member<Address>(object, "object.outer");
        for (unsigned depth = 0; outer && depth < 32; ++depth) {
            path = Name(outer) + "." + path; outer = Member<Address>(outer, "object.outer");
        }
        return outer ? std::string{} : path;
    }
    std::uint64_t ObjectsGeneration() const { return objects_.generation(objects_.user); }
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
        // Fast path: walk UClass::Children -> UField::Next using profile offsets.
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
        // Fallback for small offline test fixtures without a /Script/CoreUObject.Function entry.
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
        Parameters parameters(function, l10n_); fill(parameters);
        const auto target = Resolve(function.handle);
        std::string guard = faulted_ ? "previous-native-fault" : !framework_.is_game_thread(framework_.user) ? "game-thread" : "";
        if (guard.empty()) {
            const auto pinned = Pin(receiver);
            if (!pinned.id) guard = receiver ? "receiver-unregistered-"+std::to_string(Member<std::int32_t>(receiver,"object.internalIndex")) : "receiver-null";
            else if (!pinned.generation) guard = "receiver-generation";
            else if (!Resolve(pinned)) guard = "receiver-stale";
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
    Parameters Call(const std::string& path, Address receiver) { return Call(path, receiver, [](Parameters&) {}); }
    template<class T> void Set(Address object, const char* method, const char* argument, T value) {
        Call(std::string("/Script/Engine.") + method, object, [&](Parameters& p) { p.Put(argument, value); });
    }
    void Preflight() {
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
    bool MeshLoaded(std::string_view path) const { return Find(path) != 0; }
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
        ConfigureExposure(component);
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
    void ConfigureExposure(Address component) {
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
        // A fixed studio exposure must override the world's night/day volumes.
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
            return {0,Item{{},pose,false},Pin(actor)};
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
    void ConfigureSceneCapture(Address component,float fov) {
        SetNamed(component,"bCaptureEveryFrame","SetBoolPropertyByName",false);
        SetNamed(component,"bCaptureOnMovement","SetBoolPropertyByName",false);
        SetNamed(component,"bAlwaysPersistRenderingState","SetBoolPropertyByName",true);
        SetNamed(component,"bUseRayTracingIfEnabled","SetBoolPropertyByName",false);
        WriteProperty(component,{"PrimitiveRenderMode","EnumProperty|ByteProperty",1},std::uint8_t{1});
        WriteProperty(component,{"CaptureSource","EnumProperty|ByteProperty",1},CaptureSource::FinalColorLDR);
        WriteProperty(component,{"FOVAngle","FloatProperty",4},fov);
        WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},1.0f);
        WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},0.0f);
        // Engine show-flag names are runtime data. Screen HUDs and host ImGui
        // are never part of this scene view; in-world widgets are disabled too.
        const std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA"};
        std::array<ShowFlagSetting,std::size(hidden)> flags{};
        for (std::size_t i = 0; i < flags.size(); ++i) {
            const auto count = static_cast<std::int32_t>(hidden[i].size()+1);
            flags[i].name = {reinterpret_cast<Address>(hidden[i].data()),count,count};
        }
        Call("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",component,[&](Parameters& p) {
            p.Put("InShowFlagSettings",NativeArray{reinterpret_cast<Address>(flags.data()),
                static_cast<std::int32_t>(flags.size()),static_cast<std::int32_t>(flags.size())});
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
    void SetWorld(Handle world) { active_world_ = world; }
    Address World() const {
        const auto world = Resolve(active_world_);
        if (!world) LocalizedStatus("error.changed","The world changed; submit the action again");
        return world;
    }
    std::pair<Vector,Vector> DropPoint(Handle controller,Handle pawn,editor::Point screen,double distance) {
        const auto ray = Call("/Script/Engine.PlayerController:DeprojectScreenPositionToWorld",Resolve(controller),[&](Parameters& p) {
            p.Put("ScreenX",screen[0]); p.Put("ScreenY",screen[1]);
        });
        if (!ray.Get<bool>("ReturnValue")) LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        const auto start = ray.Get<Vector>("WorldLocation"), direction = ray.Get<Vector>("WorldDirection");
        const auto end = editor::geometry::Add(start,editor::geometry::Scale(direction,100000));
        std::array<Address,1> ignored{Resolve(pawn)};
        const auto hit = TraceRay(start,end,std::span<Address>(ignored.data(),ignored[0] ? 1 : 0));
        return hit.value_or(std::pair{editor::geometry::Add(start,editor::geometry::Scale(direction,distance)),Vector{0,0,1}});
    }
    std::optional<std::pair<Vector,Vector>> TraceRay(const Vector& start,const Vector& end,std::span<Address> ignored) {
        const auto trace = Call("/Script/Engine.KismetSystemLibrary:LineTraceSingle",Require("/Script/Engine.Default__KismetSystemLibrary"),[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("Start",start); p.Put("End",end); p.Put("TraceChannel",std::uint8_t{0});
            p.Put("bTraceComplex",true); p.Put("ActorsToIgnore",NativeArray{reinterpret_cast<Address>(ignored.data()),static_cast<std::int32_t>(ignored.size()),static_cast<std::int32_t>(ignored.size())});
            p.Put("DrawDebugType",std::uint8_t{0}); p.Put("bIgnoreSelf",true);
        });
        if (!trace.Get<bool>("ReturnValue")) return {};
        const auto hit = trace.Get<std::array<std::uint8_t,264>>("OutHit");
        const auto structure = Require("/Script/Engine.HitResult");
        const auto location = Property(structure,{"ImpactPoint","StructProperty",sizeof(Vector),"Vector_NetQuantize"});
        const auto normal = Property(structure,{"ImpactNormal","StructProperty",sizeof(Vector),"Vector_NetQuantizeNormal"});
        if (location.offset+sizeof(Vector) > hit.size() || normal.offset+sizeof(Vector) > hit.size())
            LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        Vector point{},up{}; std::memcpy(point.data(),hit.data()+location.offset,sizeof(Vector)); std::memcpy(up.data(),hit.data()+normal.offset,sizeof(Vector));
        if (!Finite(point) || !Finite(up)) LocalizedStatus("error.drop","The cursor could not be projected into the current world");
        return std::pair{point,up};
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
        const auto loaded = Find(path);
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
    LiveItem Spawn(const Item& item, std::uint64_t id, bool preview, bool probe_anchor = true) {
        if (!item.pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        Preflight();
        const auto mesh = LoadedMesh(item.asset);
        const bool skeletal = IsA(mesh, "SkeletalMesh");
        const bool has_collision_data = ObjectField(mesh, skeletal ? "PhysicsAsset" : "BodySetup") != 0;
        const auto type = Require(skeletal ? "/Script/Engine.SkeletalMeshActor" : "/Script/Engine.StaticMeshActor");
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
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
        try {
            // Engine-owned expiry survives plugin stop. No delegate or callback
            // into this DLL is ever installed on a generated actor.
            Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
            Set(actor, "Actor:SetReplicates", "bInReplicates", false);
            Set(actor, "Actor:SetReplicateMovement", "bInReplicateMovement", false);
            const auto body = ObjectField(actor, skeletal ? "SkeletalMeshComponent" : "StaticMeshComponent");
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
            LiveItem record{id, item, Pin(actor)};
            if (!item.custom_data.empty()) ApplyCustomDataToBody(body, item.custom_data);
            if (!record.actor.id) LocalizedStatus("error.spawn", "The engine could not create this object");
            record.has_collision_data = has_collision_data;
            Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
            Move(record, item.pose);
            if (probe_anchor && !skeletal && has_collision_data) ApplySurfaceAnchor(actor, body, record);
            if (!preview && item.hidden) ApplyHidden(actor, body, true, item.collision);
            else Collision(actor, body, item.collision && !preview);
            return record;
        } catch (...) {
            try { Call("/Script/Engine.Actor:K2_DestroyActor", actor); } catch (...) {}
            throw;
        }
    }
    bool ValidObject(Address object) {
        if (!object) return false;
        if (TryBindOptional(is_valid_state_, "/Script/Engine.KismetSystemLibrary:IsValid", {
                {"Object", "ObjectProperty", 8}, {"ReturnValue", "BoolProperty", 1}
            })) {
            return Call("/Script/Engine.KismetSystemLibrary:IsValid", Require("/Script/Engine.Default__KismetSystemLibrary"),
                [&](Parameters& p) { p.Put("Object", object); }).Get<bool>("ReturnValue");
        }
        return true;
    }
    bool ActorAlive(Handle handle) {
        const auto actor = Resolve(handle);
        return ValidObject(actor) && !Call("/Script/Engine.Actor:IsActorBeingDestroyed", actor).Get<bool>("ReturnValue");
    }
    bool Alive(const LiveItem& item) { return ActorAlive(item.actor); }
    void Destroy(const LiveItem& item) {
        if (const auto actor = Resolve(item.actor); actor && Alive(item)) Call("/Script/Engine.Actor:K2_DestroyActor", actor);
    }
    void Renew(const LiveItem& item) {
        Set(Resolve(item.actor), "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
    }
    void SetSceneSize(std::size_t count) { lease_seconds_ = std::max(LeaseSeconds,static_cast<float>(count)/1000); }
    void Move(LiveItem& item, const Pose& pose,bool update_bounds = true) {
        if (!pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto requested = PlacedTransform(item.item, pose);
        const auto moved = Call("/Script/Engine.Actor:K2_SetActorTransform", actor, [&](Parameters& p) {
            p.Put("NewTransform", requested); p.Put("bSweep", false); p.Put("bTeleport", true);
        }).Get<bool>("ReturnValue");
        const auto actual = Call("/Script/Engine.Actor:GetTransform", actor).Get<Transform>("ReturnValue");
        double quaternion_dot{};
        for (std::size_t i = 0; i < 4; ++i) quaternion_dot += requested.rotation[i] * actual.rotation[i];
        const auto reject = [&] {
            if (core_.log) {
                const auto vector = [](const Vector& v) { return std::to_string(v[0])+","+std::to_string(v[1])+","+std::to_string(v[2]); };
                const auto result = std::to_string(moved),position = vector(requested.translation),actual_position = vector(actual.translation),scale = vector(requested.scale),actual_scale = vector(actual.scale),rotation = std::to_string(quaternion_dot);
                const std::array args{std::string_view(item.item.asset),std::string_view(result),std::string_view(position),std::string_view(actual_position),std::string_view(scale),std::string_view(actual_scale),std::string_view(rotation)};
                core_.log(core_.user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,anomaly::sdk::StringView(l10n_.Format("diagnostic.transform","Transform check failed: asset={0}, moved={1}, position={2} -> {3}, scale={4} -> {5}, rotation dot={6}",args)));
            }
            LocalizedStatus("error.move", "The engine rejected this transform");
        };
        for (std::size_t axis = 0; axis < 3; ++axis)
            if (!std::isfinite(actual.translation[axis]) || !std::isfinite(actual.scale[axis]) ||
                std::abs(actual.translation[axis] - requested.translation[axis]) > 0.1 ||
                std::abs(actual.scale[axis] - requested.scale[axis]) > 0.001)
                reject();
        if (!std::isfinite(quaternion_dot) || std::abs(std::abs(quaternion_dot) - 1) > 0.0001)
            reject();
        item.item.pose = pose;
        if (!update_bounds) return;
        const auto bounds = Call("/Script/Engine.Actor:GetActorBounds", actor, [&](Parameters& p) {
            p.Put("bOnlyCollidingComponents", false); p.Put("bIncludeFromChildActors", false);
        });
        item.center = bounds.Get<Vector>("Origin"); item.extent = bounds.Get<Vector>("BoxExtent");
        if (IsA(actor,"StaticMeshActor")) {
            const auto body = ObjectField(actor,"StaticMeshComponent");
            const auto local = Call("/Script/Engine.StaticMeshComponent:GetLocalBounds",body);
            const auto minimum = local.Get<Vector>("Min"), maximum = local.Get<Vector>("Max");
            for (std::size_t i = 0; i < 8; ++i) {
                Vector point{};
                for (std::size_t axis = 0; axis < 3; ++axis) point[axis] = (i & (std::size_t{1} << axis)) ? maximum[axis] : minimum[axis];
                item.corners[i] = editor::TransformPoint(actual,point);
            }
        } else for (std::size_t i = 0; i < 8; ++i)
            for (std::size_t axis = 0; axis < 3; ++axis)
                item.corners[i][axis] = item.center[axis] + ((i & (std::size_t{1} << axis)) ? 1 : -1)*item.extent[axis];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            double low = item.corners[0][axis], high = low;
            for (const auto& point : item.corners) { low = std::min(low,point[axis]); high = std::max(high,point[axis]); }
            item.center[axis] = (low+high)/2; item.extent[axis] = (high-low)/2;
        }
        item.anchor = item.has_local_anchor ? editor::TransformPoint(actual, item.local_anchor) : item.center;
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
    bool SetCustomData(LiveItem& item, const std::vector<float>& data) {
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto body = ObjectField(actor, IsA(actor, "SkeletalMeshActor") ? "SkeletalMeshComponent" : "StaticMeshComponent");
        if (!body) return false;
        auto normalized = data;
        NormalizeCustomData(normalized);
        const auto prev_count = item.item.custom_data.size();
        if (!ApplyCustomDataToBody(body, normalized, prev_count)) return false;
        item.item.custom_data = std::move(normalized);
        return true;
    }
    void SetCollision(LiveItem& item, bool enabled) {
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto body = ObjectField(actor, IsA(actor, "SkeletalMeshActor") ? "SkeletalMeshComponent" : "StaticMeshComponent");
        Collision(actor, body, item.item.hidden ? false : enabled); item.item.collision = enabled;
    }
    void SetHidden(LiveItem& item, bool hidden) {
        const auto actor = Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale", "This placed object no longer exists");
        const auto body = ObjectField(actor, IsA(actor, "SkeletalMeshActor") ? "SkeletalMeshComponent" : "StaticMeshComponent");
        ApplyHidden(actor, body, hidden, item.item.collision);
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
    bool EnsureNativeEdit() {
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
        TryBindOptional(str_to_name_state_, "/Script/Engine.KismetStringLibrary:Conv_StringToName", {
            {"InString", "StrProperty", 16},
            {"ReturnValue", "NameProperty", sizeof(NativeName)}
        });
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
                        for (int i = 0; i < actors_guard.arr.count; ++i) {
                            const auto actor = Read<Address>(actors_guard.arr.data + i * sizeof(Address));
                            if (actor && !ignored_set.contains(actor)) cursor->owners.push_back(Pin(actor));
                        }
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
                        if (cursor && !cursor->initialized) {
                            cursor->owners.reserve(found_count);
                            for (std::size_t i = 0; i < found_count; ++i) cursor->owners.push_back(Pin(containers[i]));
                            cursor->initialized = true;
                            result.truncated = found_count == containers.size();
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
    void FastGeoRebuildRender(Address comp, const FastGeoVtable& vt, bool create) {
        if (!vt.render_valid) return;
        if (Read<Address>(comp + fg_.scene_proxy_offset) != 0) {
            InvokeVoid2(vt.destroy_render, comp, 0);
        }
        if (create) {
            InvokeVoid1(vt.create_render, comp + fg_.subobj_offset);
        }
    }
    void FastGeoDestroyPhysics(Address comp, const FastGeoVtable& vt) {
        if (!vt.physics_valid) return;
        if (Read<std::uint32_t>(comp + fg_.physics_state_offset) == fg_.physics_state_created) {
            InvokeVoid1(vt.destroy_phys, comp);
            InvokeVoid1(vt.fin_destroy_phys, comp);
        }
    }
    void FastGeoCreatePhysics(Address comp, const FastGeoVtable& vt) {
        if (!vt.physics_valid) return;
        if (Read<std::uint32_t>(comp + fg_.physics_state_offset) == 0) {
            InvokeVoid1(vt.create_phys, comp);
            InvokeVoid1(vt.fin_create_phys, comp);
        }
    }
    struct FastGeoField {
        Address address;
        const void* value;
        std::size_t size;
    };
    void WriteFastGeoFields(std::initializer_list<FastGeoField> fields) {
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
            edit.pose = pose;
            edit.center = updated.center;
            edit.extent = updated.extent;
            edit.anchor = updated.anchor;
            edit.corners = updated.corners;
            FastGeoRebuildRender(comp, *vt, !edit.hidden);
            if (rebuild_physics && edit.fastgeo_has_physics) {
                FastGeoDestroyPhysics(comp, *vt);
                if (!edit.hidden) FastGeoCreatePhysics(comp, *vt);
            }
        } else {
            const auto inv_parent = editor::InvertAffineMatrix(editor::TransformToMatrix(edit.fastgeo_comp_tf));
            if (!inv_parent) return;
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
            if (!inv_parent) return;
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
    Handle active_world_{};
    bool faulted_{};
    std::int8_t closest_point_state_{}, line_trace_component_state_{}, hidden_state_{}, visibility_state_{};
    std::int8_t view_target_set_state_{}, view_target_get_state_{}, view_target_get_pc_state_{}, set_bool_prop_state_{};
    std::int8_t break_hit_state_{}, comp_get_tf_state_{}, comp_set_tf_state_{}, get_col_state_{}, get_owner_state_{}, ism_get_tf_state_{}, ism_upd_tf_state_{};
    std::int8_t trace_objects_state_{}, get_comp_by_class_state_{}, static_mesh_bounds_state_{}, is_visible_state_{}, actor_owner_state_{}, trace_profile_state_{}, str_to_name_state_{}, concat_str_state_{};
    std::int8_t get_all_actors_state_{}, get_comps_by_class_state_{}, ism_count_state_{}, ism_overlap_sphere_state_{};
    std::int8_t cpd_set_state_{}, ism_set_cd_state_{}, is_valid_state_{};
    std::int8_t ui_mouse_pos_state_{}, ui_visible_state_{}, ui_hovered_state_{}, ui_geom_state_{}, ui_to_local_state_{}, ui_local_size_state_{};
    std::int8_t ui_all_widgets_state_{}, ui_child_count_state_{}, ui_child_at_state_{};
    bool native_fields_cached_{}, has_actor_hidden_{}, has_actor_root_{}, has_comp_hidden_{}, has_smc_mesh_{};
    Field actor_hidden_field_{}, actor_root_field_{}, comp_hidden_field_{}, smc_mesh_field_{};
    std::unordered_map<std::string, std::optional<Vector>> surface_anchors_;
    std::map<std::string, Function, std::less<>> functions_;
};
}
