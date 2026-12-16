#ifndef _WINDOWS_
#include <Windows.h>
#endif
#include "backend.hpp"
#include "plugins/common/creative_selection.hpp"
#include <anomaly/sdk/config_save_queue.hpp>
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/services/mcp.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <array>
#include <set>
#include <unordered_map>
#include <optional>
#include <cmath>

namespace object_inspector {
bool InvokeNative(Address entry, Address receiver, Address function, void* parameters, std::uint32_t* fault_code) noexcept {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(entry)(
            reinterpret_cast<void*>(receiver), reinterpret_cast<void*>(function), parameters);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (fault_code) *fault_code = GetExceptionCode();
        return false;
    }
}
bool WriteNativeBytes(Address destination, const void* source, std::size_t size) noexcept {
    if (!destination || !source || !size) return false;
    __try { std::memcpy(reinterpret_cast<void*>(destination), source, size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ReadU32Raw(Address address, std::uint32_t* out) noexcept {
    if (!address || !out) return false;
    __try { *out = *reinterpret_cast<const std::uint32_t*>(address); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ReadBytesRaw(Address address, void* out, std::size_t size) noexcept {
    if (!address || !out || !size) return false;
    __try { std::memcpy(out, reinterpret_cast<const void*>(address), size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CollectObjectsByClassAndOutersRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                                       std::uint32_t chunk_size, std::uint32_t item_stride,
                                       std::uint32_t object_offset, std::uint32_t class_offset,
                                       std::uint32_t outer_offset, Address target_class,
                                       const Address* outers, std::size_t outer_count,
                                       Address* out, std::size_t capacity,
                                       std::size_t* out_count) noexcept {
    if (!chunks || !chunk_size || !item_stride || !target_class || !outers || !outer_count || !out || !capacity)
        return false;
    std::size_t written{};
    __try {
        for (std::uint32_t ci = 0; ci < chunk_count && written < capacity; ++ci) {
            const auto chunk = *reinterpret_cast<const Address*>(chunks + static_cast<std::size_t>(ci) * sizeof(Address));
            if (!chunk) continue;
            const std::uint32_t base = ci * chunk_size;
            const std::uint32_t limit = count > base ? (count - base < chunk_size ? count - base : chunk_size) : 0u;
            for (std::uint32_t j = 0; j < limit; ++j) {
                const auto obj = *reinterpret_cast<const Address*>(chunk + static_cast<std::size_t>(j) * item_stride + object_offset);
                if (!obj) continue;
                if (*reinterpret_cast<const Address*>(obj + class_offset) != target_class) continue;
                const auto outer = *reinterpret_cast<const Address*>(obj + outer_offset);
                for (std::size_t oi = 0; oi < outer_count; ++oi) {
                    if (outer == outers[oi]) {
                        if (written < capacity) out[written++] = obj;
                        break;
                    }
                }
                if (written >= capacity) break;
            }
        }
        if (out_count) *out_count = written;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (out_count) *out_count = written;
        return false;
    }
}
bool FreeNativeMemory(Address free_memory, Address allocation) noexcept {
    if (!allocation) return true;
    if (!free_memory) return false;
    __try { reinterpret_cast<void(__fastcall*)(Address)>(free_memory)(allocation); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
std::wstring NativeWide(std::string_view text) {
    const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (!size) return {};
    std::wstring value(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), value.data(), size);
    return value;
}
std::string NativeUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const auto size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string value(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), value.data(), size, nullptr, nullptr);
    return value;
}
}

namespace {
using namespace anomaly::sdk;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
template<class T> const T* Query(const AnomalyHostApiV1* host, const char* id, std::size_t minimum = sizeof(T)) {
    const auto* table = Host(host).Query<T>(id).get();
    return table && table->struct_size >= minimum ? table : nullptr;
}
constexpr std::string_view SettingsId = "object-inspector";
constexpr std::size_t MaxPinnedProperties = 64;
constexpr std::size_t MaxOpenTabs = 12;
constexpr int FirstOpenTabMode = 4;

struct Row { std::string name, type, value, meta; Json raw; };
struct ArgSpec {
    std::string name, type;
    bool is_out{};
    std::vector<std::pair<std::string, std::string>> sub_fields;
    std::vector<std::pair<std::int64_t, std::string>> enum_options;
};
struct Method {
    std::string name, owner, ret, params;
    bool native{}, callable{};
    std::vector<ArgSpec> args;
};
struct OutValue {
    std::string name, type, value;
    std::uint64_t token{};
    std::string obj_name, obj_type;
};
struct RetArrayItem {
    int index{};
    std::string type, value;
    std::uint64_t token{};
};
struct InvokeResult {
    bool present{}, ok{}, has_ret_object{}, has_ret_array{};
    std::string method, value, error;
    std::uint32_t fault{};
    std::uint64_t ret_token{};
    std::int32_t ret_index{-1};
    std::string ret_name, ret_type, ret_full_path, ret_outer;
    std::vector<Row> ret_preview;
    int ret_array_count{};
    std::string ret_array_elem_type;
    std::vector<RetArrayItem> ret_array_items;
    std::vector<OutValue> outs;
};
struct TrailHop { std::string prop, name, type; };
struct RefView {
    bool present{}, broken{}, is_struct{}, is_array{};
    std::string name, type, full_path, from_invoke, elem_type, container_kind{"array"};
    std::size_t array_page{}, array_pages{1}, array_count{};
    std::vector<TrailHop> trail;
    std::vector<Row> rows;
    std::vector<Method> methods;
};
struct ChangeRecord {
    std::string previous;
    Clock::time_point highlight_until{};
};
struct ArgDraft {
    std::string name, type, elem_type;
    bool is_out{}, is_array_arg{};
    int b{};
    double s{};
    std::array<double, 4> v{};
    std::array<float, 4> col{1.0f, 1.0f, 1.0f, 1.0f};
    char text[256]{};
    std::uint64_t obj_token{};
    std::vector<ArgDraft> sub_args;
    std::vector<std::pair<std::int64_t, std::string>> enum_options;
};
struct SearchItem {
    std::int32_t index{-1};
    std::string name, type, outer;
    bool cdo{};
};
struct SearchResult {
    std::vector<SearchItem> items;
    std::size_t page{};
    bool has_more{};
};
struct OpenedObject {
    bool ok{}, clipboard{}, reuse_pick_tab{};
    std::uint64_t token{};
    std::string name, type, full_path, open_method;
};
struct ClipboardEntry {
    bool has_value{}, is_object{};
    std::uint64_t obj_token{};
    std::string type, label;
    Json raw_value;
};
struct HookRuleView {
    std::uint64_t id{}, hits{};
    std::int32_t object_index{-1};
    std::string owner, method, object_label;
};
struct HookArgValue {
    std::string name, type, raw;
    std::uint64_t token{};
};
struct HookEventView {
    std::uint64_t seq{}, tick{};
    std::int32_t object_index{-1};
    std::string object, type, method, args;
    std::vector<HookArgValue> arg_values;
};
struct ObjectMeta {
    bool present{};
    std::int32_t index{-1}, outer_index{-1}, class_index{-1};
    std::string outer_name;
    std::vector<std::pair<std::string, std::int32_t>> super_chain;
};
struct HookSnapshot {
    bool available{}, paused{}, ignore_tick{true};
    std::vector<HookRuleView> rules;
    std::vector<HookEventView> events;
};
struct UiPickItem {
    std::int32_t index{-1};
    std::string name, type, outer;
    int width{}, height{};
    bool hovered{};
};
struct UiPickSnapshot {
    bool available{};
    double mouse_x{}, mouse_y{};
    int scanned{}, visible{};
    std::vector<UiPickItem> items;
};
struct WorldPickItem {
    std::int32_t actor_index{-1}, comp_index{-1}, hit_item{-1};
    std::string actor_name, actor_type, actor_outer;
    std::string comp_name, comp_type, bone_name;
    double distance{};
    std::array<double, 3> impact{};
    bool is_volume{};
    bool has_corners{};
    std::array<std::array<double, 3>, 8> corners{};
};
struct WireframeTarget {
    bool has_corners{};
    std::array<std::array<double, 3>, 8> corners{};
    bool has_impact{};
    std::array<double, 3> impact{};
};
struct ProjectedWireframe {
    bool has_box{};
    std::array<std::array<float, 2>, 8> pts{};
    std::array<bool, 8> vis{};
    bool has_impact{};
    std::array<float, 2> impact{};
};
struct WorldPickSnapshot {
    bool available{}, fastgeo_hit{};
    double fastgeo_dist{};
    float screen_x{}, screen_y{};
    std::vector<WorldPickItem> items;
};
struct OpenTab {
    std::uint64_t token{};
    bool pick_slot{};
    std::string title, type;
    std::string selected;
    std::size_t page{}, array_page{}, prop_page{}, method_page{};
    int tab{};
    std::vector<std::string> ref_path;
};
struct Node { std::string name, type; std::vector<Row> rows; int parent{-1}; bool loaded{true}; };
struct Snapshot {
    std::string state, asset, tab{"properties"};
    bool truncated{}, busy{}, cycle{}, oversize{}, methods_truncated{};
    std::size_t page{}, pages{1};
    std::size_t prop_page{}, prop_pages{1}, prop_total{};
    std::size_t method_page{}, method_pages{1}, method_total{};
    std::string filter;
    bool own_only{}, callable_only{}, pinned_only{};
    Json target, controls;
    std::uint64_t revision{};
    std::uint64_t invoke_token{}, object_token{};
    std::int32_t actor_index{-1}, component_index{-1};
    std::vector<std::string> path;
    std::vector<Node> nodes;
    std::vector<Method> methods;
    std::unordered_map<std::string, std::string> modified_props;
    InvokeResult invoke;
    RefView ref;
    ObjectMeta object_meta;
    std::string enum_prop;
    std::vector<std::pair<std::int64_t, std::string>> enum_options;
};
struct McpActivityItem {
    std::uint64_t seq{};
    std::string kind;
    std::uint64_t token{};
    std::string object_name;
    std::string object_type;
    std::string node;
    std::vector<std::string> ref_path;
    std::string focus_prop;
    std::string focus_method;
    std::string summary;
    bool ok{};
};
struct McpActivitySnapshot {
    std::vector<McpActivityItem> items;
};
struct UiFocusTab {
    std::uint64_t token{};
    std::string title;
    std::string type;
    bool pick_slot{};
};
struct UiFocusState {
    int active_mode{};
    std::uint64_t object_token{};
    std::string name;
    std::string type;
    std::string node;
    std::vector<std::string> ref_path;
    int tab{};
    std::vector<UiFocusTab> open_tabs;
};

struct Inspector {
    const AnomalyHostApiV1* host{};
    Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5ObjectsServiceV1* ue_objects{};
    const AnomalyUe5NamesServiceV1* ue_names{};
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyUe5AhudServiceV1* ahud{};
    AnomalyGenerationHandleV1 ahud_sub{};
    const AnomalyNteSessionServiceV1* nte_session{};
    const AnomalyNtePlayerServiceV1* nte_player{};
    const AnomalyInputServiceV1* input{};
    const AnomalyIpcServiceV1* ipc{};
    const AnomalyWindowServiceV1* windows{};
    AnomalyGenerationHandleV1 window{}, schema{};
    anomaly::sdk::ConfigSaveQueue saves;
    object_inspector::backend::BackendContext backend;
    std::atomic<bool> active{};
    AnomalyGenerationHandleV1 active_world{}, active_controller{};
    std::mutex req_mutex;
    std::deque<Json> local_requests;
    std::mutex bridge_mutex;
    Json last_bridge;
    Json pending_bridge_query;
    std::atomic<bool> bridge_available{false};
    std::atomic<std::int64_t> bridge_retry_after_ms{0};
    std::atomic<float> last_mouse_x{0.0f}, last_mouse_y{0.0f};
    std::atomic<bool> has_mouse_pos{false};
    char filter[128]{}, type_filter[96]{};
    char search_query[128]{}, search_class[96]{}, hook_filter[128]{}, ui_pick_filter[128]{};
    bool search_world_mode{};
    int search_cdo_only{};
    std::int32_t search_outer_index{-1};
    std::string search_outer_label;
    std::size_t search_page{};
    int pick_submode{}; // 0 = 3D World, 1 = UMG UI
    int pick_filter_junk{1};
    bool ui_picking{};
    bool ui_freeze_down{};
    bool pick_prev_lmb{}, pick_prev_rmb{}, pick_prev_esc{};
    std::size_t pick_cycle_index{};
    float pick_cycle_x{-10000.0f}, pick_cycle_y{-10000.0f};
    Clock::time_point pick_cycle_until{};
    Clock::time_point ui_pick_next{};
    int active_mode{}; // 0 = Selection, 1 = Search/World, 2 = Hooks, 3 = Mouse Picker, 4+ = open_tabs[mode - 4]
    std::vector<OpenTab> open_tabs;
    std::set<std::string> collapsed;
    std::vector<std::string> pinned;
    int pinned_only{};
    int changed_only{};
    int own_methods_only{};
    int callable_only{};
    int hook_object_only{1};
    int tab{};
    std::uint64_t invoke_token{};
    std::size_t array_page{}, prop_page{}, method_page{};
    std::vector<std::string> ref_path;
    std::string watch_scope;
    std::uint64_t watch_seq{};
    std::unordered_map<std::string, std::string> watch_values;
    std::unordered_map<std::string, ChangeRecord> changed_rows;
    std::string edit_prop, edit_prop_type;
    std::uint64_t edit_prop_rev{};
    double edit_prop_scalar{};
    std::array<double, 4> edit_prop_vec{};
    std::array<float, 4> edit_prop_color{1.0f, 1.0f, 1.0f, 1.0f};
    char edit_prop_text[512]{};
    std::uint64_t edit_prop_obj_token{};
    std::string edit_enum_prop;
    std::vector<std::pair<std::int64_t, std::string>> edit_enum_options;
    int edit_enum_flags{};
    ClipboardEntry clipboard;
    std::string invoke_owner, invoke_method, invoke_ret;
    std::vector<ArgDraft> invoke_args;
    std::string pending_prefill_method;
    std::vector<HookArgValue> pending_prefill_args;
    std::uint64_t last_invoke_seq{};
    InvokeResult last_invoke;
    Json target, baseline;
    std::string field;
    int slot{};
    std::array<double,3> draft{};
    std::uint64_t draft_revision{};
    std::atomic<int> result{};
    int feedback{};
    Clock::time_point until{};
    int live{1};
    Clock::time_point next{};
    std::atomic<bool> pending{};
    std::atomic<std::uint64_t> snapshot_seq{};
    std::atomic<std::shared_ptr<const Snapshot>> snapshot;
    std::atomic<std::shared_ptr<const SearchResult>> search_result;
    std::atomic<std::shared_ptr<const SearchResult>> world_result;
    std::atomic<std::shared_ptr<const OpenedObject>> opened_result;
    std::atomic<std::shared_ptr<const HookSnapshot>> hook_result;
    std::atomic<std::shared_ptr<const UiPickSnapshot>> ui_pick_result;
    std::atomic<std::shared_ptr<const WorldPickSnapshot>> world_pick_result;
    std::atomic<std::shared_ptr<const WireframeTarget>> wireframe_target;
    std::atomic<std::shared_ptr<const ProjectedWireframe>> projected_wireframe;
    std::optional<Json> queued_action;
    std::string selected;
    std::size_t page{};
    OpenTab selection_state;
    std::unique_ptr<class InspectorMcp> mcp;
    std::atomic<bool> mcp_available{false};
    std::atomic<bool> mcp_write_enabled{false};
    std::atomic<std::shared_ptr<const McpActivitySnapshot>> mcp_activity;
    std::atomic<std::shared_ptr<const UiFocusState>> ui_focus;
    std::atomic<std::uint64_t> mcp_activity_seq{0};
    std::atomic<std::uint64_t> mcp_activity_cleared_seq{0};
    std::uint64_t seen_mcp_activity_seq{0};
    bool mcp_activity_expanded{false};
    ~Inspector();
};

std::string RowKey(const Row& row) { return row.name + "\x1f" + row.type; }
bool CopyTextToSystemClipboard(std::string_view utf8) noexcept {
    if (utf8.empty()) return false;
    const int wlen = ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) return false;
    const SIZE_T bytes = static_cast<SIZE_T>(wlen + 1) * sizeof(wchar_t);
    HGLOBAL hmem = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hmem) return false;
    auto* dst = static_cast<wchar_t*>(::GlobalLock(hmem));
    if (!dst) { ::GlobalFree(hmem); return false; }
    ::MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), dst, wlen);
    dst[wlen] = L'\0';
    ::GlobalUnlock(hmem);
    if (!::OpenClipboard(nullptr)) { ::GlobalFree(hmem); return false; }
    ::EmptyClipboard();
    if (!::SetClipboardData(CF_UNICODETEXT, hmem)) {
        ::CloseClipboard();
        ::GlobalFree(hmem);
        return false;
    }
    ::CloseClipboard();
    return true;
}
void ApplyPrefillToArg(ArgDraft& d, const HookArgValue& cap) {
    if (d.type == "bool") {
        d.b = (cap.raw == "true" || cap.raw == "1") ? 1 : 0;
    } else if (d.type == "int32" || d.type == "uint8" || d.type == "int8" || d.type == "int16" ||
               d.type == "uint16" || d.type == "uint32" || d.type == "float" || d.type == "double" || d.type == "Enum") {
        char* end{};
        const double v = std::strtod(cap.raw.c_str(), &end);
        if (end != cap.raw.c_str() && std::isfinite(v)) d.s = v;
    } else if (d.type == "FName" || d.type == "FString" || d.type == "int64" || d.type == "uint64") {
        const auto len = std::min(cap.raw.size(), sizeof(d.text) - 1);
        std::copy_n(cap.raw.data(), len, d.text);
        d.text[len] = '\0';
    } else if (d.type == "UObject*" || d.type == "UClass*" || d.type == "WeakObject") {
        d.obj_token = cap.token;
        if (d.type == "UClass*" && !cap.raw.empty()) {
            const auto len = std::min(cap.raw.size(), sizeof(d.text) - 1);
            std::copy_n(cap.raw.data(), len, d.text);
            d.text[len] = '\0';
        }
    } else if (d.type == "Vector" || d.type == "Rotator" || d.type == "IntVector" ||
               d.type == "Vector2D" || d.type == "IntPoint" || d.type == "Quat" || d.type == "Vector4" ||
               d.type == "LinearColor" || d.type == "Color") {
        try {
            const auto j = Json::parse(cap.raw);
            if (j.is_array()) {
                if (d.type == "LinearColor" || d.type == "Color") {
                    for (std::size_t k = 0; k < std::min<std::size_t>(4, j.size()); ++k)
                        if (j[k].is_number()) d.col[k] = j[k].get<float>();
                } else {
                    for (std::size_t k = 0; k < std::min<std::size_t>(4, j.size()); ++k)
                        if (j[k].is_number()) d.v[k] = j[k].get<double>();
                }
            }
        } catch (...) {}
    }
}
bool IsPinned(const Inspector& c, std::string_view name) {
    return std::find(c.pinned.begin(), c.pinned.end(), name) != c.pinned.end();
}
bool TogglePin(Inspector& c, const std::string& name) {
    const auto it = std::find(c.pinned.begin(), c.pinned.end(), name);
    if (it != c.pinned.end()) { c.pinned.erase(it); return true; }
    if (name.empty() || name.size() > 128 || c.pinned.size() >= MaxPinnedProperties) return false;
    c.pinned.push_back(name);
    return true;
}
void SaveSettings(Inspector& c) {
    c.saves.Queue(Json{{"live",c.live != 0},{"filter",c.filter},{"typeFilter",c.type_filter},
        {"pinned",c.pinned},{"pickFilterJunk",c.pick_filter_junk != 0},
        {"mcpWriteEnabled",c.mcp_write_enabled.load()}}.dump());
}
bool IsEditableReflectedType(std::string_view type) {
    return type == "BoolProperty" || type == "IntProperty" || type == "ByteProperty" ||
           type == "Int8Property" || type == "Int16Property" || type == "UInt16Property" ||
           type == "UInt32Property" || type == "Int64Property" || type == "UInt64Property" ||
           type == "FloatProperty" || type == "DoubleProperty" || type == "EnumProperty" ||
           type == "Vector" || type == "Rotator" || type == "LinearColor" || type == "Color" ||
           type == "Vector2D" || type == "Quat" || type == "Vector4" || type == "IntPoint" || type == "IntVector" ||
           type == "NameProperty" || type == "StrProperty" ||
           type == "ObjectProperty" || type == "ClassProperty" || type == "WeakObjectProperty";
}
bool IsScalarInputType(std::string_view type) {
    return type == "IntProperty" || type == "ByteProperty" ||
           type == "Int8Property" || type == "Int16Property" || type == "UInt16Property" ||
           type == "UInt32Property" || type == "FloatProperty" || type == "DoubleProperty" ||
           type == "EnumProperty";
}
bool IsTextInputPropType(std::string_view type) {
    return type == "NameProperty" || type == "StrProperty" || type == "Int64Property" || type == "UInt64Property";
}
bool IsObjRefPropType(std::string_view type) {
    return type == "ObjectProperty" || type == "ClassProperty" || type == "WeakObjectProperty";
}
void ClearReflectedEditors(Inspector& c) {
    c.edit_prop.clear();
    c.edit_prop_type.clear();
    c.edit_enum_prop.clear();
    c.edit_enum_options.clear();
    c.edit_enum_flags = 0;
    c.invoke_owner.clear();
    c.invoke_method.clear();
    c.invoke_ret.clear();
    c.invoke_args.clear();
}
std::uint64_t ActiveObjectToken(const Inspector& c) {
    if (c.active_mode >= FirstOpenTabMode) {
        const std::size_t idx = static_cast<std::size_t>(c.active_mode - FirstOpenTabMode);
        if (idx < c.open_tabs.size()) return c.open_tabs[idx].token;
    }
    return 0;
}
void SaveActiveTabState(Inspector& c) {
    OpenTab* slot{};
    if (c.active_mode == 0) slot = &c.selection_state;
    else if (c.active_mode >= FirstOpenTabMode && static_cast<std::size_t>(c.active_mode - FirstOpenTabMode) < c.open_tabs.size())
        slot = &c.open_tabs[static_cast<std::size_t>(c.active_mode - FirstOpenTabMode)];
    if (!slot) return;
    slot->selected = c.selected;
    slot->page = c.page;
    slot->array_page = c.array_page;
    slot->prop_page = c.prop_page;
    slot->method_page = c.method_page;
    slot->tab = c.tab;
    slot->ref_path = c.ref_path;
}
void SwitchMode(Inspector& c, int next_mode, bool preserve_picking = false) {
    if (next_mode == c.active_mode) return;
    SaveActiveTabState(c);
    if (!preserve_picking && c.active_mode == 3 && next_mode != 3) c.ui_picking = false;
    c.active_mode = next_mode;
    ClearReflectedEditors(c);
    c.watch_scope.clear();
    c.watch_values.clear();
    c.changed_rows.clear();
    if (c.active_mode == 0) {
        c.selected = c.selection_state.selected;
        c.page = c.selection_state.page;
        c.array_page = c.selection_state.array_page;
        c.prop_page = c.selection_state.prop_page;
        c.method_page = c.selection_state.method_page;
        c.tab = c.selection_state.tab;
        c.ref_path = c.selection_state.ref_path;
    } else if (c.active_mode >= FirstOpenTabMode && static_cast<std::size_t>(c.active_mode - FirstOpenTabMode) < c.open_tabs.size()) {
        const auto& slot = c.open_tabs[static_cast<std::size_t>(c.active_mode - FirstOpenTabMode)];
        c.selected = slot.selected;
        c.page = slot.page;
        c.array_page = slot.array_page;
        c.prop_page = slot.prop_page;
        c.method_page = slot.method_page;
        c.tab = slot.tab;
        c.ref_path = slot.ref_path;
        c.invoke_token = 0;
    }
}
void LoadPropDraft(Inspector& c, const Row& row, std::uint64_t rev) {
    c.edit_prop = row.name;
    c.edit_prop_type = row.type;
    c.edit_prop_rev = rev;
    c.edit_prop_scalar = 0.0;
    c.edit_prop_vec = {};
    c.edit_prop_color = {1.0f, 1.0f, 1.0f, 1.0f};
    c.edit_prop_text[0] = '\0';
    c.edit_prop_obj_token = 0;
    if (c.edit_enum_prop != row.name) {
        c.edit_enum_prop.clear();
        c.edit_enum_options.clear();
        c.edit_enum_flags = 0;
    }
    if (IsScalarInputType(row.type)) {
        if (row.raw.is_number()) c.edit_prop_scalar = row.raw.get<double>();
        else if (row.raw.is_string()) {
            const auto& s = row.raw.get_ref<const std::string&>();
            char* end{};
            const double parsed = std::strtod(s.c_str(), &end);
            if (end != s.c_str() && std::isfinite(parsed)) c.edit_prop_scalar = parsed;
        }
    } else if (row.type == "Vector2D" || row.type == "IntPoint") {
        if (row.raw.is_array() && row.raw.size() == 2) {
            c.edit_prop_vec[0] = row.raw[0].get<double>();
            c.edit_prop_vec[1] = row.raw[1].get<double>();
        }
    } else if (row.type == "Vector" || row.type == "Rotator" || row.type == "IntVector") {
        if (row.raw.is_array() && row.raw.size() == 3) {
            for (int k = 0; k < 3; ++k) c.edit_prop_vec[k] = row.raw[k].get<double>();
        }
    } else if (row.type == "Quat" || row.type == "Vector4") {
        if (row.raw.is_array() && row.raw.size() == 4) {
            for (int k = 0; k < 4; ++k) c.edit_prop_vec[k] = row.raw[k].get<double>();
        }
    } else if (row.type == "LinearColor" || row.type == "Color") {
        if (row.raw.is_array() && row.raw.size() == 4) c.edit_prop_color = row.raw.get<std::array<float, 4>>();
    } else if (IsTextInputPropType(row.type)) {
        const std::string s = row.raw.is_string() ? row.raw.get<std::string>() : row.value;
        const auto len = std::min(s.size(), sizeof(c.edit_prop_text) - 1);
        std::copy_n(s.data(), len, c.edit_prop_text);
        c.edit_prop_text[len] = '\0';
    } else if (IsObjRefPropType(row.type) && c.clipboard.has_value && c.clipboard.is_object) {
        c.edit_prop_obj_token = c.clipboard.obj_token;
    }
}
Json EncodeArgDraft(const ArgDraft& a) {
    if (a.is_array_arg) {
        Json arr = Json::array();
        for (const auto& elem : a.sub_args) arr.push_back(EncodeArgDraft(elem));
        return arr;
    }
    if (!a.sub_args.empty()) {
        Json arr = Json::array();
        for (const auto& sub : a.sub_args) arr.push_back(EncodeArgDraft(sub));
        return arr;
    }
    if (a.type.starts_with("TArray") && a.is_out) return Json(nullptr);
    if (a.type == "bool") return Json(a.b != 0);
    if (a.type == "int32" || a.type == "uint8" || a.type == "int8" || a.type == "int16" ||
        a.type == "uint16" || a.type == "uint32" || a.type == "float" || a.type == "double" || a.type == "Enum")
        return Json(a.s);
    if (a.type == "int64" || a.type == "uint64") return Json(std::string(a.text[0] ? a.text : "0"));
    if (a.type == "Vector" || a.type == "Rotator" || a.type == "IntVector")
        return Json::array({a.v[0], a.v[1], a.v[2]});
    if (a.type == "Vector2D" || a.type == "IntPoint")
        return Json::array({a.v[0], a.v[1]});
    if (a.type == "Quat" || a.type == "Vector4")
        return Json(a.v);
    if (a.type == "LinearColor" || a.type == "Color") return Json(a.col);
    if (a.type == "FName" || a.type == "FString") return Json(std::string(a.text));
    if (a.type == "UClass*" && a.text[0]) return Json(std::string(a.text));
    if (a.type == "UObject*" || a.type == "UClass*" || a.type == "WeakObject") {
        if (a.obj_token == 0) return Json(nullptr);
        return Json{{"token", a.obj_token}};
    }
    return Json();
}
void UpdateWatch(Inspector& c, const std::string& scope, const std::vector<Row>& rows, std::uint64_t seq) {
    if (scope != c.watch_scope) {
        c.watch_scope = scope;
        c.watch_seq = seq;
        c.watch_values.clear();
        c.changed_rows.clear();
        for (const auto& row : rows) c.watch_values[RowKey(row)] = row.value;
        return;
    }
    if (seq == c.watch_seq) return;
    c.watch_seq = seq;
    const auto now = Clock::now();
    for (const auto& row : rows) {
        const auto key = RowKey(row);
        auto [it, inserted] = c.watch_values.emplace(key, row.value);
        if (!inserted && it->second != row.value) {
            c.changed_rows[key] = {it->second, now + std::chrono::seconds(4)};
            it->second = row.value;
        }
    }
}
void DecodeRows(const Json& list, std::vector<Row>& out) {
    for (const auto& row : list) {
        const auto& value = row.at(2);
        const auto meta = row.size() > 3 && row.at(3).is_string() ? row.at(3).get<std::string>() : std::string{};
        out.push_back({row.at(0).get<std::string>(),row.at(1).get<std::string>(),
            value.is_string() ? value.get<std::string>() : value.dump(), meta, value});
    }
}
void DecodeMethods(const Json& list, std::vector<Method>& out) {
    for (const auto& m : list) {
        Method entry{m.at(0).get<std::string>(),m.at(1).get<std::string>(),
            m.at(2).get<std::string>(),m.at(3).get<std::string>(),m.at(4).get<bool>(),
            m.size() > 5 ? m.at(5).get<bool>() : false, {}};
        if (m.size() > 6 && m.at(6).is_array()) {
            for (const auto& a : m.at(6)) {
                ArgSpec spec{a.at(0).get<std::string>(), a.at(1).get<std::string>(),
                             a.size() > 2 && a.at(2).is_boolean() ? a.at(2).get<bool>() : false, {}};
                if (a.size() > 3 && a.at(3).is_array()) {
                    for (const auto& sf : a.at(3))
                        spec.sub_fields.emplace_back(sf.at(0).get<std::string>(), sf.at(1).get<std::string>());
                }
                if (a.size() > 4 && a.at(4).is_array()) {
                    for (const auto& eo : a.at(4))
                        spec.enum_options.emplace_back(eo.at(0).get<std::int64_t>(), eo.at(1).get<std::string>());
                }
                entry.args.push_back(std::move(spec));
            }
        }
        out.push_back(std::move(entry));
    }
}
SearchResult DecodeSearch(const Json& obj) {
    SearchResult r;
    r.page = obj.value("page", std::size_t{0});
    r.has_more = obj.value("hasMore", false);
    if (obj.contains("items") && obj.at("items").is_array()) {
        for (const auto& it : obj.at("items")) {
            r.items.push_back({it.value("index", -1), it.value("name", std::string{}),
                it.value("type", std::string{}), it.value("outer", std::string{}), it.value("cdo", false)});
        }
    }
    return r;
}
HookSnapshot DecodeHooks(const Json& obj) {
    HookSnapshot h;
    h.available = obj.value("available", false);
    h.paused = obj.value("paused", false);
    h.ignore_tick = obj.value("ignoreTick", true);
    if (obj.contains("rules") && obj.at("rules").is_array()) {
        for (const auto& r : obj.at("rules")) {
            h.rules.push_back({r.value("id", std::uint64_t{0}), r.value("hits", std::uint64_t{0}),
                r.value("objectIndex", std::int32_t{-1}),
                r.value("owner", std::string{}), r.value("method", std::string{}), r.value("objectLabel", std::string{})});
        }
    }
    if (obj.contains("events") && obj.at("events").is_array()) {
        for (const auto& ev : obj.at("events")) {
            HookEventView he{ev.value("seq", std::uint64_t{0}), ev.value("tick", std::uint64_t{0}),
                ev.value("objectIndex", std::int32_t{-1}),
                ev.value("object", std::string{}), ev.value("type", std::string{}),
                ev.value("method", std::string{}), ev.value("args", std::string{}), {}};
            if (ev.contains("argValues") && ev.at("argValues").is_array()) {
                for (const auto& av : ev.at("argValues")) {
                    if (av.is_array() && av.size() >= 4) {
                        he.arg_values.push_back({av.at(0).get<std::string>(), av.at(1).get<std::string>(),
                            av.at(2).get<std::string>(), av.at(3).get<std::uint64_t>()});
                    }
                }
            }
            h.events.push_back(std::move(he));
        }
    }
    return h;
}
UiPickSnapshot DecodeUiPick(const Json& obj) {
    UiPickSnapshot r;
    r.available = obj.value("available", false);
    r.mouse_x = obj.value("mouseX", 0.0);
    r.mouse_y = obj.value("mouseY", 0.0);
    r.scanned = obj.value("scanned", 0);
    r.visible = obj.value("visible", 0);
    if (obj.contains("items") && obj.at("items").is_array()) {
        for (const auto& it : obj.at("items")) {
            r.items.push_back({it.value("index", -1), it.value("name", std::string{}),
                it.value("type", std::string{}), it.value("outer", std::string{}),
                it.value("w", 0), it.value("h", 0), it.value("hovered", false)});
        }
    }
    return r;
}
WorldPickSnapshot DecodeWorldPick(const Json& obj) {
    WorldPickSnapshot r;
    r.available = obj.value("available", false);
    r.fastgeo_hit = obj.value("fastGeoHit", false);
    r.fastgeo_dist = obj.value("fastGeoDist", 0.0);
    r.screen_x = obj.value("screenX", 0.0f);
    r.screen_y = obj.value("screenY", 0.0f);
    if (obj.contains("items") && obj.at("items").is_array()) {
        for (const auto& it : obj.at("items")) {
            WorldPickItem item;
            item.actor_index = it.value("actorIndex", -1);
            item.comp_index = it.value("compIndex", -1);
            item.hit_item = it.value("hitItem", -1);
            item.actor_name = it.value("actorName", std::string{});
            item.actor_type = it.value("actorType", std::string{});
            item.actor_outer = it.value("actorOuter", std::string{});
            item.comp_name = it.value("compName", std::string{});
            item.comp_type = it.value("compType", std::string{});
            item.bone_name = it.value("boneName", std::string{});
            item.distance = it.value("distance", 0.0);
            item.is_volume = it.value("isVolume", false);
            if (it.contains("impact") && it.at("impact").is_array() && it.at("impact").size() == 3) {
                item.impact = {it.at("impact")[0].get<double>(), it.at("impact")[1].get<double>(), it.at("impact")[2].get<double>()};
            }
            if (it.contains("corners") && it.at("corners").is_array() && it.at("corners").size() == 8) {
                bool valid = true;
                for (std::size_t ci = 0; ci < 8; ++ci) {
                    const auto& p = it.at("corners")[ci];
                    if (p.is_array() && p.size() >= 3) {
                        item.corners[ci] = {p[0].get<double>(), p[1].get<double>(), p[2].get<double>()};
                    } else { valid = false; break; }
                }
                item.has_corners = valid;
            }
            r.items.push_back(std::move(item));
        }
    }
    return r;
}
Snapshot Decode(const Json& json) {
    Snapshot result;
    result.state = json.at("state").get<std::string>();
    result.object_token = json.value("objectToken", std::uint64_t{0});
    result.actor_index = json.value("actorIndex", std::int32_t{-1});
    result.component_index = json.value("componentIndex", std::int32_t{-1});
    if (result.state != "ready") return result;
    result.target = json.at("target");
    result.revision = json.at("revision").get<std::uint64_t>();
    result.controls = json.at("controls");
    result.busy = json.at("busy").get<bool>();
    result.asset = json.at("asset").get<std::string>();
    result.page = json.at("page").get<std::size_t>();
    result.pages = json.at("pages").get<std::size_t>();
    result.prop_page = json.value("propPage", std::size_t{0});
    result.prop_pages = json.value("propPages", std::size_t{1});
    result.prop_total = json.value("propTotal", std::size_t{0});
    result.method_page = json.value("methodPage", std::size_t{0});
    result.method_pages = json.value("methodPages", std::size_t{1});
    result.method_total = json.value("methodTotal", std::size_t{0});
    result.filter = json.value("filter", std::string{});
    result.own_only = json.value("ownOnly", false);
    result.callable_only = json.value("callableOnly", false);
    result.pinned_only = json.value("pinnedOnly", false);
    result.cycle = json.at("cycle").get<bool>();
    result.oversize = json.value("oversize",false);
    result.truncated = json.at("truncated").get<bool>();
    result.tab = json.value("tab",std::string{"properties"});
    result.methods_truncated = json.value("methodsTruncated",false);
    result.invoke_token = json.value("invokeToken",std::uint64_t{0});
    if (json.contains("path") && json.at("path").is_array()) {
        for (const auto& hop : json.at("path"))
            if (hop.is_string()) result.path.push_back(hop.get<std::string>());
    }
    for (const auto& node : json.at("nodes")) {
        auto& out = result.nodes.emplace_back();
        out.loaded = node.value("loaded",true);
        out.parent = node.value("parent",-1);
        out.name = node.at("name").get<std::string>();
        out.type = node.at("type").get<std::string>();
        DecodeRows(node.at("rows"),out.rows);
    }
    if (json.contains("methods") && json.at("methods").is_array())
        DecodeMethods(json.at("methods"),result.methods);
    if (json.contains("modifiedProps") && json.at("modifiedProps").is_object()) {
        for (const auto& [k, v] : json.at("modifiedProps").items())
            result.modified_props.emplace(k, v.is_string() ? v.get<std::string>() : v.dump());
    }
    if (json.contains("invokeResult") && json.at("invokeResult").is_object()) {
        const auto& r = json.at("invokeResult");
        result.invoke.present = true;
        result.invoke.ok = r.value("ok", false);
        result.invoke.method = r.value("method", std::string{});
        result.invoke.value = r.value("value", std::string{});
        result.invoke.error = r.value("error", std::string{});
        result.invoke.fault = r.value("fault", std::uint32_t{});
        if (r.contains("outs") && r.at("outs").is_array()) {
            for (const auto& o : r.at("outs")) {
                OutValue ov{o.at(0).get<std::string>(), o.at(1).get<std::string>(), o.at(2).get<std::string>()};
                if (o.size() > 5 && o.at(3).is_number_unsigned()) {
                    ov.token = o.at(3).get<std::uint64_t>();
                    ov.obj_name = o.at(4).get<std::string>();
                    ov.obj_type = o.at(5).get<std::string>();
                }
                result.invoke.outs.push_back(std::move(ov));
            }
        }
        if (r.contains("retObject") && r.at("retObject").is_object()) {
            const auto& ro = r.at("retObject");
            result.invoke.has_ret_object = true;
            result.invoke.ret_token = ro.value("token", std::uint64_t{0});
            result.invoke.ret_index = ro.value("index", std::int32_t{-1});
            result.invoke.ret_name = ro.value("name", std::string{});
            result.invoke.ret_type = ro.value("type", std::string{});
            result.invoke.ret_full_path = ro.value("fullPath", std::string{});
            result.invoke.ret_outer = ro.value("outer", std::string{});
            if (ro.contains("preview") && ro.at("preview").is_array())
                DecodeRows(ro.at("preview"), result.invoke.ret_preview);
        }
        if (r.contains("retArray") && r.at("retArray").is_object()) {
            const auto& ra = r.at("retArray");
            result.invoke.has_ret_array = true;
            result.invoke.ret_array_count = ra.value("count", 0);
            result.invoke.ret_array_elem_type = ra.value("elemType", std::string{});
            if (ra.contains("items") && ra.at("items").is_array()) {
                for (const auto& it : ra.at("items")) {
                    result.invoke.ret_array_items.push_back({
                        it.at(0).get<int>(), it.at(1).get<std::string>(), it.at(2).get<std::string>(),
                        it.size() > 3 && it.at(3).is_number_unsigned() ? it.at(3).get<std::uint64_t>() : std::uint64_t{0}
                    });
                }
            }
        }
    }
    if (json.contains("ref") && json.at("ref").is_object()) {
        const auto& r = json.at("ref");
        result.ref.present = true;
        result.ref.broken = r.value("broken",false);
        result.ref.is_struct = r.value("isStruct",false);
        result.ref.is_array = r.value("isArray",false);
        result.ref.container_kind = r.value("containerKind",std::string{"array"});
        result.ref.name = r.value("name",std::string{});
        result.ref.type = r.value("type",std::string{});
        result.ref.full_path = r.value("fullPath",std::string{});
        result.ref.from_invoke = r.value("fromInvoke",std::string{});
        result.ref.elem_type = r.value("elemType",std::string{});
        result.ref.array_page = r.value("arrayPage",std::size_t{0});
        result.ref.array_pages = r.value("arrayPages",std::size_t{1});
        result.ref.array_count = r.value("arrayCount",std::size_t{0});
        if (r.contains("trail") && r.at("trail").is_array()) {
            for (const auto& hop : r.at("trail")) {
                result.ref.trail.push_back({hop.at("prop").get<std::string>(),
                    hop.at("name").get<std::string>(),hop.at("type").get<std::string>()});
            }
        }
        if (r.contains("rows") && r.at("rows").is_array()) DecodeRows(r.at("rows"),result.ref.rows);
        if (r.contains("methods") && r.at("methods").is_array()) DecodeMethods(r.at("methods"),result.ref.methods);
    }
    if (json.contains("objectMeta") && json.at("objectMeta").is_object() && !json.at("objectMeta").empty()) {
        const auto& om = json.at("objectMeta");
        result.object_meta.present = true;
        result.object_meta.index = om.value("index", std::int32_t{-1});
        result.object_meta.outer_index = om.value("outerIndex", std::int32_t{-1});
        result.object_meta.class_index = om.value("classIndex", std::int32_t{-1});
        result.object_meta.outer_name = om.value("outerName", std::string{});
        if (om.contains("superChain") && om.at("superChain").is_array()) {
            for (const auto& sc : om.at("superChain")) {
                if (sc.is_array() && sc.size() >= 2 && sc.at(0).is_string() && sc.at(1).is_number_integer())
                    result.object_meta.super_chain.emplace_back(sc.at(0).get<std::string>(), sc.at(1).get<std::int32_t>());
            }
        }
    }
    if (json.contains("enumProp") && json.at("enumProp").is_string() &&
        json.contains("enumOptions") && json.at("enumOptions").is_array()) {
        result.enum_prop = json.at("enumProp").get<std::string>();
        for (const auto& eo : json.at("enumOptions"))
            result.enum_options.emplace_back(eo.at(0).get<std::int64_t>(), eo.at(1).get<std::string>());
    }
    return result;
}
void ApplyResponse(Inspector& c, const Json& json) {
    const auto state = json.value("state", std::string{});
    if (state == "search" && json.contains("search")) {
        c.search_result.store(std::make_shared<const SearchResult>(DecodeSearch(json.at("search"))));
    } else if (state == "world_actors" && json.contains("worldActors")) {
        c.world_result.store(std::make_shared<const SearchResult>(DecodeSearch(json.at("worldActors"))));
    } else if (state == "opened" && json.contains("opened")) {
        const auto& o = json.at("opened");
        auto opened = std::make_shared<OpenedObject>();
        opened->ok = o.value("ok", false);
        opened->clipboard = o.value("clipboard", false);
        opened->reuse_pick_tab = o.value("reusePickTab", false);
        opened->token = o.value("token", std::uint64_t{0});
        opened->name = o.value("name", std::string{});
        opened->type = o.value("type", std::string{});
        opened->full_path = o.value("fullPath", std::string{});
        opened->open_method = o.value("openMethod", std::string{});
        c.opened_result.store(std::move(opened));
        if (!o.value("ok", false)) c.result.store(-1);
    } else if (state == "hooks" && json.contains("hooks")) {
        c.hook_result.store(std::make_shared<const HookSnapshot>(DecodeHooks(json.at("hooks"))));
        if (json.contains("applied")) c.result.store(json.at("applied").get<bool>() ? 1 : -1);
    } else if (state == "ui_pick" && json.contains("uiPick")) {
        c.ui_pick_result.store(std::make_shared<const UiPickSnapshot>(DecodeUiPick(json.at("uiPick"))));
    } else if (state == "world_pick" && json.contains("worldPick")) {
        c.world_pick_result.store(std::make_shared<const WorldPickSnapshot>(DecodeWorldPick(json.at("worldPick"))));
    } else {
        c.snapshot.store(std::make_shared<const Snapshot>(Decode(json)));
        c.snapshot_seq.fetch_add(1);
        if (json.contains("applied")) c.result.store(json.at("applied").get<bool>() ? 1 : -1);
    }
}
std::int64_t NowMs() noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}
void EnqueueLocal(Inspector& c, Json query) {
    std::scoped_lock lock(c.req_mutex);
    if (c.local_requests.size() >= 16) {
        if (!c.local_requests.front().value("__noPending", false)) c.pending.store(false);
        c.local_requests.pop_front();
    }
    c.local_requests.push_back(std::move(query));
}
void ANOMALY_CALL ReceiveBridge(void* raw, AnomalyGenerationHandleV1, AnomalyStatusV1 status, AnomalyByteSpanV1 bytes) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Inspector*>(raw);
    if (!c.active.load()) { c.pending.store(false); return; }
    try {
        if (Succeeded(status) && bytes.size && bytes.data) {
            const auto bridge = Json::parse(bytes.data, bytes.data + bytes.size);
            c.bridge_available.store(true);
            Json local_q;
            {
                std::scoped_lock lock(c.bridge_mutex);
                c.last_bridge = bridge;
                local_q = c.pending_bridge_query.is_object() ? c.pending_bridge_query : Json::object();
                c.pending_bridge_query = Json();
            }
            local_q["__useBridge"] = true;
            EnqueueLocal(c, std::move(local_q));
            return;
        }
        c.bridge_available.store(false);
        c.bridge_retry_after_ms.store(NowMs() + 3000);
        auto offline = std::make_shared<Snapshot>();
        offline->state = "no_creative_mode";
        c.snapshot.store(std::move(offline));
        c.snapshot_seq.fetch_add(1);
    } catch (...) {
        c.bridge_available.store(false);
        c.bridge_retry_after_ms.store(NowMs() + 3000);
    }
    c.pending.store(false);
}
void SendQuery(Inspector& c, Json query) {
    using namespace anomaly::plugins::selection;
    const auto act = query.value("action", std::string{});
    const bool bg_poll = (act == "hook_poll" || act == "pick_ui" || act == "pick_world");
    const bool is_bridge_edit = query.contains("field");
    const bool is_bridge_poll = act.empty() && !is_bridge_edit && query.value("objectToken", std::uint64_t{0}) == 0;
    const bool mutating = is_bridge_edit || (!act.empty() && !bg_poll);

    if (act == "pick_world") {
        if (!query.contains("hasScreen")) {
            query["hasScreen"] = c.has_mouse_pos.load();
            query["screenX"] = c.last_mouse_x.load();
            query["screenY"] = c.last_mouse_y.load();
        }
        if (!query.contains("filterJunk")) query["filterJunk"] = (c.pick_filter_junk != 0);
    }

    if (is_bridge_edit || is_bridge_poll) {
        if (!c.ipc || !c.ipc->invoke_async || (!is_bridge_edit && !c.bridge_available.load() && NowMs() < c.bridge_retry_after_ms.load())) {
            if (!is_bridge_edit) {
                auto offline = std::make_shared<Snapshot>();
                offline->state = "no_creative_mode";
                c.snapshot.store(std::move(offline));
            } else {
                c.result.store(-1);
            }
            return;
        }
        if (c.pending.exchange(true)) {
            if (mutating) c.queued_action = std::move(query);
            return;
        }
        c.next = Clock::now() + std::chrono::milliseconds(500);
        Json ipc_req = Json::object();
        if (is_bridge_edit) {
            ipc_req["field"] = query.at("field");
            if (query.contains("value")) ipc_req["value"] = query.at("value");
            if (query.contains("index")) ipc_req["index"] = query.at("index");
            if (query.contains("target")) ipc_req["target"] = query.at("target");
            if (query.contains("revision")) ipc_req["revision"] = query.at("revision");
        }
        {
            std::scoped_lock lock(c.bridge_mutex);
            c.pending_bridge_query = query;
            c.pending_bridge_query.erase("field");
            c.pending_bridge_query.erase("value");
            c.pending_bridge_query.erase("index");
        }
        const auto payload = ipc_req.dump();
        AnomalyIpcEndpointSelectorV1 selector{sizeof(selector)};
        selector.endpoint_id = Endpoint;
        selector.major_version = 1;
        selector.request_schema = Request;
        selector.response_schema = Response;
        AnomalyGenerationHandleV1 pending{};
        if (!Succeeded(c.ipc->invoke_async(c.ipc->user, &selector,
                {reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()}, ReceiveBridge, &c, &pending))) {
            c.bridge_available.store(false);
            c.bridge_retry_after_ms.store(NowMs() + 3000);
            if (!is_bridge_edit) {
                auto offline = std::make_shared<Snapshot>();
                offline->state = "no_creative_mode";
                c.snapshot.store(std::move(offline));
            } else {
                c.result.store(-1);
            }
            c.pending.store(false);
        }
        return;
    }

    if (c.pending.exchange(true)) {
        if (mutating) c.queued_action = std::move(query);
        return;
    }
    c.next = Clock::now() + std::chrono::milliseconds(500);
    EnqueueLocal(c, std::move(query));
}
void Refresh(Inspector& c, Json query = Json::object()) {
    const bool mutating = query.contains("field") || query.contains("action");
    const auto obj_tok = ActiveObjectToken(c);
    if (obj_tok != 0) {
        query["objectToken"] = obj_tok;
    } else {
        if (!mutating) query["target"] = c.target;
        if (c.invoke_token) query["invokeToken"] = c.invoke_token;
        if (const auto snap = c.snapshot.load(); snap && snap->object_token == 0) {
            if (snap->actor_index >= 0 && !query.contains("actorIndex")) query["actorIndex"] = snap->actor_index;
            if (snap->component_index >= 0 && !query.contains("componentIndex")) query["componentIndex"] = snap->component_index;
        }
        if (query.contains("action") && !query.contains("__useBridge")) query["__useBridge"] = true;
    }
    query["page"] = c.page;
    query["node"] = c.selected;
    query["tab"] = c.tab == 1 ? "methods" : "properties";
    if (!c.ref_path.empty()) query["path"] = c.ref_path;
    if (c.array_page) query["arrayPage"] = c.array_page;
    if (c.prop_page) query["propPage"] = c.prop_page;
    if (c.method_page) query["methodPage"] = c.method_page;
    if (c.filter[0]) query["filter"] = std::string(c.filter);
    if (c.tab == 1) {
        if (c.own_methods_only) query["ownOnly"] = true;
        if (c.callable_only) query["callableOnly"] = true;
    } else {
        if (c.pinned_only) query["pinnedOnly"] = true;
        if (!c.pinned.empty()) query["pinned"] = c.pinned;
    }
    SendQuery(c, std::move(query));
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** out) noexcept {
    if (!out) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = nullptr;
    try {
        auto c = std::make_unique<Inspector>();
        c->host = host;
        c->localizer = Localizer(host);
        c->core = Query<AnomalyCoreServiceV1>(host, ANOMALY_CORE_SERVICE_V1_ID);
        c->ue_objects = Query<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        c->ue_names = Query<AnomalyUe5NamesServiceV1>(host, ANOMALY_UE5_NAMES_SERVICE_V1_ID,
            offsetof(AnomalyUe5NamesServiceV1, resolve_utf8) + sizeof(c->ue_names->resolve_utf8));
        c->framework = Query<AnomalyUe5FrameworkServiceV1>(host, ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID);
        if (c->framework && !c->framework->is_game_thread) c->framework = nullptr;
        c->nte_session = Query<AnomalyNteSessionServiceV1>(host, ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        c->nte_player = Query<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
            offsetof(AnomalyNtePlayerServiceV1, get_object_handles) + sizeof(c->nte_player->get_object_handles));
        c->input = Query<AnomalyInputServiceV1>(host, ANOMALY_INPUT_SERVICE_V1_ID);
        c->ipc = Query<AnomalyIpcServiceV1>(host, ANOMALY_IPC_SERVICE_V1_ID);
        c->windows = Query<AnomalyWindowServiceV1>(host, ANOMALY_WINDOW_SERVICE_V1_ID);
        const auto* config = Query<AnomalyConfigServiceV1>(host, ANOMALY_CONFIG_SERVICE_V1_ID);
        if (!c->windows || !c->windows->register_window || !c->windows->begin || !c->windows->end || !c->windows->release_window ||
            !config || !config->register_schema || !config->read || !config->write_atomic) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->backend.framework = c->framework;
        c->backend.inspector_pe = Query<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        if (c->core && c->core->read_memory &&
            c->ue_objects && c->ue_objects->generation && c->ue_objects->find_exact &&
            c->ue_names && c->ue_names->resolve_utf8 &&
            c->framework && c->framework->is_game_thread) {
            try {
                c->backend.engine = std::make_unique<object_inspector::Engine>(*c->core, *c->ue_objects, *c->ue_names, *c->framework, c->localizer);
                c->backend.engine->Initialize(host);
                c->backend.ready = c->backend.engine->Initialized();
            } catch (...) {
                c->backend.engine.reset();
                c->backend.ready = false;
            }
        }
        constexpr std::string_view schema = R"({"type":"object","required":["filter","live"],"properties":{"filter":{"type":"string","maxLength":127},"live":{"type":"boolean"},"typeFilter":{"type":"string","maxLength":95},"pickFilterJunk":{"type":"boolean"},"mcpWriteEnabled":{"type":"boolean"},"pinned":{"type":"array","maxItems":64,"items":{"type":"string","maxLength":128}}},"additionalProperties":false})";
        auto st = config->register_schema(config->user, StringView(SettingsId), 1,
            {reinterpret_cast<const std::uint8_t*>(schema.data()), schema.size()}, &c->schema);
        if (!Succeeded(st)) return st;
        std::uint32_t version{};
        std::vector<std::uint8_t> buffer(16384);
        std::size_t size = buffer.size();
        st = config->read(config->user, StringView(SettingsId), &version, {buffer.data(), buffer.size()}, &size);
        if (Succeeded(st) && version == 1 && size <= buffer.size()) {
            try {
                const auto settings = Json::parse(buffer.data(), buffer.data() + size);
                std::string filter;
                if (settings.contains("filter") && settings.at("filter").is_string())
                    filter = settings.at("filter").get<std::string>();
                std::string type;
                if (settings.contains("typeFilter") && settings.at("typeFilter").is_string())
                    type = settings.at("typeFilter").get<std::string>();
                const int live = (settings.contains("live") && settings.at("live").is_boolean())
                    ? (settings.at("live").get<bool>() ? 1 : 0) : 1;
                const int pick_filter_junk = (settings.contains("pickFilterJunk") && settings.at("pickFilterJunk").is_boolean())
                    ? (settings.at("pickFilterJunk").get<bool>() ? 1 : 0) : 1;
                const bool mcp_write_enabled = (settings.contains("mcpWriteEnabled") && settings.at("mcpWriteEnabled").is_boolean())
                    ? settings.at("mcpWriteEnabled").get<bool>() : false;
                std::vector<std::string> pinned;
                if (settings.contains("pinned") && settings.at("pinned").is_array()) {
                    for (const auto& item : settings.at("pinned")) {
                        if (pinned.size() >= MaxPinnedProperties) break;
                        if (item.is_string()) {
                            const auto s = item.get<std::string>();
                            if (!s.empty() && s.size() <= 128 &&
                                std::find(pinned.begin(), pinned.end(), s) == pinned.end())
                                pinned.push_back(s);
                        }
                    }
                }
                if (filter.size() < sizeof(c->filter)) {
                    std::copy(filter.begin(), filter.end(), c->filter);
                    c->filter[filter.size()] = '\0';
                }
                if (type.size() < sizeof(c->type_filter)) {
                    std::copy(type.begin(), type.end(), c->type_filter);
                    c->type_filter[type.size()] = '\0';
                }
                c->live = live;
                c->pick_filter_junk = pick_filter_junk;
                c->mcp_write_enabled.store(mcp_write_enabled);
                c->pinned = std::move(pinned);
            } catch (...) {}
        }
        c->saves.Bind(host, config, SettingsId, 1);
        *out = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
void ANOMALY_CALL DrawAhud(void* raw, const AnomalyUe5AhudFrameV1* native) noexcept {
    if (!raw || !native || native->struct_size < sizeof(*native) || !native->project ||
        !native->viewport_width || !native->viewport_height) return;
    auto& c = *static_cast<Inspector*>(raw);
    try {
        if (!c.active.load()) { c.projected_wireframe.store({}); return; }
        const auto target = c.wireframe_target.load();
        if (!target || (!target->has_corners && !target->has_impact)) {
            c.projected_wireframe.store({});
            return;
        }
        auto proj = std::make_shared<ProjectedWireframe>();
        const auto project_pt = [&](const std::array<double, 3>& w, std::array<float, 2>& out_xy) -> bool {
            double z{};
            if (!native->project(native->user, w.data(), out_xy.data(), &z) || !(z > 0.0) ||
                !std::isfinite(z) || !std::isfinite(out_xy[0]) || !std::isfinite(out_xy[1])) return false;
            return true;
        };
        if (target->has_corners) {
            bool any_vis = false;
            for (std::size_t ci = 0; ci < 8; ++ci) {
                proj->vis[ci] = project_pt(target->corners[ci], proj->pts[ci]);
                any_vis |= proj->vis[ci];
            }
            proj->has_box = any_vis;
        }
        if (target->has_impact) {
            proj->has_impact = project_pt(target->impact, proj->impact);
        }
        c.projected_wireframe.store(std::move(proj));
    } catch (...) {
        c.projected_wireframe.store({});
    }
}

#include "mcp_tools.hpp"
Inspector::~Inspector() = default;

AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    try {
        auto& c = *static_cast<Inspector*>(raw);
        const auto title = c.localizer.Text("window.title", "Object Inspector");
        AnomalyWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("object-inspector");
        spec.title = StringView(title);
        spec.initial_width = 860; spec.initial_height = 680;
        spec.minimum_width = 560; spec.minimum_height = 380;
        spec.default_open = 1;
        const auto st = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(st)) return st;
        c.active.store(true);
        c.ahud = Query<AnomalyUe5AhudServiceV1>(c.host, ANOMALY_UE5_AHUD_SERVICE_V1_ID);
        if (c.ahud && c.ahud->subscribe && c.ahud->unsubscribe && !c.ahud_sub.id) {
            static_cast<void>(c.ahud->subscribe(c.ahud->user, DrawAhud, &c, &c.ahud_sub));
        }
        try {
            if (!c.mcp) c.mcp = std::make_unique<InspectorMcp>(c);
            c.mcp_available.store(c.mcp->Start(c.host));
        } catch (...) {
            c.mcp_available.store(false);
        }
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, std::uint32_t) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    try {
        auto& c = *static_cast<Inspector*>(raw);
        c.active.store(false);
        c.pending.store(false);
        c.mcp_available.store(false);
        c.mcp_activity.store({});
        c.ui_focus.store({});
        c.mcp_activity_seq.store(0);
        c.mcp_activity_cleared_seq.store(0);
        c.seen_mcp_activity_seq = 0;
        c.mcp_activity_expanded = false;
        if (c.mcp) c.mcp->Stop();
        if (c.ahud && c.ahud_sub.id && c.ahud->unsubscribe) {
            static_cast<void>(c.ahud->unsubscribe(c.ahud->user, c.ahud_sub));
            c.ahud_sub = {};
        }
        c.wireframe_target.store({});
        c.projected_wireframe.store({});
        object_inspector::backend::Stop(c.backend);
        if (c.backend.engine) {
            c.backend.engine->ClearBindings();
            c.backend.engine->SetWorld({});
            c.backend.engine->SetController({});
        }
        c.active_world = {};
        c.active_controller = {};
        {
            std::scoped_lock lock(c.req_mutex);
            c.local_requests.clear();
        }
        {
            std::scoped_lock lock(c.bridge_mutex);
            c.last_bridge = Json();
            c.pending_bridge_query = Json();
        }
        c.bridge_available.store(false);
        c.bridge_retry_after_ms.store(0);
        c.queued_action.reset();
        c.snapshot.store({});
        c.search_result.store({});
        c.world_result.store({});
        c.opened_result.store({});
        c.hook_result.store({});
        c.ui_pick_result.store({});
        c.world_pick_result.store({});
        c.snapshot_seq.store(0);
        c.result.store(0);
        c.ui_picking = false;
        c.ui_freeze_down = false;
        c.pick_prev_lmb = false;
        c.pick_prev_rmb = false;
        c.pick_prev_esc = false;
        c.open_tabs.clear();
        c.clipboard = {};
        c.active_mode = 0;
        c.invoke_token = 0;
        c.ref_path.clear();
        c.selected.clear();
        c.field.clear();
        c.target = Json();
        c.baseline = Json();
        c.last_invoke = {};
        c.last_invoke_seq = 0;
        c.pending_prefill_method.clear();
        c.pending_prefill_args.clear();
        c.watch_scope.clear();
        c.watch_values.clear();
        c.changed_rows.clear();
        ClearReflectedEditors(c);
        if (c.window.id) {
            c.windows->release_window(c.windows->user, c.window);
            c.window = {};
        }
        return c.saves.Flush() ? Ok() : AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED};
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
void ANOMALY_CALL Unload(void* raw) noexcept { delete static_cast<Inspector*>(raw); }

void ANOMALY_CALL Update(void* raw, double) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Inspector*>(raw);
    if (!c.active.load() || !c.framework || !c.framework->is_game_thread(c.framework->user)) return;
    try {
        if (c.backend.ready && c.backend.engine) {
            AnomalyGenerationHandleV1 world{}, controller{};
            if (c.nte_session && c.nte_session->snapshot) {
                AnomalyNteSessionSnapshotV1 session{sizeof(session)};
                if (c.nte_session->snapshot(c.nte_session->user, &session).code == 0 &&
                    session.state == ANOMALY_NTE_SESSION_V1_WORLD_READY && session.world.id) {
                    const auto* player = c.nte_player;
                    if (player && player->struct_size >= offsetof(AnomalyNtePlayerServiceV1, get_object_handles) + sizeof(player->get_object_handles) &&
                        player->get_object_handles) {
                        AnomalyGenerationHandleV1 pawn{};
                        if (player->get_object_handles(player->user, &pawn, &controller).code == 0) {
                            try { world = c.backend.engine->WorldForActor(pawn.id ? pawn : controller); } catch (...) {}
                        }
                    }
                }
            }
            if (!object_inspector::Same(world, c.active_world)) {
                c.active_world = world;
                c.backend.engine->ClearBindings();
            }
            c.active_controller = controller;
            c.backend.engine->SetWorld(world);
            c.backend.engine->SetController(controller);
        }

        for (int processed = 0; processed < 4; ++processed) {
            Json req;
            {
                std::scoped_lock lock(c.req_mutex);
                if (c.local_requests.empty()) break;
                req = std::move(c.local_requests.front());
                c.local_requests.pop_front();
            }
            try {
                const auto act = req.value("action", std::string{});
                if (act == "pick_world_click") {
                    // Exact-click pick: raycast at the exact click coordinates and immediately open the hit in the same Game tick.
                    Json pick_q = req;
                    pick_q["action"] = "pick_world";
                    const auto wres = object_inspector::backend::HandleRequest(c.backend, pick_q, nullptr);
                    ApplyResponse(c, wres);
                    if (wres.contains("worldPick") && wres.at("worldPick").contains("items") &&
                        wres.at("worldPick").at("items").is_array() && !wres.at("worldPick").at("items").empty()) {
                        const auto& hit = wres.at("worldPick").at("items").at(0);
                        const bool want_comp = req.value("inspectComp", false);
                        const std::int32_t aidx = hit.value("actorIndex", -1);
                        const std::int32_t cidx = hit.value("compIndex", -1);
                        const std::int32_t obj_idx = (want_comp && cidx >= 0) ? cidx : (aidx >= 0 ? aidx : cidx);
                        if (obj_idx >= 0) {
                            const auto opened = object_inspector::backend::HandleRequest(
                                c.backend, Json{{"action", "open_object"}, {"index", obj_idx}, {"reusePickTab", true}}, nullptr);
                            ApplyResponse(c, opened);
                        }
                    }
                } else {
                    if (act == "open_object" && req.contains("quick") && req.at("quick").is_string() &&
                        c.backend.ready && c.backend.engine) {
                        const auto quick = req.at("quick").get<std::string>();
                        object_inspector::Address addr{};
                        if (quick == "world") {
                            addr = c.backend.engine->World();
                        } else if (quick == "controller") {
                            addr = c.backend.engine->Controller();
                        } else if (quick == "player" && c.nte_player && c.nte_player->get_object_handles) {
                            AnomalyGenerationHandleV1 pawn{}, ctrl{};
                            if (c.nte_player->get_object_handles(c.nte_player->user, &pawn, &ctrl).code == 0 && pawn.id) {
                                try { addr = c.backend.engine->Resolve(pawn); } catch (...) {}
                            }
                        }
                        if (addr) {
                            try { req["index"] = c.backend.engine->Member<std::int32_t>(addr, "object.internalIndex"); } catch (...) {}
                        }
                    }
                    const bool use_bridge = req.value("__useBridge", false);
                    Json bridge_copy;
                    const Json* bridge_ptr = nullptr;
                    if (use_bridge) {
                        std::scoped_lock lock(c.bridge_mutex);
                        if (c.last_bridge.is_object()) {
                            bridge_copy = c.last_bridge;
                            bridge_ptr = &bridge_copy;
                        }
                    }
                    const auto result = object_inspector::backend::HandleRequest(c.backend, req, bridge_ptr);
                    ApplyResponse(c, result);
                }
            } catch (...) {}
            if (!req.value("__noPending", false)) c.pending.store(false);
        }
        if (c.mcp) c.mcp->Tick();
    } catch (...) {}
}

