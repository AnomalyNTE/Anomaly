// Standalone adaptation of b1anktool/volleyball, originally from AnomalyUltimate.
#include <anomaly/sdk/config_save_queue.hpp>
#include <anomaly/sdk/localization.hpp>
#include "native_layout.hpp"
#include "match_plan.hpp"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <string_view>

namespace {

using anomaly::sdk::StringView;
using anomaly::sdk::Succeeded;
using volleyball::RawArray;
using Handle = AnomalyGenerationHandleV1;

constexpr std::int32_t kMinimumWinningLead = 3;
constexpr std::int32_t kWinningScore = 7;
constexpr std::int32_t kOpponentScoreMin = 0;
constexpr std::int32_t kOpponentScoreMax = 4;
constexpr std::int32_t kObjectiveRecordCount = 32;
constexpr std::size_t kMaximumNameBytes = 1024;
constexpr std::string_view kSettingsSchemaId = "volleyball-win-settings";
constexpr std::uint32_t kSettingsSchemaVersion = 1;
constexpr std::size_t kMaximumSettingsBytes = 512;
constexpr std::uint32_t kDefaultHotkey = 'X';
constexpr std::string_view kSettingsSchema = R"json(
{
  "type":"object",
  "additionalProperties":false,
  "required":["hotkey"],
  "properties":{"hotkey":{"type":"integer","minimum":0,"maximum":255}}
}
)json";

struct RawName final {
    std::int32_t comparison_index{};
    std::uint32_t number{};
};

struct RawMap final {
    RawArray elements{};
    std::uint32_t allocation_inline[4]{};
    std::uintptr_t allocation_secondary{};
    std::int32_t allocation_num_bits{};
    std::int32_t allocation_max_bits{};
    std::int32_t num_free_indices{};
};

enum class State : std::uint32_t {
    WaitingForRuntime = 0,
    Ready = 1,
    Running = 2,
    Succeeded = 3,
    NoWorld = 4,
    NoMatch = 5,
    NoCharacter = 6,
    Incompatible = 7,
    Failed = 8,
    ProfileUnavailable,
    ScoreOutOfRange,
    RecordUnavailable,
};

struct Function final {
    void* address{};
    Handle handle{};
};

struct Functions final {
    Function get_manager{};
    Function get_character{};
    Function get_team_index{};
    Function get_team_score{};
    Function award_point{};
    Function is_match_ended{};
    Function force_win{};
};

struct Context final {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyConfigServiceV1* config{};
    const AnomalyInputServiceV1* input{};
    const AnomalyUe5ProcessEventServiceV1* events{};
    anomaly::sdk::Localizer localizer;
    anomaly::sdk::ConfigSaveQueue settings;
    volleyball::NativeLayout layout;
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyUe5BuildServiceV1* build{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5WorldServiceV1* world{};
    AnomalyGenerationHandleV1 settings_schema{};
    AnomalyGenerationHandleV1 hotkey{};
    std::atomic_bool pending{};
    std::atomic_bool capturing_hotkey{};
    std::atomic_bool runtime_ready{};
    std::atomic_bool hotkey_conflict{};
    std::atomic<State> state{State::WaitingForRuntime};
    std::atomic_uint32_t hotkey_key{kDefaultHotkey};
    std::uintptr_t g_objects_address{};
    std::uintptr_t g_world_address{};
    double discovery_delay{};
};

struct Runtime final {
    void* world{};
    void* controller{};
    void* player_state{};
};

template <typename Struct, typename Field>
bool HasField(const Struct* value, const std::size_t offset) noexcept {
    return value != nullptr && value->struct_size >= offset + sizeof(Field);
}

template <typename Service>
const Service* Query(
    const AnomalyHostApiV1* host, const char* id, const std::uint32_t version) noexcept {
    return anomaly::sdk::Host(host).Query<Service>(id, version).get();
}

bool CoreReady(const AnomalyCoreServiceV1* service) noexcept {
    return HasField<AnomalyCoreServiceV1,
               decltype(AnomalyCoreServiceV1::write_memory)>(
               service, offsetof(AnomalyCoreServiceV1, write_memory)) &&
        service->read_memory != nullptr && service->write_memory != nullptr;
}

bool ConfigReady(const AnomalyConfigServiceV1* service) noexcept {
    return HasField<AnomalyConfigServiceV1,
                    decltype(AnomalyConfigServiceV1::write_atomic)>(
               service, offsetof(AnomalyConfigServiceV1, write_atomic)) &&
        service->register_schema != nullptr && service->read != nullptr &&
        service->write_atomic != nullptr;
}

bool InputReady(const AnomalyInputServiceV1* service) noexcept {
    return HasField<AnomalyInputServiceV1,
                    decltype(AnomalyInputServiceV1::release_hotkey)>(
               service, offsetof(AnomalyInputServiceV1, release_hotkey)) &&
        service->was_pressed != nullptr && service->register_hotkey != nullptr &&
        service->release_hotkey != nullptr;
}

AnomalyByteSpanV1 Bytes(const std::string_view value) noexcept {
    return {reinterpret_cast<const std::uint8_t*>(value.data()), value.size()};
}

bool ValidHotkey(const std::uint32_t key) noexcept {
    return key == 0 || (key < 256U && key != VK_ESCAPE &&
        !(key >= VK_LBUTTON && key <= VK_XBUTTON2));
}

void QueueSettings(Context& context) {
    const auto key = context.hotkey_key.load(std::memory_order_acquire);
    const auto document = nlohmann::json{{"hotkey", key}}.dump();
    static_cast<void>(context.settings.Queue(document));
}

bool LoadSettings(Context& context) noexcept {
    try {
        std::uint32_t version{};
        std::size_t size{};
        const auto status = context.config->read(
            context.config->user, StringView(kSettingsSchemaId),
            &version, {nullptr, 0}, &size);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) return true;
        if (status.code != ANOMALY_STATUS_V1_OK || size == 0 ||
            size > kMaximumSettingsBytes) {
            return false;
        }
        std::string document(size, '\0');
        std::size_t copied = size;
        if (context.config->read(
                context.config->user, StringView(kSettingsSchemaId),
                &version, {reinterpret_cast<std::uint8_t*>(document.data()), document.size()},
                &copied).code != ANOMALY_STATUS_V1_OK ||
            copied == 0 || copied > document.size()) {
            return false;
        }
        const auto json = nlohmann::json::parse(document.begin(), document.begin() + copied);
        if (!json.is_object() || json.size() != 1 || !json.contains("hotkey") ||
            !json.at("hotkey").is_number_unsigned() || json.at("hotkey") > 255) return false;
        const auto key = json.at("hotkey").get<std::uint32_t>();
        if (version != kSettingsSchemaVersion || !ValidHotkey(key)) return false;
        context.hotkey_key.store(key, std::memory_order_release);
        return true;
    } catch (...) {
        return false;
    }
}

