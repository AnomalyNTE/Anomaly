#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace infinite_stamina {
using namespace anomaly::sdk;
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;

// Only the engine's reflection layout is versioned here. Gameplay offsets are
// resolved by property name and type, never copied from the dumped player layout.
struct Layout {
    std::uint32_t object_class{}, object_name{}, super{}, properties{}, struct_size{};
    std::uint32_t field_class{}, field_class_name{}, field_next{}, field_name{};
    std::uint32_t array_dim{}, element_size{}, property_offset{};
    std::uint32_t object_index{}, object_outer{}, children{}, ufield_next{};
    std::uint32_t function_num_parms{}, function_parms_size{}, function_return_offset{};
};

Layout ParseLayout(const Profile& profile) {
    return {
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
        profile.Value("objectInternalIndex", 4096, 4),
        profile.Value("objectOuter", 4096, alignof(Address)),
        profile.Value("structChildren", 4096, alignof(Address)),
        profile.Value("ufieldNext", 4096, alignof(Address)),
        profile.Value("functionNumParms", 4096),
        profile.Value("functionParmsSize", 4096, 2),
        profile.Value("functionReturnOffset", 4096, 2)};
}

struct Binding {
    Address object_class{};
    std::int32_t first{}, second{};
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : localizer(api) {}
    Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5ProcessEventServiceV1* events{};
    const AnomalyNtePlayerServiceV1* player{};
    Layout layout;
    std::atomic<bool> running{false};
    // Game domain only. Cache reflected class metadata, never instance pointers.
    Handle get_pawn{};
    Handle notify_strength{};
    Binding pawn_fields{}, strength_fields{};
    std::string_view last_status;
    std::uint32_t last_code{};
    bool update_reported{}, refill_reported{};
};

template<class T> const T* Service(Host host, const char* id) noexcept {
    const auto* service = host.Query<T>(id).get();
    return service && service->struct_size >= sizeof(T) ? service : nullptr;
}

