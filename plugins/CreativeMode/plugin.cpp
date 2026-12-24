#include "engine.hpp"
#include <anomaly/creative_mode_ipc.hpp>
#include <anomaly/sdk/camera_control.hpp>
#include "persistence.hpp"
#include "model_preview.hpp"
#include "asset_catalog.hpp"
#include "furniture_bindings.hpp"
#include "blueprint_files.hpp"
#include "blueprint_preview.hpp"
#include "blueprint_picker.hpp"
#include "selection.hpp"
#include "history.hpp"
#include "terrain_sculpt.hpp"
#include "capture_image.hpp"
#include "capabilities.hpp"
#include "owned_actors.hpp"
#include "mcp_scope.hpp"
#include "folder_tree.hpp"
#include "ui_layout.hpp"
#include <Windows.h>
#include <d3d12.h>
#include <atomic>
#include <deque>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <filesystem>

namespace creative_mode {
bool InvokeNative(Address entry, Address receiver, Address function, void* parameters,std::uint32_t* fault_code) noexcept {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, void*)>(entry)(
            reinterpret_cast<void*>(receiver), reinterpret_cast<void*>(function), parameters);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { if (fault_code) *fault_code = GetExceptionCode(); return false; }
}
bool InvokeAccessor(Address entry,Address receiver,Address* result) noexcept {
    __try { *result = reinterpret_cast<Address(__fastcall*)(Address)>(entry)(receiver); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool InvokeDeferredCapture(Address entry,Address receiver) noexcept {
    __try { reinterpret_cast<void(__fastcall*)(Address)>(entry)(receiver); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool InvokeVoid1(Address entry, Address receiver) noexcept {
    if (!entry || !receiver) return false;
    __try { reinterpret_cast<void(__fastcall*)(Address)>(entry)(receiver); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool InvokeVoid2(Address entry, Address receiver, Address arg1) noexcept {
    if (!entry || !receiver) return false;
    __try { reinterpret_cast<void(__fastcall*)(Address, Address)>(entry)(receiver, arg1); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool WriteNativeBytes(Address destination, const void* source, std::size_t size) noexcept {
    if (!destination || !source || !size) return false;
    __try { std::memcpy(reinterpret_cast<void*>(destination), source, size); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CollectObjectsByClassRaw(Address chunks, std::uint32_t count, std::uint32_t chunk_count,
                              std::uint32_t chunk_size, std::uint32_t item_stride,
                              std::uint32_t object_offset, std::uint32_t class_offset,
                              Address target_class, Address* out, std::size_t capacity,
                              std::size_t* out_count) noexcept {
    if (!chunks || !chunk_size || !item_stride || !target_class || !out || !capacity) return false;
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
                if (*reinterpret_cast<const Address*>(obj + class_offset) == target_class) {
                    if (written < capacity) out[written++] = obj;
                    else break;
                }
            }
        }
        if (out_count) *out_count = written;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (out_count) *out_count = written;
        return false;
    }
}
std::wstring NativeWide(std::string_view text) {
    const auto size = MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),nullptr,0);
    if (!size) return {};
    std::wstring value(size,L'\0'); MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),static_cast<int>(text.size()),value.data(),size); return value;
}
std::string NativeContentVersion() {
    std::wstring name(32768,L'\0'); const auto length = GetModuleFileNameW(nullptr,name.data(),static_cast<DWORD>(name.size()));
    if (!length || length >= name.size()) return {}; name.resize(length);
    const std::filesystem::path executable(name);
    std::vector<std::filesystem::path> files{executable};
    const auto archives = executable.parent_path().parent_path().parent_path()/L"Content"/L"Paks";
    std::error_code error;
    if (std::filesystem::is_directory(archives,error)) {
        for (const auto& item : std::filesystem::recursive_directory_iterator(archives,std::filesystem::directory_options::skip_permission_denied)) {
            const auto extension = item.path().extension().wstring();
            if (item.is_regular_file() && (extension == L".pak" || extension == L".utoc" || extension == L".ucas")) files.push_back(item.path());
        }
    }
    std::sort(files.begin(),files.end()); std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&](const void* data,std::size_t size) {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        for (std::size_t i = 0; i < size; ++i) { hash ^= bytes[i]; hash *= 1099511628211ULL; }
    };
    // Version identity for disposable catalog data only. Archive metadata also
    // invalidates patches that update content without replacing the executable.
    for (const auto& file : files) {
        const auto path = file.native(); const auto size = std::filesystem::file_size(file);
        const auto changed = std::filesystem::last_write_time(file).time_since_epoch().count();
        mix(path.data(),path.size()*sizeof(wchar_t)); mix(&size,sizeof(size)); mix(&changed,sizeof(changed));
    }
    return "content-"+std::to_string(hash);
}
bool QueryAssetRecords(Address entry,Address registry,const NativeAssetPath& type,NativeArray& records) noexcept {
    __try { return reinterpret_cast<bool(__fastcall*)(Address,const NativeAssetPath*,NativeArray*,bool)>(entry)(registry,&type,&records,true); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool FreeNativeMemory(Address free_memory,Address allocation) noexcept {
    if (!allocation) return true;
    __try { reinterpret_cast<void(__fastcall*)(Address)>(free_memory)(allocation); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ReleaseAssetRecords(Address destroy,Address free_memory,NativeArray records) noexcept {
    if (!records.data) return true;
    __try {
        reinterpret_cast<void(__fastcall*)(Address,std::int32_t)>(destroy)(records.data,records.count);
        reinterpret_cast<void(__fastcall*)(Address)>(free_memory)(records.data); return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ExportSharedNative(Address resource,Address* shared_handle) noexcept {
    __try {
        ID3D12Device* device{};
        auto* texture = reinterpret_cast<ID3D12Resource*>(resource);
        if (FAILED(texture->GetDevice(__uuidof(ID3D12Device),reinterpret_cast<void**>(&device))) || !device) return false;
        HANDLE shared{};
        const auto result = device->CreateSharedHandle(texture,nullptr,GENERIC_ALL,nullptr,&shared);
        device->Release();
        if (FAILED(result)) return false;
        *shared_handle = reinterpret_cast<Address>(shared); return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
void CloseSharedNative(Address shared_handle) noexcept {
    if (shared_handle) CloseHandle(reinterpret_cast<HANDLE>(shared_handle));
}

}

namespace {
using namespace creative_mode;
using anomaly::sdk::StringView;
constexpr std::uint32_t kCameraPriority = 4;
enum class Action { refresh, preview, place, cancel, move, duplicate, remove, clear, save, restore,
                    select_aim, select_screen, freeze_preview, drop_asset, stop_restore, select_item, deselect, follow_preview, preview_blueprint, blueprint_mode,
                    select_rect,select_all,select_same_asset,copy,paste,group,ungroup,undo,redo,rename_group,toggle_lock,snap_selection,replace_asset,set_collision,snap_preview,
                    toggle_hide,unhide_all,naturalize_ground,naturalize_yaw,naturalize_scale,teleport_to_camera,
                    pick_native,select_native,deselect_native,toggle_native_hide,snap_native_ground,restore_native,restore_all_native,
                    move_native,set_native_custom_data,clone_native_to_placed,
                    set_preview_custom_data,set_custom_data,set_light,set_source_light_enabled,interact_furniture,scan_nearby,cancel_nearby,select_nearby,
                    save_native_plan,apply_native_plan,delete_native_plan };
struct NearbyResults {
    Vector center{};
    std::vector<NativeEdit> items;
    bool truncated{};
};
struct NearbyJob {
    Engine::AreaCursor cursor;
    NearbyResults results;
    double radius{};
    std::string query;
    bool colorable{};
    std::shared_ptr<const NativePlans> plans;
    std::size_t plan_index{};
    std::vector<Vector> centers;
    std::size_t center_index{};
    std::uint64_t revision{};
};
struct Command {
    Action action{};
    Handle world;
    Settings settings;
    std::uint64_t id{};
    Pose pose;
    bool collision{true};
    editor::Point cursor{};
    Vector surface_normal{0,0,1};
    bool has_surface{};
    std::shared_ptr<const Blueprint> blueprint;
    SelectionMode selection_mode{};
    editor::Point cursor_end{};
    bool combine{true};
    bool anchor_pose{};
    bool repeat_duplicate{true};
    bool align_to_ground{};
    bool expand_group{true};
    bool keep_preview{};
    std::string group_name;
    std::vector<float> custom_data;
    std::int32_t custom_data_index{-1};
    float custom_data_value{};
    bool reset_color_slot{};
    std::uint64_t color_gesture{};
    std::vector<std::uint64_t> color_targets;
    std::shared_ptr<const NearbyResults> nearby;
    std::vector<std::size_t> nearby_indices;
    std::shared_ptr<const NativePlans> plans;
    std::string plan_name;
    std::optional<PointLightSettings> light;
    bool source_light_enabled{true};
    std::string furniture_class;
};
struct SceneView {
    const SceneSnapshot* snapshot{};
    std::size_t size() const noexcept { return snapshot ? snapshot->size() : 0; }
    bool empty() const noexcept { return !snapshot || snapshot->empty(); }
    const LiveItem& operator[](std::size_t i) const noexcept { return (*snapshot)[i]; }
    const LiveItem& front() const noexcept { return snapshot->front(); }
    const LiveItem& back() const noexcept { return snapshot->back(); }
    SceneSnapshot::ConstIterator begin() const noexcept { return snapshot ? snapshot->begin() : SceneSnapshot::ConstIterator{}; }
    SceneSnapshot::ConstIterator end() const noexcept { return snapshot ? snapshot->end() : SceneSnapshot::ConstIterator{}; }
};
struct SelectionSummary {
    std::size_t collision_on{};
    std::size_t collision_off{};
    bool any_custom_data{};
    bool any_locked{};
    bool any_hidden{};
    std::size_t focused_same_asset_count{};
    std::string uniform_asset;
    bool multiple_assets{};
    std::unordered_map<std::uint32_t, std::size_t> group_counts;
};
struct View {
    Handle world;
    std::string world_path, status;
    std::string catalog_error;
    bool ready{}, scanning{}, has_preview{}, restoring{}, camera_valid{}, free_cam_active{}, free_cam_failed{}, player_valid{};
    bool streaming_available{}, teleport_available{};
    Pose camera_pose;
    Vector player_position{};
    std::uint32_t scan_index{}, scan_count{};
    std::uint64_t focus{};
    std::shared_ptr<const std::vector<Asset>> catalog = std::make_shared<const std::vector<Asset>>();
    std::shared_ptr<const SceneSnapshot> scene = std::make_shared<const SceneSnapshot>();
    SceneView items;
    std::optional<LiveItem> focused_item;
    std::optional<LiveItem> preview;
    struct { std::string world; std::size_t count{}; } saved;
    std::uint64_t edit_revision{};
    bool preview_follow{};
    bool blueprint_preview{},blueprint_placing{};
    std::size_t blueprint_ready{},blueprint_total{};
    std::uint64_t blueprint_id{};
    Pose blueprint_pose;
    std::string blueprint_error;
    std::shared_ptr<const std::vector<std::uint64_t>> selected_ids_ptr{std::make_shared<const std::vector<std::uint64_t>>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> selected_set{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::span<const std::uint64_t> selected_ids;
    std::shared_ptr<const SelectionSummary> selection_summary{std::make_shared<const SelectionSummary>()};
    Pose selection_pose;
    std::optional<double> ground_anchor_z;
    bool selection_ready{true};
    std::size_t clipboard_count{};
    bool can_undo{},can_redo{},history_busy{};
    std::string edit_feedback;
    std::shared_ptr<const GroupNames> group_names{std::make_shared<const GroupNames>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> locked_ids{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> hidden_ids{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::shared_ptr<const std::vector<NativeEdit>> native_edits{std::make_shared<const std::vector<NativeEdit>>()};
    std::vector<std::uint64_t> selected_native_ids;
    SelectionInfo selection_info;
    std::shared_ptr<const NearbyResults> nearby;
    std::shared_ptr<const NativePlans> plans{std::make_shared<const NativePlans>()};
    std::size_t scanned{}, scan_total{};
    bool nearby_busy{}, applying_plan{};
    std::string nearby_message;
};
struct SceneRow {
    std::size_t index{},count{};
    std::uint32_t group{};
    bool member{};
    bool locked{};
    bool hidden{};
};
struct RenderState {
    Settings settings;
    char filter[129]{}, asset[513]{};
    char scene_filter[129]{};
    char nearby_query[129]{}, plan_name[97]{};
    std::size_t nearby_page{};
    std::weak_ptr<const NearbyResults> nearby_page_source;
    std::string confirm_delete;
    std::shared_ptr<const SceneSnapshot> scene_snapshot;
    std::shared_ptr<const std::unordered_set<std::uint64_t>> scene_locked_snapshot;
    std::shared_ptr<const std::unordered_set<std::uint64_t>> scene_hidden_snapshot;
    std::shared_ptr<const GroupNames> scene_names_snapshot;
    std::unordered_set<std::uint32_t> expanded_groups;
    std::unordered_set<std::uint32_t> expanded_native_groups;
    std::uint64_t scene_expanded_revision{};
    std::uint64_t scene_built_expanded_revision{};
    enum class SceneFilter : std::uint8_t { all, hidden, locked, no_collision };
    SceneFilter scene_status_filter{SceneFilter::all};
    SceneFilter scene_built_status_filter{SceneFilter::all};
    std::string scene_query;
    std::vector<SceneRow> scene_rows;
    std::vector<std::size_t> scene_matches;
    std::uint64_t scene_focus{};
    bool scene_properties{};
    FolderTree folder_tree;
    std::shared_ptr<const std::vector<Asset>> folder_tree_catalog;
    std::uint32_t folder_tree_category{99};
    std::string folder_tree_search;
    bool folder_tree_sort_by_count{true};
    std::unordered_set<std::string> expanded_folders{"/Game/"};
    char folder_filter[129]{};
    std::string folder_rows_filter;
    std::uint64_t folder_tree_revision{}, folder_rows_revision{};
    std::vector<FolderTreeRow> folder_rows;
    bool categories_open{true}, bookmarks_open{true}, folders_open{true};
    char blueprint_file[4097]{};
    char blueprint_filter[129]{};
    std::string blueprint_picker_error;
    std::uint64_t seen_blueprint_revision{};
    std::string auto_preview_blueprint_path;
    std::string last_scanned_blueprint_dir;
    std::size_t last_scanned_recent_count{SIZE_MAX};
    bool ui_blueprint_pending{};
    Pose pose;
    bool collision{true};
    std::uint64_t selected{}, last_focus{};
    std::size_t catalog_page{}, catalog_page_size{}, item_page{}, item_page_size{};
    std::uint64_t last_edit_revision{};
    std::uint64_t next_gesture{};
    std::vector<Handle> reserved_keys;
    std::uint8_t reserve_keys_mode{};
    std::uint32_t naming_group{};
    std::uint64_t naming_revision{};
    char group_name[129]{};
    editor::Drag drag;
    AnomalyInputSnapshotV1 previous_input{sizeof(previous_input)};
    int hover_axis{-1};
    editor::Mode hover_mode{};
    PreviewTextures textures;
    bool orbit_dragging{},preview_reported{};
    editor::Point orbit_mouse{};
    std::uint64_t viewer_input_sequence{},next_viewer_capture{};
    std::string dragging_asset;
    editor::Point dragging_start{};
    bool dragging_live{};
    double dragging_yaw_delta{};
    double dragging_scale_ratio{1.0};
    std::uint64_t dragging_wheel_sequence{};
    std::string hovered_asset;
    std::uint64_t hovered_asset_since{};
    struct PendingDrop {
        std::string asset;
        editor::Point cursor{};
        Handle world{};
        bool snap{};
        bool had_live_preview{};
        double yaw_delta{};
        double scale_ratio{1.0};
    };
    std::optional<PendingDrop> pending_drop;
    AnomalyInputSnapshotV1 input{sizeof(input)};
    bool left_pressed{},left_released{};
    bool selecting{};
    editor::Point selection_start{},selection_end{};
    bool selection_additive{};
    ULONGLONG last_pick_time{};
    editor::Point last_pick_pos{};
    std::shared_ptr<const std::vector<Asset>> filtered_catalog;
    std::vector<std::size_t> filtered;
    std::string filtered_text,filtered_folder;
    std::uint32_t filtered_category{99};
    std::uint64_t filtered_revision{},filtered_built_revision{};
    bool focus_browse_tab{};
    std::string pending_locate_asset;
    std::string variant_asset;
    std::vector<float> catalog_custom_data;
    bool variant_picker_open{};
    bool scene_variant_picker_open{};
    bool native_variant_picker_open{};
    std::size_t catalog_slot_page{}, placed_slot_page{}, native_slot_page{};
    std::string active_slot;
    std::uint64_t slot_gesture{};
    Pose native_pose;
    std::uint64_t native_pose_revision{}, native_pose_id{};
    bool brush_mode{};
    bool terrain_mode{},terrain_hover{},terrain_drawing{};
    double brush_yaw_delta{};
    double brush_scale_ratio{1.0};
    std::uint64_t brush_wheel_sequence{};
    std::uint64_t brush_rng{0x9e3779b97f4a7c15ull};
    enum class FreeCamDrag : std::uint8_t { none, look, pan, orbit };
    bool free_cam_active{};
    bool world_edit_mode{};
    Handle free_cam_world{};
    Pose free_cam_pose{};
    Pose free_cam_entry_pose{};
    Handle cam_bookmarks_world{};
    std::array<std::optional<Pose>, 4> cam_bookmarks{};
    FreeCamDrag free_cam_drag{};
    editor::Point free_cam_drag_start{};
    editor::Point free_cam_last_mouse{};
    bool free_cam_moved{};
    Vector free_cam_orbit_pivot{};
    std::uint64_t free_cam_wheel_sequence{};
};
struct TerrainInput {
    Handle world{};
    editor::Point cursor{};
    TerrainOp op{};
    double radius{},strength{};
    bool pressed{},held{},released{};
};
struct TerrainEditor {
    std::optional<std::uint64_t> revision;
    std::size_t scene_size{};
    std::vector<TerrainPatch> tiles;
    std::vector<HistoryObject> originals;
    std::vector<Vector> ring;
    std::optional<Vector> last;
    editor::Point last_cursor{};
    float spacing{};
    ULONGLONG timestamp{};
    double level{};
    bool down{};
};
struct FreeCamIntent {
    Handle world{};
    bool active{};
    bool stream{};
    Pose pose;
};
struct DropPreviewIntent {
    Handle world{};
    std::string asset;
    editor::Point cursor{};
    Settings settings;
    bool snap{};
    std::vector<float> custom_data;
};
class CreativeMcp;
enum class SpawnMode : std::uint8_t { raw, anchor, surface };
// Provenance belongs to the placement request, never to the saved Item.
enum class FurniturePolicy { strict, automatic };
struct QueuedSpawn {
    Item item;
    SpawnMode mode{SpawnMode::raw};
    bool align_surface{};
    bool ignore_placed{};
    FurniturePolicy furniture_policy{FurniturePolicy::strict};
    QueuedSpawn() = default;
    QueuedSpawn(Item value, SpawnMode m = SpawnMode::raw, bool align = false, bool ignore = false)
        : item(std::move(value)), mode(m), align_surface(align), ignore_placed(ignore) {}
};
struct Context {
    bool external_camera{};
    ULONGLONG external_camera_deadline{};
    Handle camera_endpoint{};
    struct CameraBuild {
        bool active{},restoring{};
        std::size_t visible{},restore_cursor{},restore_failures{};
        std::vector<std::pair<std::uint64_t,bool>> original;
    } camera_build;
    const AnomalyHostApiV1* host{};
    anomaly::sdk::Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyWindowServiceV1* window{};
    const AnomalyInputServiceV1* input{};
    const AnomalyUe5AhudServiceV1* ahud{};
    const AnomalyUe5StreamingSourceServiceV1* streaming_source{};
    anomaly::sdk::CameraControl camera_control;
    const AnomalyNtePlayerTeleportServiceV1* player_teleport{};
    const AnomalyGameLifecycleServiceV1* game_lifecycle{};
    AnomalyGenerationHandleV1 game_stop_cleanup{};
    Handle window_handle{}, toolbar_handle{}, ahud_subscription{};
    std::unique_ptr<CatalogNames> names;
    std::unique_ptr<Engine> engine;
    Persistence persistence;
    AssetCatalog assets;
    BlueprintFiles blueprint_files;
    BlueprintPicker blueprint_picker;
    std::unique_ptr<CreativeMcp> mcp;
    const AnomalyIpcServiceV1* inspector_ipc{};
    Handle inspector_endpoint{};
    RenderState render;
    std::atomic<std::shared_ptr<const View>> view{std::make_shared<const View>()};
    std::atomic<std::uint64_t> highlight{};
    std::atomic<std::uint64_t> active_color_gesture{};
    std::atomic<std::shared_ptr<const editor::Frame>> editor_frame;
    std::atomic<std::shared_ptr<const Settings>> editor_settings;
    std::atomic<int> pending_disable_puddles{-1};
    double puddle_check_in{};
    std::atomic<bool> snap_input{},snap_grid_requested{},editor_interactive{};
    std::atomic<std::shared_ptr<const editor::TransformIntent>> drag_intent;
    std::atomic<std::shared_ptr<const DropPreviewIntent>> drop_preview_intent;
    std::atomic<std::shared_ptr<const FreeCamIntent>> free_cam_intent;
    std::atomic<std::shared_ptr<const BrowserRequests>> browser_requests;
    std::atomic<std::shared_ptr<const GpuCapture>> gpu_capture;
    std::atomic<std::uint64_t> gpu_ack{};
    ModelPreview model_preview;
    std::mutex requests_mutex;
    std::vector<TerrainInput> terrain_input;
    TerrainEditor terrain_editor;
    std::deque<Command> requests;
    std::deque<QueuedSpawn> restore_queue;
    Handle world{};
    std::string world_path, status;
    SavedLayout saved;
    std::shared_ptr<const std::vector<Asset>> catalog = std::make_shared<const std::vector<Asset>>();
    SceneStore items;
    std::shared_ptr<const SceneSnapshot> published_items{std::make_shared<const SceneSnapshot>()};
    std::shared_ptr<const GroupNames> published_names{std::make_shared<const GroupNames>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> published_locked{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> published_hidden{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::shared_ptr<const std::vector<std::uint64_t>> published_selected_ids{std::make_shared<const std::vector<std::uint64_t>>()};
    std::shared_ptr<const std::unordered_set<std::uint64_t>> published_selected_set{std::make_shared<const std::unordered_set<std::uint64_t>>()};
    std::shared_ptr<const SelectionSummary> published_selection_summary{std::make_shared<const SelectionSummary>()};
    std::optional<LiveItem> published_focused_item;
    Pose published_selection_pose{};
    SelectionInfo published_selection_info{};
    std::uint64_t published_summary_edit_rev{UINT64_MAX}, published_summary_scene_rev{UINT64_MAX}, published_summary_items_ver{UINT64_MAX};
    bool published_summary_assembly_ready{};
    std::uint64_t names_revision{}, published_names_revision{UINT64_MAX};
    std::uint64_t locked_revision{}, published_locked_revision{UINT64_MAX};
    std::uint64_t hidden_revision{}, published_hidden_revision{UINT64_MAX};
    std::uint64_t native_revision{}, published_native_revision{UINT64_MAX};
    std::uint64_t published_scene_version{UINT64_MAX};
    std::unordered_set<std::uint64_t> locked_ids;
    std::unordered_set<std::uint64_t> hidden_ids;
    std::unordered_set<std::uint64_t> selected_set;
    std::vector<NativeEdit> native_edits;
    std::optional<NearbyJob> nearby_job;
    std::shared_ptr<const std::vector<NativeEdit>> applied_plan;
    std::shared_ptr<const NearbyResults> nearby;
    std::string nearby_message;
    std::shared_ptr<const std::vector<NativeEdit>> published_native{std::make_shared<const std::vector<NativeEdit>>()};
    std::vector<std::uint64_t> selected_native_ids;
    std::uint64_t next_native_id{1};
    std::uint32_t next_native_group_id{1};
    struct NativeDragSession {
        std::uint64_t gesture{};
        Pose root_start;
        std::vector<std::pair<std::uint64_t, Pose>> members;
    } native_drag, native_drag_clone;
    editor::Point last_native_pick_cursor{};
    bool has_last_native_pick{};
    std::uint64_t published_revision{UINT64_MAX};
    ULONGLONG published_at{};
    std::size_t renewal_cursor{};
    PlacedRenewals renewals;
    std::optional<LiveItem> preview;
    std::optional<BlueprintPreview> blueprint_preview;
    std::vector<std::uint64_t> selected_ids,spawn_selection;
    std::uint64_t promoted_selected_id{};
    std::optional<SelectionAssembly> selection_assembly;
    std::shared_ptr<const Blueprint> clipboard;
    bool select_spawned{};
    struct DuplicateChain {
        std::vector<std::uint64_t> active_ids;
        Vector source_anchor{};
        editor::Quaternion source_rot{0,0,0,1};
        Vector spawned_anchor{};
        editor::Quaternion spawned_rot{0,0,0,1};
        editor::Quaternion group_base_rot{0,0,0,1};
        editor::RepeatStep step{};
        bool has_step{};
        bool awaiting_spawn{};
    } duplicate_chain;
    struct DragClone {
        std::uint64_t gesture{};
        std::vector<std::uint64_t> left_ids;
        Vector source_anchor{};
        editor::Quaternion source_rot{0,0,0,1};
    } drag_clone;
    EditHistory history;
    std::optional<HistoryReplay> history_replay;
    GroupNames group_names;
    std::string edit_feedback;
    ULONGLONG feedback_until{};
    std::deque<LiveItem> discarded_previews;
    std::string blueprint_error;
    std::optional<editor::Point> pending_pick;
    std::optional<editor::Point> pending_rect_end;
    SelectionMode pending_selection_mode{};
    bool pending_expand_group{true};
    LiveItem load_anchor;
    LiveItem free_cam_actor;
    Handle saved_view_target{}, free_cam_controller{}, free_cam_pawn{};
    Handle session_world{};
    bool free_cam_active{}, free_cam_failed{}, streaming_override_armed{};
    Pose streaming_pose;
    ULONGLONG streaming_refresh_at{};
    bool player_valid{};
    Vector player_position{};
    std::optional<Command> waiting_command;
    std::string loading_path;
    std::string asset_inspection_timeout;
    bool asset_inspection_loading{};
    std::uint64_t loading_deadline{};
    std::int32_t load_uuid{};
    Settings preview_settings;
    AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
    std::uint64_t next_id{1}, focus{}, edit_revision{}, scene_revision{};
    std::uint64_t naturalize_rng{0x9e3779b97f4a7c15ull};
    struct {
        Handle world{};
        std::uint64_t id{};
        bool preview{};
        double x{}, y{}, bottom_offset{};
        bool valid{};
    } ground_cache;
    std::optional<double> ground_anchor_z;
    std::optional<Vector> ground_point, ground_normal;
    double renew_in{};
    bool active{}, prepared{}, bindings_valid{}, scanning{}, ready{}, camera_valid{}, preview_follow{};
};
namespace camera_bridge { void Stop(Context& c) noexcept; }
void StopFreeCamera(Context& c) noexcept;
bool RestoreTrackedNative(Context& c) noexcept {
    bool success = true;
    if (!c.engine) return true;
    try { c.engine->RestorePuddles(); }
    catch (...) { success = false; }
    for (auto& edit : c.native_edits) {
        try { c.engine->RestoreNative(edit); }
        catch (...) { success = false; }
    }
    return success;
}
AnomalyStatusV1 ANOMALY_CALL RestoreTrackedNativeOnStop(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    auto& c = *static_cast<Context*>(raw);
    camera_bridge::Stop(c);
    StopFreeCamera(c);
    return RestoreTrackedNative(c)
        ? anomaly::sdk::Ok()
        : AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED, 0, StringView("CreativeMode native restoration failed")};
}
std::size_t SceneLimit(const Context& c) {
    const auto settings = c.editor_settings.load();
    return settings ? settings->object_limit : Limits::DefaultSceneItems;
}
void Status(Context& c, std::string message, bool failed = false) {
    if (c.status == message) return;
    c.status = std::move(message);
    if (c.core && c.core->log)
        c.core->log(c.core->user, failed ? ANOMALY_CORE_LOG_LEVEL_V1_WARNING : ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            StringView("CreativeMode: " + c.status));
}
void TouchHistory(Context& c, std::uint64_t id) {
    if (c.history.IsSparse()) {
        if (const auto* item = c.items.Find(id)) c.history.RecordBefore(id, item->item);
    }
}
void RecordAddedHistory(Context& c, std::uint64_t id) {
    if (c.history.IsSparse()) c.history.RecordAdded(id);
}
std::size_t PushSceneItem(Context& c, LiveItem item) {
    const auto id = item.id;
    const auto idx = c.items.Push(std::move(item));
    RecordAddedHistory(c, id);
    return idx;
}
std::optional<LiveItem> EraseSceneItem(Context& c, std::uint64_t id) {
    TouchHistory(c, id);
    return c.items.EraseById(id);
}
void ReplaceSceneItem(Context& c, std::size_t idx, LiveItem replacement) {
    TouchHistory(c, c.items[idx].id);
    c.items.ReplaceAt(idx, std::move(replacement));
}
void SetItemGroups(Context& c, std::size_t idx, std::uint32_t group, std::vector<std::uint32_t> subgroups) {
    TouchHistory(c, c.items[idx].id);
    c.items.SetGroups(idx, group, std::move(subgroups));
}
LiveItem& MutableSceneItem(Context& c, std::size_t idx) {
    TouchHistory(c, c.items[idx].id);
    return c.items.MutableAt(idx);
}
void AppendIgnoredAuxiliaryActors(Context& c,std::vector<Address>& ignored) {
    c.engine->AppendIsmContainerActors(ignored);
    for (const auto& item : c.discarded_previews) AppendIgnoredItemActors(*c.engine,item,ignored);
    if (c.preview) AppendIgnoredItemActors(*c.engine,*c.preview,ignored);
    if (c.blueprint_preview) {
        AppendIgnoredItemActors(*c.engine,c.blueprint_preview->root,ignored);
        for (const auto& item : c.blueprint_preview->items) AppendIgnoredItemActors(*c.engine,item,ignored);
    }
    if (c.selection_assembly) AppendIgnoredItemActors(*c.engine,c.selection_assembly->root,ignored);
    AppendIgnoredItemActors(*c.engine,c.load_anchor,ignored);
    AppendIgnoredItemActors(*c.engine,c.free_cam_actor,ignored);
}
void AppendIgnoredSceneActors(Context& c,std::vector<Address>& ignored) {
    for (std::size_t slot = 0; slot < c.items.ActorCount(); ++slot)
        AppendIgnoredItemActors(*c.engine,c.items[c.items.ActorIndex(slot)],ignored);
    AppendIgnoredAuxiliaryActors(c,ignored);
}
void AppendIgnoredSceneActorsAtXY(Context& c, double x, double y, double margin, std::vector<Address>& ignored) {
    if (c.items.ActorCount())
        c.items.QueryXY(x, y, margin, [&](std::size_t, const LiveItem& item) { AppendIgnoredItemActors(*c.engine, item, ignored); });
    AppendIgnoredAuxiliaryActors(c,ignored);
}
void EditFeedback(Context& c,std::string text) { c.edit_feedback = std::move(text); c.feedback_until = GetTickCount64()+3500; }
void WarnFurnitureFallback(Context& c,std::string_view path,std::string_view reason) {
    const std::array args{path,reason};
    const auto message = c.localizer.Format("warning.furniture_fallback","Using a static mesh because automatic furniture binding failed for {0} ({1})",args);
    Status(c,message,true);
    EditFeedback(c,message);
}
bool EnsureWorldAsset(Context& c,std::string_view path) {
    const bool timed_out = c.asset_inspection_loading && c.asset_inspection_timeout == path;
    if (timed_out) c.asset_inspection_timeout.clear();
    if (c.engine->MeshLoaded(path)) return true;
    if (timed_out) throw std::runtime_error(c.localizer.Text("error.asset_timeout","The asset could not be loaded in time; select it again to retry"));
    if (!AssetPath(path)) throw std::runtime_error(c.localizer.Text("error.mesh","The engine did not accept this mesh"));
    const bool new_request = c.loading_path != path;
    const auto now = GetTickCount64();
    if (!new_request && now > c.loading_deadline)
        throw std::runtime_error(c.localizer.Text("error.asset_timeout","The asset could not be loaded in time; select it again to retry"));
    const bool anchor_alive = c.load_anchor.actor.id && c.engine->Alive(c.load_anchor);
    if (new_request || !anchor_alive) {
        if (!c.asset_inspection_loading) c.asset_inspection_timeout.clear();
        if (!anchor_alive)
            c.load_anchor = c.engine->SpawnAuxiliary("/Script/Engine.StaticMeshActor",Pose{});
        c.engine->RequestMesh(path,c.load_anchor.actor,++c.load_uuid);
        c.loading_path = path;
        // Replacing a collected callback target resumes the same bounded wait.
        if (new_request) c.loading_deadline = now+30000;
        const std::array args{path}; Status(c,c.localizer.Format("status.asset_loading","Loading the selected asset asynchronously: {0}",args));
    }
    return false;
}
bool EnsureMeshAssets(Context& c,const Item& item,bool preview = false) {
    if (!EnsureWorldAsset(c,item.asset)) return false;
    if (item.source_mesh && !EnsureWorldAsset(c,item.source_mesh->asset)) return false;
    if (!preview || item.furniture_class.empty())
        for (const auto& source : item.source_lights) if (!EnsureWorldAsset(c,source.asset)) return false;
    return true;
}
bool EnsureItemAssets(Context& c,const Item& item) {
    return EnsureMeshAssets(c,item) && (item.furniture_class.empty() || EnsureWorldAsset(c,item.furniture_class));
}
bool EnsureAutomaticClass(Context& c,std::string& path) {
    if (path.empty()) return true;
    try { return EnsureWorldAsset(c,path); }
    catch (const std::runtime_error& error) {
        if (c.engine->Faulted()) throw;
        WarnFurnitureFallback(c,path,error.what());
        // Keep the expired deadline until anchor cleanup so identical queued items share it.
        path.clear();
        return true;
    }
}
bool EnsurePlacementAssets(Context& c,Item& item,FurniturePolicy policy) {
    if (policy == FurniturePolicy::strict) return EnsureItemAssets(c,item);
    return EnsureMeshAssets(c,item) && EnsureAutomaticClass(c,item.furniture_class);
}
bool SelectionReady(const Context& c) {
    return c.selected_ids.size() <= 1 ? !c.selection_assembly : (c.selection_assembly && c.selection_assembly->Ready());
}
Pose SelectionPose(const Context& c) {
    if (c.selected_ids.empty()) return {};
    if (c.selection_assembly && !c.selection_assembly->retiring) return c.selection_assembly->root.item.pose;
    if (c.selected_ids.size() == 1) {
        if (const auto* item = c.items.Find(c.selected_ids.front())) return item->item.pose;
    }
    const auto bounds = ItemBounds(c.items,c.selected_ids); Pose pose;
    for (std::size_t a = 0; a < 3; ++a) pose.position[a] = std::midpoint(bounds[0][a],bounds[7][a]);
    return pose;
}
void PruneSingleNativeGroups(Context& c) {
    std::unordered_map<std::uint32_t, std::size_t> counts;
    for (const auto& edit : c.native_edits) if (edit.group) ++counts[edit.group];
    for (auto& edit : c.native_edits) if (edit.group && counts[edit.group] < 2) edit.group = 0;
}
void PruneUnmodifiedNative(Context& c) {
    std::erase_if(c.native_edits, [&](const NativeEdit& edit) {
        return !Contains(c.selected_native_ids, edit.id) && !IsNativeModified(edit);
    });
}
struct NativeRestoreResult { std::size_t restored{}, skipped{}; };
NativeRestoreResult RestoreNativeTargets(Context& c, std::span<const std::uint64_t> ids, bool all) {
    std::exception_ptr failure;
    std::unordered_set<std::uint64_t> skipped;
    for (auto& edit : c.native_edits) {
        if (!all && !Contains(ids, edit.id)) continue;
        try {
            if (!c.engine->RestoreNative(edit)) skipped.insert(edit.id);
        } catch (...) {
            if (!failure) failure = std::current_exception();
            continue;
        }
        std::erase(c.selected_native_ids, edit.id);
        edit.id = 0;
    }
    c.history.ForgetUnavailable(skipped);
    const auto removed = std::erase_if(c.native_edits, [](const NativeEdit& edit) { return !edit.id; });
    c.native_drag = {};
    if (all && c.native_edits.empty()) {
        c.next_native_group_id = 1;
        c.applied_plan.reset();
    }
    PruneSingleNativeGroups(c);
    if (!failure) PruneUnmodifiedNative(c);
    c.ground_cache = {};
    c.editor_frame.store({});
    ++c.edit_revision;
    ++c.scene_revision;
    ++c.native_revision;
    if (failure) std::rethrow_exception(failure);
    return {removed - skipped.size(), skipped.size()};
}
std::uint32_t NativeSelectionSingleGroup(const std::vector<NativeEdit>& edits, std::span<const std::uint64_t> ids) {
    if (ids.size() < 2) return 0;
    std::uint32_t group{};
    for (const auto id : ids) {
        const auto found = std::find_if(edits.begin(), edits.end(), [&](const NativeEdit& e) { return e.id == id; });
        if (found == edits.end() || !found->group) return 0;
        if (!group) group = found->group;
        else if (found->group != group) return 0;
    }
    if (!group) return 0;
    for (const auto& edit : edits) {
        if (edit.group == group && !Contains(ids, edit.id)) return 0;
    }
    return group;
}
std::vector<Item> NativeCloneItems(const Context& c, std::span<const NativeEdit* const> targets, Vector offset = {}) {
    std::unordered_map<std::uint32_t, std::size_t> total, selected;
    for (const auto& edit : c.native_edits) if (edit.group) ++total[edit.group];
    for (const auto* edit : targets) if (edit->group) ++selected[edit->group];
    std::vector<Item> items;
    items.reserve(targets.size());
    for (const auto* edit : targets) {
        const auto group = edit->group;
        const bool complete = group && selected[group] > 1 && selected[group] == total[group];
        Item spec{edit->asset, edit->pose, true, complete ? group : 0u, {}, false, false, edit->custom_data};
        spec.mirror_axes = edit->MirrorAxes();
        spec.pose.position = editor::geometry::Add(spec.pose.position, offset);
        NormalizeCustomData(spec.custom_data);
        items.push_back(std::move(spec));
    }
    const auto groups = PlacementGroups(c.items, items, false);
    for (std::size_t i = 0; i < items.size(); ++i) items[i].group = groups.ids[i];
    return items;
}
bool NativeSelectionHasAnyGroup(const std::vector<NativeEdit>& edits, std::span<const std::uint64_t> ids) {
    for (const auto id : ids) {
        const auto found = std::find_if(edits.begin(), edits.end(), [&](const NativeEdit& e) { return e.id == id; });
        if (found != edits.end() && found->group) return true;
    }
    return false;
}
std::array<Vector, 8> NativeSelectionCorners(const Context& c) {
    if (c.selected_native_ids.size() == 1) {
        const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == c.selected_native_ids.front(); });
        if (found != c.native_edits.end()) return found->corners;
    }
    Vector low{1e30, 1e30, 1e30}, high{-1e30, -1e30, -1e30};
    bool any{};
    const auto include_edit = [&](const NativeEdit& edit) {
        for (const auto& pt : edit.corners) {
            for (std::size_t a = 0; a < 3; ++a) { low[a] = std::min(low[a], pt[a]); high[a] = std::max(high[a], pt[a]); }
        }
        any = true;
    };
    for (const auto id : c.selected_native_ids) {
        const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
        if (found != c.native_edits.end() && !found->hidden) include_edit(*found);
    }
    if (!any) {
        for (const auto id : c.selected_native_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found != c.native_edits.end()) include_edit(*found);
        }
    }
    std::array<Vector, 8> corners{};
    if (!any) return corners;
    for (std::size_t i = 0; i < 8; ++i) {
        for (std::size_t a = 0; a < 3; ++a) corners[i][a] = (i & (std::size_t{1} << a)) ? high[a] : low[a];
    }
    return corners;
}
Pose NativeSelectionPose(const Context& c) {
    if (c.selected_native_ids.empty()) return {};
    if (c.selected_native_ids.size() == 1) {
        const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == c.selected_native_ids.front(); });
        if (found != c.native_edits.end()) return found->pose;
        return {};
    }
    const auto bounds = NativeSelectionCorners(c);
    Pose pose;
    for (std::size_t a = 0; a < 3; ++a) pose.position[a] = std::midpoint(bounds[0][a], bounds[7][a]);
    return pose;
}
// A light edit may promote its item before a later engine call fails.
struct TrackIsmChange {
    Context& c;
    std::size_t index;
    bool was_ism{c.items[index].ism_managed};
    ~TrackIsmChange() {
        const auto& item = c.items[index];
        if (was_ism == item.ism_managed) return;
        c.items.NotifyIsmChanged(index, was_ism, item.ism_managed);
        if (c.selection_assembly && c.selection_assembly->index.contains(item.id))
            c.selection_assembly->retiring = true;
    }
};
void SetSelection(Context& c,std::vector<std::uint64_t> ids,std::uint64_t primary = 0) {
    if (!ids.empty() && !c.selected_native_ids.empty()) { c.selected_native_ids.clear(); c.native_drag = {}; PruneUnmodifiedNative(c); ++c.native_revision; }
    if (ids != c.selected_ids) { c.edit_feedback.clear(); c.feedback_until = 0; }
    if (ids != c.selected_ids && c.selection_assembly) c.selection_assembly->retiring = true;
    if (!c.duplicate_chain.awaiting_spawn && ids != c.duplicate_chain.active_ids) c.duplicate_chain = {};
    c.selected_ids = std::move(ids);
    c.selected_set.clear();
    c.selected_set.reserve(c.selected_ids.size());
    for (const auto id : c.selected_ids) c.selected_set.insert(id);
    c.published_selected_ids = std::make_shared<const std::vector<std::uint64_t>>(c.selected_ids);
    c.published_selected_set = std::make_shared<const std::unordered_set<std::uint64_t>>(c.selected_set);
    c.focus = (primary && c.selected_set.contains(primary)) ? primary : c.selected_ids.empty() ? 0 : c.selected_ids.back();
    const bool batching = !c.restore_queue.empty() || (c.blueprint_preview && c.blueprint_preview->placing);
    if (c.engine && c.ready && !batching && !c.history_replay) {
        if (c.promoted_selected_id && (c.selected_ids.size() != 1 || c.selected_ids.front() != c.promoted_selected_id)) {
            if (const auto idx = c.items.FindIndex(c.promoted_selected_id)) {
                auto& prev = c.items.MutableAt(*idx);
                if (!prev.ism_managed) {
                    TrackIsmChange track{c, *idx};
                    try { c.engine->DemoteToIsm(prev); } catch (...) {}
                }
            }
            c.promoted_selected_id = 0;
        }
        if (c.selected_ids.size() == 1 && c.selected_ids.front() != c.promoted_selected_id) {
            if (const auto idx = c.items.FindIndex(c.selected_ids.front())) {
                auto& next = c.items.MutableAt(*idx);
                if (next.ism_managed && !next.item.hidden) {
                    TrackIsmChange track{c, *idx};
                    try {
                        c.engine->EnsureActor(next);
                        if (!next.ism_managed) c.promoted_selected_id = next.id;
                    } catch (...) {}
                }
            }
        }
    }
    c.highlight = c.focus; c.drag_intent.store({}); c.editor_frame.store({}); ++c.edit_revision;
}
void SetNativeSelection(Context& c, std::vector<std::uint64_t> ids) {
    std::vector<std::uint64_t> unique;
    unique.reserve(ids.size());
    for (const auto id : ids) if (id && !Contains(unique, id)) unique.push_back(id);
    if (!unique.empty() && !c.selected_ids.empty()) SetSelection(c, {});
    c.selected_native_ids = std::move(unique);
    c.native_drag = {};
    PruneUnmodifiedNative(c);
    c.ground_cache = {};
    c.drag_intent.store({});
    c.editor_frame.store({});
    ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
}
void SelectNative(Context& c, std::uint64_t target_id, SelectionMode mode, bool expand_group) {
    const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == target_id; });
    if (found == c.native_edits.end()) return;
    std::vector<std::uint64_t> target_ids;
    if (expand_group && found->group) {
        for (const auto& edit : c.native_edits) {
            if (edit.group == found->group) target_ids.push_back(edit.id);
        }
    }
    if (target_ids.empty()) target_ids.push_back(target_id);
    if (mode == SelectionMode::toggle) {
        auto next = c.selected_native_ids;
        const bool all_present = std::all_of(target_ids.begin(), target_ids.end(), [&](std::uint64_t id) { return Contains(next, id); });
        if (all_present) {
            std::erase_if(next, [&](std::uint64_t id) { return Contains(target_ids, id); });
        } else {
            for (const auto id : target_ids) if (!Contains(next, id)) next.push_back(id);
        }
        SetNativeSelection(c, std::move(next));
    } else {
        SetNativeSelection(c, std::move(target_ids));
    }
}
void Select(Context& c,std::span<const std::uint64_t> hits,SelectionMode mode,std::uint64_t primary = 0) {
    SetSelection(c,SelectItems(c.items,c.selected_ids,c.selected_set,hits,mode),primary);
}
std::vector<LiveItem> SelectedItems(const Context& c) {
    std::vector<LiveItem> result;
    result.reserve(c.selected_ids.size());
    for (const auto id : c.selected_ids) {
        if (const auto* item = c.items.Find(id)) result.push_back(*item);
    }
    return result;
}
void AdoptSelection(Context& c,LiveItem root,std::vector<std::uint64_t> ids) {
    SetSelection(c,std::move(ids));
    SelectionAssembly assembly; assembly.root = std::move(root); assembly.members.reserve(c.selected_ids.size());
    for (const auto id : c.selected_ids) {
        if (const auto* item = c.items.Find(id)) assembly.Include(*item);
    }
    assembly.attached = assembly.members.size(); c.selection_assembly = std::move(assembly);
}
void TickSelection(Context& c) {
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
    for (unsigned step = 0; step < 512; ++step) {
        if (c.selection_assembly && c.selection_assembly->retiring) {
            auto& assembly = *c.selection_assembly;
            if (assembly.detached < assembly.attached) {
                const auto& member = assembly.members[assembly.detached++];
                // A queued delete may have already destroyed this owned actor.
                if (c.engine->Alive(member.object)) c.engine->Detach(member.object);
            } else { c.engine->Destroy(assembly.root); c.selection_assembly.reset(); }
        } else if (!c.selection_assembly && c.selected_ids.size() > 1 && !c.preview && !c.blueprint_preview) {
            try {
                SelectionAssembly assembly; const auto pose = SelectionPose(c);
                assembly.members.reserve(c.selected_ids.size());
                assembly.root = c.engine->SpawnAuxiliary("/Script/Engine.StaticMeshActor",pose); assembly.root.id = c.next_id++;
                for (const auto id : c.selected_ids) {
                    if (const auto* item = c.items.Find(id)) assembly.Include(*item);
                }
                c.selection_assembly = std::move(assembly);
            } catch (...) { SetSelection(c,{}); throw; }
        } else if (c.selection_assembly && !c.selection_assembly->Ready()) {
            auto& assembly = *c.selection_assembly;
            auto& member = assembly.members[assembly.attached];
            const auto* live = c.items.Find(member.object.id);
            if (live) member.object = *live;
            if (!live || !c.engine->Alive(member.object)) {
                const auto id = member.object.id;
                EraseSceneItem(c, id);
                if (c.locked_ids.erase(id)) ++c.locked_revision;
                if (c.hidden_ids.erase(id)) ++c.hidden_revision;
                auto ids = c.selected_ids; std::erase(ids,id); SetSelection(c,std::move(ids));
            } else {
                try { c.engine->Attach(member.object,assembly.root); ++assembly.attached; }
                catch (...) { SetSelection(c,{}); throw; }
            }
        } else break;
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
}
void MoveSelection(Context& c,Pose pose) {
    if (!SelectionReady(c) || c.selected_ids.empty()) return;
    if (c.selected_ids.size() > 1) {
        auto& assembly = *c.selection_assembly; assembly.ClampScale(pose);
        if (c.history.IsSparse()) {
            for (const auto& member : assembly.members) TouchHistory(c, member.object.id);
        }
        c.engine->Move(assembly.root,pose,false); assembly.Synchronize(c.items);
        std::vector<LiveItem*> ism_batch;
        ism_batch.reserve(assembly.members.size());
        for (const auto& member : assembly.members) {
            if (const auto idx = c.items.FindIndex(member.object.id)) {
                auto& item = c.items.MutableAt(*idx);
                if (item.ism_managed) {
                    ism_batch.push_back(&item);
                } else if (!item.item.furniture_class.empty()) {
                    c.engine->RefreshFurniture(item);
                }
            }
        }
        if (!ism_batch.empty()) c.engine->BatchSyncInstancedTransforms(ism_batch);
    } else {
        if (const auto idx = c.items.FindIndex(c.selected_ids.front())) {
            auto& item = MutableSceneItem(c, *idx);
            c.engine->Move(item,pose);
            c.items.UpdateSpatial(*idx);
        }
    }
    ++c.edit_revision; ++c.scene_revision;
}
HistoryRoot CurrentHistoryRoot(const Context& c) {
    if (c.selection_assembly && c.selection_assembly->Ready())
        return {c.selection_assembly->root.id, c.selection_assembly->root.item.pose};
    return {};
}
HistoryState HistorySnapshot(const Context& c, const HistoryEntry* restrict_to = nullptr) {
    HistoryState state;
    state.selection = c.selected_ids;
    state.root = CurrentHistoryRoot(c);
    state.names = c.group_names;
    state.native_edits = c.native_edits;
    state.native_selection = c.selected_native_ids;
    state.applied_plan = c.applied_plan;
    if (restrict_to) {
        state.objects.reserve(restrict_to->changes.size());
        for (const auto& change : restrict_to->changes) {
            if (const auto* item = c.items.Find(change.id)) state.objects.push_back({item->id, item->item});
        }
    } else {
        state.objects.reserve(c.items.size());
        c.items.ForEach([&](std::size_t, const LiveItem& item) { state.objects.push_back({item.id, item.item}); });
    }
    return state;
}
bool HistoryBatch(const Context& c) { return !c.restore_queue.empty() || (c.blueprint_preview && c.blueprint_preview->placing); }
void BeginEdit(Context& c,EditKind kind,std::uint64_t gesture = 0) {
    c.history.BeginSparse(kind, c.selected_ids, CurrentHistoryRoot(c), c.group_names,
        c.native_edits, c.selected_native_ids, c.applied_plan, gesture);
}
void FinishEdit(Context& c) {
    if (!c.history.Current()) return;
    const auto before_names_size = c.group_names.size();
    PruneGroupNames(c.group_names, c.items);
    if (c.group_names.size() != before_names_size) ++c.names_revision;
    const auto committed = c.history.IsSparse()
        ? c.history.CommitSparse(c.items, c.selected_ids, CurrentHistoryRoot(c), c.group_names,
            c.native_edits, c.selected_native_ids, c.applied_plan)
        : c.history.Commit(HistorySnapshot(c));
    if (committed) ++c.scene_revision;
}
std::string EditName(const anomaly::sdk::Localizer& localizer,EditKind kind) {
    switch (kind) {
    case EditKind::place: return localizer.Text("history.place","placement");
    case EditKind::remove: return localizer.Text("history.remove","deletion");
    case EditKind::transform: return localizer.Text("history.transform","transform");
    case EditKind::duplicate: return localizer.Text("history.duplicate","duplication");
    case EditKind::group: return localizer.Text("history.group","grouping");
    case EditKind::ungroup: return localizer.Text("history.ungroup","ungrouping");
    case EditKind::restore: return localizer.Text("history.restore","layout restoration");
    case EditKind::clear: return localizer.Text("history.clear","removing all objects");
    case EditKind::rename: return localizer.Text("history.rename","group renaming");
    case EditKind::lock: return localizer.Text("history.lock","lock change");
    case EditKind::replace: return localizer.Text("history.replace","mesh replacement");
    case EditKind::terrain: return localizer.Text("history.terrain","terrain sculpting");
    case EditKind::collision: return localizer.Text("history.collision","collision change");
    case EditKind::hide: return localizer.Text("history.hide","visibility change");
    case EditKind::variant: return localizer.Text("history.variant","style variant change");
    case EditKind::lighting: return localizer.Text("history.lighting","lighting change");
    case EditKind::furniture: return localizer.Text("history.furniture","furniture change");
    }
    return {};
}
void HistoryFeedback(Context& c,EditKind kind,bool redo) {
    const auto name = EditName(c.localizer,kind); const std::array args{std::string_view(name)};
    EditFeedback(c,redo ? c.localizer.Format("history.redone","Redid {0}",args) : c.localizer.Format("history.undone","Undid {0}",args));
}
std::string GroupLabel(const anomaly::sdk::Localizer& localizer,std::uint32_t group,std::size_t count,const GroupNames& names = {}) {
    const auto id = std::to_string(group),amount = std::to_string(count); const std::array args{std::string_view(id),std::string_view(amount)};
    if (const auto found = names.find(group); found != names.end()) { const std::array named_args{std::string_view(found->second),std::string_view(amount)}; return localizer.Format("selection.named_group","{0} · {1} objects",named_args); }
    return localizer.Format("selection.group_label","Group {0} · {1} objects",args);
}
std::string SelectionLabel(const anomaly::sdk::Localizer& localizer,const SelectionInfo& info,const GroupNames& names = {}) {
    if (info.single_group) return GroupLabel(localizer,info.single_group,info.objects,names);
    if (info.partial_group) return GroupLabel(localizer,info.partial_group,info.objects,names);
    if (!info.groups) {
        const auto count = std::to_string(info.objects); const std::array args{std::string_view(count)};
        return localizer.Format("selection.independent","{0} selected · Ungrouped",args);
    }
    const auto groups = std::to_string(info.groups),objects = std::to_string(info.independent); const std::array args{std::string_view(groups),std::string_view(objects)};
    return localizer.Format("selection.mixed","{0} groups · {1} individual objects",args);
}
void ClearGroundSnap(Context& c) {
    c.ground_cache = {};
    c.ground_anchor_z.reset(); c.ground_point.reset(); c.ground_normal.reset();
}
void UpdateGroundSnap(Context& c, Handle pawn) {
    std::uint64_t id{};
    bool preview{};
    Vector anchor{};
    std::array<Vector,8> corners{};
    std::vector<Address> ignored;
    const auto add_ignored = [&](Handle handle) {
        if (const auto address = c.engine->Resolve(handle)) ignored.push_back(address);
    };
    GroundTraceIgnore ignore{*c.engine,ignored};
    const auto ignore_common = [&] {
        add_ignored(pawn);
        for (const auto& item : c.discarded_previews) ignore(item);
    };
    const LiveItem* single{};
    if (c.blueprint_preview) {
        const auto& group = *c.blueprint_preview;
        if (group.placing || group.items.empty() || (group.blueprint && group.items.size() < group.blueprint->items.size())) { ClearGroundSnap(c); return; }
        id = group.root.id; preview = true; anchor = group.root.item.pose.position; corners = group.Corners();
    } else if (c.preview) {
        id = 0; preview = true;
        anchor = Finite(c.preview->anchor) ? c.preview->anchor : c.preview->item.pose.position;
        corners = c.preview->corners;
        single = &*c.preview;
    } else if (c.selected_ids.size() > 1 && SelectionReady(c)) {
        const auto& assembly = *c.selection_assembly;
        id = assembly.root.id; preview = false; anchor = assembly.root.item.pose.position; corners = assembly.Corners();
    } else if (c.selected_ids.size() == 1) {
        const auto* found = c.items.Find(c.selected_ids.front());
        if (!found) { ClearGroundSnap(c); return; }
        id = found->id; preview = false;
        anchor = Finite(found->anchor) ? found->anchor : found->item.pose.position;
        corners = found->corners;
        single = found;
    } else if (!c.selected_native_ids.empty()) {
        NativeEdit* lowest{};
        double lowest_z = 1e30;
        for (const auto nid : c.selected_native_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == nid; });
            if (found == c.native_edits.end() || found->hidden) continue;
            double z = found->corners[0][2];
            for (const auto& pt : found->corners) z = std::min(z, pt[2]);
            if (!lowest || z < lowest_z) { lowest = &*found; lowest_z = z; }
        }
        if (!lowest) { ClearGroundSnap(c); return; }
        id = (c.selected_native_ids.front() ^ (static_cast<std::uint64_t>(c.selected_native_ids.size()) << 32)) | (std::uint64_t{1} << 63);
        preview = false;
        anchor = c.selected_native_ids.size() == 1 ? lowest->anchor : NativeSelectionPose(c).position;
        const double bottom_offset = anchor[2] - lowest_z;
        if (c.ground_cache.valid && Same(c.ground_cache.world, c.world) && c.ground_cache.id == id &&
            c.ground_cache.preview == preview && std::abs(c.ground_cache.x - anchor[0]) < 1e-3 &&
            std::abs(c.ground_cache.y - anchor[1]) < 1e-3 && std::abs(c.ground_cache.bottom_offset - bottom_offset) < 1e-3) return;
        ignore_common();
        // TraceGroundForNative already excludes the lowest mesh itself.
        if (c.selected_native_ids.size() > 1) {
            for (const auto& edit : c.native_edits) {
                if (&edit != lowest && !edit.hidden && edit.kind == NativeKind::static_mesh &&
                    edit.actor.id && Contains(c.selected_native_ids,edit.id)) add_ignored(edit.actor);
            }
        }
        try {
            const auto hit = c.engine->TraceGroundForNative(*lowest, ignored);
            if (hit && Finite(hit->first) && Finite(hit->second)) {
                c.ground_anchor_z = hit->first[2] + bottom_offset;
                c.ground_point = hit->first;
                c.ground_normal = hit->second;
            } else {
                c.ground_anchor_z.reset(); c.ground_point.reset(); c.ground_normal.reset();
            }
        } catch (...) { c.ground_anchor_z.reset(); c.ground_point.reset(); c.ground_normal.reset(); }
        c.ground_cache = {c.world, id, preview, anchor[0], anchor[1], bottom_offset, true};
        return;
    } else {
        ClearGroundSnap(c); return;
    }
    double bottom_z = corners[0][2], top_z = corners[0][2];
    for (const auto& point : corners) {
        bottom_z = std::min(bottom_z, point[2]);
        top_z = std::max(top_z, point[2]);
    }
    const double bottom_offset = anchor[2] - bottom_z;
    if (c.ground_cache.valid && Same(c.ground_cache.world, c.world) && c.ground_cache.id == id &&
        c.ground_cache.preview == preview && std::abs(c.ground_cache.x - anchor[0]) < 1e-3 &&
        std::abs(c.ground_cache.y - anchor[1]) < 1e-3 && std::abs(c.ground_cache.bottom_offset - bottom_offset) < 1e-3) return;
    // Resolve handles only for a fresh trace. A stationary selection may contain
    // the entire scene, and the cached result needs no actor addresses.
    ignore_common();
    if (single) {
        ignore(*single);
    } else if (c.blueprint_preview) {
        const auto& group = *c.blueprint_preview;
        ignore(group.root);
        for (const auto& item : group.items) {
            if (!Finite(item.center) || !Finite(item.extent) ||
                (std::abs(item.center[0] - anchor[0]) <= item.extent[0] + 10.0 &&
                 std::abs(item.center[1] - anchor[1]) <= item.extent[1] + 10.0)) {
                ignore(item);
            }
        }
    } else {
        const auto& assembly = *c.selection_assembly;
        ignore(assembly.root);
        if (!c.items.empty() && assembly.members.size() > 256) {
            c.items.QueryXY(anchor[0], anchor[1], 10.0, [&](std::size_t, const LiveItem& item) {
                if (assembly.index.contains(item.id)) ignore(item);
            });
        } else if (!c.items.empty()) {
            for (const auto& member : assembly.members) {
                if (const auto* live = c.items.Find(member.object.id)) {
                    if (!Finite(live->center) || !Finite(live->extent) ||
                        (std::abs(live->center[0] - anchor[0]) <= live->extent[0] + 10.0 &&
                         std::abs(live->center[1] - anchor[1]) <= live->extent[1] + 10.0)) {
                        ignore(*live);
                    }
                } else {
                    ignore(member.object);
                }
            }
        } else {
            for (const auto& member : assembly.members) ignore(member.object);
        }
    }
    try {
        const Vector start{anchor[0], anchor[1], top_z + 20.0};
        const Vector end{anchor[0], anchor[1], bottom_z - 10000.0};
        const auto hit = c.engine->TraceRay(start, end, ignored);
        if (hit && Finite(hit->first) && Finite(hit->second)) {
            c.ground_anchor_z = hit->first[2] + bottom_offset;
            c.ground_point = hit->first;
            c.ground_normal = hit->second;
        } else {
            c.ground_anchor_z.reset(); c.ground_point.reset(); c.ground_normal.reset();
        }
    } catch (...) { c.ground_anchor_z.reset(); c.ground_point.reset(); c.ground_normal.reset(); }
    c.ground_cache = {c.world, id, preview, anchor[0], anchor[1], bottom_offset, true};
}
void TickGroundSnap(Context& c, Handle pawn) {
    if (c.editor_interactive.load()) {
        const auto settings = c.editor_settings.load();
        if (settings && settings->editor_enabled) return UpdateGroundSnap(c, pawn);
    }
    ClearGroundSnap(c);
}
void RefreshSelectionCache(Context& c) {
    const bool ready = SelectionReady(c);
    const auto items_ver = c.items.Version();
    if (c.published_summary_edit_rev == c.edit_revision &&
        c.published_summary_scene_rev == c.scene_revision &&
        c.published_summary_items_ver == items_ver &&
        c.published_summary_assembly_ready == ready) return;
    c.published_summary_edit_rev = c.edit_revision;
    c.published_summary_scene_rev = c.scene_revision;
    c.published_summary_items_ver = items_ver;
    c.published_summary_assembly_ready = ready;

    // Single-pass computation of SelectionPose, SelectionInfo, focused_item, and SelectionSummary
    // (1 hash lookup per selected item instead of 3-4 separate passes).
    c.published_selection_info = {};
    c.published_focused_item.reset();
    auto summary = std::make_shared<SelectionSummary>();
    const bool use_assembly_pose = c.selection_assembly && !c.selection_assembly->retiring;
    const bool need_bounds_pose = !use_assembly_pose && c.selected_ids.size() > 1;
    Vector bmin{}, bmax{};
    bool first_corner = true;
    Pose single_pose{};
    for (const auto id : c.selected_ids) {
        const auto* item = c.items.Find(id);
        if (!item) continue;
        if (id == c.focus) c.published_focused_item = *item;
        if (c.selected_ids.size() == 1) single_pose = item->item.pose;
        if (item->item.locked) summary->any_locked = true;
        if (item->item.hidden) summary->any_hidden = true;
        if (item->item.collision) ++summary->collision_on;
        else ++summary->collision_off;
        if (!item->item.custom_data.empty()) summary->any_custom_data = true;
        ++c.published_selection_info.objects;
        if (item->item.group) ++summary->group_counts[item->item.group];
        else ++c.published_selection_info.independent;
        if (!summary->multiple_assets) {
            if (summary->uniform_asset.empty()) summary->uniform_asset = item->item.asset;
            else if (summary->uniform_asset != item->item.asset) summary->multiple_assets = true;
        }
        if (need_bounds_pose) {
            for (const auto& corner : item->corners) {
                if (first_corner) { bmin = bmax = corner; first_corner = false; }
                for (std::size_t a = 0; a < 3; ++a) { bmin[a] = std::min(bmin[a], corner[a]); bmax[a] = std::max(bmax[a], corner[a]); }
            }
        }
    }
    if (c.focus && !c.published_focused_item) {
        if (const auto* f = c.items.Find(c.focus)) c.published_focused_item = *f;
    }
    if (c.published_focused_item) {
        summary->focused_same_asset_count = c.items.AssetCount(c.published_focused_item->item.asset);
    }
    c.published_selection_info.groups = summary->group_counts.size();
    if (summary->group_counts.size() == 1 && c.published_selection_info.independent == 0) {
        const auto [gid, cnt] = *summary->group_counts.begin();
        if (cnt == c.items.GroupSize(gid)) c.published_selection_info.single_group = gid;
    }
    if (c.selected_ids.empty()) {
        c.published_selection_pose = {};
    } else if (use_assembly_pose) {
        c.published_selection_pose = c.selection_assembly->root.item.pose;
    } else if (c.selected_ids.size() == 1) {
        c.published_selection_pose = single_pose;
    } else {
        Pose pose{};
        if (!first_corner) {
            for (std::size_t a = 0; a < 3; ++a) pose.position[a] = std::midpoint(bmin[a], bmax[a]);
        }
        c.published_selection_pose = pose;
    }
    c.published_selection_summary = std::move(summary);
}
void Publish(Context& c) {
    auto v = std::make_shared<View>();
    v->world = c.world; v->world_path = c.world_path; v->status = c.status; v->ready = c.ready;
    const auto items_ver = c.items.Version();
    const bool scene_dirty = c.published_revision != c.scene_revision || c.published_scene_version != items_ver ||
        c.published_names_revision != c.names_revision || c.published_locked_revision != c.locked_revision ||
        c.published_hidden_revision != c.hidden_revision || c.published_native_revision != c.native_revision;
    if (!c.published_items || (scene_dirty &&
        ((!HistoryBatch(c) && !c.history_replay) || GetTickCount64()-c.published_at >= 100))) {
        if (!c.published_items || c.published_scene_version != items_ver) {
            c.published_items = c.items.Snapshot();
            c.published_scene_version = items_ver;
        }
        if (c.published_names_revision != c.names_revision) {
            c.published_names = std::make_shared<const GroupNames>(c.group_names);
            c.published_names_revision = c.names_revision;
        }
        if (c.published_locked_revision != c.locked_revision) {
            c.published_locked = std::make_shared<const std::unordered_set<std::uint64_t>>(c.locked_ids);
            c.published_locked_revision = c.locked_revision;
        }
        if (c.published_hidden_revision != c.hidden_revision) {
            c.published_hidden = std::make_shared<const std::unordered_set<std::uint64_t>>(c.hidden_ids);
            c.published_hidden_revision = c.hidden_revision;
        }
        if (c.published_native_revision != c.native_revision || !c.native_edits.empty() || !c.published_native->empty()) {
            c.published_native = std::make_shared<const std::vector<NativeEdit>>(c.native_edits);
            c.published_native_revision = c.native_revision;
        }
        c.published_revision = c.scene_revision; c.published_at = GetTickCount64();
    }
    RefreshSelectionCache(c);
    v->scene = c.published_items; v->items = SceneView{v->scene.get()};
    v->focused_item = c.published_focused_item;
    v->native_edits = c.published_native;
    v->nearby = c.nearby;
    v->plans = c.persistence.Plans();
    v->nearby_message = c.nearby_message;
    if (c.nearby_job) {
        v->nearby_busy = true;
        v->applying_plan = c.nearby_job->plans != nullptr;
        v->scanned = c.nearby_job->cursor.next;
        v->scan_total = c.nearby_job->cursor.owners.size();
    }
    v->selected_native_ids = c.selected_native_ids;
    v->catalog = c.catalog;
    v->preview = c.preview; v->has_preview = c.preview.has_value() || c.blueprint_preview.has_value();
    v->scanning = c.scanning; v->restoring = !c.restore_queue.empty() || c.history_replay.has_value(); v->focus = c.focus;
    v->saved = {c.saved.world,c.saved.items.size()};
    v->camera_valid = c.camera_valid;
    v->free_cam_active = c.free_cam_active;
    v->free_cam_failed = c.free_cam_failed;
    v->player_valid = c.player_valid;
    v->player_position = c.player_position;
    v->streaming_available = c.streaming_source && c.streaming_source->set_override && c.streaming_source->clear_override;
    v->teleport_available = c.player_teleport && c.player_teleport->teleport && c.player_valid && c.session_world.id != 0;
    if (c.camera_valid) {
        v->camera_pose.position = {c.camera.position[0], c.camera.position[1], c.camera.position[2]};
        v->camera_pose.rotation = {
            std::clamp(std::remainder(c.camera.rotation[0], 360.0), -89.0, 89.0),
            std::remainder(c.camera.rotation[1], 360.0),
            0.0
        };
        v->camera_pose.scale = {1.0, 1.0, 1.0};
    }
    v->edit_revision = c.edit_revision; v->preview_follow = c.preview_follow;
    v->selected_ids_ptr = c.published_selected_ids;
    v->selected_set = c.published_selected_set;
    v->selected_ids = *v->selected_ids_ptr;
    v->selection_summary = c.published_selection_summary;
    v->selection_pose = c.published_selection_pose; v->ground_anchor_z = c.ground_anchor_z; v->selection_ready = SelectionReady(c);
    v->clipboard_count = c.clipboard ? c.clipboard->items.size() : 0;
    v->group_names = c.published_names;
    v->locked_ids = c.published_locked;
    v->hidden_ids = c.published_hidden;
    v->selection_info = c.published_selection_info;
    v->history_busy = c.history_replay.has_value(); v->can_undo = c.history.UndoCount() || c.history.Current(); v->can_redo = c.history.RedoCount() != 0;
    if (c.history_replay) {
        const auto name = EditName(c.localizer,c.history_replay->entry.kind); const std::array args{std::string_view(name)};
        v->edit_feedback = c.history_replay->redo ? c.localizer.Format("history.redoing","Redoing {0}",args) : c.localizer.Format("history.undoing","Undoing {0}",args);
    } else if (GetTickCount64() < c.feedback_until) v->edit_feedback = c.edit_feedback;
    v->blueprint_error = c.blueprint_error;
    if (c.blueprint_preview) {
        const auto& group = *c.blueprint_preview; v->blueprint_preview = true; v->blueprint_placing = group.placing;
        v->blueprint_ready = group.placing ? group.committed : group.items.size(); v->blueprint_total = group.blueprint->items.size();
        v->blueprint_pose = group.root.item.pose;
        v->blueprint_id = group.root.id;
    }
    const auto catalog = c.assets.State(); v->catalog_error = catalog->error;
    c.view.store(std::move(v));
}
Pose Placement(Context& c, const Settings& settings) {
    if (!c.camera_valid || !Valid(settings))
        throw std::runtime_error(c.localizer.Text("error.camera", "A current camera and valid placement settings are required"));
    Pose pose;
    pose.rotation = settings.rotation; pose.scale = settings.scale;
    const auto direction = Forward({c.camera.rotation[0], c.camera.rotation[1], c.camera.rotation[2]});
    for (std::size_t axis = 0; axis < 3; ++axis) pose.position[axis] = c.camera.position[axis] + direction[axis] * settings.distance;
    pose.position[2] += settings.height;
    if (settings.snap) Snap(pose, settings.grid, settings.angle_step);
    return pose;
}
void CenterAt(Engine& engine, LiveItem& item, const Vector& target) {
    const auto offset = editor::geometry::Sub(item.anchor, item.item.pose.position);
    if (editor::geometry::Length(offset) <= 1e-3) return;
    auto pose = item.item.pose;
    pose.position = editor::geometry::Sub(target, offset);
    engine.Move(item, pose);
}
std::optional<Pose> PreviewFollowPose(Context& c) {
    if ((!c.preview && !c.blueprint_preview) || !c.camera_valid || !c.preview_follow || (c.blueprint_preview && c.blueprint_preview->placing)) return {};
    auto settings = c.preview_settings;
    AnomalyInputSnapshotV1 input{sizeof(input)}; const auto controls = c.editor_settings.load();
    settings.snap = controls && controls->snap && c.input && c.input->snapshot && c.input->snapshot(c.input->user,&input).code == 0 &&
        (input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_MOUSE) && (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) && !(input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT);
    auto pose = Placement(c,settings);
    const auto& current = c.blueprint_preview ? c.blueprint_preview->root.item.pose : c.preview->item.pose;
    pose.rotation = current.rotation; pose.scale = current.scale;
    if (!c.blueprint_preview) {
        const auto offset = editor::geometry::Sub(c.preview->anchor, c.preview->item.pose.position);
        pose.position = editor::geometry::Sub(pose.position, offset);
    }
    return pose;
}
Pose BlueprintPlacement(Context& c,const Blueprint& blueprint,const Settings& settings) {
    if (settings.blueprint_relative) { auto pose = Placement(c,settings); pose.scale.fill(1); return pose; }
    if (blueprint.world != c.world_path) throw std::runtime_error(c.localizer.Text("blueprint.error_world","Return to the blueprint's original world to restore its saved positions"));
    Pose pose; pose.position = blueprint.origin; return pose;
}
void MovePreview(Context& c,Pose pose) {
    if (c.blueprint_preview) {
        auto& group = *c.blueprint_preview;
        if (group.placing) return;
        group.ClampScale(pose); c.engine->Move(group.root,pose,false); group.Synchronize();
        std::vector<LiveItem*> ism_batch;
        ism_batch.reserve(group.items.size());
        for (auto& item : group.items) if (item.ism_managed) ism_batch.push_back(&item);
        if (!ism_batch.empty()) c.engine->BatchSyncInstancedTransforms(ism_batch);
    } else if (c.preview) c.engine->Move(*c.preview,pose);
}
void SetPreviewFollow(Context& c,bool enabled) {
    c.preview_follow = enabled; c.preview_settings.follow_player = enabled;
    if (c.waiting_command && c.waiting_command->action == Action::preview)
        c.waiting_command->settings.follow_player = enabled;
}
bool AnyLocked(const Context& c, std::span<const std::uint64_t> ids) {
    return std::any_of(ids.begin(), ids.end(), [&](std::uint64_t id) { return c.locked_ids.contains(id); });
}
std::unordered_set<std::uint32_t> LockedGroups(const Context& c) {
    std::unordered_set<std::uint32_t> result;
    if (c.locked_ids.empty()) return result;
    for (const auto id : c.locked_ids) {
        if (const auto* item = c.items.Find(id); item && item->item.group) result.insert(item->item.group);
    }
    return result;
}
void SetItemsLocked(Context& c, std::span<const std::uint64_t> ids, bool locked) {
    bool changed{};
    for (const auto id : ids) {
        const auto idx = c.items.FindIndex(id);
        if (!idx) continue;
        auto& item = MutableSceneItem(c, *idx);
        item.item.locked = locked;
        if (locked) changed |= c.locked_ids.insert(id).second;
        else changed |= (c.locked_ids.erase(id) != 0);
    }
    if (changed) ++c.locked_revision;
}
bool AnyHidden(const Context& c, std::span<const std::uint64_t> ids) {
    return std::any_of(ids.begin(), ids.end(), [&](std::uint64_t id) { return c.hidden_ids.contains(id); });
}
std::size_t SetItemsHidden(Context& c, std::span<const std::uint64_t> ids, bool hidden) {
    std::size_t updated{};
    bool changed{};
    Engine::IsmFlush flush{*c.engine};
    for (const auto id : ids) {
        const auto idx = c.items.FindIndex(id);
        if (!idx) continue;
        auto& item = MutableSceneItem(c, *idx);
        if (item.item.hidden != hidden) {
            c.engine->SetHidden(item, hidden, true);
            ++updated;
        }
        if (hidden) changed |= c.hidden_ids.insert(id).second;
        else changed |= (c.hidden_ids.erase(id) != 0);
    }
    if (changed) ++c.hidden_revision;
    return updated;
}
LiveItem& Selected(Context& c, std::uint64_t id);
void ApplyTransformIntent(Context& c,const editor::TransformIntent& edit) {
    if (c.history_replay || !Same(edit.world,c.world)) return;
    if (edit.native_world) {
        if (HistoryBatch(c) || c.selected_native_ids.empty()) return;
        if (edit.clone || c.native_drag_clone.gesture == edit.gesture) {
            if (c.native_drag_clone.gesture != edit.gesture) {
                if (edit.cancel) return;
                std::vector<const NativeEdit*> src;
                for (const auto id : c.selected_native_ids) {
                    const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& item) { return item.id == id; });
                    if (found != c.native_edits.end() && !found->hidden && AssetPath(found->asset) && c.engine->NativeAlive(*found)) {
                        src.push_back(&*found);
                    }
                }
                if (src.empty() || src.size() > Limits::SpawnBatch) return;
                if (c.items.size() + src.size() > SceneLimit(c))
                    throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
                for (const auto* e : src) if (!c.engine->MeshLoaded(e->asset)) return;
                if (c.history.Current()) FinishEdit(c);
                BeginEdit(c, EditKind::place, edit.gesture);
                c.native_drag_clone = {};
                c.native_drag_clone.gesture = edit.gesture;
                c.native_drag_clone.root_start = NativeSelectionPose(c);
                c.items.Reserve(c.items.size() + src.size());
                try {
                    for (const auto& spec : NativeCloneItems(c, src)) {
                        auto live = c.engine->Spawn(spec, c.next_id++, false);
                        c.native_drag_clone.members.emplace_back(live.id, live.item.pose);
                        PushSceneItem(c, std::move(live));
                    }
                } catch (...) {
                    for (const auto& [pid, _] : c.native_drag_clone.members) {
                        if (auto dead = EraseSceneItem(c, pid)) { try { c.engine->Destroy(*dead); } catch (...) {} }
                    }
                    c.native_drag_clone = {};
                    FinishEdit(c);
                    throw;
                }
            }
            if (edit.cancel) {
                for (const auto& [pid, _] : c.native_drag_clone.members) {
                    if (auto dead = EraseSceneItem(c, pid)) { try { c.engine->Destroy(*dead); } catch (...) {} }
                }
                c.native_drag_clone = {};
                FinishEdit(c);
                ++c.edit_revision; ++c.scene_revision;
                return;
            }
            Pose root_target = edit.pose;
            if (c.native_drag_clone.members.size() > 1) {
                double min_ratio = 0.0, max_ratio = 1e9;
                for (const auto& [pid, start_pose] : c.native_drag_clone.members) {
                    for (std::size_t a = 0; a < 3; ++a) {
                        min_ratio = std::max(min_ratio, 0.01 / start_pose.scale[a]);
                        max_ratio = std::min(max_ratio, 1000.0 / start_pose.scale[a]);
                    }
                }
                if (min_ratio <= max_ratio) {
                    const double base = c.native_drag_clone.root_start.scale[0] > 1e-9 ? c.native_drag_clone.root_start.scale[0] : 1.0;
                    const double ratio = std::clamp(root_target.scale[0] / base, min_ratio, max_ratio);
                    root_target.scale.fill(base * ratio);
                }
            }
            try {
                for (const auto& [pid, start_pose] : c.native_drag_clone.members) {
                    const auto idx = c.items.FindIndex(pid);
                    if (!idx) continue;
                    auto& li = MutableSceneItem(c, *idx);
                    if (!c.engine->Alive(li)) continue;
                    const Pose target = c.native_drag_clone.members.size() == 1
                        ? edit.pose : Engine::NativePoseUnderDelta(start_pose, c.native_drag_clone.root_start, root_target);
                    if (target.Valid()) { c.engine->Move(li, target); c.items.UpdateSpatial(*idx); }
                }
                ++c.edit_revision; ++c.scene_revision;
            } catch (...) {
                if (edit.complete) c.native_drag_clone = {};
                FinishEdit(c);
                throw;
            }
            if (edit.complete) {
                std::vector<std::uint64_t> spawned_ids;
                spawned_ids.reserve(c.native_drag_clone.members.size());
                for (const auto& [pid, _] : c.native_drag_clone.members) spawned_ids.push_back(pid);
                c.native_drag_clone = {};
                SetSelection(c, std::move(spawned_ids));
                FinishEdit(c);
                if (c.selected_ids.size() == 1) {
                    EditFeedback(c, c.localizer.Text("native.cloned_feedback", "Cloned native object as a placed object"));
                } else if (!c.selected_ids.empty()) {
                    const auto cnt = std::to_string(c.selected_ids.size());
                    const std::array args{std::string_view(cnt)};
                    EditFeedback(c, c.localizer.Format("native.cloned_multi_feedback", "Cloned {0} native objects as placed objects", args));
                }
            }
            return;
        }
        if (c.selected_native_ids.size() == 1) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& item) { return item.id == edit.id; });
            if (found == c.native_edits.end() || found->hidden || !c.engine->NativeAlive(*found)) return;
            if (const auto pending = c.history.Current(); pending && (pending->kind != EditKind::transform || pending->gesture != edit.gesture)) FinishEdit(c);
            if (!c.history.Current()) BeginEdit(c, EditKind::transform, edit.gesture);
            try {
                c.engine->MoveNative(*found, edit.pose, edit.complete || edit.cancel);
                c.ground_cache = {};
                ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
            } catch (...) { FinishEdit(c); throw; }
            if (edit.complete || edit.cancel) FinishEdit(c);
            return;
        }
        if (edit.id != c.selected_native_ids.front()) return;
        if (c.native_drag.gesture != edit.gesture) {
            if (edit.cancel) return;
            c.native_drag = {};
            c.native_drag.gesture = edit.gesture;
            c.native_drag.root_start = NativeSelectionPose(c);
            for (const auto id : c.selected_native_ids) {
                const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& item) { return item.id == id; });
                if (found != c.native_edits.end() && !found->hidden && c.engine->NativeAlive(*found)) {
                    c.native_drag.members.emplace_back(id, found->pose);
                }
            }
        }
        if (c.native_drag.members.empty()) return;
        if (const auto pending = c.history.Current(); pending && (pending->kind != EditKind::transform || pending->gesture != edit.gesture)) FinishEdit(c);
        if (!c.history.Current()) BeginEdit(c, EditKind::transform, edit.gesture);
        Pose root_target = edit.pose;
        if (!edit.cancel) {
            double min_ratio = 0.0, max_ratio = 1e9;
            for (const auto& [id, start_pose] : c.native_drag.members) {
                for (std::size_t a = 0; a < 3; ++a) {
                    min_ratio = std::max(min_ratio, 0.01 / start_pose.scale[a]);
                    max_ratio = std::min(max_ratio, 1000.0 / start_pose.scale[a]);
                }
            }
            if (min_ratio <= max_ratio) {
                const double base = c.native_drag.root_start.scale[0] > 1e-9 ? c.native_drag.root_start.scale[0] : 1.0;
                const double ratio = std::clamp(root_target.scale[0] / base, min_ratio, max_ratio);
                root_target.scale.fill(base * ratio);
            }
        }
        const bool rebuild = edit.complete || edit.cancel;
        try {
            for (const auto& [id, start_pose] : c.native_drag.members) {
                const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& item) { return item.id == id; });
                if (found == c.native_edits.end() || found->hidden || !c.engine->NativeAlive(*found)) continue;
                const Pose target = edit.cancel ? start_pose : Engine::NativePoseUnderDelta(start_pose, c.native_drag.root_start, root_target);
                if (target.Valid()) c.engine->MoveNative(*found, target, rebuild);
            }
            c.ground_cache = {};
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
        } catch (...) {
            if (rebuild) c.native_drag = {};
            FinishEdit(c);
            throw;
        }
        if (rebuild) {
            c.native_drag = {};
            FinishEdit(c);
        }
        return;
    }
    if (edit.preview && (c.preview || (c.blueprint_preview && edit.id == c.blueprint_preview->root.id))) {
        SetPreviewFollow(c,false); MovePreview(c,edit.pose);
    } else if (!edit.preview && !HistoryBatch(c) && SelectionReady(c) && !c.selected_ids.empty()) {
        if (AnyLocked(c, c.selected_ids)) return;
        const auto id = c.selection_assembly ? c.selection_assembly->root.id : c.focus;
        if (edit.id != id) return;
        const auto destroy_left_clones = [&] {
            for (const auto left_id : c.drag_clone.left_ids) {
                if (c.hidden_ids.erase(left_id)) ++c.hidden_revision;
                if (auto dead = EraseSceneItem(c, left_id)) {
                    try { c.engine->Destroy(*dead); } catch (...) {}
                }
            }
            c.drag_clone.left_ids.clear();
        };
        if (edit.clone && c.drag_clone.gesture != edit.gesture) {
            if (edit.cancel || SamePose(edit.pose, SelectionPose(c))) {
                if (edit.complete) FinishEdit(c);
                return;
            }
            auto copies = SelectedItems(c);
            if (copies.empty()) return;
            if (c.items.size() + copies.size() > SceneLimit(c))
                throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
            if (copies.size() > Limits::SpawnBatch)
                throw std::runtime_error(c.localizer.Text("error.drag_clone_limit", "Too many objects to duplicate by dragging; use Duplicate instead"));
            if (c.history.Current()) FinishEdit(c);
            BeginEdit(c, EditKind::duplicate, edit.gesture);
            const bool single = copies.size() == 1;
            const Vector src_anchor = (single && Finite(copies.front().anchor)) ? copies.front().anchor : SelectionPose(c).position;
            const auto src_rot = NativeTransform(single ? copies.front().item.pose : SelectionPose(c)).rotation;
            std::vector<Item> left_items;
            left_items.reserve(copies.size());
            for (const auto& item : copies) left_items.push_back(item.item);
            const auto groups = PlacementGroups(c.items, left_items, false, c.group_names);
            if (!groups.names.empty()) { c.group_names.insert(groups.names.begin(), groups.names.end()); ++c.names_revision; }
            c.drag_clone = {edit.gesture, {}, src_anchor, src_rot};
            c.drag_clone.left_ids.reserve(left_items.size());
            c.items.Reserve(c.items.size() + left_items.size());
            try {
                for (std::size_t i = 0; i < left_items.size(); ++i) {
                    left_items[i].group = groups.ids[i];
                    left_items[i].subgroups = groups.subgroups[i];
                    auto live = c.engine->Spawn(left_items[i], c.next_id++, false);
                    const auto lid = live.id;
                    const bool is_hidden = live.item.hidden;
                    PushSceneItem(c, std::move(live));
                    c.drag_clone.left_ids.push_back(lid);
                    if (is_hidden && c.hidden_ids.insert(lid).second) ++c.hidden_revision;
                }
                ++c.edit_revision; ++c.scene_revision;
            } catch (...) {
                destroy_left_clones();
                c.drag_clone = {};
                FinishEdit(c);
                throw;
            }
        }
        const bool active_clone = c.drag_clone.gesture != 0 && c.drag_clone.gesture == edit.gesture;
        if (!active_clone) {
            if (const auto pending = c.history.Current(); pending && (pending->kind != EditKind::transform || pending->gesture != edit.gesture)) FinishEdit(c);
            if (!c.history.Current()) BeginEdit(c,EditKind::transform,edit.gesture);
        }
        try { MoveSelection(c,edit.pose); }
        catch (...) { if (active_clone) c.drag_clone = {}; FinishEdit(c); throw; }
        if (edit.complete) {
            if (active_clone) {
                if (edit.cancel) {
                    destroy_left_clones();
                    ++c.edit_revision; ++c.scene_revision;
                    c.duplicate_chain = {};
                } else {
                    const bool single = c.selected_ids.size() == 1;
                    const Vector cur_anchor = (single && Finite(Selected(c, c.selected_ids.front()).anchor))
                        ? Selected(c, c.selected_ids.front()).anchor
                        : SelectionPose(c).position;
                    const auto cur_rot = NativeTransform(single ? Selected(c, c.selected_ids.front()).item.pose : SelectionPose(c)).rotation;
                    const auto step = editor::ComputeRepeatStep(c.drag_clone.source_anchor, c.drag_clone.source_rot, cur_anchor, cur_rot);
                    c.duplicate_chain = {};
                    c.duplicate_chain.active_ids = c.selected_ids;
                    c.duplicate_chain.source_anchor = c.drag_clone.source_anchor;
                    c.duplicate_chain.source_rot = c.drag_clone.source_rot;
                    c.duplicate_chain.spawned_anchor = cur_anchor;
                    c.duplicate_chain.spawned_rot = cur_rot;
                    c.duplicate_chain.group_base_rot = {0,0,0,1};
                    c.duplicate_chain.step = step;
                    c.duplicate_chain.has_step = true;
                }
                c.drag_clone = {};
            }
            FinishEdit(c);
        }
    }
}
bool HasObjectHandles(const AnomalyNtePlayerServiceV1* player) {
    return player && player->struct_size >= offsetof(AnomalyNtePlayerServiceV1, get_object_handles) +
        sizeof(player->get_object_handles) && player->get_object_handles;
}
void RefreshGroundSnap(Context& c) {
    Handle pawn{}, controller{};
    if (HasObjectHandles(c.player))
        static_cast<void>(c.player->get_object_handles(c.player->user, &pawn, &controller));
    c.ground_cache = {};
    UpdateGroundSnap(c, pawn);
}
std::pair<Vector,Vector> DropSurfaceAt(Context& c, const Settings& settings, editor::Point cursor) {
    if (!Valid(settings) || !HasObjectHandles(c.player))
        throw std::runtime_error(c.localizer.Text("error.drop","The cursor could not be projected into the current world"));
    Handle pawn{},controller{};
    if (c.player->get_object_handles(c.player->user,&pawn,&controller).code != 0)
        throw std::runtime_error(c.localizer.Text("error.drop","The cursor could not be projected into the current world"));
    return c.engine->DropPoint(controller,pawn,cursor,settings.distance);
}
std::pair<Vector,Vector> DropSurface(Context& c,const Command& command) {
    if (command.has_surface) return {command.pose.position,command.surface_normal};
    return DropSurfaceAt(c, command.settings, command.cursor);
}
Pose DropTargetPose(const Vector& point, const Vector& normal, const Settings& settings, bool snap) {
    Pose pose; pose.position = point; pose.rotation = settings.rotation; pose.scale = settings.scale;
    if (snap) {
        Snap(pose, settings.grid, settings.angle_step);
        const auto drift = editor::geometry::Dot(editor::geometry::Sub(pose.position, point), normal);
        pose.position = editor::geometry::Sub(pose.position, editor::geometry::Scale(normal, drift));
    }
    if (settings.align_surface) pose.rotation = editor::AlignRotationToNormal(pose.rotation, normal);
    return pose;
}
void PositionOnSurface(Engine& engine, LiveItem& item, const Pose& target, const Vector& normal) {
    auto pose = item.item.pose;
    pose.rotation = target.rotation;
    pose.scale = target.scale;
    if (!SamePose(pose, item.item.pose)) engine.Move(item, pose);
    const auto delta = editor::DropOffset(item.anchor, item.corners, target.position, normal);
    if (editor::geometry::Length(delta) > 1e-3) {
        pose.position = editor::geometry::Add(pose.position, delta);
        engine.Move(item, pose);
    }
}
LiveItem& Selected(Context& c, std::uint64_t id) {
    const auto idx = c.items.FindIndex(id);
    if (!idx || !c.engine->Alive(c.items[*idx]))
        throw std::runtime_error(c.localizer.Text("error.stale", "This placed object no longer exists"));
    return MutableSceneItem(c, *idx);
}
void CancelPreview(Context& c) {
    if (c.preview) { c.engine->Destroy(*c.preview); c.preview.reset(); }
    if (c.blueprint_preview) {
        auto& group = *c.blueprint_preview;
        const bool placed = group.placing;
        for (std::size_t i = group.committed; i < group.items.size(); ++i) c.discarded_previews.push_back(std::move(group.items[i]));
        if (group.keep_root && group.placed_ids.size() > 1 && !c.selection_assembly) AdoptSelection(c,std::move(group.root),group.placed_ids);
        else {
            if (group.keep_root) for (const auto id : group.placed_ids) c.engine->Detach(Selected(c,id));
            c.discarded_previews.push_back(std::move(group.root));
        }
        if (!group.placement_names.empty()) {
            c.group_names.insert(group.placement_names.begin(),group.placement_names.end());
            ++c.names_revision;
        }
        c.blueprint_preview.reset();
        const auto prev_names = c.group_names.size();
        PruneGroupNames(c.group_names,c.items);
        if (c.group_names.size() != prev_names) ++c.names_revision;
        if (placed) FinishEdit(c);
    }
}
LiveItem SpawnPlacement(Context& c,const Item& item,std::uint64_t id,FurniturePolicy policy) {
    try { return c.engine->Spawn(item,id,false); }
    catch (const std::runtime_error& error) {
        if (policy != FurniturePolicy::automatic || item.furniture_class.empty() || c.engine->Faulted()) throw;
        // SpawnFurniture has already retired its partial actor. Keep pose, flags and light settings.
        auto mesh = item;
        mesh.furniture_class.clear();
        WarnFurnitureFallback(c,item.furniture_class,error.what());
        return c.engine->Spawn(mesh,id,false);
    }
}
std::uint64_t Add(Context& c,const Item& item,FurniturePolicy policy) {
    const auto limit = SceneLimit(c);
    if (c.items.size() >= limit)
        throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
    auto live = SpawnPlacement(c,item,c.next_id++,policy);
    const auto id = live.id;
    const bool locked = live.item.locked, hidden = live.item.hidden;
    PushSceneItem(c, std::move(live));
    if (locked && c.locked_ids.insert(id).second) ++c.locked_revision;
    if (hidden && c.hidden_ids.insert(id).second) ++c.hidden_revision;
    ++c.edit_revision; ++c.scene_revision;
    if (c.restore_queue.empty()) { const std::array hits{id}; Select(c,hits,SelectionMode::replace,id); }
    return id;
}
void PromoteFurniture(Context& c,LiveItem& preview,bool collision,bool hidden,FurniturePolicy policy,const LiveItem* parent = nullptr) {
    if (preview.item.furniture_class.empty()) return;
    auto spec = preview.item;
    spec.collision = collision; spec.hidden = hidden;
    auto placed = SpawnPlacement(c,spec,preview.id,policy);
    try { if (parent) c.engine->Attach(placed,*parent); }
    catch (...) { try { c.engine->Destroy(placed); } catch (...) {} throw; }
    try { c.discarded_previews.push_back(std::move(preview)); }
    catch (...) { try { c.engine->Destroy(placed); } catch (...) {} throw; }
    preview = std::move(placed);
}
void CommitMeshPreview(Context& c,LiveItem& item,bool collision,bool hidden = false,FurniturePolicy policy = FurniturePolicy::automatic) {
    if (!item.item.furniture_class.empty()) {
        PromoteFurniture(c,item,collision,hidden,policy);
    } else {
        c.engine->SetCollision(item,collision);
        if (hidden) c.engine->SetHidden(item,true);
        if (!item.ism_managed) c.engine->DemoteToIsm(item);
    }
}
std::uint64_t AddQueued(Context& c, const QueuedSpawn& entry, Handle pawn) {
    if (entry.mode == SpawnMode::raw) return Add(c,entry.item,entry.furniture_policy);
    const auto limit = SceneLimit(c);
    if (c.items.size() >= limit)
        throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
    if (entry.mode == SpawnMode::anchor) {
        auto spec = entry.item;
        spec.collision = false; spec.hidden = false;
        auto live = c.engine->Spawn(spec, c.next_id++, true);
        try {
            CenterAt(*c.engine, live, entry.item.pose.position);
            CommitMeshPreview(c,live,entry.item.collision,entry.item.hidden,entry.furniture_policy);
        } catch (...) { try { c.engine->Destroy(live); } catch (...) {} throw; }
        const auto id = live.id;
        const bool locked = live.item.locked, hidden = live.item.hidden;
        PushSceneItem(c, std::move(live));
        if (locked && c.locked_ids.insert(id).second) ++c.locked_revision;
        if (hidden && c.hidden_ids.insert(id).second) ++c.hidden_revision;
        ++c.edit_revision; ++c.scene_revision;
        return id;
    }
    std::vector<Address> ignored;
    if (const auto actor = c.engine->Resolve(pawn)) ignored.push_back(actor);
    const Vector pos = entry.item.pose.position;
    if (entry.ignore_placed) {
        AppendIgnoredSceneActorsAtXY(c, pos[0], pos[1], 10.0, ignored);
    }
    const auto hit = c.engine->TraceRay({pos[0], pos[1], pos[2] + 200.0}, {pos[0], pos[1], pos[2] - 2000.0}, ignored);
    const Vector point = (hit && Finite(hit->first)) ? hit->first : pos;
    const Vector normal = (hit && Finite(hit->second)) ? hit->second : Vector{0.0, 0.0, 1.0};
    Pose target = entry.item.pose;
    target.position = point;
    if (entry.align_surface) target.rotation = editor::AlignRotationToNormal(target.rotation, normal);
    auto spec = entry.item;
    spec.pose = target; spec.collision = false; spec.hidden = false;
    auto live = c.engine->Spawn(spec, c.next_id++, true);
    try {
        PositionOnSurface(*c.engine, live, target, normal);
        CommitMeshPreview(c,live,entry.item.collision,entry.item.hidden,entry.furniture_policy);
    } catch (...) { try { c.engine->Destroy(live); } catch (...) {} throw; }
    const auto id = live.id;
    const bool locked = live.item.locked, hidden = live.item.hidden;
    PushSceneItem(c, std::move(live));
    if (locked && c.locked_ids.insert(id).second) ++c.locked_revision;
    if (hidden && c.hidden_ids.insert(id).second) ++c.hidden_revision;
    ++c.edit_revision; ++c.scene_revision;
    return id;
}
void ClearSelection(Context& c) {
    c.pending_pick.reset(); c.pending_rect_end.reset(); SetSelection(c,{});
}
void ApplyDropPreview(Context& c, const DropPreviewIntent& intent) {
    if (!Same(intent.world, c.world) || HistoryBatch(c) || c.history_replay) return;
    if (c.waiting_command && c.waiting_command->settings.asset != intent.asset &&
        (c.waiting_command->action == Action::place || c.waiting_command->action == Action::preview ||
         c.waiting_command->action == Action::drop_asset)) c.waiting_command.reset();
    if (!EnsureWorldAsset(c, intent.asset)) return;
    const auto [point, normal] = DropSurfaceAt(c, intent.settings, intent.cursor);
    const auto target = DropTargetPose(point, normal, intent.settings, intent.snap);
    if (!c.preview || c.preview->item.asset != intent.asset) {
        CancelPreview(c); ClearSelection(c);
        c.preview_settings = intent.settings;
        Item spec{intent.asset, target, false};
        spec.furniture_class = DefaultFurnitureClass(spec.asset);
        spec.custom_data = intent.custom_data;
        NormalizeCustomData(spec.custom_data);
        auto preview = c.engine->Spawn(spec, 0, true);
        try { PositionOnSurface(*c.engine, preview, target, normal); }
        catch (...) { try { c.engine->Destroy(preview); } catch (...) {} throw; }
        c.preview = std::move(preview);
        SetPreviewFollow(c, false);
    } else {
        c.preview_settings = intent.settings;
        SetPreviewFollow(c, false);
        if (c.preview->item.custom_data != intent.custom_data) c.engine->SetCustomData(*c.preview, intent.custom_data);
        PositionOnSurface(*c.engine, *c.preview, target, normal);
    }
}
void ApplyNativeState(Context& c, NativeEdit& edit, const NativeEdit& target) {
    if (!target.hidden && SamePose(target.pose, target.original_pose) && target.custom_data == target.original_custom_data) {
        c.engine->RestoreNative(edit);
    } else {
        if (edit.hidden && !target.hidden) c.engine->SetNativeHidden(edit, false);
        if (!SamePose(edit.pose, target.pose)) c.engine->MoveNative(edit, target.pose);
        if (edit.custom_data != target.custom_data && !c.engine->SetNativeCustomData(edit, target.custom_data))
            throw std::runtime_error(c.localizer.Text("error.native_write", "Could not apply native object changes"));
        if (!edit.hidden && target.hidden) c.engine->SetNativeHidden(edit, true);
    }
    edit.group = target.group;
    if (target.group >= c.next_native_group_id) c.next_native_group_id = target.group + 1;
}
void BeginHistoryReplay(Context& c,bool redo) {
    if (c.history_replay) return;
    c.waiting_command.reset(); c.restore_queue.clear(); c.duplicate_chain = {}; c.drag_clone = {}; c.native_drag_clone = {};
    if (c.select_spawned) SetSelection(c,std::move(c.spawn_selection));
    c.select_spawned = false; CancelPreview(c); FinishEdit(c);
    auto entry = c.history.Take(redo); if (!entry) return;
    try {
        if (!entry->native_changes.empty() && entry->changes.empty() && !entry->names_before) {
            // Unloaded components cannot be replayed. Exclude them before any writes
            // so an interrupted batch also records only the reachable objects.
            const auto total = entry->native_changes.size();
            const bool changes_plan = entry->plan_before || entry->plan_after;
            std::unordered_set<std::uint64_t> skipped;
            std::erase_if(entry->native_changes, [&](const HistoryNativeChange& change) {
                const auto& target = redo ? change.after : change.before;
                if (c.engine->NativeAlive(target)) return false;
                skipped.insert(change.before.id);
                skipped.insert(change.after.id);
                return true;
            });
            const auto skipped_count = total - entry->native_changes.size();
            const auto feedback = [&] {
                if (!skipped_count) return HistoryFeedback(c, entry->kind, redo);
                const auto done = std::to_string(entry->native_changes.size()), missed = std::to_string(skipped_count);
                const std::array args{std::string_view(done), std::string_view(missed)};
                EditFeedback(c, redo
                    ? c.localizer.Format("history.redo_skipped", "Redid {0} objects · Skipped {1} unavailable", args)
                    : c.localizer.Format("history.undo_skipped", "Undid {0} objects · Skipped {1} unavailable", args));
            };
            if (entry->native_changes.empty()) return feedback();
            if (skipped_count) {
                for (auto* selection : {&entry->native_selection_before, &entry->native_selection_after})
                    std::erase_if(*selection, [&](auto id) { return skipped.contains(id); });
                for (auto* plan : {&entry->plan_before, &entry->plan_after}) {
                    if (!*plan) continue;
                    auto filtered = std::make_shared<std::vector<NativeEdit>>(**plan);
                    std::erase_if(*filtered, [&](const NativeEdit& edit) { return skipped.contains(edit.id); });
                    *plan = filtered->empty() ? nullptr : std::move(filtered);
                }
            }
            for (const auto& change : entry->native_changes) {
                const auto& target = redo ? change.after : change.before;
                auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) {
                    return SameNativeKey(e, target);
                });
                if (found == c.native_edits.end()) {
                    NativeEdit inserted = target;
                    // Initialize state to current world state (original_pose, visible) if not currently tracked
                    inserted.pose = target.original_pose;
                    inserted.hidden = false;
                    inserted.group = 0;
                    inserted.custom_data = target.original_custom_data;
                    if (inserted.id >= c.next_native_id) c.next_native_id = inserted.id + 1;
                    c.native_edits.push_back(std::move(inserted));
                    found = std::prev(c.native_edits.end());
                }
                if (entry->kind == EditKind::variant) {
                    // A color-only undo must not rebuild transforms or physics.
                    if (found->custom_data != target.custom_data && !c.engine->SetNativeCustomData(*found,target.custom_data))
                        throw std::runtime_error(c.localizer.Text("variant.failed", "Could not apply the style change"));
                } else {
                    ApplyNativeState(c, *found, target);
                }
            }
            if (changes_plan)
                c.applied_plan = redo ? entry->plan_after : entry->plan_before;
            const auto& wanted_native = redo ? entry->native_selection_after : entry->native_selection_before;
            c.selected_native_ids.clear();
            c.native_drag = {};
            for (const auto id : wanted_native) {
                const auto sel = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                if (sel != c.native_edits.end() && !sel->hidden && c.engine->NativeAlive(*sel) && !Contains(c.selected_native_ids, sel->id)) {
                    c.selected_native_ids.push_back(sel->id);
                }
            }
            if (!c.selected_native_ids.empty()) ClearSelection(c);
            PruneUnmodifiedNative(c);
            c.ground_cache = {};
            c.editor_frame.store({});
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
            feedback();
            c.history.Complete(std::move(*entry), redo);
            return;
        }
        const bool root_transform = entry->kind == EditKind::transform && entry->root_before.id &&
            entry->root_before.id == entry->root_after.id && c.selection_assembly && c.selection_assembly->Ready() &&
            c.selection_assembly->root.id == entry->root_before.id && c.selected_ids == entry->selection_before && c.selected_ids == entry->selection_after &&
            std::all_of(entry->changes.begin(),entry->changes.end(),[](const auto& change) {
                return change.before && change.after && change.before->asset == change.after->asset &&
                    change.before->collision == change.after->collision && change.before->group == change.after->group;
            });
        if (root_transform) {
            MoveSelection(c,redo ? entry->root_after.pose : entry->root_before.pose);
            HistoryFeedback(c,entry->kind,redo); c.history.Complete(std::move(*entry),redo); return;
        }
        const bool metadata = entry->MetadataOnly();
        if (!metadata) ClearSelection(c);
        c.history_replay = HistoryReplay{std::move(*entry),redo,metadata};
    } catch (...) {
        c.history.Interrupted(*entry,HistorySnapshot(c,&*entry),redo);
        if (!entry->native_changes.empty()) {
            c.ground_cache = {};
            c.editor_frame.store({});
            ++c.edit_revision;
            ++c.scene_revision;
            ++c.native_revision;
        }
        throw;
    }
}
void TickHistory(Context& c) {
    if (!c.history_replay) return;
    auto& replay = *c.history_replay;
    if (!replay.metadata_only && c.selection_assembly) return;
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
    try {
        for (unsigned count = 0; replay.cursor < replay.entry.changes.size(); ++count) {
            const auto& change = replay.entry.changes[replay.cursor]; const auto& target = replay.redo ? change.after : change.before;
            const auto found_idx = c.items.FindIndex(change.id);
            if (replay.entry.kind == EditKind::terrain && target && target->terrain && found_idx && c.items[*found_idx].item.terrain) {
                auto& item = c.items.MutableAt(*found_idx);
                c.engine->ReshapeTerrain(item,target->terrain);
                c.items.UpdateSpatial(*found_idx);
                ++replay.cursor; ++c.scene_revision;
                if (count == 3 || std::chrono::steady_clock::now() >= deadline) break;
                continue;
            }
            const bool respawn = target && (!found_idx || c.items[*found_idx].item.asset != target->asset ||
                c.items[*found_idx].item.mirror_axes != target->mirror_axes || c.items[*found_idx].item.furniture_class != target->furniture_class ||
                c.items[*found_idx].item.source_mesh != target->source_mesh || c.items[*found_idx].item.dry_surface != target->dry_surface ||
                !SameTerrain(c.items[*found_idx].item.terrain,target->terrain));
            if (target && !replay.metadata_only &&
                (respawn || !SameSourceLightLayout(c.items[*found_idx].item.source_lights,target->source_lights)) &&
                !EnsureItemAssets(c,*target)) return;
            if (!target) {
                if (found_idx) {
                    if (c.locked_ids.erase(change.id)) ++c.locked_revision;
                    if (c.hidden_ids.erase(change.id)) ++c.hidden_revision;
                    c.discarded_previews.push_back(c.items.EraseAt(*found_idx));
                }
            } else if (!found_idx) {
                c.items.Push(c.engine->Spawn(*target,change.id,false));
                if (target->locked ? c.locked_ids.insert(change.id).second : (c.locked_ids.erase(change.id) != 0)) ++c.locked_revision;
                if (target->hidden ? c.hidden_ids.insert(change.id).second : (c.hidden_ids.erase(change.id) != 0)) ++c.hidden_revision;
            } else if (respawn) {
                auto live = c.engine->Spawn(*target,change.id,false);
                c.discarded_previews.push_back(c.items[*found_idx]);
                c.items.ReplaceAt(*found_idx, std::move(live));
                if (target->locked ? c.locked_ids.insert(change.id).second : (c.locked_ids.erase(change.id) != 0)) ++c.locked_revision;
                if (target->hidden ? c.hidden_ids.insert(change.id).second : (c.hidden_ids.erase(change.id) != 0)) ++c.hidden_revision;
            } else {
                auto& item = c.items.MutableAt(*found_idx);
                if (item.item.custom_data != target->custom_data && !c.engine->SetCustomData(item,target->custom_data))
                    throw std::runtime_error(c.localizer.Text("variant.failed", "Could not apply the style change"));
                if (!SamePose(item.item.pose,target->pose)) {
                    c.engine->Move(item,target->pose);
                    c.items.UpdateSpatial(*found_idx);
                }
                TrackIsmChange track{c, *found_idx};
                if (item.item.light != target->light) c.engine->SetLight(item,target->light);
                if (item.item.source_lights != target->source_lights) c.engine->SetSourceLights(item,target->source_lights);
                if (item.item.collision != target->collision) c.engine->SetCollision(item,target->collision);
                if (item.item.hidden != target->hidden) c.engine->SetHidden(item,target->hidden);
                c.items.SetGroups(*found_idx, target->group, target->subgroups);
                c.items.MutableAt(*found_idx).item.locked = target->locked;
                if (target->locked ? c.locked_ids.insert(change.id).second : (c.locked_ids.erase(change.id) != 0)) ++c.locked_revision;
                if (target->hidden ? c.hidden_ids.insert(change.id).second : (c.hidden_ids.erase(change.id) != 0)) ++c.hidden_revision;
            }
            ++replay.cursor; ++c.scene_revision;
            if (!replay.metadata_only && (count >= 255 || std::chrono::steady_clock::now() >= deadline)) break;
        }
        if (replay.cursor == replay.entry.changes.size()) {
            if (const auto& names = replay.redo ? replay.entry.names_after : replay.entry.names_before) {
                c.group_names = *names; ++c.names_revision; ++c.scene_revision;
            }
            const auto& wanted = replay.redo ? replay.entry.selection_after : replay.entry.selection_before;
            std::vector<std::uint64_t> ids;
            ids.reserve(wanted.size());
            for (const auto id : wanted) if (c.items.Contains(id)) ids.push_back(id);
            SetSelection(c,std::move(ids)); HistoryFeedback(c,replay.entry.kind,replay.redo);
            c.history.Complete(std::move(replay.entry),replay.redo); c.history_replay.reset();
        }
    } catch (...) {
        c.history.Interrupted(replay.entry,HistorySnapshot(c,&replay.entry),replay.redo); c.history_replay.reset(); throw;
    }
}
void Execute(Context& c,const Command& command);
#include "nearby.hpp"
void ExecuteAction(Context& c, const Command& command) {
    switch (command.action) {
    case Action::scan_nearby: case Action::cancel_nearby: case Action::select_nearby:
    case Action::save_native_plan: case Action::apply_native_plan: case Action::delete_native_plan:
        NearbyCommand(c, command);
        break;
    case Action::refresh:
        c.assets.Refresh(); c.scanning = true;
        break;
    case Action::preview: {
        if (!c.restore_queue.empty()) break;
        CancelPreview(c); ClearSelection(c);
        c.preview_settings = command.settings;
        const auto target = Placement(c, command.settings);
        Item spec{command.settings.asset, target, command.settings.collision};
        spec.furniture_class = command.furniture_class;
        spec.custom_data = command.custom_data;
        NormalizeCustomData(spec.custom_data);
        auto preview = c.engine->Spawn(spec, 0, true);
        try { CenterAt(*c.engine, preview, target.position); }
        catch (...) { try { c.engine->Destroy(preview); } catch (...) {} throw; }
        c.preview = std::move(preview);
        SetPreviewFollow(c,command.settings.follow_player);
        break;
    }
    case Action::preview_blueprint: {
        if (!c.restore_queue.empty() || !command.blueprint) break;
        Pose pose;
        try { pose = BlueprintPlacement(c,*command.blueprint,command.settings); }
        catch (const std::exception& error) { c.blueprint_error = error.what(); break; }
        if (command.blueprint->items.empty() || c.items.size()+command.blueprint->items.size() > SceneLimit(c))
            throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
        CancelPreview(c); c.waiting_command.reset(); c.blueprint_error.clear();
        BlueprintPreview group; group.blueprint = command.blueprint;
        auto placement = PlacementGroups(c.items,group.blueprint->items,command.combine,group.blueprint->group_names);
        group.placement_groups = std::move(placement.ids); group.placement_subgroups = std::move(placement.subgroups); group.placement_names = std::move(placement.names);
        group.items.reserve(group.blueprint->items.size()); group.local_corners.reserve(group.blueprint->items.size());
        group.root = c.engine->SpawnAuxiliary("/Script/Engine.StaticMeshActor",pose); group.root.id = c.next_id++;
        c.blueprint_preview = std::move(group); c.preview_settings = command.settings;
        SetPreviewFollow(c,command.settings.blueprint_relative && command.settings.follow_player); ClearSelection(c);
        break;
    }
    case Action::blueprint_mode:
        if (c.blueprint_preview && !c.blueprint_preview->placing) {
            try {
                auto& group = *c.blueprint_preview;
                auto placement = PlacementGroups(c.items, group.blueprint->items, command.combine, group.blueprint->group_names);
                group.placement_groups = std::move(placement.ids);
                group.placement_subgroups = std::move(placement.subgroups);
                group.placement_names = std::move(placement.names);
                const auto pose = BlueprintPlacement(c,*group.blueprint,command.settings);
                MovePreview(c,pose); c.preview_settings = command.settings;
                SetPreviewFollow(c,command.settings.blueprint_relative && command.settings.follow_player); c.blueprint_error.clear();
            } catch (const std::exception& error) { c.blueprint_error = error.what(); }
        }
        break;
    case Action::place:
        if (!c.restore_queue.empty()) break;
        if (c.blueprint_preview) {
            auto& group = *c.blueprint_preview;
            if (group.items.size() != group.blueprint->items.size() || group.placing) break;
            if (c.items.size()+group.items.size() > SceneLimit(c))
                throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
            c.items.Reserve(c.items.size()+group.items.size()); group.placing = true; SetPreviewFollow(c,false);
            group.keep_root = !c.selection_assembly && c.selected_ids.empty();
            group.placed_ids.reserve(group.items.size());
            break;
        } else if (c.preview) {
            if (c.items.size() >= SceneLimit(c))
                throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
            auto item = std::move(*c.preview); c.preview.reset();
            std::uint64_t placed_id{};
            try {
                CommitMeshPreview(c,item,c.preview_settings.collision,item.item.hidden);
                item.id = c.next_id++;
                placed_id = item.id;
                PushSceneItem(c, std::move(item));
            } catch (...) { try { c.engine->Destroy(item); } catch (...) {} throw; }
            ++c.edit_revision; ++c.scene_revision;
            const std::array hits{placed_id}; Select(c,hits,SelectionMode::replace,hits.front());
        } else {
            if (c.items.size() >= SceneLimit(c))
                throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
            const auto target = Placement(c, command.settings);
            Item spec{command.settings.asset, target, false};
            spec.furniture_class = command.furniture_class;
            spec.custom_data = command.custom_data;
            NormalizeCustomData(spec.custom_data);
            auto item = c.engine->Spawn(spec, c.next_id++, true);
            try {
                CenterAt(*c.engine, item, target.position);
                CommitMeshPreview(c,item,command.settings.collision);
            } catch (...) { try { c.engine->Destroy(item); } catch (...) {} throw; }
            const auto id = item.id; PushSceneItem(c, std::move(item)); ++c.edit_revision; ++c.scene_revision;
            const std::array hits{id}; Select(c, hits, SelectionMode::replace, id);
        }
        Status(c, c.localizer.Text("status.placed", "Object placed in the current world"));
        break;
    case Action::cancel: CancelPreview(c); break;
    case Action::deselect:
        ClearSelection(c);
        if (!c.selected_native_ids.empty()) SetNativeSelection(c, {});
        break;
    case Action::select_item:
        if (c.items.Contains(command.id)) {
            if (command.expand_group) {
                const std::array hits{command.id}; Select(c,hits,command.selection_mode,command.id);
            } else if (command.selection_mode == SelectionMode::toggle) {
                auto ids = c.selected_ids;
                if (c.selected_set.contains(command.id)) std::erase(ids, command.id);
                else ids.push_back(command.id);
                SetSelection(c, std::move(ids), command.id);
            } else {
                SetSelection(c, {command.id}, command.id);
            }
        }
        break;
    case Action::toggle_lock: {
        if (c.selected_ids.empty() || c.preview || c.blueprint_preview) break;
        const bool any_locked = AnyLocked(c, c.selected_ids);
        SetItemsLocked(c, c.selected_ids, !any_locked);
        ++c.edit_revision; ++c.scene_revision;
        Status(c, any_locked
            ? c.localizer.Text("status.unlocked", "Selected objects unlocked")
            : c.localizer.Text("status.locked_now", "Selected objects locked"));
        break;
    }
    case Action::toggle_hide: {
        if (c.selected_ids.empty() || c.preview || c.blueprint_preview) break;
        const bool any_hidden = AnyHidden(c, c.selected_ids);
        const bool next_hidden = !any_hidden;
        SetItemsHidden(c, c.selected_ids, next_hidden);
        if (next_hidden) ClearSelection(c);
        ++c.edit_revision; ++c.scene_revision;
        Status(c, next_hidden
            ? c.localizer.Text("status.hidden_now", "Selected objects hidden")
            : c.localizer.Text("status.shown_now", "Selected objects shown"));
        break;
    }
    case Action::unhide_all: {
        if (c.hidden_ids.empty()) break;
        std::vector<std::uint64_t> ids(c.hidden_ids.begin(), c.hidden_ids.end());
        const auto updated = SetItemsHidden(c, ids, false);
        if (!c.hidden_ids.empty()) { c.hidden_ids.clear(); ++c.hidden_revision; }
        if (updated) {
            ++c.edit_revision; ++c.scene_revision;
            const auto count_str = std::to_string(updated);
            const std::array args{std::string_view(count_str)};
            Status(c, c.localizer.Format("status.unhidden_all", "Shown {0} hidden object(s)", args));
        }
        break;
    }
    case Action::replace_asset: {
        if (c.selected_ids.empty() || !SelectionReady(c) || c.preview || c.blueprint_preview) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        const auto& new_asset = command.settings.asset;
        if (!AssetPath(new_asset)) break;
        const bool any_different = std::any_of(c.selected_ids.begin(), c.selected_ids.end(), [&](std::uint64_t id) {
            const auto* item = c.items.Find(id);
            return item && item->item.asset != new_asset;
        });
        if (!any_different) break;
        if (c.selection_assembly) {
            auto& assembly = *c.selection_assembly;
            for (std::size_t i = assembly.detached; i < assembly.attached; ++i) {
                if (c.engine->Alive(assembly.members[i].object)) c.engine->Detach(assembly.members[i].object);
            }
            c.engine->Destroy(assembly.root);
            c.selection_assembly.reset();
        }
        std::size_t replaced{};
        for (const auto id : c.selected_ids) {
            const auto idx = c.items.FindIndex(id);
            if (!idx) continue;
            const auto& old_item = c.items[*idx];
            if (old_item.item.asset == new_asset) continue;
            const Vector old_anchor = Finite(old_item.anchor) ? old_item.anchor : old_item.item.pose.position;
            double old_bottom_z = old_item.corners[0][2];
            for (const auto& pt : old_item.corners) old_bottom_z = std::min(old_bottom_z, pt[2]);
            Item next = old_item.item;
            next.asset = new_asset;
            next.furniture_class = command.furniture_class;
            next.source_lights.clear(); next.source_mesh.reset(); next.terrain.reset();
            next.collision = false;
            next.custom_data = command.custom_data;
            NormalizeCustomData(next.custom_data);
            auto live = c.engine->Spawn(next, old_item.id, true);
            try {
                const Vector new_anchor = Finite(live.anchor) ? live.anchor : live.item.pose.position;
                double new_bottom_z = live.corners[0][2];
                for (const auto& pt : live.corners) new_bottom_z = std::min(new_bottom_z, pt[2]);
                const Vector target_anchor{old_anchor[0], old_anchor[1], old_bottom_z + (new_anchor[2] - new_bottom_z)};
                CenterAt(*c.engine, live, target_anchor);
                CommitMeshPreview(c,live,old_item.item.collision,old_item.item.hidden);
            } catch (...) { try { c.engine->Destroy(live); } catch (...) {} throw; }
            c.discarded_previews.push_back(old_item);
            ReplaceSceneItem(c, *idx, std::move(live));
            ++replaced;
        }
        if (replaced) {
            c.duplicate_chain = {};
            c.drag_intent.store({});
            c.editor_frame.store({});
            ++c.edit_revision; ++c.scene_revision;
            const auto count_str = std::to_string(replaced);
            const std::array args{std::string_view(count_str)};
            Status(c, c.localizer.Format("status.replaced", "Replaced mesh on {0} object(s)", args));
        }
        break;
    }
    case Action::set_preview_custom_data: {
        if (c.preview && c.preview->item.asset == command.settings.asset) {
            auto next_cd = command.custom_data;
            NormalizeCustomData(next_cd);
            if (c.preview->item.custom_data != next_cd) {
                if (!c.engine->SetCustomData(*c.preview, next_cd))
                    throw std::runtime_error(c.localizer.Text("variant.failed", "Could not apply the style change"));
                ++c.edit_revision; ++c.scene_revision;
            }
        }
        break;
    }
    case Action::set_custom_data: {
        if (c.selected_ids.empty() || c.preview || c.blueprint_preview) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        if (command.custom_data_index >= static_cast<int>(MaxCustomDataFloats)) break;
        if (!std::isfinite(command.custom_data_value)) break;
        std::size_t updated{};
        for (const auto id : c.selected_ids) {
            const auto idx = c.items.FindIndex(id);
            if (!idx) continue;
            auto next = c.items[*idx].item.custom_data;
            if (command.custom_data_index < 0) {
                next.clear();
            } else {
                const auto slot = static_cast<std::size_t>(command.custom_data_index);
                SetColorSlot(next,slot,command.reset_color_slot ? 0.0f : command.custom_data_value);
            }
            if (next == c.items[*idx].item.custom_data) continue;
            auto& item = MutableSceneItem(c, *idx);
            if (!c.engine->SetCustomData(item, next))
                throw std::runtime_error(c.localizer.Text("variant.failed", "Could not apply the style change"));
            ++updated;
        }
        if (updated) {
            ++c.edit_revision; ++c.scene_revision;
            const auto count_str = std::to_string(updated);
            const std::array args{std::string_view(count_str)};
            EditFeedback(c, command.custom_data_index < 0 || command.reset_color_slot
                ? c.localizer.Format("status.variant_reset", "Reset style variant on {0} object(s)", args)
                : c.localizer.Format("status.variant_applied", "Updated style variant on {0} object(s)", args));
        }
        break;
    }
    case Action::set_light: {
        if (c.preview || c.blueprint_preview) break;
        const auto idx = c.items.FindIndex(command.id);
        if (!idx) break;
        if (c.locked_ids.contains(command.id)) {
            Status(c,c.localizer.Text("status.locked","Selected objects are locked; unlock them first"));
            break;
        }
        if (command.light && !ValidPointLight(*command.light))
            throw std::runtime_error(c.localizer.Text("error.light_settings","Point lighting settings are invalid"));
        if (c.items[*idx].item.light != command.light) {
            auto& item = MutableSceneItem(c, *idx);
            TrackIsmChange track{c, *idx};
            c.engine->SetLight(item,command.light);
            ++c.edit_revision; ++c.scene_revision;
        }
        break;
    }
    case Action::interact_furniture: {
        if (c.preview || c.blueprint_preview || c.selected_ids.size() != 1 || c.selected_ids.front() != command.id) break;
        const auto* found = c.items.Find(command.id);
        if (!found || found->item.furniture_class.empty()) break;
        if (c.locked_ids.contains(found->id)) {
            Status(c,c.localizer.Text("status.locked","Selected objects are locked; unlock them first"));
            break;
        }
        Handle pawn{},controller{};
        if (HasObjectHandles(c.player)) static_cast<void>(c.player->get_object_handles(c.player->user,&pawn,&controller));
        c.engine->InteractFurniture(*found,controller);
        break;
    }
    case Action::set_source_light_enabled: {
        if (c.preview || c.blueprint_preview) break;
        const auto idx = c.items.FindIndex(command.id);
        if (!idx || c.items[*idx].item.source_lights.empty()) break;
        if (c.locked_ids.contains(command.id)) {
            Status(c,c.localizer.Text("status.locked","Selected objects are locked; unlock them first"));
            break;
        }
        auto sources = c.items[*idx].item.source_lights;
        for (auto& source : sources) source.enabled = command.source_light_enabled;
        if (sources != c.items[*idx].item.source_lights) {
            auto& item = MutableSceneItem(c, *idx);
            TrackIsmChange track{c, *idx};
            c.engine->SetSourceLights(item,sources);
            ++c.edit_revision; ++c.scene_revision;
        }
        break;
    }
    case Action::set_collision: {
        if (c.selected_ids.empty() || c.preview || c.blueprint_preview) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        std::size_t updated{};
        Engine::IsmFlush flush{*c.engine};
        for (const auto id : c.selected_ids) {
            const auto idx = c.items.FindIndex(id);
            if (!idx || c.items[*idx].item.collision == command.collision) continue;
            auto& item = MutableSceneItem(c, *idx);
            c.engine->SetCollision(item, command.collision, true);
            ++updated;
        }
        if (updated) {
            ++c.edit_revision; ++c.scene_revision;
            const auto count_str = std::to_string(updated);
            const std::array args{std::string_view(count_str)};
            Status(c, command.collision
                ? c.localizer.Format("status.collision_on", "Enabled collision on {0} object(s)", args)
                : c.localizer.Format("status.collision_off", "Disabled collision on {0} object(s)", args));
        }
        break;
    }
    case Action::snap_preview: {
        if (!c.preview && (!c.blueprint_preview || c.blueprint_preview->placing)) break;
        RefreshGroundSnap(c);
        if (!c.ground_anchor_z) break;
        if (c.blueprint_preview) {
            const auto& group = *c.blueprint_preview;
            Pose pose = group.root.item.pose;
            if (command.settings.align_surface && c.ground_point && c.ground_normal) {
                pose = editor::AlignPoseToSurface(pose, pose.position, group.Corners(), *c.ground_point, *c.ground_normal, pose.rotation[1]);
            } else {
                pose.position[2] = *c.ground_anchor_z;
            }
            SetPreviewFollow(c, false);
            MovePreview(c, pose);
        } else if (c.preview) {
            const auto& preview = *c.preview;
            const Vector anchor = Finite(preview.anchor) ? preview.anchor : preview.item.pose.position;
            Pose pose = preview.item.pose;
            if (command.settings.align_surface && c.ground_point && c.ground_normal) {
                pose = editor::AlignPoseToSurface(pose, anchor, preview.corners, *c.ground_point, *c.ground_normal, pose.rotation[1]);
            } else {
                Pose target = pose;
                target.position = anchor;
                target.position[2] = *c.ground_anchor_z;
                pose = editor::PoseFromAnchor(pose, anchor, target);
            }
            SetPreviewFollow(c, false);
            MovePreview(c, pose);
        }
        Status(c, c.localizer.Text("status.preview_snapped", "Preview snapped to the surface below"));
        break;
    }
    case Action::snap_selection: {
        if (c.selected_ids.empty() || !SelectionReady(c) || c.preview || c.blueprint_preview) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        RefreshGroundSnap(c);
        const bool single = c.selected_ids.size() == 1;
        Pose pose = single ? Selected(c, c.selected_ids.front()).item.pose : SelectionPose(c);
        if (single) {
            const auto& item = Selected(c, c.selected_ids.front());
            if (Finite(item.anchor)) pose.position = item.anchor;
        }
        Snap(pose, command.settings.grid, command.settings.angle_step);
        if (c.ground_anchor_z) pose.position[2] = *c.ground_anchor_z;
        if (single) {
            const auto& item = Selected(c, c.selected_ids.front());
            if (Finite(item.anchor)) pose = editor::PoseFromAnchor(item.item.pose, item.anchor, pose);
        }
        MoveSelection(c, pose);
        if (command.settings.align_surface) {
            RefreshGroundSnap(c);
            if (c.ground_point && c.ground_normal) {
                const auto& active = single ? Selected(c, c.selected_ids.front()) : c.selection_assembly->root;
                const Vector anchor = (single && Finite(active.anchor)) ? active.anchor : active.item.pose.position;
                const auto corners = single ? active.corners : c.selection_assembly->Corners();
                const auto aligned = editor::AlignPoseToSurface(active.item.pose, anchor, corners, *c.ground_point, *c.ground_normal, active.item.pose.rotation[1]);
                MoveSelection(c, aligned);
            }
        }
        Status(c, c.localizer.Text("status.updated", "Placement updated"));
        break;
    }
    case Action::move: {
        if (command.id != c.focus || !SelectionReady(c)) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        auto pose = command.pose;
        if (command.anchor_pose && c.selected_ids.size() == 1) {
            const auto& item = Selected(c, c.selected_ids.front());
            if (Finite(item.anchor)) pose = editor::PoseFromAnchor(item.item.pose, item.anchor, command.pose);
        }
        MoveSelection(c, pose);
        if (command.align_to_ground && !c.selected_ids.empty()) {
            RefreshGroundSnap(c);
            if (c.ground_point && c.ground_normal) {
                const bool single = c.selected_ids.size() == 1;
                const auto& active = single ? Selected(c, c.selected_ids.front()) : c.selection_assembly->root;
                const Vector anchor = (single && Finite(active.anchor)) ? active.anchor : active.item.pose.position;
                const auto corners = single ? active.corners : c.selection_assembly->Corners();
                const auto aligned = editor::AlignPoseToSurface(active.item.pose, anchor, corners, *c.ground_point, *c.ground_normal, active.item.pose.rotation[1]);
                MoveSelection(c, aligned);
            }
        }
        if (c.selected_ids.size() == 1) c.engine->SetCollision(Selected(c,c.selected_ids.front()),command.collision);
        Status(c, c.localizer.Text("status.updated", "Placement updated"));
        break;
    }
    case Action::duplicate: {
        if (!c.restore_queue.empty() || c.preview || c.blueprint_preview) break;
        auto copies = SelectedItems(c); if (copies.empty()) break;
        if (c.items.size()+copies.size() > SceneLimit(c)) throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
        std::vector<Item> source; for (const auto& item : copies) { auto copy = item.item; copy.locked = false; copy.hidden = false; source.push_back(std::move(copy)); }
        const auto groups = PlacementGroups(c.items,source,false,c.group_names);
        if (!groups.names.empty()) { c.group_names.insert(groups.names.begin(),groups.names.end()); ++c.names_revision; }
        const bool single = copies.size() == 1;
        const Vector current_anchor = (single && Finite(copies.front().anchor)) ? copies.front().anchor : SelectionPose(c).position;
        const auto raw_rot = NativeTransform(single ? copies.front().item.pose : SelectionPose(c)).rotation;
        const bool same_chain = command.repeat_duplicate && !c.duplicate_chain.awaiting_spawn &&
            !c.duplicate_chain.active_ids.empty() && c.duplicate_chain.active_ids == c.selected_ids;
        const auto current_rot = (single || !same_chain) ? raw_rot : editor::Multiply(raw_rot, c.duplicate_chain.group_base_rot);
        bool use_repeat{};
        editor::RepeatStep repeat_step{};
        if (same_chain) {
            const bool moved = editor::geometry::Length(editor::geometry::Sub(current_anchor, c.duplicate_chain.spawned_anchor)) > 1e-2 ||
                !editor::SameRotation(current_rot, c.duplicate_chain.spawned_rot, 1e-5);
            if (moved) {
                repeat_step = editor::ComputeRepeatStep(c.duplicate_chain.source_anchor, c.duplicate_chain.source_rot, current_anchor, current_rot);
                use_repeat = true;
            } else if (c.duplicate_chain.has_step) {
                repeat_step = c.duplicate_chain.step;
                use_repeat = true;
            }
        }
        if (use_repeat) {
            const auto [next_anchor, next_rot] = editor::ApplyRepeatStep(current_anchor, current_rot, repeat_step);
            const auto world_delta_rot = editor::Multiply(next_rot, editor::Inverse(current_rot));
            for (std::size_t i = 0; i < source.size(); ++i) {
                source[i].pose = editor::TransformPoseRigid(source[i].pose, current_anchor, next_anchor, world_delta_rot);
                source[i].group = groups.ids[i]; source[i].subgroups = groups.subgroups[i];
                c.restore_queue.push_back(std::move(source[i]));
            }
            c.duplicate_chain = {};
            c.duplicate_chain.source_anchor = current_anchor;
            c.duplicate_chain.source_rot = current_rot;
            c.duplicate_chain.group_base_rot = single ? editor::Quaternion{0,0,0,1} : next_rot;
            c.duplicate_chain.step = repeat_step;
            c.duplicate_chain.has_step = true;
            c.duplicate_chain.awaiting_spawn = true;
        } else {
            auto origin = current_anchor[0];
            auto delta = command.settings.move_step;
            if (command.settings.snap) delta = std::round((origin+delta)/command.settings.grid)*command.settings.grid-origin;
            for (std::size_t i = 0; i < source.size(); ++i) {
                if (source.size() == 1) {
                    source[i].pose = (command.anchor_pose && Finite(copies.front().anchor))
                        ? editor::PoseFromAnchor(copies.front().item.pose, copies.front().anchor, command.pose)
                        : command.pose;
                }
                source[i].pose.position[0] += delta; source[i].group = groups.ids[i]; source[i].subgroups = groups.subgroups[i]; c.restore_queue.push_back(std::move(source[i]));
            }
            c.duplicate_chain = {};
            if (command.repeat_duplicate) {
                c.duplicate_chain.source_anchor = current_anchor;
                c.duplicate_chain.source_rot = current_rot;
                c.duplicate_chain.group_base_rot = {0,0,0,1};
                c.duplicate_chain.awaiting_spawn = true;
            }
        }
        c.spawn_selection.clear(); c.select_spawned = true;
        break;
    }
    case Action::remove: {
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        const auto removing = c.selected_ids;
        bool locked_changed{}, hidden_changed{}, removed_any{};
        for (const auto id : removing) {
            if (auto dead = EraseSceneItem(c, id)) {
                locked_changed |= (c.locked_ids.erase(id) != 0);
                hidden_changed |= (c.hidden_ids.erase(id) != 0);
                c.discarded_previews.push_back(std::move(*dead));
                removed_any = true;
            }
        }
        if (locked_changed) ++c.locked_revision;
        if (hidden_changed) ++c.hidden_revision;
        if (removed_any) ++c.scene_revision;
        ClearSelection(c);
        const auto prev_names = c.group_names.size();
        PruneGroupNames(c.group_names,c.items);
        if (c.group_names.size() != prev_names) ++c.names_revision;
        break;
    }
    case Action::clear:
        c.restore_queue.clear(); c.spawn_selection.clear(); c.select_spawned = false; c.promoted_selected_id = 0; CancelPreview(c);
        if (c.history.IsSparse()) {
            c.items.ForEach([&](std::size_t, const LiveItem& item) { c.history.RecordBefore(item.id, item.item); });
        }
        c.items.ForEach([&](std::size_t, const LiveItem& item) {
            if (!item.ism_managed) c.discarded_previews.push_back(item);
        });
        c.engine->DestroyAllIsmPools();
        std::erase_if(c.discarded_previews, [](const LiveItem& item) { return item.ism_managed; });
        c.items.Clear();
        if (!c.locked_ids.empty()) { c.locked_ids.clear(); ++c.locked_revision; }
        if (!c.hidden_ids.empty()) { c.hidden_ids.clear(); ++c.hidden_revision; }
        if (!c.group_names.empty()) { c.group_names.clear(); ++c.names_revision; }
        ++c.scene_revision;
        ClearSelection(c);
        Status(c, c.localizer.Text("status.cleared", "All objects created by this plugin have been removed"));
        break;
    case Action::save:
        if (c.blueprint_preview && c.blueprint_preview->placing) break;
        c.saved.world = c.world_path; c.saved.items.clear(); c.saved.items.reserve(c.items.size()); c.saved.group_names = c.group_names;
        c.items.ForEach([&](std::size_t, const LiveItem& item) { c.saved.items.push_back(item.item); });
        c.persistence.LayoutChanged(c.saved);
        Status(c, c.localizer.Text("status.saved", "Layout queued for saving; use Restore to place it again in this world"));
        break;
    case Action::restore:
        if (!c.items.empty() || c.preview || c.blueprint_preview || !c.restore_queue.empty() || c.saved.world != c.world_path)
            throw std::runtime_error(c.localizer.Text("error.restore", "Clear placed objects and return to the saved world before restoring"));
        if (c.saved.items.size() > SceneLimit(c)) throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
        c.items.Reserve(c.saved.items.size());
        c.restore_queue.assign(c.saved.items.begin(), c.saved.items.end()); c.spawn_selection.clear(); c.select_spawned = false;
        // Group raw items by (asset, collision) so SpawnBatch feeds full same-mesh
        // waves into AddInstances (up to 50x fewer AddInstances & HISM BVH rebuilds).
        std::stable_sort(c.restore_queue.begin(), c.restore_queue.end(), [](const QueuedSpawn& a, const QueuedSpawn& b) {
            if (a.item.asset != b.item.asset) return a.item.asset < b.item.asset;
            return a.item.collision < b.item.collision;
        });
        c.group_names = c.saved.group_names; ++c.names_revision;
        break;
    case Action::stop_restore:
        c.restore_queue.clear();
        if (c.select_spawned) SetSelection(c,std::move(c.spawn_selection));
        c.select_spawned = false;
        {
            const auto prev_names = c.group_names.size();
            PruneGroupNames(c.group_names,c.items);
            if (c.group_names.size() != prev_names) ++c.names_revision;
        }
        Status(c, c.localizer.Text("status.cancelled", "Restore stopped; completed placements have been kept"));
        break;
    case Action::select_screen:
        c.pending_pick = command.cursor; c.pending_rect_end.reset(); c.pending_selection_mode = command.selection_mode;
        c.pending_expand_group = command.expand_group;
        break;
    case Action::select_rect:
        c.pending_pick = command.cursor; c.pending_rect_end = command.cursor_end; c.pending_selection_mode = command.selection_mode;
        c.pending_expand_group = true;
        break;
    case Action::select_all: {
        if (c.preview || c.blueprint_preview) break;
        const auto locked_groups = LockedGroups(c);
        std::vector<std::uint64_t> ids;
        ids.reserve(c.items.size());
        c.items.ForEach([&](std::size_t, const LiveItem& item) {
            if (c.hidden_ids.contains(item.id) || c.locked_ids.contains(item.id) || (item.item.group && locked_groups.contains(item.item.group))) return;
            ids.push_back(item.id);
        });
        SetSelection(c,std::move(ids));
        break;
    }
    case Action::select_same_asset: {
        if (c.preview || c.blueprint_preview) break;
        std::string target_asset;
        const auto source_id = command.id ? command.id : (c.selected_ids.empty() ? std::uint64_t{} : c.selected_ids.front());
        if (source_id) {
            if (const auto* item = c.items.Find(source_id)) target_asset = item->item.asset;
        } else if (AssetPath(command.settings.asset)) {
            target_asset = command.settings.asset;
        }
        if (target_asset.empty()) break;
        const auto locked_groups = LockedGroups(c);
        std::vector<std::uint64_t> ids;
        ids.reserve(c.items.AssetCount(target_asset));
        c.items.ForEach([&](std::size_t, const LiveItem& item) {
            if (item.item.asset != target_asset) return;
            if (c.hidden_ids.contains(item.id) || c.locked_ids.contains(item.id) || (item.item.group && locked_groups.contains(item.item.group))) return;
            ids.push_back(item.id);
        });
        if (!ids.empty()) {
            const auto count_str = std::to_string(ids.size());
            const std::array args{std::string_view(count_str)};
            SetSelection(c, std::move(ids), source_id);
            EditFeedback(c, c.localizer.Format("selection.same_asset_feedback", "Selected all matching objects ({0})", args));
        }
        break;
    }
    case Action::naturalize_ground:
    case Action::naturalize_yaw:
    case Action::naturalize_scale: {
        if (c.preview || c.blueprint_preview || c.selected_ids.empty()) break;
        if (AnyLocked(c, c.selected_ids)) {
            Status(c, c.localizer.Text("status.locked", "Selected objects are locked; unlock them first"));
            break;
        }
        if (c.selection_assembly) {
            auto& assembly = *c.selection_assembly;
            for (std::size_t i = assembly.detached; i < assembly.attached; ++i) {
                if (c.engine->Alive(assembly.members[i].object)) c.engine->Detach(assembly.members[i].object);
            }
            if (c.engine->Alive(assembly.root)) c.engine->Destroy(assembly.root);
            c.selection_assembly.reset();
        }
        std::vector<Address> ignored;
        if (command.action == Action::naturalize_ground) {
            if (HasObjectHandles(c.player)) {
                Handle pawn{}, controller{};
                if (c.player->get_object_handles(c.player->user, &pawn, &controller).code == 0) {
                    if (const auto actor = c.engine->Resolve(pawn)) ignored.push_back(actor);
                }
            }
            GroundTraceIgnore ignore{*c.engine,ignored};
            for (const auto id : c.selected_ids)
                if (const auto* item = c.items.Find(id)) ignore(*item);
            for (const auto& item : c.discarded_previews) ignore(item);
        }
        c.naturalize_rng ^= GetTickCount64() * 0x9e3779b97f4a7c15ull;
        if (!c.naturalize_rng) c.naturalize_rng = 0x9e3779b97f4a7c15ull;
        const auto next_unit = [&]() -> double {
            c.naturalize_rng ^= c.naturalize_rng >> 12;
            c.naturalize_rng ^= c.naturalize_rng << 25;
            c.naturalize_rng ^= c.naturalize_rng >> 27;
            const auto value = c.naturalize_rng * 2685821657736338717ull;
            return static_cast<double>(value >> 11) * (1.0 / 9007199254740992.0);
        };
        std::size_t modified{};
        for (const auto id : c.selected_ids) {
            const auto idx = c.items.FindIndex(id);
            if (!idx || !c.engine->Alive(c.items[*idx])) continue;
            auto& item = MutableSceneItem(c, *idx);
            const Vector anchor = Finite(item.anchor) ? item.anchor : item.item.pose.position;
            if (command.action == Action::naturalize_ground) {
                double top_z = item.corners[0][2], bottom_z = item.corners[0][2];
                for (const auto& pt : item.corners) {
                    top_z = std::max(top_z, pt[2]);
                    bottom_z = std::min(bottom_z, pt[2]);
                }
                const auto hit = c.engine->TraceRay({anchor[0], anchor[1], top_z + 20.0}, {anchor[0], anchor[1], bottom_z - 10000.0}, ignored);
                if (!hit || !Finite(hit->first) || !Finite(hit->second)) continue;
                Pose target = item.item.pose;
                if (command.settings.align_surface) {
                    target = editor::AlignPoseToSurface(item.item.pose, anchor, item.corners, hit->first, hit->second, item.item.pose.rotation[1]);
                } else {
                    target.position[2] += hit->first[2] - bottom_z;
                }
                if (target.Valid() && !SamePose(target, item.item.pose)) {
                    c.engine->Move(item, target);
                    c.items.UpdateSpatial(*idx);
                    ++modified;
                }
            } else if (command.action == Action::naturalize_yaw) {
                const double angle_rad = (next_unit() * 360.0 - 180.0) * std::numbers::pi / 180.0;
                const auto rotated = editor::RotatedAround(item.item.pose, anchor, {0.0, 0.0, 1.0}, angle_rad);
                if (rotated.Valid()) {
                    c.engine->Move(item, rotated);
                    c.items.UpdateSpatial(*idx);
                    ++modified;
                }
            } else if (command.action == Action::naturalize_scale) {
                double bottom_z = item.corners[0][2];
                for (const auto& pt : item.corners) bottom_z = std::min(bottom_z, pt[2]);
                const Vector pivot{anchor[0], anchor[1], bottom_z};
                const double ratio = 0.85 + next_unit() * 0.30;
                Vector target_scale = item.item.pose.scale;
                ScaleUniformly(target_scale, ratio);
                const auto scaled = editor::ScaledAround(item.item.pose, pivot, target_scale);
                if (scaled.Valid()) {
                    c.engine->Move(item, scaled);
                    c.items.UpdateSpatial(*idx);
                    ++modified;
                }
            }
        }
        if (modified > 0) {
            c.ground_cache = {};
            c.editor_frame.store({});
            ++c.edit_revision; ++c.scene_revision;
            const auto count_str = std::to_string(modified);
            const std::array args{std::string_view(count_str)};
            if (command.action == Action::naturalize_ground)
                EditFeedback(c, c.localizer.Format("selection.naturalize_ground_feedback", "Snapped {0} objects to ground", args));
            else if (command.action == Action::naturalize_yaw)
                EditFeedback(c, c.localizer.Format("selection.naturalize_yaw_feedback", "Randomized yaw for {0} objects", args));
            else
                EditFeedback(c, c.localizer.Format("selection.naturalize_scale_feedback", "Randomized scale for {0} objects", args));
        }
        break;
    }
    case Action::copy: {
        auto items = SelectedItems(c);
        if (!items.empty()) {
            auto copied = CaptureBlueprint(items,c.world_path,c.group_names);
            for (auto& item : copied.items) { item.locked = false; item.hidden = false; }
            c.clipboard = std::make_shared<const Blueprint>(std::move(copied));
        }
        break;
    }
    case Action::paste:
        if (c.clipboard) {
            auto paste = command; paste.action = Action::preview_blueprint; paste.blueprint = c.clipboard; paste.combine = false;
            paste.settings.blueprint_relative = true; Execute(c,paste);
        }
        break;
    case Action::group:
        if (c.selected_ids.size() > 1 && !InspectSelection(c.items,c.selected_ids).single_group) {
            const auto id = FreeGroup(c.items);
            if (!id) break;
            for (const auto sel_id : c.selected_ids) {
                if (const auto idx = c.items.FindIndex(sel_id)) {
                    auto subs = c.items[*idx].item.subgroups;
                    if (c.items[*idx].item.group) subs.push_back(c.items[*idx].item.group);
                    SetItemGroups(c, *idx, id, std::move(subs));
                }
            }
            c.group_names.erase(id);
            if (!command.group_name.empty() && command.group_name.size() <= 128) c.group_names[id] = command.group_name;
            ++c.names_revision;
            const auto count = std::to_string(c.selected_ids.size()); const std::array args{std::string_view(count)};
            EditFeedback(c,c.localizer.Format("selection.grouped_feedback","Grouped {0} objects",args));
            ++c.edit_revision; ++c.scene_revision;
        } else if (c.selected_ids.empty() && c.selected_native_ids.size() > 1 &&
                   !NativeSelectionSingleGroup(c.native_edits, c.selected_native_ids)) {
            const auto group_id = c.next_native_group_id++;
            std::size_t count{};
            for (auto& edit : c.native_edits) {
                if (Contains(c.selected_native_ids, edit.id)) {
                    edit.group = group_id;
                    ++count;
                }
            }
            PruneSingleNativeGroups(c);
            if (count > 1) {
                const auto count_str = std::to_string(count);
                const std::array args{std::string_view(count_str)};
                EditFeedback(c, c.localizer.Format("native.grouped_feedback", "Grouped {0} native scene objects", args));
                ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
            }
        }
        break;
    case Action::ungroup:
        if (InspectSelection(c.items,c.selected_ids).groups) {
            for (const auto sel_id : c.selected_ids) {
                if (const auto idx = c.items.FindIndex(sel_id); idx && c.items[*idx].item.group) {
                    auto subs = c.items[*idx].item.subgroups;
                    const auto next_group = subs.empty() ? 0u : subs.back();
                    if (!subs.empty()) subs.pop_back();
                    SetItemGroups(c, *idx, next_group, std::move(subs));
                }
            }
            const auto prev_names = c.group_names.size();
            PruneGroupNames(c.group_names,c.items);
            if (c.group_names.size() != prev_names) ++c.names_revision;
            EditFeedback(c,c.localizer.Text("selection.ungrouped_feedback","Ungrouped the selection"));
            ++c.edit_revision; ++c.scene_revision;
        } else if (c.selected_ids.empty() && NativeSelectionHasAnyGroup(c.native_edits, c.selected_native_ids)) {
            std::size_t count{};
            for (auto& edit : c.native_edits) {
                if (Contains(c.selected_native_ids, edit.id) && edit.group) { edit.group = 0; ++count; }
            }
            PruneSingleNativeGroups(c);
            PruneUnmodifiedNative(c);
            const auto count_str = std::to_string(count);
            const std::array args{std::string_view(count_str)};
            EditFeedback(c, c.localizer.Format("native.ungrouped_feedback", "Ungrouped {0} native scene objects", args));
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
        }
        break;
    case Action::rename_group:
        if (const auto group = command.id ? static_cast<std::uint32_t>(command.id) : InspectSelection(c.items,c.selected_ids).single_group;
            group && command.id <= MaximumGroups && !command.group_name.empty() && command.group_name.size() <= 128 &&
            c.items.IsGroupUsed(group)) {
            c.group_names[group] = command.group_name; ++c.names_revision; ++c.edit_revision; ++c.scene_revision;
            EditFeedback(c,c.localizer.Text("selection.renamed_feedback","Group renamed"));
        }
        break;
    case Action::select_aim: {
        const auto frame = c.editor_frame.load();
        if (frame && Same(frame->world,c.world)) { c.pending_pick = editor::Point{frame->width/2.0f,frame->height/2.0f}; c.pending_rect_end.reset(); c.pending_selection_mode = SelectionMode::replace; c.pending_expand_group = true; }
        break;
    }
    case Action::freeze_preview:
        SetPreviewFollow(c,false);
        break;
    case Action::undo: case Action::redo: break;
    case Action::follow_preview:
        SetPreviewFollow(c,command.settings.follow_player);
        break;
    case Action::drop_asset: {
        if (c.items.size() >= SceneLimit(c)) throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
        const auto [point,normal] = DropSurface(c,command);
        const auto target = DropTargetPose(point, normal, command.settings, command.settings.snap);
        auto cdata = command.custom_data;
        NormalizeCustomData(cdata);
        if (command.keep_preview) {
            Item spec{command.settings.asset, target, false};
            spec.furniture_class = command.furniture_class;
            spec.custom_data = cdata;
            auto item = c.engine->Spawn(spec,c.next_id++,true);
            try {
                PositionOnSurface(*c.engine, item, target, normal);
                CommitMeshPreview(c,item,command.settings.collision);
                PushSceneItem(c, std::move(item)); ++c.edit_revision; ++c.scene_revision;
            } catch (...) { try { c.engine->Destroy(item); } catch (...) {} throw; }
        } else if (c.preview && c.preview->item.asset == command.settings.asset) {
            auto item = std::move(*c.preview); c.preview.reset();
            std::uint64_t id{};
            try {
                if (item.item.custom_data != cdata) c.engine->SetCustomData(item, cdata);
                PositionOnSurface(*c.engine, item, target, normal);
                CommitMeshPreview(c,item,command.settings.collision,item.item.hidden);
                item.id = c.next_id++;
                id = item.id;
                PushSceneItem(c, std::move(item));
            } catch (...) { try { c.engine->Destroy(item); } catch (...) {} throw; }
            ++c.edit_revision; ++c.scene_revision;
            const std::array hits{id}; Select(c,hits,SelectionMode::replace,id);
        } else {
            CancelPreview(c);
            Item spec{command.settings.asset, target, false};
            spec.furniture_class = command.furniture_class;
            spec.custom_data = cdata;
            auto item = c.engine->Spawn(spec,c.next_id++,true);
            try {
                PositionOnSurface(*c.engine, item, target, normal);
                CommitMeshPreview(c,item,command.settings.collision);
                const auto id = item.id; PushSceneItem(c, std::move(item)); ++c.edit_revision; ++c.scene_revision;
                const std::array hits{id}; Select(c,hits,SelectionMode::replace,id);
            } catch (...) { try { c.engine->Destroy(item); } catch (...) {} throw; }
        }
        Status(c,c.localizer.Text("status.dropped","Asset placed on the surface under the cursor"));
        break;
    }
    case Action::teleport_to_camera: {
        if (!command.pose.Valid() || !c.session_world.id) break;
        if (!c.player || !c.player->snapshot) {
            Status(c, c.localizer.Text("error.teleport_unavailable", "Player teleport is unavailable"), true);
            break;
        }
        AnomalyNtePlayerSnapshotV1 ps{sizeof(ps)};
        if (c.player->snapshot(c.player->user, &ps).code != 0 ||
            !(ps.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) || (ps.flags & ANOMALY_NTE_SNAPSHOT_V1_STALE) || !ps.handle.id) {
            Status(c, c.localizer.Text("error.teleport_unavailable", "Player teleport is unavailable"), true);
            break;
        }
        if (!c.player_teleport || !c.player_teleport->teleport) {
            c.player_teleport = anomaly::sdk::Host(c.host).QuerySized<AnomalyNtePlayerTeleportServiceV1>(ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID,
                offsetof(AnomalyNtePlayerTeleportServiceV1, teleport) + sizeof(AnomalyNtePlayerTeleportServiceV1::teleport));
        }
        if (!c.player_teleport || !c.player_teleport->teleport) {
            Status(c, c.localizer.Text("error.teleport_unavailable", "Player teleport is unavailable"), true);
            break;
        }
        AnomalyNtePlayerTeleportRequestV1 req{sizeof(req)};
        req.flags = c.streaming_override_armed ? ANOMALY_NTE_PLAYER_TELEPORT_REQUEST_V1_IMMEDIATE : 0u;
        req.world = c.session_world;
        req.player = ps.handle;
        req.position[0] = command.pose.position[0];
        req.position[1] = command.pose.position[1];
        req.position[2] = command.pose.position[2];
        if (c.player_teleport->teleport(c.player_teleport->user, &req).code == 0) {
            EditFeedback(c, c.localizer.Text("status.teleported_to_camera", "Teleported player to free camera"));
        } else {
            Status(c, c.localizer.Text("error.teleport_failed", "Could not teleport player to free camera"), true);
        }
        break;
    }
    case Action::pick_native: {
        if (c.preview || c.blueprint_preview || !HasObjectHandles(c.player)) break;
        Handle pawn{}, controller{};
        if (c.player->get_object_handles(c.player->user, &pawn, &controller).code != 0) break;
        std::vector<Address> ignored;
        const auto add_ign = [&](Handle h) { if (const auto a = c.engine->Resolve(h)) ignored.push_back(a); };
        add_ign(pawn);
        AppendIgnoredSceneActors(c,ignored);
        auto pick_res = c.engine->PickNativeAtScreen(controller, command.cursor, ignored);
        if (pick_res.candidates.empty()) {
            c.has_last_native_pick = false;
            if (command.selection_mode == SelectionMode::replace && !c.selected_native_ids.empty()) {
                SetNativeSelection(c, {});
            }
            if (pick_res.hit_fastgeo) {
                EditFeedback(c, c.localizer.Text("native.fastgeo_unsupported", "This object is cooked FastGeo static geometry and cannot be edited"));
            }
            break;
        }
        std::size_t chosen_idx = 0;
        if (command.selection_mode == SelectionMode::replace && command.expand_group &&
            c.selected_native_ids.size() == 1 && pick_res.candidates.size() > 1) {
            const auto current = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) {
                return e.id == c.selected_native_ids.front();
            });
            if (current != c.native_edits.end()) {
                const bool same_spot = c.has_last_native_pick &&
                    std::hypot(command.cursor[0] - c.last_native_pick_cursor[0], command.cursor[1] - c.last_native_pick_cursor[1]) <= 12.0;
                for (std::size_t i = 0; i < pick_res.candidates.size(); ++i) {
                    if (SameNativeKey(*current, pick_res.candidates[i])) {
                        if (same_spot || i == 0) chosen_idx = (i + 1) % pick_res.candidates.size();
                        break;
                    }
                }
            }
        }
        c.last_native_pick_cursor = command.cursor;
        c.has_last_native_pick = true;
        auto& picked = pick_res.candidates[chosen_idx];
        std::uint64_t picked_id{};
        const auto existing = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) {
            return SameNativeKey(e, picked);
        });
        if (existing != c.native_edits.end()) {
            picked_id = existing->id;
        } else {
            picked.id = c.next_native_id++;
            picked_id = picked.id;
            c.native_edits.push_back(std::move(picked));
        }
        SelectNative(c, picked_id, command.selection_mode, command.expand_group);
        break;
    }
    case Action::select_native: {
        const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == command.id; });
        if (found != c.native_edits.end() && c.engine->NativeAlive(*found)) {
            SelectNative(c, found->id, command.selection_mode, command.expand_group);
        }
        break;
    }
    case Action::deselect_native:
        if (!c.selected_native_ids.empty()) SetNativeSelection(c, {});
        break;
    case Action::toggle_native_hide: {
        std::vector<std::uint64_t> target_ids;
        if (command.id) target_ids.push_back(command.id);
        else target_ids = c.selected_native_ids;
        std::vector<NativeEdit*> targets;
        for (const auto id : target_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found != c.native_edits.end() && c.engine->NativeAlive(*found)) targets.push_back(&*found);
        }
        if (targets.empty()) break;
        const bool any_visible = std::any_of(targets.begin(), targets.end(), [](const NativeEdit* e) { return !e->hidden; });
        const bool next_hidden = any_visible;
        std::size_t changed{};
        for (auto* edit : targets) {
            if (edit->hidden != next_hidden) {
                c.engine->SetNativeHidden(*edit, next_hidden);
                ++changed;
            }
            if (next_hidden) std::erase(c.selected_native_ids, edit->id);
        }
        if (!changed) break;
        c.native_drag = {};
        PruneUnmodifiedNative(c);
        c.ground_cache = {};
        c.editor_frame.store({});
        ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
        if (changed == 1) {
            EditFeedback(c, next_hidden
                ? c.localizer.Text("native.hidden_feedback", "Native scene object hidden")
                : c.localizer.Text("native.shown_feedback", "Native scene object shown"));
        } else {
            const auto count_str = std::to_string(changed);
            const std::array args{std::string_view(count_str)};
            EditFeedback(c, next_hidden
                ? c.localizer.Format("native.hidden_multi_feedback", "Hidden {0} native scene objects", args)
                : c.localizer.Format("native.shown_multi_feedback", "Shown {0} native scene objects", args));
        }
        break;
    }
    case Action::snap_native_ground: {
        std::vector<std::uint64_t> target_ids;
        if (command.id) target_ids.push_back(command.id);
        else target_ids = c.selected_native_ids;
        std::vector<NativeEdit*> targets;
        for (const auto id : target_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found != c.native_edits.end() && !found->hidden && c.engine->NativeAlive(*found)) targets.push_back(&*found);
        }
        if (targets.empty()) break;
        std::vector<Address> ignored;
        if (HasObjectHandles(c.player)) {
            Handle pawn{}, controller{};
            if (c.player->get_object_handles(c.player->user, &pawn, &controller).code == 0) {
                if (const auto a = c.engine->Resolve(pawn)) ignored.push_back(a);
            }
        }
        for (auto* edit : targets) {
            if (edit->kind == NativeKind::static_mesh && edit->actor.id) {
                if (const auto a = c.engine->Resolve(edit->actor)) ignored.push_back(a);
            }
        }
        bool moved{};
        if (targets.size() == 1) {
            auto* found = targets.front();
            double bottom_z = found->corners[0][2];
            for (const auto& pt : found->corners) bottom_z = std::min(bottom_z, pt[2]);
            const auto hit = c.engine->TraceGroundForNative(*found, ignored);
            if (hit && Finite(hit->first) && Finite(hit->second)) {
                Pose target = found->pose;
                if (command.settings.align_surface) {
                    target = editor::AlignPoseToSurface(found->pose, found->anchor, found->corners, hit->first, hit->second, found->pose.rotation[1]);
                } else {
                    const double dz = hit->first[2] - bottom_z;
                    if (std::abs(dz) > 0.05) target.position[2] += dz;
                }
                if (target.Valid() && !SamePose(target, found->pose)) {
                    c.engine->MoveNative(*found, target);
                    moved = true;
                }
            }
        } else if (NativeSelectionSingleGroup(c.native_edits, target_ids)) {
            NativeEdit* lowest{};
            double lowest_z = 1e30;
            for (auto* edit : targets) {
                double z = edit->corners[0][2];
                for (const auto& pt : edit->corners) z = std::min(z, pt[2]);
                if (!lowest || z < lowest_z) { lowest = edit; lowest_z = z; }
            }
            if (lowest) {
                const auto hit = c.engine->TraceGroundForNative(*lowest, ignored);
                if (hit && Finite(hit->first) && Finite(hit->second)) {
                    const double dz = hit->first[2] - lowest_z;
                    if (std::abs(dz) > 0.05) {
                        for (auto* edit : targets) {
                            Pose target = edit->pose;
                            target.position[2] += dz;
                            if (target.Valid()) {
                                c.engine->MoveNative(*edit, target);
                                moved = true;
                            }
                        }
                    }
                }
            }
        } else {
            for (auto* edit : targets) {
                double bottom_z = edit->corners[0][2];
                for (const auto& pt : edit->corners) bottom_z = std::min(bottom_z, pt[2]);
                const auto hit = c.engine->TraceGroundForNative(*edit, ignored);
                if (!hit || !Finite(hit->first) || !Finite(hit->second)) continue;
                Pose target = edit->pose;
                if (command.settings.align_surface) {
                    target = editor::AlignPoseToSurface(edit->pose, edit->anchor, edit->corners, hit->first, hit->second, edit->pose.rotation[1]);
                } else {
                    const double dz = hit->first[2] - bottom_z;
                    if (std::abs(dz) > 0.05) target.position[2] += dz;
                }
                if (target.Valid() && !SamePose(target, edit->pose)) {
                    c.engine->MoveNative(*edit, target);
                    moved = true;
                }
            }
        }
        if (moved) {
            c.ground_cache = {};
            c.editor_frame.store({});
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
        }
        break;
    }
    case Action::restore_native:
    case Action::restore_all_native: {
        const bool all = command.action == Action::restore_all_native;
        const auto ids = command.id ? std::span(&command.id, 1) : std::span<const std::uint64_t>(c.selected_native_ids);
        const auto [restored, skipped] = RestoreNativeTargets(c, ids, all);
        const auto count = std::to_string(restored);
        if (skipped) {
            const auto missed = std::to_string(skipped);
            const std::array args{std::string_view(count), std::string_view(missed)};
            EditFeedback(c, c.localizer.Format("native.restore_skipped", "Restored {0} objects · Skipped {1} unavailable", args));
        } else if (restored == 1) {
            EditFeedback(c, c.localizer.Text("native.restored_feedback", "Native scene object restored"));
        } else if (restored || all) {
            const std::array args{std::string_view(count)};
            EditFeedback(c, c.localizer.Format("native.restored_multi_feedback", "Restored {0} native scene objects", args));
        }
        break;
    }
    case Action::move_native: {
        if (c.selected_native_ids.empty() || !command.pose.Valid()) break;
        if (c.selected_native_ids.size() == 1) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == c.selected_native_ids.front(); });
            if (found == c.native_edits.end() || found->hidden || !c.engine->NativeAlive(*found)) break;
            if (!SamePose(found->pose, command.pose)) {
                c.engine->MoveNative(*found, command.pose, true);
                c.ground_cache = {};
                c.editor_frame.store({});
                ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
            }
        } else {
            const Pose root_start = NativeSelectionPose(c);
            Pose root_target = command.pose;
            double min_ratio = 0.0, max_ratio = 1e9;
            std::vector<NativeEdit*> targets;
            for (const auto id : c.selected_native_ids) {
                const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                if (found != c.native_edits.end() && !found->hidden && c.engine->NativeAlive(*found)) {
                    targets.push_back(&*found);
                    for (std::size_t a = 0; a < 3; ++a) {
                        min_ratio = std::max(min_ratio, 0.01 / found->pose.scale[a]);
                        max_ratio = std::min(max_ratio, 1000.0 / found->pose.scale[a]);
                    }
                }
            }
            if (targets.empty()) break;
            if (min_ratio <= max_ratio) {
                const double avg = (root_target.scale[0] + root_target.scale[1] + root_target.scale[2]) / 3.0;
                root_target.scale.fill(std::clamp(avg, min_ratio, max_ratio));
            }
            for (auto* edit : targets) {
                const Pose next = Engine::NativePoseUnderDelta(edit->pose, root_start, root_target);
                if (next.Valid()) c.engine->MoveNative(*edit, next, true);
            }
            c.ground_cache = {};
            c.editor_frame.store({});
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
        }
        break;
    }
    case Action::set_native_custom_data: {
        if (c.selected_native_ids.empty() || c.preview || c.blueprint_preview) break;
        if (command.custom_data_index >= static_cast<int>(MaxCustomDataFloats) || !std::isfinite(command.custom_data_value)) break;
        std::size_t updated{}, unsupported{};
        for (const auto id : c.selected_native_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found == c.native_edits.end() || !c.engine->NativeAlive(*found)) continue;
            auto next = found->custom_data;
            if (command.custom_data_index < 0) {
                next = found->original_custom_data;
            } else {
                const auto idx = static_cast<std::size_t>(command.custom_data_index);
                if (idx >= WritableColorSlots(*found)) { ++unsupported; continue; }
                SetColorSlot(next,idx,command.reset_color_slot ? ColorSlot(found->original_custom_data,idx) : command.custom_data_value);
            }
            if (found->custom_data == next) continue;
            if (c.engine->SetNativeCustomData(*found, next)) ++updated;
            else ++unsupported;
        }
        if (updated > 0) {
            ++c.edit_revision; ++c.scene_revision; ++c.native_revision;
            const auto count_str = std::to_string(updated);
            const std::array args{std::string_view(count_str)};
            EditFeedback(c, command.custom_data_index < 0 || command.reset_color_slot
                ? c.localizer.Format("status.variant_reset", "Reset style variant on {0} object(s)", args)
                : c.localizer.Format("status.variant_applied", "Updated style variant on {0} object(s)", args));
        } else if (unsupported > 0) {
            EditFeedback(c, c.localizer.Text("native.variant_unsupported", "This native object has no writable style variant slots; clone as placed object to customize"));
        }
        break;
    }
    case Action::clone_native_to_placed: {
        std::vector<std::uint64_t> target_ids;
        if (command.id) target_ids.push_back(command.id);
        else target_ids = c.selected_native_ids;
        std::vector<const NativeEdit*> targets;
        for (const auto id : target_ids) {
            const auto found = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found != c.native_edits.end() && AssetPath(found->asset) && c.engine->NativeAlive(*found)) targets.push_back(&*found);
        }
        if (targets.empty()) break;
        if (targets.size() > Limits::SpawnBatch || c.items.size() + targets.size() > SceneLimit(c))
            throw std::runtime_error(c.localizer.Text("error.limit", "The scene object limit has been reached"));
        for (auto& spec : NativeCloneItems(c, targets)) {
            c.restore_queue.emplace_back(std::move(spec), SpawnMode::raw);
        }
        c.spawn_selection.clear();
        c.select_spawned = true;
        if (targets.size() == 1) {
            EditFeedback(c, c.localizer.Text("native.cloned_feedback", "Cloned native object as a placed object"));
        } else {
            const auto cnt = std::to_string(targets.size());
            const std::array args{std::string_view(cnt)};
            EditFeedback(c, c.localizer.Format("native.cloned_multi_feedback", "Cloned {0} native objects as placed objects", args));
        }
        break;
    }
    }
}
void Execute(Context& c,const Command& command) {
    if(c.camera_build.active) throw std::runtime_error(c.localizer.Text("camera.capture_busy","Finish construction capture before editing the scene"));
    if (!Same(command.world,c.world)) throw std::runtime_error(c.localizer.Text("error.changed","The world changed; submit the action again"));
    if (c.history_replay) return;
    if (command.action == Action::undo || command.action == Action::redo) { BeginHistoryReplay(c,command.action == Action::redo); return; }
    const auto pending = c.history.Current();
    if (pending && (pending->kind == EditKind::variant || pending->kind == EditKind::lighting) && pending->gesture != command.color_gesture)
        FinishEdit(c);
    if (!command.color_targets.empty() && command.color_targets !=
        (command.action == Action::set_native_custom_data ? c.selected_native_ids : c.selected_ids)) return;
    if (c.history.Current() && c.history.Current()->kind == EditKind::transform) FinishEdit(c);
    if (command.action == Action::clear && HistoryBatch(c)) {
        c.restore_queue.clear(); c.select_spawned = false; c.spawn_selection.clear(); CancelPreview(c); FinishEdit(c);
    }
    std::optional<EditKind> kind;
    switch (command.action) {
    case Action::place: case Action::drop_asset: case Action::clone_native_to_placed: kind = EditKind::place; break;
    case Action::move: case Action::snap_selection:
    case Action::naturalize_ground: case Action::naturalize_yaw: case Action::naturalize_scale:
    case Action::snap_native_ground: case Action::move_native:
        kind = EditKind::transform; break;
    case Action::duplicate: kind = EditKind::duplicate; break;
    case Action::remove: kind = EditKind::remove; break;
    case Action::clear: kind = EditKind::clear; break;
    case Action::restore: case Action::restore_native: case Action::restore_all_native: kind = EditKind::restore; break;
    case Action::group: kind = EditKind::group; break;
    case Action::ungroup: kind = EditKind::ungroup; break;
    case Action::rename_group: kind = EditKind::rename; break;
    case Action::toggle_lock: kind = EditKind::lock; break;
    case Action::replace_asset: kind = EditKind::replace; break;
    case Action::set_collision: kind = EditKind::collision; break;
    case Action::set_light: case Action::set_source_light_enabled: kind = EditKind::lighting; break;
    case Action::set_custom_data: case Action::set_native_custom_data: kind = EditKind::variant; break;
    case Action::toggle_hide: case Action::unhide_all: case Action::toggle_native_hide: kind = EditKind::hide; break;
    default: break;
    }
    if (HistoryBatch(c) && (kind || command.action == Action::preview || command.action == Action::preview_blueprint || command.action == Action::paste)) return;
    if (kind && (!command.color_gesture || !c.history.Current())) BeginEdit(c,*kind,command.color_gesture);
    try { ExecuteAction(c,command); }
    catch (const GroupLimit&) { FinishEdit(c); throw std::runtime_error(c.localizer.Text("error.groups","The group limit has been reached")); }
    catch (...) { FinishEdit(c); throw; }
    if (!HistoryBatch(c) && !command.color_gesture) FinishEdit(c);
}
#include "mcp_tools.hpp"
#include "terrain_editor.hpp"
#include "inspection.hpp"
#include "camera_bridge.hpp"
bool AdvanceBlueprint(Context& c) {
    if (!c.blueprint_preview) return false;
    auto& group = *c.blueprint_preview;
    try {
        if (group.placing) {
            auto& item = group.items[group.committed];
            if (c.items.size() >= SceneLimit(c)) throw std::runtime_error(c.localizer.Text("error.limit","The scene object limit has been reached"));
            if (!item.item.furniture_class.empty()) {
                if (!EnsureItemAssets(c,item.item)) return false;
                PromoteFurniture(c,item,group.blueprint->items[group.committed].collision,
                    group.blueprint->items[group.committed].hidden,FurniturePolicy::strict,group.keep_root ? &group.root : nullptr);
            } else if (item.ism_managed) {
                const bool want_col = group.blueprint->items[group.committed].collision;
                const bool want_hidden = group.blueprint->items[group.committed].hidden;
                if (want_hidden) {
                    item.item.collision = want_col;
                    c.engine->SetHidden(item, true);
                } else {
                    c.engine->SetCollision(item, want_col);
                }
            } else {
                if (!group.keep_root) c.engine->Detach(item);
                c.engine->SetCollision(item,group.blueprint->items[group.committed].collision);
            }
            item.id = c.next_id++; item.item.group = group.placement_groups[group.committed]; item.item.subgroups = group.placement_subgroups[group.committed];
            item.item.locked = group.blueprint->items[group.committed].locked;
            const auto placed_id = item.id;
            if (item.item.locked && c.locked_ids.insert(placed_id).second) ++c.locked_revision;
            if (group.blueprint->items[group.committed].hidden) {
                if (item.item.furniture_class.empty() && !item.ism_managed) c.engine->SetHidden(item, true);
                if (c.hidden_ids.insert(placed_id).second) ++c.hidden_revision;
            }
            if (!item.ism_managed && item.item.furniture_class.empty()) c.engine->DemoteToIsm(item);
            group.placed_ids.push_back(placed_id);
            PushSceneItem(c, std::move(item)); ++group.committed; ++c.edit_revision; ++c.scene_revision;
            if (group.committed == group.items.size()) {
                if (group.keep_root && group.placed_ids.size() > 1) AdoptSelection(c,std::move(group.root),std::move(group.placed_ids));
                else {
                    if (group.keep_root) c.engine->Detach(c.items.back());
                    c.engine->Destroy(group.root); SetSelection(c,std::move(group.placed_ids));
                }
                if (!group.placement_names.empty()) {
                    c.group_names.insert(group.placement_names.begin(),group.placement_names.end());
                    ++c.names_revision;
                }
                c.blueprint_preview.reset();
                FinishEdit(c);
            }
        } else if (group.items.size() < group.blueprint->items.size()) {
            const auto& local = group.blueprint->items[group.items.size()];
            // Spawn(...,true) uses a plain mesh for furniture; its class and
            // light rig are needed only when promotion creates the real actor.
            if (!EnsureMeshAssets(c,local,true)) return false;
            auto item = local; item.pose = group.ItemPose(group.items.size());
            const bool prefer_ism = group.blueprint->items.size() > 64;
            auto live = c.engine->Spawn(item,0,true,true,prefer_ism);
            try { c.engine->Attach(live,group.root); group.Include(live); group.items.push_back(std::move(live)); }
            catch (...) { c.engine->Destroy(live); throw; }
        } else return false;
        return true;
    } catch (const std::exception& error) { c.blueprint_error = error.what(); CancelPreview(c); return false; }
}
void TickBlueprint(Context& c) {
    const auto settings = c.editor_settings.load();
    const auto speed = settings ? settings->blueprint_load_speed : c.preview_settings.blueprint_load_speed;
    const auto deadline = std::chrono::steady_clock::now()+std::chrono::duration<double,std::milli>(5*speed);
    const auto maximum = static_cast<unsigned>(std::ceil(512*speed));
    unsigned count = 0;
    // Fast batched HISM preview spawning: submit up to 256 ready items per AddInstances wave.
    while (count < maximum && c.blueprint_preview && !c.blueprint_preview->placing &&
           c.blueprint_preview->blueprint->items.size() > 64 &&
           c.blueprint_preview->items.size() < c.blueprint_preview->blueprint->items.size()) {
        auto& group = *c.blueprint_preview;
        const std::size_t rem = std::min<std::size_t>({maximum - count, 256, group.blueprint->items.size() - group.items.size()});
        std::vector<Engine::BatchSpawnSpec> batch;
        batch.reserve(rem);
        try {
            for (std::size_t k = 0; k < rem; ++k) {
                const auto& local = group.blueprint->items[group.items.size() + k];
                if (!c.engine->CanUseIsm(local, false)) break;
                if (!EnsureMeshAssets(c, local, true)) break;
                auto item = local;
                item.pose = group.ItemPose(group.items.size() + k);
                batch.push_back({std::move(item), 0, true});
            }
            if (batch.size() < 2) break;
            auto spawned = c.engine->SpawnBatch(batch);
            Engine::SpawnRollback rollback{*c.engine, spawned};
            for (auto& live : spawned) {
                c.engine->Attach(live, group.root);
                group.Include(live);
                group.items.push_back(std::move(live));
                rollback.TakeOne();
            }
            count += static_cast<unsigned>(spawned.size());
        } catch (const std::exception& error) {
            c.blueprint_error = error.what();
            CancelPreview(c);
            return;
        }
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
    // Fast batched HISM blueprint commit: detach preview slots + AddInstances in waves of 512.
    while (count < maximum && c.blueprint_preview && c.blueprint_preview->placing &&
           c.blueprint_preview->committed < c.blueprint_preview->items.size()) {
        auto& group = *c.blueprint_preview;
        const auto limit = SceneLimit(c);
        const std::size_t room = c.items.size() < limit ? (limit - c.items.size()) : 0;
        const std::size_t rem = std::min<std::size_t>({maximum - count, 512, group.items.size() - group.committed, room});
        std::vector<LiveItem*> batch_items;
        std::vector<std::uint8_t> want_cols, want_hiddens;
        batch_items.reserve(rem); want_cols.reserve(rem); want_hiddens.reserve(rem);
        for (std::size_t k = 0; k < rem; ++k) {
            auto& item = group.items[group.committed + k];
            if (!item.ism_managed || !item.item.furniture_class.empty()) break;
            batch_items.push_back(&item);
            want_cols.push_back(group.blueprint->items[group.committed + k].collision ? 1u : 0u);
            want_hiddens.push_back(group.blueprint->items[group.committed + k].hidden ? 1u : 0u);
        }
        if (batch_items.size() < 2) break;
        try {
            c.engine->BatchCommitBlueprintIsm(batch_items, want_cols, want_hiddens);
            bool locked_changed{}, hidden_changed{};
            for (std::size_t k = 0; k < batch_items.size(); ++k) {
                const std::size_t gi = group.committed;
                auto& item = group.items[gi];
                item.id = c.next_id++;
                item.item.group = group.placement_groups[gi];
                item.item.subgroups = group.placement_subgroups[gi];
                item.item.locked = group.blueprint->items[gi].locked;
                const auto placed_id = item.id;
                if (item.item.locked) locked_changed |= c.locked_ids.insert(placed_id).second;
                if (want_hiddens[k]) hidden_changed |= c.hidden_ids.insert(placed_id).second;
                group.placed_ids.push_back(placed_id);
                PushSceneItem(c, std::move(item));
                ++group.committed;
            }
            if (locked_changed) ++c.locked_revision;
            if (hidden_changed) ++c.hidden_revision;
            ++c.edit_revision; ++c.scene_revision;
            count += static_cast<unsigned>(batch_items.size());
            if (group.committed == group.items.size()) {
                if (group.keep_root && group.placed_ids.size() > 1) AdoptSelection(c,std::move(group.root),std::move(group.placed_ids));
                else {
                    if (group.keep_root) c.engine->Detach(c.items.back());
                    c.engine->Destroy(group.root); SetSelection(c,std::move(group.placed_ids));
                }
                if (!group.placement_names.empty()) {
                    c.group_names.insert(group.placement_names.begin(),group.placement_names.end());
                    ++c.names_revision;
                }
                c.blueprint_preview.reset();
                FinishEdit(c);
            }
        } catch (const std::exception& error) {
            c.blueprint_error = error.what();
            CancelPreview(c);
            return;
        }
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
    for (; count < maximum && AdvanceBlueprint(c); ++count)
        if (std::chrono::steady_clock::now() >= deadline) break;
}
void ShowEditorToolbar(Context& c) {
    if (c.toolbar_handle.id) static_cast<void>(c.window->set_open(c.window->user,c.toolbar_handle,1));
}
void Request(Context& c, Command command) {
    if (command.action != Action::drop_asset) command.settings.snap = command.settings.snap && c.snap_input.load();
    if (command.action == Action::preview || command.action == Action::preview_blueprint || command.action == Action::paste || command.action == Action::select_item || command.action == Action::select_all) ShowEditorToolbar(c);
    std::scoped_lock lock(c.requests_mutex);
    if (command.color_gesture && !c.requests.empty() && c.requests.back().color_gesture == command.color_gesture)
        c.requests.back() = std::move(command);
    else c.requests.push_back(std::move(command));
}
void ANOMALY_CALL DrawAhud(void* raw, const AnomalyUe5AhudFrameV1* frame) noexcept;
void ANOMALY_CALL ReservedEditorKey(void*,Handle,const AnomalyInputSnapshotV1*) noexcept {}
void UpdateReservedEditorKey(Context& c) {
    if (!c.input || !c.input->register_hotkey || !c.input->release_hotkey || !c.window || !c.window->state) { c.editor_interactive = false; return; }
    bool open{};
    for (const auto handle : {c.window_handle,c.toolbar_handle}) if (handle.id) {
        AnomalyWindowStateV1 state{sizeof(state)};
        if (c.window->state(c.window->user,handle,&state).code == 0 && state.open) open = true;
    }
    open = open && (c.render.input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_MOUSE) != 0;
    c.editor_interactive = open;
    const std::uint8_t mode = !open ? 0u
        : (c.render.free_cam_active && c.view.load()->free_cam_active ? 3u
            : ((c.render.brush_mode || c.render.dragging_live) ? 2u : 1u));
    if (mode == c.render.reserve_keys_mode) return;
    c.render.reserve_keys_mode = mode;
    for (auto& handle : c.render.reserved_keys) if (handle.id) { c.input->release_hotkey(c.input->user,handle); handle = {}; }
    c.render.reserved_keys.clear();
    if (!mode) return;
    bool warned{};
    const auto try_register = [&](std::uint32_t vk, std::uint32_t modifiers, std::uint32_t flags) -> std::int32_t {
        const auto id = "creative-mode-reserve-" + std::to_string(vk) + "-" + std::to_string(modifiers) + "-" + std::to_string(flags);
        AnomalyHotkeySpecV1 spec{sizeof(spec)};
        spec.id = StringView(id);
        spec.virtual_key = vk;
        spec.modifiers = modifiers;
        spec.flags = flags;
        Handle handle{};
        const auto st = c.input->register_hotkey(c.input->user,&spec,ReservedEditorKey,nullptr,&handle);
        if (st.code == 0 && handle.id) {
            c.render.reserved_keys.push_back(handle);
        } else if (st.code != ANOMALY_STATUS_V1_CONFLICT && !warned && c.core && c.core->log) {
            warned = true;
            c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,StringView(c.localizer.Text("error.key_reservation","The host could not reserve editor shortcut keys")));
        }
        return st.code;
    };
    const auto reserve_all = [&](std::uint32_t vk, std::uint32_t base_modifiers = 0) {
        constexpr std::uint32_t kAny = ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS | ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED | ANOMALY_HOTKEY_V1_CONSUME_GAME_INPUT;
        constexpr std::uint32_t kExact = ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED | ANOMALY_HOTKEY_V1_CONSUME_GAME_INPUT;
        if (try_register(vk, base_modifiers, kAny) != ANOMALY_STATUS_V1_CONFLICT) return;
        constexpr std::uint32_t kCtrl = ANOMALY_INPUT_MODIFIER_V1_CONTROL;
        constexpr std::uint32_t kShift = ANOMALY_INPUT_MODIFIER_V1_SHIFT;
        constexpr std::uint32_t kAlt = ANOMALY_INPUT_MODIFIER_V1_ALT;
        constexpr std::array<std::uint32_t, 8> masks{0, kCtrl, kShift, kAlt, kCtrl | kShift, kCtrl | kAlt, kShift | kAlt, kCtrl | kShift | kAlt};
        for (const auto mask : masks) {
            if ((mask & base_modifiers) == base_modifiers) static_cast<void>(try_register(vk, mask, kExact));
        }
    };
    if (mode == 3u) {
        for (std::uint32_t vk = 'A'; vk <= 'Z'; ++vk) reserve_all(vk, 0);
        for (std::uint32_t vk = '0'; vk <= '9'; ++vk) reserve_all(vk, 0);
        constexpr std::array<std::uint32_t, 17> control_keys{
            VK_SPACE,VK_RETURN,VK_ESCAPE,VK_BACK,VK_DELETE,VK_OEM_4,VK_OEM_6,VK_TAB,
            VK_CONTROL,VK_LCONTROL,VK_RCONTROL,VK_SHIFT,VK_LSHIFT,VK_RSHIFT,VK_MENU,VK_LMENU,VK_RMENU
        };
        for (const auto vk : control_keys) reserve_all(vk, 0);
    } else {
        constexpr std::array<std::uint32_t, 11> base_keys{
            'Z',VK_CONTROL,VK_LCONTROL,VK_RCONTROL,VK_SHIFT,VK_LSHIFT,VK_RSHIFT,VK_BACK,VK_DELETE,VK_OEM_4,VK_OEM_6
        };
        for (const auto vk : base_keys) reserve_all(vk, 0);
        for (std::uint32_t vk = 'A'; vk <= 'Z'; ++vk) {
            if (vk != 'Z') reserve_all(vk, ANOMALY_INPUT_MODIFIER_V1_CONTROL);
        }
        for (std::uint32_t vk = '0'; vk <= '9'; ++vk) reserve_all(vk, ANOMALY_INPUT_MODIFIER_V1_CONTROL);
        reserve_all('H', ANOMALY_INPUT_MODIFIER_V1_ALT);
        if (mode == 2u) {
            reserve_all('Q', 0); reserve_all('E', 0); reserve_all('R', 0);
        }
    }
}
void ClearFreeCameraStreaming(Context& c) noexcept {
    if (!c.streaming_override_armed) return;
    if (c.streaming_source && c.streaming_source->clear_override) {
        static_cast<void>(c.streaming_source->clear_override(c.streaming_source->user));
    }
    c.streaming_override_armed = false;
}
void RetireFreeCamera(Context& c) noexcept {
    ClearFreeCameraStreaming(c);
    if (!c.free_cam_actor.actor.id) return;
    try {
        if (Same(c.engine->GetViewTarget(c.free_cam_controller), c.free_cam_actor.actor)) {
            const auto target = c.engine->Resolve(c.saved_view_target) ? c.saved_view_target : c.free_cam_pawn;
            if (target.id) c.engine->SetViewTarget(c.free_cam_controller, target);
        }
    } catch (...) {}
    try { c.engine->Destroy(c.free_cam_actor); } catch (...) {}
    c.free_cam_actor = {};
    c.saved_view_target = {};
    c.free_cam_controller = {};
    c.free_cam_pawn = {};
    c.free_cam_active = false;
}
void StopFreeCamera(Context& c) noexcept {
    RetireFreeCamera(c);
    c.camera_control.Release();
}
void SyncFreeCamera(Context& c, Handle controller, Handle pawn) {
    const auto intent = c.free_cam_intent.load();
    const bool want = !c.external_camera && intent && intent->active && Same(intent->world, c.world) && c.editor_interactive.load() && intent->pose.Valid();
    if (want) {
        if (c.free_cam_failed) return;
        if (!c.camera_control.Request(kCameraPriority)) {
            // Keep our intent pending while a higher-priority camera has the view.
            RetireFreeCamera(c);
            return;
        }
        try {
            if (c.free_cam_active && !Same(c.free_cam_controller, controller)) RetireFreeCamera(c);
            if (!c.free_cam_actor.actor.id || !c.engine->Alive(c.free_cam_actor)) {
                if (!c.engine->EnsureFreeCamera())
                    throw std::runtime_error(c.localizer.Text("error.free_cam", "Free camera could not be initialized in the current world"));
                const auto current_target = c.engine->GetViewTarget(controller);
                const float fov = c.camera_valid ? c.camera.horizontal_fov_degrees : 0.0f;
                c.free_cam_actor = c.engine->SpawnFreeCamera(intent->pose, fov);
                c.free_cam_controller = controller;
                c.saved_view_target = current_target.id ? current_target : pawn;
                if (!c.engine->SetViewTarget(controller, c.free_cam_actor.actor))
                    throw std::runtime_error(c.localizer.Text("error.free_cam", "Free camera could not be initialized in the current world"));
                c.free_cam_active = true;
            } else {
                if (!SamePose(c.free_cam_actor.item.pose, intent->pose)) c.engine->Move(c.free_cam_actor, intent->pose, false);
                const auto current_target = c.engine->GetViewTarget(controller);
                if (!Same(current_target, c.free_cam_actor.actor) && !c.engine->SetViewTarget(controller, c.free_cam_actor.actor))
                    throw std::runtime_error(c.localizer.Text("error.free_cam", "Free camera could not be initialized in the current world"));
            }
            c.free_cam_pawn = pawn;
            if (intent->stream) {
                if (!c.streaming_source || !c.streaming_source->set_override || !c.streaming_source->clear_override) {
                    c.streaming_source = anomaly::sdk::Host(c.host).QuerySized<AnomalyUe5StreamingSourceServiceV1>(ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID);
                }
                const auto now = GetTickCount64();
                if (c.streaming_source && c.streaming_source->set_override &&
                    (!c.streaming_override_armed || !SamePose(c.streaming_pose, intent->pose) || now >= c.streaming_refresh_at)) {
                    AnomalyUe5StreamingSourceOverrideV1 req{sizeof(req)};
                    req.flags = ANOMALY_UE5_STREAMING_SOURCE_OVERRIDE_V1_ROTATION;
                    req.position[0] = intent->pose.position[0];
                    req.position[1] = intent->pose.position[1];
                    req.position[2] = intent->pose.position[2];
                    req.rotation[0] = intent->pose.rotation[0];
                    req.rotation[1] = intent->pose.rotation[1];
                    req.rotation[2] = intent->pose.rotation[2];
                    // Bound the override even if Game cleanup cannot run.
                    req.duration_milliseconds = 1500;
                    c.streaming_override_armed = c.streaming_source->set_override(c.streaming_source->user, &req).code == 0;
                    if (c.streaming_override_armed) {
                        c.streaming_pose = intent->pose;
                        c.streaming_refresh_at = now + 500;
                    }
                }
            } else {
                ClearFreeCameraStreaming(c);
            }
        } catch (const std::exception& error) {
            StopFreeCamera(c);
            c.free_cam_failed = true;
            Status(c, error.what(), true);
        } catch (...) {
            StopFreeCamera(c);
            c.free_cam_failed = true;
            Status(c, c.localizer.Text("error.free_cam", "Free camera could not be initialized in the current world"), true);
        }
        return;
    }
    c.free_cam_failed = false;
    StopFreeCamera(c);
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** output) noexcept {
    if (!output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(); c->host = host; c->localizer = anomaly::sdk::Localizer(host);
        if (!c->camera_control.Initialize(host)) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->names = std::make_unique<CatalogNames>(c->localizer);
        const anomaly::sdk::Host services(host);
        c->core = services.QuerySized<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID);
        c->framework = services.QuerySized<AnomalyUe5FrameworkServiceV1>(ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID);
        c->session = services.QuerySized<AnomalyNteSessionServiceV1>(ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        c->input = services.QuerySized<AnomalyInputServiceV1>(ANOMALY_INPUT_SERVICE_V1_ID);
        c->player = services.QuerySized<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
            offsetof(AnomalyNtePlayerServiceV1, camera_snapshot) + sizeof(AnomalyNtePlayerServiceV1::camera_snapshot));
        c->streaming_source = services.QuerySized<AnomalyUe5StreamingSourceServiceV1>(ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID);
        c->game_lifecycle = services.QuerySized<AnomalyGameLifecycleServiceV1>(ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->player_teleport = services.QuerySized<AnomalyNtePlayerTeleportServiceV1>(ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID,
            offsetof(AnomalyNtePlayerTeleportServiceV1, teleport) + sizeof(AnomalyNtePlayerTeleportServiceV1::teleport));
        const auto* objects = services.QuerySized<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        const auto* names = services.QuerySized<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        c->render.textures.SetService(services.QuerySized<AnomalyTextureServiceV1>(ANOMALY_TEXTURE_SERVICE_V1_ID),
            services.QuerySized<AnomalyGpuTextureServiceV1>(ANOMALY_GPU_TEXTURE_SERVICE_V1_ID,
                offsetof(AnomalyGpuTextureServiceV1,request_shared_d3d12)+sizeof(AnomalyGpuTextureServiceV1::request_shared_d3d12)),c->core);
        try {
            if (!c->core || !c->core->read_memory || !c->framework || !c->framework->is_game_thread ||
                !c->session || !c->session->snapshot || !objects || !objects->generation || !objects->count ||
                !objects->find_exact || !names || !names->resolve_utf8)
                throw std::runtime_error(c->localizer.Text("error.services", "The required engine services are unavailable"));
            c->engine = std::make_unique<Engine>(*c->core, *objects, *names, *c->framework, c->localizer, *c->names);
            c->engine->Initialize(host);
            Status(*c, c->localizer.Text("status.waiting", "Waiting for the current world"));
        } catch (const std::exception& error) { c->engine.reset(); Status(*c, error.what(), true); }
        Publish(*c); *output = c.release(); return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, StringView("CreativeMode initialization failed")}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!c.game_lifecycle || !c.game_lifecycle->register_stop_cleanup || !c.game_lifecycle->unregister_stop_cleanup)
            return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, StringView("CreativeMode requires the game lifecycle service")};
        if (!c.game_stop_cleanup.id) {
            const auto status = c.game_lifecycle->register_stop_cleanup(c.game_lifecycle->user,
                RestoreTrackedNativeOnStop, &c, &c.game_stop_cleanup);
            if (status.code != ANOMALY_STATUS_V1_OK) return status;
        }
        if (c.engine && !c.ahud_subscription.id) {
            c.ahud = anomaly::sdk::Host(c.host).QuerySized<AnomalyUe5AhudServiceV1>(ANOMALY_UE5_AHUD_SERVICE_V1_ID);
            if (!c.ahud || !c.ahud->subscribe || !c.ahud->unsubscribe)
                return {ANOMALY_STATUS_V1_UNAVAILABLE,0,StringView("World editor requires the native AHUD projection")};
            const auto status = c.ahud->subscribe(c.ahud->user,DrawAhud,&c,&c.ahud_subscription);
            if (status.code != 0) return status;
        }
        // A rejected start is immediately unloaded by the Host. Do not leave
        // Worker callbacks or registered windows behind while AHUD is pending.
        c.persistence.Initialize(c.host);
        c.blueprint_files.Initialize(c.host,c.localizer);
        const auto document = c.persistence.Snapshot(); c.saved = document.saved; c.render.settings = document.settings;
        c.editor_settings.store(std::make_shared<const Settings>(document.settings));
        std::copy(document.settings.filter.begin(), document.settings.filter.end(), c.render.filter);
        std::copy(document.settings.scene_filter.begin(),document.settings.scene_filter.end(),c.render.scene_filter);
        std::copy(document.settings.nearby_query.begin(),document.settings.nearby_query.end(),c.render.nearby_query);
        std::copy(document.settings.asset.begin(), document.settings.asset.end(), c.render.asset);
        std::copy(document.settings.blueprint_file.begin(),document.settings.blueprint_file.end(),c.render.blueprint_file);
        ExpandFolderAncestors(c.render.expanded_folders, document.settings.folder);
        c.window = anomaly::sdk::Host(c.host).QuerySized<AnomalyWindowServiceV1>(ANOMALY_WINDOW_SERVICE_V1_ID);
        if (c.window && c.window->register_window && c.window->set_open && c.window->begin && c.window->end && c.window->state) {
            AnomalyWindowSpecV1 spec{sizeof(spec)};
            const auto title = c.localizer.Text("window.title", "CreativeMode");
            spec.id = StringView("creative-mode"); spec.title = StringView(title);
            spec.initial_width = 1180; spec.initial_height = 780; spec.minimum_width = 700; spec.minimum_height = 450;
            spec.default_open = 1;
            static_cast<void>(c.window->register_window(c.window->user, &spec, &c.window_handle));
            const auto tools_title = c.localizer.Text("editor.title","CreativeMode · Object controls");
            spec.id = StringView("creative-mode-tools"); spec.title = StringView(tools_title);
            spec.initial_width = 760; spec.initial_height = 250; spec.minimum_width = 520; spec.minimum_height = 230;
            spec.default_open = 0;
            static_cast<void>(c.window->register_window(c.window->user,&spec,&c.toolbar_handle));
        }
        Publish(c); c.active = true;
        inspection::Register(c);
        camera_bridge::Register(c);
        c.assets.Initialize(c.host,*c.names,c.localizer);
        try { c.mcp = std::make_unique<CreativeMcp>(c); static_cast<void>(c.mcp->Start(c.host)); } catch (...) {}
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED,0,StringView("CreativeMode startup failed")}; }
}
void ResetWorldRequests(Context& c) {
    c.nearby_job.reset();
    c.applied_plan.reset();
    c.nearby.reset();
    c.nearby_message.clear();
    c.waiting_command.reset();
    std::scoped_lock lock(c.requests_mutex);
    c.requests.clear();
    c.terrain_input.clear();
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, std::uint32_t) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    auto& c = *static_cast<Context*>(raw); c.active = false;
    if (c.mcp) c.mcp->Stop();
    if (c.inspector_endpoint.id && c.inspector_ipc && c.inspector_ipc->unregister_endpoint) {
        c.inspector_ipc->unregister_endpoint(c.inspector_ipc->user, c.inspector_endpoint);
        c.inspector_endpoint = {};
    }
    inspection::Stop(c);
    if (c.input && c.input->release_hotkey) for (auto& handle : c.render.reserved_keys) if (handle.id) { c.input->release_hotkey(c.input->user,handle); handle = {}; }
    c.render.reserved_keys.clear();
    c.render.reserve_keys_mode = 0;
    c.blueprint_picker.Stop();
    if (c.ahud && c.ahud_subscription.id) {
        static_cast<void>(c.ahud->unsubscribe(c.ahud->user,c.ahud_subscription)); c.ahud_subscription = {};
    }
    c.editor_frame.store({}); c.drag_intent.store({}); c.drop_preview_intent.store({}); c.free_cam_intent.store({});
    c.gpu_capture.store({});
    c.assets.Stop();
    if (c.game_lifecycle && c.game_stop_cleanup.id) {
        static_cast<void>(c.game_lifecycle->unregister_stop_cleanup(c.game_lifecycle->user, c.game_stop_cleanup));
        c.game_stop_cleanup = {};
    }
    c.native_edits.clear(); c.selected_native_ids.clear(); c.native_drag = {}; c.native_drag_clone = {};
    ResetWorldRequests(c);
    // Game/Render and scope-owned Worker callbacks have already drained.
    // Engine lifespans remove generated objects after their current lease.
    // The streaming override expires independently within 1500 ms.
    c.persistence.Flush(); return anomaly::sdk::Ok();
}
void ANOMALY_CALL Unload(void* raw) noexcept {
    if (!raw) return;
    try {
        auto* c = static_cast<Context*>(raw);
        if (c->game_lifecycle && c->game_stop_cleanup.id)
            static_cast<void>(c->game_lifecycle->unregister_stop_cleanup(c->game_lifecycle->user, c->game_stop_cleanup));
        delete c;
    } catch (...) {}
}
void ANOMALY_CALL Update(void* raw, double delta) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Context*>(raw);
    if (!c.active || !c.engine || !c.framework->is_game_thread(c.framework->user)) return;
    try {
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        const bool session_ready = c.session->snapshot(c.session->user, &session).code == 0 &&
            session.state == ANOMALY_NTE_SESSION_V1_WORLD_READY && session.world.id;
        c.player = anomaly::sdk::Host(c.host).QuerySized<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID,
            offsetof(AnomalyNtePlayerServiceV1, camera_snapshot) + sizeof(AnomalyNtePlayerServiceV1::camera_snapshot));
        Handle pawn{},controller{},world{};
        if (session_ready && HasObjectHandles(c.player) &&
            c.player->get_object_handles(c.player->user,&pawn,&controller).code == 0) {
            world = c.engine->WorldForActor(pawn.id ? pawn : controller);
        }
        const bool ready = world.id != 0;
        const bool world_changed = !Same(world, c.world);
        if (world_changed) { camera_bridge::Stop(c); StopFreeCamera(c); RestoreTrackedNative(c); c.puddle_check_in = 0; }
        c.engine->SetWorld(world,controller);
        if (world_changed) {
            if (c.mcp) c.mcp->ResetGuide();
            c.items.Clear(); c.preview.reset(); c.restore_queue.clear();
            c.renewals = {}; c.renewal_cursor = 0; c.renew_in = 0;
            c.blueprint_preview.reset(); c.discarded_previews.clear(); c.blueprint_error.clear();
            c.selection_assembly.reset(); c.selected_ids.clear(); c.selected_set.clear(); c.promoted_selected_id = 0;
            c.published_selected_ids = std::make_shared<const std::vector<std::uint64_t>>();
            c.published_selected_set = std::make_shared<const std::unordered_set<std::uint64_t>>();
            c.spawn_selection.clear(); c.select_spawned = false; c.duplicate_chain = {}; c.drag_clone = {};
            c.history.Clear(); c.history_replay.reset(); c.edit_feedback.clear(); c.feedback_until = 0;
            c.terrain_editor = {};
            c.group_names.clear(); c.locked_ids.clear(); c.hidden_ids.clear();
            ++c.names_revision; ++c.locked_revision; ++c.hidden_revision; ++c.native_revision;
            c.native_edits.clear(); c.selected_native_ids.clear(); c.native_drag = {}; c.native_drag_clone = {}; c.next_native_group_id = 1;
            c.load_anchor = {}; c.loading_path.clear(); c.asset_inspection_timeout.clear(); c.asset_inspection_loading = false; c.world = world; c.world_path.clear();
            c.free_cam_failed = false; c.free_cam_intent.store({});
            c.focus = 0; c.highlight = 0; ClearGroundSnap(c); c.scanning = false; c.prepared = false; c.bindings_valid = false;
            c.pending_pick.reset(); c.pending_rect_end.reset(); c.editor_frame.store({}); c.drag_intent.store({}); c.drop_preview_intent.store({}); ++c.edit_revision; ++c.scene_revision;
            c.model_preview.ResetWorld(); c.gpu_capture.store({}); c.gpu_ack = 0;
            ResetWorldRequests(c);
        }
        c.ready = ready && c.bindings_valid; c.camera_valid = false; c.player_valid = false;
        c.session_world = session_ready ? session.world : Handle{};
        if (!ready) { if (c.mcp) c.mcp->Tick(); Publish(c); return; }
        if (!c.prepared) {
            c.prepared = true;
            c.engine->Preflight(); c.world_path = c.engine->Path(c.engine->World());
            c.bindings_valid = true; c.ready = true;
            Status(c, c.localizer.Text("status.ready", "Ready to place objects in the current world"));
        }
        if (!c.bindings_valid) { if (c.mcp) c.mcp->Tick(); Publish(c); return; }
        if (const auto settings = c.editor_settings.load()) {
            if (!settings->disable_puddles) c.puddle_check_in = 0;
            if (c.puddle_check_in > 0) c.puddle_check_in -= delta;
            else try { c.engine->SyncPuddles(settings->disable_puddles); }
            catch (const std::exception& e) {
                // Avoid a full actor lookup every frame while the weather actor is absent.
                c.puddle_check_in = 1;
                Status(c,e.what(),true);
            }
        }
        c.camera = {sizeof(c.camera)};
        c.camera_valid = c.player && c.player->camera_snapshot &&
            c.player->camera_snapshot(c.player->user, &c.camera).code == 0 &&
            (c.camera.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) && !(c.camera.flags & ANOMALY_NTE_SNAPSHOT_V1_STALE) &&
            Finite({c.camera.position[0], c.camera.position[1], c.camera.position[2]}) &&
            Finite({c.camera.rotation[0], c.camera.rotation[1], c.camera.rotation[2]});
        if (c.player && c.player->snapshot) {
            AnomalyNtePlayerSnapshotV1 ps{sizeof(ps)};
            if (c.player->snapshot(c.player->user, &ps).code == 0 &&
                (ps.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) && !(ps.flags & ANOMALY_NTE_SNAPSHOT_V1_STALE) &&
                Finite({ps.position[0], ps.position[1], ps.position[2]})) {
                c.player_valid = true;
                c.player_position = {ps.position[0], ps.position[1], ps.position[2]};
            }
        }
        if (!c.streaming_source) c.streaming_source = anomaly::sdk::Host(c.host).QuerySized<AnomalyUe5StreamingSourceServiceV1>(ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID);
        if (!c.player_teleport) {
            c.player_teleport = anomaly::sdk::Host(c.host).QuerySized<AnomalyNtePlayerTeleportServiceV1>(ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID,
                offsetof(AnomalyNtePlayerTeleportServiceV1, teleport) + sizeof(AnomalyNtePlayerTeleportServiceV1::teleport));
        }
        SyncFreeCamera(c, controller, pawn);
        camera_bridge::Tick(c);
        // Preview actors remain leased while the blueprint is prepared. Include
        // all not-yet-created items so early batches do not expire before the
        // final batch has loaded.
        c.engine->SetSceneSize(c.items.size()+c.restore_queue.size()+(c.blueprint_preview ?
            c.blueprint_preview->blueprint->items.size()-c.blueprint_preview->committed : 0));
        if (c.mcp) c.mcp->Tick();
        if (c.assets.State()->phase == AssetCatalog::Phase::Prepare) c.assets.Prepare(*c.engine);
        const auto asset_state = c.assets.State();
        if (asset_state->phase == AssetCatalog::Phase::Failed && !asset_state->error.empty()) Status(c,asset_state->error,true);
        if (c.catalog != asset_state->assets && asset_state->phase == AssetCatalog::Phase::Ready) {
            const auto count = std::to_string(asset_state->assets->size()); const std::array args{std::string_view(count)};
            Status(c,asset_state->cached ? c.localizer.Format("status.catalog_cached","Loaded {0} model assets from the version cache",args) :
                c.localizer.Format("status.catalog_ready","Prepared and cached {0} model assets for this game version",args));
        }
        c.catalog = asset_state->assets;
        c.scanning = asset_state->phase != AssetCatalog::Phase::Ready && asset_state->phase != AssetCatalog::Phase::Failed;
        if (std::isfinite(delta) && delta > 0 && c.items.ActorCount() > 0) {
            const auto actor_count = c.items.ActorCount();
            const auto renewals = c.renewals.Due(actor_count,c.scene_revision,c.editor_interactive.load(),delta,true,c.items.FurnitureCount() != 0);
            const auto deadline = std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
            for (std::size_t i = 0; i < renewals && c.items.ActorCount() > 0; ++i) {
                if (c.renewal_cursor >= c.items.ActorCount()) c.renewal_cursor = 0;
                const auto index = c.items.ActorIndex(c.renewal_cursor);
                const auto& item = c.items[index];
                c.renewals.credit -= 1;
                try {
                    if (c.engine->AliveAndRenew(item)) {
                        const bool is_furniture = item.primary_component.id != 0;
                        ++c.renewal_cursor;
                        c.renewals.Renewed(is_furniture);
                    } else {
                        const auto id = item.id;
                        c.items.EraseAt(index);
                        if (c.promoted_selected_id == id) c.promoted_selected_id = 0;
                        if (c.locked_ids.erase(id)) ++c.locked_revision;
                        if (c.hidden_ids.erase(id)) ++c.hidden_revision;
                        ++c.edit_revision; ++c.scene_revision;
                        if (c.selected_set.contains(id)) { auto ids = c.selected_ids; std::erase(ids,id); SetSelection(c,std::move(ids)); }
                    }
                } catch (const std::exception& error) {
                    ++c.renewal_cursor;
                    c.renewals.checked = 0;
                    if (c.engine->Faulted()) throw;
                    Status(c,error.what(),true);
                }
                if (std::chrono::steady_clock::now() >= deadline) break;
            }
        }
        if (std::isfinite(delta) && delta > 0) c.renew_in -= delta;
        if (c.renew_in <= 0) {
            c.engine->RenewIsmPools();
            if (c.selection_assembly) {
                if (c.engine->Alive(c.selection_assembly->root)) c.engine->Renew(c.selection_assembly->root);
                else c.selection_assembly->retiring = true;
            }
            if (c.preview) {
                if (c.engine->Alive(*c.preview)) c.engine->Renew(*c.preview);
                else c.preview.reset();
            }
            if (c.blueprint_preview) {
                auto& group = *c.blueprint_preview;
                if (!c.engine->Alive(group.root)) CancelPreview(c);
                else c.engine->Renew(group.root);
            }
            c.renew_in = 1;
            c.model_preview.Renew(*c.engine);
            if (c.load_anchor.actor.id && c.engine->Alive(c.load_anchor)) c.engine->Renew(c.load_anchor);
            if (c.free_cam_actor.actor.id && c.engine->Alive(c.free_cam_actor)) c.engine->Renew(c.free_cam_actor);
        }
        if (c.blueprint_preview && std::isfinite(delta) && delta > 0) {
            auto& group = *c.blueprint_preview; const auto remaining = group.items.size()-group.committed;
            // Spread preview leases over approximately one second, rather than
            // renewing hundreds of attached actors in a single Game callback.
            const auto count = RenewalsDue(group.renewal_credit,static_cast<double>(remaining),delta,256);
            const auto deadline = std::chrono::steady_clock::now()+std::chrono::milliseconds(1);
            for (std::size_t i = 0; i < count; ++i) {
                group.renewal_credit -= 1;
                if (group.renewal_cursor < group.committed || group.renewal_cursor >= group.items.size()) group.renewal_cursor = group.committed;
                const auto& preview_item = group.items[group.renewal_cursor++];
                if (!preview_item.ism_managed) c.engine->Renew(preview_item);
                if (std::chrono::steady_clock::now() >= deadline) break;
            }
        }
        TickTerrainEditor(c,controller,pawn);
        if (const auto edit = c.drag_intent.exchange({})) ApplyTransformIntent(c,*edit);
        if (auto drop_preview = c.drop_preview_intent.load()) {
            try { ApplyDropPreview(c,*drop_preview); }
            catch (const std::exception& error) {
                if (c.engine->Faulted()) throw;
                c.drop_preview_intent.compare_exchange_strong(drop_preview, {});
                Status(c, error.what(), true);
            } catch (...) {
                c.drop_preview_intent.compare_exchange_strong(drop_preview, {});
                Status(c, c.localizer.Text("error.update", "The editor operation failed"), true);
            }
        }
        if (const auto pose = PreviewFollowPose(c)) MovePreview(c,*pose);
        std::optional<Command> command;
        { std::scoped_lock lock(c.requests_mutex); if (!c.requests.empty() &&
            !(c.history_replay && (c.requests.front().action == Action::undo || c.requests.front().action == Action::redo))) {
            command = std::move(c.requests.front()); c.requests.pop_front();
        } }
        if (command && !c.history_replay) {
            if (c.terrain_editor.down) FinishTerrainStroke(c);
            if (command->action == Action::cancel || command->action == Action::clear) c.waiting_command.reset();
            if ((command->action == Action::preview || command->action == Action::drop_asset) && c.blueprint_preview) CancelPreview(c);
            const bool needs_asset = command->action == Action::preview || command->action == Action::drop_asset ||
                command->action == Action::replace_asset ||
                (command->action == Action::place && !c.blueprint_preview);
            if (needs_asset) {
                c.waiting_command.reset();
                if (command->action == Action::place && c.preview) command->settings.asset = c.preview->item.asset;
                else command->furniture_class = DefaultFurnitureClass(command->settings.asset);
                if (command->action == Action::drop_asset) {
                    const auto surface = DropSurface(c,*command); command->pose.position = surface.first;
                    command->surface_normal = surface.second; command->has_surface = true;
                }
                c.waiting_command = std::move(*command);
            } else Execute(c,*command);
        }
        if (c.waiting_command) {
            auto& pending = *c.waiting_command;
            const bool preview_assets = c.preview && c.preview->item.asset == pending.settings.asset &&
                (pending.action == Action::place || (pending.action == Action::drop_asset && !pending.keep_preview));
            bool ready_to_place{};
            try {
                // The preview uses only the mesh. Resolve optional classes at commit time.
                ready_to_place = preview_assets ? EnsurePlacementAssets(c,c.preview->item,FurniturePolicy::automatic) :
                    EnsureWorldAsset(c,pending.settings.asset) &&
                    (pending.action == Action::preview || EnsureAutomaticClass(c,pending.furniture_class));
            } catch (...) { c.waiting_command.reset(); throw; }
            if (ready_to_place) {
                auto completed = std::move(pending); c.waiting_command.reset(); Execute(c,completed);
            }
        } else if (!command && !c.restore_queue.empty()) {
            const auto settings = c.editor_settings.load();
            const auto speed = settings ? settings->blueprint_load_speed : c.preview_settings.blueprint_load_speed;
            const auto restore_deadline = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(5 * speed);
            const auto restore_max = static_cast<unsigned>(std::ceil(512 * speed));
            const auto limit = SceneLimit(c);
            unsigned count = 0;
            while (count < restore_max && !c.restore_queue.empty()) {
                // Fast batched HISM spawning for consecutive ready raw ISM items.
                const std::size_t room = c.items.size() < limit ? (limit - c.items.size()) : 0;
                const std::size_t cap = std::min<std::size_t>({restore_max - count, 256, c.restore_queue.size(), room});
                std::vector<Engine::BatchSpawnSpec> batch;
                if (cap >= 2) {
                    batch.reserve(cap);
                    for (std::size_t k = 0; k < cap; ++k) {
                        auto& entry = c.restore_queue[k];
                        if (entry.mode != SpawnMode::raw || !entry.item.furniture_class.empty() || !c.engine->CanUseIsm(entry.item, false)) break;
                        try {
                            if (!EnsurePlacementAssets(c, entry.item, entry.furniture_policy)) break;
                        } catch (...) { c.restore_queue.clear(); c.duplicate_chain = {}; throw; }
                        batch.push_back({entry.item, c.next_id + k, false});
                    }
                }
                if (batch.size() >= 2) {
                    try {
                        auto spawned = c.engine->SpawnBatch(batch);
                        Engine::SpawnRollback rollback{*c.engine, spawned};
                        c.next_id += spawned.size();
                        bool locked_changed{}, hidden_changed{};
                        for (auto& live : spawned) {
                            const auto id = live.id;
                            const bool locked = live.item.locked, hidden = live.item.hidden;
                            PushSceneItem(c, std::move(live));
                            rollback.TakeOne();
                            if (locked) locked_changed |= c.locked_ids.insert(id).second;
                            if (hidden) hidden_changed |= c.hidden_ids.insert(id).second;
                            if (c.select_spawned) c.spawn_selection.push_back(id);
                            c.restore_queue.pop_front();
                        }
                        if (locked_changed) ++c.locked_revision;
                        if (hidden_changed) ++c.hidden_revision;
                        ++c.edit_revision; ++c.scene_revision;
                        count += static_cast<unsigned>(spawned.size());
                    } catch (...) { c.restore_queue.clear(); c.duplicate_chain = {}; throw; }
                } else {
                    auto& entry = c.restore_queue.front();
                    try {
                        if (!EnsurePlacementAssets(c,entry.item,entry.furniture_policy)) break;
                        const auto id = AddQueued(c,entry,pawn);
                        if (c.select_spawned) c.spawn_selection.push_back(id);
                        c.restore_queue.pop_front();
                        ++count;
                    } catch (...) { c.restore_queue.clear(); c.duplicate_chain = {}; throw; }
                }
                if (std::chrono::steady_clock::now() >= restore_deadline) break;
            }
            if (c.restore_queue.empty()) {
                if (c.select_spawned) {
                    SetSelection(c,std::move(c.spawn_selection)); c.select_spawned = false;
                    if (c.duplicate_chain.awaiting_spawn) {
                        c.duplicate_chain.active_ids = c.selected_ids;
                        if (c.selected_ids.size() == 1) {
                            const auto& spawned = Selected(c, c.selected_ids.front());
                            c.duplicate_chain.spawned_anchor = Finite(spawned.anchor) ? spawned.anchor : spawned.item.pose.position;
                            c.duplicate_chain.spawned_rot = NativeTransform(spawned.item.pose).rotation;
                        } else if (!c.selected_ids.empty()) {
                            c.duplicate_chain.spawned_anchor = SelectionPose(c).position;
                            c.duplicate_chain.spawned_rot = c.duplicate_chain.group_base_rot;
                        }
                        c.duplicate_chain.awaiting_spawn = false;
                    }
                    Status(c,c.duplicate_chain.has_step
                        ? c.localizer.Text("status.duplicated_repeat","Object duplicated with last transform")
                        : c.localizer.Text("status.duplicated","Object duplicated along world X"));
                }
                else { if (!c.items.empty()) { const std::array hits{c.items.back().id}; Select(c,hits,SelectionMode::replace,hits.front()); } Status(c,c.localizer.Text("status.restored","Saved objects restored in the current world")); }
                FinishEdit(c);
            }
        }
        if (const auto pending = c.history.Current(); pending && (pending->kind == EditKind::variant || pending->kind == EditKind::lighting) &&
            pending->gesture && pending->gesture != c.active_color_gesture.load()) FinishEdit(c);
        TickNearby(c, pawn);
        TickBlueprint(c);
        TickSelection(c);
        TickHistory(c);
        const auto cleanup_deadline = std::chrono::steady_clock::now()+std::chrono::milliseconds(2);
        if (!c.discarded_previews.empty()) {
            Engine::IsmFlush flush{*c.engine};
            for (unsigned count = 0; count < 4096 && !c.discarded_previews.empty(); ++count) {
                auto item = std::move(c.discarded_previews.front()); c.discarded_previews.pop_front();
                c.engine->Destroy(item, true);
                if (std::chrono::steady_clock::now() >= cleanup_deadline) break;
            }
        }
        // Promotion can reload a furniture class or source collected since preview.
        const bool blueprint_loading = c.blueprint_preview && (c.blueprint_preview->placing ||
            c.blueprint_preview->items.size() < c.blueprint_preview->blueprint->items.size());
        const bool drop_loading = c.drop_preview_intent.load() != nullptr;
        if (c.asset_inspection_loading) {
            if (c.engine->MeshLoaded(c.loading_path)) c.asset_inspection_loading = false;
            else if (GetTickCount64() > c.loading_deadline) {
                c.asset_inspection_timeout = c.loading_path; c.asset_inspection_loading = false;
            }
        }
        if (!c.waiting_command && !drop_loading && c.restore_queue.empty() && !blueprint_loading && !c.history_replay && !c.asset_inspection_loading && c.load_anchor.actor.id) {
            c.engine->Destroy(c.load_anchor); c.load_anchor = {}; c.loading_path.clear();
        }
        if (const auto browser = c.browser_requests.load()) {
            const auto image = c.model_preview.Tick(*c.engine,*browser,c.world,c.gpu_ack.load(),c.localizer);
            if (image && !image->error.empty()) {
                const auto stage = std::to_string(image->stage);
                const std::array detail_args{std::string_view(stage),std::string_view(image->error)};
                const auto detail = c.localizer.Format("diagnostic.preview_step","Preview step {0}: {1}",detail_args);
                const std::array args{std::string_view(image->request.asset),std::string_view(detail)};
                Status(c,c.localizer.Format("status.preview_error","Preview failed: {0} ({1})",args),true);
            }
            c.gpu_capture.store(image);
        }
        TickGroundSnap(c, pawn);
        Publish(c);
    } catch (const std::exception& error) {
        if (c.engine->Faulted()) { StopFreeCamera(c); c.bindings_valid = false; c.ready = false; c.restore_queue.clear(); }
        try {
            if (!HistoryBatch(c)) FinishEdit(c);
            EditFeedback(c,error.what()); Status(c,error.what(),true); Publish(c);
        } catch (...) {}
    } catch (...) {
        StopFreeCamera(c);
        try { Status(c, c.localizer.Text("error.update", "The editor operation failed"), true); Publish(c); } catch (...) {}
    }
}

