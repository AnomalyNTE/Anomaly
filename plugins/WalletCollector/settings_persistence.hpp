#pragma once

#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/services/json.h"
#include "anomaly/sdk/services/platform.h"
#include "automation_settings.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wallet_collector::settings_persistence {

constexpr std::string_view kSchemaId = "anomaly.wallet-collector.settings";
constexpr std::uint32_t kSchemaVersion = 2;
constexpr std::uint32_t kLegacySchemaVersion = 1;
constexpr std::size_t kMaximumDocumentBytes = 4096;
constexpr std::uint32_t kDefaultWalletTarget = 10;
constexpr std::uint32_t kMaximumWalletTarget = 500;

constexpr std::string_view kSchemaJson = R"({
  "type":"object",
  "additionalProperties":false,
  "required":["wallet_target","query_delay_seconds","retry_delay_seconds","only_advance_after_pickup","max_pickup_retries","max_teleport_resends","collection_mode"],
  "properties":{
    "wallet_target":{"type":"integer","minimum":1,"maximum":500},
    "query_delay_seconds":{"type":"number","minimum":0,"maximum":10},
    "retry_delay_seconds":{"type":"number","minimum":0.25,"maximum":10},
    "only_advance_after_pickup":{"type":"boolean"},
    "max_pickup_retries":{"type":"integer","minimum":1,"maximum":50},
    "max_teleport_resends":{"type":"integer","minimum":0,"maximum":20},
    "collection_mode":{"type":"string","enum":["navigation","teleport"]}
  }
})";

struct Settings final {
  std::uint32_t wallet_target{kDefaultWalletTarget};
  double query_delay_seconds{
      automation_settings::kDefaultQueryDelaySeconds};
  double retry_delay_seconds{
      automation_settings::kDefaultRetryDelaySeconds};
  bool only_advance_after_pickup{
      automation_settings::kDefaultOnlyAdvanceAfterPickup};
  bool teleport_mode{};
  std::uint32_t max_pickup_retries{
      automation_settings::kDefaultPickupRetries};
  std::uint32_t max_teleport_resends{
      automation_settings::kDefaultTeleportResends};
};

inline Settings Normalize(Settings settings) noexcept {
  settings.wallet_target = (std::clamp)(
      settings.wallet_target, 1U, kMaximumWalletTarget);
  settings.query_delay_seconds = automation_settings::ClampDelay(
      settings.query_delay_seconds,
      automation_settings::kDefaultQueryDelaySeconds,
      automation_settings::kMaximumQueryDelaySeconds);
  settings.retry_delay_seconds = automation_settings::ClampRetryDelay(
      settings.retry_delay_seconds,
      automation_settings::kDefaultRetryDelaySeconds,
      automation_settings::kMaximumRetryDelaySeconds);
  settings.max_pickup_retries = automation_settings::ClampPickupRetries(
      settings.max_pickup_retries);
  settings.max_teleport_resends = automation_settings::ClampTeleportResends(
      settings.max_teleport_resends);
  return settings;
}

inline void AppendNumber(std::string& output, const double value) {
  char buffer[64]{};
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (result.ec != std::errc{}) throw std::runtime_error("cannot format setting");
  output.append(buffer, result.ptr);
}

inline std::string Serialize(const Settings& input) {
  const Settings settings = Normalize(input);
  std::string output;
  output.reserve(256);
  output.append("{\"wallet_target\":");
  char integer[16]{};
  const auto target = std::to_chars(
      integer, integer + sizeof(integer), settings.wallet_target);
  if (target.ec != std::errc{}) throw std::runtime_error("cannot format setting");
  output.append(integer, target.ptr);
  output.append(",\"query_delay_seconds\":");
  AppendNumber(output, settings.query_delay_seconds);
  output.append(",\"retry_delay_seconds\":");
  AppendNumber(output, settings.retry_delay_seconds);
  output.append(",\"only_advance_after_pickup\":");
  output.append(settings.only_advance_after_pickup ? "true" : "false");
  output.append(",\"max_pickup_retries\":");
  const auto pickup_retries = std::to_chars(
      integer, integer + sizeof(integer), settings.max_pickup_retries);
  if (pickup_retries.ec != std::errc{})
    throw std::runtime_error("cannot format setting");
  output.append(integer, pickup_retries.ptr);
  output.append(",\"max_teleport_resends\":");
  const auto teleport_resends = std::to_chars(
      integer, integer + sizeof(integer), settings.max_teleport_resends);
  if (teleport_resends.ec != std::errc{})
    throw std::runtime_error("cannot format setting");
  output.append(integer, teleport_resends.ptr);
  output.append(",\"collection_mode\":\"");
  output.append(settings.teleport_mode ? "teleport" : "navigation");
  output.append("\"}");
  return output;
}