std::string HotkeyName(const anomaly::sdk::Localizer& localizer, const std::uint32_t key) {
    if (key == 0) return localizer.Text("hotkey.none", "Unbound");
    if (key >= '0' && key <= '9') return std::string(1, static_cast<char>(key));
    if (key >= 'A' && key <= 'Z') return std::string(1, static_cast<char>(key));
    if (key >= VK_F1 && key <= VK_F24) {
        return localizer.Format("hotkey.function", "F{0}",
                                std::array<std::string_view, 1>{std::to_string(key - VK_F1 + 1U)});
    }
    switch (key) {
    case VK_SPACE: return localizer.Text("hotkey.space", "Space");
    case VK_SHIFT: return localizer.Text("hotkey.shift", "Shift");
    case VK_CONTROL: return localizer.Text("hotkey.ctrl", "Ctrl");
    case VK_MENU: return localizer.Text("hotkey.alt", "Alt");
    default: return localizer.Format("hotkey.other", "Key {0}",
                                     std::array<std::string_view, 1>{std::to_string(key)});
    }
}

void ANOMALY_CALL FullStarsHotkey(
    void* user, AnomalyGenerationHandleV1, const AnomalyInputSnapshotV1*) noexcept {
    auto* context = static_cast<Context*>(user);
    if (context != nullptr && context->runtime_ready.load(std::memory_order_acquire) &&
        !context->capturing_hotkey.load(std::memory_order_acquire)) {
        context->pending.store(true, std::memory_order_release);
    }
}

bool RegisterHotkey(
    Context& context, const std::uint32_t key, AnomalyGenerationHandleV1& handle) {
    handle = {};
    if (key == 0) return true;
    AnomalyHotkeySpecV1 spec{sizeof(spec)};
    spec.virtual_key = key;
    spec.flags = ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS |
        ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED;
    const std::string id = "volleyball-win-full-stars-" + std::to_string(key);
    spec.id = StringView(id);
    const auto status = context.input->register_hotkey(
        context.input->user, &spec, FullStarsHotkey, &context, &handle);
    if (Succeeded(status) && handle.id != 0) return true;
    handle = {};
    return false;
}

void ReleaseHotkey(Context& context) noexcept {
    if (context.hotkey.id != 0) {
        static_cast<void>(context.input->release_hotkey(context.input->user, context.hotkey));
    }
    context.hotkey = {};
}

bool ReplaceHotkey(Context& context, const std::uint32_t key) {
    const auto current = context.hotkey_key.load(std::memory_order_acquire);
    if (key == current) return true;
    AnomalyGenerationHandleV1 replacement{};
    if (!RegisterHotkey(context, key, replacement)) return false;
    const auto previous = context.hotkey;
    if (previous.id != 0 && context.input->release_hotkey(
            context.input->user, previous).code != ANOMALY_STATUS_V1_OK) {
        static_cast<void>(context.input->release_hotkey(context.input->user, replacement));
        return false;
    }
    context.hotkey = replacement;
    context.hotkey_key.store(key, std::memory_order_release);
    QueueSettings(context);
    return true;
}

void CaptureHotkey(Context& context) {
    int pressed{};
    if (context.input->was_pressed(context.input->user, VK_ESCAPE, &pressed).code ==
            ANOMALY_STATUS_V1_OK && pressed != 0) {
        context.capturing_hotkey.store(false, std::memory_order_release);
        return;
    }
    for (std::uint32_t key = 1; key < 256U; ++key) {
        if (!ValidHotkey(key)) continue;
        pressed = 0;
        if (context.input->was_pressed(context.input->user, key, &pressed).code ==
                ANOMALY_STATUS_V1_OK && pressed != 0) {
            context.hotkey_conflict.store(!ReplaceHotkey(context, key), std::memory_order_release);
            context.capturing_hotkey.store(false, std::memory_order_release);
            return;
        }
    }
}

bool FrameworkReady(const AnomalyUe5FrameworkServiceV1* service) noexcept {
    return HasField<AnomalyUe5FrameworkServiceV1,
               decltype(AnomalyUe5FrameworkServiceV1::is_game_thread)>(
               service, offsetof(AnomalyUe5FrameworkServiceV1, is_game_thread)) &&
        service->is_game_thread != nullptr;
}

bool NamesReady(const AnomalyUe5NamesServiceV1* service) noexcept {
    return HasField<AnomalyUe5NamesServiceV1,
               decltype(AnomalyUe5NamesServiceV1::resolve_utf8)>(
               service, offsetof(AnomalyUe5NamesServiceV1, resolve_utf8)) &&
        service->resolve_utf8 != nullptr;
}

bool ObjectsReady(const AnomalyUe5ObjectsServiceV1* service) noexcept {
    return HasField<AnomalyUe5ObjectsServiceV1,
               decltype(AnomalyUe5ObjectsServiceV1::find_exact)>(
               service, offsetof(AnomalyUe5ObjectsServiceV1, find_exact)) &&
        service->snapshot_at != nullptr && service->snapshot_by_handle != nullptr && service->find_exact != nullptr;
}

bool WorldReady(const AnomalyUe5WorldServiceV1* service) noexcept {
    return HasField<AnomalyUe5WorldServiceV1,
               decltype(AnomalyUe5WorldServiceV1::snapshot)>(
               service, offsetof(AnomalyUe5WorldServiceV1, snapshot)) &&
        service->current != nullptr && service->snapshot != nullptr;
}

