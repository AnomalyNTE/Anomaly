#include "src/i18n.hpp"
#include "src/native_layout.hpp"
#include "src/native_panel.hpp"
#include "src/nte_bone_dictionary.hpp"
#include "src/pose_hook.hpp"

#include "anomaly/sdk/anomaly_sdk.h"
#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/localization.hpp"
#include "anomaly/sdk/services/core.h"
#include "anomaly/sdk/services/interop.h"
#include "anomaly/sdk/services/nte.h"
#include "anomaly/sdk/services/ue5.h"
#include "anomaly/sdk/services/ui.h"

#include "core/body_groups.hpp"
#include "core/character_memory.hpp"
#include "core/character_names.hpp"
#include "core/hand_settings.hpp"
#include "core/morphs.hpp"
#include "core/presets.hpp"
#include "core/registry.hpp"
#include "win/pose_hook.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace body_module_lab {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr std::string_view kPluginId = "nekoniko.body-module-lab";
constexpr std::string_view kPluginName = "Body Module Lab";
constexpr std::string_view kPluginAuthor = "NEKONIKO";
constexpr std::string_view kPluginVersion = "1.0.0";
constexpr const char* kDisplayVersion = "v1.0.0";

constexpr std::string_view kFnGetBoneName = "/Script/Engine.SkinnedMeshComponent.GetBoneName";
constexpr std::string_view kFnGetParentBone = "/Script/Engine.SkinnedMeshComponent.GetParentBone";
constexpr std::string_view kFnGetBoneIndex = "/Script/Engine.SkinnedMeshComponent.GetBoneIndex";
constexpr std::string_view kFnSetMorphTarget = "/Script/Engine.SkeletalMeshComponent.SetMorphTarget";

constexpr std::size_t kMaxUFunctionParamBytes = 64;
constexpr std::uint32_t kMaxBones = 4096;
constexpr std::uint32_t kMaxMorphs = 4096;

struct ObjectRegistry {
    std::uintptr_t items{};
    std::uint32_t count{};
    std::uint32_t max_count{};
    std::uint32_t max_chunks{};
    std::uint32_t num_chunks{};
};

struct MorphRecord {
    std::string name;
    std::string folded;
    std::array<std::uint8_t, 8> fname{};
};

struct TrackedActorMeshes {
    std::uintptr_t actor{};
    std::string actor_key;
    std::string label;
    std::string engine_name;
    std::string identity;
    std::uintptr_t primary_mesh{};
    std::vector<std::uintptr_t> meshes;
    std::map<std::string, std::array<std::uint8_t, 8>> morph_fnames;  // folded -> FName
    std::vector<std::string> morph_names;
};

struct CachedRigData {
    std::uintptr_t asset{};
    std::uint32_t bone_count{};
    std::vector<std::string> names;
    std::vector<std::int32_t> parents;
    std::vector<MorphRecord> morphs;
};

std::string HexAddr(const std::uintptr_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%llX", static_cast<unsigned long long>(v));
    return buf;
}

std::string FoldAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<unsigned char>(c + ('a' - 'A'));
        out.push_back(static_cast<char>(c));
    }
    return out;
}

std::string StripInstanceSuffix(std::string_view name) {
    const auto pos = name.rfind('_');
    if (pos != std::string_view::npos && pos + 1 < name.size()) {
        bool all_digits = true;
        for (std::size_t i = pos + 1; i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') {
                all_digits = false;
                break;
            }
        }
        if (all_digits) {
            return std::string(name.substr(0, pos));
        }
    }
    return std::string(name);
}

std::string CleanActorDisplayName(std::string_view engine_name) {
    std::string s = StripInstanceSuffix(engine_name);
    if (s.rfind("BP_", 0) == 0) s.erase(0, 3);
    if (s.rfind("HT_", 0) == 0) s.erase(0, 3);
    if (s.size() > 2 && s.substr(s.size() - 2) == "_C") s.resize(s.size() - 2);
    return s.empty() ? std::string(engine_name) : s;
}

