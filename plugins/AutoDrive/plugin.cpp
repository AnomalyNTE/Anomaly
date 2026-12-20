#include "vehicle.hpp"
#include <anomaly/sdk/localization.hpp>
#include <nlohmann/json.hpp>
#include <chrono>
#include <memory>

namespace {
using namespace auto_drive;
using namespace anomaly::sdk;
using Json = nlohmann::json;

struct Context;
struct Binding {
    Context* context{};
    std::string_view name;
    Handle handle{};
};

struct Recording {
    using Clock = std::chrono::steady_clock;
    using Row = std::array<double, 10>;
    static constexpr size_t capacity = 60000;
    std::vector<Row> rows;
    Clock::time_point start{};
    uint64_t run{};
    bool truncated{};

    void Clear() {
        rows.clear();
        truncated = false;
    }

    void Record(const Sample& sample, const Inputs& inputs, double elapsed) {
        const auto& p = sample.position;
        if (!rows.empty()) {
            const auto& last = rows.back();
            // While a video frame settles there can be several updates with
            // identical physics poses. Reject sub-millimetre jitter too.
            if (std::hypot(p[0]-last[0], p[1]-last[1], p[2]-last[2]) < 0.01) return;
        }
        if (rows.size() == capacity) {
            truncated = true;
            return;
        }
        const double ms = rows.empty() ? 0 :
            std::chrono::duration<double, std::milli>(Clock::now() - start).count();
        rows.push_back({p[0], p[1], p[2], sample.rotation[1], sample.speed_kmh, inputs.progress_cm,
                        ms, elapsed, inputs.error_cm, inputs.vertical_cm});
    }

    void Begin(const Sample& sample, const Inputs& inputs) {
        rows.reserve(capacity);
        Clear();
        ++run;
        start = Clock::now();
        Record(sample, inputs, 0);
    }