bool IsReadable(const void* address, const std::size_t size = sizeof(void*)) noexcept {
    if (address == nullptr || size == 0) return false;
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) != sizeof(info) ||
        info.State != MEM_COMMIT || (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0) {
        return false;
    }
    const auto begin = reinterpret_cast<std::uintptr_t>(address);
    const auto region_end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
    return begin <= region_end && size <= region_end - begin;
}

bool CopyRead(const void* address, void* destination, std::size_t size) noexcept {
    if (!IsReadable(address, size)) return false;
    __try {
        std::memcpy(destination, address, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

template <typename T>
bool Read(const void* address, T& value) noexcept {
    return CopyRead(address, &value, sizeof(T));
}

template <typename T>
bool Write(const Context& context, void* address, const T& value) noexcept {
    return address != nullptr &&
        context.core->write_memory(
            context.core->user, reinterpret_cast<std::uintptr_t>(address),
            {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}).code ==
            ANOMALY_STATUS_V1_OK;
}

bool ResolveName(
    const AnomalyUe5NamesServiceV1* names, const std::uint32_t name_id,
    std::string& value) noexcept {
    value.clear();
    std::size_t size{};
    if (names->resolve_utf8(names->user, name_id, nullptr, &size).code !=
            ANOMALY_STATUS_V1_OK ||
        size <= 1 || size > kMaximumNameBytes) {
        return false;
    }
    try {
        std::string resolved(size, '\0');
        if (names->resolve_utf8(names->user, name_id, resolved.data(), &size).code !=
                ANOMALY_STATUS_V1_OK ||
            size == 0 || size > resolved.size()) {
            return false;
        }
        const auto terminator = resolved.find('\0');
        if (terminator == std::string::npos) return false;
        resolved.resize(terminator);
        value = std::move(resolved);
        return true;
    } catch (...) {
        return false;
    }
}

void* ReadPointer(const void* address) noexcept {
    std::uintptr_t value{};
    return Read(address, value) ? reinterpret_cast<void*>(value) : nullptr;
}

// Both Profile entries are seven-byte x64 MOV instructions with a RIP-relative disp32.
bool ResolveRipRelative(std::uintptr_t instruction, std::uintptr_t& address) noexcept {
    std::int32_t displacement{};
    if (!instruction || !Read(reinterpret_cast<const void*>(instruction + 3), displacement)) return false;
    const auto resolved = static_cast<std::intptr_t>(instruction) + 7 + displacement;
    if (resolved <= 0 || resolved % alignof(void*) != 0) return false;
    address = static_cast<std::uintptr_t>(resolved);
    return true;
}

bool LoadLayout(Context& context) noexcept {
    try {
        anomaly::sdk::ProfileSnapshot snapshot;
        if (!snapshot.Load(context.host, "compatibility.profile.json",
                           {"nte", "HTGame.exe", ".text", "volleyball-win-v1"}, {}, false) ||
            !context.layout.Load(snapshot.Document())) return false;
        std::uintptr_t items{};
        if (!ResolveRipRelative(snapshot.Address("GObjects"), items) ||
            items <= context.layout.registry_items ||
            !ResolveRipRelative(snapshot.Address("GWorld"), context.g_world_address)) return false;
        context.g_objects_address = items - context.layout.registry_items;
        return true;
    } catch (...) { return false; }
}

bool ResolveObject(const Context& context, const AnomalyUe5ObjectSnapshotV1& snapshot,
                   void*& object) noexcept {
    const auto& layout = context.layout;
    const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(snapshot.handle);
    std::uint32_t count{}, serial{}, actual_index{};
    std::uintptr_t chunks{}, chunk{};
    if (!Read(reinterpret_cast<const void*>(context.g_objects_address + layout.registry_count), count) ||
        index >= count || count > 2'000'000 ||
        !Read(reinterpret_cast<const void*>(context.g_objects_address + layout.registry_items), chunks) || !chunks ||
        !Read(reinterpret_cast<const void*>(chunks + index / layout.registry_chunk_size * sizeof(void*)), chunk) ||
        !chunk) return false;
    const auto item = chunk + index % layout.registry_chunk_size * layout.registry_item_stride;
    RawName name{};
    void* address{};
    if (!Read(reinterpret_cast<const void*>(item), address) || !address ||
        !Read(reinterpret_cast<const void*>(item + layout.registry_serial), serial) ||
        serial != ANOMALY_UE5_OBJECT_HANDLE_SERIAL(snapshot.handle) ||
        !Read(static_cast<const std::uint8_t*>(address) + layout.object_index, actual_index) ||
        actual_index != index ||
        !Read(static_cast<const std::uint8_t*>(address) + layout.object_name, name) ||
        name.comparison_index <= 0 || static_cast<std::uint32_t>(name.comparison_index) != snapshot.name_id) {
        return false;
    }
    object = address;
    return true;
}

Handle HandleFor(const Context& context, void* object) noexcept {
    std::uint32_t index{};
    AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
    void* resolved{};
    if (!object || !Read(static_cast<const std::uint8_t*>(object) + context.layout.object_index, index) ||
        !Succeeded(context.objects->snapshot_at(context.objects->user, index, &snapshot)) ||
        !ResolveObject(context, snapshot, resolved) || resolved != object) return {};
    return snapshot.handle;
}

bool ResolveHandle(
    Context& context, const AnomalyGenerationHandleV1 handle, void*& object) noexcept {
    object = nullptr;
    if (handle.id == 0) return false;
    AnomalyUe5ObjectSnapshotV1 snapshot{sizeof(snapshot)};
    if (context.objects->snapshot_by_handle(
            context.objects->user, handle, &snapshot).code != ANOMALY_STATUS_V1_OK ||
        snapshot.handle.id != handle.id || snapshot.handle.generation != handle.generation) {
        return false;
    }
    return ResolveObject(context, snapshot, object);
}

template <std::size_t N>
bool FindExact(
    Context& context, const std::array<std::string_view, N>& paths, void*& object,
    Handle* found = nullptr) noexcept {
    object = nullptr;
    for (const auto path : paths) {
        AnomalyGenerationHandleV1 handle{};
        const auto status = context.objects->find_exact(
            context.objects->user, StringView(path), &handle);
        if (status.code == ANOMALY_STATUS_V1_OK && ResolveHandle(context, handle, object)) {
            if (found) *found = handle;
            return true;
        }
    }
    return false;
}

bool FindPropertyOffset(
    Context& context, void* struct_object, const std::string_view target,
    std::uint32_t& result, std::uint32_t expected_size,
    std::string_view expected_type) noexcept {
    result = 0;
    std::uintptr_t property{};
    if (!struct_object ||
        !Read(reinterpret_cast<const std::uint8_t*>(struct_object) +
                  context.layout.struct_property_link,
              property)) {
        return false;
    }
    std::array<std::uintptr_t, 512> visited{};
    std::size_t visited_count{};
    while (property != 0 && visited_count < visited.size()) {
        for (std::size_t index{}; index < visited_count; ++index) {
            if (visited[index] == property) return false;
        }
        visited[visited_count++] = property;
        RawName property_name{};
        std::int32_t offset{};
        std::uint32_t element_size{};
        std::string name;
        if (Read(reinterpret_cast<const void*>(property + context.layout.field_name), property_name) &&
            property_name.comparison_index > 0 &&
            ResolveName(context.names,
                        static_cast<std::uint32_t>(property_name.comparison_index), name) &&
            Read(reinterpret_cast<const void*>(property + context.layout.property_offset), offset) &&
            offset >= 0 && name == target &&
            Read(reinterpret_cast<const void*>(property + context.layout.property_size), element_size) &&
            element_size == expected_size) {
            auto* type = static_cast<const std::uint8_t*>(
                ReadPointer(reinterpret_cast<const void*>(property + context.layout.field_class)));
            std::uint32_t type_id{};
            std::string kind;
            if (!type || !Read(type + context.layout.field_class_name, type_id) ||
                !ResolveName(context.names, type_id, kind) ||
                (kind != expected_type && !(expected_type == "EnumProperty" && kind == "ByteProperty"))) {
                return false;
            }
            result = static_cast<std::uint32_t>(offset);
            return true;
        }
        std::uintptr_t next{};
        if (!Read(reinterpret_cast<const void*>(property + context.layout.property_next), next) ||
            next == property) {
            return false;
        }
        property = next;
    }
    return false;
}

bool IsA(Context& context, void* object, std::string_view base) noexcept {
    auto cls = object ? ReadPointer(static_cast<const std::uint8_t*>(object) + context.layout.object_class) : nullptr;
    for (int depth = 0; cls && depth < 64; ++depth) {
        RawName raw{};
        std::string name;
        if (!Read(static_cast<const std::uint8_t*>(cls) + context.layout.object_name, raw) ||
            !ResolveName(context.names, static_cast<std::uint32_t>(raw.comparison_index), name)) return false;
        if (name == base) return true;
        auto next = ReadPointer(static_cast<const std::uint8_t*>(cls) + context.layout.struct_super);
        if (next == cls) return false;
        cls = next;
    }
    return false;
}

bool PropertyMatches(Context& context, void* owner, std::string_view name,
                     std::uint32_t offset, std::uint32_t size, std::string_view type) noexcept {
    std::uint32_t found{};
    return FindPropertyOffset(context, owner, name, found, size, type) && found == offset;
}

bool InstancePropertyMatches(Context& context, void* object, std::string_view name,
                             std::uint32_t offset, std::uint32_t size, std::string_view type) noexcept {
    auto cls = object ? ReadPointer(static_cast<const std::uint8_t*>(object) + context.layout.object_class) : nullptr;
    for (int depth = 0; cls && depth < 64; ++depth) {
        if (PropertyMatches(context, cls, name, offset, size, type)) return true;
        auto next = ReadPointer(static_cast<const std::uint8_t*>(cls) + context.layout.struct_super);
        if (next == cls) return false;
        cls = next;
    }
    return false;
}

bool FunctionMatches(Context& context, void* function, std::uint8_t count,
                     std::uint16_t size) noexcept {
    std::uint8_t actual_count{};
    std::uint16_t actual_size{};
    return IsA(context, function, "Function") &&
        Read(static_cast<const std::uint8_t*>(function) + context.layout.function_count, actual_count) && actual_count == count &&
        Read(static_cast<const std::uint8_t*>(function) + context.layout.function_size, actual_size) && actual_size == size;
}

std::string_view MissingRuntimeFeature(const AnomalyUe5BuildServiceV1* build) noexcept {
    if (!build || build->struct_size < offsetof(AnomalyUe5BuildServiceV1, feature_state) + sizeof(build->feature_state) ||
        build->service_version < 1 || !build->feature_state) return "anomaly.ue5.build.feature_state";
    for (const auto feature : {"ue5.objects", "ue5.object-find", "ue5.names", "ue5.functions",
                               "ue5.process-event", "ue5.world"}) {
        if (build->feature_state(build->user, StringView(feature)) != ANOMALY_FEATURE_V1_AVAILABLE) return feature;
    }
    return {};
}

bool RuntimeAvailable(Context& context) noexcept {
    // Game services can be published after the plugin starts.
    const anomaly::sdk::Host host(context.host);
    if (!context.framework) context.framework = host.Query<AnomalyUe5FrameworkServiceV1>(ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID).get();
    if (!context.build) context.build = host.Query<AnomalyUe5BuildServiceV1>(ANOMALY_UE5_BUILD_SERVICE_V1_ID).get();
    if (!context.names) context.names = host.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID).get();
    if (!context.objects) context.objects = host.Query<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID).get();
    if (!context.world) context.world = host.Query<AnomalyUe5WorldServiceV1>(ANOMALY_UE5_WORLD_SERVICE_V1_ID).get();
    if (!context.events) context.events = host.Query<AnomalyUe5ProcessEventServiceV1>(ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID).get();
    return FrameworkReady(context.framework) && context.framework->is_game_thread(context.framework->user) &&
        NamesReady(context.names) && ObjectsReady(context.objects) && WorldReady(context.world) &&
        context.events && context.events->struct_size >= sizeof(*context.events) && context.events->invoke &&
        MissingRuntimeFeature(context.build).empty();
}

bool ValidateFunctions(Context& c, const Functions& f) noexcept {
    return FunctionMatches(c, f.get_manager.address, 1, 8) &&
        PropertyMatches(c, f.get_manager.address, "ReturnValue", 0, 8, "ObjectProperty") &&
        FunctionMatches(c, f.get_character.address, 1, 8) &&
        PropertyMatches(c, f.get_character.address, "ReturnValue", 0, 8, "ObjectProperty") &&
        FunctionMatches(c, f.get_team_index.address, 2, 12) &&
        PropertyMatches(c, f.get_team_index.address, "Character", 0, 8, "ObjectProperty") &&
        PropertyMatches(c, f.get_team_index.address, "ReturnValue", 8, 4, "IntProperty") &&
        FunctionMatches(c, f.get_team_score.address, 2, 8) &&
        PropertyMatches(c, f.get_team_score.address, "TeamIndex", 0, 4, "IntProperty") &&
        PropertyMatches(c, f.get_team_score.address, "ReturnValue", 4, 4, "IntProperty") &&
        FunctionMatches(c, f.award_point.address, 2, 5) &&
        PropertyMatches(c, f.award_point.address, "TeamIndex", 0, 4, "IntProperty") &&
        PropertyMatches(c, f.award_point.address, "ScoreType", 4, 1, "EnumProperty") &&
        FunctionMatches(c, f.is_match_ended.address, 1, 1) &&
        PropertyMatches(c, f.is_match_ended.address, "ReturnValue", 0, 1, "BoolProperty") &&
        FunctionMatches(c, f.force_win.address, 2, 9) &&
        PropertyMatches(c, f.force_win.address, "TestCharacter", 0, 8, "ObjectProperty") &&
        PropertyMatches(c, f.force_win.address, "ReturnValue", 8, 1, "BoolProperty");
}

bool ResolveFunctions(Context& context, Functions& next) noexcept {
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTPlayerState:GetOrCacheVolleyballGameManager"},
            std::string_view{"/Script/HTGame.HTPlayerState.GetOrCacheVolleyballGameManager"}},
            next.get_manager.address, &next.get_manager.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTPlayerController:GetPlayerCharacter"},
            std::string_view{"/Script/HTGame.HTPlayerController.GetPlayerCharacter"}},
            next.get_character.address, &next.get_character.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballGameManager:GetCharacterTeamIndex"},
            std::string_view{"/Script/HTGame.HTVolleyballGameManager.GetCharacterTeamIndex"}},
            next.get_team_index.address, &next.get_team_index.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballGameManager:GetTeamScore"},
            std::string_view{"/Script/HTGame.HTVolleyballGameManager.GetTeamScore"}},
            next.get_team_score.address, &next.get_team_score.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballGameManager:AwardPoint"},
            std::string_view{"/Script/HTGame.HTVolleyballGameManager.AwardPoint"}},
            next.award_point.address, &next.award_point.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballGameManager:IsMatchEnded"},
            std::string_view{"/Script/HTGame.HTVolleyballGameManager.IsMatchEnded"}},
            next.is_match_ended.address, &next.is_match_ended.handle));
    static_cast<void>(FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballGameManager:Test_ForceWin"},
            std::string_view{"/Script/HTGame.HTVolleyballGameManager.Test_ForceWin"}},
            next.force_win.address, &next.force_win.handle));
    return ValidateFunctions(context, next);
}

