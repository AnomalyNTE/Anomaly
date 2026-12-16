// 时间控制：把本地世界时间跳到指定时刻，并在需要时把时间锁定在该时刻。
//
// 实现要点：
//  * 写入走游戏自己的 UFunction `SetTimeOfDayNormalized(float)`，读取走
//    `GetTimeOfDayNormalized()`；两者都通过宿主的 anomaly.ue5.process-event 调用。
//  * 天气对象（UltraDynamicWeatherBase 的活实例）通过对象注册表扫描定位，类/函数身份与
//    参数表都由反射校验；所有偏移来自 profile/compatibility.profile.json。
//  * 锁定 = 周期性重放锁定值，不调用游戏的暂停接口：插件停用后写入自然停止，时间恢复流逝。
//  * 只有 on_update（Game 域）会调用 UFunction；on_draw 只读快照、只置请求标志。

#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/localization.hpp"
#include "anomaly/sdk/services/core.h"
#include "anomaly/sdk/services/nte.h"
#include "anomaly/sdk/services/platform.h"
#include "anomaly/sdk/services/ue5.h"

#include "anomaly/sdk/config_save_queue.hpp"
#include "time_math.hpp"
#include "time_profile.hpp"
#include "ue_time.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

using anomaly::sdk::Host;
using anomaly::sdk::StringView;

using Clock = std::chrono::steady_clock;

// 语义合同：函数名是不变的身份；对象路径只是快速通道，路径失效时按名字在对象注册表里
// 扫描 UFunction，再从它的 Outer 读出真正所属的类。
constexpr std::string_view kWriteFunctionName = "SetTimeOfDayNormalized";
constexpr std::string_view kReadFunctionName = "GetTimeOfDayNormalized";
constexpr std::string_view kWeatherSetName = "ChangeWeather";
constexpr std::string_view kWeatherGetName = "GetCurrentWeatherIndex";
constexpr std::string_view kWeatherGetUnlockedName = "GetCurrentWeatherIndexWithOutLock";
// EWeatherIndex 的声明顺序：默认、晴天、下雨、下雪。
constexpr int kWeatherCount = 4;
constexpr int kWeatherDefaultTarget = 1;
constexpr std::string_view kWritePath =
    "/Script/HTGame.UltraDynamicWeatherBase.SetTimeOfDayNormalized";
constexpr std::string_view kReadPath =
    "/Script/HTGame.UltraDynamicWeatherBase.GetTimeOfDayNormalized";

constexpr std::string_view kFunctionClassPath = "/Script/CoreUObject.Function";

constexpr std::uint32_t kScanBudget = 8192;
constexpr std::uint32_t kFunctionScanBudget = 8192;
constexpr std::uint32_t kFunctionNameBudget = 4096;
constexpr auto kReadPeriod = std::chrono::milliseconds(250);
constexpr auto kApplyPeriod = std::chrono::milliseconds(250);
constexpr auto kFunctionRetry = std::chrono::seconds(5);
constexpr auto kActorRetry = std::chrono::seconds(2);
constexpr double kLockDrift = 0.002;  // 约 0.05 游戏分钟
constexpr std::uint32_t kFailureLimit = 5;
constexpr std::size_t kMaximumSettingsBytes = 512;

constexpr std::string_view kSchemaId = "tpwalk1145.time-of-day.settings";
constexpr std::uint32_t kSchemaVersion = 1;
constexpr std::string_view kSettingsSchema = R"json(
{
  "type": "object",
  "additionalProperties": false,
  "required": ["schemaVersion", "targetHour", "targetMinute"],
  "properties": {
    "schemaVersion": {"const": 1},
    "targetHour": {"type": "integer", "minimum": 0, "maximum": 23},
    "targetMinute": {"type": "integer", "minimum": 0, "maximum": 59}
  }
}
)json";

enum class Status : int {
    idle = 0,
    not_in_world = 1,
    locating = 2,
    contract_missing = 4,
    scanning = 5,
    ready = 6,
    read_only = 7,
    invoke_failed = 8,
};

enum class Phase : int { idle = 0, locating = 1, bound = 2, failed = 3 };

struct View final {
    int status{};
    int locked{};
    int can_write{};
    int can_read{};
    int have_time{};
    std::uint32_t hour{};
    std::uint32_t minute{};
    std::uint32_t scanned{};
    std::uint32_t total{};
    std::uint32_t write_parms{};
    std::uint32_t read_parms{};
    std::uint64_t applies{};
    std::uint64_t faults{};
    int can_set_weather{};
    int weather_locked{};
    int weather_index{-1};
};

struct State final {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyUe5NamesServiceV1* names{};
    const AnomalyUe5ObjectsServiceV1* objects{};
    const AnomalyUe5ProcessEventServiceV1* process_events{};
    const AnomalyUe5WorldServiceV1* world{};
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyConfigServiceV1* config{};
    const AnomalyJsonServiceV1* json{};
    const AnomalyUiServiceV1* ui{};
    anomaly::sdk::Localizer localizer;
    AnomalyGenerationHandleV1 settings_schema{};
    anomaly::sdk::ConfigSaveQueue save_queue;
    std::atomic<std::uint32_t> draft_hour{12};
    std::atomic<std::uint32_t> draft_minute{0};
    std::atomic<int> settings_dirty{0};
    std::atomic<int> jump_request{0};
    std::atomic<std::uint32_t> jump_hour{12};
    std::atomic<std::uint32_t> jump_minute{0};
    std::atomic<int> lock_toggle{0};
    std::atomic<int> weather_request{-1};
    std::atomic<int> weather_lock_toggle{0};
    std::mutex view_mutex;
    View view;
};

struct Binding final {
    Phase phase{Phase::idle};
    Status failed_status{Status::idle};
    std::uintptr_t instance_class{};
    bool path_tried{};
    bool functions_ready{};
    bool weather_search_started{};
    bool weather_search_done{};
    time_of_day_ue::FunctionInfo writer;
    time_of_day_ue::FunctionInfo reader;
    bool can_write{};
    bool can_read{};
    AnomalyGenerationHandleV1 actor{};
    std::uint32_t scan_cursor{};
    std::uint32_t scan_total{};
    bool scanning{};
    AnomalyGenerationHandleV1 world{};
    std::uintptr_t world_pointer{};
    bool have_time{};
    double current{};
    bool locked{};
    double lock_value{};
    Clock::time_point next_read{};
    Clock::time_point next_apply{};
    Clock::time_point retry_at{};
    std::uint32_t failures{};
    std::uint64_t applies{};
    std::uint64_t faults{};
    std::uintptr_t weather_class{};
    AnomalyGenerationHandleV1 weather_actor{};
    time_of_day_ue::FunctionInfo weather_setter;
    time_of_day_ue::FunctionInfo weather_getter;
    bool can_set_weather{};
    bool can_get_weather{};
    bool weather_locked{};
    int weather_target{kWeatherDefaultTarget};
    int weather_index{-1};
    Clock::time_point next_weather_read{};
    Clock::time_point next_weather_apply{};
    std::uint32_t weather_failures{};
    Clock::time_point next_weather_scan{};
};

// 按名字扫描 UFunction 的进度。只在对象路径失效时使用，结果会缓存到 Binding。
struct FunctionSearch final {
    bool active{};
    std::uint32_t cursor{};
    std::uint32_t total{};
    std::uintptr_t function_class{};
    bool write_found{};
    bool read_found{};
    bool weather_set_found{};
    bool weather_get_found{};
    bool weather_get_unlocked_found{};
    time_of_day_ue::FunctionInfo weather_set;
    time_of_day_ue::FunctionInfo weather_get;
    time_of_day_ue::FunctionInfo weather_get_unlocked;
    // 诊断用：本次扫描遇到的、名字里带 TimeOfDay 的函数名，精确匹配失败时写进日志。
    std::vector<std::string> candidates;
};

State g_state;
Binding g_binding;
FunctionSearch g_function_search;
Clock::time_point g_registry_log_at{};
Clock::time_point g_setter_log_at{};

template <typename Struct, typename Field>
bool HasField(const Struct* value, std::size_t offset) noexcept {
    return value != nullptr && value->struct_size >= offset + sizeof(Field);
}

bool HasCoreFunctions(const AnomalyCoreServiceV1* core) noexcept {
    return HasField<AnomalyCoreServiceV1, decltype(AnomalyCoreServiceV1::read_memory)>(
               core, offsetof(AnomalyCoreServiceV1, read_memory)) &&
           core->log != nullptr && core->read_memory != nullptr;
}