bool ForegroundBelongsToUs() noexcept {
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

struct PluginContext;

class AnomalyTargetSource final : public TargetSource {
  public:
    explicit AnomalyTargetSource(PluginContext* ctx) : m_ctx(ctx) {}

    std::vector<TargetChoice> targets() override;
    TargetChoice current_target() override;
    void pick_target(const std::string& id) override;
    void refresh_targets() override;
    void relist_targets() override;
    void request_rescan() override;
    std::string write_diagnostics() override;
    int auto_ground() override;
    void set_auto_ground(bool on) override;
    bool hand_contact(uuepbs::HandOptions& out, bool& custom) override;
    void set_hand_contact(const uuepbs::HandOptions& o) override;
    void reset_hand_contact() override;
    std::string identity_of(const std::string& key) override;
    std::string status_note() override;
    std::string last_diag_path() override;
    std::string state_dir_utf8() override;
    void notify_dirty() override;

  private:
    PluginContext* m_ctx{};
};

struct PluginContext {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyUiServiceV1* ui{};
    const AnomalySignatureServiceV1* signature{};
    const AnomalyHookServiceV1* hook{};
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5ProcessEventServiceV1* process_event{};
    const AnomalyNtePlayerServiceV1* nte_player{};
    const AnomalyNteActorsServiceV1* nte_actors{};
    anomaly::sdk::Localizer localizer;

    NativeLayout layout;
    fs::path plugin_dir;
    fs::path runtime_root;
    fs::path state_dir;
    fs::path presets_dir;
    fs::path bone_dict_file;
    std::uint64_t bone_dict_stamp{0};
    Clock::time_point next_dict_check_at{};

    std::uintptr_t gworld_addr{};
    std::uintptr_t gobjects_addr{};
    ObjectRegistry gobjects{};

    std::uintptr_t fn_get_bone_name{};
    std::uintptr_t fn_get_parent_bone{};
    std::uintptr_t fn_get_bone_index{};
    std::uintptr_t fn_set_morph_target{};

    uuepbs::PresetShelf shelf;
    uuepbs::CharacterMemory characters;
    std::unique_ptr<AnomalyTargetSource> target_source;
    NativePanel panel;

    std::atomic<bool> started{false};
    std::atomic<bool> stopping{false};
    std::atomic<bool> rescan_requested{true};
    std::atomic<bool> refresh_list_requested{true};
    std::atomic<bool> dirty_persist{false};

    std::mutex state_lock;
    std::string picked_id{"auto"};
    std::string active_player_key;
    std::string last_auto_diag_key;
    TargetChoice current_choice{"auto", "Player", uuepbs::kPlayerActor, "", ""};
    std::vector<TargetChoice> candidates;
    std::map<std::string, TrackedActorMeshes> tracked_actors;  // actor_key -> meshes
    std::map<std::uintptr_t, CachedRigData> rig_cache;         // mesh_addr -> skeleton + morphs
    std::map<std::string, std::map<std::string, double>> applied_morphs;  // actor_key -> (folded -> weight)
    std::uint64_t last_morph_rev{0};
    bool session_loaded{false};

    bool auto_ground_on{true};
    uuepbs::HandOptions hand_opts{};
    bool hand_custom{false};

    std::string status_note{"Initializing..."};
    std::string last_diag_path;
    int control_window_open{1};

    // Hotkey edge detection (polled on game tick)
    bool prev_f6{false};
    bool prev_f7{false};

    Clock::time_point next_scan_at{};
    Clock::time_point next_npc_scan_at{};
    Clock::time_point next_watchdog_at{};
    Clock::time_point next_session_save_at{};
    Clock::time_point last_morph_apply_at{};
};

void LogInfo(const PluginContext& ctx, const std::string& msg) noexcept {
    if (ctx.core != nullptr && ctx.core->log != nullptr) {
        ctx.core->log(ctx.core->user, ANOMALY_CORE_LOG_LEVEL_V1_INFO, anomaly::sdk::StringView(msg));
    }
}

void LogWarn(const PluginContext& ctx, const std::string& msg) noexcept {
    if (ctx.core != nullptr && ctx.core->log != nullptr) {
        ctx.core->log(ctx.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, anomaly::sdk::StringView(msg));
    }
}

template <typename T>
bool ReadMem(const PluginContext& ctx, const std::uintptr_t addr, T& out) noexcept {
    if (addr == 0) return false;
    return uuepbs::hook::safe_read(addr, &out, sizeof(T));
}

bool ReadPtrAt(const PluginContext& ctx, const std::uintptr_t base, const std::uint32_t offset,
               std::uintptr_t& out) noexcept {
    out = 0;
    if (base == 0) return false;
    return ReadMem(ctx, base + offset, out) && out != 0;
}

bool ReadArrayHeader(const PluginContext& ctx, const std::uintptr_t addr,
                     std::uintptr_t& data, std::uint32_t& count) noexcept {
    data = 0;
    count = 0;
    std::int32_t num = 0;
    std::int32_t cap = 0;
    if (!ReadMem(ctx, addr, data) || !ReadMem(ctx, addr + 8, num) || !ReadMem(ctx, addr + 12, cap)) {
        return false;
    }
    if (num < 0 || cap < num || cap > 262144) return false;
    count = static_cast<std::uint32_t>(num);
    return true;
}

bool ResolveFNameId(const PluginContext& ctx, const std::uint32_t name_id, std::string& out) noexcept {
    out.clear();
    if (ctx.names == nullptr || ctx.names->resolve_utf8 == nullptr || name_id == 0) return false;
    std::array<char, 192> buf{};
    std::size_t size = buf.size();
    AnomalyStatusV1 st = ctx.names->resolve_utf8(ctx.names->user, name_id, buf.data(), &size);
    if (st.code == ANOMALY_STATUS_V1_OK && size > 1 && size <= buf.size()) {
        out.assign(buf.data(), size - 1);
        return true;
    }
    if (st.code == ANOMALY_STATUS_V1_BUFFER_TOO_SMALL && size > 1 && size <= 4096) {
        std::string large(size, '\0');
        st = ctx.names->resolve_utf8(ctx.names->user, name_id, large.data(), &size);
        if (st.code == ANOMALY_STATUS_V1_OK && size > 1 && size <= large.size()) {
            large.resize(size - 1);
            out = std::move(large);
            return true;
        }
    }
    return false;
}

std::string ObjectNameOf(const PluginContext& ctx, const std::uintptr_t obj) noexcept {
    if (obj == 0) return {};
    std::uint32_t name_id = 0;
    std::uint32_t number = 0;
    if (!ReadMem(ctx, obj + ctx.layout.object_name_offset, name_id) ||
        !ReadMem(ctx, obj + ctx.layout.object_name_offset + 4, number)) {
        return {};
    }
    std::string base;
    if (!ResolveFNameId(ctx, name_id, base)) return {};
    if (number > 0) {
        base += "_" + std::to_string(number - 1);
    }
    return base;
}

std::string ClassNameOf(const PluginContext& ctx, const std::uintptr_t obj) noexcept {
    std::uintptr_t cls = 0;
    if (!ReadPtrAt(ctx, obj, ctx.layout.object_class_offset, cls)) return {};
    return ObjectNameOf(ctx, cls);
}

bool RefreshGObjects(PluginContext& ctx) noexcept {
    if (ctx.gobjects_addr == 0) return false;
    ObjectRegistry next{};
    if (!ReadPtrAt(ctx, ctx.gobjects_addr, ctx.layout.object_items_offset, next.items) ||
        !ReadMem(ctx, ctx.gobjects_addr + ctx.layout.object_count_offset, next.count) ||
        !ReadMem(ctx, ctx.gobjects_addr + ctx.layout.object_max_count_offset, next.max_count) ||
        !ReadMem(ctx, ctx.gobjects_addr + ctx.layout.object_max_chunks_offset, next.max_chunks) ||
        !ReadMem(ctx, ctx.gobjects_addr + ctx.layout.object_num_chunks_offset, next.num_chunks)) {
        return false;
    }
    if (next.count == 0 || next.max_count < next.count || next.num_chunks == 0 ||
        next.num_chunks > 4096 || next.max_chunks < next.num_chunks) {
        return false;
    }
    ctx.gobjects = next;
    return true;
}

bool ReadGObjectAt(const PluginContext& ctx, const std::uint32_t index, std::uintptr_t& out) noexcept {
    out = 0;
    if (ctx.gobjects.items == 0 || index >= ctx.gobjects.count) return false;
    const std::uint32_t chunk_idx = index / ctx.layout.object_chunk_size;
    const std::uint32_t in_chunk = index % ctx.layout.object_chunk_size;
    if (chunk_idx >= ctx.gobjects.num_chunks) return false;
    std::uintptr_t chunk = 0;
    if (!ReadPtrAt(ctx, ctx.gobjects.items, chunk_idx * static_cast<std::uint32_t>(sizeof(void*)), chunk)) {
        return false;
    }
    return ReadPtrAt(ctx, chunk, in_chunk * ctx.layout.object_item_stride, out);
}

bool FindObjectAddressByPath(PluginContext& ctx, const std::string_view path,
                             std::uintptr_t& out) noexcept {
    out = 0;
    if (ctx.objects == nullptr || ctx.objects->find_exact == nullptr || path.empty()) return false;
    if (ctx.gobjects.items == 0 && !RefreshGObjects(ctx)) return false;

    auto try_find = [&](const std::string_view candidate, AnomalyGenerationHandleV1& h) {
        h = {};
        return ctx.objects->find_exact(ctx.objects->user, anomaly::sdk::StringView(candidate), &h).code ==
                   ANOMALY_STATUS_V1_OK &&
               h.id != 0;
    };
    AnomalyGenerationHandleV1 handle{};
    if (!try_find(path, handle)) {
        std::string alt(path);
        const auto dot = alt.rfind('.');
        if (dot == std::string::npos) return false;
        alt[dot] = ':';
        if (!try_find(alt, handle)) return false;
    }
    const std::uint32_t idx = ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle);
    if (!ReadGObjectAt(ctx, idx, out)) {
        if (!RefreshGObjects(ctx) || !ReadGObjectAt(ctx, idx, out)) return false;
    }
    return out != 0;
}