struct ChildScope {
    const AnomalyUiServiceV1& ui;
    bool open{};
    ChildScope(const AnomalyUiServiceV1& u, std::string_view id, float w = 0.0f, float h = 0.0f, std::uint32_t flags = 0)
        : ui(u), open(u.begin_child(u.user, StringView(id), w, h, flags) != 0) {}
    ChildScope(const ChildScope&) = delete;
    ChildScope& operator=(const ChildScope&) = delete;
    ~ChildScope() { ui.end_child(ui.user); }
    explicit operator bool() const noexcept { return open; }
};
struct TableScope {
    const AnomalyUiServiceV1& ui;
    bool open{};
    TableScope(const AnomalyUiServiceV1& u, std::string_view id, std::int32_t cols, std::uint32_t flags = 0, float w = 0.0f, float h = 0.0f)
        : ui(u), open(u.begin_table(u.user, StringView(id), cols, flags, w, h) != 0) {}
    TableScope(const TableScope&) = delete;
    TableScope& operator=(const TableScope&) = delete;
    ~TableScope() { if (open) ui.end_table(ui.user); }
    explicit operator bool() const noexcept { return open; }
};

#include "controls.hpp"
#include "views.hpp"

void OpenOrFocusTab(Inspector& c, std::uint64_t token, const std::string& name, const std::string& type,
                    std::string_view focus_method = {}, bool reuse_pick_tab = false, bool auto_refresh = true) {
    if (!token) return;
    int target_mode = -1;
    for (std::size_t i = 0; i < c.open_tabs.size(); ++i) {
        if (c.open_tabs[i].token == token) {
            if (!reuse_pick_tab) c.open_tabs[i].pick_slot = false;
            target_mode = static_cast<int>(FirstOpenTabMode + i);
            break;
        }
    }
    if (target_mode < 0 && reuse_pick_tab) {
        for (std::size_t i = 0; i < c.open_tabs.size(); ++i) {
            if (c.open_tabs[i].pick_slot) {
                OpenTab t;
                t.token = token;
                t.pick_slot = true;
                t.title = name.empty() ? ("#" + std::to_string(token)) : name;
                t.type = type;
                c.open_tabs[i] = std::move(t);
                target_mode = static_cast<int>(FirstOpenTabMode + i);
                if (c.active_mode == target_mode) {
                    // Force state reload for the replaced object in the same tab slot
                    c.active_mode = -1;
                }
                break;
            }
        }
    }
    if (target_mode < 0) {
        if (c.open_tabs.size() >= MaxOpenTabs) c.open_tabs.erase(c.open_tabs.begin());
        OpenTab t;
        t.token = token;
        t.pick_slot = reuse_pick_tab;
        t.title = name.empty() ? ("#" + std::to_string(token)) : name;
        t.type = type;
        c.open_tabs.push_back(std::move(t));
        target_mode = static_cast<int>(FirstOpenTabMode + c.open_tabs.size() - 1);
    }
    SwitchMode(c, target_mode, reuse_pick_tab);
    if (!focus_method.empty()) {
        c.tab = 1;
        c.method_page = 0;
        c.own_methods_only = 0;
        c.ref_path.clear();
        const auto len = std::min(focus_method.size(), sizeof(c.filter) - 1);
        std::copy_n(focus_method.data(), len, c.filter);
        c.filter[len] = '\0';
    }
    if (auto_refresh) Refresh(c);
}

