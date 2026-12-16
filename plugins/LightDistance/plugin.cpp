#include <anomaly/sdk/config_save_queue.hpp>
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/localization.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <string>

namespace light_distance {
using namespace anomaly::sdk;
using Handle = AnomalyGenerationHandleV1;
using Clock = std::chrono::steady_clock;

constexpr std::string_view ConfigId = "settings";
constexpr std::string_view ConfigSchema =
    R"({"type":"object","required":["scaleTenths"],"additionalProperties":false,"properties":{"scaleTenths":{"type":"integer","minimum":10,"maximum":100}}})";
constexpr std::string_view ConfigPrefix = R"({"scaleTenths":)";
constexpr int DefaultScaleTenths = 30;

// Console serialization and parsing can round the same setting by a few ULPs.
bool Matches(float observed, float expected) noexcept {
    return std::abs(observed-expected) <= 4 * std::numeric_limits<float>::epsilon() *
        std::max(std::abs(observed),std::abs(expected));
}

struct Setting {
    std::string_view name;
    std::optional<float> original;
    float target{};

    bool NeedsRestore() const noexcept { return original && !Matches(target,*original); }
};

struct Context {
    explicit Context(const AnomalyHostApiV1* api) : host(api), localizer(api) {}
    Host host;
    Localizer localizer;
    const AnomalyCoreServiceV1* core{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyWindowServiceV1* windows{};
    Handle cleanup{}, window{};
    ConfigSaveQueue settings;
    // Tenths of the original game setting. Only Game touches the two CVars.
    std::atomic<int> requested{DefaultScaleTenths};
    std::atomic<int> confirmed{}; // 0 pending, negative if readback failed
    Setting distance{"r.LightMaxDrawDistanceScale"};
    Setting screen_radius{"r.MinScreenRadiusForLights"};
    Clock::time_point next_check{};
};

template<class T> const T* Service(Host host, const char* id) noexcept {
    const auto* table = host.Query<T>(id).get();
    return table && table->struct_size >= sizeof(T) ? table : nullptr;
}

void Warn(Context& c, std::string_view key, std::string_view fallback) noexcept {
    try {
        const auto message = c.localizer.Text(key,fallback);
        c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,StringView(message));
    } catch (...) {}
}

// ReadConfigEnvelope returns compact JSON, including hand-edited documents.
std::optional<int> ReadScale(const AnomalyConfigServiceV1& config) {
    std::array<uint8_t,64> bytes{};
    size_t size = bytes.size();
    uint32_t version{};
    const auto read = config.read(config.user,StringView(ConfigId),&version,{bytes.data(),bytes.size()},&size);
    if (read.code == ANOMALY_STATUS_V1_NOT_FOUND) return DefaultScaleTenths;
    if (!Succeeded(read) || version != 1 || size > bytes.size()) return {};
    const std::string_view json{reinterpret_cast<const char*>(bytes.data()),size};
    if (!json.starts_with(ConfigPrefix) || !json.ends_with('}')) return {};
    int value{};
    const auto end = json.data()+size-1;
    const auto parsed = std::from_chars(json.data()+ConfigPrefix.size(),end,value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || value < 10 || value > 100) return {};
    return value;
}

AnomalyStatusV1 LoadSettings(Context& c, const AnomalyHostApiV1* api) {
    const auto* config = Service<AnomalyConfigServiceV1>(c.host,ANOMALY_CONFIG_SERVICE_V1_ID);
    if (!config || !config->register_schema || !config->read || !config->write_atomic)
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    Handle schema{};
    const auto registered = config->register_schema(config->user,StringView(ConfigId),1,
        {reinterpret_cast<const uint8_t*>(ConfigSchema.data()),ConfigSchema.size()},&schema);
    if (!Succeeded(registered)) return registered;
    c.settings.Bind(api,config,ConfigId,1);
    if (const auto value = ReadScale(*config)) c.requested = *value;
    else Warn(c,"settings.read_failed","Could not read the saved distance. Using the default 3x.");
    return Ok();
}

// Kismet calls borrow null-terminated FString inputs for one synchronous Game call.
struct StringInput {
    const wchar_t* data;
    int32_t count, capacity;
    explicit StringInput(const std::wstring& s) : data(s.c_str()), count(static_cast<int32_t>(s.size()+1)), capacity(count) {}
};
struct ReadParams { StringInput name; float value; };
struct CommandParams { uintptr_t world_context; StringInput command; uintptr_t specific_player; };
static_assert(sizeof(wchar_t) == 2 && sizeof(ReadParams) == 24 && offsetof(ReadParams,value) == 16);
static_assert(sizeof(CommandParams) == 32 && offsetof(CommandParams,specific_player) == 24);

struct Renderer {
    const AnomalyUe5ProcessEventServiceV1* events{};
    Handle library{}, getter{}, execute{};
    uintptr_t world_context{};

