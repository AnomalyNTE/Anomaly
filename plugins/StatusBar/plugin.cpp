// Dual-style Status Bar. Adapted from b1ank's Status Bar 0.3.2 (AGPL-3.0-only).
// Both renderers share a sampler, frame history and display settings.
//
// Threads: a sampler thread reads the system counters once a second, because a PDH
// collection can take long enough to show up as a hitch on the game or render thread.
// on_draw (Render) times frames and draws the bar. Readings are guarded by
// Context::mutex; frame timing is owned by on_draw alone.
#include "anomaly/sdk/cpp.hpp"
#include "anomaly/sdk/localization.hpp"

#include "bar.hpp"
#include <nlohmann/json.hpp>

#include <Windows.h>
#include <pdh.h>
#include <pdhmsg.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#define STATUS_HAS_FIELD(table, Type, field)                                   \
    ((table) != nullptr &&                                                     \
     (table)->struct_size >= offsetof(Type, field) + sizeof((table)->field) && \
     (table)->field != nullptr)

namespace {

using anomaly::sdk::StringView;
using anomaly::sdk::Succeeded;

constexpr std::size_t kItemCount = 11;
constexpr auto kSampleInterval = std::chrono::seconds(1);
constexpr auto kPublishInterval = std::chrono::milliseconds(500);
constexpr std::string_view kSettingsPath = "settings.txt";

enum class Position : int {
    TopLeft = 0, TopCenter = 1, TopRight = 2, BottomLeft = 3, BottomCenter = 4, BottomRight = 5
};
constexpr int kPositionCount = 6;

// What the bar can show; each one is a checkbox in the window.
enum Toggle : std::size_t {
    kFps, kLow, kClock, kMemory, kCpu, kFrequency, kCpuPower,
    kGpu, kGpuClock, kGpuTemperature, kGpuPower, kLogo, kToggleCount
};
// Keys in settings.txt, in Toggle order.
constexpr std::array<std::string_view, kToggleCount> kToggleKeys{
    "fps", "low", "clock", "memory", "cpu", "frequency", "cpu_power",
    "gpu", "gpu_clock", "gpu_temperature", "gpu_power", "logo"};

// Spacing between items, as a percentage of the default gap.
constexpr int kMinSpacing = 30;
constexpr int kMaxSpacing = 200;

constexpr auto kCompact = [] {
    std::array<bool, kToggleCount> visible{};
    for (const auto item : {kFps, kLow, kClock, kCpu, kGpu, kLogo}) visible[item] = true;
    return visible;
}();

enum class Style { Glass, Classic };

struct Settings final {
    Style style{Style::Classic};
    Position position{Position::TopRight};
    std::array<bool, kToggleCount> shown = kCompact;
    int classic_dpi{85};
    int glass_dpi{100};
    int spacing{100};
    int size{15};
    int opacity{58};
    int margin{12};
    int inset{9};

    bool operator==(const Settings&) const = default;
};

constexpr std::array kDpiPresets{70, 85, 100, 125, 150};

// Preserve previous scale and layout values when saving preset or visibility changes.
struct NumericSetting {
    const char* key;
    int Settings::*member;
    int min, max;
};
constexpr NumericSetting numbers[]{
    {"classic_dpi", &Settings::classic_dpi, 50, 200},
    {"glass_dpi", &Settings::glass_dpi, 50, 200},
    {"spacing", &Settings::spacing, kMinSpacing, kMaxSpacing},
    {"size", &Settings::size, 10, 26},
    {"opacity", &Settings::opacity, 0, 100},
    {"margin", &Settings::margin, 0, 150},
    {"inset", &Settings::inset, 0, 200}
};

// System readings; a negative value means the counter is unavailable.
struct Readings final {
    float cpu_percent{-1.0F};
    float cpu_ghz{-1.0F};
    float memory_percent{-1.0F};
    float gpu_percent{-1.0F};
    float cpu_watts{-1.0F};
    float gpu_mhz{-1.0F};
    float gpu_celsius{-1.0F};
    float gpu_watts{-1.0F};
};

// NVIDIA's management library ships with the driver. It is loaded at run time so the
// plugin still starts on a machine without an NVIDIA GPU; those readings stay "--".
class NvidiaSensors final {
public:
    NvidiaSensors() noexcept {
        library_ = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (library_ == nullptr) return;
        init_ = Function<Init>("nvmlInit_v2");
        shutdown_ = Function<Shutdown>("nvmlShutdown");
        handle_by_index_ = Function<HandleByIndex>("nvmlDeviceGetHandleByIndex_v2");
        clock_ = Function<Clock>("nvmlDeviceGetClockInfo");
        temperature_ = Function<Temperature>("nvmlDeviceGetTemperature");
        power_ = Function<Power>("nvmlDeviceGetPowerUsage");
        if (init_ == nullptr || shutdown_ == nullptr || handle_by_index_ == nullptr ||
            init_() != kSuccess) {
            FreeLibrary(library_);
            library_ = nullptr;
            return;
        }
        initialized_ = true;
        // The first NVIDIA GPU, which is the render GPU on a single-card machine.
        if (handle_by_index_(0, &device_) != kSuccess) device_ = nullptr;
    }

    ~NvidiaSensors() {
        if (initialized_) shutdown_();
        if (library_ != nullptr) FreeLibrary(library_);
    }

    NvidiaSensors(const NvidiaSensors&) = delete;
    NvidiaSensors& operator=(const NvidiaSensors&) = delete;

    void Read(Readings& readings) const noexcept {
        if (device_ == nullptr) return;
        unsigned int value{};
        if (clock_ != nullptr && clock_(device_, kGraphicsClock, &value) == kSuccess) {
            readings.gpu_mhz = static_cast<float>(value);
        }
        if (temperature_ != nullptr && temperature_(device_, kGpuSensor, &value) == kSuccess) {
            readings.gpu_celsius = static_cast<float>(value);
        }
        if (power_ != nullptr && power_(device_, &value) == kSuccess) {
            readings.gpu_watts = static_cast<float>(value) / 1000.0F;  // milliwatts
        }
    }

private:
    // nvml.h values, declared here so the plugin needs no CUDA toolkit to build.
    using Device = void*;
    static constexpr int kSuccess = 0;
    static constexpr int kGraphicsClock = 0;  // NVML_CLOCK_GRAPHICS
    static constexpr int kGpuSensor = 0;      // NVML_TEMPERATURE_GPU
    using Init = int(__cdecl*)();
    using Shutdown = int(__cdecl*)();
    using HandleByIndex = int(__cdecl*)(unsigned int, Device*);
    using Clock = int(__cdecl*)(Device, int, unsigned int*);
    using Temperature = int(__cdecl*)(Device, int, unsigned int*);
    using Power = int(__cdecl*)(Device, unsigned int*);

    template <typename Fn>
    Fn Function(const char* name) const noexcept {
        return reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(library_, name)));
    }

    HMODULE library_{};
    bool initialized_{};
    Device device_{};
    Init init_{};
    Shutdown shutdown_{};
    HandleByIndex handle_by_index_{};
    Clock clock_{};
    Temperature temperature_{};
    Power power_{};
};

// PDH counters, added by their English names so a localized Windows resolves them too.
class SystemCounters final {
public:
    SystemCounters() noexcept {
        if (PdhOpenQueryW(nullptr, 0, &query_) != ERROR_SUCCESS) {
            query_ = nullptr;
            return;
        }
        // "% Processor Utility" is what Task Manager shows; older systems only have
        // "% Processor Time".
        if (!Add(L"\\Processor Information(_Total)\\% Processor Utility", cpu_)) {
            Add(L"\\Processor Information(_Total)\\% Processor Time", cpu_);
        }
        Add(L"\\Processor Information(_Total)\\% Processor Performance", performance_);
        Add(L"\\Processor Information(_Total)\\Processor Frequency", base_frequency_);
        Add(L"\\GPU Engine(*engtype_3D)\\Utilization Percentage", gpu_);
        // The CPU package's RAPL meter, in milliwatts; present on recent AMD and Intel CPUs.
        Add(L"\\Energy Meter(RAPL_Package0_PKG)\\Power", cpu_power_);
        // Rate counters report a value only from the second collection on.
        PdhCollectQueryData(query_);
    }

    ~SystemCounters() {
        if (query_ != nullptr) PdhCloseQuery(query_);
    }

    SystemCounters(const SystemCounters&) = delete;
    SystemCounters& operator=(const SystemCounters&) = delete;