void Contents(Inspector& c, const AnomalyUiServiceV1& ui) {
    const auto& localizer = c.localizer;
    const auto text = [&](std::string_view s) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped)
            ui.text_wrapped(ui.user,StringView(s));
        else ui.text(ui.user,StringView(s));
    };
    const auto button = [&](const std::string& s) { return ui.button(ui.user,StringView(s),0,0) != 0; };
    const auto select_button = [&](const std::string& s, bool active) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
            return ui.button_selected(ui.user,StringView(s),0,0,active ? 1 : 0,1) != 0;
        return ui.button(ui.user,StringView((active ? "> " : "") + s),0,0) != 0;
    };
    const auto next = [&] { ui.same_line(ui.user,0,-1); };

    if (const auto opened = c.opened_result.exchange({})) {
        if (opened->ok && opened->token) {
            if (opened->clipboard) {
                c.clipboard = {true, true, opened->token, opened->type, opened->name, Json{{"token", opened->token}}};
                c.feedback = 1;
                c.until = Clock::now() + std::chrono::seconds(2);
            } else {
                OpenOrFocusTab(c, opened->token, opened->name, opened->type, opened->open_method, opened->reuse_pick_tab);
            }
        }
    }
    if (const auto result = c.result.exchange(0)) {
        c.feedback = result;
        c.until = Clock::now()+std::chrono::seconds(3);
        c.field.clear();
    }
    if (const auto cur_mcp_seq = c.mcp_activity_seq.load(); cur_mcp_seq != c.seen_mcp_activity_seq) {
        c.seen_mcp_activity_seq = cur_mcp_seq;
        if (c.active_mode == 0 || c.active_mode >= FirstOpenTabMode) c.next = Clock::now();
    }
    {
        const auto cur_tok = ActiveObjectToken(c);
        const auto prev = c.ui_focus.load();
        bool changed = !prev || prev->active_mode != c.active_mode || prev->object_token != cur_tok ||
                       prev->node != c.selected || prev->ref_path != c.ref_path || prev->tab != c.tab ||
                       prev->open_tabs.size() != c.open_tabs.size();
        if (!changed) {
            for (std::size_t ti = 0; ti < c.open_tabs.size(); ++ti) {
                if (prev->open_tabs[ti].token != c.open_tabs[ti].token ||
                    prev->open_tabs[ti].pick_slot != c.open_tabs[ti].pick_slot) {
                    changed = true;
                    break;
                }
            }
        }
        if (changed) {
            auto focus = std::make_shared<UiFocusState>();
            focus->active_mode = c.active_mode;
            focus->object_token = cur_tok;
            focus->node = c.selected;
            focus->ref_path = c.ref_path;
            focus->tab = c.tab;
            focus->open_tabs.reserve(c.open_tabs.size());
            for (const auto& ot : c.open_tabs)
                focus->open_tabs.push_back({ot.token, ot.title, ot.type, ot.pick_slot});
            if (c.active_mode >= FirstOpenTabMode) {
                const auto idx = static_cast<std::size_t>(c.active_mode - FirstOpenTabMode);
                if (idx < c.open_tabs.size()) {
                    focus->name = c.open_tabs[idx].title;
                    focus->type = c.open_tabs[idx].type;
                }
            }
            c.ui_focus.store(std::move(focus));
        }
    }

    // Top-level mode and multi-tab bar
    if (select_button(localizer.Text("mode.selection","Selection") + "###m_sel", c.active_mode == 0) && c.active_mode != 0) {
        SwitchMode(c, 0);
        Refresh(c);
    }
    next();
    if (select_button(localizer.Text("mode.search","Object search") + "###m_src", c.active_mode == 1) && c.active_mode != 1) {
        SwitchMode(c, 1);
    }
    next();
    const auto hooks_snap = c.hook_result.load();
    const auto hook_cnt = hooks_snap ? hooks_snap->rules.size() : std::size_t{0};
    const auto hook_cnt_s = std::to_string(hook_cnt);
    const std::array hook_args{std::string_view(hook_cnt_s)};
    const auto hook_lbl = hook_cnt ? localizer.Format("mode.hooks_count","Call monitor ({0})",hook_args)
                                   : localizer.Text("mode.hooks","Call monitor");
    if (select_button(hook_lbl + "###m_hook", c.active_mode == 2) && c.active_mode != 2) {
        SwitchMode(c, 2);
        SendQuery(c, Json{{"action","hook_poll"}});
    }
    next();
    if (select_button(localizer.Text("mode.picker","Mouse Picker") + "###m_uipick", c.active_mode == 3) && c.active_mode != 3) {
        SwitchMode(c, 3);
        SendQuery(c, Json{{"action", c.pick_submode == 0 ? "pick_world" : "pick_ui"}});
    }
    next();
    if (select_button((c.ui_picking ? localizer.Text("pick.quick_stop","Stop Pick (RMB/ESC)")
                                    : localizer.Text("pick.quick_start","Pick in 3D")) + "###m_qpick", c.ui_picking)) {
        if (c.ui_picking) {
            c.ui_picking = false;
        } else {
            c.pick_submode = 0;
            c.ui_picking = true;
            c.pick_cycle_index = 0;
            c.ui_pick_next = Clock::now();
            SendQuery(c, Json{{"action","pick_world"}});
        }
    }
    if (c.mcp_available.load()) {
        next();
        int mcp_write = c.mcp_write_enabled.load() ? 1 : 0;
        if (ui.checkbox(ui.user, StringView(localizer.Text("mcp.allow_write", "Allow MCP write/invoke") + "###mcp_wr"), &mcp_write)) {
            c.mcp_write_enabled.store(mcp_write != 0);
            SaveSettings(c);
        }
    }
    if (!c.open_tabs.empty()) {
        int close_idx = -1;
        for (std::size_t ti = 0; ti < c.open_tabs.size(); ++ti) {
            const int mode = static_cast<int>(FirstOpenTabMode + ti);
            if (ti > 0) next();
            const std::string raw_caption = c.open_tabs[ti].title.size() > 22
                ? (c.open_tabs[ti].title.substr(0, 20) + "..") : c.open_tabs[ti].title;
            const std::string caption = c.open_tabs[ti].pick_slot
                ? (localizer.Text("pick.tab_prefix", "[Pick] ") + raw_caption) : raw_caption;
            if (select_button(caption + "###otab_" + std::to_string(c.open_tabs[ti].token), c.active_mode == mode) && c.active_mode != mode) {
                SwitchMode(c, mode);
                Refresh(c);
            }
            next();
            if (button("x###oclose_" + std::to_string(c.open_tabs[ti].token))) close_idx = static_cast<int>(ti);
        }
        if (close_idx >= 0) {
            const int closed_mode = FirstOpenTabMode + close_idx;
            c.open_tabs.erase(c.open_tabs.begin() + close_idx);
            if (c.active_mode == closed_mode) {
                c.active_mode = -1;
                SwitchMode(c, 0);
                Refresh(c);
            } else if (c.active_mode > closed_mode) {
                --c.active_mode;
            }
        }
    }
    if (Clock::now() < c.until) {
        next();
        text(c.feedback > 0 ? localizer.Text("edit.done","Applied") :
            localizer.Text("edit.failed","Could not apply. Refresh and try again"));
    }
    if (c.clipboard.has_value) {
        const std::array cb_args{std::string_view(c.clipboard.type), std::string_view(c.clipboard.label)};
        text(localizer.Format("clip.bar","Clipboard: {0} / {1}",cb_args));
        if (c.clipboard.is_object && c.clipboard.obj_token) {
            next();
            if (button(localizer.Text("search.open","Inspect") + "##clip_open")) {
                OpenOrFocusTab(c, c.clipboard.obj_token, c.clipboard.label, c.clipboard.type);
                return;
            }
        }
        next();
        if (button(localizer.Text("view.clear","Clear") + "##clip_clr")) c.clipboard = {};
    }
    if (const auto mcp_act = c.mcp_activity.load(); mcp_act && !mcp_act->items.empty()) {
        const auto jump_mcp = [&](const McpActivityItem& item) {
            if (!item.token) return;
            OpenOrFocusTab(c, item.token, item.object_name, item.object_type, {}, false, false);
            if (!item.node.empty()) c.selected = item.node;
            c.ref_path = item.ref_path;
            c.array_page = 0;
            c.prop_page = 0;
            c.method_page = 0;
            if (!item.focus_method.empty()) {
                c.tab = 1;
                c.own_methods_only = 0;
                const auto len = std::min(item.focus_method.size(), sizeof(c.filter) - 1);
                std::copy_n(item.focus_method.data(), len, c.filter);
                c.filter[len] = '\0';
            } else {
                c.tab = 0;
                c.pinned_only = 0;
                c.changed_only = 0;
                const auto len = std::min(item.focus_prop.size(), sizeof(c.filter) - 1);
                std::copy_n(item.focus_prop.data(), len, c.filter);
                c.filter[len] = '\0';
            }
            ClearReflectedEditors(c);
            Refresh(c);
        };
        const auto format_mcp_item = [&](const McpActivityItem& item) {
            const std::string tag = item.kind == "write" ? localizer.Text("mcp.act_write", "Write")
                                  : item.kind == "restore" ? localizer.Text("mcp.act_restore", "Restore")
                                                           : localizer.Text("mcp.act_invoke", "Invoke");
            std::string loc = item.object_name.empty() ? ("#" + std::to_string(item.token)) : item.object_name;
            if (!item.node.empty()) loc += " / " + item.node;
            for (const auto& hop : item.ref_path) loc += " -> " + hop;
            const std::array args{std::string_view(tag), std::string_view(loc), std::string_view(item.summary)};
            return localizer.Format("mcp.act_entry", "MCP [{0}] {1} : {2}", args);
        };
        const auto& latest = mcp_act->items.front();
        text(format_mcp_item(latest));
        next();
        if (button(localizer.Text("mcp.jump_btn", "Locate") + "##mcp_j0")) {
            jump_mcp(latest);
            return;
        }
        if (mcp_act->items.size() > 1) {
            next();
            const auto cnt_s = std::to_string(mcp_act->items.size());
            const std::array hargs{std::string_view(cnt_s)};
            if (select_button(localizer.Format("mcp.history_btn", "History ({0})", hargs) + "###mcp_hist", c.mcp_activity_expanded))
                c.mcp_activity_expanded = !c.mcp_activity_expanded;
        }
        next();
        if (button(localizer.Text("view.clear", "Clear") + "##mcp_act_clr")) {
            c.mcp_activity_cleared_seq.store(c.mcp_activity_seq.load());
            c.mcp_activity.store({});
            c.mcp_activity_expanded = false;
        }
        if (c.mcp_activity_expanded && mcp_act->items.size() > 1) {
            const float h = std::min(120.0f, 30.0f + 26.0f * static_cast<float>(mcp_act->items.size()));
            const McpActivityItem* chosen{};
            if (ChildScope child(ui, "##mcp_act_list", 0, h); child) {
                for (std::size_t ai = 0; ai < mcp_act->items.size(); ++ai) {
                    const auto& item = mcp_act->items[ai];
                    if (button(localizer.Text("mcp.jump_btn", "Locate") + "###mcp_ji_" + std::to_string(item.seq)))
                        chosen = &item;
                    next();
                    text(format_mcp_item(item));
                }
            }
            if (chosen) {
                jump_mcp(*chosen);
                return;
            }
        }
    }
    ui.separator(ui.user);

    if (c.active_mode == 1) return DrawSearchView(c, ui);
    if (c.active_mode == 2) return DrawHooksView(c, ui);
    if (c.active_mode == 3) return DrawUiPickView(c, ui);

    bool changed = ui.checkbox(ui.user,StringView(localizer.Text("view.live","Live refresh")),&c.live) != 0;
    next();
    if (button(localizer.Text("view.refresh","Refresh")) || c.next == Clock::time_point{})
        Refresh(c);
    const bool filter_edited = ui.input_text(ui.user,StringView(localizer.Text("view.search","Find property, type or method")),c.filter,sizeof(c.filter),0) != 0;
    changed |= filter_edited;
    next();
    bool filter_cleared = false;
    if (button(localizer.Text("view.clear","Clear"))) { c.filter[0] = 0; changed = true; filter_cleared = true; }
    if (filter_edited || filter_cleared) { c.prop_page = 0; c.method_page = 0; }
    changed |= ui.input_text(ui.user,StringView(localizer.Text("view.type_filter","Component type")),c.type_filter,sizeof(c.type_filter),0) != 0;
    next();
    if (button(localizer.Text("view.clear","Clear")+"##type")) { c.type_filter[0]=0; changed=true; }
    if (changed) SaveSettings(c);
    ui.separator(ui.user);

    const auto snapshot = c.snapshot.load();
    const auto active_obj_tok = ActiveObjectToken(c);
    if (!snapshot) {
        text(c.pending.load() ? localizer.Text("state.waiting","Waiting for the game world") :
            localizer.Text("state.offline","Enable a compatible CreativeMode plugin to connect"));
        return;
    }
    if (snapshot->object_token != active_obj_tok) {
        if (!c.pending.load()) Refresh(c);
        return text(localizer.Text("state.loading","Reading component properties"));
    }
    if (active_obj_tok == 0 && snapshot->target != c.target) {
        c.target = snapshot->target;
        c.baseline = snapshot->controls;
        c.field.clear();
        c.slot = 0;
        c.collapsed.clear();
        c.selected.clear();
        c.page = 0;
        c.array_page = 0;
        c.prop_page = 0;
        c.method_page = 0;
        c.invoke_token = 0;
        c.ref_path.clear();
        c.watch_scope.clear();
        c.watch_values.clear();
        c.changed_rows.clear();
        ClearReflectedEditors(c);
        c.last_invoke = {};
    }
    const auto seq = c.snapshot_seq.load();
    if (snapshot->invoke.present && seq != c.last_invoke_seq) {
        c.last_invoke_seq = seq;
        c.last_invoke = snapshot->invoke;
    }
    if (!snapshot->enum_prop.empty() && snapshot->enum_prop == c.edit_prop) {
        c.edit_enum_prop = snapshot->enum_prop;
        c.edit_enum_options = snapshot->enum_options;
    }
    if (snapshot->state == "no_creative_mode") {
        text(localizer.Text("state.standalone_hint","CreativeMode is not active. Object Inspector works standalone — pick any 3D world actor or UI widget, or search UE5 objects directly"));
        if (button(localizer.Text("state.goto_world_pick","Pick 3D World Object") + "##go_wpick")) {
            c.pick_submode = 0;
            c.ui_picking = true;
            c.pick_cycle_index = 0;
            SwitchMode(c, 3);
            SendQuery(c, Json{{"action","pick_world"}});
        }
        next();
        if (button(localizer.Text("state.goto_search","Open Object Search") + "##go_src")) {
            SwitchMode(c, 1);
        }
        return;
    }
    if (snapshot->state == "waiting") return text(localizer.Text("state.waiting","Waiting for the game world"));
    if (snapshot->state == "empty") return text(localizer.Text("state.empty","Select a placed or native object in CreativeMode"));
    if (snapshot->state == "multiple") return text(localizer.Text("state.multiple","Select one object to inspect it"));
    if (snapshot->nodes.empty()) return text(localizer.Text("state.stale","Object unloaded or unreadable. Select it again"));

    text(snapshot->asset);
    if (active_obj_tok == 0 && !snapshot->controls.empty()) Controls(c,ui,*snapshot);
    ui.separator(ui.user);

    text(localizer.Text("view.components","Object and components"));
    c.page = snapshot->page;
    if (snapshot->pages > 1) {
        const auto page = std::to_string(c.page+1), pages = std::to_string(snapshot->pages);
        const std::array args{std::string_view(page),std::string_view(pages)};
        const auto turn = [&](std::size_t to) {
            c.page = to;
            c.selected.clear();
            c.invoke_token = 0;
            c.array_page = 0;
            c.ref_path.clear();
            ClearReflectedEditors(c);
            Refresh(c);
        };
        next();
        if (button(localizer.Text("view.prev","Previous")) && c.page && !c.pending.load()) return turn(c.page-1);
        next();
        text(localizer.Format("view.page","Page {0} of {1}",args));
        next();
        if (button(localizer.Text("view.next","Next")) && c.page+1<snapshot->pages && !c.pending.load()) return turn(c.page+1);
    }
    const auto& nodes = snapshot->nodes;
    const auto visible = Tree(c,ui,nodes);
    if (visible.empty()) return text(localizer.Text("view.no_component","No matching components"));
    if (std::none_of(visible.begin(),visible.end(),[&](const auto& entry){return Key(nodes[entry.first])==c.selected;})) {
        c.selected = Key(nodes[visible.front().first]);
        c.invoke_token = 0;
        c.array_page = 0;
        c.ref_path.clear();
    }
    const auto height = std::min(126.0f, 18.0f + 30.0f * static_cast<float>(visible.size()));
    if (ChildScope child(ui, "##components", 0, height); child) {
        for (const auto& [index,depth] : visible) {
            const auto& n = nodes[index];
            const auto title = n.type == "selection" ? localizer.Text("view.snapshot","Selection snapshot") : n.type;
            const auto key = Key(n);
            const std::string indent(depth*3,' ');
            const bool branch = !c.type_filter[0] && std::any_of(nodes.begin(),nodes.end(),[&](const Node& child){return child.parent==index;});
            if (branch) {
                if (button(indent+(c.collapsed.contains(key) ? "+" : "-")+"##branch"+key)) {
                    if (!c.collapsed.erase(key)) c.collapsed.insert(key);
                }
                next();
            }
            if (button((branch ? std::string{} : indent)+(key==c.selected ? "> " : "")+n.name+"  /  "+title+"###"+key)) {
                if (c.selected != key || !c.ref_path.empty() || c.invoke_token != 0) {
                    c.selected = key;
                    c.invoke_token = 0;
                    c.array_page = 0;
                    c.prop_page = 0;
                    c.method_page = 0;
                    c.ref_path.clear();
                    ClearReflectedEditors(c);
                    Refresh(c);
                }
            }
        }
    }

    const auto& selected = *std::find_if(nodes.begin(),nodes.end(),[&](const Node& n) { return Key(n)==c.selected; });
    const bool viewing_ref = c.invoke_token != 0 || !c.ref_path.empty();
    if (viewing_ref) {
        if (button(localizer.Text("view.ref_root","Return to root"))) {
            c.invoke_token = 0;
            c.array_page = 0;
            c.prop_page = 0;
            c.method_page = 0;
            c.ref_path.clear();
            ClearReflectedEditors(c);
            Refresh(c);
            return;
        }
        next();
        if (button(localizer.Text("view.ref_back","Back"))) {
            if (!c.ref_path.empty()) c.ref_path.pop_back();
            else c.invoke_token = 0;
            c.array_page = 0;
            c.prop_page = 0;
            c.method_page = 0;
            ClearReflectedEditors(c);
            Refresh(c);
            return;
        }
        next();
        if (c.invoke_token != 0) {
            const auto base_label = snapshot->ref.present && !snapshot->ref.from_invoke.empty()
                ? snapshot->ref.from_invoke : localizer.Text("method.return_object","Returned object");
            if (button(base_label + "###ref_invoke_base") && !c.ref_path.empty()) {
                c.ref_path.clear();
                c.array_page = 0;
                ClearReflectedEditors(c);
                Refresh(c);
                return;
            }
        } else {
            text(selected.name);
        }
        for (std::size_t i = 0; i < c.ref_path.size(); ++i) {
            next();
            text(">");
            next();
            std::string label = c.ref_path[i];
            if (snapshot->ref.present && i < snapshot->ref.trail.size())
                label = snapshot->ref.trail[i].prop + " (" + snapshot->ref.trail[i].name + ")";
            if (button(label + "###refhop_" + std::to_string(i)) && i + 1 < c.ref_path.size()) {
                c.ref_path.resize(i + 1);
                c.array_page = 0;
                ClearReflectedEditors(c);
                Refresh(c);
                return;
            }
        }
        if (snapshot->ref.present && !snapshot->ref.broken && !snapshot->ref.type.empty()) {
            const auto header = snapshot->ref.full_path.empty()
                ? (snapshot->ref.type + "  /  " + snapshot->ref.name)
                : (snapshot->ref.type + "  /  " + snapshot->ref.full_path);
            text(header);
        }
    }

    const bool can_uobject = viewing_ref
        ? (snapshot->ref.present && !snapshot->ref.broken && !snapshot->ref.is_struct && !snapshot->ref.is_array)
        : (selected.type != "selection");
    if (select_button(localizer.Text("view.tab_properties","Properties") + "###tab_props", c.tab == 0) && c.tab != 0) {
        c.tab = 0;
        Refresh(c);
        return;
    }
    next();
    if (select_button(localizer.Text("view.tab_methods","Methods") + "###tab_methods", c.tab == 1) && c.tab != 1) {
        c.tab = 1;
        Refresh(c);
        return;
    }
    if (can_uobject) {
        next();
        if (button(localizer.Text("view.open_tab","Open in tab")))
            Refresh(c, Json{{"action","open_object"},{"pinCurrent",true},{"target",snapshot->target}});
        next();
        if (button(localizer.Text("clip.copy_obj","Copy object")))
            Refresh(c, Json{{"action","open_object"},{"pinCurrent",true},{"clipboard",true},{"target",snapshot->target}});
        const auto copy_path_str = viewing_ref ? snapshot->ref.full_path : snapshot->asset;
        if (!copy_path_str.empty()) {
            next();
            if (button(localizer.Text("clip.copy_path","Copy path"))) {
                c.feedback = CopyTextToSystemClipboard(copy_path_str) ? 1 : -1;
                c.until = Clock::now() + std::chrono::seconds(2);
            }
        }
        next();
        if (button(localizer.Text("view.open_cdo","Open CDO")))
            Refresh(c, Json{{"action","open_object"},{"cdo",true},{"target",snapshot->target}});
        next();
        const auto obj_type = viewing_ref ? snapshot->ref.type : selected.type;
        const auto obj_name = viewing_ref ? snapshot->ref.name : selected.name;
        if (button(localizer.Text("hook.watch_object","Watch this object")))
            Refresh(c, Json{{"action","hook_add"},{"target",snapshot->target},{"owner",obj_type},{"method","*"},{"objectOnly",true}});
        if (snapshot->object_meta.present) {
            const auto& om = snapshot->object_meta;
            const auto idx_s = std::to_string(om.index);
            if (!om.outer_name.empty()) {
                const std::array margs{std::string_view(idx_s), std::string_view(om.outer_name)};
                text(localizer.Format("nav.meta","Index #{0} · Outer: {1}",margs));
            } else {
                const std::array margs{std::string_view(idx_s)};
                text(localizer.Format("nav.meta_no_outer","Index #{0}",margs));
            }
            if (om.outer_index >= 0) {
                next();
                if (button(localizer.Text("nav.outer","Open Outer") + "##nav_outer"))
                    SendQuery(c, Json{{"action","open_object"},{"index",om.outer_index}});
            }
            if (om.class_index >= 0) {
                next();
                if (button(localizer.Text("nav.uclass","Open Class") + "##nav_uclass"))
                    SendQuery(c, Json{{"action","open_object"},{"index",om.class_index}});
            }
            if (!obj_type.empty()) {
                next();
                if (button(localizer.Text("nav.instances","Find instances") + "##nav_inst")) {
                    c.search_world_mode = false;
                    c.search_cdo_only = 0;
                    c.search_outer_index = -1;
                    c.search_outer_label.clear();
                    c.search_query[0] = '\0';
                    const auto clen = std::min(obj_type.size(), sizeof(c.search_class) - 1);
                    std::copy_n(obj_type.data(), clen, c.search_class);
                    c.search_class[clen] = '\0';
                    SwitchMode(c, 1);
                    SendQuery(c, Json{{"action","search_objects"},{"query",""},{"classFilter",obj_type},{"cdoOnly",false},{"page",0}});
                    return;
                }
            }
            if (om.index >= 0) {
                next();
                if (button(localizer.Text("nav.children","Find children") + "##nav_chld")) {
                    c.search_world_mode = false;
                    c.search_cdo_only = 0;
                    c.search_outer_index = om.index;
                    c.search_outer_label = obj_name.empty() ? ("#" + idx_s) : (obj_name + " (#" + idx_s + ")");
                    c.search_query[0] = '\0';
                    c.search_class[0] = '\0';
                    SwitchMode(c, 1);
                    SendQuery(c, Json{{"action","search_objects"},{"query",""},{"classFilter",""},{"cdoOnly",false},{"outerIndex",om.index},{"page",0}});
                    return;
                }
            }
            if (!om.super_chain.empty()) {
                text(localizer.Text("nav.super_chain","Class chain") + ":");
                for (std::size_t si = 0; si < om.super_chain.size(); ++si) {
                    const auto& [cname, cidx] = om.super_chain[si];
                    next();
                    if (si > 0) { text("->"); next(); }
                    if (cidx >= 0) {
                        if (button(cname + "###sup_" + std::to_string(si)))
                            SendQuery(c, Json{{"action","open_object"},{"index",cidx}});
                    } else {
                        text(cname);
                    }
                }
            }
        }
    }

    const auto draw_reflected_editor = [&](const std::vector<Row>& src_rows, bool allow_restore, const char* id_pfx) {
        if (c.edit_prop.empty()) return;
        const auto row_it = std::find_if(src_rows.begin(), src_rows.end(), [&](const Row& r) {
            return r.name == c.edit_prop && r.type == c.edit_prop_type;
        });
        if (row_it == src_rows.end() || snapshot->busy) {
            c.edit_prop.clear();
            c.edit_prop_type.clear();
            return;
        }
        const std::string pfx(id_pfx);
        ui.separator(ui.user);
        text(c.edit_prop + "  (" + c.edit_prop_type + ")");
        if (IsScalarInputType(c.edit_prop_type)) {
            ui.input_double(ui.user,StringView(localizer.Text("edit.value","Value") + "##" + pfx + "_sc"),&c.edit_prop_scalar,0,0);
            if ((c.edit_prop_type == "EnumProperty" || c.edit_prop_type == "ByteProperty") &&
                c.edit_enum_prop == c.edit_prop && !c.edit_enum_options.empty()) {
                next();
                ui.checkbox(ui.user,StringView(localizer.Text("enum.flags","BitFlags") + "##" + pfx),&c.edit_enum_flags);
                const float eh = std::min(120.0f, 30.0f + 26.0f * static_cast<float>((c.edit_enum_options.size() + 2) / 3));
                if (ChildScope child(ui, "##" + pfx + "_eopts", 0, eh); child) {
                    const auto cur_iv = static_cast<std::int64_t>(std::llround(c.edit_prop_scalar));
                    const auto cur_uv = static_cast<std::uint64_t>(std::max<std::int64_t>(0, cur_iv));
                    for (std::size_t ei = 0; ei < c.edit_enum_options.size(); ++ei) {
                        const auto& [ev, ename] = c.edit_enum_options[ei];
                        if (ei % 3 != 0) next();
                        const std::string lbl = std::to_string(ev) + ": " + ename + "###" + pfx + "_eo_" + std::to_string(ei);
                        if (c.edit_enum_flags) {
                            const auto bit = static_cast<std::uint64_t>(ev);
                            int checked = (bit == 0) ? (cur_uv == 0 ? 1 : 0) : ((cur_uv & bit) == bit ? 1 : 0);
                            if (ui.checkbox(ui.user,StringView(lbl),&checked)) {
                                std::uint64_t next_uv = cur_uv;
                                if (bit == 0) next_uv = checked ? 0ull : cur_uv;
                                else if (checked) next_uv |= bit;
                                else next_uv &= ~bit;
                                c.edit_prop_scalar = static_cast<double>(next_uv);
                            }
                        } else {
                            if (select_button(lbl, cur_iv == ev)) c.edit_prop_scalar = static_cast<double>(ev);
                        }
                    }
                }
            }
        } else if (IsTextInputPropType(c.edit_prop_type)) {
            ui.input_text(ui.user,StringView(localizer.Text("edit.value","Value") + "##" + pfx + "_txt"),c.edit_prop_text,sizeof(c.edit_prop_text),0);
        } else if (IsObjRefPropType(c.edit_prop_type)) {
            std::vector<std::pair<std::uint64_t, std::string>> choices;
            if (c.clipboard.has_value && c.clipboard.is_object && c.clipboard.obj_token)
                choices.emplace_back(c.clipboard.obj_token, localizer.Text("clip.prefix","Clipboard") + ": " + c.clipboard.label + " (" + c.clipboard.type + ")");
            choices.emplace_back(0, "null");
            for (const auto& ot : c.open_tabs) {
                if (std::none_of(choices.begin(), choices.end(), [&](const auto& p) { return p.first == ot.token; }))
                    choices.emplace_back(ot.token, ot.title + " (" + ot.type + ")");
            }
            if (c.last_invoke.has_ret_object && c.last_invoke.ret_token &&
                std::none_of(choices.begin(), choices.end(), [&](const auto& p) { return p.first == c.last_invoke.ret_token; }))
                choices.emplace_back(c.last_invoke.ret_token, c.last_invoke.ret_name + " (" + c.last_invoke.ret_type + ")");
            std::size_t cur_i = 0;
            for (std::size_t ci = 0; ci < choices.size(); ++ci)
                if (choices[ci].first == c.edit_prop_obj_token) { cur_i = ci; break; }
            if (button(choices[cur_i].second + "###" + pfx + "_obj_pick")) {
                cur_i = (cur_i + 1) % choices.size();
                c.edit_prop_obj_token = choices[cur_i].first;
            }
        } else if (c.edit_prop_type == "Vector2D" || c.edit_prop_type == "IntPoint") {
            if (TableScope tbl(ui, "##" + pfx + "_v2", 2); tbl) {
                ui.table_next_row(ui.user);
                const std::array axes{"X","Y"};
                for (int k = 0; k < 2; ++k) {
                    ui.table_next_column(ui.user);
                    ui.input_double(ui.user,StringView(std::string(axes[k]) + "##" + pfx + "v2_" + std::to_string(k)),&c.edit_prop_vec[k],0,0);
                }
            }
        } else if (c.edit_prop_type == "Vector" || c.edit_prop_type == "Rotator" || c.edit_prop_type == "IntVector") {
            if (TableScope tbl(ui, "##" + pfx + "_v3", 3); tbl) {
                ui.table_next_row(ui.user);
                const std::array axes{"X","Y","Z"};
                const std::array angles{localizer.Text("edit.pitch","Pitch"),localizer.Text("edit.yaw","Yaw"),localizer.Text("edit.roll","Roll")};
                for (int k = 0; k < 3; ++k) {
                    ui.table_next_column(ui.user);
                    const std::string lbl = (c.edit_prop_type == "Rotator" ? angles[k] : std::string(axes[k])) + "##" + pfx + "v3_" + std::to_string(k);
                    ui.input_double(ui.user,StringView(lbl),&c.edit_prop_vec[k],0,0);
                }
            }
        } else if (c.edit_prop_type == "Quat" || c.edit_prop_type == "Vector4") {
            if (TableScope tbl(ui, "##" + pfx + "_v4", 4); tbl) {
                ui.table_next_row(ui.user);
                const std::array axes{"X","Y","Z","W"};
                for (int k = 0; k < 4; ++k) {
                    ui.table_next_column(ui.user);
                    ui.input_double(ui.user,StringView(std::string(axes[k]) + "##" + pfx + "v4_" + std::to_string(k)),&c.edit_prop_vec[k],0,0);
                }
            }
        } else if (c.edit_prop_type == "LinearColor" || c.edit_prop_type == "Color") {
            if (ui.color_edit4) ui.color_edit4(ui.user,StringView(localizer.Text("edit.value","Value") + "##" + pfx + "_col"),c.edit_prop_color.data());
            else {
                for (int k = 0; k < 4; ++k) {
                    double d = c.edit_prop_color[k];
                    if (ui.input_double(ui.user,StringView("RGBA" + std::to_string(k) + "##" + pfx + "c"),&d,0,0))
                        c.edit_prop_color[k] = static_cast<float>(d);
                }
            }
        }
        if (allow_restore && active_obj_tok == 0 && c.edit_prop_rev != snapshot->revision) {
            text(localizer.Text("edit.stale","Selection changed. Reload the current value before applying"));
        } else {
            if (button(localizer.Text("edit.apply","Apply") + "##" + pfx + "_apply")) {
                Json val;
                if (c.edit_prop_type == "Vector2D" || c.edit_prop_type == "IntPoint")
                    val = std::array<double, 2>{c.edit_prop_vec[0], c.edit_prop_vec[1]};
                else if (c.edit_prop_type == "Vector" || c.edit_prop_type == "Rotator" || c.edit_prop_type == "IntVector")
                    val = std::array<double, 3>{c.edit_prop_vec[0], c.edit_prop_vec[1], c.edit_prop_vec[2]};
                else if (c.edit_prop_type == "Quat" || c.edit_prop_type == "Vector4")
                    val = c.edit_prop_vec;
                else if (c.edit_prop_type == "LinearColor" || c.edit_prop_type == "Color")
                    val = c.edit_prop_color;
                else if (IsTextInputPropType(c.edit_prop_type))
                    val = std::string(c.edit_prop_text);
                else if (IsObjRefPropType(c.edit_prop_type))
                    val = c.edit_prop_obj_token ? Json{{"token", c.edit_prop_obj_token}} : Json(nullptr);
                else
                    val = c.edit_prop_scalar;
                Refresh(c, Json{{"action","write_prop"},{"target",snapshot->target},
                                {"revision",allow_restore ? c.edit_prop_rev : snapshot->revision},
                                {"prop",c.edit_prop},{"type",c.edit_prop_type},{"value",std::move(val)}});
            }
            if (allow_restore && snapshot->modified_props.contains(c.edit_prop)) {
                next();
                if (button(localizer.Text("edit.restore","Restore original") + "##" + pfx + "_restore")) {
                    Refresh(c, Json{{"action","restore_prop"},{"target",snapshot->target},{"revision",c.edit_prop_rev},
                                    {"prop",c.edit_prop}});
                }
            }
            next();
        }
        if (allow_restore) {
            if (button(localizer.Text("edit.reload","Reload value") + "##" + pfx + "_reload"))
                LoadPropDraft(c, *row_it, snapshot->revision);
            next();
        }
        if (button(localizer.Text("edit.close","Close editor") + "##" + pfx + "_close")) {
            c.edit_prop.clear();
            c.edit_prop_type.clear();
        }
        ui.separator(ui.user);
    };

    const std::string wanted_tab = c.tab == 1 ? "methods" : "properties";
    const bool ready = selected.loaded && snapshot->tab == wanted_tab &&
                       snapshot->path == c.ref_path && snapshot->invoke_token == c.invoke_token;
    if (!ready) {
        if (!c.pending.load()) Refresh(c);
        return text(c.tab == 1 ? localizer.Text("state.loading_methods","Reading reflected methods")
                               : localizer.Text("state.loading","Reading component properties"));
    }
    if (viewing_ref && snapshot->ref.present && snapshot->ref.broken)
        return text(localizer.Text("state.ref_broken","Referenced object is null or unloaded"));
    if (snapshot->oversize) return text(localizer.Text("state.oversize","The property data exceeds the 256 KiB response limit"));

    // Paginated Container View (TArray / TMap / TSet / FixedArray)
    if (viewing_ref && snapshot->ref.present && snapshot->ref.is_array) {
        const auto& ckind = snapshot->ref.container_kind;
        const std::string cprefix = ckind == "map" ? "TMap" : (ckind == "set" ? "TSet" : (ckind == "fixed" ? "Array" : "TArray"));
        const auto cnt_s = std::to_string(snapshot->ref.array_count);
        const auto ap_s = std::to_string(snapshot->ref.array_page + 1);
        const auto aps_s = std::to_string(snapshot->ref.array_pages);
        const std::array aargs{std::string_view(cprefix), std::string_view(snapshot->ref.elem_type),
                               std::string_view(cnt_s), std::string_view(ap_s), std::string_view(aps_s)};
        text(localizer.Format("view.container_header","{0}<{1}> · {2} items · Page {3} / {4}",aargs));
        if (snapshot->ref.array_pages > 1) {
            if (snapshot->ref.array_page > 0) {
                next();
                if (button(localizer.Text("view.prev","Previous") + "##aprev") && !c.pending.load()) {
                    c.array_page = snapshot->ref.array_page - 1;
                    Refresh(c);
                    return;
                }
            }
            if (snapshot->ref.array_page + 1 < snapshot->ref.array_pages) {
                next();
                if (button(localizer.Text("view.next","Next") + "##anext") && !c.pending.load()) {
                    c.array_page = snapshot->ref.array_page + 1;
                    Refresh(c);
                    return;
                }
            }
        }
        const bool container_editable = (ckind == "array" || ckind == "map" || ckind == "fixed");
        if (container_editable) draw_reflected_editor(snapshot->ref.rows, false, "arr");
        if (ChildScope child(ui, "##array_elems"); child) {
            if (snapshot->ref.rows.empty()) {
                text(localizer.Text("view.array_empty","Empty container or unsupported element type"));
            } else {
                std::string next_hop;
                Json pending_action;
                if (TableScope tbl(ui, "##array_tbl", 3); tbl) {
                    const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                    ui.table_next_row(ui.user);
                    cell(ckind == "map" ? localizer.Text("view.map_key","Key")
                                        : localizer.Text("view.array_index","Index"));
                    cell(localizer.Text("view.type","Type"));
                    cell(localizer.Text("view.value","Current value"));
                    for (std::size_t i = 0; i < snapshot->ref.rows.size(); ++i) {
                        const auto& row = snapshot->ref.rows[i];
                        if (c.filter[0] && !ui.filter_match(ui.user,StringView(c.filter),
                                StringView(row.name + " " + row.type + " " + row.value))) continue;
                        ui.table_next_row(ui.user);
                        cell(row.name); cell(row.type);
                        ui.table_next_column(ui.user);
                        const bool is_drill_meta = row.meta.ends_with(":jump") || row.meta.ends_with(":struct");
                        const bool is_obj_ref = IsObjRefPropType(row.type);
                        if (is_drill_meta && c.ref_path.size() < anomaly::plugins::selection::MaxRefDepth) {
                            if (container_editable && !snapshot->busy && is_obj_ref && !row.meta.starts_with("mapkey:")) {
                                if (select_button(localizer.Text("prop.edit","Edit") + "###aoe_" + std::to_string(i),
                                                  c.edit_prop == row.name && c.edit_prop_type == row.type))
                                    LoadPropDraft(c, row, snapshot->revision);
                                next();
                            }
                            const auto colon2 = row.meta.rfind(':');
                            const auto hop = colon2 != std::string::npos ? row.meta.substr(0, colon2) : row.meta;
                            if (button(row.value + " ->###aelem_" + std::to_string(i))) next_hop = hop;
                        } else if (container_editable && !snapshot->busy && row.meta.ends_with(":edit") && row.type == "BoolProperty" && row.raw.is_boolean()) {
                            const bool cur = row.raw.get<bool>();
                            if (select_button((cur ? localizer.Text("prop.bool_true","true") : localizer.Text("prop.bool_false","false")) + "###ab_" + std::to_string(i), cur)) {
                                pending_action = Json{{"action","write_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                                      {"prop",row.name},{"type",row.type},{"value",!cur}};
                            }
                        } else if (container_editable && !snapshot->busy && row.meta.ends_with(":edit") && IsEditableReflectedType(row.type)) {
                            if (select_button(localizer.Text("prop.edit","Edit") + "###ae_" + std::to_string(i),
                                              c.edit_prop == row.name && c.edit_prop_type == row.type)) {
                                LoadPropDraft(c, row, snapshot->revision);
                                if (row.type == "EnumProperty" || row.type == "ByteProperty")
                                    pending_action = Json{{"enumProp", row.name}};
                            }
                            next();
                            text(row.value);
                        } else {
                            text(row.value);
                        }
                    }
                }
                if (!next_hop.empty()) {
                    c.ref_path.push_back(std::move(next_hop));
                    c.array_page = 0;
                    c.prop_page = 0;
                    c.method_page = 0;
                    ClearReflectedEditors(c);
                    Refresh(c);
                } else if (!pending_action.is_null()) {
                    Refresh(c, std::move(pending_action));
                }
            }
        }
        return;
    }

    // Methods Tab
    if (c.tab == 1) {
        if (!can_uobject)
            return text(localizer.Text("view.methods_unavailable","Selection snapshots and structs do not expose UObject methods"));
        const auto& methods = viewing_ref ? snapshot->ref.methods : snapshot->methods;
        const auto& active_type = viewing_ref ? snapshot->ref.type : selected.type;
        if (!c.pending_prefill_method.empty() && snapshot->filter == std::string_view(c.filter)) {
            for (const auto& m : methods) {
                if (m.name != c.pending_prefill_method || !m.callable) continue;
                c.invoke_owner = m.owner;
                c.invoke_method = m.name;
                c.invoke_ret = m.ret;
                c.invoke_args.clear();
                for (std::size_t ai = 0; ai < m.args.size(); ++ai) {
                    const auto& a = m.args[ai];
                    ArgDraft d; d.name = a.name; d.type = a.type; d.is_out = a.is_out;
                    d.enum_options = a.enum_options;
                    if (d.type == "Quat") d.v = {0.0, 0.0, 0.0, 1.0};
                    if (!d.is_out && d.type.starts_with("TArray<") && d.type.ends_with(">")) {
                        d.is_array_arg = true;
                        d.elem_type = d.type.substr(7, d.type.size() - 8);
                    }
                    for (const auto& [sfn, sft] : a.sub_fields) {
                        ArgDraft sd; sd.name = sfn; sd.type = sft;
                        if (sd.type == "Quat") sd.v = {0.0, 0.0, 0.0, 1.0};
                        d.sub_args.push_back(std::move(sd));
                    }
                    const HookArgValue* matched{};
                    for (const auto& cap : c.pending_prefill_args) {
                        if (!d.name.empty() && cap.name == d.name) { matched = &cap; break; }
                    }
                    if (!matched && ai < c.pending_prefill_args.size()) matched = &c.pending_prefill_args[ai];
                    if (matched && !d.is_array_arg && d.sub_args.empty()) ApplyPrefillToArg(d, *matched);
                    c.invoke_args.push_back(std::move(d));
                }
                c.pending_prefill_method.clear();
                c.pending_prefill_args.clear();
                break;
            }
        }
        if (snapshot->methods_truncated)
            text(localizer.Text("state.methods_partial","Method list stopped at 8192 entries"));
        bool mfilter_changed = false;
        if (ui.checkbox(ui.user,StringView(localizer.Text("view.own_methods_only","Own class only")),&c.own_methods_only)) mfilter_changed = true;
        next();
        if (ui.checkbox(ui.user,StringView(localizer.Text("view.callable_only","Callable only")),&c.callable_only)) mfilter_changed = true;
        next();
        ui.checkbox(ui.user,StringView(localizer.Text("hook.object_only","Monitor this object only")),&c.hook_object_only);
        if (mfilter_changed) c.method_page = 0;
        const bool need_method_sync = snapshot->method_page != c.method_page ||
                                      snapshot->filter != std::string_view(c.filter) ||
                                      snapshot->own_only != (c.own_methods_only != 0) ||
                                      snapshot->callable_only != (c.callable_only != 0);
        if (need_method_sync && !c.pending.load()) Refresh(c);
        next();
        const auto total_str = std::to_string(snapshot->method_total ? snapshot->method_total : methods.size());
        const std::array count_args{std::string_view(total_str)};
        text(localizer.Format("view.method_count","{0} methods",count_args));
        if (snapshot->method_pages > 1) {
            next();
            const auto mp_cur = std::to_string(snapshot->method_page + 1);
            const auto mp_all = std::to_string(snapshot->method_pages);
            const std::array mp_args{std::string_view(mp_cur), std::string_view(mp_all)};
            text(localizer.Format("view.page","Page {0} / {1}",mp_args));
            if (snapshot->method_page > 0) {
                next();
                if (button(localizer.Text("view.prev","Previous") + "##mprev") && !c.pending.load()) {
                    c.method_page = snapshot->method_page - 1;
                    Refresh(c);
                    return;
                }
            }
            if (snapshot->method_page + 1 < snapshot->method_pages) {
                next();
                if (button(localizer.Text("view.next","Next") + "##mnext") && !c.pending.load()) {
                    c.method_page = snapshot->method_page + 1;
                    Refresh(c);
                    return;
                }
            }
        }
        if (c.last_invoke.present) {
            if (c.last_invoke.ok) {
                const std::array res_args{std::string_view(c.last_invoke.method), std::string_view(c.last_invoke.value)};
                text(localizer.Format("method.ok","Result of {0}: {1}",res_args));
            } else if (!c.last_invoke.error.empty()) {
                const std::array err_args{std::string_view(c.last_invoke.method), std::string_view(c.last_invoke.error)};
                text(localizer.Format("method.failed_reason","Failed to invoke {0}: {1}",err_args));
            } else {
                const std::array err_args{std::string_view(c.last_invoke.method)};
                text(localizer.Format("method.failed","Failed to invoke {0}",err_args));
            }
            next();
            if (button(localizer.Text("view.clear","Clear") + "##invoke_res")) c.last_invoke = {};
            for (std::size_t oi = 0; oi < c.last_invoke.outs.size(); ++oi) {
                const auto& o = c.last_invoke.outs[oi];
                const std::array oargs{std::string_view(o.name), std::string_view(o.type), std::string_view(o.value)};
                text(localizer.Format("method.out_param","out {0} ({1}): {2}",oargs));
                if (o.token) {
                    next();
                    if (button(localizer.Text("search.open","Inspect") + " ->###out_open_" + std::to_string(oi))) {
                        OpenOrFocusTab(c, o.token, o.obj_name.empty() ? o.name : o.obj_name, o.obj_type.empty() ? o.type : o.obj_type);
                        return;
                    }
                    next();
                    if (button(localizer.Text("clip.copy","Copy") + "###out_clip_" + std::to_string(oi))) {
                        c.clipboard = {true, true, o.token, o.obj_type.empty() ? o.type : o.obj_type,
                                       o.obj_name.empty() ? o.name : o.obj_name, {}};
                        c.feedback = 1;
                        c.until = Clock::now() + std::chrono::seconds(2);
                    }
                }
            }
            if (c.last_invoke.present && c.last_invoke.ok && c.last_invoke.has_ret_object) {
                if (c.last_invoke.ret_token && select_button(localizer.Text("method.inspect_return","Inspect returned object") + "###inspect_ret", true)) {
                    OpenOrFocusTab(c, c.last_invoke.ret_token, c.last_invoke.ret_name, c.last_invoke.ret_type);
                    return;
                }
                if (c.last_invoke.ret_token) {
                    next();
                    if (button(localizer.Text("method.copy_return","Copy to clipboard") + "###clip_ret")) {
                        c.clipboard = {true, true, c.last_invoke.ret_token, c.last_invoke.ret_type, c.last_invoke.ret_name, {}};
                        c.feedback = 1;
                        c.until = Clock::now() + std::chrono::seconds(2);
                    }
                }
                next();
                std::string summary = c.last_invoke.ret_type + "  /  " + c.last_invoke.ret_name;
                if (c.last_invoke.ret_index >= 0) summary += "  (#" + std::to_string(c.last_invoke.ret_index) + ")";
                text(summary);
                if (!c.last_invoke.ret_outer.empty()) {
                    const std::array oargs{std::string_view(c.last_invoke.ret_outer)};
                    text(localizer.Format("method.ret_outer","Outer: {0}",oargs));
                }
                if (!c.last_invoke.ret_full_path.empty()) {
                    const std::array pargs{std::string_view(c.last_invoke.ret_full_path)};
                    text(localizer.Format("method.ret_path","Path: {0}",pargs));
                }
                if (!c.last_invoke.ret_preview.empty()) {
                    const float pheight = std::min(140.0f, 34.0f + 24.0f * static_cast<float>(c.last_invoke.ret_preview.size()));
                    if (ChildScope child(ui, "##ret_preview", 0, pheight); child) {
                        if (TableScope tbl(ui, "##ret_preview_tbl", 3); tbl) {
                            const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                            ui.table_next_row(ui.user);
                            cell(localizer.Text("view.name","Property"));
                            cell(localizer.Text("view.type","Type"));
                            cell(localizer.Text("view.value","Current value"));
                            for (const auto& pr : c.last_invoke.ret_preview) {
                                ui.table_next_row(ui.user);
                                cell(pr.name); cell(pr.type); cell(pr.value);
                            }
                        }
                    }
                }
            }
            if (c.last_invoke.present && c.last_invoke.ok && c.last_invoke.has_ret_array) {
                const auto rcnt = std::to_string(c.last_invoke.ret_array_count);
                const std::array ra_args{std::string_view(c.last_invoke.ret_array_elem_type), std::string_view(rcnt)};
                text(localizer.Format("method.ret_array_header","Returned TArray<{0}> · {1} items",ra_args));
                if (!c.last_invoke.ret_array_items.empty()) {
                    const float rheight = std::min(160.0f, 34.0f + 24.0f * static_cast<float>(c.last_invoke.ret_array_items.size()));
                    const RetArrayItem* open_item{};
                    if (ChildScope child(ui, "##ret_array", 0, rheight); child) {
                        if (TableScope tbl(ui, "##ret_array_tbl", 3); tbl) {
                            const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                            ui.table_next_row(ui.user);
                            cell(localizer.Text("view.array_index","Index"));
                            cell(localizer.Text("view.type","Type"));
                            cell(localizer.Text("view.value","Current value"));
                            for (const auto& item : c.last_invoke.ret_array_items) {
                                ui.table_next_row(ui.user);
                                cell("[" + std::to_string(item.index) + "]");
                                cell(item.type);
                                ui.table_next_column(ui.user);
                                if (item.token) {
                                    if (button(item.value + " ->###rari_" + std::to_string(item.index)))
                                        open_item = &item;
                                    next();
                                    if (button(localizer.Text("clip.copy","Copy") + "###rarc_" + std::to_string(item.index))) {
                                        c.clipboard = {true, true, item.token, item.type, item.value, {}};
                                        c.feedback = 1;
                                        c.until = Clock::now() + std::chrono::seconds(2);
                                    }
                                } else {
                                    text(item.value);
                                }
                            }
                        }
                    }
                    if (open_item) {
                        OpenOrFocusTab(c, open_item->token, open_item->value, open_item->type);
                        return;
                    }
                }
            }
        }
        if (!c.invoke_method.empty()) {
            ui.separator(ui.user);
            text(c.invoke_owner + "::" + c.invoke_method + " -> " + c.invoke_ret);
            const auto draw_arg = [&](ArgDraft& a, const std::string& id_sfx, const std::string& caption) {
                if (a.type.starts_with("TArray") && a.is_out) {
                    text(caption + "  [" + localizer.Text("method.out_auto","output") + "]");
                } else if (a.type == "bool") {
                    ui.checkbox(ui.user,StringView(caption + id_sfx),&a.b);
                } else if (a.type == "int32" || a.type == "uint8" || a.type == "int8" || a.type == "int16" ||
                           a.type == "uint16" || a.type == "uint32" || a.type == "float" || a.type == "double" || a.type == "Enum") {
                    ui.input_double(ui.user,StringView(caption + id_sfx),&a.s,0,0);
                    if (!a.enum_options.empty()) {
                        next();
                        const auto cur_iv = static_cast<std::int64_t>(std::llround(a.s));
                        std::size_t ei = 0;
                        std::string cur_lbl = std::to_string(cur_iv);
                        for (std::size_t k = 0; k < a.enum_options.size(); ++k) {
                            if (a.enum_options[k].first == cur_iv) {
                                ei = k;
                                cur_lbl = std::to_string(a.enum_options[k].first) + ": " + a.enum_options[k].second;
                                break;
                            }
                        }
                        if (button(cur_lbl + "###menum_" + id_sfx)) {
                            const std::size_t nxt = (ei + 1) % a.enum_options.size();
                            a.s = static_cast<double>(a.enum_options[nxt].first);
                        }
                    }
                } else if (a.type == "FName" || a.type == "FString" || a.type == "int64" || a.type == "uint64") {
                    ui.input_text(ui.user,StringView(caption + id_sfx),a.text,sizeof(a.text),0);
                } else if (a.type == "UObject*" || a.type == "UClass*" || a.type == "WeakObject") {
                    text(caption);
                    next();
                    std::vector<std::pair<std::uint64_t, std::string>> choices;
                    if (c.clipboard.has_value && c.clipboard.is_object && c.clipboard.obj_token)
                        choices.emplace_back(c.clipboard.obj_token, localizer.Text("clip.prefix","Clipboard") + ": " + c.clipboard.label + " (" + c.clipboard.type + ")");
                    choices.emplace_back(0, "null");
                    for (const auto& ot : c.open_tabs) {
                        if (std::none_of(choices.begin(), choices.end(), [&](const auto& p) { return p.first == ot.token; }))
                            choices.emplace_back(ot.token, ot.title + " (" + ot.type + ")");
                    }
                    if (c.last_invoke.has_ret_object && c.last_invoke.ret_token &&
                        std::none_of(choices.begin(), choices.end(), [&](const auto& p) { return p.first == c.last_invoke.ret_token; }))
                        choices.emplace_back(c.last_invoke.ret_token, c.last_invoke.ret_name + " (" + c.last_invoke.ret_type + ")");
                    std::size_t cur_i = 0;
                    for (std::size_t ci = 0; ci < choices.size(); ++ci)
                        if (choices[ci].first == a.obj_token) { cur_i = ci; break; }
                    if (button(choices[cur_i].second + "###mobj_" + id_sfx)) {
                        cur_i = (cur_i + 1) % choices.size();
                        a.obj_token = choices[cur_i].first;
                        a.text[0] = '\0';
                    }
                    if (a.type == "UClass*") {
                        next();
                        ui.input_text(ui.user,StringView(localizer.Text("method.class_input","Class path or name") + id_sfx + "_cls"),a.text,sizeof(a.text),0);
                    }
                } else if (a.type == "Vector" || a.type == "Rotator" || a.type == "IntVector") {
                    text(caption);
                    if (TableScope tbl(ui, "##m_vec_" + id_sfx, 3); tbl) {
                        ui.table_next_row(ui.user);
                        const std::array axes{"X","Y","Z"};
                        const std::array angles{localizer.Text("edit.pitch","Pitch"),localizer.Text("edit.yaw","Yaw"),localizer.Text("edit.roll","Roll")};
                        for (int k = 0; k < 3; ++k) {
                            ui.table_next_column(ui.user);
                            const std::string lbl = (a.type == "Rotator" ? angles[k] : std::string(axes[k])) + id_sfx + "_" + std::to_string(k);
                            ui.input_double(ui.user,StringView(lbl),&a.v[k],0,0);
                        }
                    }
                } else if (a.type == "Vector2D" || a.type == "IntPoint") {
                    text(caption);
                    if (TableScope tbl(ui, "##m_vec2_" + id_sfx, 2); tbl) {
                        ui.table_next_row(ui.user);
                        const std::array axes{"X","Y"};
                        for (int k = 0; k < 2; ++k) {
                            ui.table_next_column(ui.user);
                            ui.input_double(ui.user,StringView(std::string(axes[k]) + id_sfx + "_" + std::to_string(k)),&a.v[k],0,0);
                        }
                    }
                } else if (a.type == "Quat" || a.type == "Vector4") {
                    text(caption);
                    if (TableScope tbl(ui, "##m_vec4_" + id_sfx, 4); tbl) {
                        ui.table_next_row(ui.user);
                        const std::array axes{"X","Y","Z","W"};
                        for (int k = 0; k < 4; ++k) {
                            ui.table_next_column(ui.user);
                            ui.input_double(ui.user,StringView(std::string(axes[k]) + id_sfx + "_" + std::to_string(k)),&a.v[k],0,0);
                        }
                    }
                } else if (a.type == "LinearColor" || a.type == "Color") {
                    if (ui.color_edit4) ui.color_edit4(ui.user,StringView(caption + id_sfx),a.col.data());
                    else {
                        text(caption);
                        for (int k = 0; k < 4; ++k) {
                            double d = a.col[k];
                            if (ui.input_double(ui.user,StringView("RGBA" + std::to_string(k) + id_sfx),&d,0,0))
                                a.col[k] = static_cast<float>(d);
                        }
                    }
                }
            };
            for (std::size_t ai = 0; ai < c.invoke_args.size(); ++ai) {
                auto& a = c.invoke_args[ai];
                const auto id_sfx = "##m_arg_" + std::to_string(ai);
                const auto caption = (a.is_out ? "out " : "") +
                    (a.name.empty() ? ("arg" + std::to_string(ai)) : a.name) + " (" + a.type + ")";
                if (a.is_array_arg) {
                    text(caption + "  [" + std::to_string(a.sub_args.size()) + "]");
                    next();
                    if (a.sub_args.size() < 64 && button("+ " + localizer.Text("method.add_elem","Add item") + id_sfx + "_add")) {
                        ArgDraft el;
                        el.type = a.elem_type;
                        el.enum_options = a.enum_options;
                        if (el.type == "Quat") el.v = {0.0, 0.0, 0.0, 1.0};
                        a.sub_args.push_back(std::move(el));
                    }
                    if (!a.sub_args.empty()) {
                        next();
                        if (button(localizer.Text("view.clear","Clear") + id_sfx + "_clr")) a.sub_args.clear();
                    }
                    std::size_t remove_idx = a.sub_args.size();
                    for (std::size_t ei = 0; ei < a.sub_args.size(); ++ei) {
                        auto& el = a.sub_args[ei];
                        if (button("-###m_rm_" + std::to_string(ai) + "_" + std::to_string(ei))) remove_idx = ei;
                        next();
                        draw_arg(el, id_sfx + "_e" + std::to_string(ei), "[" + std::to_string(ei) + "] (" + el.type + ")");
                    }
                    if (remove_idx < a.sub_args.size()) a.sub_args.erase(a.sub_args.begin() + static_cast<std::ptrdiff_t>(remove_idx));
                } else if (!a.sub_args.empty()) {
                    text(caption);
                    for (std::size_t fi = 0; fi < a.sub_args.size(); ++fi) {
                        auto& sf = a.sub_args[fi];
                        draw_arg(sf, id_sfx + "_f" + std::to_string(fi), "  " + sf.name + " (" + sf.type + ")");
                    }
                } else {
                    draw_arg(a, id_sfx, caption);
                }
            }
            if (!snapshot->busy && button(localizer.Text("method.run","Run method"))) {
                Json arg_vals = Json::array();
                for (const auto& a : c.invoke_args) arg_vals.push_back(EncodeArgDraft(a));
                Refresh(c, Json{{"action","invoke_method"},{"target",snapshot->target},{"revision",snapshot->revision},
                                {"owner",c.invoke_owner},{"method",c.invoke_method},{"args",std::move(arg_vals)}});
            }
            next();
            if (button(localizer.Text("edit.close","Close editor") + "##method_close")) {
                c.invoke_owner.clear(); c.invoke_method.clear(); c.invoke_ret.clear(); c.invoke_args.clear();
            }
            ui.separator(ui.user);
        }
        if (ChildScope child(ui, "##methods"); child) {
            bool any{};
            const Method* run_now{};
            const Method* hook_now{};
            if (TableScope tbl(ui, "##method_list", 3); tbl) {
                const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                ui.table_next_row(ui.user);
                cell(localizer.Text("view.method_name","Method"));
                cell(localizer.Text("view.method_owner","Owner class"));
                cell(localizer.Text("view.method_signature","Signature"));
                for (std::size_t mi = 0; mi < methods.size(); ++mi) {
                    const auto& m = methods[mi];
                    if (c.own_methods_only && m.owner != active_type) continue;
                    if (c.callable_only && !m.callable) continue;
                    if (c.filter[0] && !ui.filter_match(ui.user,StringView(c.filter),
                            StringView(m.name + " " + m.owner + " " + m.ret + " " + m.params))) continue;
                    any = true;
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (button(localizer.Text("hook.watch_btn","Watch") + "###mhk_" + std::to_string(mi)))
                        hook_now = &m;
                    next();
                    if (m.callable && !snapshot->busy) {
                        const auto lbl = (m.args.empty() ? localizer.Text("method.invoke","Run")
                                                         : localizer.Text("method.params","Call")) + "###mrun_" + std::to_string(mi);
                        if (select_button(lbl, c.invoke_method == m.name && c.invoke_owner == m.owner)) {
                            if (m.args.empty()) {
                                run_now = &m;
                            } else {
                                c.invoke_owner = m.owner;
                                c.invoke_method = m.name;
                                c.invoke_ret = m.ret;
                                c.invoke_args.clear();
                                for (const auto& a : m.args) {
                                    ArgDraft d; d.name = a.name; d.type = a.type; d.is_out = a.is_out;
                                    d.enum_options = a.enum_options;
                                    if (d.type == "Quat") d.v = {0.0, 0.0, 0.0, 1.0};
                                    if (!d.is_out && d.type.starts_with("TArray<") && d.type.ends_with(">")) {
                                        d.is_array_arg = true;
                                        d.elem_type = d.type.substr(7, d.type.size() - 8);
                                    }
                                    for (const auto& [sfn, sft] : a.sub_fields) {
                                        ArgDraft sd; sd.name = sfn; sd.type = sft;
                                        if (sd.type == "Quat") sd.v = {0.0, 0.0, 0.0, 1.0};
                                        d.sub_args.push_back(std::move(sd));
                                    }
                                    c.invoke_args.push_back(std::move(d));
                                }
                            }
                        }
                        next();
                    }
                    text(m.native ? (m.name + " [Native]") : m.name);
                    cell(m.owner);
                    cell("(" + m.params + ") -> " + m.ret);
                }
            }
            if (run_now) {
                Refresh(c, Json{{"action","invoke_method"},{"target",snapshot->target},{"revision",snapshot->revision},
                                {"owner",run_now->owner},{"method",run_now->name},{"args",Json::array()}});
            } else if (hook_now) {
                Refresh(c, Json{{"action","hook_add"},{"target",snapshot->target},{"owner",hook_now->owner},
                                {"method",hook_now->name},{"objectOnly",c.hook_object_only != 0}});
            }
            if (!any) text(localizer.Text("view.no_methods","No matching methods"));
        }
        return;
    }

    // Properties Tab (for UObject or drilled-in StructProperty)
    text(localizer.Text("view.properties_title","Reflected properties"));
    if (!viewing_ref && nodes.front().type == "selection" && nodes.front().name == "ISM" && selected.type != "selection")
        text(localizer.Text("view.shared","ISM component properties are shared across instances"));
    if (snapshot->cycle) text(localizer.Text("state.cycle","Repeated property link. Stopped reading this chain"));
    if (snapshot->truncated) text(localizer.Text("state.partial","Property traversal stopped after 16384 fields"));
    const auto& rows = viewing_ref ? snapshot->ref.rows : selected.rows;
    const bool can_edit_slice = viewing_ref
        ? (snapshot->ref.present && !snapshot->ref.broken && !snapshot->ref.is_array)
        : (selected.type != "selection");
    std::string scope = std::to_string(active_obj_tok) + "\x1f" + c.target.dump() + "\x1f" + c.selected + "\x1f" + std::to_string(c.invoke_token) + "\x1f" + std::to_string(snapshot->prop_page);
    for (const auto& hop : c.ref_path) scope += "\x1f" + hop;
    UpdateWatch(c, scope, rows, seq);
    if (ui.checkbox(ui.user,StringView(localizer.Text("view.pinned_only","Pinned only")),&c.pinned_only)) c.prop_page = 0;
    const bool need_prop_sync = can_edit_slice && (snapshot->prop_page != c.prop_page ||
                                snapshot->filter != std::string_view(c.filter) ||
                                snapshot->pinned_only != (c.pinned_only != 0));
    if (need_prop_sync && !c.pending.load()) Refresh(c);
    next();
    const auto chg_count = std::to_string(c.changed_rows.size());
    const std::array chg_args{std::string_view(chg_count)};
    ui.checkbox(ui.user,StringView(localizer.Format("view.changed_only","Changed ({0})",chg_args)),&c.changed_only);
    if (!c.changed_rows.empty()) {
        next();
        if (button(localizer.Text("view.clear_changes","Clear changes"))) c.changed_rows.clear();
    }
    if (can_edit_slice) {
        next();
        const auto ptot_str = std::to_string(snapshot->prop_total ? snapshot->prop_total : rows.size());
        const std::array ptot_args{std::string_view(ptot_str)};
        text(localizer.Format("view.prop_count","{0} properties",ptot_args));
        if (snapshot->prop_pages > 1) {
            next();
            const auto pp_cur = std::to_string(snapshot->prop_page + 1);
            const auto pp_all = std::to_string(snapshot->prop_pages);
            const std::array pp_args{std::string_view(pp_cur), std::string_view(pp_all)};
            text(localizer.Format("view.page","Page {0} / {1}",pp_args));
            if (snapshot->prop_page > 0) {
                next();
                if (button(localizer.Text("view.prev","Previous") + "##pprev") && !c.pending.load()) {
                    c.prop_page = snapshot->prop_page - 1;
                    Refresh(c);
                    return;
                }
            }
            if (snapshot->prop_page + 1 < snapshot->prop_pages) {
                next();
                if (button(localizer.Text("view.next","Next") + "##pnext") && !c.pending.load()) {
                    c.prop_page = snapshot->prop_page + 1;
                    Refresh(c);
                    return;
                }
            }
        }
    }
    if (can_edit_slice && !snapshot->busy && !snapshot->modified_props.empty()) {
        next();
        const auto mod_count = std::to_string(snapshot->modified_props.size());
        const std::array mod_args{std::string_view(mod_count)};
        if (button(localizer.Format("prop.restore_all","Restore modified ({0})",mod_args))) {
            Refresh(c, Json{{"action","restore_all_props"},{"target",snapshot->target},{"revision",snapshot->revision}});
        }
    }
    if (can_edit_slice) draw_reflected_editor(rows, true, "prop");

    std::vector<std::size_t> order;
    order.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) if (IsPinned(c, rows[i].name)) order.push_back(i);
    for (std::size_t i = 0; i < rows.size(); ++i) if (!IsPinned(c, rows[i].name)) order.push_back(i);
    const auto now = Clock::now();
    if (ChildScope child(ui, "##fields"); child) {
        bool any{};
        std::string jump_hop;
        Json pending_action;
        if (TableScope tbl(ui, "##values", 3); tbl) {
            const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
            ui.table_next_row(ui.user);
            cell(localizer.Text("view.name","Property")); cell(localizer.Text("view.type","Type")); cell(localizer.Text("view.value","Current value"));
            for (const auto idx : order) {
                const auto& row = rows[idx];
                const bool pinned = IsPinned(c, row.name);
                const auto chg_it = c.changed_rows.find(RowKey(row));
                bool has_change = chg_it != c.changed_rows.end();
                const auto chg_until = has_change ? chg_it->second.highlight_until : Clock::time_point{};
                const std::string chg_prev = has_change ? chg_it->second.previous : std::string{};
                const auto mod_it = snapshot->modified_props.find(row.name);
                const bool is_modified = mod_it != snapshot->modified_props.end();
                if (c.pinned_only && !pinned) continue;
                if (c.changed_only && !has_change) continue;
                if (c.filter[0] && !ui.filter_match(ui.user,StringView(c.filter),
                        StringView(row.name + " " + row.type + " " + row.value))) continue;
                any = true;
                ui.table_next_row(ui.user);
                ui.table_next_column(ui.user);
                const auto pin_label = (pinned ? localizer.Text("view.pinned","Pinned")
                                               : localizer.Text("view.pin","Pin")) + "###pin_" + std::to_string(idx);
                if (select_button(pin_label, pinned)) {
                    if (TogglePin(c, row.name)) SaveSettings(c);
                }
                next();
                if (has_change && now < chg_until) {
                    if (select_button(localizer.Text("view.changed_tag","Changed") + "###chg_" + std::to_string(idx), true)) {
                        c.changed_rows.erase(chg_it);
                        has_change = false;
                    }
                    next();
                }
                text(row.name);
                cell(row.type);
                ui.table_next_column(ui.user);
                const bool can_drill = can_edit_slice && c.ref_path.size() < anomaly::plugins::selection::MaxRefDepth;
                if (can_drill && row.meta == "jump") {
                    if (!snapshot->busy && IsObjRefPropType(row.type)) {
                        if (select_button(localizer.Text("prop.edit","Edit") + "###poe_" + std::to_string(idx),
                                          c.edit_prop == row.name && c.edit_prop_type == row.type))
                            LoadPropDraft(c, row, snapshot->revision);
                        next();
                        if (button(localizer.Text("clip.copy","Copy") + "###poc_" + std::to_string(idx)))
                            pending_action = Json{{"action","open_object"},{"pinHop",row.name},{"clipboard",true},{"target",snapshot->target}};
                        next();
                        if (c.clipboard.has_value && c.clipboard.is_object) {
                            if (button(localizer.Text("clip.paste","Paste") + "###pop_" + std::to_string(idx)))
                                pending_action = Json{{"action","write_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                                      {"prop",row.name},{"type",row.type},{"value",Json{{"token",c.clipboard.obj_token}}}};
                            next();
                        }
                    }
                    if (button(row.value + " ->###jump_" + std::to_string(idx))) jump_hop = row.name;
                } else if (can_drill && row.meta == "struct") {
                    if (button(row.value + " ->###jstr_" + std::to_string(idx))) jump_hop = "struct:" + row.name;
                } else if (can_drill && row.meta == "array") {
                    if (button(row.value + " ->###jarr_" + std::to_string(idx))) jump_hop = "array:" + row.name;
                } else if (can_drill && row.meta == "fixed") {
                    if (button(row.value + " ->###jfix_" + std::to_string(idx))) jump_hop = "fixed:" + row.name;
                } else if (can_drill && row.meta == "map") {
                    if (button(row.value + " ->###jmap_" + std::to_string(idx))) jump_hop = "map:" + row.name;
                } else if (can_drill && row.meta == "set") {
                    if (button(row.value + " ->###jset_" + std::to_string(idx))) jump_hop = "set:" + row.name;
                } else if (can_edit_slice && !snapshot->busy && row.meta == "edit" && row.type == "BoolProperty" && row.raw.is_boolean()) {
                    const bool cur = row.raw.get<bool>();
                    if (select_button((cur ? localizer.Text("prop.bool_true","true") : localizer.Text("prop.bool_false","false")) + "###b_" + std::to_string(idx), cur)) {
                        pending_action = Json{{"action","write_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                              {"prop",row.name},{"type",row.type},{"value",!cur}};
                    }
                } else if (can_edit_slice && !snapshot->busy && row.meta == "edit" && IsEditableReflectedType(row.type)) {
                    if (select_button(localizer.Text("prop.edit","Edit") + "###pe_" + std::to_string(idx),
                                      c.edit_prop == row.name && c.edit_prop_type == row.type)) {
                        LoadPropDraft(c, row, snapshot->revision);
                        if (row.type == "EnumProperty" || row.type == "ByteProperty")
                            pending_action = Json{{"enumProp", row.name}};
                    }
                    next();
                    if (IsObjRefPropType(row.type)) {
                        if (c.clipboard.has_value && c.clipboard.is_object) {
                            if (button(localizer.Text("clip.paste","Paste") + "###pnp_" + std::to_string(idx)))
                                pending_action = Json{{"action","write_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                                      {"prop",row.name},{"type",row.type},{"value",Json{{"token",c.clipboard.obj_token}}}};
                            next();
                        }
                    } else {
                        if (button(localizer.Text("clip.copy","Copy") + "###pvc_" + std::to_string(idx))) {
                            c.clipboard = {true, false, 0, row.type, row.value, row.raw};
                            static_cast<void>(CopyTextToSystemClipboard(row.value));
                            c.feedback = 1;
                            c.until = Clock::now() + std::chrono::seconds(2);
                        }
                        next();
                        if (c.clipboard.has_value && !c.clipboard.is_object && c.clipboard.type == row.type) {
                            if (button(localizer.Text("clip.paste","Paste") + "###pvp_" + std::to_string(idx)))
                                pending_action = Json{{"action","write_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                                      {"prop",row.name},{"type",row.type},{"value",c.clipboard.raw_value}};
                            next();
                        }
                    }
                    text(row.value);
                } else {
                    text(row.value);
                }
                if (is_modified && can_edit_slice && !snapshot->busy) {
                    next();
                    if (button(localizer.Text("prop.restore_one","Restore") + "###pr_" + std::to_string(idx))) {
                        pending_action = Json{{"action","restore_prop"},{"target",snapshot->target},{"revision",snapshot->revision},
                                              {"prop",row.name}};
                    }
                    const std::array orig_args{std::string_view(mod_it->second)};
                    text(localizer.Format("prop.original","Original: {0}",orig_args));
                } else if (has_change) {
                    const std::array prev_args{std::string_view(chg_prev)};
                    text(localizer.Format("view.changed_from","Was: {0}",prev_args));
                }
            }
        }
        if (!jump_hop.empty()) {
            c.ref_path.push_back(std::move(jump_hop));
            c.array_page = 0;
            c.prop_page = 0;
            c.method_page = 0;
            ClearReflectedEditors(c);
            Refresh(c);
        } else if (!pending_action.is_null()) {
            Refresh(c, std::move(pending_action));
        }
        if (!any) text(localizer.Text("view.none","No matching properties"));
    }
}
void DrawPickOverlay(Inspector& c, const AnomalyUiServiceV1& ui, bool mouse_captured, bool lmb, bool rmb, bool esc, bool shift_down) {
    const bool lmb_pressed = lmb && !c.pick_prev_lmb;
    const bool rmb_pressed = rmb && !c.pick_prev_rmb;
    const bool esc_pressed = esc && !c.pick_prev_esc;
    c.pick_prev_lmb = lmb;
    c.pick_prev_rmb = rmb;
    c.pick_prev_esc = esc;

    if (!c.ui_picking) {
        c.wireframe_target.store({});
        return;
    }

    const auto& localizer = c.localizer;
    const bool over_ui = ui.frame_state && ((ui.frame_state(ui.user) & ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE) != 0);
    if (esc_pressed || (rmb_pressed && !over_ui)) {
        c.ui_picking = false;
        c.wireframe_target.store({});
        return;
    }

    const float mx = c.last_mouse_x.load();
    const float my = c.last_mouse_y.load();
    const float dx = mx - c.pick_cycle_x;
    const float dy = my - c.pick_cycle_y;
    const bool moved_away = (dx * dx + dy * dy) > (14.0f * 14.0f);
    if (moved_away || Clock::now() > c.pick_cycle_until) {
        c.pick_cycle_index = 0;
    }

    // Poll at ~50 ms for snappy live hover while cursor is over the game viewport
    if (!over_ui && Clock::now() >= c.ui_pick_next && !c.pending.load()) {
        c.ui_pick_next = Clock::now() + std::chrono::milliseconds(50);
        if (c.pick_submode == 0) SendQuery(c, Json{{"action", "pick_world"}, {"includeObb", false}});
        else SendQuery(c, Json{{"action", "pick_ui"}});
    }

    std::string line1, line2;
    if (c.pick_submode == 0) {
        const auto ws = c.world_pick_result.load();
        std::vector<AnomalyUiScreenPrimitiveV1> prims;
        if (c.has_mouse_pos.load() && !over_ui) {
            constexpr std::uint32_t cross_col = ANOMALY_RGBA_V1(80, 235, 255, 220);
            prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE, cross_col, mx - 9.0f, my, mx - 3.0f, my, 1.5f});
            prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE, cross_col, mx + 3.0f, my, mx + 9.0f, my, 1.5f});
            prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE, cross_col, mx, my - 9.0f, mx, my - 3.0f, 1.5f});
            prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE, cross_col, mx, my + 3.0f, mx, my + 9.0f, 1.5f});
        }
        if (ws && ws->available && !ws->items.empty()) {
            const std::size_t n = ws->items.size();
            const std::size_t active_idx = c.pick_cycle_index % n;
            const auto& hit = ws->items[active_idx];

            // Publish world-space 3D OBB corners + impact point for per-frame AHUD::Project (pixel-exact, zero DPI drift, zero lag)
            auto wf = std::make_shared<WireframeTarget>();
            wf->has_corners = hit.has_corners;
            wf->corners = hit.corners;
            wf->has_impact = true;
            wf->impact = hit.impact;
            c.wireframe_target.store(std::move(wf));

            if (const auto proj = c.projected_wireframe.load()) {
                if (proj->has_box) {
                    static constexpr std::array<std::array<std::size_t, 2>, 12> kEdges{{
                        {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}
                    }};
                    constexpr std::uint32_t box_col = ANOMALY_RGBA_V1(80, 235, 255, 235);
                    for (const auto& e : kEdges) {
                        if (proj->vis[e[0]] && proj->vis[e[1]]) {
                            prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE, box_col,
                                             proj->pts[e[0]][0], proj->pts[e[0]][1], proj->pts[e[1]][0], proj->pts[e[1]][1], 1.6f});
                        }
                    }
                }
                if (proj->has_impact) {
                    prims.push_back({sizeof(AnomalyUiScreenPrimitiveV1), ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_CIRCLE,
                                     ANOMALY_RGBA_V1(255, 230, 90, 235), proj->impact[0], proj->impact[1], 4.0f, 0.0f, 1.0f});
                }
            }

            char dbuf[32]{};
            std::snprintf(dbuf, sizeof(dbuf), "%.1fm", hit.distance / 100.0);
            const std::string target_label = (shift_down && !hit.comp_name.empty())
                ? (hit.comp_name + " (" + hit.comp_type + ")")
                : (hit.actor_name + " (" + hit.actor_type + ")");
            line1 = "[" + std::to_string(active_idx + 1) + "/" + std::to_string(n) + "] " + target_label + " · " + dbuf;
            line2 = localizer.Text("pick.hud_hint_world", "LMB: Inspect · Same spot: Cycle · Shift+LMB: Component · RMB/ESC: Exit");

            if (lmb_pressed && !over_ui && mouse_captured) {
                if (!moved_away && Clock::now() <= c.pick_cycle_until && n > 1) {
                    // Same-spot click: cycle to the next overlapping hit immediately
                    c.pick_cycle_index = (c.pick_cycle_index + 1) % n;
                    c.pick_cycle_x = mx;
                    c.pick_cycle_y = my;
                    c.pick_cycle_until = Clock::now() + std::chrono::seconds(4);
                    const auto& chosen = ws->items[c.pick_cycle_index];
                    const std::int32_t obj_idx = (shift_down && chosen.comp_index >= 0)
                        ? chosen.comp_index
                        : (chosen.actor_index >= 0 ? chosen.actor_index : chosen.comp_index);
                    if (obj_idx >= 0) SendQuery(c, Json{{"action", "open_object"}, {"index", obj_idx}, {"reusePickTab", true}});
                } else {
                    // New spot: raycast at exact click pixel and open hit[0] atomically on Game thread (zero stale hover mismatch!)
                    c.pick_cycle_index = 0;
                    c.pick_cycle_x = mx;
                    c.pick_cycle_y = my;
                    c.pick_cycle_until = Clock::now() + std::chrono::seconds(4);
                    EnqueueLocal(c, Json{{"action", "pick_world_click"}, {"hasScreen", true},
                                         {"screenX", mx}, {"screenY", my}, {"inspectComp", shift_down},
                                         {"filterJunk", c.pick_filter_junk != 0}, {"__noPending", true}});
                }
            }
        } else {
            c.wireframe_target.store({});
            if (lmb_pressed && !over_ui && mouse_captured) {
                c.pick_cycle_index = 0;
                c.pick_cycle_x = mx;
                c.pick_cycle_y = my;
                c.pick_cycle_until = Clock::now() + std::chrono::seconds(4);
                EnqueueLocal(c, Json{{"action", "pick_world_click"}, {"hasScreen", true},
                                     {"screenX", mx}, {"screenY", my}, {"inspectComp", shift_down},
                                     {"filterJunk", c.pick_filter_junk != 0}, {"__noPending", true}});
            }
            if (ws && ws->fastgeo_hit) {
                char dbuf[32]{};
                std::snprintf(dbuf, sizeof(dbuf), "%.1f", ws->fastgeo_dist / 100.0);
                const std::array fargs{std::string_view(dbuf)};
                line1 = localizer.Format("worldpick.fastgeo_note", "Note: Ray also hit a FastGeo static mesh surface at {0} m (no UObject Actor)", fargs);
                line2 = localizer.Text("pick.hud_hint_exit", "RMB / ESC to exit pick mode");
            } else {
                line1 = localizer.Text("worldpick.empty", "No 3D world actors hit under cursor");
                line2 = localizer.Text("pick.hud_hint_exit", "RMB / ESC to exit pick mode");
            }
        }
        if (!prims.empty() && ui.struct_size >= offsetof(AnomalyUiServiceV1, draw_screen_primitives) + sizeof(ui.draw_screen_primitives) &&
            ui.draw_screen_primitives) {
            ui.draw_screen_primitives(ui.user, prims.data(), prims.size());
        }
    } else {
        c.wireframe_target.store({});
        const auto us = c.ui_pick_result.load();
        if (us && us->available && !us->items.empty()) {
            const std::size_t n = us->items.size();
            const std::size_t active_idx = c.pick_cycle_index % n;
            const auto& hit = us->items[active_idx];
            line1 = "[" + std::to_string(active_idx + 1) + "/" + std::to_string(n) + "] " +
                    hit.name + " (" + hit.type + ") · " + std::to_string(hit.width) + "x" + std::to_string(hit.height);
            line2 = localizer.Text("pick.hud_hint_ui", "LMB: Inspect widget · Same spot: Cycle · RMB/ESC: Exit");
            if (lmb_pressed && !over_ui && mouse_captured) {
                std::size_t open_idx = active_idx;
                if (!moved_away && Clock::now() <= c.pick_cycle_until && n > 1) {
                    c.pick_cycle_index = (c.pick_cycle_index + 1) % n;
                    open_idx = c.pick_cycle_index;
                } else {
                    c.pick_cycle_index = 0;
                    open_idx = 0;
                }
                c.pick_cycle_x = mx;
                c.pick_cycle_y = my;
                c.pick_cycle_until = Clock::now() + std::chrono::seconds(4);
                const auto& chosen = us->items[open_idx];
                if (chosen.index >= 0) SendQuery(c, Json{{"action", "open_object"}, {"index", chosen.index}, {"reusePickTab", true}});
            }
        } else {
            line1 = localizer.Text("uipick.empty", "No visible UMG widgets under cursor");
            line2 = localizer.Text("pick.hud_hint_exit", "RMB / ESC to exit pick mode");
        }
    }

    if (!over_ui && !line1.empty() && c.has_mouse_pos.load() &&
        ui.struct_size >= offsetof(AnomalyUiServiceV1, overlay_text) + sizeof(ui.overlay_text) &&
        ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
        float w1{}, h1{}, w2{}, h2{};
        ui.overlay_measure_text(ui.user, StringView(line1), 0, &w1, &h1);
        if (!line2.empty()) ui.overlay_measure_text(ui.user, StringView(line2), 0, &w2, &h2);
        const float bw = std::max(w1, w2) + 18.0f;
        const float bh = h1 + (line2.empty() ? 0.0f : (h2 + 4.0f)) + 12.0f;
        float px = mx + 18.0f, py = my + 16.0f;
        if (ui.overlay_viewport_size) {
            float vw{}, vh{};
            ui.overlay_viewport_size(ui.user, &vw, &vh);
            if (vw > 0 && px + bw + 8.0f > vw) px = std::max(8.0f, mx - bw - 14.0f);
            if (vh > 0 && py + bh + 8.0f > vh) py = std::max(8.0f, my - bh - 14.0f);
        }
        ui.overlay_rect_filled(ui.user, px, py, bw, bh, ANOMALY_RGBA_V1(16, 20, 28, 228), 6.0f);
        ui.overlay_text(ui.user, px + 9.0f, py + 6.0f, StringView(line1), ANOMALY_RGBA_V1(110, 240, 255, 255), 0);
        if (!line2.empty())
            ui.overlay_text(ui.user, px + 9.0f, py + 6.0f + h1 + 4.0f, StringView(line2), ANOMALY_RGBA_V1(210, 220, 232, 235), 0);
    }
}