bool InvokeProcessEventRaw(const PluginContext& ctx, const std::uintptr_t object,
                           const std::uintptr_t function, void* params,
                           const std::size_t param_size) noexcept {
    if (object == 0 || function == 0 || param_size > kMaxUFunctionParamBytes) return false;
    std::uintptr_t vtable = 0;
    std::uintptr_t pe = 0;
    if (!ReadMem(ctx, object, vtable) || vtable == 0) return false;
    if (!ReadMem(ctx, vtable + static_cast<std::uintptr_t>(ctx.layout.process_event_vtable_slot) * sizeof(void*), pe) ||
        pe == 0) {
        return false;
    }
    // Prefer Anomaly's host invoke when both handles can be looked up; fall back to direct PE on Game thread.
    if (ctx.process_event != nullptr &&
        ctx.process_event->struct_size >=
            offsetof(AnomalyUe5ProcessEventServiceV1, invoke) + sizeof(ctx.process_event->invoke) &&
        ctx.process_event->invoke != nullptr && ctx.objects != nullptr &&
        ctx.objects->snapshot_at != nullptr) {
        std::int32_t obj_idx = -1;
        std::int32_t fn_idx = -1;
        if (ReadMem(ctx, object + 0x0C, obj_idx) && ReadMem(ctx, function + 0x0C, fn_idx) &&
            obj_idx >= 0 && fn_idx >= 0) {
            AnomalyUe5ObjectSnapshotV1 obj_snap{sizeof(obj_snap)};
            AnomalyUe5ObjectSnapshotV1 fn_snap{sizeof(fn_snap)};
            if (ctx.objects->snapshot_at(ctx.objects->user, static_cast<std::uint32_t>(obj_idx), &obj_snap).code ==
                    ANOMALY_STATUS_V1_OK &&
                ctx.objects->snapshot_at(ctx.objects->user, static_cast<std::uint32_t>(fn_idx), &fn_snap).code ==
                    ANOMALY_STATUS_V1_OK &&
                obj_snap.handle.id != 0 && fn_snap.handle.id != 0) {
                const auto st = ctx.process_event->invoke(ctx.process_event->user, obj_snap.handle,
                                                          fn_snap.handle, params, param_size);
                if (st.code == ANOMALY_STATUS_V1_OK) return true;
            }
        }
    }

    using ProcessEventFn = void(__fastcall*)(void*, void*, void*);
    __try {
        reinterpret_cast<ProcessEventFn>(pe)(reinterpret_cast<void*>(object),
                                             reinterpret_cast<void*>(function), params);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool EnsureCoreUFunctions(PluginContext& ctx) noexcept {
    if (ctx.fn_get_bone_name == 0) FindObjectAddressByPath(ctx, kFnGetBoneName, ctx.fn_get_bone_name);
    if (ctx.fn_get_parent_bone == 0) FindObjectAddressByPath(ctx, kFnGetParentBone, ctx.fn_get_parent_bone);
    if (ctx.fn_get_bone_index == 0) FindObjectAddressByPath(ctx, kFnGetBoneIndex, ctx.fn_get_bone_index);
    if (ctx.fn_set_morph_target == 0) FindObjectAddressByPath(ctx, kFnSetMorphTarget, ctx.fn_set_morph_target);
    return ctx.fn_get_bone_name != 0 && ctx.fn_get_parent_bone != 0 && ctx.fn_get_bone_index != 0;
}

bool QueryBoneNameFName(const PluginContext& ctx, const std::uintptr_t mesh,
                        const std::int32_t bone_index, std::array<std::uint8_t, 8>& out_fname) noexcept {
    out_fname.fill(0);
    if (ctx.fn_get_bone_name == 0) return false;
    std::array<std::uint8_t, 12> params{};
    std::memcpy(params.data(), &bone_index, sizeof(bone_index));
    if (!InvokeProcessEventRaw(ctx, mesh, ctx.fn_get_bone_name, params.data(), params.size())) return false;
    std::memcpy(out_fname.data(), params.data() + 4, 8);
    return true;
}

bool QueryParentBoneFName(const PluginContext& ctx, const std::uintptr_t mesh,
                          const std::array<std::uint8_t, 8>& child,
                          std::array<std::uint8_t, 8>& out_parent) noexcept {
    out_parent.fill(0);
    if (ctx.fn_get_parent_bone == 0) return false;
    std::array<std::uint8_t, 16> params{};
    std::memcpy(params.data(), child.data(), 8);
    if (!InvokeProcessEventRaw(ctx, mesh, ctx.fn_get_parent_bone, params.data(), params.size())) return false;
    std::memcpy(out_parent.data(), params.data() + 8, 8);
    return true;
}

bool QueryBoneIndexByFName(const PluginContext& ctx, const std::uintptr_t mesh,
                           const std::array<std::uint8_t, 8>& fname, std::int32_t& out_index) noexcept {
    out_index = -1;
    if (ctx.fn_get_bone_index == 0) return false;
    std::array<std::uint8_t, 12> params{};
    std::memcpy(params.data(), fname.data(), 8);
    if (!InvokeProcessEventRaw(ctx, mesh, ctx.fn_get_bone_index, params.data(), params.size())) return false;
    std::memcpy(&out_index, params.data() + 8, sizeof(out_index));
    return true;
}

bool CallSetMorphTarget(const PluginContext& ctx, const std::uintptr_t mesh,
                        const std::array<std::uint8_t, 8>& fname, const float weight,
                        const bool remove_zero) noexcept {
    if (ctx.fn_set_morph_target == 0 || mesh == 0) return false;
    std::array<std::uint8_t, 16> params{};
    std::memcpy(params.data(), fname.data(), 8);
    std::memcpy(params.data() + 8, &weight, sizeof(weight));
    params[12] = remove_zero ? 1 : 0;
    return InvokeProcessEventRaw(ctx, mesh, ctx.fn_set_morph_target, params.data(), 13);
}

std::string FNameBytesToString(const PluginContext& ctx, const std::array<std::uint8_t, 8>& fname) {
    std::uint32_t name_id = 0;
    std::uint32_t number = 0;
    std::memcpy(&name_id, fname.data(), 4);
    std::memcpy(&number, fname.data() + 4, 4);
    std::string base;
    if (!ResolveFNameId(ctx, name_id, base)) return {};
    if (number > 0) base += "_" + std::to_string(number - 1);
    return base;
}

bool ReadMeshMorphCatalog(const PluginContext& ctx, const std::uintptr_t mesh,
                          std::vector<MorphRecord>& out) {
    out.clear();
    std::uintptr_t asset = 0;
    if (!ReadPtrAt(ctx, mesh, ctx.layout.mesh_skeletal_mesh_offset, asset)) return false;
    std::uintptr_t data = 0;
    std::uint32_t count = 0;
    if (!ReadArrayHeader(ctx, asset + ctx.layout.mesh_morph_targets_offset, data, count) ||
        data == 0 || count == 0 || count > kMaxMorphs) {
        return false;
    }
    std::uintptr_t first = 0;
    if (!ReadMem(ctx, data, first) || first == 0) return false;
    const std::string first_cls = ClassNameOf(ctx, first);
    if (first_cls.find("MorphTarget") == std::string::npos) return false;

    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uintptr_t morph = 0;
        if (!ReadMem(ctx, data + static_cast<std::uintptr_t>(i) * 8, morph) || morph == 0) continue;
        MorphRecord rec;
        rec.name = ObjectNameOf(ctx, morph);
        if (rec.name.empty()) continue;
        if (!ReadMem(ctx, morph + ctx.layout.object_name_offset, rec.fname)) continue;
        rec.folded = FoldAscii(rec.name);
        out.push_back(std::move(rec));
    }
    return !out.empty();
}

std::uint32_t ReadMeshBoneCount(const PluginContext& ctx, const std::uintptr_t mesh) noexcept {
    if (mesh == 0) return 0;
    std::uintptr_t d0 = 0, d1 = 0;
    std::uint32_t c0 = 0, c1 = 0;
    const bool ok0 = ReadArrayHeader(ctx, mesh + ctx.layout.mesh_component_space_buffer0_offset, d0, c0);
    const bool ok1 = ReadArrayHeader(ctx, mesh + ctx.layout.mesh_component_space_buffer1_offset, d1, c1);
    if (ok0 && d0 != 0 && c0 > 0 && c0 <= kMaxBones) return c0;
    if (ok1 && d1 != 0 && c1 > 0 && c1 <= kMaxBones) return c1;
    return 0;
}

bool ReadSkeletonForMesh(PluginContext& ctx, const std::uintptr_t mesh, CachedRigData& out) {
    out = {};
    const std::uint32_t count = ReadMeshBoneCount(ctx, mesh);
    if (count == 0 || count > kMaxBones) return false;
    if (!EnsureCoreUFunctions(ctx)) return false;

    std::uintptr_t asset = 0;
    ReadPtrAt(ctx, mesh, ctx.layout.mesh_skeletal_mesh_offset, asset);
    out.asset = asset;
    out.bone_count = count;
    out.names.resize(count);
    out.parents.assign(count, -1);

    std::vector<std::array<std::uint8_t, 8>> fnames(count);
    std::uint32_t valid_names = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (!QueryBoneNameFName(ctx, mesh, static_cast<std::int32_t>(i), fnames[i])) {
            out.names[i] = "bone_" + std::to_string(i);
            continue;
        }
        std::string n = FNameBytesToString(ctx, fnames[i]);
        if (!n.empty()) {
            out.names[i] = std::move(n);
            ++valid_names;
        } else {
            out.names[i] = "bone_" + std::to_string(i);
        }
    }
    if (valid_names < std::min<std::uint32_t>(count, 4)) return false;

    for (std::uint32_t i = 0; i < count; ++i) {
        std::array<std::uint8_t, 8> parent_fn{};
        if (!QueryParentBoneFName(ctx, mesh, fnames[i], parent_fn)) continue;
        std::uint64_t raw = 0;
        std::memcpy(&raw, parent_fn.data(), 8);
        if (raw == 0) continue;
        std::int32_t parent_idx = -1;
        if (QueryBoneIndexByFName(ctx, mesh, parent_fn, parent_idx) &&
            parent_idx >= 0 && static_cast<std::uint32_t>(parent_idx) < count &&
            parent_idx != static_cast<std::int32_t>(i)) {
            out.parents[i] = parent_idx;
        }
    }
    ReadMeshMorphCatalog(ctx, mesh, out.morphs);
    return true;
}

