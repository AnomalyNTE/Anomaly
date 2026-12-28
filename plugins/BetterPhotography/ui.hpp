#pragma once
#include <charconv>
#include <span>
#include <type_traits>

bool CameraUiReady(const AnomalyUiServiceV1& ui) {
    return ui.text && ui.button_enabled && ui.same_line && ui.separator && ui.checkbox && ui.input_text &&
        ui.begin_table && ui.end_table && ui.table_next_column;
}
void CameraItemWidth(const AnomalyUiServiceV1& ui,float width) {
    if(ui.set_next_item_width) ui.set_next_item_width(ui.user,width);
}

AnomalyUiLayoutMetricsV1 CameraLayout(const AnomalyUiServiceV1& ui) {
    AnomalyUiLayoutMetricsV1 metrics{sizeof(metrics)};
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,get_layout_metrics)+sizeof(ui.get_layout_metrics) &&
        ui.get_layout_metrics && ui.get_layout_metrics(ui.user,&metrics)) return metrics;
    metrics.available_width=640; metrics.available_height=420; metrics.font_size=16;
    return metrics;
}
float CameraTextWidth(const AnomalyUiServiceV1& ui,std::string_view value) {
    float width{},height{};
    if(ui.overlay_measure_text) ui.overlay_measure_text(ui.user,StringView(value),0,&width,&height);
    return std::ceil(width);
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
    if(measure && CameraTextWidth(ui,value)<=width) {
        ui.text(ui.user,StringView(value)); return;
    }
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
bool CameraChoice(const AnomalyUiServiceV1& ui,std::string_view caption,bool selected,bool enabled,float width=0) {
    if(ui.struct_size>=offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
        return ui.button_selected(ui.user,StringView(caption),width,0,selected,enabled)!=0;
    return ui.button_enabled(ui.user,StringView(caption),width,0,enabled)!=0;
}
Viewport CurrentViewport(const AnomalyUiServiceV1& ui) {
    float width{},height{};
    if(ui.overlay_viewport_size) ui.overlay_viewport_size(ui.user,&width,&height);
    if(!(width>=1 && width<=65536 && height>=1 && height<=65536)) return {};
    return {static_cast<std::uint32_t>(std::lround(width)),static_cast<std::uint32_t>(std::lround(height))};
}

// Hide our window while dragging. The host menu captures the mouse so the
// underlying game map stays in place and receives no click or pan.
void DrawMapSelection(Context& c,const AnomalyUiServiceV1& ui,const View& v,POINT origin) {
    auto& s=c.render.selection;
    AnomalyInputSnapshotV1 input{sizeof(input)};
    const auto view=CurrentViewport(ui);
    if(v.busy || !Same(v.world_handle,s.world) || !v.settings.top_down || !view.width ||
       c.input->snapshot(c.input->user,&input).code ||
       !(input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_MOUSE) || (input.mouse_buttons&2) ||
       (input.keys[VK_ESCAPE/8]&(1u<<(VK_ESCAPE%8)))) {
        s={};
        return;
    }
    const float x=std::clamp(input.mouse_x,0.f,float(view.width-1));
    const float y=std::clamp(input.mouse_y,0.f,float(view.height-1));
    const bool down=(input.mouse_buttons&1)!=0;
    if(!s.dragging && down) {s.x=x;s.y=y;s.dragging=true;}
    constexpr auto accent=ANOMALY_RGBA_V1(92,232,255,255);
    constexpr auto shade=ANOMALY_RGBA_V1(9,18,29,230);
    const auto hint=Text(c,"photo.map_drag","Drag on the world map to select an area. Right-click to cancel.");
    float w{},h{};
    ui.overlay_measure_text(ui.user,StringView(hint),0,&w,&h);
    const float left=std::max(10.f,(view.width-w)*.5f);
    ui.overlay_rect_filled(ui.user,left-10,12,w+20,h+16,shade,6);
    ui.overlay_text(ui.user,left,20,StringView(hint),0xffffffff,0);
    if(!s.dragging) return;
    const float x0=std::min(x,s.x),x1=std::max(x,s.x),y0=std::min(y,s.y),y1=std::max(y,s.y);
    ui.overlay_rect_filled(ui.user,x0,y0,x1-x0,y1-y0,ANOMALY_RGBA_V1(40,200,255,42),0);
    for(const float row:{y0,y1}) ui.overlay_line(ui.user,x0,row,x1,row,accent,2);
    for(const float col:{x0,x1}) ui.overlay_line(ui.user,col,y0,col,y1,accent,2);
    if(down) return;
    s.dragging=false;
    if(x1-x0<4 || y1-y0<4) return;
    // Input and overlays use client pixels. Slate AbsoluteToLocal expects
    // desktop coordinates, including the origin of a windowed game.
    Send(c,"map.frame",{{"world",s.world.id},{"generation",s.world.generation},{"revision",v.revision},
        {"a",{origin.x+x0,origin.y+y0}},{"b",{origin.x+x1,origin.y+y1}}});
    s={};
}

std::string PhotoSummary(Context& c,std::uint32_t width,std::uint32_t height,std::uint32_t columns,std::uint32_t rows) {
    const auto w=std::to_string(width),h=std::to_string(height),x=std::to_string(columns),y=std::to_string(rows),
        total=std::to_string(columns*rows);
    const std::array<std::string_view,5> args{w,h,x,y,total};
    return c.localizer.Format("photo.output","Output: {0} × {1} px  ·  {2} × {3} ({4} tiles)",args);
}

void DrawPhotoStatus(Context& c,const AnomalyUiServiceV1& ui,const PhotoSnapshot& shot) {
    const auto state=c.localizer.Text("photo.state."+shot.state,shot.state);
    const auto n=std::to_string(shot.frames),total=std::to_string(shot.total);
    const std::array<std::string_view,3> args{state,n,total};
    CameraText(ui,c.localizer.Format("photo.progress","{0}  ·  {1} / {2} tiles",args));
    const bool shooting=shot.state=="preparing" || shot.state=="recording" || shot.state=="finalizing";
    if(shooting) CameraText(ui,PhotoSummary(c,shot.width,shot.height,shot.columns,shot.rows));
    if(shot.total && shot.state=="recording" && ui.slider_float_enabled) {
        float progress=float(shot.frames)/float(shot.total);
        CameraItemWidth(ui,-1);
        ui.slider_float_enabled(ui.user,StringView("##photo-progress"),&progress,0,1,false);
    }
    if(shooting && ui.button_enabled(ui.user,StringView(Text(c,"photo.cancel","Cancel capture")),-1,0,true))
        Send(c,"camera.photo_cancel");
    if(!shot.path.empty()) CameraText(ui,shot.path);
    if(!shot.error.empty()) CameraText(ui,shot.error);
}

template<class T> struct PhotoField {
    const char* id;
    std::string caption;
    T& value;
    int low,high;
};

bool DrawPhotoSettings(Context& c,const AnomalyUiServiceV1& ui,const View& v,Viewport view,std::string& issue) {
    // Reserve the summary line and shutter even when the camera controls scroll.
    const auto body=CameraLayout(ui);
    const float footer=body.frame_height+body.font_size+3*body.item_spacing_y+1;
    const bool scroll=ui.begin_child && ui.end_child && body.available_height>footer+body.frame_height;
    const bool visible=!scroll || ui.begin_child(ui.user,StringView("photo-settings"),0,-footer,0);
    struct EndSettings {
        const AnomalyUiServiceV1& ui;
        bool opened;
        ~EndSettings(){if(opened) ui.end_child(ui.user);}
    } end{ui,scroll};
    if(!visible) return false;

    auto& r=c.render;
    auto& p=r.settings;
    const auto layout=CameraLayout(ui);
    const auto gap=layout.item_spacing_x;
    const auto width=layout.available_width;
    const auto text=[&](const std::string& value){CameraText(ui,value);};
    const auto label=[&](const char* key,const char* fallback){return Text(c,key,fallback);};
    const auto button=[&](const char* key,const char* fallback,bool enabled){
        const auto caption=label(key,fallback); return ui.button_enabled(ui.user,StringView(caption),0,0,enabled)!=0;
    };
    const auto same=[&]{ui.same_line(ui.user,0,-1);};
    const auto toggle=[&](const std::string& caption,bool& value){int flag=value;
        if(ui.checkbox(ui.user,StringView(caption),&flag)){value=flag!=0; return true;}return false;};
    bool changed{};
    const auto number=[&]<class T>(const PhotoField<T>& input){
        const auto& [id,caption,value,low,high]=input;
        constexpr int precision=std::is_integral_v<T>?0:2;
        auto [it,inserted]=r.numbers.try_emplace(id);
        auto& field=it->second;
        if(inserted || value!=field.last) {
            std::snprintf(field.buffer.data(),field.buffer.size(),"%.*f",precision,double(value)); field.last=value;
            field.valid=true;
        }
        CameraItemWidth(ui,-1);
        const auto flags=precision?ANOMALY_UI_TEXT_INPUT_V1_NONE:ANOMALY_UI_TEXT_INPUT_V1_DIGITS;
        if(ui.input_text(ui.user,StringView(id),field.buffer.data(),field.buffer.size(),flags)) {
            const std::string_view raw(field.buffer.data()); T parsed{};
            const auto result=std::from_chars(raw.data(),raw.data()+raw.size(),parsed);
            field.valid=result.ec==std::errc{} && result.ptr==raw.data()+raw.size() &&
                parsed>=T(low) && parsed<=T(high);
            if(field.valid && parsed!=value) {field.last=value=parsed;changed=true;}
        }
        if(!field.valid || value<T(low) || value>T(high)) {
            if(issue.empty()) {
                const auto min=std::to_string(low),max=std::to_string(high);
                const std::array<std::string_view,3> args{caption,min,max};
                issue=c.localizer.Format("photo.range","{0}: enter {1} to {2}",args);
            }
        }
    };
    // Keep labels on their own row: a preceding input changes the text baseline.
    const auto fields=[&](const char* id,const auto& items,int columns) {
        if(!ui.begin_table(ui.user,StringView(id),columns,ANOMALY_UI_TABLE_V1_NONE,0,0)) return;
        struct EndTable { const AnomalyUiServiceV1& ui; ~EndTable(){ui.end_table(ui.user);} } table{ui};
        for(std::size_t start=0;start<items.size();start+=columns) {
            const auto row=std::span(items).subspan(start,columns);
            for(const auto& item:row) {ui.table_next_column(ui.user);text(item.caption);}
            for(const auto& item:row) {ui.table_next_column(ui.user);number(item);}
        }
    };
    if(!v.error.empty()) text(v.error);
    else if(!v.message.empty()) text(v.message);
    else if(v.photo->total) {
        DrawPhotoStatus(c,ui,*v.photo);
        ui.separator(ui.user);
    }
    const auto perspective=label("photo.view","Perspective"),overhead=label("photo.overhead","Overhead");
    const auto freeze=label("photo.freeze","Freeze game time");
    const float switch_width=CameraTextWidth(ui,freeze)+1.7f*layout.frame_height+gap;
    const float mode_min=std::max(CameraTextWidth(ui,perspective),CameraTextWidth(ui,overhead))+2*layout.frame_padding_x;
    const bool inline_freeze=width>=2*mode_min+2*gap+switch_width;
    const float mode_width=std::floor((width-gap-(inline_freeze?switch_width+gap:0))*.5f);
    if(CameraChoice(ui,perspective,!p.top_down,true,mode_width) && p.top_down) {
        p.top_down=p.manual=p.stream_tiles=p.save_tiles=false;p.clearance_m=0;p.view_scale=2;changed=true;
        p.width=std::min<std::uint32_t>(p.width,p.SideLimit());
        p.height=std::min<std::uint32_t>(p.height,p.SideLimit());
    }
    same();
    if(CameraChoice(ui,overhead,p.top_down,true,mode_width) && !p.top_down) {
        p.top_down=true;p.manual=false;p.view_scale=0;changed=true;
    }
    if(inline_freeze) same();
    changed|=toggle(freeze,p.freeze_time);
    if(p.top_down) {
        changed|=toggle(label("photo.stream_tiles","Load detailed scenery for each tile"),p.stream_tiles);
        changed|=toggle(label("photo.save_tiles","Save separate PNG tiles with overlap"),p.save_tiles);
        const bool available=c.map_available && ui.overlay_line && ui.overlay_rect_filled &&
            ui.overlay_text && ui.overlay_measure_text && view.width;
        if(button("photo.map_select","Select on world map",available && v.ready && !c.picker.Busy()))
            r.selection={v.world_handle};
        if(!available) text(label("photo.map_unavailable","Map selection is unavailable. You can still enter a camera position."));
        else text(label("photo.map_help","Open the map first. The selection sets the aspect ratio."));
    } else {
        if(view.width) {
            const auto w=std::to_string(view.width),h=std::to_string(view.height);
            const std::array<std::string_view,2> args{w,h};
            text(c.localizer.Format("photo.framing","Current view  ·  {0} × {1} px",args));
        } else text(label("photo.size","Output size"));
        const auto custom=label("photo.custom","Custom");
        const int columns=width>=4*(CameraTextWidth(ui,custom)+2*layout.frame_padding_x)+3*gap?4:2;
        const float cell=std::floor((width-(columns-1)*gap)/columns);
        const auto scale=[&](const std::string& caption,std::uint32_t factor) {
            if(CameraChoice(ui,caption,p.view_scale==factor,true,cell) && p.view_scale!=factor) {
                p.view_scale=factor;p.manual=false;changed=true;
            }
        };
        scale(label("photo.scale2","2×"),2);same();scale(label("photo.scale3","3×"),3);
        if(columns==4) same();
        scale(label("photo.scale4","4×"),4);same();scale(custom,0);
    }

    using Count=PhotoField<std::uint32_t>;
    using Parameter=PhotoField<double>;
    const bool narrow=width<27*layout.font_size;
    const std::array sizes{
        Count{"##photo-w",label("photo.width","Width (px)"),p.width,64,p.SideLimit()},
        Count{"##photo-h",label("photo.height","Height (px)"),p.height,64,p.SideLimit()},
        Count{"##photo-tile",label("photo.tile","Tile limit (px)"),p.tile_size,512,4096},
        Count{"##photo-settle",label("photo.settle_frames","Settle frames"),p.settle_frames,1,8}
    };
    fields("photo-size",std::span(sizes).subspan(p.view_scale?2:0),p.view_scale || narrow?2:4);
    if(!p.view_scale) {
        if(p.top_down) {
            const Parameter span{"##photo-span",label("photo.span","Ground width (m)"),p.span_m,1,100000};
            text(span.caption);
            number(span);
            char height[48]{};
            std::snprintf(height,sizeof(height),"%.2f",p.span_m*p.height/p.width);
            const std::array<std::string_view,1> args{height};
            text(c.localizer.Format("photo.span_height","Ground height: {0} m",args));
        }
        changed|=toggle(label("photo.manual","Manual camera"),p.manual);
        if(!p.manual || !p.stream_tiles) p.clearance_m=0;
        if(p.manual) {
            if(!narrow) same();
            if(button("photo.copy","Use current position",v.camera_valid)) {
                p.camera=v.camera;if(p.top_down) p.camera.rotation={-90,-90,0};
                r.numbers.clear();changed=true;
            }
            constexpr int limit=1'000'000'000;
            fields("photo-position",std::array{
                Parameter{"##photo-x",label("photo.x","X (cm)"),p.camera.position[0],-limit,limit},
                Parameter{"##photo-y",label("photo.y","Y (cm)"),p.camera.position[1],-limit,limit},
                Parameter{"##photo-z",p.clearance_m?label("photo.ceiling","Survey Z (cm)"):label("photo.z","Camera Z (cm)"),p.camera.position[2],p.clearance_m?1:-limit,limit}
            },3);
            if(p.stream_tiles) {
                const Parameter clearance{"##photo-clearance",label("photo.clearance","Height above surface (m, 0 = fixed Z)"),p.clearance_m,0,10000};
                text(clearance.caption); number(clearance);
            }
            const std::array lens{
                Parameter{"##photo-yaw",label("key.yaw","Yaw (°)"),p.camera.rotation[1],-360,360},
                Parameter{"##photo-pitch",label("key.pitch","Pitch (°)"),p.camera.rotation[0],-90,90},
                Parameter{"##photo-roll",label("key.roll","Roll (°)"),p.camera.rotation[2],-360,360},
                Parameter{"##photo-fov",label("key.fov","FOV (°)"),p.camera.fov,5,170}
            };
            fields("photo-lens",std::span(lens).first(p.top_down?1:4),p.top_down?1:narrow?2:4);
        }
        if(p.top_down) text(label("photo.map_note","Use a height above the terrain. Tile loading waits for world cells, but detail depends on the available assets."));
    }
    const auto browse=label("photo.browse","Browse");
    const auto browse_width=std::max(5*layout.font_size,CameraTextWidth(ui,browse)+2*layout.frame_padding_x);
    text(label("photo.save","Save PNG to"));
    CameraItemWidth(ui,-(browse_width+gap));
    if(ui.input_text(ui.user,StringView("##photo-path"),r.photo_path.data(),r.photo_path.size(),0)) {
        auto candidate=p;candidate.path=r.photo_path.data();
        if(ValidPhoto(candidate)) {p.path=std::move(candidate.path);changed=true;}
    }
    same();
    if(ui.button_enabled(ui.user,StringView(browse),browse_width,0,!c.picker.Busy()))
        c.picker.Open(FilePicker::Kind::photo,p.path,label("photo.save","Save PNG to"),label("photo.file","PNG image"));
    return changed;
}

void DrawContents(Context& c,const AnomalyUiServiceV1& ui,const View& v) {
    if(!CameraUiReady(ui)) return;
    const auto& shot=*v.photo;
    if(v.busy) {
        DrawPhotoStatus(c,ui,shot);
        if(!v.error.empty()) CameraText(ui,v.error);
        return;
    }

    auto& r=c.render;
    auto& p=r.settings;
    const auto view=CurrentViewport(ui);
    std::string issue;
    const bool changed=DrawPhotoSettings(c,ui,v,view,issue);

    auto output=p;
    if(issue.empty()) {
        if(p.path!=r.photo_path.data()) issue=Text(c,"photo.path_error","Enter a file name ending in .png");
        else if(!ValidPhoto(p)) issue=Text(c,"photo.invalid","Check the PNG output path, dimensions and camera settings");
        else if(!SizeFromView(output,view)) issue=Text(c,"photo.viewport_error","Check the viewport size or choose a smaller scale.");
        else if(!v.capture_available) issue=Text(c,"photo.unavailable","Photo capture services are unavailable");
        else if(!v.ready) issue=Text(c,"status.waiting","Waiting for the current world");
        else if(!p.manual && !v.camera_valid) issue=Text(c,"camera.player_unavailable","The player camera is unavailable");
    }
    ui.separator(ui.user);
    if(issue.empty()) {
        const PhotoPlan plan(output,v.maximum_render_width,v.maximum_render_height);
        CameraText(ui,PhotoSummary(c,output.width,output.height,plan.columns,plan.rows));
    } else CameraText(ui,issue);
    if(CameraChoice(ui,Text(c,"photo.start","Capture PNG"),true,issue.empty() && !c.picker.Busy(),-1)) {
        Send(c,"camera.photo_export",{{"photo",EncodePhoto(p)},{"view_width",view.width},{"view_height",view.height}});
    } else if(changed && ValidPhoto(p))
        Send(c,"settings",{{"settings",EncodePhoto(p)},{"revision",v.revision}});
}