void ANOMALY_CALL Draw(void* raw,const AnomalyUiServiceV1* ui) noexcept {
    if (!raw || !ui || ui->struct_size < offsetof(AnomalyUiServiceV1,same_line)+sizeof(ui->same_line) ||
        !ui->text || !ui->button || !ui->checkbox || !ui->input_text || !ui->separator || !ui->filter_match ||
        !ui->same_line || !ui->input_double || !ui->begin_child || !ui->end_child ||
        !ui->begin_table || !ui->end_table || !ui->table_next_row || !ui->table_next_column) return;
    auto& c = *static_cast<Inspector*>(raw);
    try {
        bool got_mouse = false;
        bool mouse_captured = true;
        bool lmb = false, rmb = false, esc = false, shift_down = false;
        if (c.input && c.input->snapshot) {
            AnomalyInputSnapshotV1 inp{sizeof(inp)};
            if (c.input->snapshot(c.input->user, &inp).code == 0 && std::isfinite(inp.mouse_x) && std::isfinite(inp.mouse_y)) {
                mouse_captured = (inp.capture_flags & ANOMALY_INPUT_CAPTURE_V1_MOUSE) != 0;
                float mx = inp.mouse_x, my = inp.mouse_y;
                if (!mouse_captured && ui->struct_size >= offsetof(AnomalyUiServiceV1, overlay_viewport_size) + sizeof(ui->overlay_viewport_size) &&
                    ui->overlay_viewport_size) {
                    float vw{}, vh{};
                    ui->overlay_viewport_size(ui->user, &vw, &vh);
                    if (vw > 1.0f && vh > 1.0f) { mx = vw * 0.5f; my = vh * 0.5f; }
                }
                c.last_mouse_x.store(mx);
                c.last_mouse_y.store(my);
                c.has_mouse_pos.store(true);
                lmb = (inp.mouse_buttons & 1u) != 0;
                rmb = (inp.mouse_buttons & 2u) != 0;
                esc = (inp.keys[VK_ESCAPE / 8] & (1u << (VK_ESCAPE % 8))) != 0;
                shift_down = (inp.modifiers & ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0;
                got_mouse = true;
            }
        }
        if (!got_mouse) {
            POINT pt{};
            HWND fg = ::GetForegroundWindow();
            DWORD pid{};
            if (fg && ::GetWindowThreadProcessId(fg, &pid) && pid == ::GetCurrentProcessId() &&
                ::GetCursorPos(&pt) && ::ScreenToClient(fg, &pt)) {
                c.last_mouse_x.store(static_cast<float>(pt.x));
                c.last_mouse_y.store(static_cast<float>(pt.y));
                c.has_mouse_pos.store(true);
            }
            lmb = (::GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            rmb = (::GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            esc = (::GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
            shift_down = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        }
        const bool freeze_key = ((::GetAsyncKeyState(VK_F8) & 0x8000) != 0) ||
                                ((::GetAsyncKeyState(VK_MBUTTON) & 0x8000) != 0);
        if (freeze_key && !c.ui_freeze_down && (c.active_mode == 3 || c.ui_picking)) c.ui_picking = !c.ui_picking;
        c.ui_freeze_down = freeze_key;

        DrawPickOverlay(c, *ui, mouse_captured, lmb, rmb, esc, shift_down);

        int visible{};
        if (!Succeeded(c.windows->begin(c.windows->user,c.window,0,&visible))) return;
        struct End { Inspector& c; ~End(){ c.windows->end(c.windows->user,c.window); } } end{c};
        if (visible) {
            Contents(c,*ui);
            if (c.queued_action.has_value() && !c.pending.load()) {
                Json q = std::move(*c.queued_action);
                c.queued_action.reset();
                SendQuery(c, std::move(q));
            } else if (c.live && Clock::now() >= c.next && !c.ui_picking) {
                if (c.active_mode == 2) SendQuery(c, Json{{"action","hook_poll"}});
                else if (c.active_mode == 0 || c.active_mode >= FirstOpenTabMode) Refresh(c);
            }
        }
    } catch (...) {}
}
}
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) {
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out),1,0,anomaly::sdk::StringView("anomaly.object-inspector"),anomaly::sdk::StringView("Object Inspector"),
        anomaly::sdk::StringView("CCYellowStar2"),anomaly::sdk::StringView("1.2.0"),Load,Start,Stop,Unload,Update,Draw,nullptr};
    return anomaly::sdk::Ok();
}