enum class LoadResult : std::uint32_t {
  unavailable,
  defaults,
  loaded,
  invalid,
};

// Plugin-local variant of the SDK's debounced queue. The host forbids
// synchronous state I/O from render callbacks, so the UI observes these
// worker-owned outcomes instead of trying to read the file while drawing.
class TrackedSaveQueue final {
public:
  void Bind(const AnomalyHostApiV1* host, const AnomalyConfigServiceV1* config,
            const std::string_view id, const std::uint32_t version) {
    Reset();
    config_ = config;
    id_ = id;
    version_ = version;
    const auto scheduler = anomaly::sdk::Host(host).Query<AnomalySchedulerServiceV1>(
        ANOMALY_SCHEDULER_SERVICE_V1_ID, ANOMALY_SCHEDULER_SERVICE_V1_VERSION);
    if (scheduler && scheduler->struct_size >= sizeof(*scheduler.get()) && scheduler->schedule)
      scheduler_ = scheduler.get();
  }

  bool Queue(const std::string_view document) noexcept {
    if (!config_ || !config_->write_atomic) return false;
    try {
      std::string snapshot(document);
      std::scoped_lock lock(mutex_);
      pending_ = std::move(snapshot);
      changed_at_ = Clock::now();
      dirty_.store(true, std::memory_order_release);
      ScheduleLocked(500);
      // Report a scheduler failure now rather than leaving the UI on its
      // defaults until Stop. The pending snapshot is retained for that Flush.
      return scheduled_;
    } catch (...) {
      return false;
    }
  }

  bool Flush() noexcept { return FlushPending(false); }

  [[nodiscard]] bool LatestWriteConfirmed() const noexcept {
    return successful_writes_.load(std::memory_order_acquire) > 0 &&
        !dirty_.load(std::memory_order_acquire) &&
        !last_write_failed_.load(std::memory_order_acquire);
  }

  [[nodiscard]] bool LastWriteFailed() const noexcept {
    return last_write_failed_.load(std::memory_order_acquire);
  }

  // Lifecycle only, after callbacks from the previous binding have drained.
  void Reset() {
    std::scoped_lock lock(mutex_);
    pending_.reset();
    scheduled_ = false;
    config_ = nullptr;
    scheduler_ = nullptr;
    successful_writes_.store(0, std::memory_order_release);
    dirty_.store(false, std::memory_order_release);
    last_write_failed_.store(false, std::memory_order_release);
  }

private:
  using Clock = std::chrono::steady_clock;

  void ScheduleLocked(const std::uint32_t delay) {
    if (scheduled_ || !scheduler_) return;
    AnomalyGenerationHandleV1 task{};
    scheduled_ = anomaly::sdk::Succeeded(scheduler_->schedule(
        scheduler_->user, delay, SaveTask, this, &task)) && task.id != 0;
  }

  bool FlushPending(const bool debounce) noexcept {
    std::scoped_lock io_lock(io_mutex_);
    std::optional<std::string> document;
    {
      std::scoped_lock lock(mutex_);
      if (debounce && pending_) {
        const auto remaining =
            std::chrono::milliseconds(500) - (Clock::now() - changed_at_);
        if (remaining > Clock::duration::zero()) {
          ScheduleLocked(static_cast<std::uint32_t>(
              std::chrono::ceil<std::chrono::milliseconds>(remaining).count()));
          // If the timer cannot be re-armed (for example while the scheduler is
          // shutting down), write the pending snapshot now instead of stranding
          // it without either a worker or a visible failure.
          if (scheduled_) return true;
        }
      }
      document = std::exchange(pending_, {});
    }
    if (!document) return true;

    bool written = false;
    try {
      written = anomaly::sdk::Succeeded(config_->write_atomic(
          config_->user, anomaly::sdk::StringView(id_), version_,
          {reinterpret_cast<const std::uint8_t*>(document->data()), document->size()}));
    } catch (...) {}

    std::scoped_lock lock(mutex_);
    if (written) {
      successful_writes_.fetch_add(1, std::memory_order_release);
      last_write_failed_.store(false, std::memory_order_release);
      if (!pending_) dirty_.store(false, std::memory_order_release);
      return true;
    }
    if (!pending_) pending_ = std::move(document);
    last_write_failed_.store(true, std::memory_order_release);
    if (debounce) ScheduleLocked(500);
    return false;
  }