    Readings Read() {
        Readings readings;
        MEMORYSTATUSEX memory{sizeof(memory)};
        if (GlobalMemoryStatusEx(&memory) != FALSE) {
            readings.memory_percent = static_cast<float>(memory.dwMemoryLoad);
        }
        if (query_ == nullptr || PdhCollectQueryData(query_) != ERROR_SUCCESS) return readings;
        double value{};
        if (Value(cpu_, value)) readings.cpu_percent = static_cast<float>(std::clamp(value, 0.0, 100.0));
        double performance{};
        double base{};
        if (Value(performance_, performance) && Value(base_frequency_, base) && base > 0.0) {
            readings.cpu_ghz = static_cast<float>(base * performance / 100.0 / 1000.0);
        }
        if (gpu_ != nullptr) readings.gpu_percent = GpuPercent();
        if (Value(cpu_power_, value) && value >= 0.0) {
            readings.cpu_watts = static_cast<float>(value / 1000.0);
        }
        return readings;
    }

private:
    bool Add(const wchar_t* path, PDH_HCOUNTER& counter) noexcept {
        if (PdhAddEnglishCounterW(query_, path, 0, &counter) == ERROR_SUCCESS) return true;
        counter = nullptr;
        return false;
    }

    static bool Value(PDH_HCOUNTER counter, double& value) noexcept {
        if (counter == nullptr) return false;
        PDH_FMT_COUNTERVALUE formatted{};
        if (PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, nullptr,
                                        &formatted) != ERROR_SUCCESS ||
            (formatted.CStatus != PDH_CSTATUS_VALID_DATA &&
             formatted.CStatus != PDH_CSTATUS_NEW_DATA)) {
            return false;
        }
        value = formatted.doubleValue;
        return std::isfinite(value);
    }

    // One instance exists per process and 3D engine. Summing the processes of each engine
    // and taking the busiest engine matches Task Manager's per-GPU 3D figure; on a machine
    // with two GPUs that is the busier one.
    float GpuPercent() {
        DWORD bytes{};
        DWORD count{};
        PDH_STATUS status = PdhGetFormattedCounterArrayW(
            gpu_, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, nullptr);
        if (status != static_cast<PDH_STATUS>(PDH_MORE_DATA) || bytes == 0) return -1.0F;
        buffer_.resize((bytes + sizeof(PDH_FMT_COUNTERVALUE_ITEM_W) - 1) /
                       sizeof(PDH_FMT_COUNTERVALUE_ITEM_W));
        auto* items = buffer_.data();
        status = PdhGetFormattedCounterArrayW(
            gpu_, PDH_FMT_DOUBLE | PDH_FMT_NOCAP100, &bytes, &count, items);
        if (status != ERROR_SUCCESS) return -1.0F;
        engines_.clear();
        for (DWORD index = 0; index < count; ++index) {
            const auto& item = items[index];
            if (item.szName == nullptr || (item.FmtValue.CStatus != PDH_CSTATUS_VALID_DATA &&
                                           item.FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)) {
                continue;
            }
            // "pid_1234_luid_0x..._0x..._phys_0_eng_0_engtype_3D": the engine is the part
            // from "luid_" on.
            const std::wstring_view name(item.szName);
            const auto luid = name.find(L"luid_");
            if (luid == std::wstring_view::npos) continue;
            engines_[std::wstring(name.substr(luid))] += item.FmtValue.doubleValue;
        }
        double busiest{};
        for (const auto& [engine, load] : engines_) busiest = (std::max)(busiest, load);
        return static_cast<float>(std::clamp(busiest, 0.0, 100.0));
    }

    PDH_HQUERY query_{};
    PDH_HCOUNTER cpu_{};
    PDH_HCOUNTER performance_{};
    PDH_HCOUNTER base_frequency_{};
    PDH_HCOUNTER gpu_{};
    PDH_HCOUNTER cpu_power_{};
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> buffer_;
    std::unordered_map<std::wstring, double> engines_;
};

// Frame timing from successive on_draw calls. The average and the 1% low are published
// twice a second so the figures stay readable instead of flickering every frame.
class FrameStats final {
public:
    void Tick(const std::chrono::steady_clock::time_point now) noexcept {
        if (last_frame_.time_since_epoch().count() != 0) {
            const float seconds = std::chrono::duration<float>(now - last_frame_).count();
            // A pause (alt-tab, a loading screen with the overlay idle) is not a frame.
            if (seconds > 0.0F && seconds < 1.0F) {
                times_[next_] = seconds;
                next_ = (next_ + 1) % times_.size();
                count_ = (std::min)(count_ + 1, times_.size());
                window_seconds_ += seconds;
                ++window_frames_;
            }
        } else {
            last_publish_ = now;
        }
        last_frame_ = now;
        if (now - last_publish_ < kPublishInterval) return;
        last_publish_ = now;
        if (window_frames_ != 0 && window_seconds_ > 0.0) {
            fps_ = static_cast<float>(window_frames_ / window_seconds_);
        }
        window_seconds_ = 0.0;
        window_frames_ = 0;
        low_ = OnePercentLow();
    }

    [[nodiscard]] float fps() const noexcept { return fps_; }
    [[nodiscard]] float low() const noexcept { return low_; }

private:
    // The average rate of the slowest 1% of the recent frames.
    float OnePercentLow() noexcept {
        if (count_ < 100) return -1.0F;
        std::copy_n(times_.begin(), count_, sorted_.begin());
        const std::size_t worst = count_ / 100;
        std::nth_element(sorted_.begin(), sorted_.begin() + static_cast<std::ptrdiff_t>(worst),
                         sorted_.begin() + static_cast<std::ptrdiff_t>(count_),
                         std::greater<float>());
        double total{};
        for (std::size_t index = 0; index < worst; ++index) total += sorted_[index];
        return total > 0.0 ? static_cast<float>(static_cast<double>(worst) / total) : -1.0F;
    }

    std::array<float, 3000> times_{};  // about 20 s at 144 FPS, 50 s at 60 FPS
    std::array<float, 3000> sorted_{};
    std::size_t next_{};
    std::size_t count_{};
    std::chrono::steady_clock::time_point last_frame_{};
    std::chrono::steady_clock::time_point last_publish_{};
    double window_seconds_{};
    std::uint32_t window_frames_{};
    float fps_{-1.0F};
    float low_{-1.0F};
};

// Localized strings, resolved once on load and immutable afterwards.
struct Texts final {
    std::string window_title;
    std::string help;
    std::string style, glass, classic, dpi;
    std::array<std::string, kDpiPresets.size()> presets;
    std::string position;
    std::array<std::string, kPositionCount> positions;
    std::string items, compact, all;
    std::array<std::string, kToggleCount> toggles;
    std::string overlay_missing;
};

struct Context final {
    const AnomalyUiServiceV1* ui{};
    const AnomalyTextureServiceV1* texture{};
    const AnomalyFontServiceV1* font{};
    AnomalyGenerationHandleV1 face{}, icon_font{}, mask{}, menu_highlight{};
    anomaly::sdk::Localizer localizer;
    const AnomalyConfigServiceV1* config{};
    const AnomalyStorageServiceV1* storage{};
    Texts texts;

    // Resources requested in Start and released in Stop.
    AnomalyGenerationHandleV1 logo{};

    // Owned by on_draw (Render thread) only.
    FrameStats frames;
    Settings settings;
    int window_open{1};

    // Shared with the sampler thread.
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping{};
    Readings readings;
    bool save_pending{};
    Settings pending_save;
    std::thread sampler;
};

