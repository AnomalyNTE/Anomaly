#pragma once
#include <charconv>
bool CameraUiReady(const AnomalyUiServiceV1& ui) {
    return ui.text && ui.button_enabled && ui.same_line && ui.separator && ui.checkbox && ui.input_text &&
        ui.begin_child && ui.end_child && ui.begin_tab_bar && ui.end_tab_bar && ui.begin_tab_item && ui.end_tab_item &&
        ui.begin_table && ui.end_table && ui.table_next_row && ui.table_next_column;
}
void CameraItemWidth(const AnomalyUiServiceV1& ui,float width) {
    if(ui.set_next_item_width) ui.set_next_item_width(ui.user,width);
}

struct Table {
    const AnomalyUiServiceV1& ui; bool visible;
    Table(const AnomalyUiServiceV1& ui,const char* id,int columns,float width=0):ui(ui),
        visible(ui.begin_table(ui.user,StringView(id),columns,ANOMALY_UI_TABLE_V1_NONE,width,0)!=0) {}
    ~Table(){if(visible) ui.end_table(ui.user);}
    void Next(){ui.table_next_column(ui.user);}
    void Row(){ui.table_next_row(ui.user);}
};
std::string Decimal(double value,int precision=2) { char buffer[64]{}; std::snprintf(buffer,sizeof(buffer),"%.*f",precision,value); return buffer; }
AnomalyUiLayoutMetricsV1 CameraLayout(const AnomalyUiServiceV1& ui) {
    AnomalyUiLayoutMetricsV1 metrics{sizeof(metrics)};
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,get_layout_metrics)+sizeof(ui.get_layout_metrics) &&
        ui.get_layout_metrics && ui.get_layout_metrics(ui.user,&metrics)) return metrics;
    metrics.available_width=640; metrics.available_height=420; metrics.font_size=16;
    return metrics;
}
void CameraText(const AnomalyUiServiceV1& ui,std::string_view value) {
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped) {
        ui.text_wrapped(ui.user,StringView(value)); return;
    }
    // The scoped host proxy may advertise a full V1 table while leaving this
    // optional slot empty. Wrap through the base text callback in that case.
    const auto metrics=CameraLayout(ui);
    const auto width=std::max(80.0f,metrics.available_width-8);
    const bool measure=ui.struct_size>=offsetof(AnomalyUiServiceV1,overlay_measure_text)+sizeof(ui.overlay_measure_text) && ui.overlay_measure_text;
    std::size_t start{},at{}; float used{};
    while(at<value.size()) {
        const auto lead=static_cast<unsigned char>(value[at]);
        const auto count=std::min<std::size_t>(lead<0x80?1:lead<0xe0?2:lead<0xf0?3:4,value.size()-at);
        float character=metrics.font_size*(count==1?0.55f:1.0f),height{};
        if(measure) ui.overlay_measure_text(ui.user,StringView(value.substr(at,count)),0,&character,&height);
        if(value[at]=='\n' || (at>start && used+character>width)) {
            ui.text(ui.user,StringView(value.substr(start,at-start))); start=at; used=0;
            if(value[at]=='\n') { ++at; start=at; continue; }
        }
        used+=character; at+=count;
    }
    if(start<value.size() || value.empty()) ui.text(ui.user,StringView(value.substr(start)));
}
bool CameraSlider(const AnomalyUiServiceV1& ui,std::string_view id,float& value,float low,float high,bool enabled) {
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,slider_float_enabled)+sizeof(ui.slider_float_enabled) && ui.slider_float_enabled)
        return ui.slider_float_enabled(ui.user,StringView(id),&value,low,high,enabled)!=0;
    // Base sliders are interactive; never use one for a disabled timeline or
    // read-only export progress. The numeric status remains visible above it.
    return enabled && ui.slider_float && ui.slider_float(ui.user,StringView(id),&value,low,high)!=0;
}
bool CameraChoice(const AnomalyUiServiceV1& ui,std::string_view caption,bool selected,bool enabled,float width=0) {
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
        return ui.button_selected(ui.user,StringView(caption),width,0,selected,enabled)!=0;
    return ui.button_enabled(ui.user,StringView(caption),width,0,enabled)!=0;
}
void DrawContents(Context& c,const AnomalyUiServiceV1& ui,const View& v) {
    if(!CameraUiReady(ui)) return;
    auto& r=c.render;
    if(r.revision!=v.revision) {
        r.settings=v.settings; r.revision=v.revision;
        std::snprintf(r.route_path.data(),r.route_path.size(),"%s",v.settings.route_file.c_str());
        std::snprintf(r.video_path.data(),r.video_path.size(),"%s",v.settings.video.path.c_str());
    }
    auto& s=r.settings; auto& route=s.route; auto& path=route.path;
    const bool editing=!v.busy && !v.file_busy;
    const auto text=[&](const std::string& value){CameraText(ui,value);};
    const auto label=[&](const char* key,const char* fallback){return Text(c,key,fallback);};
    const auto button=[&](const char* key,const char* fallback,bool enabled=true,float width=0){
        const auto caption=label(key,fallback); return ui.button_enabled(ui.user,StringView(caption),width,0,enabled)!=0;
    };
    const auto choice=[&](const char* key,const char* fallback,bool selected,bool enabled=true){
        return CameraChoice(ui,label(key,fallback),selected,enabled);
    };
    const auto same=[&]{ui.same_line(ui.user,0,-1);};
    const auto toggle=[&](const char* key,const char* fallback,bool& value){int flag=value;
        if(ui.checkbox(ui.user,StringView(label(key,fallback)),&flag)){value=flag!=0; return true;}return false;};
    const auto number=[&](const char* id,const std::string& caption,double& value,double low,double high,int precision=2){
        if(!caption.empty()) text(caption); auto [it,inserted]=r.numbers.try_emplace(id);
        auto& field=it->second;
        if(inserted || (value!=field.last && !(ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT)))) {
            std::snprintf(field.buffer.data(),field.buffer.size(),"%.*f",precision,value); field.last=value;
        }
        CameraItemWidth(ui,-1);
        if(!ui.input_text(ui.user,StringView(std::string("##")+id),field.buffer.data(),field.buffer.size(),0)) return false;
        const std::string_view input(field.buffer.data()); double parsed{};
        const auto result=std::from_chars(input.data(),input.data()+input.size(),parsed);
        if(result.ec!=std::errc{} || result.ptr!=input.data()+input.size() || !std::isfinite(parsed) || parsed<low || parsed>high || parsed==value) return false;
        value=parsed; field.last=parsed; return true;
    };
    const auto open_picker=[&](FilePicker::Kind kind){
        c.picker.Open(kind,kind==FilePicker::Kind::video?s.video.path:s.route_file,
            kind==FilePicker::Kind::import_route?label("file.open","Import route"):kind==FilePicker::Kind::export_route?label("file.save","Export route"):label("video.save","MP4 output"),
            kind==FilePicker::Kind::video?label("file.mp4","MP4 video"):label("file.type","Camera route"));
    };
    bool changed{};
    if(button("file.open","Import route",editing && !c.picker.Busy())) open_picker(FilePicker::Kind::import_route);
    same(); if(button("file.save","Export route",!v.file_busy && !c.picker.Busy())) open_picker(FilePicker::Kind::export_route);
    same();
    const auto count=std::to_string(path.keyframes.size()),duration=Decimal(CameraPathDuration(path)/path.playback_rate);
    const std::array summary{std::string_view(count),std::string_view(duration)};
    text(c.localizer.Format("route.summary","{0} keys · {1} s",summary));
    ui.separator(ui.user);
    const bool playable=v.ready && path.keyframes.size()>=2 && !v.file_busy;
    const bool video_busy=v.video->state=="preparing" || v.video->state=="recording" || v.video->state=="finalizing";
    if(button(v.active && !v.paused?"playback.pause":"playback.play",v.active && !v.paused?"Pause":"Play",playable && v.arming.empty() && !video_busy && !v.building))
        Send(c,"camera.control",{{"action",v.active&&!v.paused?"pause":"play"}});
    same(); if(button("playback.stop","Stop",v.busy)) Send(c,"camera.control",{{"action","stop"}});
    same();
    const auto at=Decimal(v.active?v.time:v.video->route_time),end=Decimal(CameraPathDuration(path));
    const std::array times{std::string_view(at),std::string_view(end)};
    text(c.localizer.Format("playback.time","{0} / {1} s",times));
    float scrub=static_cast<float>(v.active?v.time:r.scrub);
    CameraItemWidth(ui,-1);
    if(CameraSlider(ui,"##timeline",scrub,0,static_cast<float>(std::max(0.001,CameraPathDuration(path))),
        playable && v.arming.empty() && (v.video->state=="idle" || v.video->state=="completed" || v.video->state=="cancelled" || v.video->state=="failed"))) {
        r.scrub=scrub; Send(c,"camera.control",{{"action","seek"},{"time",r.scrub}});
    }
    if(!v.error.empty()) text(v.error);
    else if(!v.message.empty()) text(v.message);
    if(!v.ready) text(label("status.waiting","Waiting for the current world"));
    if(!v.arming.empty()) text(label("status.preparing","Preparing camera"));
    if(!ui.begin_tab_bar(ui.user,StringView("camera-tabs"),0)) return;
    if(ui.begin_tab_item(ui.user,StringView(label("tab.route","Route")),nullptr,0,1)) {
        if(editing) {
            if(button("route.add","Add view",v.ready && v.camera_valid && path.keyframes.size()<MaximumCameraKeyframes)) {
                auto key=route.relative?TransformKey(v.camera,route.origin,false):v.camera;
                key.time=path.keyframes.empty()?0:path.keyframes.back().time+2;
                path.keyframes.push_back(key); if(!route.relative) path.world=v.world;
                r.selected=path.keyframes.size()-1; r.numbers.clear(); changed=true;
            }
            same(); if(button("route.replace","Replace view",v.camera_valid && r.selected<path.keyframes.size())) {
                auto key=route.relative?TransformKey(v.camera,route.origin,false):v.camera;
                key.time=path.keyframes[r.selected].time; path.keyframes[r.selected]=key; r.numbers.clear(); changed=true;
            }
            same(); if(button("route.remove","Remove key",r.selected<path.keyframes.size())) {
                path.keyframes.erase(path.keyframes.begin()+r.selected);
                if(!path.keyframes.empty()) { const auto start=path.keyframes.front().time; for(auto& key:path.keyframes) key.time-=start; }
                r.numbers.clear(); changed=true;
            }
        }
        const auto metrics=CameraLayout(ui);
        const auto list_width=std::clamp(metrics.available_width*0.26f,130.0f,220.0f);
        const auto height=std::max(1.0f,metrics.available_height-metrics.item_spacing_y-std::ceil(metrics.tab_bar_trailing_height)-2);
        if(ui.begin_child(ui.user,StringView("key-list"),list_width,height,0)) {
            for(std::size_t index=0;index<path.keyframes.size();++index) {
                const auto key=std::to_string(index+1),time=Decimal(path.keyframes[index].time);
                const std::array args{std::string_view(key),std::string_view(time)};
                const auto caption=c.localizer.Format("route.key","{0} · {1} s",args);
                if(CameraChoice(ui,caption,r.selected==index,true,-1)) { r.selected=index; r.numbers.clear(); }
            }
        }
        ui.end_child(ui.user); same();
        if(ui.begin_child(ui.user,StringView("key-inspector"),0,height,0)) {
            if(!path.keyframes.empty()) {
                r.selected=std::min(r.selected,path.keyframes.size()-1); auto& key=path.keyframes[r.selected];
                if(editing) {
                    if(Table table{ui,"key-time",2};table.visible) {
                        table.Next(); text(label("key.time","Time (s)"));
                        table.Next(); text(label("key.fov","FOV (deg)"));
                        table.Row();
                        table.Next(); if(r.selected) changed|=number("key-time",{},key.time,
                            path.keyframes[r.selected-1].time+0.001,r.selected+1<path.keyframes.size()?path.keyframes[r.selected+1].time-0.001:86400,3);
                        else ui.button_enabled(ui.user,StringView("0.000"),-1,0,0);
                        table.Next(); changed|=number("key-fov",{},key.fov,5,170,1);
                    }
                    text(route.relative?label("key.local","Local position (cm)"):label("key.world","World position (cm)"));
                    if(Table table{ui,"key-position",3};table.visible) {
                        for(const auto axis:{"X","Y","Z"}) { table.Next();text(axis); }
                        table.Row();
                        for(std::size_t axis=0;axis<3;++axis) {
                            table.Next(); const char* id=axis==0?"position-x":axis==1?"position-y":"position-z";
                            changed|=number(id,{},key.position[axis],-1e12,1e12);
                        }
                    }
                    if(Table table{ui,"key-rotation",3};table.visible) {
                        table.Next();text(label("key.pitch","Pitch (deg)"));table.Next();text(label("key.yaw","Yaw (deg)"));table.Next();text(label("key.roll","Roll (deg)"));
                        table.Row();
                        table.Next(); changed|=number("pitch",{},key.rotation[0],-360000,360000);
                        table.Next(); changed|=number("yaw",{},key.rotation[1],-360000,360000);
                        table.Next(); changed|=number("roll",{},key.rotation[2],-360000,360000);
                    }
                } else {
                    const auto time=Decimal(key.time),fov=Decimal(key.fov,1);
                    const std::array args{std::string_view(time),std::string_view(fov)};
                    text(c.localizer.Format("key.readonly","{0} s · FOV {1}°",args));
                    if(button("key.preview","Preview key",v.active)) Send(c,"camera.control",{{"action","seek"},{"time",key.time}});
                }
            } else text(label("route.empty","Add the current view to start a route"));
        }
        ui.end_child(ui.user); ui.end_tab_item(ui.user);
    }
    if(ui.begin_tab_item(ui.user,StringView(label("tab.settings","Coordinates & timing")),nullptr,0,1)) {
        if(editing) {
            if(choice("coordinates.absolute","Absolute",!route.relative) && route.relative) {
                SetCoordinateMode(route,false,route.origin); r.numbers.clear(); changed=true;
            }
            same(); if(choice("coordinates.relative","Relative",route.relative,v.camera_valid) && !route.relative) {
                SetCoordinateMode(route,true,{v.camera.position,v.camera.rotation[1],v.world}); r.numbers.clear(); changed=true;
            }
            if(route.relative) {
                if(button("origin.camera","Anchor at current view",v.camera_valid)) { route.origin={v.camera.position,v.camera.rotation[1],v.world}; r.numbers.clear(); changed=true; }
                same(); if(button("origin.selection","Anchor at selection",v.creative_available)) Send(c,"creative.origin");
                if(Table table{ui,"origin-position",3};table.visible) {
                    for(const auto axis:{"X (cm)","Y (cm)","Z (cm)"}) { table.Next();text(axis); }
                    table.Row();
                    for(std::size_t a=0;a<3;++a) {
                        table.Next(); changed|=number(a==0?"origin-x":a==1?"origin-y":"origin-z",{},route.origin.position[a],-1e12,1e12);
                    }
                }
                changed|=number("origin-yaw",label("origin.yaw","Anchor yaw (deg)"),route.origin.yaw,-360000,360000);
            }
            changed|=toggle("file.at_camera","Import relative route at current view",s.import_at_camera);
            ui.separator(ui.user);
            changed|=toggle("route.timelapse","Timelapse",path.timelapse);
            if(path.timelapse) changed|=number("interval",label("route.interval","Capture interval (real seconds)"),path.sample_interval,0.001,60,3);
            if(Table table{ui,"route-timing",2};table.visible) {
                table.Next(); changed|=number("rate",label("route.rate","Playback speed"),path.playback_rate,0.01,100);
                table.Next(); changed|=toggle("route.loop","Loop preview",path.loop);
                changed|=toggle("route.smooth","Smooth path",path.smooth);
            }
        }
        ui.end_tab_item(ui.user);
    }
    if(ui.begin_tab_item(ui.user,StringView(label("tab.video","MP4 export")),nullptr,0,1)) {
        const auto& video=*v.video;
        const bool exporting=video.state=="preparing" || video.state=="recording" || video.state=="finalizing";
        if(editing) {
            const std::uint32_t quality_scale=s.video.width*2<=v.maximum_render_width && s.video.height*2<=v.maximum_render_height?2:1;
            if(choice("video.standard","Standard",s.video.render_scale==1 && s.video.settle_frames==1 && s.video.capture_fps==s.video.fps)) {
                s.video.render_scale=1;s.video.settle_frames=1;s.video.capture_fps=s.video.fps;r.numbers.clear();changed=true;
            }
            same();if(choice("video.high_quality","High quality",s.video.render_scale==quality_scale && s.video.settle_frames==4 && s.video.capture_fps==5)) {
                s.video.render_scale=quality_scale;s.video.settle_frames=4;s.video.capture_fps=5;r.numbers.clear();changed=true;
            }
            text(label("video.path","Output file")); CameraItemWidth(ui,-1);
            if(ui.input_text(ui.user,StringView("##video-path"),r.video_path.data(),r.video_path.size(),0)) {
                auto candidate=s.video; candidate.path=r.video_path.data(); if(ValidCameraVideoSettings(candidate)) { s.video=candidate; changed=true; }
            }
            if(button("video.browse","Choose MP4 file",!c.picker.Busy())) open_picker(FilePicker::Kind::video);
            if(Table table{ui,"video-dimensions",3};table.visible) {
                table.Next();text(label("video.width","Width"));table.Next();text(label("video.height","Height"));table.Next();text(label("video.fps","Output FPS"));
                table.Row();
                table.Next(); double width=s.video.width; if(number("video-width",{},width,64,1920,0) && std::trunc(width)==width && static_cast<int>(width)%2==0) {s.video.width=static_cast<std::uint32_t>(width);changed=true;}
                table.Next(); double height=s.video.height; if(number("video-height",{},height,64,1080,0) && std::trunc(height)==height && static_cast<int>(height)%2==0) {s.video.height=static_cast<std::uint32_t>(height);changed=true;}
                table.Next(); double fps=s.video.fps; if(number("video-fps",{},fps,1,60,0) && std::trunc(fps)==fps) {s.video.fps=static_cast<std::uint32_t>(fps);changed=true;}
            }
            if(Table table{ui,"video-quality",3};table.visible) {
                table.Next();text(label("video.capture_fps","Capture FPS limit"));table.Next();text(label("video.render_scale","Render scale"));table.Next();text(label("video.settle_frames","Settle frames"));
                table.Row();
                table.Next();double capture=s.video.capture_fps;if(number("capture-fps",{},capture,1,60,0) && std::trunc(capture)==capture){s.video.capture_fps=static_cast<std::uint32_t>(capture);changed=true;}
                table.Next();double scale=s.video.render_scale;if(number("render-scale",{},scale,1,quality_scale,0) && std::trunc(scale)==scale){s.video.render_scale=static_cast<std::uint32_t>(scale);changed=true;}
                table.Next();double settle=s.video.settle_frames;if(number("settle-frames",{},settle,1,8,0) && std::trunc(settle)==settle){s.video.settle_frames=static_cast<std::uint32_t>(settle);changed=true;}
            }
            const auto rw=std::to_string(CameraVideoRenderWidth(s.video)),rh=std::to_string(CameraVideoRenderHeight(s.video));
            changed|=toggle("video.sync_game_time","Synchronize game time",s.video.sync_game_time);
            const auto ow=std::to_string(s.video.width),oh=std::to_string(s.video.height);
            const std::array sizes{std::string_view(rw),std::string_view(rh),std::string_view(ow),std::string_view(oh)};
            text(c.localizer.Format("video.render_size","Render {0} x {1} -> output {2} x {3}",sizes));
            if(quality_scale==1) text(label("video.core_upgrade","Restart with the updated core to enable 2x supersampling at this output size"));
            double bitrate=s.video.bitrate/1000000.0;
            if(number("video-bitrate",label("video.bitrate","Bitrate (Mbps)"),bitrate,0.1,100,1)) {s.video.bitrate=static_cast<std::uint32_t>(bitrate*1000000);changed=true;}
            ui.separator(ui.user);
            changed|=toggle("build.enabled","Build progressively",s.build_enabled);
            if(s.build_enabled) {
                changed|=toggle("build.selected","Selected objects only",s.build_selected);
                if(choice("build.height","Bottom to top",s.build_order=="height") && s.build_order!="height") {s.build_order="height";changed=true;}
                same(); if(choice("build.groups","Group order",s.build_order=="groups") && s.build_order!="groups") {s.build_order="groups";changed=true;}
                text(v.creative_available?label("build.connected","CreativeMode connected"):label("build.disconnected","Enable CreativeMode to record construction"));
            }
        }
        ui.separator(ui.user);
        if(button("video.export","Export MP4",(!v.busy || v.active) && !v.file_busy && v.arming.empty() && !v.building && playable && (!s.build_enabled || v.creative_available))) Send(c,"camera.video_export",{{"video",EncodeCameraVideoSettings(s.video)}});
        same(); if(button("video.cancel","Cancel",exporting || !v.arming.empty())) Send(c,"camera.video_cancel");
        const auto key=std::string("video.state.")+video.state;
        text(c.localizer.Text(key,video.state));
        if(video.total) {
            float progress=static_cast<float>(video.frames)/static_cast<float>(video.total); CameraItemWidth(ui,-1);
            CameraSlider(ui,"##video-progress",progress,0,1,false);
            const auto frames=std::to_string(video.frames),total=std::to_string(video.total);
            const std::array args{std::string_view(frames),std::string_view(total)};
            text(c.localizer.Format("video.frames","{0} / {1} frames",args));
            if(exporting && video.time_sync) {
                const auto seconds=Decimal(video.game_seconds,2);
                const std::array time_args{std::string_view(seconds)};
                text(c.localizer.Format("video.game_time","Game time: {0} s",time_args));
            }
            if(exporting && video.settle_total>1) {
                const auto settled=std::to_string(video.settled),target=std::to_string(video.settle_total);
                const std::array samples{std::string_view(settled),std::string_view(target)};
                text(c.localizer.Format("video.settling","Settling {0} / {1}",samples));
            }
        }
        if(!video.path.empty()) text(video.path);
        if(!video.error.empty()) text(video.error);
        ui.end_tab_item(ui.user);
    }
    ui.end_tab_bar(ui.user);
    if(changed && ValidCameraPath(ResolveRoute(s.route)) && ValidCameraVideoSettings(s.video))
        Send(c,"settings",{{"settings",EncodeSettings(s)},{"revision",v.revision}});
}
