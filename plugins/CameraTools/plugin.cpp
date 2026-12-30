#include "anomaly/sdk/localization.hpp"
#include "anomaly/sdk/cpp.hpp"
#include "camera_tools_profile.hpp"
#include <anomaly/sdk/camera_control.hpp>

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <string_view>

namespace {

using namespace camera_tools_profile;

constexpr std::uint32_t kCameraPriority = 1;
constexpr std::string_view kSettingsSchemaId = "camera-tools-settings-v1";
constexpr std::uint32_t kSettingsSchemaVersion = 1;
constexpr std::size_t kMaximumSettingsBytes = 2048;
constexpr std::uint64_t kSettingsSaveDelayMilliseconds = 500;
constexpr double kDegreesToRadians = 3.14159265358979323846 / 180.0;
constexpr double kDefaultDistance = 0.0;
// 0 leaves the game's own lens alone; other values are lens degrees.
constexpr float kDefaultFov = 0.0F;
constexpr float kMinimumFov = 15.0F;
constexpr float kMaximumFov = 170.0F;
constexpr float kDefaultSpeed = 800.0F;
constexpr std::uint32_t kDefaultTeleportKey = '1';
constexpr float kMinimumSpeed = 100.0F;
constexpr float kMaximumSpeed = 5000.0F;
constexpr double kBoostMultiplier = 4.0;
constexpr std::uint32_t kForwardKey = 'W';
constexpr std::uint32_t kBackwardKey = 'S';
constexpr std::uint32_t kLeftKey = 'A';
constexpr std::uint32_t kRightKey = 'D';
constexpr std::uint32_t kUpKey = VK_SPACE;
constexpr std::uint32_t kDownKey = VK_SHIFT;
constexpr std::uint32_t kBoostKey = VK_CONTROL;
constexpr std::string_view kSettingsSchema = R"json(
{
  "type":"object",
  "additionalProperties":false,
  "required":["distance","freeCameraEnabled","speed","toggle"],
  "properties":{
    "distance":{"type":"number","minimum":0.0},
    "fov":{"type":"number","minimum":0.0,"maximum":170.0,"default":0.0},
    "freeCameraEnabled":{"type":"boolean"},
    "blockForcedRotation":{"type":"boolean","default":false},
    "unclampView":{"type":"boolean","default":true},
    "lodFollowsCamera":{"type":"boolean","default":false},
    "speed":{"type":"number","minimum":100.0,"maximum":5000.0},
    "toggle":{"type":"integer","minimum":1,"maximum":255},
    "teleport":{"type":"integer","minimum":1,"maximum":255}
  }
}
)json";

using CameraViewPointFn = void(ANOMALY_CALL *)(void *, double *, double *);
using ControllerInputKeyFn = bool(ANOMALY_CALL *)(void *, const void *);
// AHTPlayerCameraManager::ProcessViewRotation(float, FRotator&, FRotator&).
// Both SDKs use three doubles for FRotator; the second argument is in XMM1.
using ProcessViewRotationFn = void(ANOMALY_CALL *)(void *, float, double *, double *);

struct Context final {
  const AnomalyHostApiV1 *host{};
  anomaly::sdk::Localizer localizer;
  const AnomalyCoreServiceV1 *core{};
  const AnomalyConfigServiceV1 *config{};
  const AnomalyInputServiceV1 *input{};
  const AnomalyUiServiceV1 *ui{};
  const AnomalySignatureServiceV1 *signature{};
  const AnomalyHookServiceV1 *hook{};
  const AnomalySchedulerServiceV1 *scheduler{};
  AnomalyGenerationHandleV1 settings_schema{};
  AnomalyGenerationHandleV1 toggle_hotkey{};
  AnomalyGenerationHandleV1 teleport_hotkey{};
  AnomalyGenerationHandleV1 view_point_hook{};
  anomaly::sdk::CameraControl camera_control;
  std::atomic_bool controls_view{};
  AnomalyGenerationHandleV1 input_key_hook{};
  AnomalyGenerationHandleV1 process_rotation_hook{};
  std::uintptr_t process_rotation_original{};
  std::uintptr_t process_rotation_target{};
  std::atomic_bool block_forced_rotation{};
  // Lifts the pitch and yaw limits of the view the player drives; the same manual rotation as
  // the forced-rotation block, but for a camera that only allows a small cone.
  std::atomic_bool unclamp_view{true};
  std::atomic<std::uintptr_t> rotation_manager{};
  std::atomic_bool manual_rotation_valid{};
  std::array<std::atomic<double>, 3> manual_rotation{};
  std::atomic<double> distance{kDefaultDistance};
  std::atomic<float> fov{kDefaultFov};
  std::atomic<float> fov_game{};
  std::atomic_bool fov_restore{};
  // The POV the game's own lens was read from, so it is read once per POV and never after a write.
  std::atomic<std::uintptr_t> fov_game_pov{};
  std::atomic<float> speed{kDefaultSpeed};
  std::atomic<std::uint32_t> toggle_key{VK_F6};
  std::atomic<std::uint32_t> teleport_key{kDefaultTeleportKey};
  std::atomic_bool capturing_toggle{};
  std::atomic_bool capturing_teleport{};
  // Persisting settings happens on a Worker task, so the pending handle is guarded and the
  // in-flight flag keeps one save at a time.
  std::mutex save_mutex;
  AnomalyGenerationHandleV1 save_task{};
  std::atomic_bool save_in_flight{};
  std::atomic_bool enabled{};
  std::atomic_bool configured_enabled{};
  std::atomic_bool active{};
  std::atomic_bool camera_position_valid{};
  std::atomic_bool streaming_source_follows_camera{};
  bool streaming_source_armed{};
  bool streaming_source_unavailable_reported{};
  const AnomalyUe5StreamingSourceServiceV1 *streaming_source{};
  std::atomic_bool developer_mode{};
  std::atomic_bool teleport_pending{};
  std::atomic<std::uint32_t> teleport_status{ANOMALY_STATUS_V1_UNAVAILABLE};
  std::atomic<std::uint64_t> settings_revision{};
  std::atomic<std::uint64_t> persisted_settings_revision{};
  std::atomic<std::uint64_t> settings_changed_at{};
  std::uintptr_t view_point_original{};
  std::uintptr_t input_key_original{};
  std::uintptr_t g_world_address{};
  std::uintptr_t f_name_pool_address{};
  std::uintptr_t view_point_target{};
  // Logged once per failed target so a tick-loop retry does not spam the log.
  std::uintptr_t view_point_failure_target{};
  bool view_point_failure_reported{};
  std::uintptr_t input_key_target{};
  std::atomic<std::uintptr_t> camera_manager{};
  std::atomic<std::uintptr_t> camera_pov{};
  std::atomic<std::uintptr_t> input_controller{};
  std::array<std::atomic<double>, 3> position{};
  std::array<std::atomic<double>, 3> rotation{};
  std::array<std::atomic<double>, 3> observed_rotation{};
  std::array<std::atomic<double>, 3> teleport_position{};
};

std::atomic<Context *> g_active{};

template <typename Struct, typename Field>
bool HasField(const Struct *value, const std::size_t offset) noexcept {
  return value != nullptr && value->struct_size >= offset + sizeof(Field);
}

AnomalyStatusV1 Status(const std::uint32_t code,
                       const std::string_view message = {}) noexcept {
  return {code, 0, {message.data(), message.size()}};
}

AnomalyByteSpanV1 Bytes(const std::string_view value) noexcept {
  return {reinterpret_cast<const std::uint8_t *>(value.data()), value.size()};
}

bool CoreReady(const AnomalyCoreServiceV1 *service) noexcept {
  return HasField<AnomalyCoreServiceV1,
                  decltype(AnomalyCoreServiceV1::read_memory)>(
             service, offsetof(AnomalyCoreServiceV1, read_memory)) &&
         HasField<AnomalyCoreServiceV1,
                  decltype(AnomalyCoreServiceV1::write_memory)>(
             service, offsetof(AnomalyCoreServiceV1, write_memory)) &&
         service->read_memory != nullptr && service->write_memory != nullptr;
}

bool ConfigReady(const AnomalyConfigServiceV1 *service) noexcept {
  return HasField<AnomalyConfigServiceV1,
                  decltype(AnomalyConfigServiceV1::write_atomic)>(
             service, offsetof(AnomalyConfigServiceV1, write_atomic)) &&
         HasField<AnomalyConfigServiceV1,
                  decltype(AnomalyConfigServiceV1::unregister_schema)>(
             service, offsetof(AnomalyConfigServiceV1, unregister_schema)) &&
         service->register_schema != nullptr && service->read != nullptr &&
         service->write_atomic != nullptr &&
         service->unregister_schema != nullptr;
}

bool InputReady(const AnomalyInputServiceV1 *service) noexcept {
  return HasField<AnomalyInputServiceV1,
                  decltype(AnomalyInputServiceV1::release_hotkey)>(
             service, offsetof(AnomalyInputServiceV1, release_hotkey)) &&
         service->snapshot != nullptr && service->was_pressed != nullptr &&
         service->register_hotkey != nullptr &&
         service->release_hotkey != nullptr;
}

bool UiReady(const AnomalyUiServiceV1 *service) noexcept {
  return HasField<AnomalyUiServiceV1,
                  decltype(AnomalyUiServiceV1::input_double)>(
             service, offsetof(AnomalyUiServiceV1, input_double)) &&
         service->set_next_window_size != nullptr &&
         service->begin_window != nullptr && service->end_window != nullptr &&
         service->text != nullptr && service->button != nullptr &&
         service->checkbox != nullptr && service->input_uint32 != nullptr &&
         service->separator != nullptr && service->begin_table != nullptr &&
         service->table_next_row != nullptr &&
         service->table_next_column != nullptr &&
         service->end_table != nullptr && service->input_double != nullptr;
}

bool DeveloperModeEnabled(const AnomalyUiServiceV1 *service) noexcept {
  return HasField<AnomalyUiServiceV1,
                  decltype(AnomalyUiServiceV1::developer_mode_enabled)>(
             service, offsetof(AnomalyUiServiceV1, developer_mode_enabled)) &&
         service->developer_mode_enabled != nullptr &&
         service->developer_mode_enabled(service->user) != 0;
}

bool CurrentWorld(const AnomalyNteSessionSnapshotV1 &snapshot) noexcept {
  return snapshot.struct_size >= sizeof(snapshot) &&
         snapshot.state == ANOMALY_NTE_SESSION_V1_WORLD_READY &&
         snapshot.world.id != 0 && snapshot.world.generation != 0;
}

bool CurrentPlayer(const AnomalyNtePlayerSnapshotV1 &snapshot) noexcept {
  return snapshot.struct_size >= sizeof(snapshot) &&
         (snapshot.flags & ANOMALY_NTE_SNAPSHOT_V1_VALID) != 0 &&
         (snapshot.flags & (ANOMALY_NTE_SNAPSHOT_V1_STALE |
                            ANOMALY_NTE_SNAPSHOT_V1_PARTIAL)) == 0 &&
         snapshot.handle.id != 0 && snapshot.handle.generation != 0;
}

bool SnapshotPosition(const std::array<std::atomic<double>, 3> &position,
                      std::array<double, 3> &snapshot) noexcept {
  for (std::size_t axis{}; axis != snapshot.size(); ++axis) {
    snapshot[axis] = position[axis].load(std::memory_order_acquire);
    if (!std::isfinite(snapshot[axis])) return false;
  }
  return true;
}