template <typename Parameters>
bool Invoke(const Context& context, Handle receiver, const Function& function, Parameters* parameters) noexcept {
    return receiver.id && Succeeded(context.events->invoke(context.events->user, receiver,
                                                           function.handle, parameters, sizeof(Parameters)));
}

bool ResolveRuntime(Context& context, Runtime& runtime) noexcept {
    AnomalyGenerationHandleV1 world_handle{};
    AnomalyUe5WorldSnapshotV1 world_snapshot{sizeof(world_snapshot)};
    if (context.world->current(context.world->user, &world_handle).code != ANOMALY_STATUS_V1_OK ||
        context.world->snapshot(
            context.world->user, world_handle, &world_snapshot).code != ANOMALY_STATUS_V1_OK ||
        world_snapshot.handle.id != world_handle.id ||
        world_snapshot.handle.generation != world_handle.generation) {
        return false;
    }
    // World handles belong to the World service generation, not the GObjects generation.
    // Resolve the validated GWorld storage directly so the two handle domains are not mixed.
    if (!Read(reinterpret_cast<const void*>(context.g_world_address), runtime.world) ||
        !IsA(context, runtime.world, "World") ||
        !InstancePropertyMatches(context, runtime.world, "OwningGameInstance", context.layout.world_game_instance, sizeof(void*), "ObjectProperty")) {
        return false;
    }
    auto game_instance = ReadPointer(
        reinterpret_cast<const std::uint8_t*>(runtime.world) + context.layout.world_game_instance);
    RawArray players{};
    if (!IsA(context, game_instance, "GameInstance") ||
        !InstancePropertyMatches(context, game_instance, "LocalPlayers", context.layout.game_instance_local_players, sizeof(RawArray), "ArrayProperty") ||
        !Read(reinterpret_cast<const std::uint8_t*>(game_instance) + context.layout.game_instance_local_players, players) ||
        players.count <= 0 || players.count > 16 || players.capacity < players.count ||
        players.data == 0) {
        return false;
    }
    auto local_player = ReadPointer(reinterpret_cast<const void*>(players.data));
    if (!IsA(context, local_player, "LocalPlayer") ||
        !InstancePropertyMatches(context, local_player, "PlayerController", context.layout.local_player_controller, sizeof(void*), "ObjectProperty")) return false;
    runtime.controller = local_player ? ReadPointer(
        reinterpret_cast<const std::uint8_t*>(local_player) + context.layout.local_player_controller) : nullptr;
    if (!IsA(context, runtime.controller, "HTPlayerController") ||
        !InstancePropertyMatches(context, runtime.controller, "PlayerState", context.layout.controller_player_state, sizeof(void*), "ObjectProperty")) return false;
    runtime.player_state = runtime.controller ? ReadPointer(
        reinterpret_cast<const std::uint8_t*>(runtime.controller) + context.layout.controller_player_state) : nullptr;
    return IsA(context, runtime.player_state, "HTPlayerState");
}