    bool Bind(Host host) {
        const auto* objects = Service<AnomalyUe5ObjectsServiceV1>(host, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        const auto* player = Service<AnomalyNtePlayerServiceV1>(host, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        events = Service<AnomalyUe5ProcessEventServiceV1>(host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        if (!objects || !objects->find_exact || !player || !player->get_object_handles || !events || !events->invoke) return false;
        Handle controller{};
        const auto find = [&](std::string_view path, Handle& handle) {
            return Succeeded(objects->find_exact(objects->user,StringView(path),&handle)) && handle.id;
        };
        // A controller can still have a level while it possesses no pawn.
        // Both return a world context for this Game callback only.
        const auto context = [&](std::string_view path) {
            Handle function{};
            return find(path,function) &&
                Succeeded(events->invoke(events->user,controller,function,&world_context,sizeof(world_context))) &&
                world_context != 0;
        };
        return Succeeded(player->get_object_handles(player->user,nullptr,&controller)) && controller.id &&
            (context("/Script/Engine.Controller.K2_GetPawn") || context("/Script/Engine.Actor.GetLevel")) &&
            find("/Script/Engine.Default__KismetSystemLibrary",library) &&
            find("/Script/Engine.KismetSystemLibrary.GetConsoleVariableFloatValue",getter) &&
            find("/Script/Engine.KismetSystemLibrary.ExecuteConsoleCommand",execute);
    }
    std::optional<float> Read(const Setting& setting) const {
        const std::wstring name(setting.name.begin(),setting.name.end());
        ReadParams args{StringInput(name),0};
        if (!Succeeded(events->invoke(events->user,library,getter,&args,sizeof(args))) ||
            !std::isfinite(args.value) || args.value < 0) return {};
        return args.value;
    }
    bool Write(const Setting& setting, float value) const {
        char buffer[48];
        const auto number = std::to_chars(buffer,buffer+sizeof(buffer),value);
        if (number.ec != std::errc{}) return false;
        std::wstring text(setting.name.begin(),setting.name.end());
        text += L' ';
        text.append(buffer,number.ptr);
        CommandParams args{world_context,StringInput(text),0};
        return Succeeded(events->invoke(events->user,library,execute,&args,sizeof(args)));
    }
};

bool Apply(Context& c, const Renderer& renderer, Setting& setting, float scale) {
    const auto current = renderer.Read(setting);
    if (current) {
        const auto base = setting.original.value_or(*current);
        const float target = base * scale;
        if (Matches(*current,target)) {
            if (setting.original) setting.target = *current;
            return true;
        }
        if (renderer.Write(setting,target)) {
            // Keep the first baseline through clamped or unreadable writes and retries.
            const bool first = !setting.original;
            setting.original = base;
            const auto actual = renderer.Read(setting);
            if (first || !actual || *actual != *current) setting.target = actual.value_or(target);
            if (first && actual && *actual != *current) {
                const auto before = std::to_string(base);
                const auto after = std::to_string(*actual);
                const std::array<std::string_view,3> args{setting.name,before,after};
                const auto message = c.localizer.Format("distance.applied","Changed {0} from {1} to {2}",args);
                c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_INFO,StringView(message));
            }
            if (actual && Matches(*actual,target)) return true;
        }
    }
    const std::array args{setting.name};
    const auto message = c.localizer.Format("distance.unconfirmed","Could not confirm the render setting for {0}",args);
    c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,StringView(message));
    return false;
}

void ANOMALY_CALL Update(void* raw, double) noexcept {
    auto& c = *static_cast<Context*>(raw);
    const int requested = c.requested.load();
    if (std::abs(c.confirmed.load()) == requested || Clock::now() < c.next_check) return;
    c.next_check = Clock::now()+std::chrono::seconds(1);
    try {
        Renderer renderer;
        if (!renderer.Bind(c.host)) return;
        const float scale = requested / 10.0f;
        const bool distance = Apply(c,renderer,c.distance,scale);
        const bool radius = Apply(c,renderer,c.screen_radius,1.0f / scale);
        c.confirmed = distance && radius ? requested : -requested;
        c.next_check = Clock::now()+std::chrono::milliseconds(100);
    } catch (...) { c.confirmed = -requested; }
}

AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!c.distance.NeedsRestore() && !c.screen_radius.NeedsRestore()) return Ok();
    // No game resources depend on this DLL. A missing world must not prevent
    // Stop from flushing settings and releasing the window.
    try {
        Renderer renderer;
        if (!renderer.Bind(c.host)) {
            Warn(c,"settings.no_world","No game context available to restore light settings.");
            return Ok();
        }
        for (Setting* setting : {&c.screen_radius,&c.distance}) {
            if (!setting->NeedsRestore()) continue;
            const auto current = renderer.Read(*setting);
            // Leave subsequent changes from other owners alone.
            if (current && !Matches(*current,setting->target)) continue;
            if (current && renderer.Write(*setting,*setting->original)) {
                const auto restored = renderer.Read(*setting);
                if (restored && Matches(*restored,*setting->original)) continue;
            }
            const std::array args{setting->name};
            const auto message = c.localizer.Format("distance.restore_failed","Could not confirm restoration of {0}",args);
            c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,StringView(message));
        }
    } catch (...) {
        Warn(c,"settings.cleanup_failed","Could not restore all light settings during shutdown.");
    }
    return Ok();
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* api, void** output) noexcept {
    if (!output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(api);
        c->core = Service<AnomalyCoreServiceV1>(c->host,ANOMALY_CORE_SERVICE_V1_ID);
        c->lifecycle = Service<AnomalyGameLifecycleServiceV1>(c->host,ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->windows = Service<AnomalyWindowServiceV1>(c->host,ANOMALY_WINDOW_SERVICE_V1_ID);
        if (!c->core || !c->core->log || !c->lifecycle || !c->lifecycle->register_stop_cleanup ||
            !c->lifecycle->unregister_stop_cleanup || !c->windows || !c->windows->register_window ||
            !c->windows->begin || !c->windows->end || !c->windows->release_window)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        const auto settings = LoadSettings(*c,api);
        if (!Succeeded(settings)) return settings;
        *output = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        const auto registered = c.lifecycle->register_stop_cleanup(c.lifecycle->user,Cleanup,raw,&c.cleanup);
        if (!Succeeded(registered)) return registered;
        AnomalyWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("light-distance-main");
        const auto title = c.localizer.Text("window.title","Light Draw Distance");
        spec.title = StringView(title);
        spec.initial_width = 420;
        spec.initial_height = 270;
        spec.minimum_width = 320;
        spec.minimum_height = 235;
        spec.default_open = 1;
        return c.windows->register_window(c.windows->user,&spec,&c.window);
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw,uint32_t) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!c.settings.Flush())
        Warn(c,"settings.save_failed","Could not save the latest light distance setting.");
    if (c.window.id) {
        const auto result = c.windows->release_window(c.windows->user,c.window);
        if (!Succeeded(result) && result.code != ANOMALY_STATUS_V1_NOT_FOUND) return result;
        c.window = {};
    }
    return Ok();
}
void ANOMALY_CALL Unload(void* raw) noexcept {
    std::unique_ptr<Context> c(static_cast<Context*>(raw));
    if (c && c->cleanup.id) c->lifecycle->unregister_stop_cleanup(c->lifecycle->user,c->cleanup);
}