bool HasNamesFunctions(const AnomalyUe5NamesServiceV1* names) noexcept {
    return HasField<AnomalyUe5NamesServiceV1, decltype(AnomalyUe5NamesServiceV1::resolve_utf8)>(
               names, offsetof(AnomalyUe5NamesServiceV1, resolve_utf8)) &&
           names->resolve_utf8 != nullptr;
}

bool HasObjectsFunctions(const AnomalyUe5ObjectsServiceV1* objects) noexcept {
    return HasField<AnomalyUe5ObjectsServiceV1, decltype(AnomalyUe5ObjectsServiceV1::find_exact)>(
               objects, offsetof(AnomalyUe5ObjectsServiceV1, find_exact)) &&
           objects->count != nullptr && objects->snapshot_at != nullptr &&
           objects->snapshot_by_handle != nullptr && objects->find_exact != nullptr;
}

bool HasProcessEventFunctions(const AnomalyUe5ProcessEventServiceV1* events) noexcept {
    return HasField<AnomalyUe5ProcessEventServiceV1, decltype(AnomalyUe5ProcessEventServiceV1::invoke)>(
               events, offsetof(AnomalyUe5ProcessEventServiceV1, invoke)) &&
           events->invoke != nullptr;
}

bool HasWorldFunctions(const AnomalyUe5WorldServiceV1* world) noexcept {
    return HasField<AnomalyUe5WorldServiceV1, decltype(AnomalyUe5WorldServiceV1::current)>(
               world, offsetof(AnomalyUe5WorldServiceV1, current)) &&
           world->current != nullptr;
}

bool HasSessionFunctions(const AnomalyNteSessionServiceV1* session) noexcept {
    return HasField<AnomalyNteSessionServiceV1, decltype(AnomalyNteSessionServiceV1::snapshot)>(
               session, offsetof(AnomalyNteSessionServiceV1, snapshot)) &&
           session->snapshot != nullptr;
}

bool HasPlayerFunctions(const AnomalyNtePlayerServiceV1* player) noexcept {
    return HasField<AnomalyNtePlayerServiceV1,
                     decltype(AnomalyNtePlayerServiceV1::get_object_handles)>(
               player, offsetof(AnomalyNtePlayerServiceV1, get_object_handles)) &&
           player->get_object_handles != nullptr;
}

bool HasJsonFunctions(const AnomalyJsonServiceV1* json) noexcept {
    return HasField<AnomalyJsonServiceV1, decltype(AnomalyJsonServiceV1::object_find)>(
               json, offsetof(AnomalyJsonServiceV1, object_find)) &&
           json->parse != nullptr && json->object_find != nullptr &&
           json->number_value != nullptr && json->release != nullptr;
}

bool HasUiText(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::text)>(
               ui, offsetof(AnomalyUiServiceV1, text)) &&
           ui->text != nullptr;
}

bool HasUiWindow(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::text)>(
               ui, offsetof(AnomalyUiServiceV1, text)) &&
           ui->begin_window != nullptr && ui->end_window != nullptr && ui->text != nullptr;
}

bool HasUiButton(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::button_enabled)>(
               ui, offsetof(AnomalyUiServiceV1, button_enabled)) &&
           ui->button_enabled != nullptr;
}

bool HasUiSameLine(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::same_line)>(
               ui, offsetof(AnomalyUiServiceV1, same_line)) &&
           ui->same_line != nullptr;
}

bool HasUiSeparator(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::separator)>(
               ui, offsetof(AnomalyUiServiceV1, separator)) &&
           ui->separator != nullptr;
}

bool HasUiInputUint32(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::input_uint32)>(
               ui, offsetof(AnomalyUiServiceV1, input_uint32)) &&
           ui->input_uint32 != nullptr;
}

bool HasUiNextItemWidth(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::set_next_item_width)>(
               ui, offsetof(AnomalyUiServiceV1, set_next_item_width)) &&
           ui->set_next_item_width != nullptr;
}

bool HasUiWindowConstraints(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1,
                     decltype(AnomalyUiServiceV1::set_next_window_size_constraints)>(
               ui, offsetof(AnomalyUiServiceV1, set_next_window_size_constraints)) &&
           ui->set_next_window_size_constraints != nullptr;
}

bool HasUiNextWindowSize(const AnomalyUiServiceV1* ui) noexcept {
    return HasField<AnomalyUiServiceV1, decltype(AnomalyUiServiceV1::set_next_window_size)>(
               ui, offsetof(AnomalyUiServiceV1, set_next_window_size)) &&
           ui->set_next_window_size != nullptr;
}

void Log(const std::uint32_t level, const std::string_view message) {
    if (g_state.core == nullptr ||
        !HasField<AnomalyCoreServiceV1, decltype(AnomalyCoreServiceV1::log)>(
            g_state.core, offsetof(AnomalyCoreServiceV1, log)) ||
        g_state.core->log == nullptr) {
        return;
    }
    g_state.core->log(g_state.core->user, level, StringView(message));
}

void Text(const AnomalyUiServiceV1* ui, const std::string_view text) {
    if (HasUiText(ui)) ui->text(ui->user, StringView(text));
}

bool HasConfigFunctions(const AnomalyConfigServiceV1* config) noexcept {
    return HasField<AnomalyConfigServiceV1, decltype(AnomalyConfigServiceV1::write_atomic)>(
               config, offsetof(AnomalyConfigServiceV1, write_atomic)) &&
           config->register_schema != nullptr && config->read != nullptr &&
           config->write_atomic != nullptr && config->unregister_schema != nullptr;
}

bool ReadIntegerField(const AnomalyJsonServiceV1& json, const AnomalyGenerationHandleV1 root,
                      const char* key, std::uint32_t& out) {
    AnomalyGenerationHandleV1 child{};
    if (json.object_find(json.user, root, StringView(key), &child).code != ANOMALY_STATUS_V1_OK ||
        child.id == 0) {
        return false;
    }
    double value = 0.0;
    const bool read = json.number_value(json.user, child, &value).code == ANOMALY_STATUS_V1_OK;
    json.release(json.user, child);
    if (!read || !std::isfinite(value) || value < 0.0 || value > 1000.0) return false;
    out = static_cast<std::uint32_t>(value + 0.5);
    return true;
}

bool ParseSettings(const char* document, const std::size_t size) {
    const AnomalyJsonServiceV1* json = g_state.json;
    if (!HasJsonFunctions(json)) return false;
    AnomalyGenerationHandleV1 root{};
    if (json->parse(json->user, AnomalyStringViewV1{document, size}, &root).code !=
            ANOMALY_STATUS_V1_OK ||
        root.id == 0) {
        return false;
    }
    std::uint32_t hour = 12;
    std::uint32_t minute = 0;
    const bool hour_ok = ReadIntegerField(*json, root, "targetHour", hour);
    const bool minute_ok = ReadIntegerField(*json, root, "targetMinute", minute);
    json->release(json->user, root);
    if (!hour_ok || !minute_ok || hour > 23 || minute > 59) return false;
    g_state.draft_hour.store(hour, std::memory_order_relaxed);
    g_state.draft_minute.store(minute, std::memory_order_relaxed);
    return true;
}

enum class SettingsResult { loaded, missing, failed };

SettingsResult LoadSettings() {
    if (!HasConfigFunctions(g_state.config)) return SettingsResult::failed;
    std::uint32_t version = 0;
    std::size_t size = 0;
    AnomalyStatusV1 status = g_state.config->read(
        g_state.config->user, StringView(kSchemaId), &version, {nullptr, 0}, &size);
    if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) return SettingsResult::missing;
    if (status.code != ANOMALY_STATUS_V1_OK || size == 0 || size > kMaximumSettingsBytes)
        return SettingsResult::failed;
    std::vector<std::uint8_t> document(size);
    std::size_t copied = document.size();
    status = g_state.config->read(g_state.config->user, StringView(kSchemaId), &version,
                                  {document.data(), document.size()}, &copied);
    if (status.code != ANOMALY_STATUS_V1_OK || copied == 0 || copied > document.size() ||
        version != kSchemaVersion) {
        return SettingsResult::failed;
    }
    return ParseSettings(reinterpret_cast<const char*>(document.data()), copied)
               ? SettingsResult::loaded
               : SettingsResult::failed;
}