bool ResolveLocalPlayerPair(const PluginContext& ctx, std::uintptr_t& out_char,
                            std::uintptr_t& out_mesh) noexcept {
    out_char = 0;
    out_mesh = 0;
    if (ctx.gworld_addr == 0) return false;
    std::uintptr_t world = 0, gi = 0, lps = 0, lp = 0, pc = 0;
    if (!ReadMem(ctx, ctx.gworld_addr, world) || world == 0) return false;
    if (!ReadPtrAt(ctx, world, ctx.layout.world_game_instance_offset, gi)) return false;
    if (!ReadPtrAt(ctx, gi, ctx.layout.game_instance_local_players_offset, lps)) return false;
    if (!ReadMem(ctx, lps, lp) || lp == 0) return false;
    if (!ReadPtrAt(ctx, lp, ctx.layout.local_player_controller_offset, pc)) return false;
    if (!ReadPtrAt(ctx, pc, ctx.layout.controller_pawn_offset, out_char)) return false;
    if (!ReadPtrAt(ctx, out_char, ctx.layout.character_mesh_offset, out_mesh)) return false;
    return out_char != 0 && out_mesh != 0;
}

// Walks USceneComponent::AttachParent up to 4 levels to resolve the owning character actor
// (captures modular outfits and LocalSkin/SkinChanger sub-meshes attached to the character).
std::uintptr_t ResolveOwnerActorForMesh(const PluginContext& ctx, const std::uintptr_t mesh_comp,
                                        const std::uintptr_t local_char) noexcept {
    std::uintptr_t outer = 0;
    if (ReadPtrAt(ctx, mesh_comp, ctx.layout.object_outer_offset, outer) && outer != 0) {
        if (outer == local_char) return local_char;
    }
    std::uintptr_t cur = mesh_comp;
    for (int depth = 0; depth < 4; ++depth) {
        std::uintptr_t parent = 0;
        if (!ReadPtrAt(ctx, cur, ctx.layout.mesh_attach_parent_offset, parent) || parent == 0 || parent == cur) {
            break;
        }
        std::uintptr_t p_outer = 0;
        if (ReadPtrAt(ctx, parent, ctx.layout.object_outer_offset, p_outer) && p_outer != 0) {
            if (p_outer == local_char) return local_char;
            if (outer == 0) outer = p_outer;
        }
        cur = parent;
    }
    return outer;
}

// Collects all skeletal/skinned mesh components owned by or attached to `actor` and also enumerates
// pickable characters in the world (single GObjects pass, throttled).
void ScanWorldMeshesAndCharacters(PluginContext& ctx, const std::uintptr_t local_char,
                                  const std::uintptr_t local_mesh,
                                  std::map<std::uintptr_t, std::vector<std::uintptr_t>>& actor_meshes,
                                  std::vector<TargetChoice>& out_choices) {
    actor_meshes.clear();
    out_choices.clear();
    if (local_char != 0 && local_mesh != 0) {
        actor_meshes[local_char].push_back(local_mesh);
        const std::string eng = ObjectNameOf(ctx, local_char);
        const std::string id = StripInstanceSuffix(eng);
        const std::string key = id.empty() ? std::string(uuepbs::kPlayerActor) : id;
        const std::string lbl = CleanActorDisplayName(eng) + " (Player)";
        out_choices.push_back({"auto", lbl, key, eng, id});
    }

    if (!RefreshGObjects(ctx)) return;
    const std::uint32_t total = std::min<std::uint32_t>(ctx.gobjects.count, 500000);
    std::set<std::uintptr_t> seen_actors;
    if (local_char != 0) seen_actors.insert(local_char);

    for (std::uint32_t i = 0; i < total; ++i) {
        std::uintptr_t obj = 0;
        if (!ReadGObjectAt(ctx, i, obj) || obj == 0) continue;
        const std::string cls = ClassNameOf(ctx, obj);
        if (cls.empty()) continue;

        if (cls.find("SkeletalMeshComponent") != std::string::npos ||
            cls.find("SkinnedMeshComponent") != std::string::npos) {
            const std::uint32_t bones = ReadMeshBoneCount(ctx, obj);
            if (bones < 4 || bones > kMaxBones) continue;

            const std::uintptr_t outer = ResolveOwnerActorForMesh(ctx, obj, local_char);
            if (outer == 0) continue;

            auto& vec = actor_meshes[outer];
            if (std::find(vec.begin(), vec.end(), obj) == vec.end() && vec.size() < 24) {
                vec.push_back(obj);
            }

            if (outer != local_char && !seen_actors.count(outer) && out_choices.size() < 96) {
                const std::string outer_cls = ClassNameOf(ctx, outer);
                if (outer_cls.find("Character") != std::string::npos ||
                    outer_cls.find("Pawn") != std::string::npos ||
                    outer_cls.find("NPC") != std::string::npos ||
                    outer_cls.find("Avatar") != std::string::npos) {
                    seen_actors.insert(outer);
                    const std::string eng = ObjectNameOf(ctx, outer);
                    const std::string key = HexAddr(outer);
                    out_choices.push_back({key, CleanActorDisplayName(eng), key, eng, StripInstanceSuffix(eng)});
                }
            }
        }
    }
}

void RegisterActorRigs(PluginContext& ctx, const std::string& actor_key, const std::string& label,
                       const std::string& engine_name, const std::string& pick_id,
                       const std::uintptr_t actor_addr, const std::uintptr_t preferred_primary,
                       const std::vector<std::uintptr_t>& meshes, const bool make_active) {
    uuepbs::Registry& reg = uuepbs::Registry::instance();
    const std::string identity = StripInstanceSuffix(engine_name);

    // Ensure every character (playable squad members & NPCs) has its own persistent CharacterMemory slot.
    if (!identity.empty() && actor_key != uuepbs::kPlayerActor) {
        reg.set_actor_identity(actor_key, identity);
        ctx.characters.restore(reg, actor_key, identity, label);
    }
    if (make_active) {
        reg.set_active_actor(actor_key, label, pick_id, engine_name);
    }

    // Build deduplicated mesh list and choose a single authoritative primary mesh for this actor:
    // prefer ACharacter::Mesh unless a modular body/outfit mesh on the same character carries more bones.
    std::vector<std::uintptr_t> unique_meshes;
    if (preferred_primary != 0 && ReadMeshBoneCount(ctx, preferred_primary) > 0) {
        unique_meshes.push_back(preferred_primary);
    }
    for (std::uintptr_t m : meshes) {
        if (m != 0 && std::find(unique_meshes.begin(), unique_meshes.end(), m) == unique_meshes.end() &&
            ReadMeshBoneCount(ctx, m) > 0) {
            unique_meshes.push_back(m);
        }
    }

    std::uintptr_t primary_mesh = unique_meshes.empty() ? 0 : unique_meshes.front();
    std::uint32_t primary_bones = primary_mesh != 0 ? ReadMeshBoneCount(ctx, primary_mesh) : 0;
    for (std::uintptr_t m : unique_meshes) {
        const std::uint32_t bc = ReadMeshBoneCount(ctx, m);
        if (bc > primary_bones) {
            primary_bones = bc;
            primary_mesh = m;
        }
    }

    std::vector<std::uintptr_t> ordered;
    if (primary_mesh != 0) ordered.push_back(primary_mesh);
    for (std::uintptr_t m : unique_meshes) {
        if (m != primary_mesh) ordered.push_back(m);
    }

    // Untrack any meshes previously registered under this actor_key that are no longer present
    // (e.g. after outfit swap, LocalSkin rebuild, or actor respawn).
    std::vector<std::uintptr_t> to_untrack;
    {
        std::lock_guard lk(ctx.state_lock);
        if (const auto prev_it = ctx.tracked_actors.find(actor_key); prev_it != ctx.tracked_actors.end()) {
            for (std::uintptr_t old_m : prev_it->second.meshes) {
                if (std::find(ordered.begin(), ordered.end(), old_m) == ordered.end()) {
                    to_untrack.push_back(old_m);
                }
            }
        }
    }
    for (std::uintptr_t dead_m : to_untrack) {
        reg.untrack(dead_m);
    }

    TrackedActorMeshes tracked;
    tracked.actor = actor_addr;
    tracked.actor_key = actor_key;
    tracked.label = label;
    tracked.engine_name = engine_name;
    tracked.identity = identity;
    tracked.primary_mesh = primary_mesh;

    std::set<std::string> seen_morphs;

    for (std::uintptr_t mesh : ordered) {
        const std::uint32_t bone_count = ReadMeshBoneCount(ctx, mesh);
        if (bone_count == 0) continue;
        std::uintptr_t asset = 0;
        ReadPtrAt(ctx, mesh, ctx.layout.mesh_skeletal_mesh_offset, asset);

        CachedRigData* cached = nullptr;
        {
            std::lock_guard lk(ctx.state_lock);
            auto it = ctx.rig_cache.find(mesh);
            if (it != ctx.rig_cache.end() && it->second.bone_count == bone_count &&
                it->second.asset == asset) {
                cached = &it->second;
            }
        }

        CachedRigData fresh;
        if (cached == nullptr) {
            if (!ReadSkeletonForMesh(ctx, mesh, fresh)) continue;
            std::lock_guard lk(ctx.state_lock);
            ctx.rig_cache[mesh] = fresh;
            cached = &ctx.rig_cache[mesh];
        }

        const bool is_primary = (mesh == primary_mesh);
        std::string comp_label = ObjectNameOf(ctx, mesh);
        if (asset != 0) {
            const std::string asset_name = ObjectNameOf(ctx, asset);
            if (!asset_name.empty()) comp_label = asset_name;
        }
        std::string msg;
        if (reg.track(mesh, comp_label, label, cached->names, cached->parents, is_primary, msg, actor_key)) {
            tracked.meshes.push_back(mesh);
            const auto report = uuepbs::hook::install_for(reinterpret_cast<void*>(mesh),
                                                          static_cast<std::int32_t>(bone_count));
            if (is_primary) {
                std::lock_guard lk(ctx.state_lock);
                ctx.status_note = report.message;
            }
        }
        for (const auto& m : cached->morphs) {
            tracked.morph_fnames[m.folded] = m.fname;
            if (seen_morphs.insert(m.folded).second) {
                tracked.morph_names.push_back(m.name);
            }
        }
    }

    if (make_active) {
        reg.set_morph_names(tracked.morph_names);
    }

    std::lock_guard lk(ctx.state_lock);
    ctx.tracked_actors[actor_key] = std::move(tracked);
    if (make_active) {
        ctx.current_choice = {pick_id, label, actor_key, engine_name, identity};
    }
}