  static void ANOMALY_CALL SaveTask(void* raw, AnomalyGenerationHandleV1) noexcept {
    auto& queue = *static_cast<TrackedSaveQueue*>(raw);
    {
      std::scoped_lock lock(queue.mutex_);
      queue.scheduled_ = false;
    }
    static_cast<void>(queue.FlushPending(true));
  }

  const AnomalyConfigServiceV1* config_{};
  const AnomalySchedulerServiceV1* scheduler_{};
  std::string id_;
  std::uint32_t version_{};
  std::mutex mutex_;
  std::mutex io_mutex_;
  std::optional<std::string> pending_;
  Clock::time_point changed_at_{};
  bool scheduled_{};
  std::atomic<std::uint64_t> successful_writes_{0};
  std::atomic_bool dirty_{};
  std::atomic_bool last_write_failed_{};
};

class Store final {
public:
  Store() = default;
  Store(const Store&) = delete;
  Store& operator=(const Store&) = delete;

  // Lifecycle only. Reading or schema failures leave the store non-writable so
  // defaults can never silently replace an unreadable or newer saved document.
  LoadResult Load(const AnomalyHostApiV1* raw_host, Settings& settings) noexcept {
    settings = {};
    writable_ = false;
    queue_.Reset();
    try {
      const anomaly::sdk::Host host(raw_host);
      const auto* config = host.Query<AnomalyConfigServiceV1>(
          ANOMALY_CONFIG_SERVICE_V1_ID).get();
      const auto* json = host.Query<AnomalyJsonServiceV1>(
          ANOMALY_JSON_SERVICE_V1_ID).get();
      const auto* scheduler = host.Query<AnomalySchedulerServiceV1>(
          ANOMALY_SCHEDULER_SERVICE_V1_ID).get();
      if (!ConfigReady(config) || !JsonReady(json) || !SchedulerReady(scheduler))
        return LoadResult::unavailable;

      AnomalyGenerationHandleV1 schema{};
      const auto registration = config->register_schema(
          config->user, anomaly::sdk::StringView(kSchemaId), kSchemaVersion,
          {reinterpret_cast<const std::uint8_t*>(kSchemaJson.data()),
           kSchemaJson.size()}, &schema);
      if (!anomaly::sdk::Succeeded(registration)) return LoadResult::unavailable;

      queue_.Bind(raw_host, config, kSchemaId, kSchemaVersion);
      config_ = config;
      json_ = json;

      std::uint32_t version{};
      std::size_t size{};
      auto status = config->read(
          config->user, anomaly::sdk::StringView(kSchemaId), &version, {}, &size);
      if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) {
        writable_ = true;
        return LoadResult::defaults;
      }
      if ((status.code != ANOMALY_STATUS_V1_OK &&
           status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) ||
          (version != kSchemaVersion && version != kLegacySchemaVersion) ||
          size == 0 || size > kMaximumDocumentBytes)
        return LoadResult::invalid;

      std::vector<std::uint8_t> document(size);
      std::size_t copied = document.size();
      status = config->read(
          config->user, anomaly::sdk::StringView(kSchemaId), &version,
          {document.data(), document.size()}, &copied);
      if (!anomaly::sdk::Succeeded(status) ||
          (version != kSchemaVersion && version != kLegacySchemaVersion) ||
          copied == 0 || copied > document.size())
        return LoadResult::invalid;

      Settings decoded;
      if (!Decode(json, version, document.data(), copied, decoded))
        return LoadResult::invalid;
      settings = Normalize(decoded);
      writable_ = true;
      return LoadResult::loaded;
    } catch (...) {
      settings = {};
      writable_ = false;
      config_ = nullptr;
      json_ = nullptr;
      return LoadResult::unavailable;
    }
  }

  [[nodiscard]] bool writable() const noexcept { return writable_; }

  // Render thread: reads only lock-free status published by the save worker.
  // True means the current snapshot was written successfully; enqueueing alone
  // never counts as a save.
  [[nodiscard]] bool HasSavedDocument() const noexcept {
    return writable_ && queue_.LatestWriteConfirmed();
  }

  [[nodiscard]] bool LastWriteFailed() const noexcept {
    return writable_ && queue_.LastWriteFailed();
  }

  // Render/Worker/Lifecycle after Load. True means queued, not yet persisted;
  // Flush on Stop reports the final synchronous write result.
  bool Queue(const Settings& settings) noexcept {
    if (!writable_) return false;
    try {
      return queue_.Queue(Serialize(settings));
    } catch (...) {
      return false;
    }
  }

  bool Flush() noexcept {
    if (!writable_) return true;
    try {
      return queue_.Flush();
    } catch (...) {
      return false;
    }
  }