bool MapSlotAllocated(const RawMap& map, const std::int32_t slot) noexcept {
    if (slot < 0 || slot >= map.allocation_num_bits) return false;
    const auto word_index = static_cast<std::uint32_t>(slot) / 32U;
    std::uint32_t word{};
    if (map.allocation_secondary != 0) {
        if (!Read(reinterpret_cast<const void*>(
                      map.allocation_secondary + word_index * sizeof(word)),
                  word)) {
            return false;
        }
    } else {
        if (word_index >= std::size(map.allocation_inline)) return false;
        word = map.allocation_inline[word_index];
    }
    return (word & (1U << (static_cast<std::uint32_t>(slot) & 31U))) != 0;
}

bool ResolveCharacterRecord(
    Context& context, void* manager, void* character, std::uintptr_t& record) noexcept {
    record = 0;
    std::array<std::uint32_t, 4> fields{};
    auto* manager_class = ReadPointer(
        reinterpret_cast<const std::uint8_t*>(manager) + context.layout.object_class);
    void* match_record_struct{};
    void* character_record_struct{};
    std::uint32_t match_record_offset{};
    std::uint32_t characters_offset{};
    if (!manager_class) return false;
    if (!FindPropertyOffset(context, manager_class, "MatchRecord", match_record_offset,
                            context.layout.match_record_size, "StructProperty")) {
        return false;
    }
    if (!FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballMatchRecord"}},
            match_record_struct)) {
        return false;
    }
    if (!FindPropertyOffset(context, match_record_struct, "Characters", characters_offset,
                            context.layout.map_size, "MapProperty")) {
        return false;
    }
    if (!FindExact(context, std::array{
            std::string_view{"/Script/HTGame.HTVolleyballCharacterMatchRecord"}},
            character_record_struct)) {
        return false;
    }
    if (!FindPropertyOffset(context, character_record_struct, "TotalScore", fields[0], sizeof(std::int32_t), "IntProperty") ||
        !FindPropertyOffset(context, character_record_struct, "SpikeScore", fields[1], sizeof(std::int32_t), "IntProperty") ||
        !FindPropertyOffset(context, character_record_struct, "ServeScore", fields[2], sizeof(std::int32_t), "IntProperty") ||
        !FindPropertyOffset(context, character_record_struct, "SpikeCount", fields[3], sizeof(std::int32_t), "IntProperty") ||
        match_record_offset > 0x2000 || match_record_offset % alignof(void*) ||
        characters_offset % alignof(void*) || characters_offset > context.layout.match_record_size - context.layout.map_size) {
        return false;
    }
    // Only a contiguous four-int record can be read and verified as one Scores value.
    for (std::size_t i = 0; i < fields.size(); ++i) {
        if (fields[i] != i * sizeof(std::int32_t)) return false;
    }

    const auto map_address = reinterpret_cast<std::uintptr_t>(manager) +
        match_record_offset + characters_offset;
    RawMap map{};
    const auto& layout = context.layout;
    if (!Read(reinterpret_cast<const void*>(map_address + layout.map_elements), map.elements) ||
        !Read(reinterpret_cast<const void*>(map_address + layout.map_inline_bits), map.allocation_inline) ||
        !Read(reinterpret_cast<const void*>(map_address + layout.map_secondary_bits), map.allocation_secondary) ||
        !Read(reinterpret_cast<const void*>(map_address + layout.map_bit_count), map.allocation_num_bits) ||
        !Read(reinterpret_cast<const void*>(map_address + layout.map_bit_capacity), map.allocation_max_bits) ||
        !Read(reinterpret_cast<const void*>(map_address + layout.map_free_count), map.num_free_indices) ||
        !map.elements.data || map.elements.data % alignof(void*) ||
        map.elements.count <= 0 || map.elements.count > 64 ||
        map.elements.capacity < map.elements.count ||
        map.allocation_num_bits != map.elements.count ||
        map.allocation_max_bits < map.allocation_num_bits || map.num_free_indices < 0 ||
        map.num_free_indices >= map.elements.count) {
        return false;
    }
    for (std::int32_t slot{}; slot < map.elements.count; ++slot) {
        if (!MapSlotAllocated(map, slot)) continue;
        const auto element = map.elements.data +
            static_cast<std::uintptr_t>(slot) * layout.map_stride;
        void* key{};
        if (Read(reinterpret_cast<const void*>(element), key) && key == character) {
            record = element + layout.map_value;
            return true;
        }
    }
    return false;
}

