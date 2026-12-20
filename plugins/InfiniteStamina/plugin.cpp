#include <anomaly/sdk/config_save_queue.hpp>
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
constexpr std::string_view kPluginAuthor = "Anomaly";
constexpr std::string_view kPluginVersion = "1.4.6";
constexpr std::string_view kProfileFile = "compatibility.profile.json";
constexpr std::string_view kProfileContract = "infinite-stamina-v2";
constexpr std::string_view kSettingsSchemaId = "infinite-stamina-settings";
constexpr std::uint32_t kSettingsSchemaVersion = 1u;
constexpr std::string_view kSettingsSchemaJson =
    R"({"type":"object","additionalProperties":false,"required":["shinkuPermanentRage"],"properties":{"shinkuPermanentRage":{"type":"boolean"}}})";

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

    Address set_max_walk_speed{};
};

struct ManagedHook {
    Handle handle{};
    Address original{};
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
    std::int32_t cur_allowed_gait{};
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
    std::int32_t jump_z_velocity{};
};

struct MeshBindings {
    Address object_class{};
    std::int32_t anim_script_instance{};
};

struct AnimBindings {
    Address object_class{};
    std::int32_t velocity_length{};
    std::int32_t gait{};
    std::int32_t allowed_gait{};
    BoolField press_move{};
};

struct EfficiencyEntry {
    LiveObject owner{};
    Address attr_address{};
    std::int32_t base_offset{};
    std::int32_t current_offset{};
    float original_base{};
    float original_current{};
};

struct SprintIntent {
    bool active{};
    std::uint64_t last_ms{};
};