std::string BuildSettingsDocument() {
    char text[128]{};
    std::snprintf(text, sizeof(text),
                  "{\"schemaVersion\":1,\"targetHour\":%u,\"targetMinute\":%u}",
                  static_cast<unsigned>(g_state.draft_hour.load(std::memory_order_relaxed) % 24u),
                  static_cast<unsigned>(g_state.draft_minute.load(std::memory_order_relaxed) % 60u));
    return text;
}

void QueueSettingsSave() {
    if (!HasConfigFunctions(g_state.config)) return;
    try {
        if (g_state.save_queue.Queue(BuildSettingsDocument()))
            g_state.settings_dirty.store(0, std::memory_order_release);
    } catch (...) {
    }
}

void Publish(const Status status) {
    View view{};
    view.status = static_cast<int>(status);
    view.locked = g_binding.locked ? 1 : 0;
    view.can_write = g_binding.can_write ? 1 : 0;
    view.can_read = g_binding.can_read ? 1 : 0;
    view.scanned = g_binding.scan_cursor;
    view.total = g_binding.scan_total;
    view.write_parms = g_binding.writer.parms_size;
    view.read_parms = g_binding.reader.parms_size;
    view.applies = g_binding.applies;
    view.faults = g_binding.faults;
    view.can_set_weather =
        (g_binding.can_set_weather && g_binding.weather_actor.id != 0) ? 1 : 0;
    view.weather_locked = g_binding.weather_locked ? 1 : 0;
    view.weather_index = g_binding.weather_index;
    if (g_binding.have_time) {
        view.have_time = 1;
        time_of_day::ClockFromNormalized(g_binding.current, view.hour, view.minute);
    } else {
        view.hour = g_state.draft_hour.load(std::memory_order_relaxed) % 24u;
        view.minute = g_state.draft_minute.load(std::memory_order_relaxed) % 60u;
    }
    std::scoped_lock lock(g_state.view_mutex);
    g_state.view = view;
}

void ResetBinding() {
    g_binding.phase = Phase::idle;
    g_binding.failed_status = Status::idle;
    g_binding.instance_class = 0;
    g_binding.path_tried = false;
    g_binding.functions_ready = false;
    g_binding.weather_search_started = false;
    g_binding.weather_search_done = false;
    g_function_search = FunctionSearch{};
    g_binding.writer = {};
    g_binding.reader = {};
    g_binding.can_write = false;
    g_binding.can_read = false;
    g_binding.actor = {};
    g_binding.scan_cursor = 0;
    g_binding.scan_total = 0;
    g_binding.scanning = false;
    g_binding.have_time = false;
    g_binding.current = 0.0;
    g_binding.locked = false;
    g_binding.lock_value = 0.0;
    g_binding.next_read = {};
    g_binding.next_apply = {};
    g_binding.retry_at = {};
    g_binding.failures = 0;
    g_binding.applies = 0;
    g_binding.faults = 0;
    g_binding.weather_class = 0;
    g_binding.weather_actor = {};
    g_binding.weather_setter = {};
    g_binding.weather_getter = {};
    g_binding.can_set_weather = false;
    g_binding.can_get_weather = false;
    g_binding.weather_locked = false;
    g_binding.weather_target = kWeatherDefaultTarget;
    g_binding.weather_index = -1;
    g_binding.next_weather_read = {};
    g_binding.next_weather_apply = {};
    g_binding.weather_failures = 0;
    g_binding.next_weather_scan = {};
}

bool InWorld() {
    if (!HasSessionFunctions(g_state.session)) return true;
    AnomalyNteSessionSnapshotV1 snapshot{};
    snapshot.struct_size = sizeof(snapshot);
    if (g_state.session->snapshot(g_state.session->user, &snapshot).code != ANOMALY_STATUS_V1_OK)
        return true;
    return snapshot.state == ANOMALY_NTE_SESSION_V1_WORLD_READY;
}

// 世界句柄是 world 域的 {1, generation} 标识，不是 objects 句柄；用本地玩家控制器的
// Outer 链（Controller -> Level -> World）取当前世界指针，供天气对象筛选使用。
std::uintptr_t ResolveWorldPointer() {
    if (HasPlayerFunctions(g_state.player)) {
        AnomalyGenerationHandleV1 pawn{};
        AnomalyGenerationHandleV1 controller{};
        if (g_state.player->get_object_handles(g_state.player->user, &pawn, &controller).code ==
                ANOMALY_STATUS_V1_OK &&
            controller.id != 0) {
            const std::uintptr_t controller_object =
                time_of_day_ue::ResolveHandle(controller, true);
            if (controller_object != 0) {
                const std::uintptr_t level = time_of_day_ue::OuterOf(controller_object);
                const std::uintptr_t world = level != 0 ? time_of_day_ue::OuterOf(level) : 0;
                if (world != 0) return world;
            }
        }
    }
    return 0;
}


void TrackWorld() {
    if (!HasWorldFunctions(g_state.world)) return;
    AnomalyGenerationHandleV1 current{};
    if (g_state.world->current(g_state.world->user, &current).code != ANOMALY_STATUS_V1_OK ||
        current.id == 0) {
        return;
    }
    if (current.id == g_binding.world.id && current.generation == g_binding.world.generation)
        return;
    const bool had_world = g_binding.world.id != 0;
    ResetBinding();
    g_binding.world = current;
    g_binding.world_pointer = ResolveWorldPointer();
    if (had_world) Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day world changed");
}
// 函数身份来自游戏对象本身：写入/读取函数不一定挂在 Actor 类上，所以路径失配时按 FName
// 在注册表里找 UFunction，再用它的 Outer 当实例类。`CommitFunctions` 负责最后的一致性检查。
void CommitFunctions() {
    g_binding.instance_class = g_binding.can_write && g_binding.writer.owner != 0
                                   ? g_binding.writer.owner
                                   : g_binding.reader.owner;
    if (g_binding.instance_class != 0) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day owner class: " + time_of_day_ue::NameOf(g_binding.instance_class));
    }
    // 天气函数挂在 UltraDynamicWeatherBase（天气管理器）上，是独立于天空对象的另一个实例，
    // 所以这里只记录它自己的类，由实例扫描单独绑定。
    g_binding.can_set_weather = false;
    g_binding.can_get_weather = false;
    g_binding.weather_class = 0;
    if (g_function_search.weather_set_found) {
        g_binding.weather_setter = g_function_search.weather_set;
        g_binding.can_set_weather = true;
        g_binding.weather_class = g_binding.weather_setter.owner;
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day weather setter: " +
                time_of_day_ue::DescribeFunction(g_binding.weather_setter) + " owner=" +
                time_of_day_ue::NameOf(g_binding.weather_setter.owner));
    }
    // 优先读不经过锁定层的索引，否则界面会一直显示锁定值（通常是 1=晴天）。
    if (g_function_search.weather_get_unlocked_found) {
        g_binding.weather_getter = g_function_search.weather_get_unlocked;
        g_binding.can_get_weather = true;
        if (g_binding.weather_class == 0) {
            g_binding.weather_class = g_binding.weather_getter.owner;
        }
    } else if (g_function_search.weather_get_found) {
        g_binding.weather_getter = g_function_search.weather_get;
        g_binding.can_get_weather = true;
        if (g_binding.weather_class == 0) {
            g_binding.weather_class = g_binding.weather_getter.owner;
        }
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day weather getter: " +
                time_of_day_ue::DescribeFunction(g_binding.weather_getter) + " owner=" +
                time_of_day_ue::NameOf(g_binding.weather_getter.owner));
    }
}

// 快速通道：按对象路径取 UFunction。路径不存在时返回 false，由名字扫描接管。
bool ResolveFunctionsByPath() {
    time_of_day_ue::FunctionInfo writer;
    time_of_day_ue::FunctionInfo reader;
    std::string detail;

    bool can_write = false;
    if (time_of_day_ue::LoadFunction(kWritePath, writer, detail) &&
        time_of_day_ue::IsFloatWriter(writer)) {
        can_write = true;
    } else {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day path lookup (write): " + detail);
    }

    detail.clear();
    bool can_read = false;
    if (time_of_day_ue::LoadFunction(kReadPath, reader, detail) &&
        time_of_day_ue::IsFloatGetter(reader)) {
        can_read = true;
    } else {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day path lookup (read): " + detail);
    }

    if (!can_write && !can_read) return false;
    g_binding.writer = std::move(writer);
    g_binding.reader = std::move(reader);
    g_binding.can_write = can_write;
    g_binding.can_read = can_read;
    CommitFunctions();
    if (can_write) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day writer: " + time_of_day_ue::DescribeFunction(g_binding.writer));
    }
    if (can_read) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day reader: " + time_of_day_ue::DescribeFunction(g_binding.reader));
    }
    return g_binding.instance_class != 0;
}