bool PrimeMatchRecord(Context& context, void* manager, void* character) noexcept {
    std::uintptr_t record{};
    if (!ResolveCharacterRecord(context, manager, character, record)) return false;
    volleyball::Scores original{}, next{}, verified{};
    if (!Read(reinterpret_cast<const void*>(record), original)) return false;
    next = original;
    for (auto& value : next) if (value < kObjectiveRecordCount) value = kObjectiveRecordCount;
    if (next == original) return true;
    if (!Write(context, reinterpret_cast<void*>(record), next) ||
        !Read(reinterpret_cast<const void*>(record), verified) || verified != next) {
        static_cast<void>(Write(context, reinterpret_cast<void*>(record), original));
        return false;
    }
    return true;
}

bool QueryTeamScore(
    const Context& context, const Functions& functions, Handle manager, const std::int32_t team_index,
    std::int32_t& score) noexcept {
    struct Parameters final {
        std::int32_t team_index{};
        std::int32_t return_value{};
    } parameters{team_index};
    if (!Invoke(context, manager, functions.get_team_score, &parameters)) return false;
    score = parameters.return_value;
    return true;
}

std::int32_t RandomOpponentScore(
    const void* manager, const void* character, std::int32_t minimum) {
    const auto tick = GetTickCount64();
    const auto manager_bits = reinterpret_cast<std::uintptr_t>(manager);
    const auto character_bits = reinterpret_cast<std::uintptr_t>(character);
    std::seed_seq seed{
        static_cast<std::uint32_t>(tick), static_cast<std::uint32_t>(tick >> 32U),
        static_cast<std::uint32_t>(manager_bits), static_cast<std::uint32_t>(manager_bits >> 32U),
        static_cast<std::uint32_t>(character_bits), static_cast<std::uint32_t>(character_bits >> 32U)};
    std::mt19937 generator(seed);
    std::uniform_int_distribution<std::int32_t> distribution(
        minimum, kOpponentScoreMax);
    return distribution(generator);
}