void BuildTexts(Texts& texts, const anomaly::sdk::Localizer& localizer) {
    texts.window_title = localizer.Label("window.title", "Status Bar", "status-bar");
    texts.help = localizer.Text("help",
        "The bar stays visible when this window closes. Reopen it from the plugin "
        "list to change the settings.");
    texts.dpi = localizer.Text("settings.dpi", "DPI scale");
    for (std::size_t i = 0; i < kDpiPresets.size(); ++i) {
        const auto percent = std::to_string(kDpiPresets[i]);
        texts.presets[i] = percent + "%###dpi-" + percent;
    }
    texts.style = localizer.Text("settings.style", "Style");
    texts.glass = localizer.Label("style.glass", "Liquid glass", "style-glass");
    texts.classic = localizer.Label("style.classic", "Classic strip", "style-classic");
    texts.position = localizer.Text("settings.position", "Position");
    texts.positions[0] = localizer.Label("position.left", "Top left", "position-0");
    texts.positions[1] = localizer.Label("position.center", "Top center", "position-1");
    texts.positions[2] = localizer.Label("position.right", "Top right", "position-2");
    texts.positions[3] = localizer.Label("position.bottom_left", "Bottom left", "position-3");
    texts.positions[4] = localizer.Label("position.bottom_center", "Bottom center", "position-4");
    texts.positions[5] = localizer.Label("position.bottom_right", "Bottom right", "position-5");
    texts.items = localizer.Text("settings.items", "Items");
    texts.compact = localizer.Label("settings.compact", "Compact", "compact");
    texts.all = localizer.Label("settings.all", "All", "all");
    texts.toggles[kFps] = localizer.Label("item.fps", "Frame rate", "fps");
    texts.toggles[kLow] = localizer.Label("item.low", "1% low", "low");
    texts.toggles[kClock] = localizer.Label("item.clock", "Clock", "clock");
    texts.toggles[kMemory] = localizer.Label("item.memory", "Memory load", "memory");
    texts.toggles[kCpu] = localizer.Label("item.cpu", "CPU load", "cpu");
    texts.toggles[kFrequency] = localizer.Label("item.frequency", "CPU clock speed", "frequency");
    texts.toggles[kCpuPower] = localizer.Label("item.cpu_power", "CPU power", "cpu_power");
    texts.toggles[kGpu] = localizer.Label("item.gpu", "GPU load", "gpu");
    texts.toggles[kGpuClock] = localizer.Label("item.gpu_clock", "GPU clock speed", "gpu_clock");
    texts.toggles[kGpuTemperature] = localizer.Label("item.gpu_temperature", "GPU temperature", "gpu_temperature");
    texts.toggles[kGpuPower] = localizer.Label("item.gpu_power", "GPU power", "gpu_power");
    texts.toggles[kLogo] = localizer.Label("item.logo", "Anomaly logo", "logo");
    texts.overlay_missing = localizer.Text("status.overlay_missing",
        "This Anomaly runtime has no overlay drawing API: the status bar cannot be shown.");

}

// settings.txt holds "key=value" lines: "position=0..5" and one "<toggle>=0|1" per item.
// Unknown keys and bad values are ignored, so a damaged file falls back to the defaults.
Settings ParseSettings(const std::string_view document) {
    Settings settings;
    // Existing 0.3.2 documents have no style field and used liquid glass.
    if (!document.empty() && !document.starts_with("style=") &&
        document.find("\nstyle=") == std::string_view::npos) {
        settings.style = Style::Glass;
        settings.position = Position::TopCenter;
        settings.shown.fill(true);
    }
    std::size_t start = 0;
    while (start < document.size()) {
        std::size_t end = document.find('\n', start);
        if (end == std::string_view::npos) end = document.size();
        std::string_view line = document.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const std::size_t equals = line.find('=');
        if (equals == std::string_view::npos) continue;
        const std::string_view key = line.substr(0, equals);
        const std::string_view text = line.substr(equals + 1);
        for (const auto& field : numbers) {
            if (key != field.key) continue;
            int value{};
            const auto last = text.data() + text.size();
            const auto [ptr, ec] = std::from_chars(text.data(), last, value);
            if (ec == std::errc{} && ptr == last && value >= field.min && value <= field.max)
                settings.*field.member = value;
            break;
        }
        if (text.size() != 1) continue;
        const char value = text[0];
        if (key == "style") {
            if (value == '0') settings.style = Style::Glass;
            if (value == '1') settings.style = Style::Classic;
            continue;
        }
        if (key == "position") {
            if (value >= '0' && value < '0' + kPositionCount) {
                settings.position = static_cast<Position>(value - '0');
            }
            continue;
        }
        if (value != '0' && value != '1') continue;
        for (std::size_t index = 0; index < kToggleCount; ++index) {
            if (key == kToggleKeys[index]) settings.shown[index] = value == '1';
        }
    }
    return settings;
}

std::string FormatSettings(const Settings& settings) {
    std::string document = settings.style == Style::Glass ? "style=0\n" : "style=1\n";
    document += "position=" + std::to_string(static_cast<int>(settings.position)) + "\n";
    for (const auto& field : numbers)
        document += std::string(field.key) + "=" + std::to_string(settings.*field.member) + "\n";
    for (std::size_t index = 0; index < kToggleCount; ++index) {
        document += std::string(kToggleKeys[index]) + (settings.shown[index] ? "=1\n" : "=0\n");
    }
    return document;
}

constexpr std::string_view kConfigId = "settings";
constexpr std::uint32_t kConfigVersion = 1;

AnomalyByteSpanV1 Bytes(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string SettingsSchema() {
    using Json = nlohmann::json;
    auto properties = Json::object();
    const auto integer = [&](const char* key, int low, int high) {
        properties[key] = {{"type", "integer"}, {"minimum", low}, {"maximum", high}};
    };
    integer("style", 0, 1);
    integer("position", 0, kPositionCount - 1);
    for (const auto& field : numbers) integer(field.key, field.min, field.max);
    for (const auto key : kToggleKeys) properties[key] = {{"type", "boolean"}};
    auto required = Json::array();
    for (const auto& [key, value] : properties.items()) required.push_back(key);
    return Json{{"type", "object"}, {"properties", properties}, {"required", required},
                {"additionalProperties", false}}.dump();
}

Settings LoadSettings(const Context& context) {
    if (const auto* config = context.config) {
        std::array<std::uint8_t, 4096> bytes{};
        std::size_t size = bytes.size();
        std::uint32_t version{};
        const auto status = config->read(config->user, StringView(kConfigId), &version,
                                          {bytes.data(), bytes.size()}, &size);
        if (Succeeded(status) && version == kConfigVersion && size <= bytes.size()) {
            // The host validates writes, but users can edit the stored document.
            const auto doc = nlohmann::json::parse(bytes.data(), bytes.data() + size, nullptr, false);
            Settings settings;
            if (!doc.is_object()) return settings;
            const auto integer = [&](const char* key, int low, int high, int fallback) {
                const auto it = doc.find(key);
                if (it == doc.end() || !it->is_number_integer()) return fallback;
                const auto n = it->get<std::int64_t>();
                return n >= low && n <= high ? static_cast<int>(n) : fallback;
            };
            settings.style = static_cast<Style>(integer("style", 0, 1, static_cast<int>(settings.style)));
            settings.position = static_cast<Position>(integer(
                "position", 0, kPositionCount - 1, static_cast<int>(settings.position)));
            for (const auto& field : numbers) {
                auto& value = settings.*field.member;
                value = integer(field.key, field.min, field.max, value);
            }
            for (std::size_t i = 0; i < kToggleCount; ++i) {
                const auto it = doc.find(kToggleKeys[i]);
                if (it != doc.end() && it->is_boolean()) settings.shown[i] = it->get<bool>();
            }
            return settings;
        }
        if (status.code != ANOMALY_STATUS_V1_NOT_FOUND) return {};
    }
    // Import older versions on first use. The first edit saves the new document.
    const auto* storage = context.storage;
    if (storage == nullptr) return {};
    std::array<std::uint8_t, 1024> buffer{};
    std::size_t size = buffer.size();
    const AnomalyStatusV1 status = storage->read(
        storage->user, StringView(kSettingsPath), {buffer.data(), buffer.size()}, &size);
    if (!Succeeded(status) || size > buffer.size()) return {};
    return ParseSettings(std::string_view(reinterpret_cast<const char*>(buffer.data()), size));
}

// Runs on the sampler thread or in Stop: the host refuses storage I/O from on_draw.
void WriteSettings(const Context& context, const Settings& settings) {
    try {
        if (const auto* config = context.config) {
            nlohmann::json doc{{"style", static_cast<int>(settings.style)},
                               {"position", static_cast<int>(settings.position)}};
            for (const auto& field : numbers) doc[field.key] = settings.*field.member;
            for (std::size_t i = 0; i < kToggleCount; ++i) doc[kToggleKeys[i]] = settings.shown[i];
            static_cast<void>(config->write_atomic(config->user, StringView(kConfigId),
                                                   kConfigVersion, Bytes(doc.dump())));
            return;
        }
        const auto* storage = context.storage;
        if (!storage) return;
        const std::string document = FormatSettings(settings);
        static_cast<void>(storage->write_atomic(
            storage->user, StringView(kSettingsPath),
            {reinterpret_cast<const std::uint8_t*>(document.data()), document.size()}));
    } catch (...) {
        // Not saved; the change still applies for this session.
    }
}

// Called from on_draw: hands the settings to the sampler thread, which writes them.
void QueueSave(Context& context) {
    {
        std::scoped_lock lock(context.mutex);
        context.pending_save = context.settings;
        context.save_pending = true;
    }
    context.wake.notify_all();
}

void SamplerLoop(Context* context) {
    SystemCounters counters;
    std::optional<NvidiaSensors> nvidia;
    std::unique_lock lock(context->mutex);
    auto next_sample = std::chrono::steady_clock::now();
    while (!context->stopping) {
        if (context->save_pending) {
            const Settings settings = context->pending_save;
            context->save_pending = false;
            lock.unlock();
            WriteSettings(*context, settings);
            lock.lock();
            continue;
        }
        if (std::chrono::steady_clock::now() >= next_sample) {
            const auto& shown = context->pending_save.shown;
            const bool need_driver = shown[kGpuClock] || shown[kGpuTemperature] || shown[kGpuPower];
            lock.unlock();
            Readings readings;
            try {
                readings = counters.Read();
                if (need_driver) {
                    if (!nvidia) nvidia.emplace();
                    nvidia->Read(readings);
                } else {
                    nvidia.reset();
                }
            } catch (...) {
                // Keep the sampler alive if a temporary counter buffer cannot be allocated.
            }
            lock.lock();
            context->readings = readings;
            next_sample = std::chrono::steady_clock::now() + kSampleInterval;
        }
        context->wake.wait_until(lock, next_sample, [context] {
            return context->stopping || context->save_pending;
        });
    }
}

bool OverlayUsable(const AnomalyUiServiceV1* ui, Style style) noexcept {
    return STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_viewport_size) &&
           (style == Style::Glass ? STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_glass)
                                  : STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_rect_filled)) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_measure_text) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_text);
}