bool SignatureReady(const AnomalySignatureServiceV1 *service) noexcept {
  return HasField<AnomalySignatureServiceV1,
                  decltype(AnomalySignatureServiceV1::resolve)>(
             service, offsetof(AnomalySignatureServiceV1, resolve)) &&
         service->resolve != nullptr;
}

bool SchedulerReady(const AnomalySchedulerServiceV1 *service) noexcept {
  return HasField<AnomalySchedulerServiceV1,
                  decltype(AnomalySchedulerServiceV1::cancel)>(
             service, offsetof(AnomalySchedulerServiceV1, cancel)) &&
         service->schedule != nullptr && service->cancel != nullptr;
}

bool HookReady(const AnomalyHookServiceV1 *service) noexcept {
  return HasField<AnomalyHookServiceV1,
                  decltype(AnomalyHookServiceV1::end_callback)>(
             service, offsetof(AnomalyHookServiceV1, end_callback)) &&
         service->create != nullptr && service->release != nullptr &&
         service->begin_callback != nullptr && service->end_callback != nullptr;
}

void Log(Context &context, const std::uint32_t level,
         const std::string_view message) noexcept {
  if (context.core != nullptr && context.core->log != nullptr) {
    context.core->log(context.core->user, level,
                      anomaly::sdk::StringView(message));
  }
}

template <typename T>
bool Read(Context &context, const std::uintptr_t address, T &value) noexcept {
  if (context.core == nullptr || context.core->read_memory == nullptr ||
      address == 0) {
    return false;
  }
  AnomalyMutableByteSpanV1 destination{reinterpret_cast<std::uint8_t *>(&value),
                                       sizeof(value)};
  return context.core->read_memory(context.core->user, address, destination)
             .code == ANOMALY_STATUS_V1_OK;
}

template <typename T>
bool Write(Context &context, const std::uintptr_t address,
           const T &value) noexcept {
  if (context.core == nullptr || context.core->write_memory == nullptr ||
      address == 0) {
    return false;
  }
  AnomalyByteSpanV1 source{reinterpret_cast<const std::uint8_t *>(&value),
                           sizeof(value)};
  return context.core->write_memory(context.core->user, address, source)
             .code == ANOMALY_STATUS_V1_OK;
}

bool AddAddress(const std::uintptr_t base, const std::uint64_t offset,
                std::uintptr_t &result) noexcept {
  if (base == 0 || offset > (std::numeric_limits<std::uintptr_t>::max)() - base)
    return false;
  result = base + static_cast<std::uintptr_t>(offset);
  return true;
}

bool ResolveSignature(Context &context, const std::string_view pattern,
                      std::uintptr_t &address) noexcept {
  (void)context;
  address = compatibility.Address(pattern);
  return address != 0;
}

bool ResolveRipRelative(Context &context, const std::string_view pattern,
                        const std::uint32_t displacement_offset,
                        const std::uint32_t instruction_size,
                        std::uintptr_t &address) noexcept {
  std::uintptr_t instruction{};
  if (!ResolveSignature(context, pattern, instruction) ||
      displacement_offset > instruction_size ||
      instruction_size - displacement_offset < sizeof(std::int32_t)) {
    return false;
  }
  std::int32_t displacement{};
  if (!Read(context, instruction + displacement_offset, displacement))
    return false;
  const auto resolved =
      static_cast<std::intptr_t>(instruction) + instruction_size + displacement;
  if (resolved <= 0)
    return false;
  address = static_cast<std::uintptr_t>(resolved);
  return true;
}

bool ReadPointerAtOffset(Context &context, const std::uintptr_t base,
                         const std::uint32_t offset,
                         std::uintptr_t &value) noexcept {
  std::uintptr_t address{};
  return AddAddress(base, offset, address) && Read(context, address, value) &&
         value != 0;
}

bool NameEquals(Context &context, const std::uint32_t name_id,
                const std::string_view expected) noexcept {
  if (expected.empty() || expected.size() > 15U)
    return false;
  const auto block_index = name_id >> native_layout.kNameBlockBits;
  const auto entry_offset = name_id & ((1U << native_layout.kNameBlockBits) - 1U);
  std::uintptr_t block{};
  if (!ReadPointerAtOffset(context, context.f_name_pool_address,
                           native_layout.kNamePoolBlocksOffset +
                               block_index * sizeof(std::uintptr_t),
                           block)) {
    return false;
  }
  std::uintptr_t entry{};
  if (!AddAddress(block,
                  static_cast<std::uint64_t>(entry_offset) * native_layout.kNameEntryStride,
                  entry)) {
    return false;
  }
  std::uint16_t header{};
  std::array<char, 16> name{};
  if (!Read(context, entry, header) || (header & 1U) != 0 ||
      (header >> native_layout.kNameLengthShift) != expected.size() ||
      !Read(context, entry + sizeof(header), name)) {
    return false;
  }
  return std::equal(expected.begin(), expected.end(), name.begin());
}

bool MouseAxisNamesValid(Context &context) noexcept {
  return NameEquals(context, native_layout.kMouseXNameId, "MouseX") &&
         NameEquals(context, native_layout.kMouseYNameId, "MouseY") &&
         NameEquals(context, native_layout.kMouse2DNameId, "Mouse2D");
}

bool IsMouseAxisInput(const void *parameters) noexcept {
  if (parameters == nullptr)
    return false;
  const auto *bytes = static_cast<const std::uint8_t *>(parameters);
  const auto name_id = *reinterpret_cast<const std::uint32_t *>(
      bytes + native_layout.kInputKeyEventArgsKeyOffset);
  return name_id == native_layout.kMouseXNameId || name_id == native_layout.kMouseYNameId ||
         name_id == native_layout.kMouse2DNameId;
}

bool ResolveLocalPlayerController(Context &context,
                                  std::uintptr_t &controller) noexcept {
  controller = 0;
  std::uintptr_t world{};
  std::uintptr_t game_instance{};
  std::uintptr_t local_players{};
  std::uintptr_t local_player{};
  return Read(context, context.g_world_address, world) && world != 0 &&
         ReadPointerAtOffset(context, world, native_layout.kWorldGameInstanceOffset,
                             game_instance) &&
         ReadPointerAtOffset(context, game_instance,
                             native_layout.kGameInstanceLocalPlayersOffset, local_players) &&
         Read(context, local_players, local_player) && local_player != 0 &&
         ReadPointerAtOffset(context, local_player,
                             native_layout.kLocalPlayerControllerOffset, controller);
}

bool ResolveActiveCameraManager(Context &context,
                                std::uintptr_t &manager) noexcept {
  manager = 0;
  std::uintptr_t controller{};
  std::uintptr_t vtable{};
  std::uintptr_t view_point{};
  if (!ResolveLocalPlayerController(context, controller) ||
      !ReadPointerAtOffset(context, controller,
                           native_layout.kControllerCameraManagerOffset, manager) ||
      !Read(context, manager, vtable) || !vtable ||
      !ReadPointerAtOffset(context, vtable, native_layout.kCameraViewPointVtableOffset, view_point))
    return false;
  if (context.view_point_hook.id) return view_point == context.view_point_target;
  context.view_point_target = view_point;
  return true;
}

bool ResolveInputController(Context &context,
                            std::uintptr_t &input_controller) noexcept {
  input_controller = 0;
  std::uintptr_t vtable{};
  std::uintptr_t input_key{};
  return ResolveLocalPlayerController(context, input_controller) &&
         Read(context, input_controller, vtable) && vtable != 0 &&
         ReadPointerAtOffset(context, vtable, native_layout.kControllerInputKeyVtableOffset,
                             input_key) &&
         input_key == context.input_key_target;
}

// The framework owns the single streaming-source hook. This plugin only asks for an
// override while the free camera is flying with "scene loads around free camera" enabled,
// and gives it back when the camera stops so other consumers can use it.
bool StreamingSourceMethodsAvailable(
    const AnomalyUe5StreamingSourceServiceV1 *service) noexcept {
  return service != nullptr &&
         service->service_version >= ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_VERSION &&
         HasField<AnomalyUe5StreamingSourceServiceV1,
                  decltype(AnomalyUe5StreamingSourceServiceV1::clear_override)>(
             service, offsetof(AnomalyUe5StreamingSourceServiceV1, clear_override)) &&
         service->set_override != nullptr && service->clear_override != nullptr;
}

void SyncStreamingSourceOverride(Context &context) noexcept {
  const bool follows =
      context.controls_view.load(std::memory_order_acquire) &&
      context.enabled.load(std::memory_order_acquire) &&
      context.active.load(std::memory_order_acquire) &&
      context.streaming_source_follows_camera.load(std::memory_order_acquire);
  // The optional service can be published after this plugin's Load callback.
  if (follows && !StreamingSourceMethodsAvailable(context.streaming_source)) {
    context.streaming_source = anomaly::sdk::Host(context.host).Query<AnomalyUe5StreamingSourceServiceV1>(ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID, ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_VERSION).get();
  }
  if (!StreamingSourceMethodsAvailable(context.streaming_source)) {
    if ((context.streaming_source_armed || follows) &&
        !context.streaming_source_unavailable_reported) {
      context.streaming_source_unavailable_reported = true;
      Log(context, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
          "streaming override unavailable: the anomaly.ue5.streaming-source service "
          "is not published for this Profile");
    }
    context.streaming_source_armed = false;
    return;
  }
  context.streaming_source_unavailable_reported = false;
  if (!follows) {
    if (context.streaming_source_armed) {
      context.streaming_source_armed = false;
      static_cast<void>(context.streaming_source->clear_override(
          context.streaming_source->user));
    }
    return;
  }
  AnomalyUe5StreamingSourceOverrideV1 request{sizeof(request)};
  request.flags = ANOMALY_UE5_STREAMING_SOURCE_OVERRIDE_V1_ROTATION;
  for (std::size_t axis{}; axis != 3; ++axis) {
    request.position[axis] = context.position[axis].load(std::memory_order_acquire);
    request.rotation[axis] = context.rotation[axis].load(std::memory_order_acquire);
  }
  request.duration_milliseconds =
      ANOMALY_UE5_STREAMING_SOURCE_DURATION_V1_UNTIL_CLEARED;
  const auto status = context.streaming_source->set_override(
      context.streaming_source->user, &request);
  const bool armed = status.code == ANOMALY_STATUS_V1_OK;
  if (armed != context.streaming_source_armed) {
    Log(context, armed ? ANOMALY_CORE_LOG_LEVEL_V1_INFO
                       : ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
        armed ? "streaming override armed at the free camera"
              : "streaming override rejected by the host");
  }
  context.streaming_source_armed = armed;
}

// The manager's cached POV is where the lens lives. Both steps are shape-checked -- the accessor
// slot must hold a `lea rax,[rcx+disp32]` returning into the manager -- so a stale slot cannot turn
// the FOV write into an arbitrary one.
bool ResolveCameraPov(Context &context, const std::uintptr_t manager,
                      std::uintptr_t &pov) noexcept {
  pov = 0;
  std::uintptr_t vtable{};
  std::uintptr_t accessor{};
  if (!Read(context, manager, vtable) || vtable == 0 ||
      !ReadPointerAtOffset(context, vtable, native_layout.kCameraPovAccessorVtableOffset,
                           accessor)) {
    return false;
  }
  std::array<std::uint8_t, 8> body{};
  if (!Read(context, accessor, body) || body[0] != 0x48 || body[1] != 0x8D ||
      body[2] != 0x81 || body[7] != 0xC3) {
    return false;
  }
  const std::uint32_t displacement =
      static_cast<std::uint32_t>(body[3]) |
      (static_cast<std::uint32_t>(body[4]) << 8U) |
      (static_cast<std::uint32_t>(body[5]) << 16U) |
      (static_cast<std::uint32_t>(body[6]) << 24U);
  return AddAddress(manager, displacement, pov) && pov != 0;
}