bool BuildWinningScore(const Context& context, const Functions& functions, Handle manager,
                       const std::int32_t team, const std::int32_t target_opponent_score,
                       const volleyball::ScorePlan& plan) noexcept {
    const auto opponent = 1 - team;
    std::int32_t local_score{}, opponent_score{};
    struct AwardParameters final {
        std::int32_t team_index{};
        std::uint8_t score_type{};
    } award{opponent, static_cast<std::uint8_t>(context.layout.match_ball_ground)};  // BallGround
    for (std::int32_t point = 0; point < plan.opponent_points; ++point) {
        if (!Invoke(context, manager, functions.award_point, &award)) return false;
    }
    award.team_index = team;
    for (std::int32_t point = 0; point < plan.local_points; ++point) {
        if (!Invoke(context, manager, functions.award_point, &award)) return false;
    }

    if (!QueryTeamScore(context, functions, manager, team, local_score) ||
        !QueryTeamScore(context, functions, manager, opponent, opponent_score) ||
        local_score != kWinningScore || opponent_score != target_opponent_score ||
        local_score - opponent_score < kMinimumWinningLead) {
        return false;
    }
    return true;
}

State Execute(Context& context) {
    Functions functions{};
    if (!ResolveFunctions(context, functions)) return State::Incompatible;
    Runtime runtime{};
    if (!ResolveRuntime(context, runtime)) return State::NoWorld;

    struct PointerResult final { void* return_value{}; } manager_result{};
    if (!Invoke(context, HandleFor(context, runtime.player_state), functions.get_manager, &manager_result) ||
        !IsA(context, manager_result.return_value, "HTVolleyballGameManager")) {
        return State::NoMatch;
    }
    PointerResult character_result{};
    if (!Invoke(context, HandleFor(context, runtime.controller), functions.get_character, &character_result) ||
        !IsA(context, character_result.return_value, "Character") ||
        !HandleFor(context, character_result.return_value).id) {
        return State::NoCharacter;
    }
    const auto manager = HandleFor(context, manager_result.return_value);
    // Verify a live match and membership before any record or score mutation.
    struct MatchEndedParameters { std::uint8_t return_value{}; } ended{};
    struct TeamParameters {
        void* character{};
        std::int32_t return_value{-1};
    } team{character_result.return_value};
    std::int32_t local_score{}, opponent_score{};
    if (!Invoke(context, manager, functions.is_match_ended, &ended) || ended.return_value ||
        !Invoke(context, manager, functions.get_team_index, &team) ||
        (team.return_value != 0 && team.return_value != 1) ||
        !QueryTeamScore(context, functions, manager, team.return_value, local_score) ||
        !QueryTeamScore(context, functions, manager, 1 - team.return_value, opponent_score)) {
        return State::NoMatch;
    }
    if (opponent_score < kOpponentScoreMin || opponent_score > kOpponentScoreMax) return State::ScoreOutOfRange;
    const auto target = RandomOpponentScore(manager_result.return_value, character_result.return_value, opponent_score);
    volleyball::ScorePlan plan{};
    if (!volleyball::PlanScores(team.return_value, local_score, opponent_score, target, plan))
        return State::ScoreOutOfRange;
    if (!PrimeMatchRecord(context, manager_result.return_value, character_result.return_value))
        return State::RecordUnavailable;
    if (!BuildWinningScore(context, functions, manager, team.return_value, target, plan) ||
        !Invoke(context, manager, functions.is_match_ended, &ended)) return State::Failed;

    if (!ended.return_value) {
        struct ForceWinParameters final {
            void* character{};
            std::uint8_t return_value{};
        } force_win{character_result.return_value};
        if (!Invoke(context, manager, functions.force_win, &force_win) || !force_win.return_value ||
            !Invoke(context, manager, functions.is_match_ended, &ended) || !ended.return_value)
            return State::Failed;
    }
    return State::Succeeded;
}