template<class T> bool Read(const Context& c, Address address, T& value) noexcept {
    return address && Succeeded(c.core->read_memory(c.core->user, address,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}

Address Pointer(const Context& c, Address address) noexcept {
    Address value{};
    return Read(c, address, value) ? value : 0;
}

std::string Name(const Context& c, Address address) {
    std::uint32_t id{};
    std::array<char, 256> text{};
    std::size_t size = text.size();
    if (!Read(c, address, id) || !Succeeded(c.names->resolve_utf8(
            c.names->user, id, text.data(), &size)) || size < 2 || size > text.size()) return {};
    return {text.data(), size - 1};
}

Address FindClass(const Context& c, Address type, std::string_view name) {
    for (unsigned depth = 0; type && depth < 32; ++depth) {
        if (Name(c, type + c.layout.object_name) == name) return type;
        type = Pointer(c, type + c.layout.super);
    }
    return 0;
}

// snapshot_at supplies a real registry handle, including generation and serial.
// Never fabricate a UObject handle from a borrowed address.
Handle ObjectHandle(const Context& c, Address object) {
    std::int32_t index{};
    std::uint32_t name{};
    AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
    if (!Read(c, object + c.layout.object_index, index) || index < 0 ||
        !Read(c, object + c.layout.object_name, name) ||
        !Succeeded(c.objects->snapshot_at(c.objects->user, static_cast<std::uint32_t>(index), &snapshot)) ||
        snapshot.name_id != name) return {};
    return snapshot.handle;
}

// HTGame_parameters.hpp: OnRep_StrengthCurrent(float OldValue), no return.
// Validate the actual UFunction and its sole scalar parameter before dispatch.
Handle StrengthNotifier(const Context& c, Address owner) {
    if (!owner) return {};
    Address function = Pointer(c, owner + c.layout.children);
    for (unsigned count = 0; function && count < 4096; ++count) {
        if (Name(c, function + c.layout.object_name) == "OnRep_StrengthCurrent") {
            const Address type = Pointer(c, function + c.layout.object_class);
            std::uint8_t parameter_count{};
            std::uint16_t size{}, return_offset{};
            if (!type || Name(c, type + c.layout.object_name) != "Function" ||
                Pointer(c, function + c.layout.object_outer) != owner ||
                !Read(c, function + c.layout.function_num_parms, parameter_count) || parameter_count != 1 ||
                !Read(c, function + c.layout.function_parms_size, size) || size != sizeof(float) ||
                !Read(c, function + c.layout.function_return_offset, return_offset) || return_offset != UINT16_MAX)
                return {};
            const Address parameter = Pointer(c, function + c.layout.properties);
            const Address parameter_type = parameter ? Pointer(c, parameter + c.layout.field_class) : 0;
            std::int32_t dimension{}, element{}, offset{};
            Address next_parameter{};
            if (!parameter_type || Name(c, parameter_type + c.layout.field_class_name) != "FloatProperty" ||
                Name(c, parameter + c.layout.field_name) != "OldValue" ||
                !Read(c, parameter + c.layout.array_dim, dimension) || dimension != 1 ||
                !Read(c, parameter + c.layout.element_size, element) || element != sizeof(float) ||
                !Read(c, parameter + c.layout.property_offset, offset) || offset != 0 ||
                !Read(c, parameter + c.layout.field_next, next_parameter) || next_parameter != 0) return {};
            return ObjectHandle(c, function);
        }
        function = Pointer(c, function + c.layout.ufield_next);
    }
    return {};
}

// The declared owner, scalar dimension, field class, alignment and owner size
// must all match. A BoolProperty with a four-byte element is not a float.
std::int32_t Property(const Context& c, Address owner, std::string_view name,
                      std::string_view field_type, std::int32_t size) {
    if (!owner) return 0;
    std::int32_t owner_size{};
    if (!Read(c, owner + c.layout.struct_size, owner_size) || owner_size <= size ||
        owner_size > 1024 * 1024) return 0;
    Address field = Pointer(c, owner + c.layout.properties);
    for (unsigned count = 0; field && count < 4096; ++count) {
        if (Name(c, field + c.layout.field_name) == name) {
            const Address type = Pointer(c, field + c.layout.field_class);
            std::int32_t dimension{}, element{}, offset{};
            if (!type || Name(c, type + c.layout.field_class_name) != field_type ||
                !Read(c, field + c.layout.array_dim, dimension) || dimension != 1 ||
                !Read(c, field + c.layout.element_size, element) || element != size ||
                !Read(c, field + c.layout.property_offset, offset) || offset <= 0 ||
                offset % size || offset > owner_size - size) return 0;
            return offset;
        }
        field = Pointer(c, field + c.layout.field_next);
    }
    return 0;
}

void Report(Context& c, std::string_view key, std::string_view fallback,
            std::uint32_t code = ANOMALY_STATUS_V1_UNAVAILABLE) {
    if (c.last_status == key && c.last_code == code) return;
    c.last_status = key;
    c.last_code = code;
    const auto value = std::to_string(code);
    const std::array<std::string_view,1> args{value};
    const auto message = c.localizer.Format(key, fallback, args);
    c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, StringView(message));
}

void Warn(Context& c) {
    Report(c, "status.unavailable",
        "Stamina refill is unavailable: the player layout, values or memory access could not be validated");
}

// Engine_parameters.hpp: Controller_K2_GetPawn is one pointer return, no inputs.
struct GetPawnParams { Address result{}; };
static_assert(sizeof(GetPawnParams) == 8 && offsetof(GetPawnParams, result) == 0);

void Refill(Context& c) {
    Handle controller{};
    const auto player_status = c.player->get_object_handles(c.player->user, nullptr, &controller);
    if (!Succeeded(player_status) || !controller.id) {
        c.pawn_fields = {};
        c.strength_fields = {};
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
    GetPawnParams params;
    const auto invoked = c.events->invoke(c.events->user, controller, c.get_pawn, &params, sizeof(params));
    if (!Succeeded(invoked)) {
        c.get_pawn = {};
        Report(c, "status.invoke", "Could not query the controlled character (status {0})", invoked.code);
        return;
    }
    // The returned pointer is borrowed only for this synchronous Game callback.
    // Re-read both pawn and PlayerState every tick, including after respawns.
    if (!params.result) {
        c.pawn_fields = {};
        c.strength_fields = {};
        Report(c, "status.no_pawn", "Waiting for a controlled character");
        return;
    }
    const Address pawn_class = Pointer(c, params.result + c.layout.object_class);
    if (!pawn_class) { Report(c, "status.pawn_class", "Could not read the controlled character class"); return; }
    if (c.pawn_fields.object_class != pawn_class) {
        c.pawn_fields = {pawn_class};
        const Address owner = FindClass(c, pawn_class, "Pawn");
        c.pawn_fields.first = Property(c, owner, "PlayerState", "ObjectProperty", sizeof(Address));
    }
    if (!c.pawn_fields.first) { Warn(c); return; }
    const Address state = Pointer(c, params.result + c.pawn_fields.first);
    if (!state) { Report(c, "status.no_state", "Waiting for the character's player state"); return; }
    const Address state_class = Pointer(c, state + c.layout.object_class);
    if (!state_class) { Report(c, "status.state_class", "Could not read the player state class"); return; }
    if (c.strength_fields.object_class != state_class) {
        c.strength_fields = {state_class};
        c.notify_strength = {};
        const Address owner = FindClass(c, state_class, "HTPlayerState");
        c.strength_fields.first = Property(c, owner, "StrengthCurrent", "FloatProperty", sizeof(float));
        c.strength_fields.second = Property(c, owner, "StrengthMax", "FloatProperty", sizeof(float));
    }
    const auto& fields = c.strength_fields;
    if (!fields.first || !fields.second || fields.first == fields.second) { Warn(c); return; }
    float current{}, maximum{};
    if (!Read(c, state + fields.first, current) || !Read(c, state + fields.second, maximum) ||
        !std::isfinite(current) || !std::isfinite(maximum) || current < 0 || maximum <= 0) {
        Warn(c);
        return;
    }
    // Preserve temporary over-cap stamina. Only refill the consumed resource;
    // neither the maximum nor consumption/recovery tuning is modified.
    if (current < maximum) {
        const Handle state_handle = ObjectHandle(c, state);
        if (!state_handle.id) {
            Report(c, "status.state_handle", "The local player state is no longer registered");
            return;
        }
        // Native UClass addresses can stay stable while registry handles expire.
        // Resolve independently of the layout cache, including after a failed lookup.
        if (!c.notify_strength.id || c.notify_strength.generation != state_handle.generation)
            c.notify_strength = StrengthNotifier(c, FindClass(c, state_class, "HTPlayerState"));
        if (!c.notify_strength.id) {
            Report(c, "status.notify_layout", "The stamina change notification ABI could not be validated");
            return;
        }
        const auto written = c.core->write_memory(c.core->user, state + fields.first,
            {reinterpret_cast<const std::uint8_t*>(&maximum), sizeof(maximum)});
        if (!Succeeded(written)) {
            Report(c, "status.write", "Could not refill stamina (status {0})", written.code);
            return;
        }
        // The game's OnRep broadcasts OldValue/current to the stamina bar and
        // gameplay listeners. A memory write alone leaves those listeners stale.
        float old_value = current;
        const auto notified = c.events->invoke(c.events->user, state_handle, c.notify_strength,
            &old_value, sizeof(old_value));
        if (!Succeeded(notified)) {
            c.notify_strength = {};
            Report(c, "status.notify", "Could not publish the stamina change (status {0})", notified.code);
            return;
        }
        if (!c.refill_reported) {
            float observed{};
            if (!Read(c, state + fields.first, observed) || observed != maximum) {
                Report(c, "status.readback", "Stamina refill could not be confirmed");
                return;
            }
            c.refill_reported = true;
            const auto before = std::to_string(current), after = std::to_string(observed);
            const std::array<std::string_view,2> args{before, after};
            const auto message = c.localizer.Format("status.refilled", "Stamina refill confirmed: {0} -> {1}", args);
            c.core->log(c.core->user, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, StringView(message));
        }
    }
    Report(c, "status.active", "Stamina refill is active", ANOMALY_STATUS_V1_OK);
}

void ANOMALY_CALL Update(void* raw, double) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Context*>(raw);
    if (!c.running.load(std::memory_order_acquire)) return;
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

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!api || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
        const Host host(api);
        c->core = Service<AnomalyCoreServiceV1>(host, ANOMALY_CORE_SERVICE_V1_ID);
        c->names = Service<AnomalyUe5NamesServiceV1>(host, ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        c->objects = Service<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        c->events = Service<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        c->player = Service<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        if (!c->core || !c->core->read_memory || !c->core->write_memory || !c->core->log ||
            !c->names || !c->names->resolve_utf8 || !c->objects || !c->objects->find_exact || !c->objects->snapshot_at ||
            !c->events || !c->events->invoke || !c->player || !c->player->get_object_handles)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        auto profile = LoadProfile(host, "compatibility.profile.json",
            {"nte", "HTGame.exe", ".text", "infinite-stamina-v1"});
        if (!profile) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->layout = ParseLayout(profile.value());
        *output = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    c.get_pawn = {};
    c.notify_strength = {};
    c.pawn_fields = {};
    c.strength_fields = {};
    c.last_status = {};
    c.update_reported = c.refill_reported = false;
    c.running.store(true, std::memory_order_release);
    return Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, std::uint32_t) noexcept {
    if (!raw) return Ok();
    auto& c = *static_cast<Context*>(raw);
    c.running.store(false, std::memory_order_release);
    // Stopping ends the refill. Restoring an old stamina value would undo
    // legitimate regeneration; there are no persistent game changes to undo.
    return Ok();
}

void ANOMALY_CALL Unload(void* raw) noexcept { delete static_cast<Context*>(raw); }
} // namespace infinite_stamina

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) noexcept {
    using namespace infinite_stamina;
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.infinite-stamina"), StringView("Infinite Stamina"), StringView("Anomaly"),
        StringView("1.0.0"), Load, Start, Stop, Unload, Update, nullptr, nullptr};
    return Ok();
}