void RefreshCameraPov(Context &context, const std::uintptr_t manager) noexcept {
  std::uintptr_t pov{};
  if (ResolveCameraPov(context, manager, pov)) {
    context.camera_pov.store(pov, std::memory_order_release);
    return;
  }
  context.camera_pov.store(0, std::memory_order_release);
  Log(context, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
      "camera tools field of view unavailable: camera POV accessor was not "
      "validated");
}

void RefreshCameraManager(Context &context) noexcept {
  std::uintptr_t manager{};
  if (!ResolveActiveCameraManager(context, manager)) {
    context.rotation_manager.store(0, std::memory_order_release);
    context.manual_rotation_valid.store(false, std::memory_order_release);
    context.camera_manager.store(0, std::memory_order_release);
    context.camera_pov.store(0, std::memory_order_release);
    context.camera_position_valid.store(false, std::memory_order_release);
    context.active.store(false, std::memory_order_release);
    return;
  }
  const auto previous =
      context.camera_manager.exchange(manager, std::memory_order_acq_rel);
  if (previous != manager) {
    context.manual_rotation_valid.store(false, std::memory_order_release);
    std::uintptr_t vtable{}, process_rotation{};
    const bool rotation_valid = process_view_rotation_slot != 0 &&
        context.process_rotation_target != 0 && Read(context, manager, vtable) &&
        ReadPointerAtOffset(context, vtable, process_view_rotation_slot, process_rotation) &&
        process_rotation == context.process_rotation_target;
    context.rotation_manager.store(rotation_valid ? manager : 0, std::memory_order_release);
    context.camera_position_valid.store(false, std::memory_order_release);
    context.active.store(false, std::memory_order_release);
    RefreshCameraPov(context, manager);
    Log(context, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        "camera tools active CameraManager validated");
  }
}

void RefreshInputController(Context &context) noexcept {
  std::uintptr_t input_controller{};
  if (!ResolveInputController(context, input_controller)) {
    context.input_controller.store(0, std::memory_order_release);
    return;
  }
  const auto previous =
      context.input_controller.exchange(input_controller, std::memory_order_acq_rel);
  if (previous != input_controller) {
    Log(context, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        "camera tools active PlayerController input validated");
  }
}

bool DistanceValid(const double distance) noexcept {
  return std::isfinite(distance) && distance >= 0.0;
}

// 0 uses the game's own lens; every other value has to be a supported lens.
bool FovValid(const float fov) noexcept {
  return std::isfinite(fov) &&
         (fov == 0.0F || (fov >= kMinimumFov && fov <= kMaximumFov));
}

float FovValue(const float fov) noexcept {
  return fov == 0.0F ? kDefaultFov
                     : (std::clamp)(fov, kMinimumFov, kMaximumFov);
}

bool KeyDown(const AnomalyInputSnapshotV1 &input,
             const std::uint32_t key) noexcept {
  return key < 256U && (input.keys[key / 8U] &
                        static_cast<std::uint8_t>(1U << (key % 8U))) != 0;
}

std::string VirtualKeyName(const Context &context, const std::uint32_t key) {
  if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z'))
    return std::string(1, static_cast<char>(key));
  if (key >= VK_F1 && key <= VK_F24)
    return "F" + std::to_string(key - VK_F1 + 1U);
  switch (key) {
  case VK_BACK:
    return context.localizer.Text("key.backspace", "Backspace");
  case VK_TAB:
    return context.localizer.Text("key.tab", "Tab");
  case VK_RETURN:
    return context.localizer.Text("key.enter", "Enter");
  case VK_SHIFT:
    return context.localizer.Text("key.shift", "Shift");
  case VK_CONTROL:
    return context.localizer.Text("key.ctrl", "Ctrl");
  case VK_MENU:
    return context.localizer.Text("key.alt", "Alt");
  case VK_PAUSE:
    return context.localizer.Text("key.pause", "Pause");
  case VK_CAPITAL:
    return context.localizer.Text("key.caps_lock", "Caps Lock");
  case VK_ESCAPE:
    return context.localizer.Text("key.escape", "Escape");
  case VK_SPACE:
    return context.localizer.Text("key.space", "Space");
  case VK_PRIOR:
    return context.localizer.Text("key.page_up", "Page Up");
  case VK_NEXT:
    return context.localizer.Text("key.page_down", "Page Down");
  case VK_END:
    return context.localizer.Text("key.end", "End");
  case VK_HOME:
    return context.localizer.Text("key.home", "Home");
  case VK_LEFT:
    return context.localizer.Text("key.left_arrow", "Left Arrow");
  case VK_UP:
    return context.localizer.Text("key.up_arrow", "Up Arrow");
  case VK_RIGHT:
    return context.localizer.Text("key.right_arrow", "Right Arrow");
  case VK_DOWN:
    return context.localizer.Text("key.down_arrow", "Down Arrow");
  case VK_INSERT:
    return context.localizer.Text("key.insert", "Insert");
  case VK_DELETE:
    return context.localizer.Text("key.delete", "Delete");
  case VK_LWIN:
    return context.localizer.Text("key.left_windows", "Left Windows");
  case VK_RWIN:
    return context.localizer.Text("key.right_windows", "Right Windows");
  case VK_NUMLOCK:
    return context.localizer.Text("key.num_lock", "Num Lock");
  case VK_SCROLL:
    return context.localizer.Text("key.scroll_lock", "Scroll Lock");
  case VK_LSHIFT:
    return context.localizer.Text("key.left_shift", "Left Shift");
  case VK_RSHIFT:
    return context.localizer.Text("key.right_shift", "Right Shift");
  case VK_LCONTROL:
    return context.localizer.Text("key.left_ctrl", "Left Ctrl");
  case VK_RCONTROL:
    return context.localizer.Text("key.right_ctrl", "Right Ctrl");
  case VK_LMENU:
    return context.localizer.Text("key.left_alt", "Left Alt");
  case VK_RMENU:
    return context.localizer.Text("key.right_alt", "Right Alt");
  default:
    break;
  }
  if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9) {
    const std::string number = std::to_string(key - VK_NUMPAD0);
    const std::array<std::string_view, 1> arguments{number};
    return context.localizer.Format("key.numpad", "Numpad {0}", arguments);
  }
  const auto scan_code = MapVirtualKeyA(key, MAPVK_VK_TO_VSC_EX);
  LONG key_data = static_cast<LONG>((scan_code & 0xFFU) << 16U);
  if ((scan_code & 0xFF00U) == 0xE000U)
    key_data |= 1L << 24U;
  std::array<char, 64> name{};
  const int length =
      GetKeyNameTextA(key_data, name.data(), static_cast<int>(name.size()));
  return length > 0 ? std::string(name.data(), static_cast<std::size_t>(length))
                    : context.localizer.Text("key.unknown", "Unknown key");
}

bool SettingsValid(const double distance, const float fov, const float speed,
                   const std::uint32_t toggle,
                   const std::uint32_t teleport) noexcept {
  return DistanceValid(distance) && FovValid(fov) && std::isfinite(speed) &&
         speed >= kMinimumSpeed && speed <= kMaximumSpeed && toggle > 0 &&
         toggle < 256U && teleport > 0 && teleport < 256U;
}

void MarkSettingsDirty(Context &context) noexcept {
  context.settings_changed_at.store(GetTickCount64(),
                                    std::memory_order_release);
  context.settings_revision.fetch_add(1, std::memory_order_acq_rel);
}

bool PersistSettings(Context &context) noexcept {
  const auto revision =
      context.settings_revision.load(std::memory_order_acquire);
  const double distance = context.distance.load(std::memory_order_acquire);
  const float fov = context.fov.load(std::memory_order_acquire);
  const float speed = context.speed.load(std::memory_order_acquire);
  const auto toggle = context.toggle_key.load(std::memory_order_acquire);
  const auto teleport = context.teleport_key.load(std::memory_order_acquire);
  if (!ConfigReady(context.config) ||
      !SettingsValid(distance, fov, speed, toggle, teleport)) {
    return false;
  }
  try {
    const auto document =
        nlohmann::json{
            {"distance", distance},
            {"fov", fov},
            {"blockForcedRotation",
             context.block_forced_rotation.load(std::memory_order_acquire)},
            {"unclampView", context.unclamp_view.load(std::memory_order_acquire)},
            {"freeCameraEnabled",
             context.configured_enabled.load(std::memory_order_acquire)},
            {"lodFollowsCamera",
             context.streaming_source_follows_camera.load(
                 std::memory_order_acquire)},
            {"speed", speed},
            {"toggle", toggle},
            {"teleport", teleport}}
            .dump();
    if (context.config
            ->write_atomic(context.config->user,
                           anomaly::sdk::StringView(kSettingsSchemaId),
                           kSettingsSchemaVersion, Bytes(document))
            .code != ANOMALY_STATUS_V1_OK) {
      return false;
    }
    context.persisted_settings_revision.store(revision,
                                              std::memory_order_release);
    return true;
  } catch (...) {
    return false;
  }
}

bool LoadSettings(Context &context) noexcept {
  try {
    std::uint32_t version{};
    std::size_t size{};
    const auto status = context.config->read(
        context.config->user, anomaly::sdk::StringView(kSettingsSchemaId),
        &version, {nullptr, 0}, &size);
    if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) {
      context.distance.store(kDefaultDistance, std::memory_order_release);
      context.fov.store(kDefaultFov, std::memory_order_release);
      context.speed.store(kDefaultSpeed, std::memory_order_release);
      context.toggle_key.store(VK_F6, std::memory_order_release);
      context.teleport_key.store(kDefaultTeleportKey,
                                 std::memory_order_release);
      context.configured_enabled.store(false, std::memory_order_release);
      context.enabled.store(false, std::memory_order_release);
      context.block_forced_rotation.store(false, std::memory_order_release);
      context.unclamp_view.store(true, std::memory_order_release);
      context.streaming_source_follows_camera.store(
          false, std::memory_order_release);
      return PersistSettings(context);
    }
    if (status.code != ANOMALY_STATUS_V1_OK ||
        version != kSettingsSchemaVersion || size == 0 ||
        size > kMaximumSettingsBytes) {
      return false;
    }
    std::string document(size, '\0');
    std::size_t copied = size;
    if (context.config
                ->read(context.config->user,
                       anomaly::sdk::StringView(kSettingsSchemaId), &version,
                       {reinterpret_cast<std::uint8_t *>(document.data()),
                        document.size()},
                       &copied)
                .code != ANOMALY_STATUS_V1_OK ||
        copied == 0 || copied > document.size()) {
      return false;
    }
    const auto json =
        nlohmann::json::parse(document.begin(), document.begin() + copied);
    const bool has_lod = json.is_object() && json.contains("lodFollowsCamera");
    const bool has_teleport = json.is_object() && json.contains("teleport");
    const bool has_fov = json.is_object() && json.contains("fov");
    const bool has_rotation = json.is_object() && json.contains("blockForcedRotation");
    const bool has_unclamp = json.is_object() && json.contains("unclampView");
    if (!json.is_object() || json.size() < 4 || json.size() > 9 ||
        !json.contains("distance") || !json.contains("freeCameraEnabled") ||
        !json.contains("speed") || !json.contains("toggle") ||
        json.size() != 4U + static_cast<std::size_t>(has_lod) +
                           static_cast<std::size_t>(has_teleport) +
                           static_cast<std::size_t>(has_fov) +
                           static_cast<std::size_t>(has_rotation) +
                           static_cast<std::size_t>(has_unclamp))
      return false;
    const double distance = json.at("distance").get<double>();
    const float fov = json.value("fov", kDefaultFov);
    const float speed = json.at("speed").get<float>();
    const auto toggle = json.at("toggle").get<std::uint32_t>();
    const auto teleport = json.value("teleport", kDefaultTeleportKey);
    const bool enabled = json.at("freeCameraEnabled").get<bool>();
    const bool streaming_source_follows_camera =
        json.value("lodFollowsCamera", false);
    const bool block_forced_rotation = json.value("blockForcedRotation", false);
    const bool unclamp_view = json.value("unclampView", true);
    if (!SettingsValid(distance, fov, speed, toggle, teleport))
      return false;
    context.distance.store(distance, std::memory_order_release);
    context.fov.store(FovValue(fov), std::memory_order_release);
    context.speed.store(speed, std::memory_order_release);
    context.toggle_key.store(toggle, std::memory_order_release);
    context.teleport_key.store(teleport, std::memory_order_release);
    context.configured_enabled.store(enabled, std::memory_order_release);
    context.enabled.store(enabled, std::memory_order_release);
    context.block_forced_rotation.store(block_forced_rotation,
                                        std::memory_order_release);
    context.unclamp_view.store(unclamp_view, std::memory_order_release);
    context.streaming_source_follows_camera.store(
        streaming_source_follows_camera, std::memory_order_release);
    return true;
  } catch (...) {
    return false;
  }
}