void DrawSettings(Context& c, const AnomalyUiServiceV1& ui) {
    const int previous = c.requested.load();
    int requested = previous;
    float scale = requested / 10.0f;
    const auto label = c.localizer.Text("settings.scale","Distance (x)");
    if (ui.slider_float(ui.user,StringView(label),&scale,1.0f,10.0f) && std::isfinite(scale))
        requested = static_cast<int>(std::lround(std::clamp(scale,1.0f,10.0f)*10));

    const std::array presets{10,20,DefaultScaleTenths,50};
    const std::array labels{
        c.localizer.Text("settings.original","1x"),
        c.localizer.Text("settings.double","2x"),
        c.localizer.Text("settings.default","3x"),
        c.localizer.Text("settings.far","5x")};
    const bool styled = ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected)
        && ui.button_selected;
    AnomalyUiLayoutMetricsV1 layout{sizeof(layout)};
    size_t columns = presets.size();
    float width = 0;
    const bool measured = ui.struct_size >= offsetof(AnomalyUiServiceV1,get_layout_metrics)+sizeof(ui.get_layout_metrics)
        && ui.get_layout_metrics && ui.get_layout_metrics(ui.user,&layout);
    if (measured) {
        // Keep each label on one line even when the host increases the UI scale.
        const float minimum = 2 * layout.frame_padding_x + 1.35f * layout.font_size;
        if (layout.available_width < 4 * minimum + 3 * layout.item_spacing_x) columns = 2;
        const float gap = layout.item_spacing_x;
        width = std::max(1.0f,std::floor((layout.available_width+gap) / static_cast<float>(columns) - gap));
    }
    for (size_t i = 0; i < presets.size(); ++i) {
        if (i % columns) ui.same_line(ui.user,0,-1);
        const auto text = StringView(labels[i]);
        const bool pressed = styled ? ui.button_selected(ui.user,text,width,layout.frame_height,requested == presets[i],1)
                                    : ui.button(ui.user,text,width,layout.frame_height);
        if (pressed) requested = presets[i];
    }
    if (requested != previous) {
        c.requested = requested;
        c.settings.Queue(std::string(ConfigPrefix)+std::to_string(requested)+"}");
    }
    ui.separator(ui.user);
    const int confirmed = c.confirmed.load();
    if (confirmed == requested) {
        const auto ratio = std::to_string(confirmed/10)+"."+std::to_string(confirmed%10);
        const std::array<std::string_view,1> args{ratio};
        std::string status;
        if (confirmed == 10) status = c.localizer.Format("settings.applied_original","Applied {0}x (original)",args);
        else if (confirmed == DefaultScaleTenths) status = c.localizer.Format("settings.applied_default","Applied {0}x (default)",args);
        else status = c.localizer.Format("settings.applied","Applied {0}x",args);
        ui.text(ui.user,StringView(status));
        const auto short_range = std::to_string(6*confirmed);
        const auto long_range = std::to_string(8*confirmed);
        const std::array<std::string_view,2> ranges{short_range,long_range};
        ui.text(ui.user,StringView(c.localizer.Format("settings.range",
            "Limits: 60 m to {0} m, 80 m to {1} m",ranges)));
    } else if (confirmed == -requested) {
        ui.text(ui.user,StringView(c.localizer.Text("settings.failed","Some settings were not confirmed")));
        if (ui.button(ui.user,StringView(c.localizer.Text("settings.retry","Retry")),0,0)) c.confirmed = 0;
    } else {
        ui.text(ui.user,StringView(c.localizer.Text("settings.pending","Waiting for the game")));
    }
    if (!measured || !ui.get_layout_metrics(ui.user,&layout) || layout.available_height >= layout.font_size)
        ui.text(ui.user,StringView(c.localizer.Text("settings.hint","Longer distances can increase GPU load")));
}

void ANOMALY_CALL Draw(void* raw, const AnomalyUiServiceV1* ui) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (!c.window.id || !ui || ui->struct_size < offsetof(AnomalyUiServiceV1,same_line)+sizeof(ui->same_line)
        || !ui->text || !ui->slider_float || !ui->button || !ui->separator || !ui->same_line) return;
    int32_t visible{};
    if (!Succeeded(c.windows->begin(c.windows->user,c.window,0,&visible))) return;
    try {
        if (visible) DrawSettings(c,*ui);
    } catch (...) {}
    c.windows->end(c.windows->user,c.window);
}
} // namespace light_distance

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* out) {
    using namespace light_distance;
    if (!out || out->struct_size < sizeof(*out)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *out = {sizeof(*out),ANOMALY_PLUGIN_API_V1_MAJOR,ANOMALY_PLUGIN_API_V1_MINOR,
        StringView("anomaly.light-distance"),StringView("Light Draw Distance"),StringView("Anomaly"),
        StringView("1.0.0"),Load,Start,Stop,Unload,Update,Draw};
    return Ok();
}