void ApplyMorphTargetsGameThread(PluginContext& ctx) {
    uuepbs::Registry& reg = uuepbs::Registry::instance();
    std::uint64_t rev = 0;
    const auto books = reg.all_morphs(&rev);
    const auto now = Clock::now();
    if (rev == ctx.last_morph_rev && now - ctx.last_morph_apply_at < std::chrono::milliseconds(250)) {
        return;
    }
    ctx.last_morph_rev = rev;
    ctx.last_morph_apply_at = now;
    if (ctx.fn_set_morph_target == 0 && !EnsureCoreUFunctions(ctx)) return;

    std::map<std::string, TrackedActorMeshes> snapshot;
    {
        std::lock_guard lk(ctx.state_lock);
        snapshot = ctx.tracked_actors;
    }

    const bool applying = reg.applying();
    for (const auto& [actor_key, actor_info] : snapshot) {
        auto& prev = ctx.applied_morphs[actor_key];
        std::map<std::string, double> wanted;
        if (applying) {
            if (const auto it = books.find(actor_key); it != books.end()) {
                for (const auto& [folded, entry] : it->second) {
                    wanted[folded] = entry.weight;
                }
            }
        }

        // Clear morphs no longer overridden
        for (auto it = prev.begin(); it != prev.end();) {
            if (wanted.find(it->first) == wanted.end()) {
                if (const auto fit = actor_info.morph_fnames.find(it->first);
                    fit != actor_info.morph_fnames.end()) {
                    for (std::uintptr_t mesh : actor_info.meshes) {
                        CallSetMorphTarget(ctx, mesh, fit->second, 0.0f, true);
                    }
                }
                it = prev.erase(it);
            } else {
                ++it;
            }
        }

        // Apply active morph weights
        for (const auto& [folded, weight] : wanted) {
            const auto fit = actor_info.morph_fnames.find(folded);
            if (fit == actor_info.morph_fnames.end()) continue;
            for (std::uintptr_t mesh : actor_info.meshes) {
                CallSetMorphTarget(ctx, mesh, fit->second, static_cast<float>(weight), false);
            }
            prev[folded] = weight;
        }
    }
}

void PersistSessionIfDirty(PluginContext& ctx, const bool force_now = false) {
    if (!ctx.characters.ready()) return;
    const auto now = Clock::now();
    if (!force_now && now < ctx.next_session_save_at) return;
    ctx.next_session_save_at = now + std::chrono::seconds(1);

    uuepbs::Registry& reg = uuepbs::Registry::instance();
    ctx.characters.persist(reg, now, force_now ? std::chrono::seconds(0) : std::chrono::seconds(1));
    reg.set_remembered(ctx.characters.list());
}

void PollHotkeys(PluginContext& ctx) {
    if (!ForegroundBelongsToUs()) {
        ctx.prev_f6 = false;
        ctx.prev_f7 = false;
        uuepbs::Registry::instance().set_compare_held(false);
        return;
    }
    const bool f6 = (GetAsyncKeyState(VK_F6) & 0x8000) != 0;
    if (f6 && !ctx.prev_f6) {
        ctx.control_window_open = ctx.control_window_open ? 0 : 1;
    }
    ctx.prev_f6 = f6;

    const bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7 && !ctx.prev_f7) {
        ctx.rescan_requested.store(true, std::memory_order_release);
        ctx.refresh_list_requested.store(true, std::memory_order_release);
        ctx.panel.post_message(i18n::tr_key("ui.msg.rescanning", "Rescanning character & meshes (F7)..."));
    }
    ctx.prev_f7 = f7;

    const bool f8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    auto& reg = uuepbs::Registry::instance();
    reg.set_compare_held(f8);
}

// ---- AnomalyTargetSource ----------------------------------------------------

std::vector<TargetChoice> AnomalyTargetSource::targets() {
    std::lock_guard lk(m_ctx->state_lock);
    return m_ctx->candidates;
}

TargetChoice AnomalyTargetSource::current_target() {
    std::lock_guard lk(m_ctx->state_lock);
    return m_ctx->current_choice;
}

void AnomalyTargetSource::pick_target(const std::string& id) {
    {
        std::lock_guard lk(m_ctx->state_lock);
        m_ctx->picked_id = id.empty() ? "auto" : id;
    }
    m_ctx->rescan_requested.store(true, std::memory_order_release);
}

void AnomalyTargetSource::refresh_targets() {
    m_ctx->refresh_list_requested.store(true, std::memory_order_release);
    m_ctx->rescan_requested.store(true, std::memory_order_release);
}

void AnomalyTargetSource::relist_targets() {
    m_ctx->refresh_list_requested.store(true, std::memory_order_release);
}

void AnomalyTargetSource::request_rescan() {
    m_ctx->rescan_requested.store(true, std::memory_order_release);
    m_ctx->refresh_list_requested.store(true, std::memory_order_release);
}

std::string AnomalyTargetSource::write_diagnostics() {
    const fs::path diag_file = m_ctx->state_dir / L"diagnostics.txt";
    std::error_code ec;
    fs::create_directories(m_ctx->state_dir, ec);
    std::ofstream out(diag_file, std::ios::binary | std::ios::trunc);
    if (!out) return {};

    auto& reg = uuepbs::Registry::instance();
    const uintptr_t prim = reg.primary_component();
    const auto skel = reg.skeleton();
    out << "Body Module Lab (NEKONIKO) " << kDisplayVersion << "\n";
    out << "GWorld=" << HexAddr(m_ctx->gworld_addr) << " GObjects=" << HexAddr(m_ctx->gobjects_addr) << "\n";
    out << "Hook: " << uuepbs::hook::describe() << "\n";
    out << "Hook snippet: " << uuepbs::hook::profile_snippet() << "\n";
    if (prim != 0) {
        out << uuepbs::hook::diagnose(reinterpret_cast<void*>(prim),
                                      static_cast<std::int32_t>(skel.names.size()))
            << "\n";
    }
    out << "Auto Ground:\n" << reg.ground_report() << "\n";
    out << "Hand Contact:\n" << reg.hands_report() << "\n";
    out << "Active actor: " << reg.active_actor() << " (calls=" << anomaly_uuepbs::hook_bridge::total_calls()
        << ", writes=" << anomaly_uuepbs::hook_bridge::total_writes() << ")\n";
    out << "Tracked Rigs:\n";
    for (const auto& r : reg.rigs()) {
        out << "  actor=" << r.actor << " active=" << (r.active ? 1 : 0)
            << " primary=" << (r.primary ? 1 : 0) << " follows=" << (r.follows ? 1 : 0)
            << " stale=" << (r.stale ? 1 : 0) << " bones=" << r.bones
            << " frames=" << r.frames << " label=" << r.label << "\n";
    }
    // Dump resolved body groups + full bone list for effortless rig tuning
    {
        uuepbs::BoneDictionary dict;
        std::vector<uuepbs::UserGroup> user;
        std::string bstatus;
        uuepbs::BodyMapSource::instance().get(dict, user, bstatus);
        const auto bm = uuepbs::resolve_body_groups(skel.names, skel.parents, dict, user);
        out << "\nResolved Body Groups (" << bm.groups.size() << ", " << bstatus << "):\n";
        for (const auto& gb : bm.groups) {
            out << "  [" << gb.group.section << "] " << gb.group.title << " (" << gb.bones.size() << "):";
            for (const auto& b : gb.bones) out << " " << b;
            out << "\n";
        }
        out << "\nAll Skeleton Bones (" << skel.names.size() << "):\n";
        for (size_t i = 0; i < skel.names.size(); ++i) {
            out << "  [" << i << "] " << skel.names[i]
                << " (parent=" << (i < skel.parents.size() ? skel.parents[i] : -1) << ")\n";
        }
    }
    const std::string path_utf8 = uuepbs::path_to_utf8(diag_file);
    {
        std::lock_guard lk(m_ctx->state_lock);
        m_ctx->last_diag_path = path_utf8;
    }
    return path_utf8;
}