// Worker task: the document is serialised and written off the game thread.
void ANOMALY_CALL SaveSettingsTask(void *user, AnomalyGenerationHandleV1) noexcept {
  auto *context = static_cast<Context *>(user);
  if (context == nullptr) return;
  try {
    static_cast<void>(PersistSettings(*context));
  } catch (...) {
  }
  {
    std::scoped_lock lock(context->save_mutex);
    context->save_task = {};
  }
  context->save_in_flight.store(false, std::memory_order_release);
}
void SetFreeCameraEnabled(Context &context, const bool enabled) noexcept {
  const bool changed = context.configured_enabled.exchange(
                           enabled, std::memory_order_acq_rel) != enabled;
  context.enabled.store(enabled, std::memory_order_release);
  context.active.store(false, std::memory_order_release);
  if (changed)
    MarkSettingsDirty(context);
}

void SetStreamingSourceFollowsCamera(Context &context,
                                     const bool enabled) noexcept {
  if (context.streaming_source_follows_camera.exchange(
          enabled, std::memory_order_acq_rel) != enabled) {
    MarkSettingsDirty(context);
  }
}

void ANOMALY_CALL ToggleHotkey(void *user, AnomalyGenerationHandleV1,
                               const AnomalyInputSnapshotV1 *) noexcept {
  auto *context = static_cast<Context *>(user);
  if (context != nullptr &&
      !context->capturing_toggle.load(std::memory_order_acquire) &&
      !context->capturing_teleport.load(std::memory_order_acquire)) {
    SetFreeCameraEnabled(
        *context, !context->enabled.load(std::memory_order_acquire));
  }
}

bool RegisterToggleHotkey(Context &context, const std::uint32_t key,
                          AnomalyGenerationHandleV1 &handle) noexcept {
  if (!InputReady(context.input) || key == 0 || key >= 256U)
    return false;
  try {
    const std::string id = "camera-tools-free-camera-toggle-" +
                           std::to_string(key);
    AnomalyHotkeySpecV1 spec{sizeof(spec)};
    spec.virtual_key = key;
    spec.flags = ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS |
                 ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED;
    spec.id = anomaly::sdk::StringView(id);
    handle = {};
    return context.input
                   ->register_hotkey(context.input->user, &spec, ToggleHotkey,
                                     &context, &handle)
                   .code == ANOMALY_STATUS_V1_OK &&
           handle.id != 0;
  } catch (...) {
    handle = {};
    return false;
  }
}

void ReleaseToggleHotkey(Context &context) noexcept {
  if (context.toggle_hotkey.id != 0 && InputReady(context.input)) {
    static_cast<void>(context.input->release_hotkey(context.input->user,
                                                    context.toggle_hotkey));
  }
  context.toggle_hotkey = {};
}

void ReleaseSettingsSchema(Context &context) noexcept {
  if (context.settings_schema.id == 0 || context.config == nullptr ||
      !HasField<AnomalyConfigServiceV1,
                decltype(AnomalyConfigServiceV1::unregister_schema)>(
          context.config, offsetof(AnomalyConfigServiceV1, unregister_schema)) ||
      context.config->unregister_schema == nullptr) {
    context.settings_schema = {};
    return;
  }
  static_cast<void>(context.config->unregister_schema(
      context.config->user, context.settings_schema));
  context.settings_schema = {};
}

bool ReplaceToggleHotkey(Context &context, const std::uint32_t key) noexcept {
  const auto current = context.toggle_key.load(std::memory_order_acquire);
  if (key == current)
    return true;
  AnomalyGenerationHandleV1 replacement{};
  if (!RegisterToggleHotkey(context, key, replacement))
    return false;
  const auto previous = context.toggle_hotkey;
  if (previous.id == 0 ||
      context.input->release_hotkey(context.input->user, previous).code !=
          ANOMALY_STATUS_V1_OK) {
    static_cast<void>(
        context.input->release_hotkey(context.input->user, replacement));
    return false;
  }
  context.toggle_hotkey = replacement;
  context.toggle_key.store(key, std::memory_order_release);
  MarkSettingsDirty(context);
  return true;
}

void CaptureToggleKey(Context &context) noexcept {
  int pressed{};
  if (context.input->was_pressed(context.input->user, VK_ESCAPE, &pressed)
              .code == ANOMALY_STATUS_V1_OK &&
      pressed != 0) {
    context.capturing_toggle.store(false, std::memory_order_release);
    return;
  }
  for (std::uint32_t key = 1; key < 256U; ++key) {
    if (key == VK_ESCAPE || (key >= VK_LBUTTON && key <= VK_XBUTTON2))
      continue;
    pressed = 0;
    if (context.input->was_pressed(context.input->user, key, &pressed).code ==
            ANOMALY_STATUS_V1_OK &&
        pressed != 0 && ReplaceToggleHotkey(context, key)) {
      context.capturing_toggle.store(false, std::memory_order_release);
      return;
    }
  }
}

void QueueTeleport(Context &context) noexcept {
  if (!context.camera_position_valid.load(std::memory_order_acquire)) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  std::array<double, 3> position{};
  if (!SnapshotPosition(context.position, position)) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  for (std::size_t axis{}; axis != position.size(); ++axis) {
    context.teleport_position[axis].store(position[axis],
                                          std::memory_order_release);
  }
  context.teleport_pending.store(true, std::memory_order_release);
}

void ANOMALY_CALL TeleportHotkey(void *user, AnomalyGenerationHandleV1,
                                 const AnomalyInputSnapshotV1 *) noexcept {
  auto *context = static_cast<Context *>(user);
  if (context != nullptr &&
      context->developer_mode.load(std::memory_order_acquire) &&
      !context->capturing_toggle.load(std::memory_order_acquire) &&
      !context->capturing_teleport.load(std::memory_order_acquire)) {
    QueueTeleport(*context);
  }
}

bool RegisterTeleportHotkey(Context &context, const std::uint32_t key,
                            AnomalyGenerationHandleV1 &handle) noexcept {
  if (!InputReady(context.input) || key == 0 || key >= 256U) return false;
  try {
    const std::string id = "camera-tools-teleport-to-camera-" +
                           std::to_string(key);
    AnomalyHotkeySpecV1 spec{sizeof(spec)};
    spec.virtual_key = key;
    spec.flags = ANOMALY_HOTKEY_V1_ALLOW_EXTRA_MODIFIERS |
                 ANOMALY_HOTKEY_V1_ALLOW_WHILE_UI_CAPTURED;
    spec.id = anomaly::sdk::StringView(id);
    handle = {};
    return context.input
                   ->register_hotkey(context.input->user, &spec,
                                     TeleportHotkey, &context, &handle)
                   .code == ANOMALY_STATUS_V1_OK &&
           handle.id != 0;
  } catch (...) {
    handle = {};
    return false;
  }
}

void ReleaseTeleportHotkey(Context &context) noexcept {
  if (context.teleport_hotkey.id != 0 && InputReady(context.input)) {
    static_cast<void>(context.input->release_hotkey(
        context.input->user, context.teleport_hotkey));
  }
  context.teleport_hotkey = {};
}

bool ReplaceTeleportHotkey(Context &context, const std::uint32_t key) noexcept {
  const auto current = context.teleport_key.load(std::memory_order_acquire);
  if (key == current) return true;
  AnomalyGenerationHandleV1 replacement{};
  if (!RegisterTeleportHotkey(context, key, replacement)) return false;
  const auto previous = context.teleport_hotkey;
  if (previous.id == 0 ||
      context.input->release_hotkey(context.input->user, previous).code !=
          ANOMALY_STATUS_V1_OK) {
    static_cast<void>(
        context.input->release_hotkey(context.input->user, replacement));
    return false;
  }
  context.teleport_hotkey = replacement;
  context.teleport_key.store(key, std::memory_order_release);
  MarkSettingsDirty(context);
  return true;
}

void CaptureTeleportKey(Context &context) noexcept {
  int pressed{};
  if (context.input->was_pressed(context.input->user, VK_ESCAPE, &pressed)
              .code == ANOMALY_STATUS_V1_OK &&
      pressed != 0) {
    context.capturing_teleport.store(false, std::memory_order_release);
    return;
  }
  for (std::uint32_t key = 1; key < 256U; ++key) {
    if (key == VK_ESCAPE || (key >= VK_LBUTTON && key <= VK_XBUTTON2))
      continue;
    pressed = 0;
    if (context.input->was_pressed(context.input->user, key, &pressed).code ==
            ANOMALY_STATUS_V1_OK &&
        pressed != 0 && ReplaceTeleportHotkey(context, key)) {
      context.capturing_teleport.store(false, std::memory_order_release);
      return;
    }
  }
}

void ApplyViewDistance(double *location, const double *rotation,
                       const double distance) noexcept {
  if (!DistanceValid(distance) || distance == 0.0)
    return;
  const double pitch = rotation[0] * kDegreesToRadians;
  const double yaw = rotation[1] * kDegreesToRadians;
  const double pitch_cosine = std::cos(pitch);
  location[0] -= pitch_cosine * std::cos(yaw) * distance;
  location[1] -= pitch_cosine * std::sin(yaw) * distance;
  location[2] -= std::sin(pitch) * distance;
}

// The window the host itself accepts for the game's own horizontal FOV at cameraManager.fov.
bool GameFovValid(const float fov) noexcept {
  return std::isfinite(fov) && fov > 5.0F && fov < 175.0F;
}

