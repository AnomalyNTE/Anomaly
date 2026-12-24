#pragma once
// Included in CreativeMode's private namespace, all handlers run on Game.
namespace camera_bridge {
using Json=nlohmann::json;
using namespace anomaly::plugins::camera_creative;
void WarnRestore(Context& c,std::size_t failures) noexcept {
    try {
        if(failures && c.core && c.core->log) {
            const auto count=std::to_string(failures);const std::array args{std::string_view(count)};
            const auto message=c.localizer.Format("camera.restore_failed","Could not restore visibility for {0} camera capture objects",args);
            c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,anomaly::sdk::StringView(message));
        }
    } catch(...) {}
}
bool Restore(Context& c,std::size_t maximum=128) {
    auto& build=c.camera_build;
    build.restoring=true;
    std::size_t examined{};
    bool hidden_changed{};
    while(build.restore_cursor<build.original.size() && examined++<maximum) {
        const auto [id,hidden]=build.original[build.restore_cursor++];
        const auto idx = c.items.FindIndex(id);
        try {
            if(idx && c.engine->Alive(c.items[*idx]) && c.items[*idx].item.hidden!=hidden) {
                auto& item = c.items.MutableAt(*idx);
                c.engine->SetHidden(item,hidden); item.item.hidden=hidden;
                if(hidden) hidden_changed |= c.hidden_ids.insert(id).second;
                else hidden_changed |= (c.hidden_ids.erase(id) != 0);
            }
        } catch(...) {++build.restore_failures;}
    }
    if (hidden_changed) { ++c.hidden_revision; ++c.scene_revision; }
    if(build.restore_cursor!=build.original.size()) return false;
    WarnRestore(c,build.restore_failures);c.camera_build={}; return true;
}
void Stop(Context& c) noexcept {
    try {Restore(c,std::numeric_limits<std::size_t>::max());}
    catch(...) {WarnRestore(c,1);c.camera_build={};}
    c.external_camera=false;
}
void Expire(Context& c) {
    if(c.external_camera && GetTickCount64()>c.external_camera_deadline) { c.external_camera=false; c.camera_build.restoring=c.camera_build.active; }
}
void Tick(Context& c) {
    Expire(c);
    if(c.camera_build.restoring) Restore(c);
}
Json Dispatch(Context& c,const Json& query) {
    if(!c.ready || !c.engine) throw std::runtime_error("CreativeMode world is unavailable");
    const auto action=query.value("action",std::string("status"));
    Expire(c);
    // Read-only discovery from a newly loaded consumer must not keep the old
    // generation's visibility lease alive. Only its active work renews it.
    if(c.external_camera && action!="status") c.external_camera_deadline=GetTickCount64()+5000;
    if(action=="heartbeat") return {{"acquired",c.external_camera},{"building",c.camera_build.active}};
    if(action=="status") {
        Json origin=nullptr;
        if(!c.selected_ids.empty()) {
            Vector minimum{1e300,1e300,1e300},maximum{-1e300,-1e300,-1e300};
            bool any{};
            for(const auto id:c.selected_ids) if(const auto* item=c.items.Find(id)) {
                any=true;
                for(std::size_t a=0;a<3;++a) { minimum[a]=std::min(minimum[a],item->center[a]-item->extent[a]); maximum[a]=std::max(maximum[a],item->center[a]+item->extent[a]); }
            }
            if(any) {
                Vector center{}; for(std::size_t a=0;a<3;++a) center[a]=(minimum[a]+maximum[a])/2;
                origin={{"position",center},{"yaw",SelectionPose(c).rotation[1]},{"world",c.world_path}};
            }
        }
        return {{"available",true},{"world",c.world_path},{"count",c.items.size()},
            {"selected",c.selected_ids.size()},{"origin",origin},{"acquired",c.external_camera},
            {"building",c.camera_build.active}};
    }
    if(action=="acquire") { c.external_camera=true; c.external_camera_deadline=GetTickCount64()+5000; return {{"acquired",true}}; }
    if(action=="release") { if(c.camera_build.active && !Restore(c)) return {{"acquired",true},{"restored",false}}; c.external_camera=false; return {{"acquired",false},{"restored",true}}; }
    if(action=="build.end") { const auto restored=Restore(c); return {{"restored",restored}}; }
    if(action=="build.begin") {
        if(!c.external_camera) throw std::runtime_error(c.localizer.Text("camera.lease_required","Acquire the camera lease before construction capture"));
        // A ready selection assembly is stable ownership, not an edit in flight.
        if(c.camera_build.active || c.history_replay || c.history.Current() || HistoryBatch(c) ||
            c.preview || c.blueprint_preview || c.nearby_job || c.waiting_command ||
            (c.selection_assembly && !c.selection_assembly->Ready()))
            throw std::runtime_error(c.localizer.Text("mcp.error_busy","Another scene operation is still running; poll status before editing again"));
        const bool selection=query.value("selected_only",false);
        const auto order=query.value("order",std::string("height"));
        if(order!="height" && order!="groups") throw std::runtime_error("Invalid build order");
        std::vector<const LiveItem*> items;
        if (selection) {
            items.reserve(c.selected_ids.size());
            for (const auto id : c.selected_ids) if (const auto* item = c.items.Find(id); item && !item->item.hidden) items.push_back(item);
        } else {
            items.reserve(c.items.size());
            c.items.ForEach([&](std::size_t, const LiveItem& item) { if (!item.item.hidden) items.push_back(&item); });
        }
        if(items.empty()) throw std::runtime_error(c.localizer.Text("camera.no_objects","No visible CreativeMode objects to record"));
        std::stable_sort(items.begin(),items.end(),[&](const auto* a,const auto* b){
            if(order=="groups" && a->item.group!=b->item.group) return a->item.group<b->item.group;
            const auto za=a->center[2]-a->extent[2],zb=b->center[2]-b->extent[2];
            return za==zb?a->id<b->id:za<zb;
        });
        for(const auto* item:items) c.camera_build.original.emplace_back(item->id,item->item.hidden);
        c.camera_build.active=true; c.camera_build.visible=items.size();
        return {{"total",items.size()}};
    }
    if(action=="build.step") {
        if(!c.external_camera || !c.camera_build.active || c.camera_build.restoring)
            throw std::runtime_error(c.localizer.Text("camera.build_inactive","Construction capture is inactive or restoring visibility"));
        const auto visible=query.at("visible").get<std::size_t>();
        const auto total=c.camera_build.original.size();
        if(visible>total) throw std::runtime_error("Invalid visible object count");
        std::size_t changes{};
        bool hidden_changed{};
        while(c.camera_build.visible!=visible && changes++<128) {
            const bool reveal=c.camera_build.visible<visible;
            const auto index=reveal?c.camera_build.visible: c.camera_build.visible-1;
            const auto id=c.camera_build.original[index].first;
            if (const auto idx = c.items.FindIndex(id); idx && c.engine->Alive(c.items[*idx])) {
                auto& item = c.items.MutableAt(*idx);
                c.engine->SetHidden(item,!reveal); item.item.hidden=!reveal;
                if(reveal) hidden_changed |= (c.hidden_ids.erase(id) != 0);
                else hidden_changed |= c.hidden_ids.insert(id).second;
            }
            if(reveal) ++c.camera_build.visible; else --c.camera_build.visible;
        }
        if (hidden_changed) { ++c.hidden_revision; ++c.scene_revision; }
        return {{"visible",c.camera_build.visible},{"total",total},{"settled",c.camera_build.visible==visible}};
    }
    throw std::runtime_error("Unknown camera IPC operation");
}
AnomalyStatusV1 ANOMALY_CALL Invoke(void* raw,const AnomalyIpcRequestContextV1* request,
    AnomalyByteSpanV1 input,AnomalyMutableByteSpanV1 output,std::size_t* size) noexcept {
    if(!raw || !request || request->struct_size<sizeof(*request) || !size ||
        !input.data || (output.size && !output.data)) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *size=0;
    if(std::string_view(request->caller_plugin_id.data?request->caller_plugin_id.data:"",request->caller_plugin_id.size)!="anomaly.camera-director")
        return {ANOMALY_STATUS_V1_PERMISSION_DENIED};
    auto& c=*static_cast<Context*>(raw);
    if(!c.framework->is_game_thread(c.framework->user)) return {ANOMALY_STATUS_V1_UNAVAILABLE};
    try {
        Json response;
        try { response=Dispatch(c,Json::parse(input.data,input.data+input.size)); }
        catch(const std::exception& e) { response={{"error",e.what()}}; }
        const auto bytes=response.dump(); if(bytes.size()>output.size) return {ANOMALY_STATUS_V1_BUFFER_TOO_SMALL};
        std::memcpy(output.data,bytes.data(),bytes.size()); *size=bytes.size(); return anomaly::sdk::Ok();
    } catch(...) { return {ANOMALY_STATUS_V1_FAILED}; }
}
void Register(Context& c) {
    if(!c.inspector_ipc) return;
    AnomalyIpcEndpointDescriptorV1 spec{sizeof(spec)};
    spec.endpoint_id=Endpoint; spec.major_version=1; spec.request_schema=Request; spec.response_schema=Response;
    spec.modes=ANOMALY_IPC_MODE_V1_ASYNC_REQUEST; spec.affinity=ANOMALY_IPC_AFFINITY_V1_GAME;
    spec.timeout_milliseconds=2000; spec.maximum_request_bytes=MaximumBytes; spec.maximum_response_bytes=MaximumBytes; spec.maximum_queue_depth=8;
    c.inspector_ipc->register_endpoint(c.inspector_ipc->user,&spec,Invoke,&c,&c.camera_endpoint);
}
}