int AnomalyTargetSource::auto_ground() {
    std::lock_guard lk(m_ctx->state_lock);
    return m_ctx->auto_ground_on ? 1 : 0;
}

void AnomalyTargetSource::set_auto_ground(const bool on) {
    {
        std::lock_guard lk(m_ctx->state_lock);
        m_ctx->auto_ground_on = on;
    }
    auto g = uuepbs::Registry::instance().ground();
    g.enabled = on;
    uuepbs::Registry::instance().set_ground(g);
}

bool AnomalyTargetSource::hand_contact(uuepbs::HandOptions& out, bool& custom) {
    std::lock_guard lk(m_ctx->state_lock);
    out = m_ctx->hand_opts;
    custom = m_ctx->hand_custom;
    return true;
}

void AnomalyTargetSource::set_hand_contact(const uuepbs::HandOptions& o) {
    const auto clamped = uuepbs::hand_settings::clamp(o);
    {
        std::lock_guard lk(m_ctx->state_lock);
        m_ctx->hand_opts = clamped;
        m_ctx->hand_custom = true;
    }
    uuepbs::Registry::instance().set_hands(clamped, {});
}

void AnomalyTargetSource::reset_hand_contact() {
    uuepbs::HandOptions def{};
    {
        std::lock_guard lk(m_ctx->state_lock);
        m_ctx->hand_opts = def;
        m_ctx->hand_custom = false;
    }
    uuepbs::Registry::instance().set_hands(def, {});
}

std::string AnomalyTargetSource::identity_of(const std::string& key) {
    std::lock_guard lk(m_ctx->state_lock);
    const auto it = m_ctx->tracked_actors.find(key);
    return it != m_ctx->tracked_actors.end() ? it->second.identity : std::string();
}

std::string AnomalyTargetSource::status_note() {
    std::lock_guard lk(m_ctx->state_lock);
    return m_ctx->status_note;
}

std::string AnomalyTargetSource::last_diag_path() {
    std::lock_guard lk(m_ctx->state_lock);
    return m_ctx->last_diag_path;
}

std::string AnomalyTargetSource::state_dir_utf8() {
    return uuepbs::path_to_utf8(m_ctx->state_dir);
}

void AnomalyTargetSource::notify_dirty() {
    m_ctx->dirty_persist.store(true, std::memory_order_release);
}

// ---- Lifecycle & Signature Resolution ---------------------------------------

bool ResolveRipRel32(const PluginContext& ctx, const std::string_view pattern,
                     const std::uint32_t disp_offset, const std::uint32_t insn_size,
                     const std::int32_t addend, std::uintptr_t& out) noexcept {
    out = 0;
    if (ctx.signature == nullptr || ctx.signature->resolve == nullptr) return false;
    std::uintptr_t insn = 0;
    const auto st = ctx.signature->resolve(
        ctx.signature->user, anomaly::sdk::StringView(ctx.layout.module_name),
        anomaly::sdk::StringView(ctx.layout.section_name), anomaly::sdk::StringView(pattern), &insn);
    if (st.code != ANOMALY_STATUS_V1_OK || insn == 0) return false;
    std::int32_t disp = 0;
    if (!ReadMem(ctx, insn + disp_offset, disp)) return false;
    const std::intptr_t resolved =
        static_cast<std::intptr_t>(insn) + static_cast<std::intptr_t>(insn_size) + disp + addend;
    if (resolved <= 0) return false;
    out = static_cast<std::uintptr_t>(resolved);
    return true;
}

fs::path QueryPluginDirectory(const AnomalyCoreServiceV1* core) {
    if (core == nullptr || core->plugin_directory == nullptr) return {};
    std::array<char, 1024> buf{};
    std::size_t size = buf.size();
    const auto st = core->plugin_directory(core->user, buf.data(), &size);
    if (st.code == ANOMALY_STATUS_V1_OK && size > 1 && size <= buf.size()) {
        return uuepbs::path_from_utf8(std::string(buf.data(), size - 1));
    }
    return {};
}