std::string StateText(const anomaly::sdk::Localizer& localizer, State state) {
    switch (state) {
    case State::Ready: return localizer.Text("status.ready", "Start a volleyball match, then use the button or hotkey.");
    case State::Running: return localizer.Text("status.running", "Finishing the match...");
    case State::Succeeded: return localizer.Text("status.success", "Match finished. Winning score verified.");
    case State::NoWorld: return localizer.Text("status.world", "Waiting for the local player.");
    case State::NoMatch: return localizer.Text("status.match", "Join a match in progress first.");
    case State::NoCharacter: return localizer.Text("status.character", "Your volleyball character is not ready.");
    case State::Incompatible: return localizer.Text("status.incompatible", "Volleyball functions or parameters did not match.");
    case State::ProfileUnavailable: return localizer.Text("status.profile", "Volleyball profile unavailable or incompatible.");
    case State::ScoreOutOfRange: return localizer.Text("status.score", "Requires 0-6 points on your team and 0-4 on the other team.");
    case State::RecordUnavailable: return localizer.Text("status.record", "Could not verify your match record. No points were added.");
    case State::Failed: return localizer.Text("status.failed", "Could not confirm the result. Check the match in game.");
    default: return localizer.Text("status.waiting", "Waiting for game services.");
    }
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** plugin_context) noexcept {
    if (!host || !plugin_context || host->api_major != ANOMALY_PLUGIN_API_V1_MAJOR)
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *plugin_context = nullptr;
    try {
        auto context = std::make_unique<Context>();
        context->localizer = anomaly::sdk::Localizer(host);
        context->host = host;
        context->core = Query<AnomalyCoreServiceV1>(
            host, ANOMALY_CORE_SERVICE_V1_ID, ANOMALY_CORE_SERVICE_V1_VERSION);
        context->config = Query<AnomalyConfigServiceV1>(
            host, ANOMALY_CONFIG_SERVICE_V1_ID, ANOMALY_CONFIG_SERVICE_V1_VERSION);
        context->input = Query<AnomalyInputServiceV1>(
            host, ANOMALY_INPUT_SERVICE_V1_ID, ANOMALY_INPUT_SERVICE_V1_VERSION);
        if (!CoreReady(context->core) || !ConfigReady(context->config) || !InputReady(context->input))
            return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
        const auto schema_status = context->config->register_schema(
            context->config->user, StringView(kSettingsSchemaId), kSettingsSchemaVersion,
            Bytes(kSettingsSchema), &context->settings_schema);
        if (!Succeeded(schema_status) || !context->settings_schema.id || !LoadSettings(*context))
            return {ANOMALY_STATUS_V1_FAILED, 0, {}};
        context->settings.Bind(host, context->config, kSettingsSchemaId, kSettingsSchemaVersion);
        if (!LoadLayout(*context)) context->state = State::ProfileUnavailable;
        *plugin_context = context.release();
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, {}}; }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* plugin_context) noexcept {
    if (!plugin_context) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    try {
        auto& context = *static_cast<Context*>(plugin_context);
        if (context.state == State::ProfileUnavailable) return anomaly::sdk::Ok();
        if (!RegisterHotkey(context, context.hotkey_key.load(), context.hotkey)) {
            // Keep the button usable and leave the stored preference intact.
            context.hotkey_key = 0;
            context.hotkey_conflict = true;
        }
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED, 0, {}}; }
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* plugin_context, std::uint32_t) noexcept {
    if (!plugin_context) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    auto& context = *static_cast<Context*>(plugin_context);
    context.pending = false;
    context.capturing_hotkey = false;
    context.runtime_ready = false;
    ReleaseHotkey(context);
    if (!context.settings.Flush()) return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    return anomaly::sdk::Ok();
}

void ANOMALY_CALL Unload(void* plugin_context) noexcept {
    delete static_cast<Context*>(plugin_context);
}

void ANOMALY_CALL Update(void* plugin_context, double delta_seconds) noexcept {
    if (!plugin_context) return;
    auto& context = *static_cast<Context*>(plugin_context);
    try {
        if (context.state == State::ProfileUnavailable) return;
        if (context.capturing_hotkey) CaptureHotkey(context);
        const bool requested = context.pending.exchange(false);
        if (!requested) {
            if (context.runtime_ready) return;
            context.discovery_delay -= delta_seconds;
            if (context.discovery_delay > 0) return;
            context.discovery_delay = 1.0;
        }
        context.runtime_ready = RuntimeAvailable(context);
        if (!context.runtime_ready) {
            context.state = State::WaitingForRuntime;
            return;
        }
        if (!requested) {
            context.state = State::Ready;
            return;
        }
        // Resolve all UE functions and objects for this one request only.
        context.state = State::Running;
        context.state = Execute(context);
    } catch (...) { context.state = State::Failed; }
}

void DrawPanel(Context& context, const AnomalyUiServiceV1* ui) {
    const auto& localizer = context.localizer;
    const auto state = context.state.load();
    const auto status = StateText(localizer, state);
    ui->text(ui->user, StringView(status));
    if (state == State::ProfileUnavailable) return;
    if (context.capturing_hotkey) {
        const auto label = localizer.Label("hotkey.capture", "Press a key (Esc to cancel)", "volleyball-hotkey");
        if (ui->button(ui->user, StringView(label), 0.0F, 0.0F)) context.capturing_hotkey = false;
    } else {
        const auto key_name = HotkeyName(localizer, context.hotkey_key.load());
        auto label = localizer.Format("hotkey.label", "Hotkey: {0}", std::array<std::string_view, 1>{key_name});
        label.append("###volleyball-hotkey");
        if (ui->button(ui->user, StringView(label), 0.0F, 0.0F)) context.capturing_hotkey = true;
    }
    if (context.hotkey_conflict) {
        ui->text(ui->user, StringView(localizer.Text("hotkey.conflict", "Key unavailable. Choose another key.")));
    }
    const bool enabled = context.runtime_ready && !context.capturing_hotkey && state != State::Running;
    const auto button = localizer.Label("action.finish", "Finish with full stars", "volleyball-full-stars");
    if (ui->button_enabled(ui->user, StringView(button), 0.0F, 0.0F, enabled) && enabled) context.pending = true;
}

void ANOMALY_CALL Draw(void* plugin_context, const AnomalyUiServiceV1* ui) noexcept {
    if (!plugin_context || !HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::button_enabled)>(
            ui, offsetof(AnomalyUiServiceV1, button_enabled)) || ui->service_version < ANOMALY_UI_SERVICE_V1_VERSION ||
        !ui->begin_window || !ui->end_window || !ui->text || !ui->button || !ui->button_enabled) return;
    auto& context = *static_cast<Context*>(plugin_context);
    try {
        int open = 1;
        const auto title = context.localizer.Text("window.title", "Volleyball Win");
        anomaly::sdk::UiWindow window(ui, title, &open);
        if (window && open) DrawPanel(context, ui);
        else context.capturing_hotkey = false;
    } catch (...) { context.capturing_hotkey = false; }
}

}  // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* const descriptor) noexcept {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {
        sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.volleyball-win"), StringView("Volleyball Win"), StringView("anomaly"),
        StringView("1.0.0"), Load, Start, Stop, Unload, Update, Draw, nullptr};
    return anomaly::sdk::Ok();
}