void StartFunctionSearch() {
    g_function_search = FunctionSearch{};
    // 路径快速通道已解析的时间函数按「已找到」计入，避免按名扫描覆盖路径结果。
    if (g_binding.functions_ready) {
        g_function_search.write_found = g_binding.can_write;
        g_function_search.read_found = g_binding.can_read;
    }
    AnomalyGenerationHandleV1 handle{};
    if (!time_of_day_ue::FindPath(kFunctionClassPath, handle)) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day name scan unavailable: " + std::string(kFunctionClassPath) +
                " not found");
        return;
    }
    g_function_search.function_class = time_of_day_ue::ResolveHandle(handle, true);
    if (g_function_search.function_class == 0) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day name scan unavailable: the UFunction class did not resolve");
        return;
    }
    g_function_search.total = time_of_day_ue::ObjectCount();
    g_function_search.cursor = 0;
    g_function_search.active = g_function_search.total != 0;
    Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        "time-of-day object scan started over " + std::to_string(g_function_search.total) +
            " objects");
}

enum class SearchStep { running, found, exhausted };

// 只对「类 == Function」的对象解析名字，因此每帧的名字解析次数远小于扫描槽位。
SearchStep StepFunctionSearch() {
    if (!g_function_search.active) return SearchStep::exhausted;
    const std::uint32_t end = (std::min)(
        g_function_search.cursor + kFunctionScanBudget, g_function_search.total);
    std::uint32_t name_budget = kFunctionNameBudget;
    std::string detail;
    while (g_function_search.cursor < end) {
        const std::uint32_t index = g_function_search.cursor;
        AnomalyUe5ObjectSnapshotV1 snapshot{};
        if (!time_of_day_ue::SnapshotAt(index, snapshot) || snapshot.handle.id == 0) {
            ++g_function_search.cursor;
            continue;
        }
        const std::uintptr_t object = time_of_day_ue::ResolveHandle(snapshot.handle, false);
        if (object == 0) {
            ++g_function_search.cursor;
            continue;
        }
        if (time_of_day_ue::ClassOf(object) != g_function_search.function_class) {
            ++g_function_search.cursor;
            continue;
        }
        if (name_budget == 0) break;
        --name_budget;
        const std::string name = time_of_day_ue::NameOf(object);
        ++g_function_search.cursor;
        if (name.find("TimeOfDay") != std::string::npos &&
            g_function_search.candidates.size() < 32 &&
            std::find(g_function_search.candidates.begin(), g_function_search.candidates.end(),
                      name) == g_function_search.candidates.end()) {
            g_function_search.candidates.push_back(name);
        }
        if (!g_function_search.write_found && name == kWriteFunctionName) {
            time_of_day_ue::FunctionInfo info;
            if (!time_of_day_ue::AdoptFunction(snapshot.handle, object, info, detail)) continue;
            if (!time_of_day_ue::IsFloatWriter(info)) {
                Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "time-of-day writer candidate rejected: " +
                        time_of_day_ue::DescribeFunction(info));
                continue;
            }
            g_binding.writer = std::move(info);
            g_binding.can_write = true;
            g_function_search.write_found = true;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day writer by name: " +
                    time_of_day_ue::DescribeFunction(g_binding.writer) + " owner=" +
                    time_of_day_ue::NameOf(g_binding.writer.owner));
        } else if (!g_function_search.read_found && name == kReadFunctionName) {
            time_of_day_ue::FunctionInfo info;
            if (!time_of_day_ue::AdoptFunction(snapshot.handle, object, info, detail)) continue;
            if (!time_of_day_ue::IsFloatGetter(info)) {
                Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "time-of-day reader candidate rejected: " +
                        time_of_day_ue::DescribeFunction(info));
                continue;
            }
            g_binding.reader = std::move(info);
            g_binding.can_read = true;
            g_function_search.read_found = true;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day reader by name: " +
                    time_of_day_ue::DescribeFunction(g_binding.reader) + " owner=" +
                    time_of_day_ue::NameOf(g_binding.reader.owner));
        } else if (!g_function_search.weather_set_found && name == kWeatherSetName) {
            time_of_day_ue::FunctionInfo info;
            if (!time_of_day_ue::AdoptFunction(snapshot.handle, object, info, detail)) continue;
            if (!time_of_day_ue::IsIntegerWriter(info)) {
                Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "time-of-day weather setter candidate rejected: " +
                        time_of_day_ue::DescribeFunction(info));
                continue;
            }
            g_function_search.weather_set = std::move(info);
            g_function_search.weather_set_found = true;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day weather setter by name: " +
                    time_of_day_ue::DescribeFunction(g_function_search.weather_set) +
                    " owner=" + time_of_day_ue::NameOf(g_function_search.weather_set.owner));
        } else if (!g_function_search.weather_get_found && name == kWeatherGetName) {
            time_of_day_ue::FunctionInfo info;
            if (!time_of_day_ue::AdoptFunction(snapshot.handle, object, info, detail)) continue;
            if (!time_of_day_ue::IsIntegerGetter(info)) {
                Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "time-of-day weather getter candidate rejected: " +
                        time_of_day_ue::DescribeFunction(info));
                continue;
            }
            g_function_search.weather_get = std::move(info);
            g_function_search.weather_get_found = true;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day weather getter by name: " +
                    time_of_day_ue::DescribeFunction(g_function_search.weather_get) +
                    " owner=" + time_of_day_ue::NameOf(g_function_search.weather_get.owner));
        } else if (!g_function_search.weather_get_unlocked_found &&
                   name == kWeatherGetUnlockedName) {
            time_of_day_ue::FunctionInfo info;
            if (!time_of_day_ue::AdoptFunction(snapshot.handle, object, info, detail)) continue;
            if (!time_of_day_ue::IsIntegerGetter(info)) {
                Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                    "time-of-day unlocked weather getter candidate rejected: " +
                        time_of_day_ue::DescribeFunction(info));
                continue;
            }
            g_function_search.weather_get_unlocked = std::move(info);
            g_function_search.weather_get_unlocked_found = true;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day unlocked weather getter by name: " +
                    time_of_day_ue::DescribeFunction(g_function_search.weather_get_unlocked) +
                    " owner=" +
                    time_of_day_ue::NameOf(g_function_search.weather_get_unlocked.owner));
        }
        if (g_function_search.write_found && g_function_search.read_found &&
            g_function_search.weather_set_found && g_function_search.weather_get_found &&
            g_function_search.weather_get_unlocked_found) {
            break;
        }
    }
    if (g_function_search.write_found && g_function_search.read_found &&
        g_function_search.weather_set_found && g_function_search.weather_get_found &&
        g_function_search.weather_get_unlocked_found) {
        g_function_search.active = false;
        CommitFunctions();
        return SearchStep::found;
    }
    if (g_function_search.cursor >= g_function_search.total) {
        g_function_search.active = false;
        if (g_function_search.write_found || g_function_search.read_found) {
            CommitFunctions();
            return SearchStep::found;
        }
        std::string seen = "none";
        if (!g_function_search.candidates.empty()) {
            seen.clear();
            for (std::size_t index = 0; index < g_function_search.candidates.size(); ++index) {
                if (index != 0) seen += ", ";
                seen += g_function_search.candidates[index];
            }
        }
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day object scan found no matching function; TimeOfDay names seen: " +
                seen);
        return SearchStep::exhausted;
    }
    return SearchStep::running;
}

void StartScan() {
    g_binding.scan_cursor = 0;
    g_binding.scan_total = time_of_day_ue::ObjectCount();
    g_binding.scanning = g_binding.scan_total != 0;
}