AnomalyStatusV1 ANOMALY_CALL OnLoad(const AnomalyHostApiV1* host, void** out_ctx) {
    if (host == nullptr || out_ctx == nullptr) {
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    }
    auto ctx = std::make_unique<PluginContext>();
    ctx->host = host;

    const anomaly::sdk::Host h(host);
    ctx->core = h.Query<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID, ANOMALY_CORE_SERVICE_V1_VERSION).get();
    ctx->ui = h.Query<AnomalyUiServiceV1>(ANOMALY_UI_SERVICE_V1_ID, ANOMALY_UI_SERVICE_V1_VERSION).get();
    ctx->signature =
        h.Query<AnomalySignatureServiceV1>(ANOMALY_SIGNATURE_SERVICE_V1_ID, ANOMALY_SIGNATURE_SERVICE_V1_VERSION).get();
    ctx->hook = h.Query<AnomalyHookServiceV1>(ANOMALY_HOOK_SERVICE_V1_ID, ANOMALY_HOOK_SERVICE_V1_VERSION).get();
    ctx->framework =
        h.Query<AnomalyUe5FrameworkServiceV1>(ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID, ANOMALY_UE5_FRAMEWORK_SERVICE_V1_VERSION)
            .get();
    ctx->names = h.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID, 1).get();
    ctx->objects =
        h.Query<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID, ANOMALY_UE5_OBJECTS_SERVICE_V1_VERSION)
            .get();
    ctx->process_event =
        h.Query<AnomalyUe5ProcessEventServiceV1>(ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID,
                                                 ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_VERSION)
            .get();
    ctx->nte_player =
        h.Query<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID, ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION)
            .get();
    ctx->nte_actors =
        h.Query<AnomalyNteActorsServiceV1>(ANOMALY_NTE_ACTORS_SERVICE_V1_ID, ANOMALY_NTE_ACTORS_SERVICE_V1_VERSION)
            .get();
    ctx->localizer = anomaly::sdk::Localizer(host);

    if (ctx->core == nullptr || ctx->hook == nullptr || ctx->signature == nullptr ||
        ctx->objects == nullptr || ctx->names == nullptr) {
        return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {nullptr, 0}};
    }

    // Derive <RuntimeRoot>\state\plugins\nekoniko.body-module-lab\ (never write into plugin install dir).
    ctx->plugin_dir = QueryPluginDirectory(ctx->core);
    if (!ctx->plugin_dir.empty()) {
        ctx->runtime_root = ctx->plugin_dir.parent_path().parent_path();
    } else {
        ctx->runtime_root = fs::current_path();
    }
    ctx->state_dir = ctx->runtime_root / L"state" / L"plugins" / L"nekoniko.body-module-lab";
    if (!ctx->plugin_dir.empty()) {
        i18n::load_zh_catalog(ctx->plugin_dir / L"locales" / L"zh-CN.json");
    }
    ctx->presets_dir = ctx->state_dir / L"presets";
    ctx->bone_dict_file = ctx->state_dir / L"BoneDictionary.json";

    std::error_code ec;
    fs::create_directories(ctx->presets_dir / L"_characters", ec);

    // Load game offsets & signatures strictly from host-validated compatibility.profile.json.
    std::string profile_err;
    if (!LoadNativeLayout(h, ctx->layout, profile_err)) {
        LogWarn(*ctx, "[BodyModuleLab] Profile load failed: " + profile_err);
        ctx->status_note = "Profile load failed: " + profile_err;
    }

    // Migrate existing character saves/presets if upgrading from an earlier state directory.
    for (const wchar_t* prev_id : {L"nekoniko.uuepbs", L"custom.uuepbs"}) {
        const fs::path legacy_state = ctx->runtime_root / L"state" / L"plugins" / prev_id;
        if (!fs::exists(legacy_state, ec)) continue;
        const fs::path legacy_presets = legacy_state / L"presets";
        if (fs::exists(legacy_presets, ec)) {
            for (const auto& entry : fs::recursive_directory_iterator(legacy_presets, ec)) {
                if (!entry.is_regular_file(ec)) continue;
                const fs::path rel = fs::relative(entry.path(), legacy_presets, ec);
                if (rel.empty() || rel.filename() == L"_last_session.json") continue;
                const fs::path dst = ctx->presets_dir / rel;
                if (!fs::exists(dst, ec)) {
                    fs::create_directories(dst.parent_path(), ec);
                    fs::copy_file(entry.path(), dst, fs::copy_options::skip_existing, ec);
                }
            }
        }
        const fs::path legacy_lang = legacy_state / L"_language.txt";
        const fs::path new_lang = ctx->state_dir / L"_language.txt";
        if (fs::exists(legacy_lang, ec) && !fs::exists(new_lang, ec)) {
            fs::copy_file(legacy_lang, new_lang, fs::copy_options::skip_existing, ec);
        }
    }

    ctx->target_source = std::make_unique<AnomalyTargetSource>(ctx.get());
    *out_ctx = ctx.release();
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL OnStart(void* raw) {
    auto* ctx = static_cast<PluginContext*>(raw);
    if (ctx == nullptr) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};

    ctx->stopping.store(false, std::memory_order_release);
    anomaly_uuepbs::hook_bridge::bind_services(ctx->core, ctx->hook);
    anomaly_uuepbs::hook_bridge::set_preferred_buffers_offset(ctx->layout.mesh_component_space_buffer0_offset);
    anomaly_uuepbs::hook_bridge::set_force_update_field(ctx->layout.mesh_force_update_offset, ctx->layout.mesh_force_update_bit);

    auto& reg = uuepbs::Registry::instance();
    reg.set_safe_reader(&uuepbs::hook::safe_read);
    reg.set_enabled(true);
    {
        uuepbs::GroundOptions g{};
        g.enabled = true;
        reg.set_ground(g);
    }
    reg.set_hands(ctx->hand_opts, {});

    // Initialize bilingual UI language (follows Anomaly locale by default, saved in state).
    const std::string host_locale = ctx->localizer.Locale();
    const bool default_zh = host_locale.rfind("zh", 0) == 0 || host_locale.rfind("ZH", 0) == 0;
    i18n::init_lang_file(ctx->state_dir / L"_language.txt",
                         default_zh ? i18n::Lang::Zh : i18n::Lang::En);

    // Load enhanced NTE BoneDictionary (auto-upgrades state file if older revision; user can freely edit).
    {
        std::string text;
        if (fs::exists(ctx->bone_dict_file)) {
            std::ifstream in(ctx->bone_dict_file, std::ios::binary);
            if (in) {
                std::ostringstream ss;
                ss << in.rdbuf();
                text = ss.str();
            }
        }
        if (text.empty() || text.find(kNteBoneDictMarker) == std::string::npos) {
            std::ofstream out(ctx->bone_dict_file, std::ios::binary | std::ios::trunc);
            if (out) out << NteBoneDictionaryJson();
            text = NteBoneDictionaryJson();
        }
        uuepbs::BoneDictionary dict;
        std::string dict_msg;
        if (!text.empty() && uuepbs::BoneDictionary::parse(text, dict, dict_msg)) {
            uuepbs::BodyMapSource::instance().set(std::move(dict), {}, "NTE BoneDictionary.json (" + dict_msg + ")");
        } else if (uuepbs::BoneDictionary::parse(NteBoneDictionaryJson(), dict, dict_msg)) {
            uuepbs::BodyMapSource::instance().set(std::move(dict), {}, "NTE built-in (" + dict_msg + ")");
        } else {
            uuepbs::BodyMapSource::instance().set(uuepbs::BoneDictionary::builtin(), {}, "built-in fallback");
        }
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (GetFileAttributesExW(ctx->bone_dict_file.c_str(), GetFileExInfoStandard, &attr)) {
            ctx->bone_dict_stamp =
                ((static_cast<std::uint64_t>(attr.ftLastWriteTime.dwHighDateTime) << 32) |
                 attr.ftLastWriteTime.dwLowDateTime) ^
                attr.nFileSizeLow;
        }
    }
    {
        uuepbs::MorphProfile mp;
        mp.exclude = {"*_corrective*", "*Correct*"};
        mp.auto_groups = true;
        uuepbs::MorphProfileSource::instance().set(std::move(mp), "default");
    }

    ctx->shelf.set_folder(ctx->presets_dir);
    ctx->characters.set_folder(ctx->presets_dir / L"_characters");
    ctx->characters.set_log([ctx](const std::string& line) { LogInfo(*ctx, "[BodyModuleLab] " + line); });
    uuepbs::CharacterNames::instance().set_file(ctx->presets_dir / L"_characters" / L"_names.txt");
    reg.set_remembered(ctx->characters.list());

    // Resolve signatures in Lifecycle domain from loaded profile (required by Anomaly contract).
    bool ok_gw = false;
    bool ok_go = false;
    if (ctx->layout.loaded) {
        ok_gw = ResolveRipRel32(*ctx, ctx->layout.gworld.pattern, ctx->layout.gworld.disp_offset,
                                ctx->layout.gworld.insn_size, 0, ctx->gworld_addr);
        ok_go = ResolveRipRel32(*ctx, ctx->layout.gobjects.pattern, ctx->layout.gobjects.disp_offset,
                                ctx->layout.gobjects.insn_size, ctx->layout.gobjects_addend, ctx->gobjects_addr);
    }
    if (!ok_gw || !ok_go) {
        std::lock_guard lk(ctx->state_lock);
        ctx->status_note = std::string("Signature resolution incomplete: GWorld=") +
                           (ok_gw ? "ok" : "missing") + " GObjects=" + (ok_go ? "ok" : "missing");
        LogWarn(*ctx, "[BodyModuleLab] " + ctx->status_note);
    } else {
        LogInfo(*ctx, "[BodyModuleLab] Resolved GWorld=" + HexAddr(ctx->gworld_addr) +
                          " GObjects=" + HexAddr(ctx->gobjects_addr));
    }

    // Configure in-game native Anomaly UI panel (replaces external desktop window).
    ctx->panel.configure(&ctx->shelf, ctx->target_source.get(), kDisplayVersion, std::string(kPluginAuthor));

    ctx->rescan_requested.store(true, std::memory_order_release);
    ctx->refresh_list_requested.store(true, std::memory_order_release);
    ctx->started.store(true, std::memory_order_release);
    LogInfo(*ctx, "[BodyModuleLab] Started (state=" + uuepbs::path_to_utf8(ctx->state_dir) + ")");
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL OnStop(void* raw, const uint32_t /*deadline_ms*/) {
    auto* ctx = static_cast<PluginContext*>(raw);
    if (ctx == nullptr) return anomaly::sdk::Ok();

    ctx->stopping.store(true, std::memory_order_release);
    ctx->started.store(false, std::memory_order_release);

    // Save every edited character's settings immediately before tearing down
    PersistSessionIfDirty(*ctx, true);

    uuepbs::hook::remove();
    uuepbs::Registry::instance().untrack_all();
    anomaly_uuepbs::hook_bridge::unbind_services();

    LogInfo(*ctx, "[BodyModuleLab] Stopped cleanly");
    return anomaly::sdk::Ok();
}