// The strip separates the main reading from its smaller unit.
std::string Metric(float value, const char* suffix, int precision = 0) {
    char number[32] = "--";
    if (value >= 0 && std::isfinite(value))
        std::snprintf(number, sizeof(number), "%.*f", precision, value);
    return std::string(number) + suffix;
}

// White below 70 C, orange to 85 C, red above.
std::uint32_t TemperatureColor(const float celsius, const std::uint32_t normal) noexcept {
    if (celsius < 70.0F) return normal;
    if (celsius < 85.0F) return ANOMALY_RGBA_V1(255u, 176u, 90u, 255u);
    return ANOMALY_RGBA_V1(255u, 105u, 105u, 255u);
}

bool TextureReady(const Context& context, AnomalyGenerationHandleV1 handle) {
    if (!STATUS_HAS_FIELD(context.texture, AnomalyTextureServiceV1, draw_overlay) ||
        handle.id == 0) {
        return false;
    }
    AnomalyTextureStateV1 state{sizeof(state)};
    return Succeeded(context.texture->state(context.texture->user, handle, &state)) &&
           (state.flags & ANOMALY_TEXTURE_STATE_V1_READY) != 0;
}

namespace glass {
// Material Symbols Rounded codepoints; assets/MaterialSymbolsStatusBar.ttf carries only these.
constexpr char32_t kIconFps = 0xE26B;        // bar_chart
constexpr char32_t kIconClock = 0xEFD6;      // schedule
constexpr char32_t kIconMemory = 0xF7A3;     // memory_alt
constexpr char32_t kIconCpu = 0xE322;        // memory (a chip)
constexpr char32_t kIconFrequency = 0xF190;  // monitoring
constexpr char32_t kIconGpu = 0xE30C;        // desktop_windows
constexpr char32_t kIconPower = 0xEA0B;      // bolt
constexpr char32_t kIconGpuClock = 0xE9E4;   // speed
constexpr char32_t kIconTemperature = 0xE1FF;  // device_thermostat

constexpr float kIconFontPixels = 18.0F;
constexpr std::size_t kItemCount = 10;

std::string Utf8(const char32_t codepoint) {
    std::string text;
    if (codepoint < 0x80) {
        text.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800) {
        text.push_back(static_cast<char>(0xC0 | (codepoint >> 6)));
        text.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    } else {
        text.push_back(static_cast<char>(0xE0 | (codepoint >> 12)));
        text.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3F)));
        text.push_back(static_cast<char>(0x80 | (codepoint & 0x3F)));
    }
    return text;
}

// Format only the number here; the surrounding units and labels belong to the
// localization catalog, which can reorder them without changing sensor values.
std::string Number(const anomaly::sdk::Localizer& localizer, const float value, const char* format) {
    char number[24]{};
    if (value < 0.0F) {
        return localizer.Text("reading.unavailable", "--");
    } else {
        std::snprintf(number, sizeof(number), format, value);
    }
    return number;
}


std::string FrameText(const anomaly::sdk::Localizer& localizer, const float fps,
                      const float low, const bool show_fps, const bool show_low) {
    const auto fps_value = Number(localizer, fps, "%.0f");
    const auto low_value = Number(localizer, low, "%.0f");
    const auto fps_text = localizer.Format("bar.fps", "{0} FPS",
        std::array<std::string_view, 1>{fps_value});
    const auto low_text = localizer.Format("bar.low", "{0} (1% low)",
        std::array<std::string_view, 1>{low_value});
    if (!show_low) return fps_text;
    if (!show_fps) return low_text;
    // The 1% low needs 100 frames; until then only the average is shown.
    if (low < 0.0F) return fps_text;
    return localizer.Format("bar.frames", "{0}  {1}",
        std::array<std::string_view, 2>{fps_text, low_text});
}

std::uint32_t FrameColor(const float fps) noexcept {
    if (fps < 0.0F) return ANOMALY_RGBA_V1(235u, 238u, 242u, 235u);
    if (fps >= 60.0F) return ANOMALY_RGBA_V1(120u, 230u, 150u, 255u);
    if (fps >= 30.0F) return ANOMALY_RGBA_V1(255u, 176u, 90u, 255u);
    return ANOMALY_RGBA_V1(255u, 105u, 105u, 255u);
}

struct Size final {
    float width{};
    float height{};
};

Size Measure(const AnomalyUiServiceV1& ui, const std::string& text) {
    Size size;
    ui.overlay_measure_text(ui.user, StringView(text), 0.0F, &size.width, &size.height);
    return size;
}

struct Item final {
    std::string icon;
    std::string text;
    std::uint32_t color{};
    Size icon_size{};
    Size text_size{};
};

bool FontReady(const Context& context) {
    if (context.font == nullptr || context.icon_font.id == 0) return false;
    AnomalyFontStateV1 state{sizeof(state)};
    return Succeeded(context.font->state(context.font->user, context.icon_font, &state)) &&
           (state.flags & ANOMALY_FONT_STATE_V1_READY) != 0;
}


// Runs `body` with the icon font pushed; returns false when it could not be pushed.
template <typename Body>
bool WithIconFont(const Context& context, Body body) {
    if (!Succeeded(context.font->push(context.font->user, context.icon_font))) return false;
    body();
    static_cast<void>(context.font->pop(context.font->user));
    return true;
}

