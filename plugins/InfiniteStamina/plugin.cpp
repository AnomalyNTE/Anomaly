// Derived from Anomaly InfiniteStamina 1.5.0. Keep the existing gameplay
// contract, but discover late movement attributes and protect their lifetime.
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace infinite_stamina {
using namespace anomaly::sdk;
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;

constexpr std::string_view kPluginId = "anomaly.infinite-stamina";
constexpr std::string_view kPluginName = "Infinite Stamina";
constexpr std::string_view kPluginAuthor = "NEKONIKO";
constexpr std::string_view kPluginVersion = "1.7.0";
constexpr std::string_view kProfileFile = "compatibility.profile.json";
constexpr std::string_view kProfileContract = "infinite-stamina-v2";
constexpr std::uint8_t kSprintGait = 3;
constexpr float kShinkuSpeedCleanupThreshold = 900.0f;
constexpr float kShinkuSpeedCleanupTarget = 700.0f;

// Only engine reflection and unreflected container offsets are versioned in the profile.
// Gameplay properties are resolved by UE reflection name and type.
struct Layout {
    std::uint32_t object_class{}, object_name{}, super{}, properties{}, struct_size{};
    std::uint32_t field_class{}, field_class_name{}, field_next{}, field_name{};
    std::uint32_t array_dim{}, element_size{}, property_offset{};
    std::uint32_t bool_byte_offset{}, bool_byte_mask{};
    std::uint32_t object_index{}, object_outer{}, children{}, ufield_next{};
    std::uint32_t function_num_parms{}, function_parms_size{}, function_return_offset{};
    std::uint32_t array_num{};
    std::uint32_t attribute_base_value{}, attribute_current_value{}, attribute_data_size{};
};

Layout ParseLayout(const Profile& profile) {
    Layout layout{
        profile.Value("objectClass", 4096, alignof(Address)),
        profile.Value("objectName", 4096, 4),
        profile.Value("structSuper", 4096, alignof(Address)),
        profile.Value("structProperties", 4096, alignof(Address)),
        profile.Value("structSize", 4096, 4),
        profile.Value("fieldClass", 4096, alignof(Address)),
        profile.Value("fieldClassName", 4096, 4),
        profile.Value("fieldNext", 4096, alignof(Address)),
        profile.Value("fieldName", 4096, 4),
        profile.Value("propertyArrayDim", 4096, 4),
        profile.Value("propertyElementSize", 4096, 4),
        profile.Value("propertyOffset", 4096, 4),
        profile.Value("boolByteOffset", 4096),
        profile.Value("boolByteMask", 4096),
        profile.Value("objectInternalIndex", 4096, 4),
        profile.Value("objectOuter", 4096, alignof(Address)),
        profile.Value("structChildren", 4096, alignof(Address)),
        profile.Value("ufieldNext", 4096, alignof(Address)),
        profile.Value("functionNumParms", 4096),
        profile.Value("functionParmsSize", 4096, 2),
        profile.Value("functionReturnOffset", 4096, 2),
        profile.Value("arrayNum", 64, 4),
        profile.Value("attributeBaseValue", 64, 4),
        profile.Value("attributeCurrentValue", 64, 4),
        profile.Value("attributeDataSize", 64, 4),
    };
    if (layout.attribute_data_size < sizeof(float) * 2 ||
        layout.attribute_base_value > layout.attribute_data_size - sizeof(float) ||
        layout.attribute_current_value > layout.attribute_data_size - sizeof(float) ||
        layout.attribute_base_value == layout.attribute_current_value) {
        throw std::runtime_error("invalid gameplay attribute data layout");
    }
    return layout;
}

struct NativeTargets {
    Address no_drain_site{};
    std::array<std::uint8_t, 6> no_drain_replacement{};
    std::uint32_t no_drain_strength_disp{};
    bool no_drain_ready{};

    Address show_strength_bar{};

    Address shinku_state_setter{};
    std::uint32_t shinku_state_offset{};

    Address buff_remove{};
    std::uint32_t buff_elem_def_offset{};
    std::uint32_t buff_container_owner_offset{};

    Address update_tag_map{};
    std::uint32_t effect_granted_tags_offset{};
};

struct ManagedHook {
    Handle handle{};
    std::atomic<Address> original{0};
};

class HookLease final {
public:
    HookLease(const AnomalyHookServiceV1* hooks, Handle hook) noexcept : hooks_(hooks) {
        if (hooks_ && hooks_->begin_callback && hook.id != 0) {
            active_ = Succeeded(hooks_->begin_callback(hooks_->user, hook, &lease_)) && lease_.id != 0;
        }
    }
    ~HookLease() {
        if (active_ && hooks_ && hooks_->end_callback && lease_.id != 0) {
            static_cast<void>(hooks_->end_callback(hooks_->user, lease_));
        }
    }
    HookLease(const HookLease&) = delete;
    HookLease& operator=(const HookLease&) = delete;
    explicit operator bool() const noexcept { return active_; }

private:
    const AnomalyHookServiceV1* hooks_{};
    Handle lease_{};
    bool active_{};
};

struct LiveObject {
    Address address{};
    Address object_class{};
    Handle handle{};
};

struct BoolField {
    std::int32_t offset{};
    std::uint8_t byte_offset{};
    std::uint8_t byte_mask{};
    explicit operator bool() const noexcept { return offset > 0 && byte_mask != 0; }
};

struct PawnBindings {
    Address object_class{};
    std::int32_t player_state{};
    std::int32_t controller{};
    std::int32_t mesh{};
    std::int32_t character_movement{};
    std::int32_t custom_logic_list{};
    std::int32_t gait{};
    std::int32_t display_id{};
};

struct StateBindings {
    Address object_class{};
    std::int32_t strength_current{};
    std::int32_t strength_max{};
};

struct ControllerBindings {
    Address object_class{};
    std::int32_t strength_bar_comp{};
};

struct WidgetCompBindings {
    Address object_class{};
    std::int32_t widget{};
};

struct WidgetBindings {
    Address object_class{};
    std::int32_t visibility{};
};

struct MovementBindings {
    Address object_class{};
    std::int32_t max_walk_speed{};
};

struct MeshBindings {
    Address object_class{};
    std::int32_t anim_script_instance{};
};

struct AnimBindings {
    Address object_class{};
    std::int32_t gait{};
    BoolField press_move{};
};

struct EfficiencyEntry {
    LiveObject owner{};
    Address attr_address{};
    std::int32_t base_offset{};
    std::int32_t current_offset{};
    float original_base{};
    float original_current{};
    bool owns_base{}, owns_current{}, active{};
};

struct FieldMemo {
    Address cls{};
    std::string_view name;
    std::int32_t offset{};
    std::uint64_t retry{};
};

struct FlightObservation {
    bool heiyu{}, identified{}, sampled{}, unavailable{};
    bool nixia{};
    std::string character_id;
    std::uint32_t display_index{};
    std::uint64_t lookup_ms{}, sample_ms{}, window_ms{}, last_skill_mask{};
    std::uint64_t frames{}, spent{}, refilled{}, readback_failures{}, sample_count{};
    float minimum{}, last_max{};
    bool event_ready{};
    std::uint64_t cursor{}, log_window{};
    unsigned reports{};
};

// Purely observational; no service handles, object addresses or game state.
struct StaminaObservation {
    std::uint64_t until{}, pending_ms{}, samples{}, below{}, confirmed{};
    std::uint64_t next_full{}, next_below{}, gaps{};
    float minimum{}, cap{}, last{}, first_before{}, first_after{}, first_next{};
    bool pending{}, first_read{}, first_paired{};
};

struct FullStrengthLock {
    LiveObject pawn{}, state{}, notify_current{}, notify_max{};
    std::int32_t current{}, maximum{}, display{};
    std::uint32_t display_index{};
    std::uint64_t next_lookup{}, calls{}, writes{}, failures{};
    bool logged{};
    std::array<char,32> role_id{};
};

struct SprintIntent {
    bool active{};
    std::uint64_t last_ms{};
};

struct RageObjectRef {
    Address address{};
    std::int32_t internal_index{-1};
    std::uint32_t name_id{};
    Handle handle{};
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : localizer(api) {}
    const AnomalyHostApiV1* host{};
    const AnomalyNteSkillsServiceV1* skills{};
    const AnomalyNteCombatServiceV1* combat{};
    Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyInputServiceV1* input{};
    const AnomalyHookServiceV1* hooks{};
    const AnomalyPatchServiceV1* patches{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5ProcessEventServiceV1* events{};
    const AnomalyNtePlayerServiceV1* player{};

    Layout layout{};
    NativeTargets targets{};

    Handle stop_cleanup{};
    Handle no_drain_patch{};
    ManagedHook show_bar_hook{};
    ManagedHook shinku_setter_hook{};
    ManagedHook buff_remove_hook{};

    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};

    // Shared between Game thread and native detours.
    std::atomic<Address> hud_target_widget{0};
    std::atomic<unsigned> hud_blocked_count{0};
    std::atomic<bool> shinku_block{false};
    std::atomic<bool> q_ultra_held{false};
    std::atomic<Address> active_logic_addr{0};
    std::atomic<bool> shinku_preserved{false};

    // Guarded by rage_ref_mutex when written in HookBuffRemove and read on Game thread.
    std::mutex rage_ref_mutex;
    RageObjectRef rage_def_ref{};
    RageObjectRef rage_asc_ref{};

    // Game thread only. Cached reflected class metadata (never unvalidated instance pointers).
    Handle get_pawn{};
    PawnBindings pawn_bindings{};
    StateBindings state_bindings{};
    ControllerBindings controller_bindings{};
    WidgetCompBindings widget_comp_bindings{};
    WidgetBindings widget_bindings{};
    MovementBindings movement_bindings{};
    MeshBindings mesh_bindings{};
    AnimBindings anim_bindings{};

    std::string_view last_status;
    std::uint32_t last_code{};
    bool update_reported{};

    // Efficiency lock state (Game thread only, validated by ObjectHandle).
    LiveObject eff_pawn{};
    LiveObject eff_state{};
    std::array<EfficiencyEntry, 64> eff_entries{};
    std::array<FieldMemo, 96> field_cache{};
    std::size_t field_next{};
    std::uint64_t next_attributes{}, next_hud{}, next_logic{}, retry_pawn{}, retry_state{};
    std::uint64_t discovery_count{}, value_writes{}, restores{}, write_failures{}, skill_retry{};
    FlightObservation flight{};
    StaminaObservation meter{};
    FullStrengthLock full_lock{};
    Handle full_lock_subscription{};
    std::atomic<bool> full_lock_event_busy{false};
    bool full_reported{};
    int eff_count{};
    bool eff_missing_logged{};
    bool eff_found_logged{};

    // HUD stamina bar fallback state (Game thread only).
    Handle hud_set_vis{};
    Address hud_last_widget{};
    bool hud_lookup_failed{};
    bool hud_ok_logged{};
    bool hud_collapsed{};
    std::uint64_t hud_last_ms{};
    std::uint64_t hud_lookup_retry_ms{};
    unsigned hud_hides{};

    // Shinku sprint-only hold state (Game thread only).
    bool prev_hold{};
    std::uint64_t off_clean_until_ms{};
    SprintIntent sprint_intent{};

    // Last observed Shinku logic object for StopCleanup (validated by ObjectHandle).
    LiveObject last_logic{};

    // Foreground focus cache (Game thread only).
    std::uint64_t focus_check_ms{};
    bool game_focused{};
};

static std::atomic<Context*> g_active_context{nullptr};

std::uint64_t NowMs() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

template<class T>
const T* QueryService(Host host, const char* id) noexcept {
    const auto* service = host.Query<T>(id).get();
    return service && service->struct_size >= sizeof(T) ? service : nullptr;
}

template<class T>
bool Read(const Context& c, Address address, T& value) noexcept {
    return address && c.core && c.core->read_memory &&
           Succeeded(c.core->read_memory(c.core->user, address,
               {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}

template<class T>
bool Write(const Context& c, Address address, T value) noexcept {
    return address && c.core && c.core->write_memory &&
           Succeeded(c.core->write_memory(c.core->user, address,
               {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}

Address Pointer(const Context& c, Address address) noexcept {
    Address value{};
    return Read(c, address, value) ? value : 0;
}

void LogMessage(const Context& c, std::uint32_t level, std::string_view text) noexcept {
    if (c.core && c.core->log) {
        c.core->log(c.core->user, level, StringView(text));
    }
}

std::string Name(const Context& c, Address address) {
    std::uint32_t id{};
    std::array<char, 256> text{};
    std::size_t size = text.size();
    if (!Read(c, address, id) || !c.names || !c.names->resolve_utf8 ||
        !Succeeded(c.names->resolve_utf8(c.names->user, id, text.data(), &size)) ||
        size < 2 || size > text.size()) {
        return {};
    }
    return {text.data(), size - 1};
}

// Allocation-free name check for native detours, with the name read into a stack buffer.
bool NameContains(const Context& c, Address object, std::string_view needle) noexcept {
    if (!object || !c.names || !c.names->resolve_utf8) return false;
    std::uint32_t id{};
    std::array<char, 256> text{};
    std::size_t size = text.size();
    if (!Read(c, object + c.layout.object_name, id) ||
        !Succeeded(c.names->resolve_utf8(c.names->user, id, text.data(), &size)) ||
        size < 2 || size > text.size()) {
        return false;
    }
    const std::string_view name(text.data(), size - 1);
    return name.find(needle) != std::string_view::npos;
}

Address FindClass(const Context& c, Address type, std::string_view name) {
    for (unsigned depth = 0; type && depth < 64; ++depth) {
        if (Name(c, type + c.layout.object_name) == name) return type;
        type = Pointer(c, type + c.layout.super);
    }
    return 0;
}

// snapshot_at supplies a real registry handle, including generation and serial.
// Never fabricate a UObject handle from a borrowed address.
Handle ObjectHandle(const Context& c, Address object) noexcept {
    if (!object || !c.objects || !c.objects->snapshot_at) return {};
    std::int32_t index{};
    std::uint32_t name{};
    AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
    if (!Read(c, object + c.layout.object_index, index) || index < 0 ||
        !Read(c, object + c.layout.object_name, name) ||
        !Succeeded(c.objects->snapshot_at(c.objects->user, static_cast<std::uint32_t>(index), &snapshot)) ||
        snapshot.name_id != name) {
        return {};
    }
    return snapshot.handle;
}

LiveObject CaptureLiveObject(const Context& c, Address address) noexcept {
    if (!address) return {};
    const Address cls = Pointer(c, address + c.layout.object_class);
    if (!cls) return {};
    const Handle handle = ObjectHandle(c, address);
    if (!handle.id) return {};
    return {address, cls, handle};
}

bool SameLiveObject(const LiveObject& a, const LiveObject& b) noexcept {
    return a.address != 0 && a.address == b.address && a.object_class == b.object_class &&
           a.handle.id != 0 && a.handle.id == b.handle.id &&
           a.handle.generation == b.handle.generation;
}

bool IsLiveObject(const Context& c, const LiveObject& obj) noexcept {
    if (!obj.address || !obj.object_class || !obj.handle.id) return false;
    if (c.objects && c.objects->snapshot_by_handle) {
        AnomalyUe5ObjectSnapshotV1 snap{sizeof(snap)};
        if (!Succeeded(c.objects->snapshot_by_handle(c.objects->user, obj.handle, &snap))) {
            return false;
        }
    }
    const Handle current = ObjectHandle(c, obj.address);
    if (current.id != obj.handle.id || current.generation != obj.handle.generation) {
        return false;
    }
    return Pointer(c, obj.address + c.layout.object_class) == obj.object_class;
}

bool ValidateRageRef(const Context& c, const RageObjectRef& ref) noexcept {
    if (!ref.address || ref.internal_index < 0 || !ref.handle.id ||
        !c.objects || !c.objects->snapshot_at) return false;
    std::int32_t index{};
    std::uint32_t name{};
    if (!Read(c, ref.address + c.layout.object_index, index) || index != ref.internal_index ||
        !Read(c, ref.address + c.layout.object_name, name) || name != ref.name_id) {
        return false;
    }
    AnomalyUe5ObjectSnapshotV1 snap{sizeof(snap)};
    return Succeeded(c.objects->snapshot_at(
               c.objects->user, static_cast<std::uint32_t>(index), &snap)) &&
           snap.name_id == ref.name_id && snap.handle.id == ref.handle.id &&
           snap.handle.generation == ref.handle.generation;
}

// Validate declared owner, scalar dimension, field class, alignment and owner size.
std::int32_t Property(const Context& c, Address owner, std::string_view name,
                      std::string_view field_type, std::int32_t size) {
    if (!owner || size <= 0) return 0;
    std::int32_t owner_size{};
    if (!Read(c, owner + c.layout.struct_size, owner_size) || owner_size <= size ||
        owner_size > 1024 * 1024) {
        return 0;
    }
    Address field = Pointer(c, owner + c.layout.properties);
    for (unsigned count = 0; field && count < 4096; ++count) {
        if (Name(c, field + c.layout.field_name) == name) {
            const Address type = Pointer(c, field + c.layout.field_class);
            std::int32_t dimension{}, element{}, offset{};
            if (!type || Name(c, type + c.layout.field_class_name) != field_type ||
                !Read(c, field + c.layout.array_dim, dimension) || dimension != 1 ||
                !Read(c, field + c.layout.element_size, element) || element != size ||
                !Read(c, field + c.layout.property_offset, offset) || offset <= 0 ||
                offset > owner_size - size) {
                return 0;
            }
            const auto alignment = field_type == "NameProperty" ? 4 : size;
            if ((size == 2 || size == 4 || size == 8) && (offset % alignment != 0)) {
                return 0;
            }
            return offset;
        }
        field = Pointer(c, field + c.layout.field_next);
    }
    return 0;
}

std::int32_t PropInChain(const Context& c, Address owner, std::string_view name,
                         std::string_view field_type, std::int32_t size) {
    for (unsigned depth = 0; owner && depth < 64; ++depth) {
        const auto off = Property(c, owner, name, field_type, size);
        if (off > 0) return off;
        owner = Pointer(c, owner + c.layout.super);
    }
    return 0;
}

std::int32_t EnumOrBytePropInChain(const Context& c, Address owner, std::string_view name) {
    const auto enum_off = PropInChain(c, owner, name, "EnumProperty", 1);
    if (enum_off > 0) return enum_off;
    return PropInChain(c, owner, name, "ByteProperty", 1);
}

BoolField BoolPropInChain(const Context& c, Address owner, std::string_view name) {
    for (unsigned depth = 0; owner && depth < 64; ++depth) {
        std::int32_t owner_size{};
        if (!Read(c, owner + c.layout.struct_size, owner_size) || owner_size <= 0 ||
            owner_size > 1024 * 1024) {
            return {};
        }
        Address field = Pointer(c, owner + c.layout.properties);
        for (unsigned count = 0; field && count < 4096; ++count) {
            if (Name(c, field + c.layout.field_name) == name) {
                const Address type = Pointer(c, field + c.layout.field_class);
                std::int32_t dimension{}, element{}, offset{};
                std::uint8_t byte_offset{}, byte_mask{};
                if (!type || Name(c, type + c.layout.field_class_name) != "BoolProperty" ||
                    !Read(c, field + c.layout.array_dim, dimension) || dimension != 1 ||
                    !Read(c, field + c.layout.element_size, element) || element != 1 ||
                    !Read(c, field + c.layout.property_offset, offset) || offset <= 0 ||
                    !Read(c, field + c.layout.bool_byte_offset, byte_offset) ||
                    !Read(c, field + c.layout.bool_byte_mask, byte_mask) || byte_mask == 0 ||
                    offset + static_cast<std::int32_t>(byte_offset) >= owner_size) {
                    return {};
                }
                return {offset, byte_offset, byte_mask};
            }
            field = Pointer(c, field + c.layout.field_next);
        }
        owner = Pointer(c, owner + c.layout.super);
    }
    return {};
}

bool ReadBool(const Context& c, Address obj, const BoolField& field, bool& out) noexcept {
    if (!obj || !field) return false;
    std::uint8_t value{};
    if (!Read(c, obj + field.offset + field.byte_offset, value)) return false;
    out = (value & field.byte_mask) != 0;
    return true;
}

void Report(Context& c, std::string_view key, std::string_view fallback,
            std::uint32_t code = ANOMALY_STATUS_V1_UNAVAILABLE) {
    if (c.last_status == key && c.last_code == code) return;
    c.last_status = key;
    c.last_code = code;
    const auto value = std::to_string(code);
    const std::array<std::string_view, 1> args{value};
    const auto message = c.localizer.Format(key, fallback, args);
    const auto level = (code == ANOMALY_STATUS_V1_OK)
        ? ANOMALY_CORE_LOG_LEVEL_V1_INFO
        : ANOMALY_CORE_LOG_LEVEL_V1_WARNING;
    LogMessage(c, level, message);
}

void Warn(Context& c) {
    Report(c, "status.unavailable",
        "Stamina refill is unavailable: the player layout, values or memory access could not be validated");
}

// Engine_parameters.hpp: Controller_K2_GetPawn is one pointer return, no inputs.
struct GetPawnParams { Address result{}; };
static_assert(sizeof(GetPawnParams) == 8 && offsetof(GetPawnParams, result) == 0);

// UMG Widget::SetVisibility(ESlateVisibility InVisibility).
// ESlateVisibility: Visible=0, Collapsed=1, Hidden=2, HitTestInvisible=3, SelfHitTestInvisible=4.
struct SetVisibilityParams { std::uint8_t visibility{}; std::uint8_t pad[7]{}; };
static_assert(sizeof(SetVisibilityParams) == 8);

std::uint32_t CandidateValue(const ProfileCandidate* candidate, std::string_view key,
                             std::uint32_t maximum, std::uint32_t alignment = 1) noexcept {
    if (!candidate || alignment == 0) return 0;
    const auto found = candidate->values.find(key);
    if (found == candidate->values.end() || found->second > maximum || (found->second % alignment) != 0) {
        return 0;
    }
    return found->second;
}

NativeTargets ParseNativeTargets(const ProfileSnapshot& snapshot, const AnomalyCoreServiceV1* core) noexcept {
    NativeTargets targets{};
    if (!core || !core->read_memory) return targets;

    const auto read_bytes = [core](Address addr, std::uint8_t* dst, std::size_t size) noexcept {
        return addr && Succeeded(core->read_memory(core->user, addr, {dst, size}));
    };

    if (const Address addr = snapshot.Address("modify-strength-no-drain")) {
        const auto* cand = snapshot.Selected("modify-strength-no-drain");
        const auto branch_off = CandidateValue(cand, "branchTargetDispOffset", 16);
        const auto strength_off = CandidateValue(cand, "strengthCurrentDispOffset", 32);
        std::array<std::uint8_t, 6> site_bytes{};
        std::uint32_t strength_disp{};
        if (branch_off == 2 && strength_off > 6 &&
            read_bytes(addr, site_bytes.data(), site_bytes.size()) &&
            site_bytes[0] == 0x0F && site_bytes[1] == 0x84 &&
            read_bytes(addr + strength_off, reinterpret_cast<std::uint8_t*>(&strength_disp), sizeof(strength_disp))) {
            targets.no_drain_site = addr;
            targets.no_drain_replacement = {0x90, 0xE9, site_bytes[2], site_bytes[3], site_bytes[4], site_bytes[5]};
            targets.no_drain_strength_disp = strength_disp;
            targets.no_drain_ready = true;
        }
    }

    targets.show_strength_bar = snapshot.Address("show-strength-bar");

    if (const Address addr = snapshot.Address("shinku-state-setter")) {
        const auto* cand = snapshot.Selected("shinku-state-setter");
        const auto state_off = CandidateValue(cand, "stateOffset", 0x4000, 4);
        const auto disp_off = CandidateValue(cand, "stateDispOffset", 32);
        std::array<std::uint8_t, 23> bytes{};
        std::uint32_t actual_disp{};
        if (state_off > 0 && disp_off == 18 &&
            read_bytes(addr, bytes.data(), bytes.size()) &&
            (bytes[17] == 0x81 || bytes[17] == 0x87) && bytes[22] == 0xE9) {
            std::memcpy(&actual_disp, bytes.data() + disp_off, sizeof(actual_disp));
            if (actual_disp == state_off) {
                targets.shinku_state_setter = addr;
                targets.shinku_state_offset = state_off;
            }
        }
    }

    if (const Address addr = snapshot.Address("buff-remove")) {
        const auto* cand = snapshot.Selected("buff-remove");
        const auto elem_def = CandidateValue(cand, "elemDef", 0x1000, alignof(Address));
        const auto owner_off = CandidateValue(cand, "containerOwner", 0x1000, alignof(Address));
        if (elem_def > 0 && owner_off > 0) {
            targets.buff_remove = addr;
            targets.buff_elem_def_offset = elem_def;
            targets.buff_container_owner_offset = owner_off;
        }
    }

    if (const Address addr = snapshot.Address("update-tag-map")) {
        const auto* cand = snapshot.Selected("update-tag-map");
        const auto tags_off = CandidateValue(cand, "effectGrantedTags", 0x4000, alignof(Address));
        if (tags_off > 0) {
            targets.update_tag_map = addr;
            targets.effect_granted_tags_offset = tags_off;
        }
    }

    return targets;
}

// ---------------- Native detours (all registered through anomaly.interop.hook) ----------------

void ANOMALY_CALL HookShowStrengthBar(void* widget) noexcept {
    auto* c = g_active_context.load(std::memory_order_acquire);
    if (!c) return;
    const Address orig = c->show_bar_hook.original.load(std::memory_order_acquire);
    HookLease lease(c->hooks, c->show_bar_hook.handle);
    if (lease && !c->stopping.load(std::memory_order_acquire)) {
        try {
            const Address target = c->hud_target_widget.load(std::memory_order_acquire);
            if (widget && target && reinterpret_cast<Address>(widget) == target) {
                c->hud_blocked_count.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        } catch (...) {}
    }
    if (orig) {
        using ShowFn = void (*)(void*);
        reinterpret_cast<ShowFn>(orig)(widget);
    }
}

void ANOMALY_CALL HookShinkuSetter(void* self, void* a2, int arg) noexcept {
    auto* c = g_active_context.load(std::memory_order_acquire);
    if (!c) return;
    const Address orig = c->shinku_setter_hook.original.load(std::memory_order_acquire);
    HookLease lease(c->hooks, c->shinku_setter_hook.handle);
    if (lease && !c->stopping.load(std::memory_order_acquire)) {
        try {
            const Address active_logic = c->active_logic_addr.load(std::memory_order_acquire);
            if (c->shinku_block.load(std::memory_order_acquire) && arg <= 0 &&
                !c->q_ultra_held.load(std::memory_order_acquire) &&
                active_logic && reinterpret_cast<Address>(self) == active_logic) {
                return;
            }
        } catch (...) {}
    }
    if (orig) {
        using SetterFn = void (*)(void*, void*, int);
        reinterpret_cast<SetterFn>(orig)(self, a2, arg);
    }
}

void ANOMALY_CALL HookBuffRemove(void* elem, void* ctx) noexcept {
    auto* c = g_active_context.load(std::memory_order_acquire);
    if (!c) return;
    const Address orig = c->buff_remove_hook.original.load(std::memory_order_acquire);
    HookLease lease(c->hooks, c->buff_remove_hook.handle);
    if (lease && !c->stopping.load(std::memory_order_acquire)) {
        try {
            const Address elem_addr = reinterpret_cast<Address>(elem);
            const Address ctx_addr = reinterpret_cast<Address>(ctx);
            Address def_addr{};
            if (elem_addr && Read(*c, elem_addr + c->targets.buff_elem_def_offset, def_addr) && def_addr) {
                // Game GameplayEffect data identifier (not user-facing UI text). Keep this
                // native detour allocation-free by checking a stack-resolved FName.
                if (NameContains(*c, def_addr, "Buff_Shinku_RageMove")) {
                    RageObjectRef def_ref{};
                    RageObjectRef asc_ref{};
                    def_ref.address = def_addr;
                    static_cast<void>(Read(*c, def_addr + c->layout.object_index, def_ref.internal_index));
                    static_cast<void>(Read(*c, def_addr + c->layout.object_name, def_ref.name_id));
                    def_ref.handle = ObjectHandle(*c, def_addr);
                    Address asc_addr{};
                    if (ctx_addr && Read(*c, ctx_addr + c->targets.buff_container_owner_offset, asc_addr) && asc_addr) {
                        asc_ref.address = asc_addr;
                        static_cast<void>(Read(*c, asc_addr + c->layout.object_index, asc_ref.internal_index));
                        static_cast<void>(Read(*c, asc_addr + c->layout.object_name, asc_ref.name_id));
                        asc_ref.handle = ObjectHandle(*c, asc_addr);
                    }
                    {
                        std::scoped_lock lock(c->rage_ref_mutex);
                        c->rage_def_ref = def_ref;
                        if (asc_ref.address) c->rage_asc_ref = asc_ref;
                    }
                    if (c->shinku_block.load(std::memory_order_acquire) &&
                        !c->q_ultra_held.load(std::memory_order_acquire)) {
                        c->shinku_preserved.store(true, std::memory_order_release);
                        return;
                    }
                    c->shinku_preserved.store(false, std::memory_order_release);
                }
            }
        } catch (...) {}
    }
    if (orig) {
        using RemoveFn = void (*)(void*, void*);
        reinterpret_cast<RemoveFn>(orig)(elem, ctx);
    }
}

// ---------------- Efficiency attribute locking (Game thread only) ----------------

#include "efficiency.inl"
#include "meter.inl"
#include "flight.inl"
#include "full_lock.inl"

// ---------------- HUD stamina bar hiding (Game thread only) ----------------

Address ResolveHudWidget(Context& c, Address pawn, Address pawn_class) {
    if (!pawn || !pawn_class || !c.pawn_bindings.controller) return 0;
    const Address ctrl = Pointer(c, pawn + c.pawn_bindings.controller);
    if (!ctrl) return 0;
    const Address ctrl_class = Pointer(c, ctrl + c.layout.object_class);
    if (!ctrl_class) return 0;
    if (c.controller_bindings.object_class != ctrl_class) {
        c.controller_bindings = {ctrl_class};
        c.controller_bindings.strength_bar_comp =
            PropInChain(c, ctrl_class, "StrengthBarWidgetComponent", "ObjectProperty", sizeof(Address));
    }
    if (!c.controller_bindings.strength_bar_comp) return 0;
    const Address comp = Pointer(c, ctrl + c.controller_bindings.strength_bar_comp);
    if (!comp) return 0;
    const Address comp_class = Pointer(c, comp + c.layout.object_class);
    if (!comp_class) return 0;
    if (c.widget_comp_bindings.object_class != comp_class) {
        c.widget_comp_bindings = {comp_class};
        c.widget_comp_bindings.widget = PropInChain(c, comp_class, "Widget", "ObjectProperty", sizeof(Address));
    }
    if (!c.widget_comp_bindings.widget) return 0;
    const Address widget = Pointer(c, comp + c.widget_comp_bindings.widget);
    if (!widget) return 0;
    const Address widget_class = Pointer(c, widget + c.layout.object_class);
    if (!widget_class) return 0;
    if (c.widget_bindings.object_class != widget_class) {
        c.widget_bindings = {widget_class};
        c.widget_bindings.visibility = EnumOrBytePropInChain(c, widget_class, "Visibility");
    }
    return widget;
}

void HideStrengthBar(Context& c, Address pawn, Address pawn_class) {
    const auto now_ms = NowMs();
    // Keep the native meter available on Heiyu. Never hide it to imply
    // that a separate form-duration constraint has been lifted.
    if (c.flight.heiyu) {
        c.hud_target_widget.store(0, std::memory_order_release);
        c.hud_last_widget = c.hud_last_ms = c.next_hud = 0;
        c.hud_collapsed = false;
        return;
    }
    if (now_ms < c.next_hud) return;
    c.next_hud = now_ms + (c.hud_collapsed && c.show_bar_hook.handle.id ? 300 : 90);
    const Address widget = ResolveHudWidget(c, pawn, pawn_class);
    c.hud_target_widget.store(widget, std::memory_order_release);
    if (!widget) {
        c.hud_last_widget = 0;
        c.hud_collapsed = false;
        return;
    }
    if (widget != c.hud_last_widget) {
        c.hud_last_widget = widget;
        c.hud_collapsed = false;
        c.hud_last_ms = 0;
    }
    constexpr std::uint64_t kHudPollIntervalMs = 300;
    constexpr std::uint64_t kHudLookupRetryMs = 2000;
    const bool hook_active = c.show_bar_hook.handle.id != 0;
    if (c.widget_bindings.visibility) {
        if (c.hud_collapsed && hook_active && c.hud_last_ms && (now_ms - c.hud_last_ms) < kHudPollIntervalMs) {
            return;
        }
    } else if (c.hud_last_ms && (now_ms - c.hud_last_ms) < kHudPollIntervalMs) {
        return;
    }
    std::uint8_t vis = 0xFF;
    if (c.widget_bindings.visibility) {
        if (Read(c, widget + c.widget_bindings.visibility, vis) && vis == 1) {
            c.hud_collapsed = true;
            c.hud_last_ms = now_ms;
            return;
        }
        c.hud_collapsed = false;
    }
    if (!c.hud_set_vis.id) {
        if (c.hud_lookup_failed && now_ms < c.hud_lookup_retry_ms) return;
        const auto lookup = c.objects->find_exact(c.objects->user,
            StringView("/Script/UMG.Widget.SetVisibility"), &c.hud_set_vis);
        if (!Succeeded(lookup)) {
            if (!c.hud_lookup_failed) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "Infinite Stamina: /Script/UMG.Widget.SetVisibility not found; HUD bar fallback unavailable");
            }
            c.hud_lookup_failed = true;
            c.hud_lookup_retry_ms = now_ms + kHudLookupRetryMs;
            c.hud_set_vis = {};
            return;
        }
        c.hud_lookup_failed = false;
        c.hud_lookup_retry_ms = 0;
    }
    const Handle widget_handle = ObjectHandle(c, widget);
    if (!widget_handle.id) return;
    SetVisibilityParams params{};
    params.visibility = 1; // Collapsed
    c.hud_last_ms = now_ms;
    if (!Succeeded(c.events->invoke(c.events->user, widget_handle, c.hud_set_vis, &params, sizeof(params)))) {
        c.hud_set_vis = {};
        c.hud_collapsed = false;
        return;
    }
    ++c.hud_hides;
    if (c.widget_bindings.visibility) c.hud_collapsed = true;
    if (!c.hud_ok_logged) {
        c.hud_ok_logged = true;
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina: HUD stamina bar hidden");
    }
}

// ---------------- Shinku infinite sprint (Game thread only, no permanent Rising Flame) ----------------

bool KeyDown(const AnomalyInputSnapshotV1& input, unsigned vk) noexcept {
    return vk < 256u && (input.keys[vk / 8u] & (1u << (vk % 8u))) != 0;
}

bool PollInput(Context& c, std::uint64_t now_ms, bool& shift_down, bool& q_down) noexcept {
    shift_down = false;
    q_down = false;
    if (!c.focus_check_ms || now_ms - c.focus_check_ms > 100) {
        c.focus_check_ms = now_ms;
        DWORD pid{};
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        c.game_focused = (pid == GetCurrentProcessId());
    }
    if (!c.game_focused || !c.input || !c.input->snapshot) return false;
    AnomalyInputSnapshotV1 snap{sizeof(snap)};
    if (!Succeeded(c.input->snapshot(c.input->user, &snap))) return false;
    if ((snap.capture_flags & (ANOMALY_INPUT_CAPTURE_V1_KEYBOARD | ANOMALY_INPUT_CAPTURE_V1_TEXT)) != 0) {
        return false;
    }
    shift_down = ((snap.modifiers & ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0) ||
                 KeyDown(snap, VK_LSHIFT) || KeyDown(snap, VK_RSHIFT);
    q_down = KeyDown(snap, 'Q');
    return true;
}

bool UpdateSprintIntent(SprintIntent& s, bool raw_sprint, std::uint64_t now_ms) noexcept {
    if (raw_sprint) {
        s.active = true;
        s.last_ms = now_ms;
    } else if (s.active && now_ms - s.last_ms > 180) {
        s.active = false;
    }
    return s.active;
}

bool ReadShinkuState(const Context& c, Address logic, std::int32_t& out) noexcept {
    if (!logic || !c.targets.shinku_state_offset) return false;
    return Read(c, logic + c.targets.shinku_state_offset, out);
}

bool CallUpdateTagMap(Address fn, Address asc, Address tag_array) noexcept {
    if (!fn || !asc || !tag_array) return false;
    using UpdateTagMapFn = void (*)(void*, void*, int);
    reinterpret_cast<UpdateTagMapFn>(fn)(reinterpret_cast<void*>(asc), reinterpret_cast<void*>(tag_array), -1);
    return true;
}

bool ForceShinkuState0(Context& c, Address logic) noexcept {
    const Address orig = c.shinku_setter_hook.original.load(std::memory_order_acquire);
    if (!logic || !orig) return false;
    using SetterFn = void (*)(void*, void*, int);
    reinterpret_cast<SetterFn>(orig)(reinterpret_cast<void*>(logic), nullptr, 0);
    std::int32_t state{-1};
    return ReadShinkuState(c, logic, state) && state == 0;
}

bool ExitShinkuForm(Context& c, Address logic) noexcept {
    std::int32_t state{-1};
    if (!ReadShinkuState(c, logic, state) || state != 2) {
        c.shinku_preserved.store(false, std::memory_order_release);
        return true;
    }
    c.shinku_block.store(false, std::memory_order_release);

    RageObjectRef def_ref{};
    RageObjectRef asc_ref{};
    {
        std::scoped_lock lock(c.rage_ref_mutex);
        def_ref = c.rage_def_ref;
        asc_ref = c.rage_asc_ref;
    }

    if (c.targets.update_tag_map && c.targets.effect_granted_tags_offset &&
        ValidateRageRef(c, def_ref) && ValidateRageRef(c, asc_ref)) {
        const Address tag_array = def_ref.address + c.targets.effect_granted_tags_offset;
        std::int32_t tag_count{};
        if (Read(c, tag_array + c.layout.array_num, tag_count) && tag_count > 0 && tag_count < 16) {
            for (int i = 0; i < 2 && ReadShinkuState(c, logic, state) && state == 2; ++i) {
                CallUpdateTagMap(c.targets.update_tag_map, asc_ref.address, tag_array);
            }
        }
    }

    if (ReadShinkuState(c, logic, state) && state == 2) {
        static_cast<void>(ForceShinkuState0(c, logic));
    }

    const bool exited = ReadShinkuState(c, logic, state) && state == 0;
    if (exited) {
        c.shinku_preserved.store(false, std::memory_order_release);
    }
    return exited;
}

Address FindShinkuLogicObj(const Context& c, Address pawn) {
    if (!pawn || !c.pawn_bindings.custom_logic_list) return 0;
    const Address data = Pointer(c, pawn + c.pawn_bindings.custom_logic_list);
    std::int32_t num{};
    if (!data || !Read(c, pawn + c.pawn_bindings.custom_logic_list + c.layout.array_num, num) ||
        num <= 0 || num > 64) {
        return 0;
    }
    for (std::int32_t i = 0; i < num; ++i) {
        const Address obj = Pointer(c, data + static_cast<Address>(i) * sizeof(Address));
        const Address cls = obj ? Pointer(c, obj + c.layout.object_class) : 0;
        if (cls && Name(c, cls + c.layout.object_name) == "ShinkuLogicObj") {
            return obj;
        }
    }
    return 0;
}

void UpdateShinku(Context& c, Address pawn) {
    const auto now_ms = NowMs();
    if (now_ms < c.next_logic) return;
    const Address logic = c.targets.shinku_state_offset ? FindShinkuLogicObj(c, pawn) : 0;
    if (!logic) {
        c.next_logic = now_ms + 250;
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        c.active_logic_addr.store(0, std::memory_order_release);
        c.prev_hold = false;
        c.sprint_intent = {};
        return;
    }
    c.next_logic = 0;
    const Address cm = c.pawn_bindings.character_movement ? Pointer(c, pawn + c.pawn_bindings.character_movement) : 0;
    const Address mesh = c.pawn_bindings.mesh ? Pointer(c, pawn + c.pawn_bindings.mesh) : 0;

    if (cm) {
        const Address cm_cls = Pointer(c, cm + c.layout.object_class);
        if (cm_cls && c.movement_bindings.object_class != cm_cls) {
            c.movement_bindings = {cm_cls};
            c.movement_bindings.max_walk_speed = PropInChain(c, cm_cls, "MaxWalkSpeed", "FloatProperty", sizeof(float));
        }
    }

    Address anim{};
    if (mesh) {
        const Address mesh_cls = Pointer(c, mesh + c.layout.object_class);
        if (mesh_cls && c.mesh_bindings.object_class != mesh_cls) {
            c.mesh_bindings = {mesh_cls};
            c.mesh_bindings.anim_script_instance =
                PropInChain(c, mesh_cls, "AnimScriptInstance", "ObjectProperty", sizeof(Address));
        }
        if (c.mesh_bindings.anim_script_instance) {
            anim = Pointer(c, mesh + c.mesh_bindings.anim_script_instance);
            if (anim) {
                const Address anim_cls = Pointer(c, anim + c.layout.object_class);
                if (anim_cls && c.anim_bindings.object_class != anim_cls) {
                    c.anim_bindings = {anim_cls};
                    c.anim_bindings.gait = EnumOrBytePropInChain(c, anim_cls, "Gait");
                    c.anim_bindings.press_move = BoolPropInChain(c, anim_cls, "bIsPressMove");
                }
            }
        }
    }

    c.last_logic = CaptureLiveObject(c, logic);
    c.active_logic_addr.store(logic, std::memory_order_release);

    std::int32_t state{};
    if (!ReadShinkuState(c, logic, state)) {
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        return;
    }

    const bool in_form = (state == 2);

    bool press_move{};
    const bool has_press_move = anim && c.anim_bindings.press_move &&
        ReadBool(c, anim, c.anim_bindings.press_move, press_move);

    std::uint8_t pawn_gait{};
    std::uint8_t anim_gait{};
    const bool has_pawn_gait = c.pawn_bindings.gait && Read(c, pawn + c.pawn_bindings.gait, pawn_gait);
    const bool has_anim_gait = anim && c.anim_bindings.gait && Read(c, anim + c.anim_bindings.gait, anim_gait);
    const bool gait_sprinting =
        (has_pawn_gait && pawn_gait == kSprintGait) || (has_anim_gait && anim_gait == kSprintGait);

    bool shift_down{}, q_down{};
    static_cast<void>(PollInput(c, now_ms, shift_down, q_down));
    c.q_ultra_held.store(q_down, std::memory_order_release);

    bool sprint_active{};
    if (q_down) {
        c.sprint_intent = {};
    } else {
        // Maintain sprint for both hold-Shift and tap-Shift + hold-movement playstyles.
        const bool raw_sprint = has_press_move ? (press_move && (shift_down || gait_sprinting)) : shift_down;
        sprint_active = UpdateSprintIntent(c.sprint_intent, raw_sprint, now_ms);
    }

    const bool hold = in_form && sprint_active && !q_down;
    if (!in_form) {
        c.shinku_preserved.store(false, std::memory_order_release);
    }
    if (c.prev_hold && !hold) {
        c.off_clean_until_ms = now_ms + 500;
    }
    c.prev_hold = hold;
    c.shinku_block.store(hold, std::memory_order_release);

    // Once the player stops sprinting (or presses Q), immediately leave Rising Flame if we
    // previously suppressed the native 8.5s Buff_Shinku_RageMove expiry removal.
    if (in_form && !hold && c.shinku_preserved.load(std::memory_order_acquire)) {
        static_cast<void>(ExitShinkuForm(c, logic));
    }

    if (!in_form && cm && c.movement_bindings.max_walk_speed && now_ms < c.off_clean_until_ms) {
        float mw{};
        if (Read(c, cm + c.movement_bindings.max_walk_speed, mw) &&
            mw > kShinkuSpeedCleanupThreshold) {
            static_cast<void>(Write(c, cm + c.movement_bindings.max_walk_speed,
                kShinkuSpeedCleanupTarget));
        }
    }
}

void ResetAuxiliary(Context& c) noexcept {
    ResetFullLock(c);
    EndStamina(c, "left");
    FlightSummary(c, "left");
    c.flight = {};
    c.hud_last_widget = c.hud_last_ms = c.next_hud = 0;
    c.hud_collapsed = false;
    c.hud_target_widget.store(0, std::memory_order_release);
    c.shinku_block.store(false, std::memory_order_release);
    c.q_ultra_held.store(false, std::memory_order_release);
    c.active_logic_addr.store(0, std::memory_order_release);
    c.shinku_preserved.store(false, std::memory_order_release);
    c.last_logic = {};
    c.prev_hold = false;
    c.off_clean_until_ms = 0;
    c.sprint_intent = {};
    c.next_logic = c.next_attributes = 0;
    c.eff_missing_logged = c.eff_found_logged = false;
}

void ClearActivePlayerRefs(Context& c) noexcept {
    if (c.eff_pawn.handle.id || c.eff_state.handle.id) {
        RestoreEfficiency(c);
        ResetAuxiliary(c);
        c.pawn_bindings = {};
        c.state_bindings = {};
        c.field_cache = {};
        c.field_next = 0;
        c.retry_pawn = c.retry_state = 0;
    } else if (c.eff_count && NowMs() >= c.next_attributes) {
        SweepInactive(c);
        c.next_attributes = NowMs() + 300;
    }
}

// ---------------- Main Game-thread tick ----------------

void Refill(Context& c) {
    Handle controller{};
    const auto player_status = c.player->get_object_handles(c.player->user, nullptr, &controller);
    if (!Succeeded(player_status) || !controller.id) {
        ClearActivePlayerRefs(c);
        Report(c, "status.player", "Waiting for the local player (status {0})", player_status.code);
        return;
    }
    if (!c.get_pawn.id) {
        const auto lookup = c.objects->find_exact(c.objects->user,
            StringView("/Script/Engine.Controller.K2_GetPawn"), &c.get_pawn);
        if (!Succeeded(lookup)) {
            Report(c, "status.lookup", "Could not find the stamina player getter (status {0})", lookup.code);
            return;
        }
    }
    GetPawnParams params{};
    const auto invoked = c.events->invoke(c.events->user, controller, c.get_pawn, &params, sizeof(params));
    if (!Succeeded(invoked)) {
        ClearActivePlayerRefs(c);
        c.get_pawn = {};
        Report(c, "status.invoke", "Could not query the controlled character (status {0})", invoked.code);
        return;
    }
    if (!params.result) {
        ClearActivePlayerRefs(c);
        Report(c, "status.no_pawn", "Waiting for a controlled character");
        return;
    }
    const Address pawn = params.result;
    const Address pawn_class = Pointer(c, pawn + c.layout.object_class);
    if (!pawn_class) {
        ClearActivePlayerRefs(c);
        Report(c, "status.pawn_class", "Could not read the controlled character class");
        return;
    }
    const auto now = NowMs();
    if (c.pawn_bindings.object_class != pawn_class ||
        (!c.pawn_bindings.player_state && now >= c.retry_pawn)) {
        c.retry_pawn = now + 350;
        c.pawn_bindings = {pawn_class};
        const Address pawn_owner = FindClass(c, pawn_class, "Pawn");
        c.pawn_bindings.player_state = Property(c, pawn_owner, "PlayerState", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.controller = PropInChain(c, pawn_class, "Controller", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.mesh = PropInChain(c, pawn_class, "Mesh", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.character_movement = PropInChain(c, pawn_class, "CharacterMovement", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.custom_logic_list = PropInChain(c, pawn_class, "CustomLogicObjList", "ArrayProperty", 16);
        c.pawn_bindings.gait = EnumOrBytePropInChain(c, pawn_class, "Gait");
    }
    if (!c.pawn_bindings.player_state) {
        ClearActivePlayerRefs(c);
        Warn(c);
        return;
    }
    const Address state = Pointer(c, pawn + c.pawn_bindings.player_state);
    if (!state) {
        ClearActivePlayerRefs(c);
        Report(c, "status.no_state", "Waiting for the character's player state");
        return;
    }
    const Address state_class = Pointer(c, state + c.layout.object_class);
    if (!state_class) {
        ClearActivePlayerRefs(c);
        Report(c, "status.state_class", "Could not read the player state class");
        return;
    }
    const auto live_pawn = CaptureLiveObject(c, pawn);
    const auto live_state = CaptureLiveObject(c, state);
    if (!live_pawn.handle.id || !live_state.handle.id ||
        live_pawn.object_class != pawn_class || live_state.object_class != state_class) {
        ClearActivePlayerRefs(c);
        Warn(c);
        return;
    }
    if (!SameLiveObject(c.eff_pawn, live_pawn) || !SameLiveObject(c.eff_state, live_state)) {
        if (c.eff_count) RestoreEfficiency(c);
        ResetAuxiliary(c);
        c.eff_pawn = live_pawn;
        c.eff_state = live_state;
    }
    const auto& sf = c.state_bindings;
    if (sf.object_class != state_class || (now >= c.retry_state &&
        (!sf.strength_current || !sf.strength_max || sf.strength_current == sf.strength_max))) {
        c.retry_state = now + 350;
        c.state_bindings = {state_class};
        const Address owner = FindClass(c, state_class, "HTPlayerState");
        c.state_bindings.strength_current = Property(c, owner, "StrengthCurrent", "FloatProperty", sizeof(float));
        c.state_bindings.strength_max = Property(c, owner, "StrengthMax", "FloatProperty", sizeof(float));
    }
    const auto& fields = c.state_bindings;
    if (!fields.strength_current || !fields.strength_max || fields.strength_current == fields.strength_max) {
        StaminaGap(c);
        Warn(c);
        return;
    }
    float current{}, maximum{};
    if (!Read(c, state + fields.strength_current, current) || !Read(c, state + fields.strength_max, maximum) ||
        !std::isfinite(current) || !std::isfinite(maximum) || current < 0.0f || maximum <= 0.0f) {
        StaminaGap(c);
        Warn(c);
        return;
    }

    bool known = false;
    try { known = IdentifyCharacter(c, pawn, now); } catch (...) {}
    BindFullLock(c, known, live_pawn, live_state, now);

    // Run the core path first. Incomplete HUD or optional skill services must
    // never starve stamina maintenance. Validated controlled roles use the
    // exact reflected maximum; unidentified frames retain the prior fallback.
    const bool spent = current + 0.001f < maximum;
    const bool strict_full = known;
    const bool needs_write = strict_full ? current != maximum : spent;
    bool confirmed = false, readable = false;
    float value{};
    if (needs_write) {
        readable = Write(c, state + fields.strength_current, maximum) &&
                   Read(c, state + fields.strength_current, value) && std::isfinite(value);
        confirmed = readable && (strict_full ? value == maximum : value + 0.001f >= maximum);
        if (confirmed) ++c.value_writes;
        else ++c.write_failures;
    }
    if (!known) StaminaGap(c);
    else
        SampleStamina(c, current, maximum, spent, readable, value, confirmed, now);
    try { SampleFlight(c, current, maximum, spent, confirmed, now); } catch (...) {}
    LockEfficiency(c, live_pawn, live_state);
    try { HideStrengthBar(c, pawn, pawn_class); } catch (...) {
        c.hud_target_widget.store(0, std::memory_order_release);
    }
    UpdateShinku(c, pawn);
    if (needs_write && !confirmed) {
        Report(c, "status.write", "Stamina readback failed (status {0})", ANOMALY_STATUS_V1_FAILED);
        return;
    }
    Report(c, "status.active", "Stamina refill is active", ANOMALY_STATUS_V1_OK);
}

// ---------------- Native hook/patch resource management (Lifecycle domain) ----------------

bool InstallHook(Context& c, ManagedHook& slot, Address target, void* detour, std::string_view label) noexcept {
    if (!c.hooks || !c.hooks->create || !c.hooks->release || !c.hooks->begin_callback ||
        !c.hooks->end_callback || !target || slot.handle.id != 0) {
        return false;
    }
    AnomalyHookRequestV1 req{sizeof(req), ANOMALY_HOOK_V1_FUNCTION, target, detour, StringView(label)};
    Address original{};
    if (!Succeeded(c.hooks->create(c.hooks->user, &req, &original, &slot.handle)) ||
        !slot.handle.id || !original) {
        slot.handle = {};
        slot.original.store(0, std::memory_order_release);
        return false;
    }
    slot.original.store(original, std::memory_order_release);
    return true;
}

AnomalyStatusV1 ReleaseHook(Context& c, ManagedHook& slot) noexcept {
    if (!slot.handle.id) return Ok();
    AnomalyStatusV1 status = Ok();
    if (c.hooks && c.hooks->release) {
        status = c.hooks->release(c.hooks->user, slot.handle);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) status = Ok();
    }
    if (Succeeded(status)) {
        slot.handle = {};
        slot.original.store(0, std::memory_order_release);
    }
    return status;
}

AnomalyStatusV1 ReleaseResources(Context& c) noexcept {
    AnomalyStatusV1 result = Ok();
    auto merge = [&result](AnomalyStatusV1 s) {
        if (Succeeded(result) && !Succeeded(s)) result = s;
    };
    if (c.full_lock_subscription.id && c.events && c.events->unsubscribe) {
        auto status = c.events->unsubscribe(c.events->user, c.full_lock_subscription);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) status = Ok();
        if (Succeeded(status)) c.full_lock_subscription = {};
        merge(status);
    }
    merge(ReleaseHook(c, c.buff_remove_hook));
    merge(ReleaseHook(c, c.shinku_setter_hook));
    merge(ReleaseHook(c, c.show_bar_hook));
    if (c.no_drain_patch.id && c.patches && c.patches->release) {
        auto status = c.patches->release(c.patches->user, c.no_drain_patch);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) status = Ok();
        if (Succeeded(status)) c.no_drain_patch = {};
        merge(status);
    }
    if (c.stop_cleanup.id && c.lifecycle && c.lifecycle->unregister_stop_cleanup) {
        auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.stop_cleanup);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) status = Ok();
        if (Succeeded(status)) c.stop_cleanup = {};
        merge(status);
    }
    Context* expected = &c;
    static_cast<void>(g_active_context.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel));
    return result;
}

void ResetRunState(Context& c) noexcept {
    c.full_lock = {};
    c.meter = {};
    c.field_cache = {};
    c.field_next = 0;
    c.next_attributes = c.next_hud = c.next_logic = 0;
    c.retry_state = c.retry_pawn = 0;
    c.flight = {};
    c.skills = nullptr;
    c.combat = nullptr;
    c.skill_retry = 0;
    c.discovery_count = c.value_writes = c.restores = c.write_failures = 0;
    c.full_reported = false;
    c.get_pawn = {};
    c.pawn_bindings = {};
    c.state_bindings = {};
    c.controller_bindings = {};
    c.widget_comp_bindings = {};
    c.widget_bindings = {};
    c.movement_bindings = {};
    c.mesh_bindings = {};
    c.anim_bindings = {};
    c.last_status = {};
    c.last_code = 0;
    c.update_reported = false;
    c.eff_pawn = {};
    c.eff_state = {};
    c.eff_count = 0;
    c.eff_missing_logged = false;
    c.eff_found_logged = false;
    c.hud_set_vis = {};
    c.hud_last_widget = 0;
    c.hud_lookup_failed = false;
    c.hud_ok_logged = false;
    c.hud_collapsed = false;
    c.hud_last_ms = 0;
    c.hud_lookup_retry_ms = 0;
    c.hud_hides = 0;
    c.hud_target_widget.store(0, std::memory_order_release);
    c.hud_blocked_count.store(0, std::memory_order_release);
    c.shinku_block.store(false, std::memory_order_release);
    c.q_ultra_held.store(false, std::memory_order_release);
    c.active_logic_addr.store(0, std::memory_order_release);
    c.shinku_preserved.store(false, std::memory_order_release);
    {
        std::scoped_lock lock(c.rage_ref_mutex);
        c.rage_def_ref = {};
        c.rage_asc_ref = {};
    }
    c.prev_hold = false;
    c.off_clean_until_ms = 0;
    c.sprint_intent = {};
    c.last_logic = {};
    c.focus_check_ms = 0;
    c.game_focused = false;
}

// ---------------- Plugin C ABI callbacks ----------------

AnomalyStatusV1 ANOMALY_CALL StopCleanup(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    try {
        auto& c = *static_cast<Context*>(raw);
        c.stopping.store(true, std::memory_order_release);
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        c.hud_target_widget.store(0, std::memory_order_release);

        if (IsLiveObject(c, c.last_logic) && c.shinku_preserved.load(std::memory_order_acquire)) {
            static_cast<void>(ExitShinkuForm(c, c.last_logic.address));
        }
        const bool restored = RestoreEfficiency(c);
        ResetAuxiliary(c);
        char line[224]{};
        std::snprintf(line, sizeof(line),
            "Infinite Stamina: discoveries=%llu confirmed=%llu restored=%llu pending=%d failures=%llu",
            c.discovery_count, c.value_writes, c.restores, c.eff_count, c.write_failures);
        LogMessage(c, restored ? ANOMALY_CORE_LOG_LEVEL_V1_INFO : ANOMALY_CORE_LOG_LEVEL_V1_WARNING, line);
        if (!restored) return {ANOMALY_STATUS_V1_FAILED};
        return Ok();
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED};
    }
}

void ANOMALY_CALL Update(void* raw, double) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Context*>(raw);
    if (!c.running.load(std::memory_order_acquire) || c.stopping.load(std::memory_order_acquire)) return;
    try {
        if (!c.update_reported) {
            c.update_reported = true;
            Report(c, "status.updating", "Stamina Game updates started", ANOMALY_STATUS_V1_OK);
        }
        Refill(c);
    } catch (...) {
        StaminaGap(c);
        try { Warn(c); } catch (...) {}
    }
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!api || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
        c->host = api;
        const Host host(api);
        c->core = QueryService<AnomalyCoreServiceV1>(host, ANOMALY_CORE_SERVICE_V1_ID);
        c->lifecycle = QueryService<AnomalyGameLifecycleServiceV1>(host, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->input = QueryService<AnomalyInputServiceV1>(host, ANOMALY_INPUT_SERVICE_V1_ID);
        c->hooks = QueryService<AnomalyHookServiceV1>(host, ANOMALY_HOOK_SERVICE_V1_ID);
        c->patches = QueryService<AnomalyPatchServiceV1>(host, ANOMALY_PATCH_SERVICE_V1_ID);
        c->names = QueryService<AnomalyUe5NamesServiceV1>(host, ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        c->objects = QueryService<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        c->events = QueryService<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        c->player = QueryService<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);

        if (!c->core || !c->core->read_memory || !c->core->write_memory || !c->core->log ||
            !c->lifecycle || !c->lifecycle->register_stop_cleanup || !c->lifecycle->unregister_stop_cleanup ||
            !c->names || !c->names->resolve_utf8 ||
            !c->objects || !c->objects->find_exact || !c->objects->snapshot_at ||
            !c->events || !c->events->invoke ||
            !c->player || !c->player->get_object_handles) {
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        }

        ProfileSnapshot snapshot;
        std::string profile_error;
        if (!snapshot.Load(api, kProfileFile, {"nte", "HTGame.exe", ".text", kProfileContract},
                {}, true, {}, &profile_error, false)) {
            LogMessage(*c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "Infinite Stamina: failed to load compatibility profile: " + profile_error);
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        }
        c->layout = ParseLayout(snapshot.Document());
        c->targets = ParseNativeTargets(snapshot, c->core);

        *output = c.release();
        return Ok();
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED};
    }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    AnomalyStatusV1 status{ANOMALY_STATUS_V1_FAILED};
    try {
        if (c.eff_count) {
            SweepInactive(c);
            if (c.eff_count) {
                char line[192]{};
                std::snprintf(line, sizeof(line),
                    "Infinite Stamina: cannot enable; %d efficiency entries are still pending",
                    c.eff_count);
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, line);
                return {ANOMALY_STATUS_V1_FAILED};
            }
            LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "Infinite Stamina: cleared stale efficiency entries before enabling");
        }
        if (c.full_lock_subscription.id) return {ANOMALY_STATUS_V1_FAILED};
        ResetRunState(c);
        c.stopping.store(false, std::memory_order_release);

        status = c.lifecycle->register_stop_cleanup(c.lifecycle->user, StopCleanup, raw, &c.stop_cleanup);
        if (!Succeeded(status)) {
            return status;
        }

        g_active_context.store(&c, std::memory_order_release);
        if (c.events && c.events->subscribe && c.events->unsubscribe) {
            if (Succeeded(c.events->subscribe(c.events->user, OnFullStrengthEvent, &c,
                                              &c.full_lock_subscription)) && c.full_lock_subscription.id) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                    "Infinite Stamina: local full-lock observer subscribed; all controlled characters");
            } else {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "Infinite Stamina: local full-lock notifications unavailable; update fallback only");
            }
        }

        if (c.targets.no_drain_ready && c.patches && c.patches->apply) {
            const AnomalyByteSpanV1 replacement{c.targets.no_drain_replacement.data(), c.targets.no_drain_replacement.size()};
            if (Succeeded(c.patches->apply(c.patches->user, c.targets.no_drain_site, replacement,
                    StringView("infinite-stamina-no-drain"), &c.no_drain_patch))) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina: no-drain patch applied");
            } else {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "Infinite Stamina: no-drain patch could not be applied");
            }
        }

        if (c.targets.show_strength_bar) {
            if (InstallHook(c, c.show_bar_hook, c.targets.show_strength_bar,
                    reinterpret_cast<void*>(&HookShowStrengthBar), "infinite-stamina-show-bar")) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina: HUD bar show hook installed");
            } else {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "Infinite Stamina: HUD bar show hook unavailable");
            }
        }

        if (c.targets.shinku_state_setter) {
            if (!InstallHook(c, c.shinku_setter_hook, c.targets.shinku_state_setter,
                    reinterpret_cast<void*>(&HookShinkuSetter), "infinite-stamina-shinku-setter")) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "Infinite Stamina: Shinku state setter hook unavailable");
            }
        }

        if (c.targets.buff_remove) {
            if (!InstallHook(c, c.buff_remove_hook, c.targets.buff_remove,
                    reinterpret_cast<void*>(&HookBuffRemove), "infinite-stamina-buff-remove")) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "Infinite Stamina: buff remove hook unavailable");
            }
        }

        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina 1.7.0 ready; dynamic movement tracking");
        c.running.store(true, std::memory_order_release);
        return Ok();
    } catch (...) {
        status = {ANOMALY_STATUS_V1_FAILED};
    }
    try {
        c.running.store(false, std::memory_order_release);
        c.stopping.store(true, std::memory_order_release);
        const auto release_status = ReleaseResources(c);
        return Succeeded(release_status) ? status : release_status;
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED};
    }
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, std::uint32_t) noexcept {
    if (!raw) return Ok();
    try {
        auto& c = *static_cast<Context*>(raw);
        c.running.store(false, std::memory_order_release);
        c.stopping.store(true, std::memory_order_release);
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        c.hud_target_widget.store(0, std::memory_order_release);
        return ReleaseResources(c);
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED};
    }
}

void ANOMALY_CALL Unload(void* raw) noexcept {
    try {
        delete static_cast<Context*>(raw);
    } catch (...) {}
}

} // namespace infinite_stamina

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) noexcept {
    using namespace infinite_stamina;
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView(kPluginId), StringView(kPluginName), StringView(kPluginAuthor),
        StringView(kPluginVersion), Load, Start, Stop, Unload, Update, nullptr, nullptr};
    return Ok();
}