std::string NativeTypeLabel(const anomaly::sdk::Localizer& localizer, NativeKind kind) {
    switch (kind) {
    case NativeKind::static_mesh: return localizer.Text("native.type_mesh", "StaticMesh");
    case NativeKind::ism_instance: return localizer.Text("native.type_ism", "ISM");
    case NativeKind::fastgeo_static_mesh: return localizer.Text("native.type_fg_mesh", "FastGeo Mesh");
    case NativeKind::fastgeo_ism_instance: return localizer.Text("native.type_fg_ism", "FastGeo ISM");
    }
    return localizer.Text("native.unknown", "Unknown");
}
#include "world_editor.hpp"

void DrawScanProgress(Context& c, const AnomalyUiServiceV1& ui, const View& view) {
    if (view.nearby_busy) {
        const auto done = std::to_string(view.scanned), total = std::to_string(view.scan_total);
        const std::array args{std::string_view(done),std::string_view(total)};
        DrawWrappedText(ui,view.applying_plan
            ? c.localizer.Format("plans.progress","Matching plan objects: {0} / {1}",args)
            : c.localizer.Format("nearby.progress","Scanning this batch: {0} / {1}",args));
    } else if (!view.nearby_message.empty()) DrawWrappedText(ui,view.nearby_message);
    if (!view.edit_feedback.empty()) DrawWrappedText(ui,view.edit_feedback);
}