void DrawBar(Context& context, const AnomalyUiServiceV1& ui, const Readings& readings) {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    const auto& localizer = context.localizer;
    char hour[8]{}, minute[8]{};
    std::snprintf(hour, sizeof(hour), "%02u", local.wHour);
    std::snprintf(minute, sizeof(minute), "%02u", local.wMinute);
    const auto& shown = context.settings.shown;
    const std::uint32_t text = ANOMALY_RGBA_V1(235u, 238u, 242u, 235u);
    std::array<Item, kItemCount> items{};
    std::size_t count = 0;
    const auto add = [&](const char32_t icon, std::string label, const std::uint32_t color) {
        items[count++] = {Utf8(icon), std::move(label), color};
    };
    if (shown[kFps] || shown[kLow]) {
        const float fps = context.frames.fps();
        const float low = context.frames.low();
        add(kIconFps, FrameText(localizer, fps, low, shown[kFps], shown[kLow]),
            FrameColor(shown[kFps] ? fps : low));
    }
    if (shown[kClock]) add(kIconClock,
        localizer.Format("bar.clock", "{0}:{1}",
            std::array<std::string_view, 2>{hour, minute}), text);
    if (shown[kMemory]) add(kIconMemory,
        localizer.Format("bar.memory", "{0}% MEM",
            std::array<std::string_view, 1>{Number(localizer, readings.memory_percent, "%.0f")}), text);
    if (shown[kCpu]) add(kIconCpu,
        localizer.Format("bar.cpu", "{0}% CPU",
            std::array<std::string_view, 1>{Number(localizer, readings.cpu_percent, "%.0f")}), text);
    if (shown[kFrequency]) add(kIconFrequency,
        localizer.Format("bar.cpu_clock", "{0} GHz",
            std::array<std::string_view, 1>{Number(localizer, readings.cpu_ghz, "%.2f")}), text);
    if (shown[kCpuPower]) add(kIconPower,
        localizer.Format("bar.cpu_power", "{0} W CPU",
            std::array<std::string_view, 1>{Number(localizer, readings.cpu_watts, "%.0f")}), text);
    if (shown[kGpu]) add(kIconGpu,
        localizer.Format("bar.gpu", "{0}% GPU",
            std::array<std::string_view, 1>{Number(localizer, readings.gpu_percent, "%.0f")}), text);
    if (shown[kGpuClock]) {
        add(kIconGpuClock, localizer.Format("bar.gpu_clock", "{0} MHz GPU",
            std::array<std::string_view, 1>{Number(localizer, readings.gpu_mhz, "%.0f")}), text);
    }
    if (shown[kGpuTemperature]) {
        add(kIconTemperature, localizer.Format("bar.gpu_temperature", "{0}\u00B0C GPU",
                std::array<std::string_view, 1>{Number(localizer, readings.gpu_celsius, "%.0f")}),
            TemperatureColor(readings.gpu_celsius, text));
    }
    if (shown[kGpuPower]) add(kIconPower,
        localizer.Format("bar.gpu_power", "{0} W GPU",
            std::array<std::string_view, 1>{Number(localizer, readings.gpu_watts, "%.0f")}), text);
    const bool logo = shown[kLogo] && TextureReady(context, context.logo);
    if (count == 0 && !logo) return;

    // The line height comes from the text font, measured on a fixed sample, so a bar with
    // only the logo still has a size. The icon font's line box is taller than its glyphs,
    // so it does not set the bar height.
    const float line = Measure(ui, "0").height;
    if (line <= 0.0F) return;
    for (std::size_t index = 0; index < count; ++index) {
        auto& item = items[index];
        item.text_size = Measure(ui, item.text);
    }
    const bool icons = count != 0 && FontReady(context) && WithIconFont(context, [&] {
        for (std::size_t index = 0; index < count; ++index) {
            auto& item = items[index];
            item.icon_size = Measure(ui, item.icon);
        }
    });

    // Layout follows the text size, so the bar scales with the Anomaly UI font. A
    // Material Symbols glyph sits in a square with about 2/24 of side bearing, so the
    // icon-to-text gap is small: the bearing already separates them.
    const float scale = static_cast<float>(context.settings.spacing) / 100.0F;
    float padding = std::round(line * 0.7F);
    float height = std::round(line * 1.55F);
    float gap = std::round(line * 0.75F * scale);
    float icon_gap = std::round(line * 0.15F);
    float logo_size = std::round(line * 1.05F);
    float width = padding * 2.0F + (logo ? logo_size : 0.0F) + (logo && count != 0 ? gap : 0.0F);
    for (std::size_t index = 0; index < count; ++index) {
        const auto& item = items[index];
        if (index != 0) width += gap;
        if (icons) width += item.icon_size.width + icon_gap;
        width += item.text_size.width;
    }

    float viewport_width{};
    float viewport_height{};
    ui.overlay_viewport_size(ui.user, &viewport_width, &viewport_height);
    if (viewport_width <= 0.0F || viewport_height <= 0.0F) return;
    const float margin = 10.0F;
    // Preserve the dock point. Apply the user's scale to the measured strip
    // and limit it to available space without changing the saved percentage.
    const float dpi = std::min({context.settings.glass_dpi / 100.0F,
                                (viewport_width - 2 * margin) / width,
                                (viewport_height - 2 * margin) / height});
    if (!(dpi > 0)) return;
    padding *= dpi;
    height *= dpi;
    gap *= dpi;
    icon_gap *= dpi;
    logo_size *= dpi;
    width *= dpi;
    for (std::size_t i = 0; i < count; ++i) {
        auto& item = items[i];
        item.text_size.width *= dpi;
        item.text_size.height *= dpi;
        item.icon_size.width *= dpi;
        item.icon_size.height *= dpi;
    }
    const int position = static_cast<int>(context.settings.position);
    const int column = position % 3;  // 0 left, 1 center, 2 right
    float x = margin;
    if (column == 1) x = std::round((viewport_width - width) * 0.5F);
    if (column == 2) x = viewport_width - width - margin;
    const float y = position < 3 ? margin : viewport_height - height - margin;
    const float middle = y + height * 0.5F;

    // Dark smoky glass so light text stays readable over a bright sky; no rim line.
    AnomalyUiGlassStyleV1 style{sizeof(style)};
    style.flags = ANOMALY_UI_GLASS_V1_NO_RIM;
    style.variant = ANOMALY_UI_GLASS_V1_REGULAR;
    style.tint_rgba = ANOMALY_RGBA_V1(18u, 20u, 26u, 120u);
    style.rounding = height * 0.5F;
    style.scale = 1.0F;
    style.opacity = 1.0F;
    style.refraction_scale = 1.3F;
    ui.overlay_glass(ui.user, x, y, width, height, &style);

    float cursor = x + padding;
    if (logo) {
        static_cast<void>(context.texture->draw_overlay(
            context.texture->user, context.logo, cursor, middle - logo_size * 0.5F, logo_size,
            logo_size, ANOMALY_RGBA_V1(255u, 255u, 255u, 255u)));
        cursor += logo_size + gap;
    }
    std::array<float, kItemCount> icon_x{};
    for (std::size_t index = 0; index < count; ++index) {
        const auto& item = items[index];
        if (index != 0) cursor += gap;
        if (icons) {
            icon_x[index] = cursor;
            cursor += item.icon_size.width + icon_gap;
        }
        ui.overlay_text(ui.user, cursor, std::round(middle - item.text_size.height * 0.5F),
                        StringView(item.text), item.color, dpi == 1.0F ? 0.0F : item.text_size.height);
        cursor += item.text_size.width;
    }
    if (icons) {
        WithIconFont(context, [&] {
            for (std::size_t index = 0; index < count; ++index) {
                const auto& item = items[index];
                ui.overlay_text(ui.user, icon_x[index],
                                std::round(middle - item.icon_size.height * 0.5F),
                                StringView(item.icon), item.color, dpi == 1.0F ? 0.0F : item.icon_size.height);
            }
        });
    }
}
}  // namespace glass

void DrawClassic(Context& context, const AnomalyUiServiceV1& ui, const Readings& readings) {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    char time[12]{};
    std::snprintf(time, sizeof(time), "%02d:%02d:%02d", local.wHour, local.wMinute, local.wSecond);
    const auto& s = context.settings;
    const auto& shown = s.shown;
    std::array<classic::Item, kItemCount> items{};
    std::size_t count = 0;
    auto add = [&](std::string value, std::string_view unit, std::string_view reserve,
                   std::uint32_t color = classic::kText) {
        items[count++] = {std::move(value), unit, reserve, color};
    };
    if (shown[kLow]) add("1% Low " + Metric(context.frames.low(), ""), "", "1% Low 888");
    if (shown[kFps]) add(Metric(context.frames.fps(), ""), "FPS", "888", classic::kAccent);
    if (shown[kMemory]) add("RAM " + Metric(readings.memory_percent, "%"), "", "RAM 888%");
    if (shown[kCpu]) add("CPU " + Metric(readings.cpu_percent, "%"), "", "CPU 888%");
    if (shown[kFrequency]) add(Metric(readings.cpu_ghz, "", 2), "GHz", "8.88");
    if (shown[kCpuPower]) add(Metric(readings.cpu_watts, ""), "W CPU", "888");
    if (shown[kGpu]) add(Metric(readings.gpu_percent, "%"), "GPU", "888%");
    if (shown[kGpuClock]) add(Metric(readings.gpu_mhz, ""), "MHz GPU", "8888");
    if (shown[kGpuTemperature]) add(Metric(readings.gpu_celsius, "°C"), "GPU", "88°C",
                                     TemperatureColor(readings.gpu_celsius, classic::kText));
    if (shown[kGpuPower]) add(Metric(readings.gpu_watts, ""), "W GPU", "888");
    if (shown[kClock]) add(time, "", "");
    if (!count && !shown[kLogo]) return;

    const bool background = TextureReady(context, context.mask);
    AnomalyFontStateV1 state{sizeof(state)};
    const bool pushed = context.face.id && context.font &&
        Succeeded(context.font->state(context.font->user, context.face, &state)) &&
        (state.flags & ANOMALY_FONT_STATE_V1_READY) &&
        Succeeded(context.font->push(context.font->user, context.face));
    classic::Render(ui, {items.data(), count}, shown[kLogo], background ? context.texture : nullptr,
                    context.mask, static_cast<int>(s.position), s.size, s.spacing, s.opacity,
                    s.margin, s.inset, s.classic_dpi);
    if (pushed) context.font->pop(context.font->user);
}