void ANOMALY_CALL OnUnload(void* raw) {
    auto* ctx = static_cast<PluginContext*>(raw);
    delete ctx;
}

void ANOMALY_CALL OnUpdate(void* raw, const double /*delta_seconds*/) {
    auto* ctx = static_cast<PluginContext*>(raw);
    if (ctx == nullptr || !ctx->started.load(std::memory_order_acquire) ||
        ctx->stopping.load(std::memory_order_acquire)) {
        return;
    }

    PollHotkeys(*ctx);

    auto& reg = uuepbs::Registry::instance();
    if (reg.take_rescan_request()) {
        ctx->rescan_requested.store(true, std::memory_order_release);
    }

    const auto now = Clock::now();
    if (now >= ctx->next_dict_check_at) {
        ctx->next_dict_check_at = now + std::chrono::seconds(2);
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (!ctx->bone_dict_file.empty() &&
            GetFileAttributesExW(ctx->bone_dict_file.c_str(), GetFileExInfoStandard, &attr)) {
            const std::uint64_t stamp =
                ((static_cast<std::uint64_t>(attr.ftLastWriteTime.dwHighDateTime) << 32) |
                 attr.ftLastWriteTime.dwLowDateTime) ^
                attr.nFileSizeLow;
            if (stamp != ctx->bone_dict_stamp) {
                ctx->bone_dict_stamp = stamp;
                std::ifstream in(ctx->bone_dict_file, std::ios::binary);
                if (in) {
                    std::ostringstream ss;
                    ss << in.rdbuf();
                    uuepbs::BoneDictionary dict;
                    std::string dict_msg;
                    if (uuepbs::BoneDictionary::parse(ss.str(), dict, dict_msg)) {
                        uuepbs::BodyMapSource::instance().set(std::move(dict), {}, "NTE BoneDictionary.json (" + dict_msg + ")");
                        LogInfo(*ctx, "[BodyModuleLab] Hot-reloaded BoneDictionary.json");
                    }
                }
            }
        }
    }
    if (now >= ctx->next_watchdog_at) {
        ctx->next_watchdog_at = now + std::chrono::seconds(2);
        const std::string wd = uuepbs::hook::watchdog();
        if (!wd.empty()) {
            LogInfo(*ctx, "[BodyModuleLab] " + wd);
            {
                std::lock_guard lk(ctx->state_lock);
                ctx->status_note = wd;
            }
            if (wd.find("confirmed") != std::string::npos && ctx->target_source) {
                ctx->target_source->write_diagnostics();
            }
        }
    }

    const bool want_scan = ctx->rescan_requested.exchange(false, std::memory_order_acq_rel) || now >= ctx->next_scan_at;
    if (want_scan && ctx->gworld_addr != 0 && ctx->gobjects_addr != 0) {
        ctx->next_scan_at = now + std::chrono::milliseconds(1500);

        std::uintptr_t local_char = 0, local_mesh = 0;
        const bool has_player = ResolveLocalPlayerPair(*ctx, local_char, local_mesh);

        std::string player_eng;
        std::string player_id;
        std::string player_key;
        if (has_player) {
            player_eng = ObjectNameOf(*ctx, local_char);
            player_id = StripInstanceSuffix(player_eng);
            player_key = player_id.empty() ? std::string(uuepbs::kPlayerActor) : player_id;
        }

        // Detect playable squad character swap immediately -> persist previous character & force full mesh scan
        bool player_swapped = false;
        if (has_player) {
            std::lock_guard lk(ctx->state_lock);
            if (ctx->active_player_key != player_key) {
                player_swapped = !ctx->active_player_key.empty();
                ctx->active_player_key = player_key;
            }
        }
        if (player_swapped) {
            PersistSessionIfDirty(*ctx, true);
        }

        const bool full_scan =
            player_swapped || ctx->refresh_list_requested.exchange(false, std::memory_order_acq_rel) ||
            now >= ctx->next_npc_scan_at;
        std::map<std::uintptr_t, std::vector<std::uintptr_t>> actor_meshes;
        std::vector<TargetChoice> choices;
        if (full_scan) {
            ctx->next_npc_scan_at = now + std::chrono::seconds(4);
            ScanWorldMeshesAndCharacters(*ctx, local_char, local_mesh, actor_meshes, choices);
            std::lock_guard lk(ctx->state_lock);
            ctx->candidates = std::move(choices);
        } else if (has_player) {
            actor_meshes[local_char].push_back(local_mesh);
            // Keep previously known extra meshes for this exact character actor
            std::lock_guard lk(ctx->state_lock);
            if (const auto it = ctx->tracked_actors.find(player_key);
                it != ctx->tracked_actors.end() && it->second.actor == local_char) {
                for (std::uintptr_t m : it->second.meshes) {
                    if (m != local_mesh && ReadMeshBoneCount(*ctx, m) > 0) {
                        actor_meshes[local_char].push_back(m);
                    }
                }
            }
        }

        // Prune any dead/destroyed tracked components globally so stale actors never pile up
        if (full_scan) {
            for (std::uintptr_t comp : reg.tracked_components()) {
                if (ReadMeshBoneCount(*ctx, comp) == 0) {
                    reg.untrack(comp);
                }
            }
        }

        std::string picked;
        {
            std::lock_guard lk(ctx->state_lock);
            picked = ctx->picked_id;
        }

        // Always keep current controlled character tracked under its OWN unique actor_key
        if (has_player) {
            const std::string lbl = CleanActorDisplayName(player_eng) + " (Player)";
            const bool active = (picked.empty() || picked == "auto");
            RegisterActorRigs(*ctx, player_key, lbl, player_eng, "auto", local_char, local_mesh,
                              actor_meshes[local_char], active);
            if (active && ctx->last_auto_diag_key != player_key && ctx->target_source) {
                ctx->last_auto_diag_key = player_key;
                ctx->target_source->write_diagnostics();
            }
        }

        // If user picked an NPC, track it under its own actor_key and make it active
        if (!picked.empty() && picked != "auto") {
            const std::uintptr_t npc_addr = static_cast<std::uintptr_t>(std::strtoull(picked.c_str(), nullptr, 16));
            if (npc_addr != 0) {
                std::uintptr_t npc_mesh = 0;
                ReadPtrAt(*ctx, npc_addr, ctx->layout.character_mesh_offset, npc_mesh);
                auto meshes = actor_meshes[npc_addr];
                if (npc_mesh == 0 && !meshes.empty()) npc_mesh = meshes.front();
                if (npc_mesh != 0) {
                    const std::string eng = ObjectNameOf(*ctx, npc_addr);
                    const std::string lbl = CleanActorDisplayName(eng);
                    RegisterActorRigs(*ctx, picked, lbl, eng, picked, npc_addr, npc_mesh, meshes, true);
                }
            }
        }
    }

    ApplyMorphTargetsGameThread(*ctx);
    const bool force_save = ctx->dirty_persist.exchange(false, std::memory_order_acq_rel);
    PersistSessionIfDirty(*ctx, force_save);
}

void ANOMALY_CALL OnDraw(void* raw, const AnomalyUiServiceV1* ui) {
    auto* ctx = static_cast<PluginContext*>(raw);
    if (ctx == nullptr || ui == nullptr) return;
    ctx->panel.draw(ui, ctx->localizer, &ctx->control_window_open);
}

}  // namespace
}  // namespace body_module_lab

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* d) {
    if (d == nullptr || d->struct_size < sizeof(AnomalyPluginDescriptorV1)) {
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    }
    d->api_major = ANOMALY_PLUGIN_API_V1_MAJOR;
    d->api_minor = ANOMALY_PLUGIN_API_V1_MINOR;
    d->id = anomaly::sdk::StringView(body_module_lab::kPluginId);
    d->name = anomaly::sdk::StringView(body_module_lab::kPluginName);
    d->author = anomaly::sdk::StringView(body_module_lab::kPluginAuthor);
    d->version = anomaly::sdk::StringView(body_module_lab::kPluginVersion);
    d->on_load = &body_module_lab::OnLoad;
    d->on_start = &body_module_lab::OnStart;
    d->on_stop = &body_module_lab::OnStop;
    d->on_unload = &body_module_lab::OnUnload;
    d->on_update = &body_module_lab::OnUpdate;
    d->on_draw = &body_module_lab::OnDraw;
    d->on_overlay = nullptr;
    return anomaly::sdk::Ok();
}