struct RageObjectRef {
    Address address{};
    std::int32_t internal_index{-1};
    std::uint32_t name_id{};
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : localizer(api) {}
    Localizer localizer;
    ConfigSaveQueue config_queue;
    const AnomalyCoreServiceV1* core{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyConfigServiceV1* config{};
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
    ManagedHook max_walk_speed_hook{};

    std::atomic<bool> running{false};
    std::atomic<bool> stopping{false};
    std::atomic<bool> always_on{false};

    // Shared between Game thread and native detours.
    std::atomic<Address> hud_target_widget{0};
    std::atomic<unsigned> hud_blocked_count{0};
    std::atomic<bool> shinku_block{false};
    std::atomic<bool> q_ultra_held{false};
    std::atomic<Address> active_logic_addr{0};
    std::atomic<bool> shinku_preserved{false};
    std::atomic<bool> runclamp_on{false};
    std::atomic<float> runclamp_native{700.0f};
    std::atomic<Address> active_cm_addr{0};

    // Guarded by rage_ref_mutex when written in HookBuffRemove and read on Game thread.
    std::mutex rage_ref_mutex;
    RageObjectRef rage_def_ref{};
    RageObjectRef rage_asc_ref{};

    // Render thread UI state.
    int ui_open{1};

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
    std::array<EfficiencyEntry, 16> eff_entries{};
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

    // Shinku form & movement state (Game thread only).
    bool prev_hold{};
    bool prev_always{};
    bool prev_in_form{};
    bool walk_mode{};
    bool ctrl_prev{};
    bool q_prev{};
    std::uint64_t off_clean_until_ms{};
    std::uint64_t off_exit_until_ms{};
    SprintIntent sprint_intent{};

    // Jump restoration state (Game thread only, validated by ObjectHandle).
    LiveObject jump_cm{};
    std::int32_t jump_offset{};
    float jump_base_value{3698.0f};
    bool jump_modified{};
    bool jump_prev_form{};
    bool jump_initialized{};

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
    if (!ref.address || ref.internal_index < 0 || !c.objects || !c.objects->snapshot_at) return false;
    std::int32_t index{};
    std::uint32_t name{};
    if (!Read(c, ref.address + c.layout.object_index, index) || index != ref.internal_index ||
        !Read(c, ref.address + c.layout.object_name, name) || name != ref.name_id) {
        return false;
    }
    AnomalyUe5ObjectSnapshotV1 snap{sizeof(snap)};
    return Succeeded(c.objects->snapshot_at(c.objects->user, static_cast<std::uint32_t>(index), &snap)) &&
           snap.name_id == ref.name_id && snap.handle.id != 0;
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
            if ((size == 2 || size == 4 || size == 8) && (offset % size != 0)) {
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

    targets.set_max_walk_speed = snapshot.Address("set-max-walk-speed");
    return targets;
}

// ---------------- Native detours (all registered through anomaly.interop.hook) ----------------

void ANOMALY_CALL HookShowStrengthBar(void* widget) noexcept {
    auto* c = g_active_context.load(std::memory_order_acquire);
    if (!c) return;
    const Address orig = c->show_bar_hook.original;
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
    const Address orig = c->shinku_setter_hook.original;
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
    const Address orig = c->buff_remove_hook.original;
    HookLease lease(c->hooks, c->buff_remove_hook.handle);
    if (lease && !c->stopping.load(std::memory_order_acquire)) {
        try {
            const Address elem_addr = reinterpret_cast<Address>(elem);
            const Address ctx_addr = reinterpret_cast<Address>(ctx);
            Address def_addr{};
            if (elem_addr && Read(*c, elem_addr + c->targets.buff_elem_def_offset, def_addr) && def_addr) {
                // Game GameplayEffect data identifier (not user-facing UI text).
                const std::string def_name = Name(*c, def_addr + c->layout.object_name);
                if (def_name.find("Buff_Shinku_RageMove") != std::string::npos) {
                    RageObjectRef def_ref{};
                    RageObjectRef asc_ref{};
                    def_ref.address = def_addr;
                    static_cast<void>(Read(*c, def_addr + c->layout.object_index, def_ref.internal_index));
                    static_cast<void>(Read(*c, def_addr + c->layout.object_name, def_ref.name_id));
                    Address asc_addr{};
                    if (ctx_addr && Read(*c, ctx_addr + c->targets.buff_container_owner_offset, asc_addr) && asc_addr) {
                        asc_ref.address = asc_addr;
                        static_cast<void>(Read(*c, asc_addr + c->layout.object_index, asc_ref.internal_index));
                        static_cast<void>(Read(*c, asc_addr + c->layout.object_name, asc_ref.name_id));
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
                }
            }
        } catch (...) {}
    }
    if (orig) {
        using RemoveFn = void (*)(void*, void*);
        reinterpret_cast<RemoveFn>(orig)(elem, ctx);
    }
}

void ANOMALY_CALL HookSetMaxWalkSpeed(void* cm, float speed) noexcept {
    auto* c = g_active_context.load(std::memory_order_acquire);
    if (!c) return;
    const Address orig = c->max_walk_speed_hook.original;
    HookLease lease(c->hooks, c->max_walk_speed_hook.handle);
    if (lease && !c->stopping.load(std::memory_order_acquire)) {
        try {
            const Address active_cm = c->active_cm_addr.load(std::memory_order_acquire);
            if (c->runclamp_on.load(std::memory_order_acquire) && active_cm &&
                reinterpret_cast<Address>(cm) == active_cm && speed > 900.0f) {
                speed = c->runclamp_native.load(std::memory_order_acquire);
            }
        } catch (...) {}
    }
    if (orig) {
        using SetSpeedFn = void (*)(void*, float);
        reinterpret_cast<SetSpeedFn>(orig)(cm, speed);
    }
}

// ---------------- Persistence (anomaly.config + ConfigSaveQueue) ----------------

std::string SerializeSettings(bool always_on) {
    return always_on ? "{\"shinkuPermanentRage\":true}" : "{\"shinkuPermanentRage\":false}";
}

void LoadSettings(Context& c, const Host& host, const AnomalyHostApiV1* api) {
    c.config = QueryService<AnomalyConfigServiceV1>(host, ANOMALY_CONFIG_SERVICE_V1_ID);
    const auto* json = QueryService<AnomalyJsonServiceV1>(host, ANOMALY_JSON_SERVICE_V1_ID);
    if (!c.config || !c.config->register_schema || !c.config->read || !c.config->write_atomic) {
        c.config = nullptr;
        return;
    }
    Handle schema_handle{};
    const AnomalyByteSpanV1 schema_bytes{
        reinterpret_cast<const std::uint8_t*>(kSettingsSchemaJson.data()), kSettingsSchemaJson.size()};
    if (!Succeeded(c.config->register_schema(c.config->user, StringView(kSettingsSchemaId),
            kSettingsSchemaVersion, schema_bytes, &schema_handle))) {
        c.config = nullptr;
        return;
    }
    c.config_queue.Bind(api, c.config, kSettingsSchemaId, kSettingsSchemaVersion);
    std::array<std::uint8_t, 256> buffer{};
    std::uint32_t version{};
    std::size_t size = buffer.size();
    if (!Succeeded(c.config->read(c.config->user, StringView(kSettingsSchemaId), &version,
            {buffer.data(), buffer.size()}, &size)) ||
        version != kSettingsSchemaVersion || size == 0 || size > buffer.size()) {
        return;
    }
    if (!json || !json->parse || !json->object_find || !json->boolean_value || !json->release) {
        return;
    }
    Handle root{};
    if (!Succeeded(json->parse(json->user, {reinterpret_cast<const char*>(buffer.data()), size}, &root))) {
        return;
    }
    Handle field{};
    if (Succeeded(json->object_find(json->user, root, StringView("shinkuPermanentRage"), &field))) {
        std::int32_t value{};
        if (Succeeded(json->boolean_value(json->user, field, &value))) {
            c.always_on.store(value != 0, std::memory_order_release);
        }
        static_cast<void>(json->release(json->user, field));
    }
    static_cast<void>(json->release(json->user, root));
}

// ---------------- Efficiency attribute locking (Game thread only) ----------------

std::int32_t EffOffsetOnClass(const Context& c, Address cls, std::int32_t& base_off, std::int32_t& cur_off) {
    if (!cls) return 0;
    const auto data_size = static_cast<std::int32_t>(c.layout.attribute_data_size);
    const std::int32_t off = PropInChain(c, cls, "StrengthUseEfficiency", "StructProperty", data_size);
    if (off > 0) {
        base_off = static_cast<std::int32_t>(c.layout.attribute_base_value);
        cur_off = static_cast<std::int32_t>(c.layout.attribute_current_value);
        return off;
    }
    return 0;
}

void AddEffAttr(Context& c, Address attr) {
    if (!attr || c.eff_count >= static_cast<int>(c.eff_entries.size())) return;
    const LiveObject owner = CaptureLiveObject(c, attr);
    if (!owner.handle.id) return;
    std::int32_t base_off{}, cur_off{};
    const std::int32_t off = EffOffsetOnClass(c, owner.object_class, base_off, cur_off);
    if (!off) return;
    const Address eff = attr + off;
    for (int i = 0; i < c.eff_count; ++i) {
        if (c.eff_entries[i].attr_address == eff) return;
    }
    float orig_base{}, orig_cur{};
    if (!Read(c, eff + base_off, orig_base) || !Read(c, eff + cur_off, orig_cur) ||
        !std::isfinite(orig_base) || !std::isfinite(orig_cur)) {
        return;
    }
    c.eff_entries[c.eff_count++] = {owner, eff, base_off, cur_off, orig_base, orig_cur};
}

void ResolveEfficiency(Context& c, Address pawn, Address state) {
    if (c.eff_count > 0 || (!state && !pawn)) return;
    constexpr std::array<std::string_view, 5> kDirectAttrProps{
        "AbilityAttributeSet", "CharacterAttribute", "DefaultMovementAttributeSet",
        "FirstJumpMovementAttributeSet", "SecondJumpMovementAttributeSet"};
    for (Address obj : {pawn, state}) {
        if (!obj) continue;
        const Address cls = Pointer(c, obj + c.layout.object_class);
        if (!cls) continue;
        for (std::string_view prop : kDirectAttrProps) {
            const auto off = PropInChain(c, cls, prop, "ObjectProperty", sizeof(Address));
            if (!off) continue;
            if (const Address attr = Pointer(c, obj + off)) AddEffAttr(c, attr);
        }
    }
    Address asc{};
    for (Address obj : {pawn, state}) {
        if (!obj) continue;
        const Address cls = Pointer(c, obj + c.layout.object_class);
        if (!cls) continue;
        for (std::string_view prop : {"HTAbilitySystemComponent", "AbilitySystemComponent"}) {
            const auto off = PropInChain(c, cls, prop, "ObjectProperty", sizeof(Address));
            if (off) {
                asc = Pointer(c, obj + off);
                if (asc) break;
            }
        }
        if (asc) break;
    }
    if (!asc) return;
    const Address asc_cls = Pointer(c, asc + c.layout.object_class);
    if (!asc_cls) return;
    const std::int32_t arr_off = PropInChain(c, asc_cls, "SpawnedAttributes", "ArrayProperty", 16);
    if (arr_off > 0) {
        const Address data = Pointer(c, asc + arr_off);
        std::int32_t num{};
        if (data && Read(c, asc + arr_off + c.layout.array_num, num) && num > 0 && num <= 64) {
            for (std::int32_t i = 0; i < num && c.eff_count < static_cast<int>(c.eff_entries.size()); ++i) {
                if (const Address attr = Pointer(c, data + static_cast<Address>(i) * sizeof(Address))) {
                    AddEffAttr(c, attr);
                }
            }
        }
    }
    const auto attr_off = PropInChain(c, asc_cls, "AbilityAttributeSet", "ObjectProperty", sizeof(Address));
    if (attr_off > 0) {
        if (const Address attr = Pointer(c, asc + attr_off)) AddEffAttr(c, attr);
    }
}

void RestoreEfficiency(Context& c) noexcept {
    for (int i = 0; i < c.eff_count; ++i) {
        const auto& e = c.eff_entries[i];
        if (!IsLiveObject(c, e.owner)) continue;
        static_cast<void>(Write(c, e.attr_address + e.base_offset, e.original_base));
        static_cast<void>(Write(c, e.attr_address + e.current_offset, e.original_current));
    }
    c.eff_count = 0;
    c.eff_pawn = {};
    c.eff_state = {};
}

void LockEfficiency(Context& c, const LiveObject& pawn, const LiveObject& state) {
    if (!SameLiveObject(c.eff_pawn, pawn) || !SameLiveObject(c.eff_state, state)) {
        if (c.eff_count > 0) RestoreEfficiency(c);
        c.eff_pawn = pawn;
        c.eff_state = state;
        c.eff_found_logged = false;
        c.eff_missing_logged = false;
    }
    if (c.eff_count == 0) ResolveEfficiency(c, pawn.address, state.address);
    if (c.eff_count == 0) {
        if (!c.eff_missing_logged) {
            c.eff_missing_logged = true;
            LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "Infinite Stamina: StrengthUseEfficiency attribute set could not be resolved");
        }
        return;
    }
    if (!c.eff_found_logged) {
        c.eff_found_logged = true;
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "Infinite Stamina: locked StrengthUseEfficiency on %d attribute set(s)",
            c.eff_count);
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, buf);
    }
    for (int i = 0; i < c.eff_count; ++i) {
        const auto& e = c.eff_entries[i];
        if (!IsLiveObject(c, e.owner)) {
            c.eff_count = 0;
            break;
        }
        float base_val{}, cur_val{};
        if (Read(c, e.attr_address + e.base_offset, base_val) && base_val != 0.0f) {
            static_cast<void>(Write(c, e.attr_address + e.base_offset, 0.0f));
        }
        if (Read(c, e.attr_address + e.current_offset, cur_val) && cur_val != 0.0f) {
            static_cast<void>(Write(c, e.attr_address + e.current_offset, 0.0f));
        }
    }
}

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
    const std::uint64_t now_ms = NowMs();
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