    Json Page(const Json& args, bool active) const {
        const size_t offset = std::min(rows.size(), args.value("offset", size_t{}));
        const size_t count = std::clamp<size_t>(args.value("limit", size_t{256}), 1, 256);
        const size_t end = std::min(rows.size(), offset + count);
        Json page = Json::array();
        for (size_t i = offset; i < end; ++i) page.push_back(rows[i]);
        return {{"columns", {"x_cm","y_cm","z_cm","yaw_deg","speed_kmh","progress_cm",
                             "realtime_ms","elapsed_s","error_cm","vertical_cm"}},
                {"run_id",run}, {"active",active}, {"offset",offset}, {"total",rows.size()},
                {"truncated",truncated}, {"next_offset",end < rows.size() ? Json(end) : Json(nullptr)},
                {"rows",std::move(page)}};
    }
};

// The MCP tools, update and stop cleanup all run on Game. Routes are transient
// shot instructions, tied to one world and never replayed on plugin reload.
struct Context {
    Vehicle car;
    Guidance guidance;
    Recording recording;
    Localizer localizer;
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyInputServiceV1* input{};
    const AnomalyMcpServiceV1* mcp{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    std::array<Binding, 5> tools{};
    Handle cleanup{}, world{}, controlled{};
    size_t count{};
    bool loop{}, push{}, braking{};
    double speed_limit{}, elapsed{}, timeout{};
    const char* reason{"idle"};
    Inputs inputs{};

    Handle World() const {
        AnomalyNteSessionSnapshotV1 snapshot{sizeof(snapshot)};
        if (session->snapshot(session->user, &snapshot).code ||
            snapshot.state != ANOMALY_NTE_SESSION_V1_WORLD_READY) return {};
        return snapshot.world;
    }

    bool Manual() const {
        AnomalyInputSnapshotV1 keys{sizeof(keys)};
        if (input->snapshot(input->user, &keys).code) return true;
        for (const unsigned key : {'W','A','S','D',' ', '\x1b'})
            if (keys.keys[key / 8] & (1u << (key % 8))) return true;
        return false;
    }

    bool Release(const char* why) {
        reason = why;
        braking = false;
        inputs = {};
        if (controlled.id && !car.Clear(controlled)) {
            reason = "release_failed";
            return false;
        }
        controlled = {};
        return true;
    }
};

bool OffRoute(const Sample& sample, const Inputs& inputs) {
    return inputs.error_cm > 900 || std::abs(inputs.vertical_cm) > 400 ||
           std::abs(inputs.heading_error_degrees) > 85 || std::abs(sample.rotation[2]) > 65;
}

void Tick(Context& c, double seconds) {
    if (!c.controlled.id && c.recording.rows.empty()) return;
    const bool same_world = Same(c.World(), c.world);
    if (!same_world) c.recording.Clear();
    if (!c.controlled.id) return;
    if (c.reason == std::string_view("release_failed")) return;
    if (c.Manual()) { c.Release("manual"); return; }
    Sample sample;
    if (!same_world || !c.car.Observe(sample) ||
        !Same(sample.movement.handle, c.controlled)) {
        c.Release("vehicle_changed");
        return;
    }
    c.elapsed += std::max(0.0, seconds);
    c.inputs = c.guidance.Step(sample.position, sample.rotation[1], sample.speed_kmh);
    c.recording.Record(sample, c.inputs, c.elapsed);
    if (!c.braking) {
        if (OffRoute(sample, c.inputs)) { c.reason = "off_route"; c.braking = true; }
        else if (c.elapsed >= c.timeout) { c.reason = "timeout"; c.braking = true; }
        else if (c.inputs.finished) { c.Release("finished"); return; }
    }
    if (c.braking) {
        if (std::abs(sample.speed_kmh) < 1) { c.Release(c.reason); return; }
        c.inputs.target_kmh = 0;
        c.inputs.throttle = c.inputs.steering = 0;
        c.inputs.brake = 1;
    }
    if (!c.car.Apply(sample.movement, c.inputs)) c.Release("input_failed");
}

void ANOMALY_CALL Update(void* raw, double seconds) noexcept {
    if (!raw) return;
    auto& c = *static_cast<Context*>(raw);
    try { Tick(c, seconds); }
    catch (...) { c.Release("update_failed"); }
}

Json Status(Context& c, Handle world, const Sample& sample) {
    const bool ready = c.count && Same(world, c.world);
    const bool active = c.controlled.id != 0;
    Json result{
        {"active", active}, {"braking", c.braking}, {"reason", c.reason},
        {"world_ready", world.id != 0}, {"route_ready", ready}, {"points", c.count},
        {"loop", c.loop}, {"push", c.push}, {"length_cm", c.guidance.Length()}, {"speed_limit_kmh", c.speed_limit},
        {"elapsed_seconds", c.elapsed}, {"timeout_seconds", c.timeout},
        {"local_world", world.id && c.car.local_world}, {"vehicle", bool(sample.movement)},
        {"unavailable", c.car.unavailable ? c.car.unavailable : ""},
        {"throttle", c.inputs.throttle}, {"brake", c.inputs.brake}, {"steering", c.inputs.steering}
    };
    if (sample.movement) {
        result["position"] = sample.position;
        result["rotation"] = sample.rotation;
        result["yaw"] = sample.rotation[1];
        result["speed_kmh"] = sample.speed_kmh;
        if (ready) {
            Inputs preview = c.inputs;
            if (!active) {
                c.guidance.Reset();
                preview = c.guidance.Step(sample.position, sample.rotation[1], sample.speed_kmh);
            }
            result["target_kmh"] = preview.target_kmh;
            result["error_cm"] = preview.error_cm;
            result["vertical_cm"] = preview.vertical_cm;
            result["heading_error_degrees"] = preview.heading_error_degrees;
            result["progress_cm"] = preview.progress_cm;
            result["on_route"] = !OffRoute(sample, preview);
        }
    }
    return result;
}

std::string Execute(Context& c, std::string_view action, const Json& args, Handle world, const Sample& sample) {
    if (action == "status") return {};
    if (action == "stop") {
        if (c.controlled.id) {
            if (!args.value("release", false) && sample.movement &&
                Same(sample.movement.handle, c.controlled) && std::abs(sample.speed_kmh) >= 1) {
                c.braking = true;
                c.reason = "stopped";
            } else if (!c.Release("released"))
                return c.localizer.Text("error.release", "Could not release controls. Take over manually");
        }
        return {};
    }
    if (c.controlled.id) return c.localizer.Text("error.busy", "Stop driving first");
    if (!world.id) return c.localizer.Text("error.route", "Set a route in the current world first");
    const auto invalid = [&] { return c.localizer.Text("error.invalid", "Check route points, speed and timeout"); };
    if (action == "set_route") {
        const auto& items = args.at("points");
        const auto speed = args.value("speed_kmh", 90.);
        const auto loop = args.value("loop", false);
        const auto push = args.value("push", false);
        if (!items.is_array() || items.size() < 2 || items.size() > 2048 || speed < 10 || speed > 260)
            return invalid();
        std::vector<Point> points;
        points.reserve(items.size());
        for (const auto& point : items) {
            if (!point.is_array() || point.size() != 3) return invalid();
            points.push_back(point.get<Point>());
        }
        Guidance route;
        if (!route.Set(std::move(points), loop, speed, push)) return invalid();
        c.guidance = std::move(route);
        c.recording.Clear();
        c.count = items.size();
        c.loop = loop;
        c.push = push;
        c.speed_limit = speed;
        c.world = world;
        c.reason = "ready";
        c.elapsed = c.timeout = 0;
        return {};
    }
    const double timeout = args.value("timeout_seconds", 180.);
    if (timeout < 1 || timeout > 600) return invalid();
    if (!c.count || !Same(c.world, world))
        return c.localizer.Text("error.route", "Set a route in the current world first");
    if (c.car.unavailable) return c.localizer.Text("error.api", "Vehicle API mismatch, check unavailable");
    if (!c.car.local_world) return c.localizer.Text("error.world", "A verified solo world is required");
    if (!sample.movement) return c.localizer.Text("error.vehicle", "Drive a local car near the route first");
    if (c.Manual()) return c.localizer.Text("error.manual", "Release the driving keys first");
    c.guidance.Reset();
    const auto preview = c.guidance.Step(sample.position, sample.rotation[1], sample.speed_kmh);
    if (OffRoute(sample, preview))
        return c.localizer.Text("error.direction", "Align the car with the route and check its orientation");
    c.recording.Begin(sample, preview);
    c.inputs = preview;
    c.elapsed = 0;
    c.timeout = timeout;
    c.controlled = sample.movement.handle;
    c.reason = "driving";
    return {};
}

void ANOMALY_CALL Mcp(void* raw, Handle request, AnomalyStringViewV1 bytes) noexcept {
    const auto& binding = *static_cast<Binding*>(raw);
    auto& c = *binding.context;
    try {
        const auto args = Json::parse(bytes.data, bytes.data + bytes.size);
        const Handle world = c.World();
        Sample sample;
        if (world.id && binding.name != "telemetry") c.car.Observe(sample);
        int32_t active{};
        if (c.mcp->request_active(c.mcp->user, request, &active).code || !active) return;
        Json data;
        if (binding.name == "telemetry") {
            if (!Same(world, c.world)) c.recording.Clear();
            data = c.recording.Page(args, c.controlled.id != 0);
        } else {
            const auto error = Execute(c, binding.name, args, world, sample);
            data = Status(c, world, sample);
            if (!error.empty()) data["error"] = error;
        }
        const auto response = Json{{"content", Json::array({{{"type","text"},{"text",data.dump()}}})},
                                   {"structuredContent",data},{"isError",data.contains("error")}}.dump();
        c.mcp->complete(c.mcp->user, request, StringView(response));
    } catch (...) {
        try {
            const auto error = c.localizer.Text("error.invalid", "Check route points, speed and timeout");
            const auto response = Json{{"content", Json::array({{{"type","text"},{"text",error}}})},
                                       {"isError",true}}.dump();
            c.mcp->complete(c.mcp->user, request, StringView(response));
        } catch (...) {
            c.mcp->complete(c.mcp->user, request, StringView(R"({"isError":true,"content":[]})"));
        }
    }
}

AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    try {
        if (static_cast<Context*>(raw)->Release("unloaded")) return Ok();
    } catch (...) {}
    return {ANOMALY_STATUS_V1_FAILED};
}

template<class T>
const T* Table(Host host, const char* id) {
    const T* service = host.Query<T>(id).get();
    return service && service->struct_size >= sizeof(T) ? service : nullptr;
}

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** output) noexcept {
    if (!host || !output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = nullptr;
    try {
        const Host api(host);
        auto c = std::make_unique<Context>();
        c->localizer = Localizer(host);
        c->mcp = Table<AnomalyMcpServiceV1>(api, ANOMALY_MCP_SERVICE_V1_ID);
        c->lifecycle = Table<AnomalyGameLifecycleServiceV1>(api, ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->session = Table<AnomalyNteSessionServiceV1>(api, ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        c->input = Table<AnomalyInputServiceV1>(api, ANOMALY_INPUT_SERVICE_V1_ID);
        c->car.player = Table<AnomalyNtePlayerServiceV1>(api, ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        auto& engine = c->car.engine;
        engine.core = Table<AnomalyCoreServiceV1>(api, ANOMALY_CORE_SERVICE_V1_ID);
        engine.names = Table<AnomalyUe5NamesServiceV1>(api, ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        engine.objects = Table<AnomalyUe5ObjectsServiceV1>(api, ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        engine.events = Table<AnomalyUe5ProcessEventServiceV1>(api, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        if (!c->mcp || !c->lifecycle || !c->session || !c->input || !c->car.player ||
            !engine.core || !engine.names || !engine.objects || !engine.objects->generation ||
            !engine.events || !engine.events->invoke)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        const auto profile = LoadProfile(api, "compatibility.profile.json",
            {"nte", "HTGame.exe", ".text", "anomaly-auto-drive-v1"});
        if (!profile) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->car.outer = profile.value().Value("ObjectOuter", 512);
        engine.ResolveProfile(host, profile.value());
        *output = c.release();
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    try {
        const auto cleanup = c.lifecycle->register_stop_cleanup(c.lifecycle->user, Cleanup, &c, &c.cleanup);
        if (!Succeeded(cleanup)) return cleanup;
        size_t index = 0;
        const auto add = [&](const char* name, const std::string& title, const std::string& help,
                             Json fields, const Json& required) {
            auto& tool = c.tools.at(index++);
            tool = {&c, name};
            const auto schema = Json{{"type","object"},{"additionalProperties",false},
                                     {"properties",fields},{"required",required}}.dump();
            AnomalyMcpToolSpecV1 spec{sizeof(spec)};
            spec.domain = ANOMALY_MCP_DOMAIN_V1_GAME;
            spec.flags = (tool.name == "status" || tool.name == "telemetry")
                ? ANOMALY_MCP_TOOL_V1_READ_ONLY : ANOMALY_MCP_TOOL_V1_NONE;
            spec.name = StringView(name);
            spec.title = StringView(title);
            spec.description = StringView(help);
            spec.input_schema = StringView(schema);
            return Succeeded(c.mcp->register_tool(c.mcp->user, &spec, Mcp, &tool, &tool.handle));
        };
        const Json point = {{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"}}}};
        if (!add("status", c.localizer.Text("mcp.status", "Driving status"),
                 c.localizer.Text("mcp.status_help", "Get vehicle pose, speed, driving commands and route progress in world centimeters"),
                 Json::object(), Json::array()) ||
            !add("telemetry", c.localizer.Text("mcp.telemetry", "Driving telemetry"),
                 c.localizer.Text("mcp.telemetry_help", "Page through up to 60000 distinct positions from the latest drive. Times are monotonic real milliseconds and plugin elapsed seconds since start. A new route, drive or world clears the recording"),
                 {{"offset",{{"type","integer"},{"minimum",0},{"maximum",Recording::capacity}}},
                  {"limit",{{"type","integer"},{"minimum",1},{"maximum",256}}}}, Json::array()) ||
            !add("set_route", c.localizer.Text("mcp.route", "Set driving route"),
                 c.localizer.Text("mcp.route_help", "Supply temporary world points in cm and a speed limit in km/h. Loop until stopped or timed out. Set push=true for faster corners and later braking in high-performance cars"),
                 {{"points",{{"type","array"},{"items",point},{"minItems",2},{"maxItems",2048}}},
                  {"push",{{"type","boolean"}}},
                  {"loop",{{"type","boolean"}}},{"speed_kmh",{{"type","number"},{"minimum",10},{"maximum",260}}}},
                 Json::array({"points"})) ||
            !add("start", c.localizer.Text("mcp.start", "Start driving"),
                 c.localizer.Text("mcp.start_help", "Drive from the closest segment in the local driver's car. Face forward. Press WASD, Space or Esc to take over"),
                 {{"timeout_seconds",{{"type","number"},{"minimum",1},{"maximum",600}}}}, Json::array()) ||
            !add("stop", c.localizer.Text("mcp.stop", "Stop driving"),
                 c.localizer.Text("mcp.stop_help", "Brake to a stop or pass release=true for immediate manual control"),
                 {{"release",{{"type","boolean"}}}}, Json::array()))
            return {ANOMALY_STATUS_V1_FAILED};
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

AnomalyStatusV1 ANOMALY_CALL Stop(void* raw, uint32_t) noexcept {
    if (!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    try {
        for (auto& tool : c.tools) {
            if (tool.handle.id) c.mcp->release_tool(c.mcp->user, tool.handle);
            tool.handle = {};
        }
        if (c.cleanup.id) c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.cleanup);
        c.cleanup = {};
        return Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

void ANOMALY_CALL Unload(void* raw) noexcept { delete static_cast<Context*>(raw); }
} // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* output) noexcept {
    if (!output || output->struct_size < sizeof(*output)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output = {sizeof(*output), 1, 0, StringView("anomaly.auto-drive"), StringView("AutoDrive"),
               StringView("Anomaly"), StringView("1.0.0"), Load, Start, Stop, Unload, Update, nullptr, nullptr};
    return Ok();
}