// Native vertical menus keep hover, keyboard navigation and edge placement in the host.
bool HasSettingsMenus(const AnomalyUiServiceV1* ui) {
    return STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, begin_menu) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, end_menu) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, get_layout_metrics) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, overlay_measure_text);
}

std::string_view Caption(std::string_view label) {
    return label.substr(0, label.find("##"));
}

// Alpha mask for a softly rounded highlight at the menu row's aspect ratio.
constexpr int kHighlightWidth = 480, kHighlightHeight = 50;
const auto& MenuHighlight() {
    static const auto pixels = [] {
        std::array<std::uint8_t, kHighlightWidth * kHighlightHeight * 4> data{};
        data.fill(255);
        constexpr float radius = 13.0F;
        for (int y = 0; y < kHighlightHeight; ++y) {
            for (int x = 0; x < kHighlightWidth; ++x) {
                const float dx = std::max(0.0F, radius - std::min(x, kHighlightWidth - 1 - x) - 0.5F);
                const float dy = std::max(0.0F, radius - std::min(y, kHighlightHeight - 1 - y) - 0.5F);
                const float alpha = std::clamp(radius + 0.5F - std::sqrt(dx * dx + dy * dy), 0.0F, 1.0F);
                data[4 * (y * kHighlightWidth + x) + 3] = static_cast<std::uint8_t>(alpha * 255);
            }
        }
        return data;
    }();
    return pixels;
}

void DrawSettingsMenus(const AnomalyUiServiceV1& ui, const Texts& t, Settings& s,
                       const AnomalyTextureServiceV1* texture = nullptr,
                       AnomalyGenerationHandleV1 highlight = {}) {
    AnomalyUiLayoutMetricsV1 layout{sizeof(layout)};
    ui.get_layout_metrics(ui.user, &layout);
    const float em = layout.font_size > 0 ? layout.font_size : 13.0F;
    const float labelWidth = std::round(em * 16.0F);
    const auto width = [&](std::string_view text) {
        float w{}, h{};
        ui.overlay_measure_text(ui.user, StringView(text), 0, &w, &h);
        return w;
    };
    // The platform merges full-width Segoe MDL2 glyphs. Omit missing icons on
    // hosts with a reduced font atlas instead of showing a fallback question mark.
    const auto icon = [&](char32_t code) {
        auto glyph = glass::Utf8(code);
        return width(glyph) >= em * 0.9F ? glyph + "   " : std::string{};
    };
    const float space = std::max(1.0F, width(" "));
    // A fixed-width frame clips the arrow column that BeginMenu adds after
    // the label. Keep the native menu for focus, hover and popup placement.
    const bool cards = ui.begin_child && ui.end_child && ui.begin_table &&
        ui.table_next_column && ui.end_table && ui.set_cursor_pos_x;
    constexpr std::uint32_t frame = (1u << 5) | (1u << 7); // AutoResizeY | FrameStyle
    const float contentWidth = labelWidth + std::round(em * 1.8F);
    const float cardWidth = contentWidth + 2 * layout.frame_padding_x;
    const float inset = std::round(0.55F * em);
    const auto drawHighlight = [&](float x, float w) {
        ui.same_line(ui.user, x, 0);
        texture->draw(texture->user, highlight, w, layout.frame_height,
                      ANOMALY_RGBA_V1(58, 54, 72, 250));
    };
    const auto chevron = icon(0xE76C).empty() ? std::string(">") : glass::Utf8(0xE76C);
    const bool visible = !cards || ui.begin_child(ui.user, StringView("##status-options"),
                                                 cardWidth, 0, frame);
    const bool table = visible && cards && ui.begin_table(ui.user, StringView("##status-rows"), 1,
        ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, contentWidth, 0);
    AnomalyUiLayoutMetricsV1 popup{sizeof(popup)};
    const auto menu = [&](char32_t glyph, const std::string& title, std::string_view value,
                          std::string_view id, auto drawOptions) {
        if (!visible || (table && !ui.table_next_column(ui.user))) return;
        const auto name = icon(glyph) + title;
        std::string label;
        if (table) {
            // A disabled frame establishes the text baseline and the row height.
            // The native menu owns the full hit target and all popup interaction.
            const auto base = std::string("##frame-").append(id);
            ui.set_cursor_pos_x(ui.user, cardWidth);
            ui.button_enabled(ui.user, StringView(base), 0, 0, 0);
            ui.same_line(ui.user, layout.frame_padding_x + layout.item_spacing_x / 2, 0);
            label.assign(static_cast<std::size_t>(std::ceil(cardWidth / space)), ' ');
        } else {
            label = "  " + name;
            const float gap = std::round((labelWidth - width(label) - width(value)) / space);
            label.append(static_cast<std::size_t>(std::clamp(gap, 2.0F, 128.0F)), ' ');
            label.append(value);
        }
        label.append("###").append(id);
        const bool active = ui.begin_menu(ui.user, StringView(label), 1) != 0;
        if (active) {
            ui.get_layout_metrics(ui.user, &popup);
            drawOptions();
            ui.end_menu(ui.user);
        }
        if (!table) return;
        // Paint in the parent after EndMenu so the popup stays above the row.
        const float x = layout.frame_padding_x;
        if (active && texture) drawHighlight(x, contentWidth);
        const float arrowX = x + contentWidth - inset - width(chevron);
        ui.same_line(ui.user, x + inset, 0);
        ui.text(ui.user, StringView(name));
        ui.same_line(ui.user, arrowX - inset - width(value), 0);
        ui.text(ui.user, StringView(value));
        ui.same_line(ui.user, arrowX, 0);
        ui.text(ui.user, StringView(chevron));
    };
    const float buttonWidth = std::round(6.2F * em);
    const bool rowPress = STATUS_HAS_FIELD(&ui, AnomalyUiServiceV1, button_over_last_item);
    const auto tick = icon(0xE73E).empty() ? std::string("✓") : glass::Utf8(0xE73E);
    const std::string indent(static_cast<std::size_t>(std::ceil(1.8F * em / space)), ' ');
    const float itemWidth = 2 * buttonWidth + 6;
    const float choiceWidth = std::round(8.5F * em);
    const bool hoverRows = rowPress && texture && ui.frame_state && layout.frame_height > 0;
    const auto target = [&](float w) {
        return std::string(static_cast<std::size_t>(std::ceil(w / space)), ' ') + "\n ";
    };
    const auto itemTarget = target(itemWidth);
    const auto choiceTarget = target(choiceWidth);
    const auto menuRow = [&](const std::string& id, bool selected, bool multi = false,
                             const std::string& glyph = {}) {
        bool pressed{};
        const float rowWidth = multi ? itemWidth : choiceWidth;
        if (hoverRows) {
            // Read hover before drawing the label or checkmark changes the last item.
            ui.text(ui.user, StringView(multi ? itemTarget : choiceTarget));
            pressed = ui.button_over_last_item(ui.user, StringView(id)) != 0;
            if (ui.frame_state(ui.user) & ANOMALY_UI_FRAME_V1_ITEM_HOVERED)
                drawHighlight(popup.cursor_x, rowWidth);
            // Use the same frame baseline as the parent without adding a visible button.
            ui.same_line(ui.user, -4 * em, 0);
            ui.button_enabled(ui.user, StringView("##" + id + "-baseline"), 0, 0, 0);
            ui.same_line(ui.user, popup.cursor_x + inset + std::round(1.8F * em), 0);
            ui.text(ui.user, StringView(glyph + std::string(Caption(id))));
            if (multi && pressed) selected = !selected;
            if (selected) {
                ui.same_line(ui.user, popup.cursor_x + inset, 0);
                ui.text(ui.user, StringView(tick));
            }
        } else if (rowPress) {
            // Reserve a fixed check column and make the entire text row clickable.
            auto row = indent + glyph;
            row.append(Caption(id));
            const float extra = std::max(0.0F, rowWidth - width(row));
            row.append(static_cast<std::size_t>(std::floor(extra / space)), ' ');
            row.append("\n ");
            ui.text(ui.user, StringView(row));
            pressed = ui.button_over_last_item(ui.user, StringView(id)) != 0;
            if (multi && pressed) selected = !selected;
            if (selected) {
                ui.same_line(ui.user, popup.cursor_x + 1, 0);
                ui.text(ui.user, StringView(tick));
            }
        } else {
            const auto label = (selected ? tick + "   " : indent) + glyph + id;
            pressed = ui.button_enabled(ui.user, StringView(label), 0, 0, 1) != 0;
        }
        if (pressed && !multi && ui.close_current_popup) ui.close_current_popup(ui.user);
        return pressed;
    };

    auto& shown = s.shown;
    const auto count = std::to_string(std::count(shown.begin(), shown.end(), true)) +
                       " / " + std::to_string(shown.size());
    menu(0xE8FD, t.items, count, "menu-items", [&] {
        if (ui.button_enabled(ui.user, StringView(t.compact), buttonWidth, 0, shown != kCompact))
            shown = kCompact;
        ui.same_line(ui.user, 0, 6);
        if (ui.button_enabled(ui.user, StringView(t.all), buttonWidth, 0,
                              std::find(shown.begin(), shown.end(), false) != shown.end()))
            shown.fill(true);
        ui.separator(ui.user);
        constexpr std::array<char32_t, kToggleCount> icons{
            0xE9D9, 0xE74B, 0xE823, 0xE964, 0xE950, 0xE9D2, 0xE945,
            0xE7F4, 0xE9D2, 0xE9CA, 0xE945, 0xE735};
        for (std::size_t i = 0; i < shown.size(); ++i) {
            if (menuRow(t.toggles[i], shown[i], true, icon(icons[i]))) shown[i] = !shown[i];
        }
    });
    menu(0xE7B7, t.position, Caption(t.positions[static_cast<int>(s.position)]), "menu-position", [&] {
        const auto current = s.position;
        for (int i = 0; i < kPositionCount; ++i) {
            const auto position = static_cast<Position>(i);
            if (menuRow(t.positions[i], current == position)) s.position = position;
        }
    });
    menu(0xE790, t.style, Caption(s.style == Style::Glass ? t.glass : t.classic), "menu-style", [&] {
        const auto current = s.style;
        if (menuRow(t.glass, current == Style::Glass)) s.style = Style::Glass;
        if (menuRow(t.classic, current == Style::Classic)) s.style = Style::Classic;
    });
    int& dpi = s.style == Style::Classic ? s.classic_dpi : s.glass_dpi;
    menu(0xE8A3, t.dpi, std::to_string(dpi) + "%", "menu-dpi", [&] {
        const int current = dpi;
        for (std::size_t i = 0; i < kDpiPresets.size(); ++i) {
            if (menuRow(t.presets[i], current == kDpiPresets[i])) dpi = kDpiPresets[i];
        }
    });
    if (table) ui.end_table(ui.user);
    if (cards) {
        ui.end_child(ui.user);
        if (!ui.begin_child(ui.user, StringView("##status-brand"), cardWidth, 0, frame)) {
            ui.end_child(ui.user);
            return;
        }
        ui.get_layout_metrics(ui.user, &layout);
    } else {
        ui.separator(ui.user);
    }
    const auto logo = (cards ? "" : "  ") + icon(0xE735) + std::string(Caption(t.toggles[kLogo]));
    // Draw the switch first so the label inherits its text baseline.
    int enabled = shown[kLogo];
    if (!ui.set_cursor_pos_x) {
        if (ui.checkbox(ui.user, StringView(t.toggles[kLogo]), &enabled)) shown[kLogo] = enabled != 0;
        return;
    }
    const float switchWidth = std::round(1.66F * std::round(layout.frame_height * 0.96F));
    ui.set_cursor_pos_x(ui.user, layout.cursor_x + (cards ? contentWidth - inset : labelWidth + em) - switchWidth);
    if (ui.checkbox(ui.user, StringView("###quick-logo"), &enabled)) shown[kLogo] = enabled != 0;
    ui.same_line(ui.user, layout.cursor_x + (cards ? inset : 1), 0);
    ui.text(ui.user, StringView(logo));
    if (cards) ui.end_child(ui.user);
}