// 在对象注册表里找一个活实例：类派生自天气类、不是 CDO、Outer 链属于当前世界。
bool ScanStep() {
    if (!g_binding.scanning) return false;
    if (g_binding.scan_total == 0) g_binding.scan_total = time_of_day_ue::ObjectCount();
    const std::uint32_t end =
        (std::min)(g_binding.scan_cursor + kScanBudget, g_binding.scan_total);
    for (; g_binding.scan_cursor < end; ++g_binding.scan_cursor) {
        const bool need_time = g_binding.actor.id == 0;
        const bool need_weather =
            g_binding.weather_actor.id == 0 && g_binding.weather_class != 0;
        if (!need_time && !need_weather) break;
        AnomalyUe5ObjectSnapshotV1 snapshot{};
        if (!time_of_day_ue::SnapshotAt(g_binding.scan_cursor, snapshot) ||
            snapshot.handle.id == 0) {
            continue;
        }
        const std::uintptr_t object = time_of_day_ue::ResolveHandle(snapshot.handle, false);
        if (object == 0) continue;
        const std::uintptr_t cls = time_of_day_ue::ClassOf(object);
        if (cls == 0) continue;
        const bool is_time =
            need_time && time_of_day_ue::DerivesFrom(cls, g_binding.instance_class);
        const bool is_weather =
            need_weather && time_of_day_ue::DerivesFrom(cls, g_binding.weather_class);
        if (!is_time && !is_weather) continue;
        const std::string name = time_of_day_ue::NameOf(object);
        if (name.rfind("Default__", 0) == 0) continue;
        if (g_binding.world_pointer != 0 &&
            !time_of_day_ue::OuterChainContains(object, g_binding.world_pointer, 8)) {
            continue;
        }
        const std::string class_name = time_of_day_ue::NameOf(cls);
        const std::string index = std::to_string(g_binding.scan_cursor);
        if (is_time) {
            g_binding.actor = snapshot.handle;
            g_binding.failures = 0;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day actor bound: " + name + " class=" + class_name +
                    " index=" + index);
        }
        if (is_weather) {
            g_binding.weather_actor = snapshot.handle;
            g_binding.weather_index = -1;
            g_binding.weather_failures = 0;
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                "time-of-day weather actor bound: " + name + " class=" + class_name +
                    " index=" + index);
        }
        if (g_binding.actor.id != 0 &&
            (g_binding.weather_class == 0 || g_binding.weather_actor.id != 0)) {
            g_binding.scanning = false;
            return true;
        }
    }
    if (g_binding.scan_cursor >= g_binding.scan_total) {
        g_binding.scanning = false;
        if (g_binding.actor.id != 0) {
            Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "time-of-day weather actor not found in " +
                    std::to_string(g_binding.scan_total) + " objects");
            return true;
        }
        g_binding.phase = Phase::failed;
        g_binding.failed_status = Status::locating;
        g_binding.retry_at = Clock::now() + kActorRetry;
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day actor not found in " + std::to_string(g_binding.scan_total) +
                " objects");
    }
    return false;
}

bool ReadNormalized() {
    if (!g_binding.can_read || g_binding.reader.parms_size == 0) return false;
    std::array<std::uint8_t, time_of_day_ue::kMaximumParmsSize> buffer{};
    if (!time_of_day_ue::Invoke(g_binding.actor, g_binding.reader.handle, buffer.data(),
                                g_binding.reader.parms_size)) {
        return false;
    }
    float value = 0.0F;
    std::memcpy(&value, buffer.data(), sizeof(value));
    if (!std::isfinite(value) || value < -0.001F || value > 1.001F) return false;
    g_binding.current = static_cast<double>((std::min)((std::max)(value, 0.0F), 0.999999F));
    g_binding.have_time = true;
    return true;
}

bool ApplyNormalized(const float normalized, const Clock::time_point now) {
    if (!g_binding.can_write || g_binding.writer.parms_size == 0 || g_binding.actor.id == 0)
        return false;
    std::array<std::uint8_t, time_of_day_ue::kMaximumParmsSize> buffer{};
    const float value = (std::min)((std::max)(normalized, 0.0F), 0.999999F);
    std::memcpy(buffer.data(), &value, sizeof(value));
    if (!time_of_day_ue::Invoke(g_binding.actor, g_binding.writer.handle, buffer.data(),
                                g_binding.writer.parms_size)) {
        ++g_binding.faults;
        ++g_binding.failures;
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day setter call failed (fault " + std::to_string(g_binding.faults) + ")");
        if (g_binding.failures >= kFailureLimit) {
            g_binding.phase = Phase::failed;
            g_binding.failed_status = Status::invoke_failed;
            g_binding.retry_at = now + kActorRetry;
            g_binding.actor = {};
            g_binding.scanning = false;
        }
        return false;
    }
    g_binding.failures = 0;
    if (g_binding.writer.return_offset >= 0 &&
        static_cast<std::uint32_t>(g_binding.writer.return_offset) <
            g_binding.writer.parms_size) {
        const auto offset = static_cast<std::size_t>(g_binding.writer.return_offset);
        if (buffer[offset] == 0 && now >= g_setter_log_at) {
            g_setter_log_at = now + std::chrono::seconds(2);
            Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "time-of-day setter returned false; the game refused the request");
        }
    }
    ++g_binding.applies;
    g_binding.current = static_cast<double>(value);
    g_binding.have_time = true;
    return true;
}

bool ApplyWeather(const int index, const Clock::time_point now) {
    if (!g_binding.can_set_weather || g_binding.weather_actor.id == 0) return false;
    const time_of_day_ue::FunctionInfo& function = g_binding.weather_setter;
    const time_of_day_ue::ParameterInfo* parameter = nullptr;
    for (const time_of_day_ue::ParameterInfo& candidate : function.parameters) {
        if (candidate.name == "ReturnValue") continue;
        if (parameter != nullptr) return false;
        parameter = &candidate;
    }
    if (parameter == nullptr || parameter->offset < 0 ||
        static_cast<std::uint32_t>(parameter->offset) + parameter->size > function.parms_size) {
        return false;
    }
    std::array<std::uint8_t, time_of_day_ue::kMaximumParmsSize> buffer{};
    const auto offset = static_cast<std::size_t>(parameter->offset);
    if (parameter->size == 1) {
        buffer[offset] = static_cast<std::uint8_t>(index);
    } else if (parameter->size == 4) {
        std::memcpy(buffer.data() + offset, &index, sizeof(index));
    } else {
        return false;
    }
    if (!time_of_day_ue::Invoke(g_binding.weather_actor, function.handle, buffer.data(),
                                function.parms_size)) {
        ++g_binding.faults;
        ++g_binding.weather_failures;
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "time-of-day weather call failed (fault " + std::to_string(g_binding.faults) + ")");
        if (g_binding.weather_failures >= kFailureLimit) {
            g_binding.weather_failures = 0;
            g_binding.weather_actor = {};
            g_binding.weather_index = -1;
            g_binding.scanning = false;
            g_binding.next_weather_scan = now + kActorRetry;
        }
        return false;
    }
    g_binding.weather_failures = 0;
    g_binding.weather_index = index;
    Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
        "time-of-day weather request sent: index=" + std::to_string(index));
    return true;
}

bool ReadWeather() {
    if (!g_binding.can_get_weather || g_binding.weather_actor.id == 0) return false;
    const time_of_day_ue::FunctionInfo& function = g_binding.weather_getter;
    if (function.parameters.size() != 1) return false;
    const time_of_day_ue::ParameterInfo& parameter = function.parameters[0];
    if (parameter.offset < 0 ||
        static_cast<std::uint32_t>(parameter.offset) + parameter.size > function.parms_size) {
        return false;
    }
    std::array<std::uint8_t, time_of_day_ue::kMaximumParmsSize> buffer{};
    if (!time_of_day_ue::Invoke(g_binding.weather_actor, function.handle, buffer.data(),
                                function.parms_size)) {
        return false;
    }
    int value = 0;
    const auto offset = static_cast<std::size_t>(parameter.offset);
    if (parameter.size == 1) {
        value = buffer[offset];
    } else if (parameter.size == 4) {
        std::memcpy(&value, buffer.data() + offset, sizeof(value));
    } else {
        return false;
    }
    if (value != g_binding.weather_index) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO,
            "time-of-day weather index changed to " + std::to_string(value));
    }
    g_binding.weather_index = value;
    return true;
}