// The lens is not one of the getter's out-parameters, so it goes into the manager's cached POV --
// the struct the getter has just copied -- which keeps it the last write before the view is built.
// "Game default" (0) stops writing and hands the game's own lens back once.
void ApplyViewLens(Context &context) noexcept {
  const std::uintptr_t pov = context.camera_pov.load(std::memory_order_acquire);
  std::uintptr_t address{};
  if (pov == 0 || !AddAddress(pov, native_layout.kCameraPovFovOffset, address))
    return;
  // The game's own lens, read out of the POV before this plugin writes to it: that read is both
  // the number the settings row shows while the setting is "game default" and the value it hands
  // back. The write waits until the read is plausible -- a lens of this plugin's own must never be
  // mistaken for the game's, which is exactly what a read taken after the first write would do.
  if (context.fov_game_pov.load(std::memory_order_acquire) != pov) {
    float game{};
    if (!Read(context, address, game) || !GameFovValid(game))
      return;
    context.fov_game.store(game, std::memory_order_release);
    context.fov_game_pov.store(pov, std::memory_order_release);
  }
  const float lens = context.fov.load(std::memory_order_acquire);
  if (lens >= kMinimumFov && lens <= kMaximumFov) {
    if (Write(context, address, lens))
      context.fov_restore.store(true, std::memory_order_release);
    return;
  }
  if (context.fov_restore.exchange(false, std::memory_order_acq_rel)) {
    const float game = context.fov_game.load(std::memory_order_acquire);
    if (GameFovValid(game))
      static_cast<void>(Write(context, address, game));
  }
}

// Rotation input is already scaled by the game's input settings. Do not multiply
// by delta time again. Clamp pitch to avoid crossing a pole; yaw/roll wrap normally.
bool ApplyManualRotation(Context &context, double *rotation,
                         double *delta_rotation) noexcept {
  std::array<double, 3> next{};
  const bool initialized = context.manual_rotation_valid.load(std::memory_order_acquire);
  for (std::size_t axis{}; axis != next.size(); ++axis) {
    const double previous = initialized
        ? context.manual_rotation[axis].load(std::memory_order_acquire) : rotation[axis];
    const double value = previous + delta_rotation[axis];
    if (!std::isfinite(value)) return false;
    next[axis] = std::fmod(value, 360.0);
    if (next[axis] > 180.0) next[axis] -= 360.0;
    if (next[axis] < -180.0) next[axis] += 360.0;
  }
  next[0] = (std::clamp)(next[0], -89.9, 89.9);
  for (std::size_t axis{}; axis != next.size(); ++axis) {
    rotation[axis] = next[axis];
    delta_rotation[axis] = 0.0;
    context.manual_rotation[axis].store(next[axis], std::memory_order_release);
  }
  context.manual_rotation_valid.store(true, std::memory_order_release);
  return true;
}

bool ReadBound(Context &context, const std::uintptr_t manager,
               const std::uint32_t offset, float &value) noexcept {
  std::uintptr_t address{};
  return offset != 0 && AddAddress(manager, offset, address) &&
         Read(context, address, value) && std::isfinite(value) &&
         std::fabs(value) <= 360.0F;
}

// The forced-rotation block rebuilds the view from the player's own input, which on its own
// would also widen it. Unless the view limits are being lifted, the rebuilt view is clamped
// back into the range the camera itself allows, so that switch only stops forced rotation.
void ClampToCameraBounds(Context &context, const std::uintptr_t manager,
                         double *rotation) noexcept {
  float pitch_min{}, pitch_max{}, yaw_min{}, yaw_max{};
  if (!ReadBound(context, manager, native_layout.kCameraManagerViewPitchMinOffset,
                 pitch_min) ||
      !ReadBound(context, manager, native_layout.kCameraManagerViewPitchMaxOffset,
                 pitch_max) ||
      !ReadBound(context, manager, native_layout.kCameraManagerViewYawMinOffset,
                 yaw_min) ||
      !ReadBound(context, manager, native_layout.kCameraManagerViewYawMaxOffset,
                 yaw_max)) {
    return;
  }
  if (pitch_max > pitch_min)
    rotation[0] = (std::clamp)(rotation[0], static_cast<double>(pitch_min),
                              static_cast<double>(pitch_max));
  if (yaw_max - yaw_min > 0.0F && yaw_max - yaw_min < 359.5F)
    rotation[1] = (std::clamp)(rotation[1], static_cast<double>(yaw_min),
                              static_cast<double>(yaw_max));
}
void ANOMALY_CALL ProcessViewRotationDetour(void *object, float delta_seconds,
                                           double *rotation, double *delta_rotation) noexcept {
  auto *context = g_active.load(std::memory_order_acquire);
  if (context == nullptr) return;
  const auto original = reinterpret_cast<ProcessViewRotationFn>(context->process_rotation_original);
  AnomalyGenerationHandleV1 lease{};
  bool leased = false;
  try {
    leased = context->hook->begin_callback(context->hook->user,
        context->process_rotation_hook, &lease).code == ANOMALY_STATUS_V1_OK;
    const bool local = object != nullptr && reinterpret_cast<std::uintptr_t>(object) ==
        context->rotation_manager.load(std::memory_order_acquire);
    const bool unclamp = context->unclamp_view.load(std::memory_order_acquire);
    const bool controls = context->controls_view.load(std::memory_order_acquire);
    const bool block = leased && local && controls &&
        rotation != nullptr && delta_rotation != nullptr &&
        (context->block_forced_rotation.load(std::memory_order_acquire) ||
         unclamp);
    std::array<double, 3> manual{}, input{};
    if (block) {
      std::copy_n(rotation, 3, manual.begin());
      std::copy_n(delta_rotation, 3, input.begin());
    } else if (leased && local && (controls || !context->active.load(std::memory_order_acquire))) {
      context->manual_rotation_valid.store(false, std::memory_order_release);
    }
    // Keep camera state/timers running, then discard only their angular result.
    if (original != nullptr) original(object, delta_seconds, rotation, delta_rotation);
    if (block) {
      if (ApplyManualRotation(*context, manual.data(), input.data())) {
        if (!unclamp)
          ClampToCameraBounds(*context, reinterpret_cast<std::uintptr_t>(object),
                              manual.data());
        std::copy(manual.begin(), manual.end(), rotation);
        std::copy(input.begin(), input.end(), delta_rotation);
      } else {
        context->manual_rotation_valid.store(false, std::memory_order_release);
      }
    }
  } catch (...) {
    context->manual_rotation_valid.store(false, std::memory_order_release);
  }
  if (leased) {
    static_cast<void>(context->hook->end_callback(context->hook->user, lease));
  }
}

void ANOMALY_CALL CameraViewPointDetour(void *object, double *location,
                                        double *rotation) noexcept {
  Context *context = g_active.load(std::memory_order_acquire);
  AnomalyGenerationHandleV1 lease{};
  bool leased = false;
  CameraViewPointFn original = nullptr;
  try {
    if (context != nullptr && context->view_point_hook.id != 0 &&
        HookReady(context->hook)) {
      leased = context->hook
                   ->begin_callback(context->hook->user,
                                    context->view_point_hook, &lease)
                   .code == ANOMALY_STATUS_V1_OK;
      original =
          reinterpret_cast<CameraViewPointFn>(context->view_point_original);
    }
  } catch (...) {
    original =
        context == nullptr
            ? nullptr
            : reinterpret_cast<CameraViewPointFn>(context->view_point_original);
  }

  try {
    if (original != nullptr) {
      original(object, location, rotation);
      if (leased && context->controls_view.load(std::memory_order_acquire) &&
          location != nullptr && rotation != nullptr &&
          object == reinterpret_cast<void *>(context->camera_manager.load(
                        std::memory_order_acquire))) {
        // Late camera effects can still replace the POV after control rotation.
        // Publish the same manual orientation to rendering and the free camera.
        if ((context->block_forced_rotation.load(std::memory_order_acquire) ||
             context->unclamp_view.load(std::memory_order_acquire)) &&
            reinterpret_cast<std::uintptr_t>(object) ==
                context->rotation_manager.load(std::memory_order_acquire) &&
            context->manual_rotation_valid.load(std::memory_order_acquire)) {
          for (std::size_t axis{}; axis != 3; ++axis)
            rotation[axis] = context->manual_rotation[axis].load(std::memory_order_acquire);
        }
        for (std::size_t axis{}; axis != 3; ++axis) {
          context->observed_rotation[axis].store(rotation[axis],
                                                 std::memory_order_release);
        }
        const double distance =
            context->distance.load(std::memory_order_acquire);
        if (context->enabled.load(std::memory_order_acquire)) {
          if (!context->active.load(std::memory_order_acquire)) {
            ApplyViewDistance(location, rotation, distance);
            for (std::size_t axis{}; axis != 3; ++axis) {
              context->position[axis].store(location[axis],
                                            std::memory_order_relaxed);
              context->rotation[axis].store(rotation[axis],
                                            std::memory_order_relaxed);
            }
            context->active.store(true, std::memory_order_release);
          }
          for (std::size_t axis{}; axis != 3; ++axis) {
            location[axis] =
                context->position[axis].load(std::memory_order_acquire);
            rotation[axis] =
                context->rotation[axis].load(std::memory_order_acquire);
          }
        } else {
          ApplyViewDistance(location, rotation, distance);
        }
        for (std::size_t axis{}; axis != 3; ++axis) {
          context->position[axis].store(location[axis],
                                        std::memory_order_release);
          context->rotation[axis].store(rotation[axis],
                                        std::memory_order_release);
        }
        ApplyViewLens(*context);
        context->camera_position_valid.store(true, std::memory_order_release);
      }
    }
  } catch (...) {
  }
  if (leased && context != nullptr && HookReady(context->hook)) {
    static_cast<void>(context->hook->end_callback(context->hook->user, lease));
  }
}

bool ANOMALY_CALL ControllerInputKeyDetour(void *object,
                                       const void *parameters) noexcept {
  Context *context = g_active.load(std::memory_order_acquire);
  AnomalyGenerationHandleV1 lease{};
  bool leased = false;
  ControllerInputKeyFn original = nullptr;
  try {
    if (context != nullptr && context->input_key_hook.id != 0 &&
        HookReady(context->hook)) {
      leased = context->hook
                   ->begin_callback(context->hook->user,
                                    context->input_key_hook, &lease)
                   .code == ANOMALY_STATUS_V1_OK;
      original =
          reinterpret_cast<ControllerInputKeyFn>(context->input_key_original);
    }
  } catch (...) {
    original =
        context == nullptr
            ? nullptr
            : reinterpret_cast<ControllerInputKeyFn>(context->input_key_original);
  }

  bool handled = false;
  try {
    if (leased && context->controls_view.load(std::memory_order_acquire) &&
        object == reinterpret_cast<void *>(
                      context->input_controller.load(std::memory_order_acquire)) &&
        context->enabled.load(std::memory_order_acquire) && !IsMouseAxisInput(parameters)) {
      handled = true;
    } else if (original != nullptr) {
      handled = original(object, parameters);
    }
  } catch (...) {
  }
  if (leased && context != nullptr && HookReady(context->hook)) {
    static_cast<void>(context->hook->end_callback(context->hook->user, lease));
  }
  return handled;
}