bool DrawDpiPresets(const AnomalyUiServiceV1& ui, const Texts& texts, int& dpi) {
    const auto heading = texts.dpi + "  " + std::to_string(dpi) + "%";
    ui.text(ui.user, StringView(heading));
    const bool selectedButton = STATUS_HAS_FIELD(&ui, AnomalyUiServiceV1, button_selected);
    AnomalyUiLayoutMetricsV1 layout{sizeof(layout)};
    std::size_t columns = 5;
    float width = 0;
    if (STATUS_HAS_FIELD(&ui, AnomalyUiServiceV1, get_layout_metrics) &&
        ui.get_layout_metrics(ui.user, &layout) && layout.available_width > 0 && layout.font_size > 0) {
        const float minWidth = layout.font_size * 2.9F + 2 * layout.frame_padding_x;
        if (layout.available_width < 5 * minWidth + 24) columns = 3;
        if (layout.available_width < 3 * minWidth + 12) columns = 2;
        width = std::floor((layout.available_width + 6) / static_cast<float>(columns)) - 6;
        width = std::max(0.0F, width);
    }
    const int previous = dpi;
    for (std::size_t i = 0; i < kDpiPresets.size(); ++i) {
        if (i % columns) ui.same_line(ui.user, 0, 6);
        const bool active = previous == kDpiPresets[i];
        const auto label = StringView(texts.presets[i]);
        const bool pressed = selectedButton
            ? ui.button_selected(ui.user, label, width, 0, active, 1) != 0
            : ui.button_enabled(ui.user, label, width, 0, !active) != 0;
        if (pressed) dpi = kDpiPresets[i];
    }
    return dpi != previous;
}

void ANOMALY_CALL Draw(void* plugin_context, const AnomalyUiServiceV1* ui) {
    auto* context = static_cast<Context*>(plugin_context);
    if (context == nullptr) return;
    if (ui == nullptr) ui = context->ui;
    context->frames.Tick(std::chrono::steady_clock::now());
    const bool overlay = OverlayUsable(ui, context->settings.style);
    if (overlay) {
        Readings readings;
        {
            std::scoped_lock lock(context->mutex);
            readings = context->readings;
        }
        if (context->settings.style == Style::Glass) glass::DrawBar(*context, *ui, readings);
        else DrawClassic(*context, *ui, readings);
    }

    // With the window closed the host still calls on_draw (the ui-overlay capability) and
    // begin_window returns 0, so the bar above keeps drawing and the body below is skipped.
    const bool menus = HasSettingsMenus(ui);
    constexpr std::uint32_t alwaysAutoResize = 1u << 6; // ImGuiWindowFlags_AlwaysAutoResize
    anomaly::sdk::UiWindow window(ui, context->texts.window_title, &context->window_open,
                                  menus ? alwaysAutoResize : 0);
    if (!window) return;
    if (menus) {
        if (!overlay) ui->text(ui->user, StringView(context->texts.overlay_missing));
        const auto previous = context->settings;
        DrawSettingsMenus(*ui, context->texts, context->settings,
                          TextureReady(*context, context->menu_highlight) ? context->texture : nullptr,
                          context->menu_highlight);
        if (context->settings != previous) QueueSave(*context);
        return;
    }
    // Older hosts expose only the basic settings widgets.
    ui->text(ui->user, StringView(context->texts.help));
    if (!overlay) ui->text(ui->user, StringView(context->texts.overlay_missing));
    ui->separator(ui->user);
    bool changed = false;
    ui->text(ui->user, StringView(context->texts.style));
    auto& style = context->settings.style;
    const auto option = [&](Style mode, const std::string& label) {
        ui->same_line(ui->user, 0.0F, 8.0F);
        if (ui->button_enabled(ui->user, StringView(label), 0, 0, style != mode)) {
            style = mode;
            changed = true;
        }
    };
    option(Style::Glass, context->texts.glass);
    option(Style::Classic, context->texts.classic);
    int& dpi = style == Style::Classic ? context->settings.classic_dpi : context->settings.glass_dpi;
    changed |= DrawDpiPresets(*ui, context->texts, dpi);
    ui->separator(ui->user);
    ui->text(ui->user, StringView(context->texts.position));
    // Two rows of three, laid out like the screen corners they stand for.
    for (int index = 0; index < kPositionCount; ++index) {
        if (index % 3 != 0) ui->same_line(ui->user, 0.0F, 6.0F);
        const bool current = static_cast<int>(context->settings.position) == index;
        // The current choice is shown disabled, so the rows read as a segmented control.
        if (ui->button_enabled(ui->user,
                               StringView(context->texts.positions[static_cast<std::size_t>(index)]),
                               0.0F, 0.0F, current ? 0 : 1) != 0) {
            context->settings.position = static_cast<Position>(index);
            changed = true;
        }
    }
    ui->separator(ui->user);
    ui->text(ui->user, StringView(context->texts.items));
    ui->same_line(ui->user, 0, 12);
    auto& visible = context->settings.shown;
    if (ui->button_enabled(ui->user, StringView(context->texts.compact), 0, 0, visible != kCompact)) {
        visible = kCompact;
        changed = true;
    }
    ui->same_line(ui->user, 0, 6);
    if (ui->button_enabled(ui->user, StringView(context->texts.all), 0, 0,
                           std::find(visible.begin(), visible.end(), false) != visible.end())) {
        visible.fill(true);
        changed = true;
    }
    for (std::size_t index = 0; index < kToggleCount; ++index) {
        if (index % 2 != 0) ui->same_line(ui->user, 180.0F, -1.0F);
        int value = context->settings.shown[index] ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(context->texts.toggles[index]), &value) != 0) {
            context->settings.shown[index] = value != 0;
            changed = true;
        }
    }
    if (changed) QueueSave(*context);
}

