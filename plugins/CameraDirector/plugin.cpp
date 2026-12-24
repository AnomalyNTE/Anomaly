#include <Windows.h>
#include "engine.hpp"
#include "route_settings.hpp"
#include "camera_video.hpp"
#include "route_files.hpp"
#include <anomaly/plugin_capture_picker.hpp>
#include "creative_client.hpp"
#include <anomaly/sdk/camera_control.hpp>
#include <anomaly/sdk/config_save_queue.hpp>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <cstdio>

namespace {
using namespace camera_director;
using namespace anomaly::sdk;
using camera_capture::FilePicker;
using Json=nlohmann::json;
constexpr std::uint32_t kCameraPriority = 5;
constexpr std::string_view ConfigId="camera-director";
struct View {
    std::uint32_t maximum_render_width{2048},maximum_render_height{2048};
    Handle world_handle{};
    Settings settings;
    std::uint64_t revision{};
    bool ready{},camera_valid{},active{},paused{},busy{},creative_available{},building{},file_busy{};
    double time{};
    CameraKeyframe camera;
    std::string world,error,message,arming;
    Json creative;
    std::shared_ptr<const CameraVideoSnapshot> video;
};
enum class Follow { None, PlayerCamera, Vehicle, TrackVehicle };
CameraKeyframe AimAtVehicle(CameraKeyframe key,const Vector& vehicle) {
    const double dx=vehicle[0]-key.position[0],dy=vehicle[1]-key.position[1];
    const double dz=vehicle[2]+60.0-key.position[2]; // Aim 60 cm above the vehicle origin.
    constexpr double degrees=180.0/std::numbers::pi;
    key.rotation[0]+=std::atan2(dz,std::hypot(dx,dy))*degrees;
    key.rotation[1]+=std::atan2(dy,dx)*degrees;
    return key;
}
struct Context;
struct Binding { Context* context{}; std::string name; Handle handle{}; };
struct Context {
    const AnomalyHostApiV1* host{};
    Localizer localizer;
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyUe5StreamingSourceServiceV1* streaming{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyWindowServiceV1* windows{};
    const AnomalyMcpServiceV1* mcp{};
    const AnomalyConfigServiceV1* config{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyIpcServiceV1* render_ipc{};
    Handle render_endpoint{},render_call{};
    std::atomic_bool render_pending{};
    Handle cleanup{},window{},schema{};
    ConfigSaveQueue saves;
    bool writable{},running{},ready{},prepared{},camera_valid{},creative_available{},acquired{},building{},releasing{};
    std::unique_ptr<Engine> engine;
    CameraVideoCapture video;
    RouteFiles files;
    FilePicker picker;
    CreativeClient creative;
    anomaly::sdk::CameraControl camera_control;
    Json creative_status;
    Settings settings;
    std::uint64_t revision{},file_id{},build_total{},build_visible{},next_ipc{},stream_at{};
    std::string world_path,error,message,arming;
    Handle world{},pawn{},controller{},saved_target{};
    LiveItem preview;
    CameraKeyframe camera;
    CameraPath active_path;
    bool active{},paused{};
    Follow follow{};
    double time{},elapsed{},armed_time{};
    ULONGLONG clock{};
    std::atomic<std::shared_ptr<const View>> view;
    std::mutex commands_mutex;
    std::deque<Json> commands;
    std::deque<Binding> bindings;
    struct FileCall { Handle request{}; std::uint64_t id{}; bool importing{}; std::optional<RouteOrigin> anchor; } file_call;
    struct Render {
        std::uint64_t revision{~std::uint64_t{}};
        Settings settings;
        std::size_t selected{};
        struct Number { std::array<char,64> buffer{}; double last{std::numeric_limits<double>::quiet_NaN()}; };
        std::map<std::string,Number,std::less<>> numbers;
        std::array<char,4097> route_path{},video_path{};
        double scrub{};
        bool delete_pending{};
    } render;
};
std::string Text(Context& c,const char* key,const char* fallback) { return c.localizer.Text(key,fallback); }
void Warning(Context& c,std::string_view message) noexcept {
    try {if(c.core && c.core->log) c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,StringView(message));} catch(...) {}
}
void Require(bool condition,Context& c,const char* key,const char* fallback) {
    if(!condition) throw std::runtime_error(Text(c,key,fallback));
}
std::string OperationError(Context& c,std::string_view detail) {
    const std::array args{detail}; return c.localizer.Format("error.operation","Camera operation failed: {0}",args);
}
bool Busy(const Context& c) { return c.active || c.video.Busy() || !c.arming.empty() || c.building || c.releasing; }
RouteOrigin CameraOrigin(const Context& c) { return {c.camera.position,c.camera.rotation[1],c.world_path}; }
void Save(Context& c) {
    ++c.revision;
    Require(c.writable && c.saves.Queue(EncodeSettings(c.settings).dump()),c,"error.config","Camera settings could not be queued for saving");
}
void Complete(Context& c,Handle request,const Json& data,bool error=false) {
    if(!request.id || !c.mcp) return;
    const auto result=Json{{"content",Json::array({{{"type","text"},{"text",data.dump()}}})},
        {"structuredContent",data},{"isError",error}}.dump();
    c.mcp->complete(c.mcp->user,request,StringView(result));
}
Json Status(Context& c) {
    const auto video=c.video.State();
    return {{"ready",c.ready},{"world",c.world_path},{"revision",c.revision},
        {"route",EncodeRouteDocument(c.settings.route)},{"video_settings",EncodeCameraVideoSettings(c.settings.video)},
        {"camera",{{"valid",c.camera_valid},{"position",c.camera.position},{"rotation",c.camera.rotation},{"fov",c.camera.fov}}},
        {"active",c.active},{"paused",c.paused},{"time",c.time},{"arming",c.arming},{"busy",Busy(c)},
        {"file_busy",c.files.Busy()},{"route_file",c.settings.route_file},
        {"capture_limits",{{"width",c.video.MaximumWidth()},{"height",c.video.MaximumHeight()}}},
        {"creative",c.creative_status},{"creative_available",c.creative_available},{"building",c.building},
        {"build_visible",c.build_visible},{"build_total",c.build_total},
        {"video",{{"state",video->state},{"frames",video->frames},{"total",video->total},{"path",video->path},
            {"error",video->error},{"route_time",video->route_time},{"render_width",video->render_width},{"render_height",video->render_height},
            {"settled",video->settled},{"settle_total",video->settle_total},{"time_sync",video->time_sync},{"game_seconds",video->game_seconds},
            {"game_step_frames",video->game_step_frames},{"time_restored",video->time_restored}}},{"error",c.error},{"message",c.message}};
}
void Publish(Context& c) {
    auto view=std::make_shared<View>(); view->settings=c.settings; view->revision=c.revision;
    view->maximum_render_width=c.video.MaximumWidth();view->maximum_render_height=c.video.MaximumHeight();
    view->world_handle=c.world;
    view->ready=c.ready; view->camera_valid=c.camera_valid; view->camera=c.camera; view->world=c.world_path;
    view->active=c.active; view->paused=c.paused; view->time=c.time; view->busy=Busy(c); view->arming=c.arming;
    view->creative_available=c.creative_available; view->creative=c.creative_status; view->building=c.building;
    view->error=c.error; view->message=c.message; view->video=c.video.State(); view->file_busy=c.files.Busy();
    c.view.store(std::move(view));
}
// Render-affinity IPC posts through the host Dispatcher even while all UI is
// hidden. One pending call bounds the queue; Scope owns both endpoint and call.
AnomalyIpcEndpointSelectorV1 RenderSelector() {
    AnomalyIpcEndpointSelectorV1 selector{sizeof(selector)};
    selector.endpoint_id=StringView("anomaly.camera-director.render");selector.major_version=1;
    // SHA-256 of the empty request/response byte sequence.
    constexpr std::uint8_t schema[]{0xe3,0xb0,0xc4,0x42,0x98,0xfc,0x1c,0x14,0x9a,0xfb,0xf4,0xc8,0x99,0x6f,0xb9,0x24,
        0x27,0xae,0x41,0xe4,0x64,0x9b,0x93,0x4c,0xa4,0x95,0x99,0x1b,0x78,0x52,0xb8,0x55};
    std::copy(std::begin(schema),std::end(schema),selector.request_schema.bytes);
    selector.response_schema=selector.request_schema;
    return selector;
}
AnomalyStatusV1 ANOMALY_CALL RenderRequest(void* raw,const AnomalyIpcRequestContextV1* request,
    AnomalyByteSpanV1,AnomalyMutableByteSpanV1,std::size_t* size) noexcept {
    auto& c=*static_cast<Context*>(raw);*size=0;
    if(std::string_view(request->caller_plugin_id.data,request->caller_plugin_id.size)!="anomaly.camera-director")
        return {ANOMALY_STATUS_V1_PERMISSION_DENIED};
    try {
        const auto view=c.view.load();
        if(view) c.video.Render(*c.engine,view->world_handle,view->ready);
        return Ok();
    } catch(...) {c.video.Cancel();return {ANOMALY_STATUS_V1_FAILED};}
}
void ANOMALY_CALL RenderComplete(void* raw,Handle,AnomalyStatusV1 status,AnomalyByteSpanV1) noexcept {
    auto& c=*static_cast<Context*>(raw);
    if(status.code) c.video.Cancel();
    c.render_pending=false;
}
void RegisterRender(Context& c) {
    c.render_ipc=anomaly::sdk::Host(c.host).QuerySized<AnomalyIpcServiceV1>(ANOMALY_IPC_SERVICE_V1_ID);
    Require(c.render_ipc && c.render_ipc->register_endpoint && c.render_ipc->invoke_async && c.render_ipc->cancel && c.render_ipc->unregister_endpoint,
        c,"error.services","Required camera services are unavailable");
    AnomalyIpcEndpointDescriptorV1 endpoint{sizeof(endpoint)};
    endpoint.endpoint_id=StringView("anomaly.camera-director.render");endpoint.major_version=1;
    const auto selector=RenderSelector();endpoint.request_schema=selector.request_schema;endpoint.response_schema=selector.response_schema;
    endpoint.modes=ANOMALY_IPC_MODE_V1_ASYNC_REQUEST;endpoint.affinity=ANOMALY_IPC_AFFINITY_V1_RENDER;
    endpoint.timeout_milliseconds=15000;endpoint.maximum_request_bytes=1;endpoint.maximum_response_bytes=1;endpoint.maximum_queue_depth=2;
    Require(c.render_ipc->register_endpoint(c.render_ipc->user,&endpoint,RenderRequest,&c,&c.render_endpoint).code==0,
        c,"error.services","Required camera services are unavailable");
}
void PumpRender(Context& c) {
    if(!c.video.Busy() || c.render_pending.exchange(true)) return;
    const auto selector=RenderSelector();
    const auto status=c.render_ipc->invoke_async(c.render_ipc->user,&selector,{},RenderComplete,&c,&c.render_call);
    if(status.code) {
        c.render_pending=false;
        if(status.reserved==ANOMALY_IPC_ERROR_V1_QUEUE_FULL) return;
        Require(false,c,"error.services","Required camera services are unavailable");
    }
}
void ReleasePreview(Context& c) {
    if(c.preview.actor.id) {
        const auto current=c.engine->GetViewTarget(c.controller);
        // Another camera can have taken over since preview began. Restore only
        // the view target still owned by this plugin.
        if(Same(current,c.preview.actor)) {
            const auto target=c.engine->Resolve(c.saved_target)?c.saved_target:c.pawn;
            if(target.id) c.engine->SetViewTarget(c.controller,target);
        }
        c.engine->Destroy(c.preview); c.preview={}; c.saved_target={};
    }
}
void ReleaseCameraControl(Context& c) noexcept {
    if(c.stream_at && c.streaming) c.streaming->clear_override(c.streaming->user);
    c.stream_at=0;
    c.camera_control.Release();
}
void End(Context& c) {
    c.arming.clear(); c.active=false; c.paused=false; c.time=0; c.elapsed=0;
    if(c.engine && c.ready) ReleasePreview(c);
    if(c.acquired || c.building) c.releasing=true;
}
void PlayNow(Context& c) {
    c.active_path=ResolveRoute(c.settings.route);
    if(c.arming=="seek") { c.time=c.armed_time; c.elapsed=c.time/c.active_path.playback_rate; c.paused=true; }
    else { c.time=0; c.elapsed=0; c.paused=false; }
    c.clock=GetTickCount64(); c.active=true; c.arming.clear();
}
void VideoNow(Context& c) {
    if(c.follow==Follow::Vehicle) {
        // The live vehicle replaces any saved anchor. Arm already verified the world.
        c.active_path=c.settings.route.path;
        c.active_path.world=c.world_path;
    } else c.active_path=ResolveRoute(c.settings.route);
    c.video.Start(*c.engine,c.world,c.active_path,c.settings.video); c.arming.clear();
}
void Arm(Context& c,std::string action,double time=0) {
    Require(c.ready,c,"error.world","Wait for a playable world");
    const auto route=ResolveRoute(c.settings.route);
    Require(ValidCameraPath(route) && route.keyframes.size()>=2 && route.world==c.world_path,c,
        "error.route_world","The route needs two keyframes in the current world");
    Require(!c.video.Busy() && c.arming.empty() && !c.releasing,c,"error.busy","Finish the current camera operation first");
    if(action=="video") {
        if(c.active) End(c);
        Require(!c.files.Busy(),c,"error.file_busy","Wait for the route file operation");
    } else if(c.active && action=="play") {
        if(c.time>=CameraPathDuration(c.active_path)) { c.time=0; c.elapsed=0; }
        c.paused=false; c.clock=GetTickCount64(); return;
    }
    if(action=="seek") Require(std::isfinite(time) && time>=0 && time<=CameraPathDuration(route),c,"error.time","Time is outside the route");
    if(action=="seek" && c.active) { c.time=time; c.elapsed=time/route.playback_rate; c.paused=true; return; }
    c.error.clear(); c.message.clear(); c.arming=std::move(action); c.armed_time=time;
    c.releasing=false;
}
void BeginFile(Context& c,bool importing,std::string path,Handle request={},std::optional<RouteOrigin> anchor={},bool overwrite=false) {
    Require(!c.files.Busy() && (!importing || !Busy(c)),c,"error.busy","Finish the current camera operation first");
    const auto id=++c.file_id;
    c.files.Begin(id,importing,std::move(path),c.settings.route,overwrite);
    c.file_call={request,id,importing,std::move(anchor)};
    c.error.clear(); c.message.clear();
}
void Dispatch(Context& c,const std::string& action,const Json& args,Handle request={}) {
    if(action=="status" || action=="camera.get") { Complete(c,request,Status(c)); return; }
    if(action=="camera.set_path") {
        Require(!Busy(c) && !c.files.Busy(),c,"error.busy","Finish the current camera operation first");
        RouteDocument route;
        Require(args.contains("route")!=args.contains("path"),c,"error.arguments","Invalid camera command");
        if(args.contains("route")) route=DecodeRouteDocument(args.at("route"));
        else { route.path=DecodeCameraPath(args.at("path")); route.origin=CameraOrigin(c); }
        if(route.relative) { if(route.origin.world.empty()) route.origin.world=c.world_path; }
        else if(route.path.world.empty()) route.path.world=c.world_path;
        Require(ValidCameraPath(ResolveRoute(route)),c,"error.path","Invalid camera route");
        c.settings.route=std::move(route); Save(c);
    } else if(action=="settings") {
        Require(!Busy(c) && !c.files.Busy(),c,"error.busy","Finish the current camera operation first");
        Require(args.at("revision")==c.revision,c,"error.changed","Camera settings changed; try this edit again");
        auto settings=DecodeSettings(args.at("settings"));
        c.settings=std::move(settings); Save(c);
    } else if(action=="camera.control") {
        const auto operation=args.at("action").get<std::string>();
        if(operation=="stop") { c.video.Cancel(); End(c); }
        else if(operation=="pause") c.paused=c.active;
        else if(operation=="play" || operation=="seek") Arm(c,operation,args.value("time",0.0));
        else throw std::runtime_error(Text(c,"error.arguments","Invalid camera command"));
    } else if(action=="camera.video_export") {
        Require(!c.video.Busy() && c.arming.empty() && !c.building && !c.releasing,c,"error.busy","Finish the current camera operation first");
        const bool player=args.value("follow_player_camera",false),vehicle=args.value("follow_vehicle",false);
        const bool track=args.value("track_vehicle",false);
        Require(player+vehicle+track<=1,c,"error.follow_conflict","Select only one camera follow mode");
        if(player || vehicle || track) {
            Require(!c.active,c,"error.busy","Finish the current camera operation first");
            const bool build=args.contains("construction") ? args.at("construction").value("enabled",false) : c.settings.build_enabled;
            Require(!build,c,"error.follow_build","Disable construction capture to use a follow shot");
        }
        if(args.contains("video")) c.settings.video=DecodeCameraVideoSettings(args.at("video"));
        if(args.contains("construction")) {
            const auto& build=args.at("construction");
            c.settings.build_enabled=build.value("enabled",false); c.settings.build_selected=build.value("selected_only",false);
            c.settings.build_order=build.value("order",std::string("height"));
            Require(c.settings.build_order=="height" || c.settings.build_order=="groups",c,"error.arguments","Invalid camera command");
        }
        Save(c); Arm(c,"video");
        c.follow=track?Follow::TrackVehicle:vehicle?Follow::Vehicle:player?Follow::PlayerCamera:Follow::None;
    } else if(action=="camera.video_cancel") { c.video.Cancel(); c.arming.clear(); if(c.acquired || c.building) c.releasing=true; }
    else if(action=="route.import" || action=="route.export") {
        std::optional<RouteOrigin> anchor;
        if(args.contains("origin")) anchor=DecodeOrigin(args.at("origin"));
        BeginFile(c,action=="route.import",args.at("path").get<std::string>(),request,anchor,args.value("overwrite",false)); return;
    } else if(action=="creative.origin") {
        Require(!Busy(c) && c.creative_available && !c.creative.Busy(),c,"error.creative","CreativeMode is unavailable or busy");
        c.creative.Send({{"action","status"}}); c.arming="origin";
    } else if(action=="coordinates") {
        Require(!Busy(c),c,"error.busy","Finish the current camera operation first");
        Require(args.contains("origin") || args.at("mode")=="absolute" || c.camera_valid,c,
            "camera.player_unavailable","The player camera is unavailable");
        auto origin=args.contains("origin")?DecodeOrigin(args.at("origin")):CameraOrigin(c);
        Require(args.at("mode")=="relative" || args.at("mode")=="absolute",c,"error.arguments","Invalid camera command");
        SetCoordinateMode(c.settings.route,args.at("mode")=="relative",origin); Save(c);
    } else if(action=="picker.error") throw std::runtime_error(Text(c,"error.picker","The file dialog could not be opened"));
    else throw std::runtime_error(Text(c,"error.arguments","Invalid camera command"));
    c.error.clear();
    Complete(c,request,Status(c));
}
void ANOMALY_CALL Mcp(void* raw,Handle request,AnomalyStringViewV1 bytes) noexcept {
    auto& binding=*static_cast<Binding*>(raw); auto& c=*binding.context;
    try {
        std::int32_t active{}; c.mcp->request_active(c.mcp->user,request,&active); if(!active) return;
        Dispatch(c,binding.name,Json::parse(bytes.data,bytes.data+bytes.size),request); Publish(c);
    } catch(const std::exception& e) { c.error=OperationError(c,e.what()); Complete(c,request,{{"error",c.error}},true); }
      catch(...) { Complete(c,request,{{"error",Text(c,"error.arguments","Invalid camera command")}},true); }
}
void RegisterMcp(Context& c) {
    const auto add=[&](const char* name,const char* key,const char* title,const char* description,Json properties,Json required,bool read=false) {
        c.bindings.push_back({&c,name}); auto& binding=c.bindings.back();
        const auto caption=Text(c,key,title),help=c.localizer.Text(std::string(key)+".description",description);
        const auto schema=Json{{"type","object"},{"additionalProperties",false},{"properties",std::move(properties)},{"required",std::move(required)}}.dump();
        AnomalyMcpToolSpecV1 spec{sizeof(spec)}; spec.domain=ANOMALY_MCP_DOMAIN_V1_GAME;
        spec.flags=read?ANOMALY_MCP_TOOL_V1_READ_ONLY:ANOMALY_MCP_TOOL_V1_NONE;
        spec.name=StringView(name); spec.title=StringView(caption); spec.description=StringView(help); spec.input_schema=StringView(schema);
        if(c.mcp->register_tool(c.mcp->user,&spec,Mcp,&binding,&binding.handle).code) throw std::runtime_error("Camera MCP registration failed");
    };
    add("status","mcp.status","Camera status","Read camera, route, playback, CreativeMode IPC and MP4 export state",Json::object(),Json::array(),true);
    add("camera.get","mcp.get","Read camera route","Read the persisted route document, coordinate origin and video state",Json::object(),Json::array(),true);
    add("camera.set_path","mcp.set","Set camera route","Set an absolute path or a versioned route document with relative coordinates",{{"path",CameraPathSchema()},{"route",RouteDocumentSchema()}},Json::array());
    add("camera.control","mcp.control","Control camera","Play, pause, stop or seek; stopping restores the preceding view target",{{"action",{{"type","string"},{"enum",{"play","pause","stop","seek"}}}},{"time",{{"type","number"},{"minimum",0},{"maximum",86400}}}},Json::array({"action"}));
    add("camera.video_export","mcp.video","Export MP4","Export H.264 MP4 using route timing. Optionally choose one mode with construction disabled. follow_player_camera uses the player view, follow_vehicle uses vehicle-local keyframes, track_vehicle aims a world-space camera 60 cm above the car with pitch and yaw offsets. fps controls playback, capture_fps limits acquisition, render_scale enables 2x supersampling, settle_frames renders each pose before readback, sync_game_time defaults true. Poll status until completed",{{"video",CameraVideoSettingsSchema()},
        {"follow_player_camera",{{"type","boolean"}}},{"follow_vehicle",{{"type","boolean"}}},{"track_vehicle",{{"type","boolean"}}},
        {"construction",{{"type","object"},{"additionalProperties",false},{"properties",{{"enabled",{{"type","boolean"}}},{"selected_only",{{"type","boolean"}}},{"order",{{"type","string"},{"enum",{"height","groups"}}}}}}}}},Json::array());
    add("camera.video_cancel","mcp.cancel","Cancel MP4 export","Cancel the export and restore construction visibility",Json::object(),Json::array());
    const Json filename={{"type","string"},{"minLength",1},{"maxLength",4096}};
    add("route.import","mcp.import","Import route file","Import a UTF-8 .json JSON file on Worker; optional origin relocates a relative route; poll file_busy",{{"path",filename},{"origin",OriginSchema()}},Json::array({"path"}));
    add("route.export","mcp.export","Export route file","Save a local UTF-8 .json camera route on Worker; existing camera routes require overwrite=true; unrelated files cannot be replaced",{{"path",filename},{"overwrite",{{"type","boolean"}}}},Json::array({"path"}));
    add("coordinates","mcp.coordinates","Change route coordinates","Convert absolute/relative coordinates without changing the world camera path; origin defines local X/Y and yaw",{{"mode",{{"type","string"},{"enum",{"absolute","relative"}}}},{"origin",OriginSchema()}},Json::array({"mode"}));
    add("creative.origin","mcp.origin","Use CreativeMode selection origin","Use selected CreativeMode object bounds and yaw as the relative route origin through IPC",Json::object(),Json::array());
}
void PumpCreative(Context& c) {
    if(auto reply=c.creative.Take()) {
        c.creative_available=reply->available;
        const auto& data=reply->data;
        if(reply->action=="status" && (!reply->available || data.contains("error"))) {
            // Discovery while CreativeMode is loading is availability, not a
            // failed camera operation. It must not cancel standalone playback.
            c.creative_available=false; c.creative_status=nullptr;
            if(c.arming=="origin") {
                c.arming.clear();
                throw std::runtime_error(Text(c,"error.creative","CreativeMode is unavailable or busy"));
            }
        } else if(reply->available && data.contains("error")) {
            c.video.Cancel(); c.error=data.at("error").get<std::string>(); c.arming.clear(); c.releasing=c.acquired || c.building;
        } else if(reply->action=="status") {
            c.creative_status=reply->available?data:Json(nullptr);
            if(c.arming=="origin") {
                c.arming.clear();
                Require(reply->available && data.contains("origin") && !data.at("origin").is_null(),c,"error.selection","Select a CreativeMode object first");
                const auto origin=DecodeOrigin(data.at("origin"));
                if(!c.settings.route.relative) SetCoordinateMode(c.settings.route,true,origin);
                else c.settings.route.origin=origin;
                Save(c);
            }
        } else if(reply->action=="acquire") {
            c.acquired=reply->available && data.value("acquired",false);
            Require(c.acquired || c.arming!="video",c,"error.creative","CreativeMode is unavailable or busy");
        } else if(reply->action=="build.begin") {
            Require(reply->available,c,"error.creative","CreativeMode is unavailable or busy");
            c.building=true; c.build_total=data.at("total").get<std::uint64_t>(); c.build_visible=c.build_total;
            c.creative.Send({{"action","build.step"},{"visible",0}});
        } else if(reply->action=="build.step") {
            Require(reply->available,c,"error.creative","CreativeMode disconnected during capture");
            c.build_visible=data.at("visible").get<std::uint64_t>();
            if(c.arming=="video") {
                if(c.build_visible) c.creative.Send({{"action","build.step"},{"visible",0}});
                else VideoNow(c);
            }
        } else if(reply->action=="release") {
            if(!reply->available || !data.value("acquired",false)) { c.acquired=false; c.building=false; c.releasing=false; }
        }
    }
    if(c.creative.Busy()) return;
    if(c.releasing) { c.creative.Send({{"action","release"}}); return; }
    if(c.arming=="video" && c.settings.build_enabled && !c.building) {
        if(!c.acquired) c.creative.Send({{"action","acquire"}});
        else c.creative.Send({{"action","build.begin"},{"order",c.settings.build_order},{"selected_only",c.settings.build_selected}});
        return;
    }
    const auto now=GetTickCount64();
    if(now>=c.next_ipc) { c.next_ipc=now+1000; c.creative.Send({{"action",c.acquired?"heartbeat":"status"}}); }
}
bool NeedsCameraControl(const Context& c) {
    // Player-view capture follows the active getter. Vehicle-local capture
    // uses its own offscreen camera and needs no streaming override either.
    return c.active || c.arming=="play" || c.arming=="seek" ||
        ((c.follow==Follow::None || c.follow==Follow::TrackVehicle) &&
         (c.arming=="video" || c.video.Capturing()));
}
void SyncStreaming(Context& c) {
    if(!c.streaming || !c.arming.empty()) return;
    const auto now=GetTickCount64(); if(now<c.stream_at) return;
    const auto* pose=c.active?&c.preview.item.pose:c.video.AppliedPose();
    if(!pose) return;
    AnomalyUe5StreamingSourceOverrideV1 request{sizeof(request)};
    request.flags=ANOMALY_UE5_STREAMING_SOURCE_OVERRIDE_V1_ROTATION; request.duration_milliseconds=1500;
    std::copy(pose->position.begin(),pose->position.end(),request.position); std::copy(pose->rotation.begin(),pose->rotation.end(),request.rotation);
    c.stream_at=Succeeded(c.streaming->set_override(c.streaming->user,&request))?now+100:0;
}
AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    ReleaseCameraControl(c);
    try {
        if(c.engine) {
            const auto warning=c.video.StopGame(*c.engine,c.world,c.ready);
            if(!warning.empty()) Warning(c,warning);
            if(c.ready) ReleasePreview(c);
        }
        c.active=false; return Ok();
    } catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host,void** output) noexcept {
    if(!output) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    const AnomalyCoreServiceV1* core{};
    try {
        auto c=std::make_unique<Context>(); c->host=host; c->localizer=Localizer(host);
        const anomaly::sdk::Host services(host);
        core=services.QuerySized<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID);
        c->core=core;
        const auto objects=services.QuerySized<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        const auto names=services.QuerySized<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        c->framework=services.QuerySized<AnomalyUe5FrameworkServiceV1>(ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID);
        c->session=services.QuerySized<AnomalyNteSessionServiceV1>(ANOMALY_NTE_SESSION_SERVICE_V1_ID);
        c->player=services.QuerySized<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID);
        c->streaming=services.QuerySized<AnomalyUe5StreamingSourceServiceV1>(ANOMALY_UE5_STREAMING_SOURCE_SERVICE_V1_ID);
        c->lifecycle=services.QuerySized<AnomalyGameLifecycleServiceV1>(ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->windows=services.QuerySized<AnomalyWindowServiceV1>(ANOMALY_WINDOW_SERVICE_V1_ID);
        c->mcp=services.QuerySized<AnomalyMcpServiceV1>(ANOMALY_MCP_SERVICE_V1_ID);
        c->config=services.QuerySized<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID);
        // NTE snapshot services can be published after plugin discovery at boot.
        // Let the host retry service admission instead of rejecting the package.
        if(!core || !core->read_memory || !core->write_memory || !objects || !names || !c->framework || !c->player || !c->session || !c->lifecycle || !c->mcp || !c->windows || !c->config || !c->camera_control.Initialize(host))
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->engine=std::make_unique<Engine>(*core,*objects,*names,*c->framework,c->localizer); c->engine->Initialize(host);
        c->creative.Initialize(host); c->files.Initialize(host,c->localizer); Publish(*c); *output=c.release(); return Ok();
    } catch(const std::exception& error) {
        if(core && core->log) core->log(core->user,ANOMALY_CORE_LOG_LEVEL_V1_ERROR,StringView(error.what()));
        return {ANOMALY_STATUS_V1_FAILED};
    } catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    try {
        const auto schema=SettingsSchema().dump();
        Require(c.config->register_schema(c.config->user,StringView(ConfigId),1,
            {reinterpret_cast<const std::uint8_t*>(schema.data()),schema.size()},&c.schema).code==0,c,"error.config","Camera configuration is unavailable");
        try {
        std::uint32_t version{}; std::size_t size{};
        const auto status=c.config->read(c.config->user,StringView(ConfigId),&version,{},&size);
        if(status.code==ANOMALY_STATUS_V1_NOT_FOUND) c.writable=true;
        else {
            Require((status.code==0 || status.code==ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) && version==1 && size>0 && size<=1024*1024,c,"error.config","Camera configuration is unavailable");
            std::vector<std::uint8_t> bytes(size);
            Require(c.config->read(c.config->user,StringView(ConfigId),&version,{bytes.data(),bytes.size()},&size).code==0 && size<=bytes.size(),c,"error.config","Camera configuration is unavailable");
            c.settings=DecodeSettings(Json::parse(bytes.begin(),bytes.begin()+size)); c.writable=true;
        }
        } catch(...) {
            c.settings={};c.writable=true;
            c.message=Text(c,"error.config_reset","Camera configuration is invalid; using defaults until settings are changed");Warning(c,c.message);
        }
        c.saves.Bind(c.host,c.config,ConfigId,1);
        Require(c.lifecycle->register_stop_cleanup(c.lifecycle->user,Cleanup,&c,&c.cleanup).code==0,c,"error.services","Required camera services are unavailable");
        c.video.Initialize(c.host,c.localizer);
        RegisterRender(c);
        c.video.resolve_sample=[&c](CameraKeyframe key) {
            if(c.follow==Follow::PlayerCamera) {
                Require(c.camera_valid && ValidCameraKeyframe(c.camera),c,"camera.player_unavailable","The player camera is unavailable");
                return c.camera;
            }
            if(c.follow==Follow::Vehicle || c.follow==Follow::TrackVehicle) {
                const auto pose=c.engine->DrivingVehiclePose(c.controller);
                if(c.follow==Follow::TrackVehicle) return AimAtVehicle(key,pose.position);
                return TransformKey(key,{pose.position,pose.rotation[1]},true);
            }
            return key;
        };
        c.video.before_frame=[&c](std::uint64_t frame,std::uint64_t total) {
            if(!c.building) return true;
            // Empty opening and a completed closing hold; reveal uses exact
            // output-frame indices, independent of encoding/readback speed.
            const auto progress=std::clamp((static_cast<double>(frame)/(total-1)-0.08)/0.84,0.0,1.0);
            const auto visible=static_cast<std::uint64_t>(std::floor(progress*c.build_total));
            if(c.build_visible==visible && !c.creative.Busy()) return true;
            if(!c.creative.Busy()) c.creative.Send({{"action","build.step"},{"visible",visible}});
            return false;
        };
        AnomalyWindowSpecV1 window{sizeof(window)}; const auto title=Text(c,"window.title","Camera Director");
        window.id=StringView("camera-director"); window.title=StringView(title);
        window.initial_width=860; window.initial_height=640; window.minimum_width=640; window.minimum_height=480; window.default_open=1;
        Require(c.windows->register_window(c.windows->user,&window,&c.window).code==0,c,"error.window","Camera window is unavailable");
        RegisterMcp(c); c.running=true; Publish(c); return Ok();
    } catch(const std::exception& error) { c.error=error.what(); return {ANOMALY_STATUS_V1_FAILED}; }
      catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw,std::uint32_t deadline_ms) noexcept {
    if(!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c=*static_cast<Context*>(raw); c.running=false;
    try {
        const bool picker_stopped=c.picker.Stop(std::min(deadline_ms,1000u));
        if(!picker_stopped) Warning(c,Text(c,"error.picker_stop_timeout","The file dialog did not close before the stop deadline; retaining this plugin generation"));
        c.creative.Stop(); c.video.Stop();
        if(c.render_call.id) c.render_ipc->cancel(c.render_ipc->user,c.render_call);
        if(c.render_endpoint.id) c.render_ipc->unregister_endpoint(c.render_ipc->user,c.render_endpoint);
        for(auto& binding:c.bindings) if(binding.handle.id) c.mcp->release_tool(c.mcp->user,binding.handle);
        if(c.window.id && c.windows && c.windows->release_window) c.windows->release_window(c.windows->user,c.window);
        c.window={};
        if(c.cleanup.id) c.lifecycle->unregister_stop_cleanup(c.lifecycle->user,c.cleanup);
        c.cleanup={};
        if(!c.saves.Flush()) Warning(c,Text(c,"error.config_save","Camera configuration could not be saved"));
        return picker_stopped?Ok():AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED};
    } catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
void ANOMALY_CALL Unload(void* raw) noexcept { try { delete static_cast<Context*>(raw); } catch(...) {} }
void ANOMALY_CALL Update(void* raw,double) noexcept {
    auto& c=*static_cast<Context*>(raw);
    if(!c.running || !c.engine) return;
    try {
        Handle pawn{},controller{};
        AnomalyNteSessionSnapshotV1 session{sizeof(session)};
        Handle world{};
        if(c.session->snapshot(c.session->user,&session).code==0 && session.state==ANOMALY_NTE_SESSION_V1_WORLD_READY &&
            c.player->get_object_handles(c.player->user,&pawn,&controller).code==0) world=c.engine->WorldForActor(pawn.id?pawn:controller);
        if(!Same(world,c.world)) {
            c.video.Cancel(); if(c.ready) { End(c); c.video.Tick(*c.engine,c.world,false); }
            c.preview={}; c.saved_target={}; c.active=false; c.arming.clear(); c.building=false; c.acquired=false; c.releasing=false;
            c.world=world; c.world_path.clear(); c.prepared=false;
        }
        c.pawn=pawn; c.controller=controller; c.engine->SetWorld(world,controller); c.ready=world.id!=0;
        if(c.ready && !c.prepared) { c.engine->Preflight(); c.world_path=c.engine->Path(c.engine->World()); c.prepared=true; }
        AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
        // The manager snapshot predates the final view-point overrides. It
        // can supply a missing lens, but never a substitute recording pose.
        float fov=c.ready && c.player->camera_snapshot(c.player->user,&camera).code==0
            ? camera.horizontal_fov_degrees : 0.0f;
        c.camera_valid=c.ready && c.engine->ReadPlayerView(controller,c.camera.position,c.camera.rotation,fov)
            && fov>=5 && fov<=170;
        if(c.camera_valid) c.camera.fov=fov;
        if(auto file=c.files.Take()) {
            try {
            if(file->ok && file->route) {
                // A cancelled MCP request must not apply its imported document.
                std::int32_t active=1;
                if(c.file_call.request.id) c.mcp->request_active(c.mcp->user,c.file_call.request,&active);
                if(active) {
                    auto document=std::move(*file->route);
                    if(document.relative && c.file_call.anchor) document.origin=*c.file_call.anchor;
                    if(document.relative && document.origin.world.empty()) document.origin.world=c.world_path;
                    if(!document.relative && document.path.world.empty()) document.path.world=c.world_path;
                    Require(ValidCameraPath(ResolveRoute(document)),c,"error.path","Invalid camera route");
                    c.settings.route=std::move(document); c.settings.route_file=file->path; Save(c);
                }
            }
            if(file->ok) { c.message=Text(c,file->importing?"file.imported":"file.exported",file->importing?"Route imported":"Route exported");
                if(!file->importing) { c.settings.route_file=file->path; Save(c); } }
            } catch(const std::exception& e) { file->ok=false; file->error=e.what(); }
              catch(...) { file->ok=false; file->error=Text(c,"error.path","Invalid camera route"); }
            if(!file->ok) { const std::array args{std::string_view(file->error)}; c.error=c.localizer.Format("file.error","Route file failed: {0}",args); }
            Complete(c,c.file_call.request,{{"ok",file->ok},{"path",file->path},{"error",c.error}},!file->ok); c.file_call={};
        }
        std::optional<Json> command;
        { std::scoped_lock lock(c.commands_mutex); if(!c.commands.empty()) { command=std::move(c.commands.front()); c.commands.pop_front(); } }
        if(command) Dispatch(c,command->at("command").get<std::string>(),command->at("args"));
        if(NeedsCameraControl(c) && !c.camera_control.Request(kCameraPriority)) {
            Require(!c.active && !c.video.Busy(),c,"error.preview","The camera view target is unavailable");
            Publish(c);
            return;
        }
        // Start the route clock only after the previous camera has yielded.
        // CreativeMode IPC is needed for construction visibility only.
        if(c.arming=="play" || c.arming=="seek") PlayNow(c);
        else if(c.arming=="video" && !c.settings.build_enabled) VideoNow(c);
        PumpCreative(c);
        if(c.active && c.ready) {
            if(!c.paused) {
                const auto now=GetTickCount64(); c.elapsed+=static_cast<double>(now-c.clock)/1000; c.clock=now;
                c.time=CameraPathPlaybackTime(c.active_path,c.elapsed);
                if(!c.active_path.loop && c.elapsed*c.active_path.playback_rate>=CameraPathDuration(c.active_path)) c.paused=true;
            }
            const auto key=SampleCameraPath(c.active_path,c.time); Pose pose; pose.position=key.position; pose.rotation=key.rotation;
            if(!c.preview.actor.id) { c.saved_target=c.engine->GetViewTarget(c.controller); c.preview=c.engine->SpawnFreeCamera(pose,static_cast<float>(key.fov)); }
            c.engine->Renew(c.preview); c.engine->Move(c.preview,pose); c.engine->SetFreeCameraFov(c.preview,static_cast<float>(key.fov));
            if(!Same(c.engine->GetViewTarget(c.controller),c.preview.actor))
                Require(c.engine->SetViewTarget(c.controller,c.preview.actor),c,"error.preview","The camera view target is unavailable");
        }
        c.video.Tick(*c.engine,c.world,c.ready);
        if(!c.video.Busy() && !c.active && c.arming.empty() && (c.acquired || c.building)) c.releasing=true;
        if(NeedsCameraControl(c)) SyncStreaming(c);
        else ReleaseCameraControl(c);
        Publish(c); PumpRender(c);
    } catch(const std::exception& e) { c.error=OperationError(c,e.what()); c.video.Cancel(); try { End(c); } catch(...) {} ReleaseCameraControl(c); Publish(c); }
      catch(...) { c.error=Text(c,"error.update","The camera operation failed"); c.video.Cancel(); try { End(c); } catch(...) {} ReleaseCameraControl(c); Publish(c); }
}
void Send(Context& c,std::string_view command,Json args=Json::object()) {
    std::scoped_lock lock(c.commands_mutex); c.commands.push_back({{"command",command},{"args",std::move(args)}});
}
#include "ui.hpp"
void ANOMALY_CALL Draw(void* raw,const AnomalyUiServiceV1* ui) noexcept {
    if(!raw || !ui || ui->struct_size<offsetof(AnomalyUiServiceV1,get_layout_metrics)+sizeof(ui->get_layout_metrics)) return;
    auto& c=*static_cast<Context*>(raw); const auto view=c.view.load(); if(!view || !c.running) return;
    try {
        if(auto chosen=c.picker.Take()) {
            if(chosen->failed) Send(c,"picker.error");
            else if(!chosen->path.empty()) {
                if(chosen->kind==FilePicker::Kind::video) {
                    auto settings=view->settings; settings.video.path=chosen->path;
                    Send(c,"settings",{{"settings",EncodeSettings(settings)},{"revision",view->revision}});
                } else {
                    Json args={{"path",chosen->path}};
                    if(chosen->kind==FilePicker::Kind::export_route) args["overwrite"]=true;
                    if(chosen->kind==FilePicker::Kind::import_route && view->settings.import_at_camera && view->camera_valid)
                        args["origin"]=EncodeOrigin({view->camera.position,view->camera.rotation[1],view->world});
                    Send(c,chosen->kind==FilePicker::Kind::import_route?"route.import":"route.export",std::move(args));
                }
            }
        }
        int visible{};
        if(c.windows->begin(c.windows->user,c.window,0,&visible).code) return;
        struct EndWindow { Context& c; ~EndWindow(){c.windows->end(c.windows->user,c.window);} } end{c};
        if(visible) DrawContents(c,*ui,*view);
    } catch(...) {}
}
}
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* output) {
    if(!output || output->struct_size<sizeof(*output)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *output={sizeof(*output),1,0,StringView("anomaly.camera-director"),StringView("CameraDirector"),StringView("Anomaly"),StringView("1.0.0"),Load,Start,Stop,Unload,Update,Draw,nullptr};
    return Ok();
}