void TickBound(const Clock::time_point now) {
    if (g_binding.actor.id == 0) {
        g_binding.phase = Phase::failed;
        g_binding.failed_status = Status::locating;
        g_binding.retry_at = now + kActorRetry;
        return;
    }

    // 天气 Actor 可能比天空 Actor 晚流式加载；未绑定时低频重试扫描。
    if (g_binding.weather_actor.id == 0 && g_binding.weather_class != 0 &&
        now >= g_binding.next_weather_scan) {
        g_binding.next_weather_scan = now + kActorRetry;
        StartScan();
    }

    if (g_binding.can_read && now >= g_binding.next_read) {
        g_binding.next_read = now + kReadPeriod;
        static_cast<void>(ReadNormalized());
    }
    if (g_binding.can_get_weather && now >= g_binding.next_weather_read) {
        g_binding.next_weather_read = now + std::chrono::milliseconds(500);
        static_cast<void>(ReadWeather());
    }

    if (g_state.lock_toggle.exchange(0) != 0) {
        g_binding.locked = !g_binding.locked;
        if (g_binding.locked) {
            g_binding.lock_value = g_binding.have_time
                                        ? g_binding.current
                                        : time_of_day::NormalizedFromClock(
                                              g_state.draft_hour.load(std::memory_order_relaxed),
                                              g_state.draft_minute.load(std::memory_order_relaxed));
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day lock engaged");
        } else {
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day lock released");
        }
    }

    const int requested_weather = g_state.weather_request.exchange(-1);
    if (requested_weather >= 0 && ApplyWeather(requested_weather, now) && g_binding.weather_locked) {
        g_binding.weather_target = requested_weather;
    }
    if (g_state.weather_lock_toggle.exchange(0) != 0) {
        g_binding.weather_locked = !g_binding.weather_locked;
        if (g_binding.weather_locked) {
            g_binding.weather_target = g_binding.weather_index >= 0
                                            ? g_binding.weather_index
                                            : kWeatherDefaultTarget;
            static_cast<void>(ApplyWeather(g_binding.weather_target, now));
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day weather lock engaged");
        } else {
            Log(ANOMALY_CORE_LOG_LEVEL_V1_INFO, "time-of-day weather lock released");
        }
    }
    if (g_binding.weather_locked && g_binding.can_set_weather &&
        g_binding.weather_actor.id != 0 && now >= g_binding.next_weather_apply) {
        g_binding.next_weather_apply = now + std::chrono::milliseconds(500);
        if (!g_binding.can_get_weather || g_binding.weather_index != g_binding.weather_target) {
            static_cast<void>(ApplyWeather(g_binding.weather_target, now));
        }
    }

    if (g_state.jump_request.exchange(0) != 0) {
        const float target = time_of_day::NormalizedFromClock(
            g_state.jump_hour.load(std::memory_order_relaxed),
            g_state.jump_minute.load(std::memory_order_relaxed));
        if (ApplyNormalized(target, now)) {
            if (g_binding.locked) g_binding.lock_value = static_cast<double>(target);
            g_binding.have_time = true;
        }
    }

    if (g_binding.locked && g_binding.can_write && now >= g_binding.next_apply &&
        (!g_binding.can_read ||
         time_of_day::CircularDistance(g_binding.current, g_binding.lock_value) > kLockDrift)) {
        g_binding.next_apply = now + kApplyPeriod;
        static_cast<void>(ApplyNormalized(static_cast<float>(g_binding.lock_value), now));
    }
}

void UpdateImpl() {
    if (g_state.core == nullptr || g_state.objects == nullptr || g_state.names == nullptr ||
        g_state.process_events == nullptr) {
        return;
    }
    const auto now = Clock::now();
    if (!InWorld()) {
        if (g_binding.phase != Phase::idle) ResetBinding();
        Publish(Status::not_in_world);
        return;
    }
    if (time_of_day_ue::EnsureRegistry() == 0) {
        if (now >= g_registry_log_at) {
            g_registry_log_at = now + std::chrono::seconds(10);
            Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "time-of-day object registry unavailable; Objects symbol address=" +
                    std::to_string(time_of_day_profile::Address("Objects")));
        }
        Publish(Status::locating);
        return;
    }
    TrackWorld();

    if (g_binding.phase == Phase::failed) {
        if (now < g_binding.retry_at) {
            Publish(g_binding.failed_status != Status::idle
                        ? g_binding.failed_status
                        : (g_binding.can_read ? Status::read_only : Status::scanning));
            return;
        }
        g_binding.phase = Phase::locating;
        g_binding.failed_status = Status::idle;
        g_binding.scanning = false;
        g_binding.path_tried = false;
        g_function_search = FunctionSearch{};
    }

    if (g_binding.phase == Phase::idle || g_binding.phase == Phase::locating) {
        if (!g_binding.functions_ready) {
            if (!g_binding.path_tried) {
                g_binding.path_tried = true;
                g_binding.functions_ready = ResolveFunctionsByPath();
            }
            if (!g_binding.functions_ready) {
                if (!g_function_search.active) StartFunctionSearch();
                if (!g_function_search.active) {
                    g_binding.phase = Phase::failed;
                    g_binding.failed_status = Status::contract_missing;
                    g_binding.retry_at = now + kFunctionRetry;
                    Publish(Status::contract_missing);
                    return;
                }
                const SearchStep step = StepFunctionSearch();
                if (step == SearchStep::running) {
                    g_binding.scan_cursor = g_function_search.cursor;
                    g_binding.scan_total = g_function_search.total;
                    Publish(Status::scanning);
                    return;
                }
                if (step == SearchStep::exhausted) {
                    g_binding.scan_cursor = 0;
                    g_binding.scan_total = 0;
                    g_binding.phase = Phase::failed;
                    g_binding.failed_status = Status::contract_missing;
                    g_binding.retry_at = now + kFunctionRetry;
                    Publish(Status::contract_missing);
                    return;
                }
                g_binding.functions_ready = true;
                g_binding.weather_search_done = true;
            }
        }
        if (!g_binding.functions_ready || g_binding.instance_class == 0) {
            g_binding.phase = Phase::failed;
            g_binding.failed_status = Status::contract_missing;
            g_binding.retry_at = now + kFunctionRetry;
            Publish(Status::contract_missing);
            return;
        }
        // 路径快速通道只解析时间函数；天气函数仍按名扫描，扫描结果不阻塞时间功能。
        if (!g_binding.weather_search_started && !g_binding.weather_search_done &&
            !(g_binding.can_set_weather && g_binding.can_get_weather)) {
            g_binding.weather_search_started = true;
            StartFunctionSearch();
            if (!g_function_search.active) g_binding.weather_search_done = true;
        }
        if (g_binding.weather_search_started && !g_binding.weather_search_done) {
            if (!g_function_search.active) {
                g_binding.weather_search_done = true;
            } else {
                const SearchStep step = StepFunctionSearch();
                if (step == SearchStep::running) {
                    g_binding.scan_cursor = g_function_search.cursor;
                    g_binding.scan_total = g_function_search.total;
                    Publish(Status::scanning);
                    return;
                }
                g_binding.scan_cursor = 0;
                g_binding.scan_total = 0;
                g_binding.weather_search_done = true;
            }
        }
        if (g_binding.world_pointer == 0) g_binding.world_pointer = ResolveWorldPointer();
        if (!g_binding.scanning) StartScan();
        if (!ScanStep()) {
            if (g_binding.phase == Phase::failed) {
                Publish(g_binding.failed_status);
                return;
            }
            Publish(g_binding.scan_total != 0 ? Status::scanning : Status::locating);
            return;
        }
        g_binding.phase = Phase::bound;
        if (g_binding.weather_class != 0 && g_binding.weather_actor.id == 0) {
            g_binding.next_weather_scan = now + kActorRetry;
        }
    }

    if (g_binding.phase == Phase::bound) {
        TickBound(now);
        if (g_binding.phase == Phase::bound && g_binding.scanning) {
            static_cast<void>(ScanStep());
        }
    }
    if (g_binding.phase == Phase::failed) {
        Publish(g_binding.failed_status != Status::idle ? g_binding.failed_status
                                                        : Status::invoke_failed);
        return;
    }
    const Status status = !g_binding.can_write
                              ? Status::read_only
                              : (g_binding.failures != 0 ? Status::invoke_failed : Status::ready);
    Publish(status);
}

void ANOMALY_CALL Update(void*, double) {
    try {
        UpdateImpl();
    } catch (...) {
    }
}