struct Tab {
    const AnomalyUiServiceV1* ui; bool open;
    ~Tab() { if (open) ui->end_tab_item(ui->user); }
};
struct Tabs {
    const AnomalyUiServiceV1* ui; bool open;
    ~Tabs() { if (open) ui->end_tab_bar(ui->user); }
};
#include "browser_ui.hpp"

void ANOMALY_CALL Draw(void* raw, const AnomalyUiServiceV1* ui) noexcept {
    if (!raw || !ui || ui->struct_size < offsetof(AnomalyUiServiceV1, end_tab_bar) + sizeof(ui->end_tab_bar) ||
        !ui->text || !ui->button_enabled || !ui->checkbox || !ui->input_double || !ui->input_text || !ui->separator ||
        !ui->same_line || !ui->filter_match || !ui->begin_tab_bar || !ui->end_tab_bar || !ui->begin_tab_item || !ui->end_tab_item ||
        !ui->button || !ui->begin_child || !ui->end_child || !ui->begin_table || !ui->end_table ||
        !ui->table_next_row || !ui->table_next_column) return;
    auto& c = *static_cast<Context*>(raw);
    try {
        if (ui->struct_size < offsetof(AnomalyUiServiceV1,draw_screen_text)+sizeof(ui->draw_screen_text) ||
            !ui->get_layout_metrics || !ui->draw_screen_text) {
            ui->text(ui->user,StringView(c.localizer.Text("error.ui_host","Restart the game to load the updated UI host")));
            return;
        }
        c.render.textures.BeginFrame(GetTickCount64());
        if (c.mcp) c.mcp->DrawCapture();
        struct PublishBrowser {
            Context& c;
            ~PublishBrowser() {
                c.active_color_gesture.store(c.render.slot_gesture);
                if (!c.render.slot_gesture) c.render.active_slot.clear();
                c.browser_requests.store(std::make_shared<const BrowserRequests>(c.render.textures.FinishFrame()));
            }
        } publish_browser{c};
        c.render.slot_gesture = 0;
        if (const auto capture = c.gpu_capture.load(); capture && c.engine &&
            c.gpu_ack.load() != capture->request.ticket && Same(capture->world,c.view.load()->world)) {
            if (c.render.textures.Accept(*capture,*c.engine,c.localizer)) c.gpu_ack = capture->request.ticket;
        }
        const auto save = [&] {
            if (Valid(c.render.settings)) {
                c.persistence.SettingsChanged(c.render.settings);
                c.editor_settings.store(std::make_shared<const Settings>(c.render.settings));
            }
        };
        bool changed = SceneInput(c,*ui);
        if (const int disable = c.pending_disable_puddles.exchange(-1); disable >= 0) {
            c.render.settings.disable_puddles = disable != 0;
            changed = true;
        }
        UpdateReservedEditorKey(c);
        if (auto picked = c.blueprint_picker.Take()) {
            if (picked->failed) c.render.blueprint_picker_error = c.localizer.Text("blueprint.error_picker","Could not open the file or folder selector");
            else if (!picked->path.empty()) {
                auto path = std::filesystem::path(NativeWide(picked->path));
                if (picked->kind == BlueprintPicker::Kind::folder) {
                    auto name = std::filesystem::path(NativeWide(c.render.settings.blueprint_file)).filename();
                    path /= name.empty() ? std::filesystem::path(L"blueprint.anobp") : name;
                }
                const auto utf8 = path.u8string();
                if (utf8.size() <= sizeof(c.render.blueprint_file)-1) {
                    c.render.settings.blueprint_file.assign(reinterpret_cast<const char*>(utf8.data()),utf8.size());
                    std::fill(std::begin(c.render.blueprint_file),std::end(c.render.blueprint_file),'\0');
                    std::copy(c.render.settings.blueprint_file.begin(),c.render.settings.blueprint_file.end(),c.render.blueprint_file); changed = true;
                }
            }
        }
        DrawSceneEditor(c,*ui);
        changed |= DrawEditorToolbar(c,*ui);
        if (changed) save();
        if (c.window_handle.id) {
            AnomalyWindowStateV1 state{sizeof(state)};
            if (c.window->state(c.window->user, c.window_handle, &state).code != 0 || !state.open) return;
            int visible{};
            if (c.window->begin(c.window->user, c.window_handle, 0, &visible).code != 0) return;
            struct End { Context& c; ~End() { c.window->end(c.window->user, c.window_handle); } } end{c};
            if (visible) DrawContents(c, *ui);
        } else if (ui->begin_window && ui->end_window) {
            anomaly::sdk::UiWindow window(ui, c.localizer.Text("window.title", "CreativeMode"));
            if (window) DrawContents(c, *ui);
        }
        if (Valid(c.render.settings)) c.editor_settings.store(std::make_shared<const Settings>(c.render.settings));
    } catch (...) {}
}
}
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* output) {
    if (!output || output->struct_size < sizeof(*output)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *output = {sizeof(*output), 1, 0, StringView("anomaly.creative-mode"), StringView("CreativeMode"),
        StringView("Anomaly"), StringView("1.6.3"), Load, Start, Stop, Unload, Update, Draw, nullptr};
    return anomaly::sdk::Ok();
}