void ProcessTeleport(Context &context) noexcept {
  if (!context.teleport_pending.exchange(false, std::memory_order_acq_rel))
    return;
  if (!DeveloperModeEnabled(context.ui)) {
    context.developer_mode.store(false, std::memory_order_release);
    context.teleport_status.store(ANOMALY_STATUS_V1_PERMISSION_DENIED,
                                  std::memory_order_release);
    return;
  }
  context.developer_mode.store(true, std::memory_order_release);
  std::array<double, 3> position{};
  if (!SnapshotPosition(context.teleport_position, position)) {
    context.teleport_status.store(ANOMALY_STATUS_V1_INVALID_ARGUMENT,
                                  std::memory_order_release);
    return;
  }
  const auto session = anomaly::sdk::Host(context.host).Query<AnomalyNteSessionServiceV1>(ANOMALY_NTE_SESSION_SERVICE_V1_ID, ANOMALY_NTE_SESSION_SERVICE_V1_VERSION).get();
  if (session == nullptr ||
      !HasField<AnomalyNteSessionServiceV1,
                decltype(AnomalyNteSessionServiceV1::snapshot)>(
          session, offsetof(AnomalyNteSessionServiceV1, snapshot)) ||
      session->snapshot == nullptr) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  AnomalyNteSessionSnapshotV1 session_snapshot{sizeof(session_snapshot)};
  if (session->snapshot(session->user, &session_snapshot).code !=
          ANOMALY_STATUS_V1_OK ||
      !CurrentWorld(session_snapshot)) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  const auto player = anomaly::sdk::Host(context.host).Query<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID, ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION).get();
  if (player == nullptr ||
      !HasField<AnomalyNtePlayerServiceV1,
                decltype(AnomalyNtePlayerServiceV1::snapshot)>(
          player, offsetof(AnomalyNtePlayerServiceV1, snapshot)) ||
      player->snapshot == nullptr) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  AnomalyNtePlayerSnapshotV1 player_snapshot{sizeof(player_snapshot)};
  if (player->snapshot(player->user, &player_snapshot).code !=
          ANOMALY_STATUS_V1_OK ||
      !CurrentPlayer(player_snapshot)) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  const auto teleport = anomaly::sdk::Host(context.host).Query<AnomalyNtePlayerTeleportServiceV1>(ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_ID, ANOMALY_NTE_PLAYER_TELEPORT_SERVICE_V1_VERSION).get();
  if (teleport == nullptr ||
      !HasField<AnomalyNtePlayerTeleportServiceV1,
                decltype(AnomalyNtePlayerTeleportServiceV1::teleport)>(
          teleport, offsetof(AnomalyNtePlayerTeleportServiceV1, teleport)) ||
      teleport->teleport == nullptr) {
    context.teleport_status.store(ANOMALY_STATUS_V1_UNAVAILABLE,
                                  std::memory_order_release);
    return;
  }
  AnomalyNtePlayerTeleportRequestV1 request{sizeof(request)};
  // "Scene loads around free camera" means the free camera has been streaming where it flew,
  // so the destination is loaded: waiting for a preload would only stall the jump. Without
  // that setting nothing streams ahead of the player and the host's preload is what keeps
  // the character from landing on unloaded terrain.
  const bool already_streamed =
      context.streaming_source_follows_camera.load(std::memory_order_acquire);
  request.flags = already_streamed
      ? ANOMALY_NTE_PLAYER_TELEPORT_REQUEST_V1_IMMEDIATE
      : 0u;
  request.world = session_snapshot.world;
  request.player = player_snapshot.handle;
  std::ranges::copy(position, request.position);
  const auto status = teleport->teleport(teleport->user, &request);
  context.teleport_status.store(status.code, std::memory_order_release);
  if (status.code != ANOMALY_STATUS_V1_OK) {
    Log(context, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
        already_streamed
            ? "camera tools teleport to camera position failed (immediate)"
            : "camera tools teleport to camera position failed (preload)");
  } else {
    Log(context, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        already_streamed
            ? "camera tools teleport to camera position: immediate"
            : "camera tools teleport to camera position: preload queued");
  }
}