std::string StatusText(const View& view) {
    switch (static_cast<Status>(view.status)) {
    case Status::not_in_world:
        return g_state.localizer.Text("status.not_in_world", "Waiting for the world");
    case Status::locating:
        return g_state.localizer.Text("status.locating", "Locating the weather object...");
    case Status::contract_missing:
        return g_state.localizer.Text(
            "status.contract_missing",
            "The time function contract does not match (see the log)");
    case Status::scanning: {
        const std::string scanned = std::to_string(view.scanned);
        const std::string total = std::to_string(view.total);
        const std::array<std::string_view, 2> arguments{scanned, total};
        return g_state.localizer.Format("status.scanning", "Scanning objects: {0}/{1}",
                                        arguments);
    }
    case Status::ready:
        return g_state.localizer.Text("status.ready", "Ready");
    case Status::read_only:
        return g_state.localizer.Text("status.read_only",
                                      "Read-only: the time setter is unavailable");
    case Status::invoke_failed:
        return g_state.localizer.Text("status.invoke_failed",
                                      "The game refused the last time call");
    default:
        return g_state.localizer.Text("status.idle", "Idle");
    }
}

void DrawMain(const AnomalyUiServiceV1* ui) {
    View view{};
    {
        std::scoped_lock lock(g_state.view_mutex);
        view = g_state.view;
    }

    const bool has_button = HasUiButton(ui);
    const bool has_same_line = HasUiSameLine(ui);
    const bool has_separator = HasUiSeparator(ui);
    const bool has_input = HasUiInputUint32(ui);

    char clock[16]{};
    if (view.have_time != 0) {
        time_of_day::FormatClock(view.hour, view.minute, clock, sizeof(clock));
    } else {
        std::snprintf(clock, sizeof(clock), "--:--");
    }
    const std::string current_line =
        g_state.localizer.Text("label.current_time", "Current time") + std::string("  ") + clock;
    Text(ui, current_line);

    std::uint32_t hour = g_state.draft_hour.load(std::memory_order_relaxed) % 24u;
    std::uint32_t minute = g_state.draft_minute.load(std::memory_order_relaxed) % 60u;
    bool dirty = false;
    if (has_input) {
        // 时间只有两位数字，用宿主的 next-item 宽度把输入框压窄，避免占满整行。
        const bool can_size_next = HasUiNextItemWidth(ui);
        const std::string hour_label = g_state.localizer.Text("label.hour", "Hour");
        if (can_size_next) ui->set_next_item_width(ui->user, 110.0F);
        if (ui->input_uint32(ui->user, StringView(hour_label), &hour, 1, 5) != 0) dirty = true;
        if (hour > 23) {
            hour = 23;
            dirty = true;
        }
        if (has_same_line) ui->same_line(ui->user, 0.0F, 12.0F);
        const std::string minute_label = g_state.localizer.Text("label.minute", "Minute");
        if (can_size_next) ui->set_next_item_width(ui->user, 110.0F);
        if (ui->input_uint32(ui->user, StringView(minute_label), &minute, 1, 5) != 0) dirty = true;
        if (minute > 59) {
            minute = 59;
            dirty = true;
        }
    }

    if (has_button) {
        const std::string apply_label = g_state.localizer.Text("action.apply", "Apply");
        if (ui->button_enabled(ui->user, StringView(apply_label), 120.0F, 0.0F,
                               view.can_write != 0 ? 1 : 0) != 0) {
            g_state.jump_hour.store(hour, std::memory_order_relaxed);
            g_state.jump_minute.store(minute, std::memory_order_relaxed);
            g_state.jump_request.store(1, std::memory_order_release);
        }
        if (has_same_line) ui->same_line(ui->user, 0.0F, 8.0F);
        const std::string sync_label = g_state.localizer.Text("action.sync", "Sync now");
        if (ui->button_enabled(ui->user, StringView(sync_label), 120.0F, 0.0F,
                               view.have_time != 0 ? 1 : 0) != 0) {
            hour = view.hour;
            minute = view.minute;
            dirty = true;
        }
    }

    if (has_button) {
        const std::string dawn = g_state.localizer.Text("preset.dawn", "Dawn 06:00");
        const std::string noon = g_state.localizer.Text("preset.noon", "Noon 12:00");
        const std::string dusk = g_state.localizer.Text("preset.dusk", "Dusk 18:00");
        const std::string midnight = g_state.localizer.Text("preset.midnight", "Midnight 00:00");
        struct Preset final {
            const std::string* label;
            std::uint32_t hour;
            std::uint32_t minute;
        };
        const std::array<Preset, 4> presets{{{&dawn, 6, 0}, {&noon, 12, 0}, {&dusk, 18, 0},
                                             {&midnight, 0, 0}}};
        for (std::size_t index = 0; index < presets.size(); ++index) {
            if (index != 0 && has_same_line) ui->same_line(ui->user, 0.0F, 6.0F);
            if (ui->button_enabled(ui->user, StringView(*presets[index].label), 0.0F, 0.0F,
                                   view.can_write != 0 ? 1 : 0) == 0) {
                continue;
            }
            hour = presets[index].hour;
            minute = presets[index].minute;
            dirty = true;
            g_state.jump_hour.store(hour, std::memory_order_relaxed);
            g_state.jump_minute.store(minute, std::memory_order_relaxed);
            g_state.jump_request.store(1, std::memory_order_release);
        }
    }

    if (has_button) {
        const std::string lock_label = view.locked != 0
            ? g_state.localizer.Text("action.unlock", "Unlock time")
            : g_state.localizer.Text("action.lock", "Lock time");
        if (ui->button_enabled(ui->user, StringView(lock_label), 140.0F, 0.0F,
                               view.can_write != 0 ? 1 : 0) != 0) {
            g_state.lock_toggle.store(1, std::memory_order_release);
        }
    }

    if (has_separator) ui->separator(ui->user);
    {
        char index_text[16]{};
        if (view.weather_index >= 0) {
            std::snprintf(index_text, sizeof(index_text), "%d", view.weather_index);
        } else {
            std::snprintf(index_text, sizeof(index_text), "--");
        }
        const std::array<std::string_view, 1> arguments{index_text};
        Text(ui, g_state.localizer.Format("label.weather_current", "Weather index: {0}",
                                          arguments));
    }
    if (has_button) {
        const std::array<std::string, kWeatherCount> labels{
            g_state.localizer.Text("weather.default", "Default"),
            g_state.localizer.Text("weather.sunny", "Sunny"),
            g_state.localizer.Text("weather.rain", "Rain"),
            g_state.localizer.Text("weather.snow", "Snow")};
        for (int index = 0; index < kWeatherCount; ++index) {
            if (index != 0 && has_same_line) ui->same_line(ui->user, 0.0F, 6.0F);
            if (ui->button_enabled(ui->user, StringView(labels[index]), 0.0F, 0.0F,
                                   view.can_set_weather != 0 ? 1 : 0) == 0) {
                continue;
            }
            g_state.weather_request.store(index, std::memory_order_release);
        }
    }
    if (has_button) {
        const std::string weather_lock_label =
            view.weather_locked != 0
                ? g_state.localizer.Text("action.unlock_weather", "Unlock weather")
                : g_state.localizer.Text("action.lock_weather", "Lock weather");
        if (ui->button_enabled(ui->user, StringView(weather_lock_label), 160.0F, 0.0F,
                               view.can_set_weather != 0 ? 1 : 0) != 0) {
            g_state.weather_lock_toggle.store(1, std::memory_order_release);
        }
    }

    if (dirty) {
        g_state.draft_hour.store(hour % 24u, std::memory_order_relaxed);
        g_state.draft_minute.store(minute % 60u, std::memory_order_relaxed);
        g_state.settings_dirty.store(1, std::memory_order_release);
    }
    if (g_state.settings_dirty.load(std::memory_order_acquire) != 0) QueueSettingsSave();

    if (has_separator) ui->separator(ui->user);
    Text(ui, StatusText(view));

    if (view.write_parms != 0 || view.read_parms != 0) {
        const std::string write_parms = std::to_string(view.write_parms);
        const std::string read_parms = std::to_string(view.read_parms);
        const std::array<std::string_view, 2> arguments{write_parms, read_parms};
        Text(ui, g_state.localizer.Format(
                     "label.contract", "Setter ParmsSize {0}, getter ParmsSize {1}",
                     arguments));
    }
    {
        const std::string applies = std::to_string(view.applies);
        const std::string faults = std::to_string(view.faults);
        const std::array<std::string_view, 2> arguments{applies, faults};
        Text(ui, g_state.localizer.Format("label.counters", "Applied {0}, faults {1}",
                                          arguments));
    }
}

