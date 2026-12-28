#include <Windows.h>
#include "engine.hpp"
#include "photo_capture.hpp"
#include "world_map.hpp"
#include <anomaly/plugin_capture_picker.hpp>
#include <anomaly/sdk/config_save_queue.hpp>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <cstdio>

namespace {
using namespace better_photography;
using namespace anomaly::sdk;
using camera_capture::FilePicker;
using Json=nlohmann::json;
constexpr std::string_view ConfigId="better-photography";
struct View {
    std::uint32_t maximum_render_width{2048},maximum_render_height{2048};
    Handle world_handle{};
    PhotoSettings settings;
    std::uint64_t revision{};
    bool ready{},camera_valid{},busy{},capture_available{};
    PhotoCamera camera;
    std::string error,message;
    std::shared_ptr<const PhotoSnapshot> photo;
};
struct Context;
struct Binding { Context* context{}; std::string name; Handle handle{}; };
struct Context {
    const AnomalyHostApiV1* host{};
    Localizer localizer;
    const AnomalyUe5FrameworkServiceV1* framework{};
    const AnomalyNteSessionServiceV1* session{};
    const AnomalyNtePlayerServiceV1* player{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyWindowServiceV1* windows{};
    const AnomalyInputServiceV1* input{};
    WorldMap map;
    bool map_available{};
    const AnomalyMcpServiceV1* mcp{};
    const AnomalyConfigServiceV1* config{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyIpcServiceV1* render_ipc{};
    Handle render_endpoint{},render_call{};
    std::atomic_bool render_pending{};
    Handle cleanup{},window{},schema{};
    ConfigSaveQueue saves;
    bool writable{},running{},ready{},prepared{},camera_valid{};
    std::unique_ptr<Engine> engine;
    PhotoCapture capture;
    FilePicker picker;
    PhotoSettings settings;
    std::uint64_t revision{},ui_base{};
    std::string world_path,error,message;
    Handle world{};
    PhotoCamera camera;
    std::atomic<std::shared_ptr<const View>> view;
    std::mutex commands_mutex;
    std::deque<Json> commands;
    std::deque<Binding> bindings;
    struct Render {
        std::uint64_t revision{~std::uint64_t{}};
        PhotoSettings settings;
        struct Number { std::array<char,64> buffer{}; double last{}; bool valid{true}; };
        std::map<std::string,Number,std::less<>> numbers;
        std::array<char,4097> photo_path{};
        struct Selection {
            Handle world{};
            bool dragging{};
            float x{},y{};
        } selection;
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
bool Busy(const Context& c) {return c.capture.Busy();}
void Save(Context& c,bool ui_edit=false) {
    ++c.revision;
    // Consecutive UI edits share a draft until a map selection or export replaces it.
    if(!ui_edit) c.ui_base=c.revision;
    Require(c.writable && c.saves.Queue(EncodePhoto(c.settings).dump()),c,"error.config","Camera settings could not be queued for saving");
}
void Complete(Context& c,Handle request,const Json& data,bool error=false) {
    if(!request.id || !c.mcp) return;
    const auto result=Json{{"content",Json::array({{{"type","text"},{"text",data.dump(-1,' ',false,Json::error_handler_t::replace)}}})},
        {"structuredContent",data},{"isError",error}}.dump(-1,' ',false,Json::error_handler_t::replace);
    c.mcp->complete(c.mcp->user,request,StringView(result));
}
Json Status(Context& c) {
    const auto photo=c.capture.State();
    return {{"ready",c.ready},{"world",c.world_path},{"revision",c.revision},
        {"camera",{{"valid",c.camera_valid},{"position",c.camera.position},{"rotation",c.camera.rotation},{"fov",c.camera.fov}}},
        {"busy",Busy(c)},
        {"capture_limits",{{"width",c.capture.MaximumWidth()},{"height",c.capture.MaximumHeight()}}},
        {"photo_settings",EncodePhoto(c.settings)},
        {"photo",{{"state",photo->state},{"tiles",photo->frames},{"total",photo->total},{"path",photo->path},
            {"streamed_tiles",photo->streamed},{"tile_z_cm",photo->camera_z},
            {"guard_px",PhotoPlan::guard},{"blend_px",PhotoPlan::blend},
            {"columns",photo->columns},{"rows",photo->rows},{"width",photo->width},{"height",photo->height},
            {"render_width",photo->render_width},{"render_height",photo->render_height},{"freeze_time",photo->time_sync},
            {"game_seconds",photo->game_seconds},{"time_restored",photo->time_restored},{"error",photo->error}}},
        {"error",c.error},{"message",c.message}};
}
void Publish(Context& c) {
    auto view=std::make_shared<View>(); view->settings=c.settings; view->revision=c.ui_base;
    view->capture_available=c.capture.Available();
    view->maximum_render_width=c.capture.MaximumWidth();view->maximum_render_height=c.capture.MaximumHeight();
    view->world_handle=c.world;
    view->ready=c.ready;view->camera_valid=c.camera_valid;view->camera=c.camera;
    view->busy=Busy(c);view->message=c.message;view->error=c.error;
    view->photo=c.capture.State();
    c.view.store(std::move(view));
}
// Render-affinity IPC posts through the host Dispatcher even while all UI is
// hidden. One pending call bounds the queue; Scope owns both endpoint and call.
AnomalyIpcEndpointSelectorV1 RenderSelector() {
    AnomalyIpcEndpointSelectorV1 selector{sizeof(selector)};
    selector.endpoint_id=StringView("anomaly.better-photography.render");selector.major_version=1;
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
    if(std::string_view(request->caller_plugin_id.data,request->caller_plugin_id.size)!="anomaly.better-photography")
        return {ANOMALY_STATUS_V1_PERMISSION_DENIED};
    try {
        const auto view=c.view.load();
        if(view) c.capture.Render(*c.engine,view->world_handle,view->ready);
        return Ok();
    } catch(...) {c.capture.Cancel();return {ANOMALY_STATUS_V1_FAILED};}
}
void ANOMALY_CALL RenderComplete(void* raw,Handle,AnomalyStatusV1 status,AnomalyByteSpanV1) noexcept {
    auto& c=*static_cast<Context*>(raw);
    if(status.code) c.capture.Cancel();
    c.render_pending=false;
}
void RegisterRender(Context& c) {
    c.render_ipc=anomaly::sdk::Host(c.host).QuerySized<AnomalyIpcServiceV1>(ANOMALY_IPC_SERVICE_V1_ID);
    Require(c.render_ipc && c.render_ipc->register_endpoint && c.render_ipc->invoke_async && c.render_ipc->cancel && c.render_ipc->unregister_endpoint,
        c,"error.services","Required camera services are unavailable");
    AnomalyIpcEndpointDescriptorV1 endpoint{sizeof(endpoint)};
    endpoint.endpoint_id=StringView("anomaly.better-photography.render");endpoint.major_version=1;
    const auto selector=RenderSelector();endpoint.request_schema=selector.request_schema;endpoint.response_schema=selector.response_schema;
    endpoint.modes=ANOMALY_IPC_MODE_V1_ASYNC_REQUEST;endpoint.affinity=ANOMALY_IPC_AFFINITY_V1_RENDER;
    endpoint.timeout_milliseconds=15000;endpoint.maximum_request_bytes=1;endpoint.maximum_response_bytes=1;endpoint.maximum_queue_depth=2;
    Require(c.render_ipc->register_endpoint(c.render_ipc->user,&endpoint,RenderRequest,&c,&c.render_endpoint).code==0,
        c,"error.services","Required camera services are unavailable");
}
void PumpRender(Context& c) {
    if(!c.capture.Busy() || c.render_pending.exchange(true)) return;
    const auto selector=RenderSelector();
    const auto status=c.render_ipc->invoke_async(c.render_ipc->user,&selector,{},RenderComplete,&c,&c.render_call);
    if(status.code) {
        c.render_pending=false;
        if(status.reserved==ANOMALY_IPC_ERROR_V1_QUEUE_FULL) return;
        Require(false,c,"error.services","Required camera services are unavailable");
    }
}
PhotoSettings ReadPhoto(Context& c,const Json& value) {
    try { return DecodePhoto(value); }
    catch(const std::exception&) { throw std::runtime_error(Text(c,"photo.invalid","Check the PNG output path, dimensions and camera settings")); }
}
void Dispatch(Context& c,const std::string& action,const Json& args,Handle request={}) {
    if(action=="status") {Complete(c,request,Status(c));return;}
    if(action=="settings") {
        Require(!Busy(c),c,"error.busy","Finish the current camera operation first");
        Require(args.at("revision")==c.ui_base,c,"error.changed","Camera settings changed; try this edit again");
        c.settings=ReadPhoto(c,args.at("settings")); c.message.clear(); Save(c,true);
    } else if(action=="map.frame") {
        Require(!Busy(c),c,"error.busy","Finish the current camera operation first");
        Require(c.ready && args.at("world")==c.world.id && args.at("generation")==c.world.generation,
            c,"error.world","Wait for a playable world");
        Require(c.settings.top_down && args.at("revision")==c.ui_base,c,"error.changed","Camera settings changed; try this edit again");
        const auto result=c.map_available
            ? c.map.Select(*c.player,args.at("a").get<WorldMap::Point>(),args.at("b").get<WorldMap::Point>(),c.settings)
            : WorldMap::Result::Unavailable;
        Require(result!=WorldMap::Result::Unavailable,c,"photo.map_unavailable","Map selection is unavailable. You can still enter a camera position.");
        Require(result!=WorldMap::Result::NotOpen,c,"photo.map_closed","Open the main world map before selecting an area.");
        Require(result==WorldMap::Result::Selected,c,"photo.map_invalid","Drag a larger rectangle inside the map.");
        Save(c);
        c.message=Text(c,"photo.map_applied","Area selected. Close the world map and check camera height before capturing.");
    } else if(action=="camera.photo_export") {
        Require(c.ready,c,"error.world","Wait for a playable world");
        Require(!Busy(c),c,"error.busy","Finish the current camera operation first");
        auto settings=c.settings;
        if(args.contains("photo")) settings=ReadPhoto(c,args.at("photo"));
        auto photo=settings;
        if(!photo.manual) {
            Require(c.camera_valid,c,"camera.player_unavailable","The player camera is unavailable");
            photo.camera=c.camera;
            if(photo.top_down) photo.camera.rotation[1]=-90;
        }
        if(photo.view_scale) {
            Viewport view;
            if(request.id) {
                Handle controller{};
                Require(c.player->get_object_handles(c.player->user,nullptr,&controller).code==0 && controller.id,
                    c,"camera.player_unavailable","The player camera is unavailable");
                view=c.engine->PlayerViewport(controller);
            } else {
                view={args.at("view_width").get<std::uint32_t>(),args.at("view_height").get<std::uint32_t>()};
            }
            Require(SizeFromView(photo,view),c,"photo.viewport_error","Check the viewport size or choose a smaller scale.");
        }
        if(args.contains("photo")) {c.settings=std::move(settings); Save(c);}
        c.message.clear();
        c.capture.StartPhoto(*c.engine,c.world,std::move(photo));
    } else if(action=="camera.photo_cancel") {
        c.capture.Cancel();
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
    } catch(const std::exception& e) {
        try { c.error=OperationError(c,e.what()); Complete(c,request,{{"error",c.error}},true); } catch(...) {}
    } catch(...) {
        try { Complete(c,request,{{"error",Text(c,"error.arguments","Invalid camera command")}},true); } catch(...) {}
    }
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
    add("status","mcp.status","Photo status","Read the camera, photo settings, tile progress and time restoration status",Json::object(),Json::array(),true);
    add("camera.photo_export","mcp.photo","Stitch PNG","Set photo.view_scale to 2, 3 or 4 for close-ups of the current framing, or use top_down and span_m (optionally with stream_tiles, clearance_m and save_tiles) for an orthographic photo. Game time is frozen by default. Use a new PNG path and poll status.photo.",{{"photo",PhotoSchema()}},Json::array({"photo"}));
    add("camera.photo_cancel","mcp.photo_cancel","Cancel photo","Cancel the current stitched photo and restore world time",Json::object(),Json::array());
}
AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    try {
        if(c.engine) {
            const auto warning=c.capture.StopGame(*c.engine,c.world,c.ready);
            if(!warning.empty()) Warning(c,warning);
        }
        return Ok();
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
        c->lifecycle=services.QuerySized<AnomalyGameLifecycleServiceV1>(ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->windows=services.QuerySized<AnomalyWindowServiceV1>(ANOMALY_WINDOW_SERVICE_V1_ID);
        c->mcp=services.QuerySized<AnomalyMcpServiceV1>(ANOMALY_MCP_SERVICE_V1_ID);
        c->config=services.QuerySized<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID);
        // NTE snapshot services can be published after plugin discovery at boot.
        // Let the host retry service admission instead of rejecting the package.
        if(!core || !core->read_memory || !core->write_memory || !objects || !names || !c->framework || !c->player || !c->session || !c->lifecycle || !c->mcp || !c->windows || !c->config)
            return {ANOMALY_STATUS_V1_UNAVAILABLE};
        c->engine=std::make_unique<Engine>(*core,*objects,*names,*c->framework,c->localizer); c->engine->Initialize(host);
        c->input=services.QuerySized<AnomalyInputServiceV1>(ANOMALY_INPUT_SERVICE_V1_ID);
        c->map_available=c->input && c->input->snapshot && c->map.Initialize(host);
        Publish(*c); *output=c.release(); return Ok();
    } catch(const std::exception& error) {
        try { if(core && core->log) core->log(core->user,ANOMALY_CORE_LOG_LEVEL_V1_ERROR,StringView(error.what())); } catch(...) {}
        return {ANOMALY_STATUS_V1_FAILED};
    } catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    try {
        const auto schema=PhotoSchema().dump();
        Require(c.config->register_schema(c.config->user,StringView(ConfigId),1,
            {reinterpret_cast<const std::uint8_t*>(schema.data()),schema.size()},&c.schema).code==0,c,"error.config","Camera configuration is unavailable");
        try {
        std::uint32_t version{}; std::size_t size{};
        const auto status=c.config->read(c.config->user,StringView(ConfigId),&version,{},&size);
        if(status.code==ANOMALY_STATUS_V1_NOT_FOUND) {c.writable=true;c.settings.view_scale=2;}
        else {
            Require((status.code==0 || status.code==ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) && version==1 && size>0 && size<=1024*1024,c,"error.config","Camera configuration is unavailable");
            std::vector<std::uint8_t> bytes(size);
            Require(c.config->read(c.config->user,StringView(ConfigId),&version,{bytes.data(),bytes.size()},&size).code==0 && size<=bytes.size(),c,"error.config","Camera configuration is unavailable");
            c.settings=DecodePhoto(Json::parse(bytes.begin(),bytes.begin()+size)); c.writable=true;
        }
        } catch(...) {
            c.settings={};c.writable=true;
            c.message=Text(c,"error.config_reset","Camera configuration is invalid; using defaults until settings are changed");Warning(c,c.message);
        }
        c.saves.Bind(c.host,c.config,ConfigId,1);
        Require(c.lifecycle->register_stop_cleanup(c.lifecycle->user,Cleanup,&c,&c.cleanup).code==0,c,"error.services","Required camera services are unavailable");
        c.capture.Initialize(c.host,c.localizer);
        RegisterRender(c);
        AnomalyWindowSpecV1 window{sizeof(window)}; const auto title=Text(c,"window.title","Better Photography");
        window.id=StringView("better-photography"); window.title=StringView(title);
        window.initial_width=620; window.initial_height=460; window.minimum_width=420; window.minimum_height=320; window.default_open=1;
        Require(c.windows->register_window(c.windows->user,&window,&c.window).code==0,c,"error.window","Camera window is unavailable");
        RegisterMcp(c); c.running=true; Publish(c); return Ok();
    } catch(const std::exception& error) { try { c.error=error.what(); } catch(...) {} return {ANOMALY_STATUS_V1_FAILED}; }
      catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw,std::uint32_t deadline_ms) noexcept {
    if(!raw) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c=*static_cast<Context*>(raw); c.running=false;
    try {
        const bool picker_stopped=c.picker.Stop(std::min(deadline_ms,1000u));
        if(!picker_stopped) Warning(c,Text(c,"error.picker_stop_timeout","The file dialog did not close before the stop deadline; retaining this plugin generation"));
        c.capture.Stop();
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
void UpdateFailed(Context& c,const char* detail) noexcept {
    c.capture.Cancel();
    try { c.capture.Tick(*c.engine,c.world,c.ready); } catch(...) {}
    try {
        c.error=detail?OperationError(c,detail):Text(c,"error.update","The camera operation failed");
        Publish(c);
    } catch(...) {}
}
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
            c.capture.Cancel(); if(c.ready) { c.capture.Tick(*c.engine,c.world,false); }
            c.world=world; c.world_path.clear(); c.prepared=false;
        }
        c.engine->SetWorld(world,controller); c.ready=world.id!=0;
        if(c.ready && !c.prepared) { c.engine->Preflight(); c.world_path=c.engine->Path(c.engine->World()); c.prepared=true; }
        if(c.ready) c.capture.RestorePendingDetails(*c.engine,true);
        AnomalyNteCameraSnapshotV1 camera{sizeof(camera)};
        // The manager snapshot predates the final view-point overrides. It
        // can supply a missing lens, but never a substitute recording pose.
        float fov=c.ready && c.player->camera_snapshot(c.player->user,&camera).code==0
            ? camera.horizontal_fov_degrees : 0.0f;
        c.camera_valid=c.ready && c.engine->ReadPlayerView(controller,c.camera.position,c.camera.rotation,fov)
            && fov>=5 && fov<=170;
        if(c.camera_valid) c.camera.fov=fov;
        std::deque<Json> commands;
        { std::scoped_lock lock(c.commands_mutex); commands.swap(c.commands); }
        for(const auto& command:commands) {
            try { Dispatch(c,command.at("command").get<std::string>(),command.at("args")); }
            catch(const std::exception& e) { c.error=OperationError(c,e.what()); }
        }
        c.capture.Tick(*c.engine,c.world,c.ready);
        Publish(c); PumpRender(c);
    } catch(const std::exception& e) { UpdateFailed(c,e.what()); }
      catch(...) { UpdateFailed(c,nullptr); }
}
void Send(Context& c,std::string_view command,Json args=Json::object()) {
    std::scoped_lock lock(c.commands_mutex);
    if(command=="settings" && !c.commands.empty() && c.commands.back().at("command")=="settings")
        c.commands.back().at("args")=std::move(args);
    else c.commands.push_back({{"command",command},{"args",std::move(args)}});
}
#include "ui.hpp"
void ANOMALY_CALL Draw(void* raw,const AnomalyUiServiceV1* ui) noexcept {
    if(!raw || !ui || ui->struct_size<offsetof(AnomalyUiServiceV1,get_layout_metrics)+sizeof(ui->get_layout_metrics)) return;
    auto& c=*static_cast<Context*>(raw); const auto view=c.view.load(); if(!view || !c.running) return;
    try {
        auto& r=c.render;
        if(r.revision!=view->revision) {
            if(r.revision==~std::uint64_t{} || r.settings.path!=view->settings.path)
                std::snprintf(r.photo_path.data(),r.photo_path.size(),"%s",view->settings.path.c_str());
            r.settings=view->settings;r.revision=view->revision;
        }
        if(auto chosen=c.picker.Take()) {
            if(chosen->failed) Send(c,"picker.error");
            else if(!chosen->path.empty()) {
                auto settings=r.settings;
                settings.path=std::move(chosen->path);
                std::snprintf(r.photo_path.data(),r.photo_path.size(),"%s",settings.path.c_str());
                if(ValidPhoto(settings)) r.settings=settings;
                Send(c,"settings",{{"settings",EncodePhoto(settings)},{"revision",view->revision}});
            }
        }
        if(c.render.selection.world.id) {
            const auto window=GetForegroundWindow();
            DWORD pid{};
            POINT origin{};
            GetWindowThreadProcessId(window,&pid);
            if(pid==GetCurrentProcessId() && ClientToScreen(window,&origin)) DrawMapSelection(c,*ui,*view,origin);
            else c.render.selection={};
            return;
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
    *output={sizeof(*output),1,0,StringView("anomaly.better-photography"),StringView("BetterPhotography"),StringView("Anomaly"),StringView("1.0.0"),Load,Start,Stop,Unload,Update,Draw,nullptr};
    return Ok();
}