// ---------------- Shinku Rising Flame & movement management (Game thread only) ----------------

bool KeyDown(const AnomalyInputSnapshotV1& input, unsigned vk) noexcept {
    return vk < 256u && (input.keys[vk / 8u] & (1u << (vk % 8u))) != 0;
}

bool PollInput(Context& c, std::uint64_t now_ms, bool& shift_down, bool& ctrl_down, bool& q_down) noexcept {
    shift_down = false;
    ctrl_down = false;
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
    ctrl_down = ((snap.modifiers & ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0) ||
                KeyDown(snap, VK_LCONTROL) || KeyDown(snap, VK_RCONTROL);
    q_down = KeyDown(snap, 'Q');
    return true;
}

void SynthesizeQTap() noexcept {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = static_cast<WORD>('Q');
    inputs[0].ki.wScan = 0x10;
    inputs[0].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = static_cast<WORD>('Q');
    inputs[1].ki.wScan = 0x10;
    static_cast<void>(SendInput(2, inputs, sizeof(INPUT)));
}

bool UpdateSprintIntent(SprintIntent& s, bool shift, bool press_move, std::uint64_t now_ms) noexcept {
    if (shift && press_move) {
        s.active = true;
        s.last_ms = now_ms;
    } else if (s.active && now_ms - s.last_ms > 120) {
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
    const Address orig = c.shinku_setter_hook.original;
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
        if (Read(c, tag_array + c.layout.array_num, tag_count)) {
            const int tries = (tag_count > 0 && tag_count < 8) ? tag_count : 2;
            for (int i = 0; i < tries && ReadShinkuState(c, logic, state) && state == 2; ++i) {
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

void WriteGait(const Context& c, Address pawn, Address anim, std::uint8_t value) noexcept {
    std::uint8_t cur{};
    if (c.pawn_bindings.gait && Read(c, pawn + c.pawn_bindings.gait, cur) && cur != value) {
        static_cast<void>(Write(c, pawn + c.pawn_bindings.gait, value));
    }
    if (c.pawn_bindings.cur_allowed_gait && Read(c, pawn + c.pawn_bindings.cur_allowed_gait, cur) && cur != value) {
        static_cast<void>(Write(c, pawn + c.pawn_bindings.cur_allowed_gait, value));
    }
    if (anim) {
        if (c.anim_bindings.gait && Read(c, anim + c.anim_bindings.gait, cur) && cur != value) {
            static_cast<void>(Write(c, anim + c.anim_bindings.gait, value));
        }
        if (c.anim_bindings.allowed_gait && Read(c, anim + c.anim_bindings.allowed_gait, cur) && cur != value) {
            static_cast<void>(Write(c, anim + c.anim_bindings.allowed_gait, value));
        }
    }
}

void RestoreJumpZ(Context& c) noexcept {
    if (!c.jump_modified || !c.jump_offset || !IsLiveObject(c, c.jump_cm)) return;
    float current{};
    if (Read(c, c.jump_cm.address + c.jump_offset, current) &&
        std::fabs(current - c.jump_base_value) > 0.5f) {
        static_cast<void>(Write(c, c.jump_cm.address + c.jump_offset, c.jump_base_value));
    }
    c.jump_modified = false;
}

void UpdateShinku(Context& c, Address pawn) {
    const Address logic = FindShinkuLogicObj(c, pawn);
    const Address cm = c.pawn_bindings.character_movement ? Pointer(c, pawn + c.pawn_bindings.character_movement) : 0;
    const Address mesh = c.pawn_bindings.mesh ? Pointer(c, pawn + c.pawn_bindings.mesh) : 0;

    if (cm) {
        const Address cm_cls = Pointer(c, cm + c.layout.object_class);
        if (cm_cls && c.movement_bindings.object_class != cm_cls) {
            c.movement_bindings = {cm_cls};
            c.movement_bindings.max_walk_speed = PropInChain(c, cm_cls, "MaxWalkSpeed", "FloatProperty", sizeof(float));
            c.movement_bindings.jump_z_velocity = PropInChain(c, cm_cls, "JumpZVelocity", "FloatProperty", sizeof(float));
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
                    c.anim_bindings.velocity_length = PropInChain(c, anim_cls, "VelocityLength", "FloatProperty", sizeof(float));
                    c.anim_bindings.gait = EnumOrBytePropInChain(c, anim_cls, "Gait");
                    c.anim_bindings.allowed_gait = EnumOrBytePropInChain(c, anim_cls, "AllowedGait");
                    c.anim_bindings.press_move = BoolPropInChain(c, anim_cls, "bIsPressMove");
                }
            }
        }
    }

    if (!logic || !c.targets.shinku_state_offset) {
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        c.active_logic_addr.store(0, std::memory_order_release);
        c.runclamp_on.store(false, std::memory_order_release);
        c.active_cm_addr.store(0, std::memory_order_release);
        c.last_logic = {};
        return;
    }

    c.last_logic = CaptureLiveObject(c, logic);
    c.active_logic_addr.store(logic, std::memory_order_release);

    std::int32_t state{};
    if (!ReadShinkuState(c, logic, state)) {
        c.shinku_block.store(false, std::memory_order_release);
        c.q_ultra_held.store(false, std::memory_order_release);
        c.runclamp_on.store(false, std::memory_order_release);
        return;
    }

    const std::uint64_t now_ms = NowMs();
    const bool always = c.always_on.load(std::memory_order_acquire);
    const bool in_form = (state == 2);

    bool press_move{};
    if (anim && c.anim_bindings.press_move) {
        static_cast<void>(ReadBool(c, anim, c.anim_bindings.press_move, press_move));
    }

    bool shift_down{}, ctrl_down{}, q_down{};
    const bool input_live = PollInput(c, now_ms, shift_down, ctrl_down, q_down);
    c.q_ultra_held.store(q_down, std::memory_order_release);
    const bool intent = UpdateSprintIntent(c.sprint_intent, shift_down, press_move, now_ms);

    const bool hold = in_form && always;
    if (!in_form) {
        c.shinku_preserved.store(false, std::memory_order_release);
    }
    if (c.prev_hold && !hold) c.off_clean_until_ms = now_ms + 1500;
    if (c.prev_always && !always) c.off_exit_until_ms = now_ms + 1500;

    // Resample walk/run mode on OFF->ON or entering form.
    if (((!c.prev_always && always) || (!c.prev_in_form && in_form)) &&
        cm && c.movement_bindings.max_walk_speed) {
        float mw{};
        if (Read(c, cm + c.movement_bindings.max_walk_speed, mw)) {
            if (mw > 40.0f && mw < 200.0f) c.walk_mode = true;
            else if (mw >= 600.0f && mw < 900.0f) c.walk_mode = false;
        }
    }

    c.prev_hold = hold;
    c.prev_always = always;
    c.prev_in_form = in_form;
    c.shinku_block.store(hold, std::memory_order_release);

    // Allow Q ultimate to trigger when permanently in Rising Flame form: leave form on a fresh
    // focused Q press and synthesize a fresh Q tap so the game sees the ultimate condition ready.
    if (always && in_form && input_live && q_down && !c.q_prev) {
        c.shinku_block.store(false, std::memory_order_release);
        if (ExitShinkuForm(c, logic)) {
            SynthesizeQTap();
        }
    }
    c.q_prev = q_down;

    if (!always && in_form && (now_ms < c.off_exit_until_ms || c.shinku_preserved.load(std::memory_order_acquire))) {
        static_cast<void>(ExitShinkuForm(c, logic));
    }

    if (!always && !in_form && cm && c.movement_bindings.max_walk_speed && now_ms < c.off_clean_until_ms) {
        float mw{};
        if (Read(c, cm + c.movement_bindings.max_walk_speed, mw) && mw > 900.0f) {
            static_cast<void>(Write(c, cm + c.movement_bindings.max_walk_speed, 700.0f));
            WriteGait(c, pawn, anim, 2);
        }
    }

    if (ctrl_down && !c.ctrl_prev) {
        c.walk_mode = !c.walk_mode;
    }
    c.ctrl_prev = ctrl_down;

    const bool normal_run = always && in_form && press_move && !intent;
    const float run_value = c.walk_mode ? 90.0f : 700.0f;
    c.active_cm_addr.store(cm, std::memory_order_release);
    c.runclamp_native.store(run_value, std::memory_order_release);
    c.runclamp_on.store(normal_run, std::memory_order_release);

    if (normal_run && cm && c.movement_bindings.max_walk_speed) {
        float mw{};
        if (Read(c, cm + c.movement_bindings.max_walk_speed, mw) && mw != run_value) {
            static_cast<void>(Write(c, cm + c.movement_bindings.max_walk_speed, run_value));
        }
        WriteGait(c, pawn, anim, c.walk_mode ? 1 : 2);
    }

    // Jump height boost inside Rising Flame form when enabled, restored on exit or OFF.
    if (cm && c.movement_bindings.jump_z_velocity) {
        float jz{};
        if (Read(c, cm + c.movement_bindings.jump_z_velocity, jz) && std::isfinite(jz)) {
            const bool restore_now = (c.jump_prev_form && !in_form) || (!c.jump_initialized && !in_form);
            c.jump_initialized = true;
            c.jump_prev_form = in_form;
            if (!in_form && !c.jump_modified && jz > 0.0f && jz < 4200.0f) {
                c.jump_base_value = jz;
            }
            if ((restore_now || (!always && !in_form)) && c.jump_modified &&
                std::fabs(jz - c.jump_base_value) > 0.5f) {
                static_cast<void>(Write(c, cm + c.movement_bindings.jump_z_velocity, c.jump_base_value));
                c.jump_modified = false;
            }
            if (always && in_form && jz < 3000.0f) {
                c.jump_cm = CaptureLiveObject(c, cm);
                c.jump_offset = c.movement_bindings.jump_z_velocity;
                static_cast<void>(Write(c, cm + c.movement_bindings.jump_z_velocity, 4300.0f));
                c.jump_modified = true;
            }
        }
    }
}

void ClearActivePlayerRefs(Context& c) noexcept {
    c.pawn_bindings = {};
    c.state_bindings = {};
    c.eff_count = 0;
    c.eff_pawn = {};
    c.eff_state = {};
    c.hud_last_widget = 0;
    c.hud_collapsed = false;
    c.hud_target_widget.store(0, std::memory_order_release);
    c.shinku_block.store(false, std::memory_order_release);
    c.q_ultra_held.store(false, std::memory_order_release);
    c.active_logic_addr.store(0, std::memory_order_release);
    c.runclamp_on.store(false, std::memory_order_release);
    c.active_cm_addr.store(0, std::memory_order_release);
    c.last_logic = {};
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
        Report(c, "status.pawn_class", "Could not read the controlled character class");
        return;
    }
    if (c.pawn_bindings.object_class != pawn_class) {
        c.pawn_bindings = {pawn_class};
        const Address pawn_owner = FindClass(c, pawn_class, "Pawn");
        c.pawn_bindings.player_state = Property(c, pawn_owner, "PlayerState", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.controller = PropInChain(c, pawn_class, "Controller", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.mesh = PropInChain(c, pawn_class, "Mesh", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.character_movement = PropInChain(c, pawn_class, "CharacterMovement", "ObjectProperty", sizeof(Address));
        c.pawn_bindings.custom_logic_list = PropInChain(c, pawn_class, "CustomLogicObjList", "ArrayProperty", 16);
        c.pawn_bindings.gait = EnumOrBytePropInChain(c, pawn_class, "Gait");
        c.pawn_bindings.cur_allowed_gait = EnumOrBytePropInChain(c, pawn_class, "CurAllowedGait");
    }
    if (!c.pawn_bindings.player_state) {
        Warn(c);
        return;
    }
    const Address state = Pointer(c, pawn + c.pawn_bindings.player_state);
    if (!state) {
        c.eff_count = 0;
        c.eff_pawn = {};
        c.eff_state = {};
        c.hud_last_widget = 0;
        c.hud_collapsed = false;
        c.hud_target_widget.store(0, std::memory_order_release);
        Report(c, "status.no_state", "Waiting for the character's player state");
        return;
    }
    const Address state_class = Pointer(c, state + c.layout.object_class);
    if (!state_class) {
        Report(c, "status.state_class", "Could not read the player state class");
        return;
    }
    if (c.state_bindings.object_class != state_class) {
        c.state_bindings = {state_class};
        const Address owner = FindClass(c, state_class, "HTPlayerState");
        c.state_bindings.strength_current = Property(c, owner, "StrengthCurrent", "FloatProperty", sizeof(float));
        c.state_bindings.strength_max = Property(c, owner, "StrengthMax", "FloatProperty", sizeof(float));
    }
    const auto& fields = c.state_bindings;
    if (!fields.strength_current || !fields.strength_max || fields.strength_current == fields.strength_max) {
        Warn(c);
        return;
    }
    float current{}, maximum{};
    if (!Read(c, state + fields.strength_current, current) || !Read(c, state + fields.strength_max, maximum) ||
        !std::isfinite(current) || !std::isfinite(maximum) || current < 0.0f || maximum <= 0.0f) {
        Warn(c);
        return;
    }

    const LiveObject live_pawn = CaptureLiveObject(c, pawn);
    const LiveObject live_state = CaptureLiveObject(c, state);
    if (live_pawn.handle.id && live_state.handle.id) {
        LockEfficiency(c, live_pawn, live_state);
    }
    HideStrengthBar(c, pawn, pawn_class);
    UpdateShinku(c, pawn);

    // Preserve over-cap stamina; refill whenever stamina drops below maximum.
    if (current + 0.001f < maximum) {
        const auto written = c.core->write_memory(c.core->user, state + fields.strength_current,
            {reinterpret_cast<const std::uint8_t*>(&maximum), sizeof(maximum)});
        if (!Succeeded(written)) {
            Report(c, "status.write", "Could not refill stamina (status {0})", written.code);
            return;
        }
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
    if (!Succeeded(c.hooks->create(c.hooks->user, &req, &slot.original, &slot.handle)) ||
        !slot.handle.id || !slot.original) {
        slot = {};
        return false;
    }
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
        slot = {};
    }
    return status;
}

AnomalyStatusV1 ReleaseResources(Context& c) noexcept {
    AnomalyStatusV1 result = Ok();
    auto merge = [&result](AnomalyStatusV1 s) {
        if (Succeeded(result) && !Succeeded(s)) result = s;
    };
    merge(ReleaseHook(c, c.max_walk_speed_hook));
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
    c.runclamp_on.store(false, std::memory_order_release);
    c.runclamp_native.store(700.0f, std::memory_order_release);
    c.active_cm_addr.store(0, std::memory_order_release);
    {
        std::scoped_lock lock(c.rage_ref_mutex);
        c.rage_def_ref = {};
        c.rage_asc_ref = {};
    }
    c.prev_hold = false;
    c.prev_always = c.always_on.load(std::memory_order_acquire);
    c.prev_in_form = false;
    c.walk_mode = false;
    c.ctrl_prev = false;
    c.q_prev = false;
    c.off_clean_until_ms = 0;
    c.off_exit_until_ms = 0;
    c.sprint_intent = {};
    c.jump_cm = {};
    c.jump_offset = 0;
    c.jump_modified = false;
    c.jump_prev_form = false;
    c.jump_initialized = false;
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
        c.runclamp_on.store(false, std::memory_order_release);
        c.hud_target_widget.store(0, std::memory_order_release);

        if (IsLiveObject(c, c.last_logic) &&
            (c.shinku_preserved.load(std::memory_order_acquire) || c.always_on.load(std::memory_order_acquire))) {
            static_cast<void>(ExitShinkuForm(c, c.last_logic.address));
        }
        RestoreJumpZ(c);
        RestoreEfficiency(c);
        ClearActivePlayerRefs(c);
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
        try { Warn(c); } catch (...) {}
    }
}

void ANOMALY_CALL Draw(void* raw, const AnomalyUiServiceV1* ui) noexcept {
    if (!raw || !ui) return;
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!c.running.load(std::memory_order_acquire) || c.stopping.load(std::memory_order_acquire)) return;
        constexpr std::size_t kRequiredUiSize = offsetof(AnomalyUiServiceV1, checkbox) + sizeof(ui->checkbox);
        if (ui->struct_size < kRequiredUiSize || !ui->begin_window || !ui->end_window || !ui->checkbox) {
            return;
        }
        const auto title = c.localizer.Text("window.title", "Infinite Stamina");
        UiWindow window(ui, title, &c.ui_open, 0u);
        if (!window) return;

        int checked = c.always_on.load(std::memory_order_acquire) ? 1 : 0;
        const auto toggle_label = c.localizer.Text(
            "settings.shinku_always_on", "Shinku permanent Rising Flame and infinite sprint");
        if (ui->checkbox(ui->user, StringView(toggle_label), &checked)) {
            const bool next = (checked != 0);
            c.always_on.store(next, std::memory_order_release);
            static_cast<void>(c.config_queue.Queue(SerializeSettings(next)));
        }

        const auto draw_text = [&](std::string_view text) {
            if (ui->struct_size >= offsetof(AnomalyUiServiceV1, text_wrapped) + sizeof(ui->text_wrapped) &&
                ui->text_wrapped) {
                ui->text_wrapped(ui->user, StringView(text));
            } else if (ui->text) {
                ui->text(ui->user, StringView(text));
            }
        };

        const auto controls = c.localizer.Text(
            "help.shinku_controls",
            "When enabled: Shift sprints indefinitely and Ctrl toggles slow walk / run; disabling restores native behavior");
        draw_text(controls);

        const bool shinku_hooks_ready = c.shinku_setter_hook.handle.id != 0 && c.buff_remove_hook.handle.id != 0;
        if (!shinku_hooks_ready) {
            const auto hint = c.localizer.Text(
                "status.shinku_unavailable",
                "Shinku form hooks are not active; basic infinite stamina remains active");
            draw_text(hint);
        }
    } catch (...) {}
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!api || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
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
        LoadSettings(*c, host, api);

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
        ResetRunState(c);
        c.stopping.store(false, std::memory_order_release);

        status = c.lifecycle->register_stop_cleanup(c.lifecycle->user, StopCleanup, raw, &c.stop_cleanup);
        if (!Succeeded(status)) {
            return status;
        }

        g_active_context.store(&c, std::memory_order_release);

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

        if (c.targets.set_max_walk_speed) {
            if (!InstallHook(c, c.max_walk_speed_hook, c.targets.set_max_walk_speed,
                    reinterpret_cast<void*>(&HookSetMaxWalkSpeed), "infinite-stamina-max-walk-speed")) {
                LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "Infinite Stamina: max walk speed hook unavailable");
            }
        }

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
        c.runclamp_on.store(false, std::memory_order_release);
        c.hud_target_widget.store(0, std::memory_order_release);
        static_cast<void>(c.config_queue.Flush());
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
        StringView(kPluginVersion), Load, Start, Stop, Unload, Update, Draw, nullptr};
    return Ok();
}