void DrawImpl(const AnomalyUiServiceV1* supplied) {
    const AnomalyUiServiceV1* ui = supplied != nullptr ? supplied : g_state.ui;
    if (!HasUiWindow(ui)) return;
    if (HasUiWindowConstraints(ui)) {
        ui->set_next_window_size_constraints(ui->user, 420.0F, 260.0F, 100000.0F, 100000.0F);
    }
    if (HasUiNextWindowSize(ui)) {
        ui->set_next_window_size(ui->user, 560.0F, 380.0F, 4u);
    }
    int open = 1;
    const std::string title = g_state.localizer.Text("window.title", "Time of Day");
    anomaly::sdk::UiWindow window(ui, title, &open, 0u);
    if (window) DrawMain(ui);
}

void ANOMALY_CALL Draw(void*, const AnomalyUiServiceV1* supplied) {
    try {
        DrawImpl(supplied);
    } catch (...) {
    }
}

void ResetState() {
    g_state.host = nullptr;
    g_state.core = nullptr;
    g_state.names = nullptr;
    g_state.objects = nullptr;
    g_state.process_events = nullptr;
    g_state.world = nullptr;
    g_state.session = nullptr;
    g_state.player = nullptr;
    g_state.config = nullptr;
    g_state.json = nullptr;
    g_state.ui = nullptr;
    g_state.localizer = anomaly::sdk::Localizer();
    g_state.settings_schema = {};
    g_state.save_queue.Reset();
    g_state.draft_hour.store(12, std::memory_order_relaxed);
    g_state.draft_minute.store(0, std::memory_order_relaxed);
    g_state.settings_dirty.store(0, std::memory_order_relaxed);
    g_state.jump_request.store(0, std::memory_order_relaxed);
    g_state.lock_toggle.store(0, std::memory_order_relaxed);
    g_state.weather_request.store(-1, std::memory_order_relaxed);
    g_state.weather_lock_toggle.store(0, std::memory_order_relaxed);
    g_function_search = FunctionSearch{};
    g_registry_log_at = {};
    g_setter_log_at = {};
    std::scoped_lock lock(g_state.view_mutex);
    g_state.view = View{};
}

AnomalyStatusV1 LoadImpl(const AnomalyHostApiV1* host, void** context) {
    if (host == nullptr || context == nullptr) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *context = nullptr;
    if (!time_of_day_profile::LoadCompatibility(host)) {
        return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    }
    ResetState();
    time_of_day_ue::Reset();

    const Host view(host);
    const auto ui = view.Query<AnomalyUiServiceV1>(ANOMALY_UI_SERVICE_V1_ID,
                                                   ANOMALY_UI_SERVICE_V1_VERSION);
    const auto core = view.Query<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID,
                                                       ANOMALY_CORE_SERVICE_V1_VERSION);
    const auto names = view.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID,
                                                            ANOMALY_UE5_NAMES_SERVICE_V1_VERSION);
    const auto objects = view.Query<AnomalyUe5ObjectsServiceV1>(
        ANOMALY_UE5_OBJECTS_SERVICE_V1_ID, ANOMALY_UE5_OBJECTS_SERVICE_V1_VERSION);
    const auto process_events = view.Query<AnomalyUe5ProcessEventServiceV1>(
        ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_VERSION);
    const auto config = view.Query<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID,
                                                           ANOMALY_CONFIG_SERVICE_V1_VERSION);
    const auto json = view.Query<AnomalyJsonServiceV1>(ANOMALY_JSON_SERVICE_V1_ID,
                                                       ANOMALY_JSON_SERVICE_V1_VERSION);
    if (!ui || !core || !names || !objects || !process_events || !config || !json ||
        !HasConfigFunctions(config.get()) || !HasUiWindow(ui.get()) ||
        !HasCoreFunctions(core.get()) || !HasNamesFunctions(names.get()) ||
        !HasObjectsFunctions(objects.get()) || !HasProcessEventFunctions(process_events.get()) ||
        !HasJsonFunctions(json.get())) {
        return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    }

    g_state.host = host;
    g_state.core = core.get();
    g_state.names = names.get();
    g_state.objects = objects.get();
    g_state.process_events = process_events.get();
    g_state.config = config.get();
    g_state.json = json.get();
    g_state.ui = ui.get();
    g_state.localizer = anomaly::sdk::Localizer(host);

    const auto world = view.Query<AnomalyUe5WorldServiceV1>(ANOMALY_UE5_WORLD_SERVICE_V1_ID,
                                                            ANOMALY_UE5_WORLD_SERVICE_V1_VERSION);
    g_state.world = world && HasWorldFunctions(world.get()) ? world.get() : nullptr;
    const auto session = view.Query<AnomalyNteSessionServiceV1>(
        ANOMALY_NTE_SESSION_SERVICE_V1_ID, ANOMALY_NTE_SESSION_SERVICE_V1_VERSION);
    g_state.session = session && HasSessionFunctions(session.get()) ? session.get() : nullptr;
    const auto player = view.Query<AnomalyNtePlayerServiceV1>(
        ANOMALY_NTE_PLAYER_SERVICE_V1_ID, ANOMALY_NTE_PLAYER_SERVICE_V1_VERSION);
    g_state.player = player && HasPlayerFunctions(player.get()) ? player.get() : nullptr;

    time_of_day_ue::g_core = g_state.core;
    time_of_day_ue::g_names = g_state.names;
    time_of_day_ue::g_objects = g_state.objects;
    time_of_day_ue::g_process_events = g_state.process_events;

    const AnomalyStatusV1 registered = g_state.config->register_schema(
        g_state.config->user, StringView(kSchemaId), kSchemaVersion,
        AnomalyByteSpanV1{reinterpret_cast<const std::uint8_t*>(kSettingsSchema.data()),
                          kSettingsSchema.size()},
        &g_state.settings_schema);
    if (registered.code != ANOMALY_STATUS_V1_OK || g_state.settings_schema.id == 0) {
        const AnomalyStatusV1 result =
            registered.code == ANOMALY_STATUS_V1_OK
                ? AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED, 0, {}}
                : registered;
        ResetState();
        time_of_day_ue::Reset();
        return result;
    }

    g_state.save_queue.Bind(host, g_state.config, kSchemaId, kSchemaVersion);
    try {
        if (LoadSettings() == SettingsResult::failed) {
            Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
                "time-of-day settings could not be read; defaults are in effect");
        }
    } catch (...) {
        Log(ANOMALY_CORE_LOG_LEVEL_V1_WARNING, "time-of-day settings read threw");
    }

    *context = &g_state;
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** context) {
    try {
        return LoadImpl(host, context);
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    }
}

AnomalyStatusV1 StartImpl() {
    ResetBinding();
    g_binding.world = {};
    g_binding.world_pointer = 0;
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Start(void*) {
    try {
        return StartImpl();
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    }
}

AnomalyStatusV1 StopImpl() {
    if (g_state.settings_dirty.load(std::memory_order_acquire) != 0) {
        QueueSettingsSave();
    }
    try {
        g_state.save_queue.Flush();
    } catch (...) {
    }
    ResetBinding();
    g_binding.world = {};
    g_binding.world_pointer = 0;
    g_state.jump_request.store(0, std::memory_order_release);
    g_state.lock_toggle.store(0, std::memory_order_release);
    g_state.weather_request.store(-1, std::memory_order_release);
    g_state.weather_lock_toggle.store(0, std::memory_order_release);
    g_registry_log_at = {};
    g_setter_log_at = {};
    {
        std::scoped_lock lock(g_state.view_mutex);
        g_state.view = View{};
    }
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void*, std::uint32_t) {
    try {
        return StopImpl();
    } catch (...) {
        return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    }
}

void UnloadImpl() {
    try {
        if (g_state.settings_schema.id != 0 && HasConfigFunctions(g_state.config)) {
            g_state.config->unregister_schema(g_state.config->user, g_state.settings_schema);
        }
    } catch (...) {
    }
    g_state.save_queue.Reset();
    ResetBinding();
    time_of_day_ue::Reset();
    ResetState();
}

void ANOMALY_CALL Unload(void*) {
    try {
        UnloadImpl();
    } catch (...) {
    }
}

}  // 命名空间

// 导出入口：id / name / author / version 必须与 manifest.json 一致。
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor)) {
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    }
    *descriptor = {sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
                   StringView("tpwalk1145.time-of-day"), StringView("Time of Day"),
                   StringView("Tpwalk1145"), StringView("1.0.0"), Load, Start, Stop, Unload,
                   Update, Draw};
    return anomaly::sdk::Ok();
}