private:
  template <typename Table, typename Field>
  static bool HasField(const Table* table, const std::size_t offset) noexcept {
    return table != nullptr && table->struct_size >= offset + sizeof(Field);
  }

  static bool ConfigReady(const AnomalyConfigServiceV1* config) noexcept {
    return HasField<AnomalyConfigServiceV1,
                    decltype(AnomalyConfigServiceV1::register_schema)>(
               config, offsetof(AnomalyConfigServiceV1, register_schema)) &&
           HasField<AnomalyConfigServiceV1,
                    decltype(AnomalyConfigServiceV1::read)>(
               config, offsetof(AnomalyConfigServiceV1, read)) &&
           HasField<AnomalyConfigServiceV1,
                    decltype(AnomalyConfigServiceV1::write_atomic)>(
               config, offsetof(AnomalyConfigServiceV1, write_atomic)) &&
           config->register_schema != nullptr && config->read != nullptr &&
           config->write_atomic != nullptr;
  }

  static bool JsonReady(const AnomalyJsonServiceV1* json) noexcept {
    return HasField<AnomalyJsonServiceV1, decltype(AnomalyJsonServiceV1::parse)>(
               json, offsetof(AnomalyJsonServiceV1, parse)) &&
           HasField<AnomalyJsonServiceV1, decltype(AnomalyJsonServiceV1::release)>(
               json, offsetof(AnomalyJsonServiceV1, release)) &&
           HasField<AnomalyJsonServiceV1, decltype(AnomalyJsonServiceV1::kind)>(
               json, offsetof(AnomalyJsonServiceV1, kind)) &&
           HasField<AnomalyJsonServiceV1,
                    decltype(AnomalyJsonServiceV1::boolean_value)>(
               json, offsetof(AnomalyJsonServiceV1, boolean_value)) &&
           HasField<AnomalyJsonServiceV1,
                    decltype(AnomalyJsonServiceV1::number_value)>(
               json, offsetof(AnomalyJsonServiceV1, number_value)) &&
           HasField<AnomalyJsonServiceV1,
                    decltype(AnomalyJsonServiceV1::string_value)>(
               json, offsetof(AnomalyJsonServiceV1, string_value)) &&
           HasField<AnomalyJsonServiceV1,
                    decltype(AnomalyJsonServiceV1::object_size)>(
               json, offsetof(AnomalyJsonServiceV1, object_size)) &&
           HasField<AnomalyJsonServiceV1,
                    decltype(AnomalyJsonServiceV1::object_find)>(
               json, offsetof(AnomalyJsonServiceV1, object_find)) &&
           json->parse != nullptr && json->release != nullptr &&
           json->kind != nullptr && json->boolean_value != nullptr &&
           json->number_value != nullptr && json->string_value != nullptr &&
           json->object_size != nullptr && json->object_find != nullptr;
  }

  static bool SchedulerReady(const AnomalySchedulerServiceV1* scheduler) noexcept {
    return scheduler != nullptr && scheduler->struct_size >= sizeof(*scheduler) &&
           scheduler->schedule != nullptr;
  }

  struct OwnedNode final {
    const AnomalyJsonServiceV1* service{};
    AnomalyGenerationHandleV1 handle{};

    ~OwnedNode() {
      if (service != nullptr && service->release != nullptr && handle.id != 0)
        static_cast<void>(service->release(service->user, handle));
    }

    bool Find(const AnomalyJsonServiceV1* json,
              const AnomalyGenerationHandleV1 parent,
              const std::string_view key) noexcept {
      service = json;
      return json != nullptr && handle.id == 0 &&
             anomaly::sdk::Succeeded(json->object_find(
                 json->user, parent, anomaly::sdk::StringView(key), &handle)) &&
             handle.id != 0;
    }
  };

  static bool ReadBoolean(const AnomalyJsonServiceV1* json,
                          const AnomalyGenerationHandleV1 parent,
                          const std::string_view key, bool& output) noexcept {
    OwnedNode child;
    if (!child.Find(json, parent, key)) return false;
    std::int32_t value{};
    if (!anomaly::sdk::Succeeded(
            json->boolean_value(json->user, child.handle, &value)) ||
        (value != 0 && value != 1))
      return false;
    output = value != 0;
    return true;
  }

  static bool ReadNumber(const AnomalyJsonServiceV1* json,
                         const AnomalyGenerationHandleV1 parent,
                         const std::string_view key, double& output) noexcept {
    OwnedNode child;
    if (!child.Find(json, parent, key)) return false;
    double value{};
    if (!anomaly::sdk::Succeeded(
            json->number_value(json->user, child.handle, &value)) ||
        !std::isfinite(value))
      return false;
    output = value;
    return true;
  }

  static bool ReadMode(const AnomalyJsonServiceV1* json,
                       const AnomalyGenerationHandleV1 parent,
                       bool& teleport) noexcept {
    OwnedNode child;
    if (!child.Find(json, parent, "collection_mode")) return false;
    std::array<char, 16> value{};
    std::size_t size = value.size();
    if (!anomaly::sdk::Succeeded(json->string_value(
            json->user, child.handle, value.data(), &size)) ||
        size == 0 || size > value.size())
      return false;
    // string_value reports the required size including the trailing NUL.
    // Compare the full returned length rather than using strcmp, which would
    // also accept a longer enum containing an embedded NUL.
    const std::string_view text(value.data(), size - 1);
    if (text == "navigation") {
      teleport = false;
      return true;
    }
    if (text == "teleport") {
      teleport = true;
      return true;
    }
    return false;
  }

  static bool Decode(const AnomalyJsonServiceV1* json,
                     const std::uint32_t stored_version,
                     const std::uint8_t* data, const std::size_t size,
                     Settings& settings) noexcept {
    if (json == nullptr || data == nullptr || size == 0) return false;
    OwnedNode root;
    root.service = json;
    if (!anomaly::sdk::Succeeded(json->parse(
            json->user,
            {reinterpret_cast<const char*>(data), size}, &root.handle)) ||
        root.handle.id == 0)
      return false;
    std::uint32_t kind{};
    std::size_t members{};
    if (!anomaly::sdk::Succeeded(json->kind(json->user, root.handle, &kind)) ||
        kind != ANOMALY_JSON_V1_OBJECT ||
        !anomaly::sdk::Succeeded(
            json->object_size(json->user, root.handle, &members)) ||
        (stored_version == kLegacySchemaVersion ? members != 5
         : stored_version == kSchemaVersion   ? members != 7
                                               : true))
      return false;

    Settings parsed;
    double target{};
    if (!ReadNumber(json, root.handle, "wallet_target", target) ||
        target < 1.0 || target > static_cast<double>(kMaximumWalletTarget) ||
        std::floor(target) != target)
      return false;
    parsed.wallet_target = static_cast<std::uint32_t>(target);
    if (!ReadNumber(json, root.handle, "query_delay_seconds",
                    parsed.query_delay_seconds) ||
        parsed.query_delay_seconds <
            automation_settings::kMinimumDelaySeconds ||
        parsed.query_delay_seconds >
            automation_settings::kMaximumQueryDelaySeconds)
      return false;
    if (!ReadNumber(json, root.handle, "retry_delay_seconds",
                    parsed.retry_delay_seconds) ||
        parsed.retry_delay_seconds <
            automation_settings::kMinimumRetryDelaySeconds ||
        parsed.retry_delay_seconds >
            automation_settings::kMaximumRetryDelaySeconds)
      return false;
    if (!ReadBoolean(json, root.handle, "only_advance_after_pickup",
                     parsed.only_advance_after_pickup))
      return false;
    if (stored_version == kSchemaVersion) {
      double pickup_retries{};
      double teleport_resends{};
      if (!ReadNumber(json, root.handle, "max_pickup_retries",
                      pickup_retries) ||
          pickup_retries <
              static_cast<double>(automation_settings::kMinimumPickupRetries) ||
          pickup_retries >
              static_cast<double>(automation_settings::kMaximumPickupRetries) ||
          std::floor(pickup_retries) != pickup_retries)
        return false;
      if (!ReadNumber(json, root.handle, "max_teleport_resends",
                      teleport_resends) ||
          teleport_resends < static_cast<double>(
              automation_settings::kMinimumTeleportResends) ||
          teleport_resends >
              static_cast<double>(automation_settings::kMaximumTeleportResends) ||
          std::floor(teleport_resends) != teleport_resends)
        return false;
      parsed.max_pickup_retries = static_cast<std::uint32_t>(pickup_retries);
      parsed.max_teleport_resends =
          static_cast<std::uint32_t>(teleport_resends);
    }
    if (!ReadMode(json, root.handle, parsed.teleport_mode)) return false;
    settings = parsed;
    return true;
  }

  const AnomalyConfigServiceV1* config_{};
  const AnomalyJsonServiceV1* json_{};
  TrackedSaveQueue queue_;
  bool writable_{};
};

} // namespace wallet_collector::settings_persistence