template <typename Service>
const Service* Query(const AnomalyHostApiV1* host, const std::string_view id,
                     const std::uint32_t version) noexcept {
    return anomaly::sdk::Host(host).Query<Service>(id, version).get();
}

bool UiUsable(const AnomalyUiServiceV1* ui) noexcept {
    return STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, begin_window) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, end_window) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, text) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, separator) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, button_enabled) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, checkbox) &&
           STATUS_HAS_FIELD(ui, AnomalyUiServiceV1, same_line);
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** plugin_context) {
    if (plugin_context == nullptr) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *plugin_context = nullptr;
    const auto* ui = Query<AnomalyUiServiceV1>(
        host, ANOMALY_UI_SERVICE_V1_ID, ANOMALY_UI_SERVICE_V1_VERSION);
    if (!UiUsable(ui)) return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    auto* context = new (std::nothrow) Context();
    if (context == nullptr) return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    context->ui = ui;
    const auto* font = Query<AnomalyFontServiceV1>(
        host, ANOMALY_FONT_SERVICE_V1_ID, ANOMALY_FONT_SERVICE_V1_VERSION);
    if (STATUS_HAS_FIELD(font, AnomalyFontServiceV1, pop) && font->push &&
        font->request && font->state && font->release) context->font = font;
    const auto* texture = Query<AnomalyTextureServiceV1>(
        host, ANOMALY_TEXTURE_SERVICE_V1_ID, ANOMALY_TEXTURE_SERVICE_V1_VERSION);
    context->texture = STATUS_HAS_FIELD(texture, AnomalyTextureServiceV1, draw) &&
                       texture->request != nullptr && texture->release != nullptr &&
                       texture->state != nullptr
        ? texture : nullptr;
    const auto* storage = Query<AnomalyStorageServiceV1>(
        host, ANOMALY_STORAGE_SERVICE_V1_ID, ANOMALY_STORAGE_SERVICE_V1_VERSION);
    context->storage = STATUS_HAS_FIELD(storage, AnomalyStorageServiceV1, write_atomic) &&
                       storage->read != nullptr
        ? storage : nullptr;
    try {
        context->localizer = anomaly::sdk::Localizer(host);
        BuildTexts(context->texts, context->localizer);
        const auto* config = Query<AnomalyConfigServiceV1>(
            host, ANOMALY_CONFIG_SERVICE_V1_ID, ANOMALY_CONFIG_SERVICE_V1_VERSION);
        if (STATUS_HAS_FIELD(config, AnomalyConfigServiceV1, write_atomic) &&
            config->register_schema && config->read) {
            const auto schema = SettingsSchema();
            AnomalyGenerationHandleV1 handle{};
            const auto result = config->register_schema(config->user, StringView(kConfigId),
                kConfigVersion, Bytes(schema), &handle);
            if (!Succeeded(result)) {
                delete context;
                return result;
            }
            context->config = config;
        }
        context->settings = LoadSettings(*context);
    } catch (...) {
        delete context;
        return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    }
    *plugin_context = context;
    return anomaly::sdk::Ok();
}

void ReleaseResources(Context& context) noexcept {
    if (context.icon_font.id != 0) {
        context.font->release(context.font->user, context.icon_font);
        context.icon_font = {};
    }
    if (context.face.id != 0) {
        context.font->release(context.font->user, context.face);
        context.face = {};
    }
    if (context.menu_highlight.id != 0) {
        context.texture->release(context.texture->user, context.menu_highlight);
        context.menu_highlight = {};
    }
    if (context.mask.id != 0) {
        context.texture->release(context.texture->user, context.mask);
        context.mask = {};
    }
    if (context.logo.id != 0) {
        static_cast<void>(context.texture->release(context.texture->user, context.logo));
        context.logo = {};
    }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* plugin_context) {
    auto* context = static_cast<Context*>(plugin_context);
    if (context == nullptr) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    context->window_open = 1;
    if (context->font) {
        AnomalyFontRequestV1 req{sizeof(req)};
        req.relative_path = StringView("assets/AnomalySans.ttf");
        req.size_pixels = 16.5F;
        req.glyph_range = ANOMALY_GLYPH_RANGE_V1_LATIN;
        if (!Succeeded(context->font->request(context->font->user, &req, &context->face)))
            context->face = {};
        req.relative_path = StringView("assets/MaterialSymbolsStatusBar.ttf");
        req.size_pixels = glass::kIconFontPixels;
        req.glyph_range = ANOMALY_GLYPH_RANGE_V1_PRIVATE_USE;
        if (!Succeeded(context->font->request(context->font->user, &req, &context->icon_font)))
            context->icon_font = {};
    }
    if (context->texture != nullptr) {
        AnomalyTextureRequestV1 request{sizeof(request)};
        request.relative_path = StringView("assets/logo.png");
        request.format = ANOMALY_TEXTURE_FORMAT_V1_AUTO;
        if (!Succeeded(context->texture->request(context->texture->user, &request, &context->logo))) {
            context->logo = {};
        }
        const auto& pixels = classic::Backdrop();
        AnomalyTextureRequestV1 mask{sizeof(mask)};
        mask.encoded_bytes = {pixels.data(), pixels.size()};
        mask.format = ANOMALY_TEXTURE_FORMAT_V1_RGBA8;
        mask.width = classic::kMaskWidth;
        mask.height = classic::kMaskHeight;
        if (!Succeeded(context->texture->request(context->texture->user, &mask, &context->mask)))
            context->mask = {};
        const auto& highlight = MenuHighlight();
        mask.encoded_bytes = {highlight.data(), highlight.size()};
        mask.width = kHighlightWidth;
        mask.height = kHighlightHeight;
        if (!Succeeded(context->texture->request(context->texture->user, &mask, &context->menu_highlight)))
            context->menu_highlight = {};
    }
    try {
        {
            std::scoped_lock lock(context->mutex);
            context->stopping = false;
            context->readings = {};
            context->pending_save = context->settings;
            context->save_pending = false;
        }
        context->sampler = std::thread(SamplerLoop, context);
    } catch (...) {
        ReleaseResources(*context);
        return {ANOMALY_STATUS_V1_FAILED, 0, {}};
    }
    return anomaly::sdk::Ok();
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* plugin_context, std::uint32_t) {
    auto* context = static_cast<Context*>(plugin_context);
    if (context == nullptr) return anomaly::sdk::Ok();
    {
        std::scoped_lock lock(context->mutex);
        context->stopping = true;
    }
    context->wake.notify_all();
    if (context->sampler.joinable()) context->sampler.join();
    // A change made in the last moments before stopping is written here, off the
    // render thread.
    if (context->save_pending) {
        context->save_pending = false;
        WriteSettings(*context, context->pending_save);
    }
    ReleaseResources(*context);
    return anomaly::sdk::Ok();
}

void ANOMALY_CALL Unload(void* plugin_context) {
    delete static_cast<Context*>(plugin_context);
}

}  // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor)) {
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    }
    *descriptor = {
        sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("b1ank.status-bar"), StringView("Status Bar"),
        StringView("b1ank"), StringView("0.3.14"),
        Load, Start, Stop, Unload, nullptr, Draw};
    return anomaly::sdk::Ok();
}