void UpdateFreeCamera(Context &context, const double delta_seconds) noexcept {
  if (!InputReady(context.input) ||
      context.camera_manager.load(std::memory_order_acquire) == 0)
    return;
  if (!context.enabled.load(std::memory_order_acquire)) {
    context.active.store(false, std::memory_order_release);
    return;
  }
  if (!context.active.load(std::memory_order_acquire))
    return;

  AnomalyInputSnapshotV1 input{sizeof(input)};
  if (context.input->snapshot(context.input->user, &input).code !=
      ANOMALY_STATUS_V1_OK) {
    return;
  }
  std::array<double, 3> view_rotation{};
  for (std::size_t axis{}; axis != view_rotation.size(); ++axis) {
    view_rotation[axis] =
        context.observed_rotation[axis].load(std::memory_order_acquire);
    context.rotation[axis].store(view_rotation[axis],
                                 std::memory_order_release);
  }
  if ((input.capture_flags & ANOMALY_INPUT_CAPTURE_V1_KEYBOARD) != 0 ||
      !std::isfinite(delta_seconds) || delta_seconds <= 0.0) {
    return;
  }

  const double pitch = view_rotation[0] * kDegreesToRadians;
  const double yaw = view_rotation[1] * kDegreesToRadians;
  const std::array<double, 3> forward{std::cos(pitch) * std::cos(yaw),
                                      std::cos(pitch) * std::sin(yaw),
                                      std::sin(pitch)};
  const std::array<double, 3> right{-std::sin(yaw), std::cos(yaw), 0.0};
  const double forward_axis = static_cast<double>(KeyDown(input, kForwardKey)) -
                              static_cast<double>(KeyDown(input, kBackwardKey));
  const double right_axis = static_cast<double>(KeyDown(input, kRightKey)) -
                            static_cast<double>(KeyDown(input, kLeftKey));
  std::array<double, 3> movement{};
  for (std::size_t axis{}; axis != movement.size(); ++axis) {
    movement[axis] = forward[axis] * forward_axis + right[axis] * right_axis;
  }
  movement[2] += static_cast<double>(KeyDown(input, kUpKey)) -
                 static_cast<double>(KeyDown(input, kDownKey));
  const double length =
      std::sqrt(movement[0] * movement[0] + movement[1] * movement[1] +
                movement[2] * movement[2]);
  if (length == 0.0)
    return;
  const double boost = KeyDown(input, kBoostKey) ? kBoostMultiplier : 1.0;
  const double movement_distance =
      static_cast<double>(context.speed.load(std::memory_order_acquire)) *
      boost * delta_seconds;
  for (std::size_t axis{}; axis != movement.size(); ++axis) {
    context.position[axis].fetch_add(
        movement[axis] / length * movement_distance,
        std::memory_order_release);
  }
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1 *host,
                                  void **plugin_context) {
  if (host == nullptr || plugin_context == nullptr)
    return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
  *plugin_context = nullptr;
  if (!LoadCompatibility(host)) return Status(ANOMALY_STATUS_V1_UNAVAILABLE);
  auto *context = new (std::nothrow) Context();
  if (context == nullptr)
    return Status(ANOMALY_STATUS_V1_FAILED);
  context->localizer = anomaly::sdk::Localizer(host);
  context->host = host;
  const anomaly::sdk::Host services(host);
  context->core = services.Query<AnomalyCoreServiceV1>(
      ANOMALY_CORE_SERVICE_V1_ID, ANOMALY_CORE_SERVICE_V1_VERSION).get();
  context->config = services.Query<AnomalyConfigServiceV1>(
      ANOMALY_CONFIG_SERVICE_V1_ID, ANOMALY_CONFIG_SERVICE_V1_VERSION).get();
  context->input = services.Query<AnomalyInputServiceV1>(
      ANOMALY_INPUT_SERVICE_V1_ID, ANOMALY_INPUT_SERVICE_V1_VERSION).get();
  context->ui = services.Query<AnomalyUiServiceV1>(
      ANOMALY_UI_SERVICE_V1_ID, ANOMALY_UI_SERVICE_V1_VERSION).get();
  context->signature = services.Query<AnomalySignatureServiceV1>(
      ANOMALY_SIGNATURE_SERVICE_V1_ID, ANOMALY_SIGNATURE_SERVICE_V1_VERSION).get();
  context->hook = services.Query<AnomalyHookServiceV1>(
      ANOMALY_HOOK_SERVICE_V1_ID, ANOMALY_HOOK_SERVICE_V1_VERSION).get();
  context->scheduler = services.Query<AnomalySchedulerServiceV1>(
      ANOMALY_SCHEDULER_SERVICE_V1_ID, ANOMALY_SCHEDULER_SERVICE_V1_VERSION).get();
  context->streaming_source = services.Query<AnomalyUe5StreamingSourceServiceV1>(
      ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID, ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_VERSION).get();
  if (!CoreReady(context->core) || !ConfigReady(context->config) ||
      !InputReady(context->input) ||
      !UiReady(context->ui) || !SignatureReady(context->signature) ||
      !HookReady(context->hook) || !SchedulerReady(context->scheduler) ||
      !context->camera_control.Initialize(host)) {
    delete context;
    return Status(ANOMALY_STATUS_V1_UNAVAILABLE,
                  "required plugin services are unavailable");
  }
  const auto schema_status = context->config->register_schema(
      context->config->user, anomaly::sdk::StringView(kSettingsSchemaId),
      kSettingsSchemaVersion, Bytes(kSettingsSchema),
      &context->settings_schema);
  if (schema_status.code != ANOMALY_STATUS_V1_OK ||
      context->settings_schema.id == 0) {
    ReleaseSettingsSchema(*context);
    delete context;
    return Status(ANOMALY_STATUS_V1_FAILED,
                  "camera tools settings schema could not be registered");
  }
  // Settings only tune the exposed controls, so a document this build cannot read must not
  // block activation: the defaults stay in place instead.
  static_cast<void>(LoadSettings(*context));
  *plugin_context = context;
  return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Start(void *plugin_context) {
  auto *context = static_cast<Context *>(plugin_context);
  if (context == nullptr)
    return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
  if (!ResolveRipRelative(*context, kGWorldPattern, kGWorldResolveOffset,
                          kGWorldInstructionSize, context->g_world_address) ||
      !ResolveRipRelative(*context, kFNamePoolPattern,
                          kFNamePoolResolveOffset,
                          kFNamePoolInstructionSize,
                          context->f_name_pool_address) ||
      !MouseAxisNamesValid(*context) ||
      !ResolveSignature(*context, kControllerInputKeyPattern,
                        context->input_key_target)) {
    return Status(ANOMALY_STATUS_V1_UNAVAILABLE,
                  "camera tools discovery signatures are unavailable");
  }
  context->process_rotation_target = process_view_rotation_slot != 0
      ? compatibility.Address(kProcessViewRotation) : 0;
  g_active.store(context, std::memory_order_release);

  AnomalyHookRequestV1 input_key_request{sizeof(input_key_request)};
  input_key_request.kind = ANOMALY_HOOK_V1_FUNCTION;
  input_key_request.target = context->input_key_target;
  input_key_request.detour = reinterpret_cast<void *>(&ControllerInputKeyDetour);
  input_key_request.label =
      anomaly::sdk::StringView("camera-tools-controller-input-key");
  const auto input_hook_status = context->hook->create(
      context->hook->user, &input_key_request, &context->input_key_original,
      &context->input_key_hook);
  if (input_hook_status.code != ANOMALY_STATUS_V1_OK ||
      context->input_key_hook.id == 0 || context->input_key_original == 0) {
    g_active.store(nullptr, std::memory_order_release);
    context->input_key_hook = {};
    return Status(ANOMALY_STATUS_V1_FAILED,
                  "PlayerController InputKey hook creation failed");
  }

  if (!RegisterToggleHotkey(
          *context, context->toggle_key.load(std::memory_order_acquire),
          context->toggle_hotkey)) {
    static_cast<void>(
        context->hook->release(context->hook->user, context->input_key_hook));
    g_active.store(nullptr, std::memory_order_release);
    context->input_key_hook = {};
    context->input_key_original = 0;
    return Status(ANOMALY_STATUS_V1_FAILED,
                  "free camera hotkey registration failed");
  }
  if (!RegisterTeleportHotkey(
          *context, context->teleport_key.load(std::memory_order_acquire),
          context->teleport_hotkey)) {
    ReleaseToggleHotkey(*context);
    static_cast<void>(
        context->hook->release(context->hook->user, context->input_key_hook));
    g_active.store(nullptr, std::memory_order_release);
    context->input_key_hook = {};
    context->input_key_original = 0;
    return Status(ANOMALY_STATUS_V1_FAILED,
                  "camera teleport hotkey registration failed");
  }
  if (context->process_rotation_target != 0) {
    AnomalyHookRequestV1 request{sizeof(request)};
    request.kind = ANOMALY_HOOK_V1_FUNCTION;
    request.target = context->process_rotation_target;
    request.detour = reinterpret_cast<void *>(&ProcessViewRotationDetour);
    request.label = anomaly::sdk::StringView("camera-tools-manual-rotation");
    const auto status = context->hook->create(context->hook->user, &request,
        &context->process_rotation_original, &context->process_rotation_hook);
    if (status.code != ANOMALY_STATUS_V1_OK) {
      context->process_rotation_target = 0;
      context->rotation_manager.store(0, std::memory_order_release);
    }
  }
  if (context->process_rotation_hook.id == 0) {
    Log(*context, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
        "manual camera rotation unavailable: ProcessViewRotation compatibility or hook failed");
  }
  Log(*context, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
      "camera tools hooks started");
  return anomaly::sdk::Ok();
}

AnomalyStatusV1 ReleaseViewPoint(Context &context) noexcept {
  context.controls_view.store(false, std::memory_order_release);
  if (!context.view_point_hook.id) return anomaly::sdk::Ok();
  const auto result = context.hook->release(context.hook->user, context.view_point_hook);
  if (result.code != ANOMALY_STATUS_V1_OK && result.code != ANOMALY_STATUS_V1_NOT_FOUND)
    return result;
  context.view_point_hook = {};
  context.view_point_original = 0;
  // A pending "game default" must not replace the next owner's lens when
  // the user changes settings while this camera is parked.
  context.fov_restore.store(false, std::memory_order_release);
  context.fov_game_pov.store(0, std::memory_order_release);
  context.camera_position_valid.store(false, std::memory_order_release);
  context.teleport_pending.store(false, std::memory_order_release);
  return anomaly::sdk::Ok();
}

void SyncCameraControl(Context &context) noexcept {
  // Keep the user's free-camera pose while another plugin owns the view.
  // The shared getter itself must be unhooked so BetterPose can validate it.
  const bool available = context.camera_manager.load(std::memory_order_acquire) != 0;
  if (!available || !context.camera_control.Request(kCameraPriority)) {
    static_cast<void>(ReleaseViewPoint(context));
    if (!available) context.camera_control.Release();
    return;
  }
  if (!context.view_point_hook.id) {
    AnomalyHookRequestV1 request{sizeof(request)};
    request.kind = ANOMALY_HOOK_V1_FUNCTION;
    request.target = context.view_point_target;
    request.detour = reinterpret_cast<void *>(&CameraViewPointDetour);
    request.label = anomaly::sdk::StringView("camera-tools-get-camera-view-point");
    const bool entry_matched =
        compatibility.MatchesEntry(context.core, kCameraViewPointPattern, request.target);
    AnomalyStatusV1 create_status{ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    if (entry_matched) {
      create_status = context.hook->create(context.hook->user, &request,
          &context.view_point_original, &context.view_point_hook);
    }
    if (!entry_matched || create_status.code != ANOMALY_STATUS_V1_OK ||
        !context.view_point_hook.id || !context.view_point_original) {
      if (!context.view_point_failure_reported ||
          context.view_point_failure_target != context.view_point_target) {
        context.view_point_failure_reported = true;
        context.view_point_failure_target = context.view_point_target;
        char target_text[32]{};
        char status_text[32]{};
        std::snprintf(target_text, sizeof(target_text), "0x%llX",
            static_cast<unsigned long long>(context.view_point_target));
        std::snprintf(status_text, sizeof(status_text), "%u",
            static_cast<unsigned>(create_status.code));
        std::string message =
            "camera tools GetCameraViewPoint hook unavailable: target=";
        message += target_text;
        message += " entryMatched=";
        message += entry_matched ? "1" : "0";
        message += " status=";
        message += status_text;
        if (create_status.message.data != nullptr && create_status.message.size != 0) {
          message += " error=";
          message.append(create_status.message.data, create_status.message.size);
        }
        Log(context, ANOMALY_CORE_LOG_LEVEL_V1_WARNING, message);
      }
      context.view_point_hook = {};
      context.view_point_original = 0;
      context.camera_control.Release();
      return;
    }
    context.view_point_failure_reported = false;
    context.view_point_failure_target = 0;
  }
  context.controls_view.store(true, std::memory_order_release);
}

AnomalyStatusV1 ANOMALY_CALL Stop(void *plugin_context, std::uint32_t) {
  auto *context = static_cast<Context *>(plugin_context);
  if (context == nullptr)
    return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
  context->controls_view.store(false, std::memory_order_release);
  context->enabled.store(false, std::memory_order_release);
  context->active.store(false, std::memory_order_release);
  context->camera_position_valid.store(false, std::memory_order_release);
  context->capturing_toggle.store(false, std::memory_order_release);
  context->capturing_teleport.store(false, std::memory_order_release);
  context->teleport_pending.store(false, std::memory_order_release);
  context->developer_mode.store(false, std::memory_order_release);
  context->rotation_manager.store(0, std::memory_order_release);
  context->manual_rotation_valid.store(false, std::memory_order_release);
  ReleaseToggleHotkey(*context);
  ReleaseTeleportHotkey(*context);
  if (context->streaming_source_armed &&
      StreamingSourceMethodsAvailable(context->streaming_source)) {
    context->streaming_source_armed = false;
    static_cast<void>(context->streaming_source->clear_override(
        context->streaming_source->user));
  }
  AnomalyStatusV1 result = anomaly::sdk::Ok();
  if (context->process_rotation_hook.id != 0 && HookReady(context->hook)) {
    result = context->hook->release(context->hook->user, context->process_rotation_hook);
    if (result.code != ANOMALY_STATUS_V1_OK && result.code != ANOMALY_STATUS_V1_NOT_FOUND)
      return result;
    context->process_rotation_hook = {};
    context->process_rotation_original = 0;
    result = anomaly::sdk::Ok();
  }
  if (context->input_key_hook.id != 0 && HookReady(context->hook)) {
    result =
        context->hook->release(context->hook->user, context->input_key_hook);
    if (result.code != ANOMALY_STATUS_V1_OK &&
        result.code != ANOMALY_STATUS_V1_NOT_FOUND) {
      return result;
    }
    context->input_key_hook = {};
    result = anomaly::sdk::Ok();
  }
  result = ReleaseViewPoint(*context);
  if (!anomaly::sdk::Succeeded(result)) return result;
  Context *expected = context;
  static_cast<void>(g_active.compare_exchange_strong(
      expected, nullptr, std::memory_order_acq_rel));
  context->input_key_original = 0;
  context->view_point_original = 0;
  context->camera_manager.store(0, std::memory_order_release);
  {
    AnomalyGenerationHandleV1 task{};
    {
      std::scoped_lock lock(context->save_mutex);
      task = context->save_task;
      context->save_task = {};
    }
    context->save_in_flight.store(false, std::memory_order_release);
    if (task.id != 0 && SchedulerReady(context->scheduler))
      static_cast<void>(context->scheduler->cancel(context->scheduler->user, task));
  }
  context->input_controller.store(0, std::memory_order_release);
  if (context->settings_revision.load(std::memory_order_acquire) !=
          context->persisted_settings_revision.load(
              std::memory_order_acquire) &&
      !PersistSettings(*context)) {
    result = Status(ANOMALY_STATUS_V1_FAILED, "settings save failed");
  }
  return result;
}

void ANOMALY_CALL Unload(void *plugin_context) {
  auto *context = static_cast<Context *>(plugin_context);
  if (context == nullptr)
    return;
  static_cast<void>(Stop(context, 0));
  // A deferred start reuses this generation and calls on_load again. Release
  // the schema explicitly so that retry can register the same stable id.
  ReleaseSettingsSchema(*context);
  delete context;
}

void ANOMALY_CALL Update(void *plugin_context, const double delta_seconds) {
  auto *context = static_cast<Context *>(plugin_context);
  if (context == nullptr)
    return;
  try {
    RefreshCameraManager(*context);
    RefreshInputController(*context);
    SyncCameraControl(*context);
    if (context->controls_view.load(std::memory_order_acquire)) {
      UpdateFreeCamera(*context, delta_seconds);
      ProcessTeleport(*context);
    }
    SyncStreamingSourceOverride(*context);
    context->developer_mode.store(DeveloperModeEnabled(context->ui),
                                  std::memory_order_release);
    const auto revision =
        context->settings_revision.load(std::memory_order_acquire);
    if (revision != context->persisted_settings_revision.load(
                        std::memory_order_acquire)) {
      const auto now = GetTickCount64();
      const auto changed_at =
          context->settings_changed_at.load(std::memory_order_acquire);
      if (now - changed_at >= kSettingsSaveDelayMilliseconds) {
        if (!context->save_in_flight.exchange(true, std::memory_order_acq_rel)) {
          context->settings_changed_at.store(now, std::memory_order_release);
          AnomalyGenerationHandleV1 task{};
          if (SchedulerReady(context->scheduler) &&
              context->scheduler
                      ->schedule(context->scheduler->user, 0, SaveSettingsTask, context,
                                 &task)
                      .code == ANOMALY_STATUS_V1_OK &&
              task.id != 0) {
            std::scoped_lock lock(context->save_mutex);
            context->save_task = task;
          } else {
            context->save_in_flight.store(false, std::memory_order_release);
          }
        }
      }
    }
  } catch (...) {
    context->camera_manager.store(0, std::memory_order_release);
    context->camera_position_valid.store(false, std::memory_order_release);
    static_cast<void>(ReleaseViewPoint(*context));
    SyncStreamingSourceOverride(*context);
    context->camera_control.Release();
  }
}

void ANOMALY_CALL Draw(void *plugin_context, const AnomalyUiServiceV1 *ui) {
  auto *context = static_cast<Context *>(plugin_context);
  if (context == nullptr || !UiReady(ui))
    return;
  bool window_begun = false;
  try {
    const bool developer_mode = DeveloperModeEnabled(ui);
    context->developer_mode.store(developer_mode, std::memory_order_release);
    const std::string title =
        context->localizer.Text("window.title", "Camera Tools");
    int open = 1;
    ui->set_next_window_size(ui->user, 440.0F, 0.0F, 4U);
    const int visible =
        ui->begin_window(ui->user, anomaly::sdk::StringView(title), &open, 0);
    window_begun = true;
    if (visible != 0) {
      int block_rotation = context->block_forced_rotation.load(std::memory_order_acquire) ? 1 : 0;
      const auto rotation_label = context->localizer.Label(
          "setting.block_forced_rotation", "Block forced camera rotation", "block-forced-rotation");
      if (ui->checkbox(ui->user, anomaly::sdk::StringView(rotation_label), &block_rotation) != 0) {
        context->block_forced_rotation.store(block_rotation != 0, std::memory_order_release);
        MarkSettingsDirty(*context);
      }
      if (block_rotation != 0 && context->rotation_manager.load(std::memory_order_acquire) == 0) {
        const auto unavailable = context->localizer.Text(
            "status.forced_rotation_unavailable", "Forced rotation blocking is unavailable for the current camera.");
        ui->text(ui->user, anomaly::sdk::StringView(unavailable));
      }
      int unclamp_view = context->unclamp_view.load(std::memory_order_acquire) ? 1 : 0;
      const auto unclamp_label = context->localizer.Label(
          "setting.unclamp_view", "Lift view pitch and yaw limits", "unclamp-view");
      if (ui->checkbox(ui->user, anomaly::sdk::StringView(unclamp_label), &unclamp_view) != 0) {
        context->unclamp_view.store(unclamp_view != 0, std::memory_order_release);
        MarkSettingsDirty(*context);
      }
      if (unclamp_view != 0 && context->rotation_manager.load(std::memory_order_acquire) == 0) {
        const auto unavailable = context->localizer.Text(
            "status.unclamp_view_unavailable", "Lifting the view limits is unavailable for the current camera.");
        ui->text(ui->user, anomaly::sdk::StringView(unavailable));
      }
      ui->separator(ui->user);
      const std::string view_distance_section = context->localizer.Text(
          "section.view_distance", "View Distance");
      ui->text(ui->user, anomaly::sdk::StringView(view_distance_section));
      const std::string distance_label = context->localizer.Label(
          "setting.distance", "Extra view distance", "camera-distance");
      const std::string restore_label = context->localizer.Label(
          "action.restore_game_default", "Restore game default",
          "restore-game-distance");
      const auto draw_distance = [&]() {
        double distance = context->distance.load(std::memory_order_acquire);
        if (ui->input_double(ui->user,
                             anomaly::sdk::StringView(distance_label),
                             &distance, 100.0, 1000.0) != 0 &&
            DistanceValid(distance)) {
          context->distance.store(distance, std::memory_order_release);
          MarkSettingsDirty(*context);
        }
      };
      if (ui->begin_table(ui->user,
                          anomaly::sdk::StringView("camera-distance-row"), 2,
                          0, 0.0F, 0.0F) != 0) {
        ui->table_next_row(ui->user);
        static_cast<void>(ui->table_next_column(ui->user));
        draw_distance();
        static_cast<void>(ui->table_next_column(ui->user));
        if (ui->button(ui->user, anomaly::sdk::StringView(restore_label), 0.0F,
                       0.0F) != 0) {
          context->distance.store(kDefaultDistance,
                                  std::memory_order_release);
          MarkSettingsDirty(*context);
        }
        ui->end_table(ui->user);
      } else {
        draw_distance();
      }

      const float stored_fov = context->fov.load(std::memory_order_acquire);
      const float game_fov = context->fov_game.load(std::memory_order_acquire);
      const std::string fov_label = context->localizer.Label(
          "setting.fov", "Field of view", "camera-fov");
      const std::string restore_fov_label = context->localizer.Label(
          "action.restore_game_default", "Restore game default",
          "restore-game-fov");
      const auto draw_fov = [&]() {
        // A stored 0 means "leave the lens to the game", and the field then shows the lens the
        // game's own POV carries instead of a sentinel, so stepping it walks away from that value
        // rather than jumping across the band below the minimum lens. It stays at the stored 0
        // until the game's own lens has been read.
        double fov = stored_fov == kDefaultFov && game_fov > 0.0F
                         ? static_cast<double>((std::clamp)(
                               game_fov, kMinimumFov, kMaximumFov))
                         : static_cast<double>(stored_fov);
        if (ui->input_double(ui->user, anomaly::sdk::StringView(fov_label),
                             &fov, 1.0, 10.0) != 0 &&
            std::isfinite(fov) && fov >= 0.0) {
          context->fov.store(FovValue(static_cast<float>(fov)),
                             std::memory_order_release);
          MarkSettingsDirty(*context);
        }
      };
      if (ui->begin_table(ui->user, anomaly::sdk::StringView("camera-fov-row"),
                          2, 0, 0.0F, 0.0F) != 0) {
        ui->table_next_row(ui->user);
        static_cast<void>(ui->table_next_column(ui->user));
        draw_fov();
        static_cast<void>(ui->table_next_column(ui->user));
        if (ui->button(ui->user, anomaly::sdk::StringView(restore_fov_label),
                       0.0F, 0.0F) != 0) {
          context->fov.store(kDefaultFov, std::memory_order_release);
          MarkSettingsDirty(*context);
        }
        ui->end_table(ui->user);
      } else {
        draw_fov();
      }

      ui->separator(ui->user);
      const std::string free_section =
          context->localizer.Text("section.free_camera", "Free Camera");
      ui->text(ui->user, anomaly::sdk::StringView(free_section));
      int enabled =
          context->configured_enabled.load(std::memory_order_acquire) ? 1 : 0;
      const std::string enabled_label = context->localizer.Label(
          "setting.enabled", "Enabled", "free-camera-enabled");
      if (ui->checkbox(ui->user, anomaly::sdk::StringView(enabled_label),
                       &enabled) != 0) {
        SetFreeCameraEnabled(*context, enabled != 0);
      }

      int streaming_source_follows_camera =
          context->streaming_source_follows_camera.load(
              std::memory_order_acquire)
              ? 1
              : 0;
      const std::string streaming_source_follows_camera_label =
          context->localizer.Label(
              "setting.streaming_source_follows_camera",
              "Scene loads around free camera",
              "free-camera-streaming-source-follows-camera");
      if (ui->checkbox(
              ui->user,
              anomaly::sdk::StringView(streaming_source_follows_camera_label),
              &streaming_source_follows_camera) != 0) {
        SetStreamingSourceFollowsCamera(
            *context, streaming_source_follows_camera != 0);
      }

      const std::string speed_label = context->localizer.Label(
          "setting.speed", "Movement speed", "free-camera-speed");
      const std::string reset_speed_label = context->localizer.Label(
          "action.reset_speed", "Reset speed", "reset-free-camera-speed");
      const auto draw_speed = [&]() {
        std::uint32_t speed = static_cast<std::uint32_t>(
            std::lround(context->speed.load(std::memory_order_acquire)));
        if (ui->input_uint32(ui->user, anomaly::sdk::StringView(speed_label),
                             &speed, 50U, 200U) != 0) {
          context->speed.store(
              static_cast<float>(
                  (std::clamp)(speed, static_cast<std::uint32_t>(kMinimumSpeed),
                               static_cast<std::uint32_t>(kMaximumSpeed))),
              std::memory_order_release);
          MarkSettingsDirty(*context);
        }
      };
      if (ui->begin_table(ui->user,
                          anomaly::sdk::StringView("free-camera-speed-row"), 2,
                          0, 0.0F, 0.0F) != 0) {
        ui->table_next_row(ui->user);
        static_cast<void>(ui->table_next_column(ui->user));
        draw_speed();
        static_cast<void>(ui->table_next_column(ui->user));
        if (ui->button(ui->user,
                       anomaly::sdk::StringView(reset_speed_label), 0.0F,
                       0.0F) != 0) {
          context->speed.store(kDefaultSpeed, std::memory_order_release);
          MarkSettingsDirty(*context);
        }
        ui->end_table(ui->user);
      } else {
        draw_speed();
      }

      if (context->capturing_toggle.load(std::memory_order_acquire)) {
        const std::string capture_label = context->localizer.Label(
            "action.capture_key", "Press a key...", "free-camera-hotkey");
        if (ui->button(ui->user, anomaly::sdk::StringView(capture_label),
                       0.0F, 0.0F) != 0) {
          context->capturing_toggle.store(false, std::memory_order_release);
        } else {
          CaptureToggleKey(*context);
        }
      } else {
        const std::string key_name = VirtualKeyName(
            *context, context->toggle_key.load(std::memory_order_acquire));
        const std::array<std::string_view, 1> arguments{key_name};
        std::string activation_label = context->localizer.Format(
            "setting.activation_key", "Activation key: {0}", arguments);
        activation_label.append("###free-camera-hotkey");
        if (ui->button(ui->user, anomaly::sdk::StringView(activation_label),
                       0.0F, 0.0F) != 0) {
          context->capturing_toggle.store(true, std::memory_order_release);
          context->capturing_teleport.store(false, std::memory_order_release);
        }
      }

      const std::string guide = context->localizer.Text(
          "controls.guide", "W/A/S/D: Forward / Backward / Left / Right\n"
                            "Space: Up\nShift: Down");
      ui->text(ui->user, anomaly::sdk::StringView(guide));

      if (developer_mode) {
        ui->separator(ui->user);
        const std::string developer_section = context->localizer.Text(
            "section.developer", "Developer tools");
        ui->text(ui->user, anomaly::sdk::StringView(developer_section));
        const std::string teleport_label = context->localizer.Label(
            "action.teleport_to_camera", "Teleport to camera position",
            "teleport-to-camera");
        if (ui->button(ui->user, anomaly::sdk::StringView(teleport_label),
                       0.0F, 0.0F) != 0) {
          QueueTeleport(*context);
        }
        if (context->capturing_teleport.load(std::memory_order_acquire)) {
          const std::string capture_label = context->localizer.Label(
              "action.capture_teleport_key", "Press a key...",
              "teleport-hotkey");
          if (ui->button(ui->user, anomaly::sdk::StringView(capture_label),
                         0.0F, 0.0F) != 0) {
            context->capturing_teleport.store(false, std::memory_order_release);
          } else {
            CaptureTeleportKey(*context);
          }
        } else {
          const std::string key_name = VirtualKeyName(
              *context, context->teleport_key.load(std::memory_order_acquire));
          const std::array<std::string_view, 1> arguments{key_name};
          std::string activation_label = context->localizer.Format(
              "setting.teleport_key", "Teleport key: {0}", arguments);
          activation_label.append("###teleport-hotkey");
          if (ui->button(ui->user, anomaly::sdk::StringView(activation_label),
                         0.0F, 0.0F) != 0) {
            context->capturing_teleport.store(true, std::memory_order_release);
            context->capturing_toggle.store(false, std::memory_order_release);
          }
        }
      } else {
        context->capturing_teleport.store(false, std::memory_order_release);
      }
    }
  } catch (...) {
  }
  if (window_begun)
    ui->end_window(ui->user);
}

} // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL
AnomalyPluginEntryV1(AnomalyPluginDescriptorV1 *descriptor) {
  if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor))
    return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
  *descriptor = {sizeof(*descriptor),
                 ANOMALY_PLUGIN_API_V1_MAJOR,
                 ANOMALY_PLUGIN_API_V1_MINOR,
                 anomaly::sdk::StringView("anomaly.camera-tools"),
                 anomaly::sdk::StringView("Camera Tools"),
                 anomaly::sdk::StringView("Anomaly"),
                 anomaly::sdk::StringView("1.1.0"),
                 Load,
                 Start,
                 Stop,
                 Unload,
                 Update,
                 Draw};
  return anomaly::sdk::Ok();
}
