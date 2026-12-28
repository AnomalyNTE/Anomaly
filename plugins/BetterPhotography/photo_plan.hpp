#pragma once
#include <anomaly/plugin_camera_model.hpp>
#include <nlohmann/json.hpp>

namespace better_photography {
using camera_capture::Finite;
using camera_capture::Pose;
using camera_capture::Vector;
struct PhotoCamera {
    Vector position{},rotation{};
    double fov{60};
};
struct Viewport {
    std::uint32_t width{},height{};
};
struct PhotoSettings {
    static constexpr int map_limit=131072,view_limit=65536;
    int SideLimit() const {return top_down?map_limit:view_limit;}
    std::string path{"camera.png"};
    std::uint32_t width{8192},height{4608},tile_size{4096},settle_frames{2};
    bool freeze_time{true},top_down{},manual{},stream_tiles{},save_tiles{};
    std::uint32_t view_scale{}; // 0 keeps the custom output dimensions.
    double span_m{1000},clearance_m{};
    PhotoCamera camera{{0,0,60000},{-90,-90,0},60};
};
inline bool ValidPhoto(const PhotoSettings& p) {
    if(p.path.size()<5 || p.path.size()>4096 ||
        std::any_of(p.path.begin(),p.path.end(),[](unsigned char c){return c<32;})) return false;
    auto ext=p.path.substr(p.path.size()-4);
    for(auto& c:ext) if(c>='A' && c<='Z') c+='a'-'A';
    const auto limit=static_cast<std::uint32_t>(p.SideLimit());
    return ext==".png" && p.width>=64 && p.width<=limit && p.height>=64 && p.height<=limit &&
        (!(p.stream_tiles || p.save_tiles) || p.top_down) &&
        (p.clearance_m==0 || (p.stream_tiles && p.manual && p.camera.position[2]>0 &&
                              p.clearance_m>0 && p.clearance_m<=10000)) &&
        p.tile_size>=512 && p.tile_size<=4096 && p.settle_frames>=1 && p.settle_frames<=8 &&
        (!p.view_scale || (p.view_scale>=2 && p.view_scale<=4 && !p.top_down && !p.manual)) &&
        p.span_m>=1 && p.span_m<=100000 && Finite(p.camera.position) && Finite(p.camera.rotation) &&
        p.camera.fov>=5 && p.camera.fov<=170;
}
// Resolve this on the shot copy only. Resizing the viewport shouldn't destroy
// the user's custom dimensions or change a job after the shutter is pressed.
inline bool SizeFromView(PhotoSettings& p,Viewport view) {
    if(!p.view_scale) return true;
    if(view.width<64 || view.height<64 ||
       view.width>PhotoSettings::view_limit/p.view_scale || view.height>PhotoSettings::view_limit/p.view_scale) return false;
    p.width=view.width*p.view_scale;
    p.height=view.height*p.view_scale;
    return true;
}
// Native world map, in centimetres. Keep square ground pixels, fitting the
// long edge to the chosen resolution even for a portrait selection.
inline bool FrameMap(PhotoSettings& p,const Vector& a,const Vector& b) {
    const double width=std::abs(b[0]-a[0]),height=std::abs(b[1]-a[1]);
    if(!Finite(a) || !Finite(b) || width<100 || height<100 || std::max(width,height)>1e7) return false;
    const double density=std::max(p.width,p.height)/std::max(width,height);
    const auto w=std::lround(width*density),h=std::lround(height*density);
    if(w<64 || h<64) return false;
    const double z=p.top_down && p.manual?p.camera.position[2]:std::max(a[2],b[2])+60000.;
    p.camera.position={(a[0]+b[0])*.5,(a[1]+b[1])*.5,z};
    p.camera.rotation={-90,-90,0};
    p.span_m=width/100.;
    p.width=static_cast<std::uint32_t>(w);
    p.height=static_cast<std::uint32_t>(h);
    p.top_down=p.manual=true;
    p.view_scale=0;
    return true;
}
inline nlohmann::json EncodePhoto(const PhotoSettings& p) {
    return {{"path",p.path},{"width",p.width},{"height",p.height},{"tile_size",p.tile_size},
        {"settle_frames",p.settle_frames},{"freeze_time",p.freeze_time},{"top_down",p.top_down},{"stream_tiles",p.stream_tiles},
        {"save_tiles",p.save_tiles},{"view_scale",p.view_scale},{"span_m",p.span_m},{"clearance_m",p.clearance_m},
        {"manual",p.manual},{"position",p.camera.position},{"rotation",p.camera.rotation},{"fov",p.camera.fov}};
}
inline PhotoSettings DecodePhoto(const nlohmann::json& j) {
    PhotoSettings p;
    const auto integer=[&](const char* key,std::uint32_t& v){
        const double n=j.value(key,double(v));
        if(!(n>=0 && n<=PhotoSettings::map_limit && n==std::trunc(n))) throw std::invalid_argument("Invalid photo dimension");
        v=static_cast<std::uint32_t>(n);
    };
    integer("width",p.width); integer("height",p.height);
    integer("tile_size",p.tile_size); integer("settle_frames",p.settle_frames);
    integer("view_scale",p.view_scale);
    p.path=j.value("path",p.path);
    p.freeze_time=j.value("freeze_time",true); p.top_down=j.value("top_down",false);
    p.stream_tiles=j.value("stream_tiles",false);
    p.save_tiles=j.value("save_tiles",false);
    p.clearance_m=j.value("clearance_m",0.);
    p.span_m=j.value("span_m",p.span_m); p.manual=j.value("manual",j.contains("position"));
    const auto vec=[&](const char* key,Vector& v){
        if(!j.contains(key)) return;
        const auto& a=j.at(key);
        if(!a.is_array() || a.size()!=3) throw std::invalid_argument("Invalid camera vector");
        a.get_to(v);
    };
    vec("position",p.camera.position); vec("rotation",p.camera.rotation);
    p.camera.fov=j.value("fov",p.camera.fov);
    if(!ValidPhoto(p)) throw std::invalid_argument("Invalid photo settings");
    return p;
}
inline nlohmann::json PhotoSchema() {
    using Json=nlohmann::json;
    const Json vec={{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"}}}};
    const Json dim={{"type","integer"},{"minimum",64},{"maximum",PhotoSettings::map_limit}};
    return {{"type","object"},{"additionalProperties",false},{"required",{"path"}},
        {"properties",{{"path",{{"type","string"},{"minLength",5},{"maxLength",4096}}},
            {"width",dim},{"height",dim},{"tile_size",{{"type","integer"},{"minimum",512},{"maximum",4096}}},
            {"settle_frames",{{"type","integer"},{"minimum",1},{"maximum",8}}},
            {"freeze_time",{{"type","boolean"}}},{"top_down",{{"type","boolean"}}},{"manual",{{"type","boolean"}}},
            {"stream_tiles",{{"type","boolean"}}},
            {"save_tiles",{{"type","boolean"}}},
            {"clearance_m",{{"type","number"},{"minimum",0},{"maximum",10000}}},
            {"view_scale",{{"type","integer"},{"enum",{0,2,3,4}}}},
            {"span_m",{{"type","number"},{"minimum",1},{"maximum",100000}}},
            {"position",vec},{"rotation",vec},{"fov",{{"type","number"},{"minimum",5},{"maximum",170}}}}}};
}

// Each core is padded on all sides. Keep identical render dimensions throughout
// the job so the shared GPU texture is imported only once. Crop the last strip.
struct PhotoPlan {
    static constexpr std::uint32_t guard=64,blend=24;
    PhotoSettings settings;
    std::uint32_t columns{},rows{},step_x{},step_y{};
    PhotoPlan(PhotoSettings p,std::uint32_t limit_x,std::uint32_t limit_y):settings(std::move(p)) {
        const auto& s=settings;
        if(!ValidPhoto(s) || limit_x<512 || limit_y<512) throw std::invalid_argument("Invalid capture size");
        auto ceil_div=[](std::uint32_t a,std::uint32_t b){return (a+b-1)/b;};
        // Avoid streaming the same neighbourhood for many thin rows on large maps.
        const auto strip_limit=s.save_tiles?limit_y:((s.stream_tiles?1024u:256u)<<20)/(3*s.width)-2*blend;
        // Always render separate close-ups, even when the GPU could fit a
        // whole upscaled view in one target. Smaller limits subdivide further.
        columns=std::max(s.view_scale,ceil_div(s.width,std::min(limit_x,s.tile_size)-2*guard));
        rows=std::max(s.view_scale,ceil_div(s.height,std::min(strip_limit,std::min(limit_y,s.tile_size)-2*guard)));
        step_x=ceil_div(s.width,columns); step_y=ceil_div(s.height,rows);
    }
    std::uint32_t Width() const {return step_x+2*guard;}
    std::uint32_t Height() const {return step_y+2*guard;}
    std::uint32_t Count() const {return columns*rows;}
    std::array<double,2> Offset(std::uint32_t index) const {
        return {(index%columns+.5)*step_x-settings.width*.5,(index/columns+.5)*step_y-settings.height*.5};
    }
    double OrthoWidth() const {return settings.span_m*100.*Width()/settings.width;}
    Pose Camera(std::uint32_t index) const {
        const auto& camera=settings.camera;
        Pose result{camera.position,camera.rotation};
        if(!settings.top_down) return result;
        const auto [x,y]=Offset(index);
        const auto yaw=camera.rotation[1]*std::numbers::pi/180.;
        const auto step=settings.span_m*100./settings.width;
        result.rotation={-90,camera.rotation[1],0};
        result.position[0]-=step*(std::sin(yaw)*x+std::cos(yaw)*y);
        result.position[1]+=step*(std::cos(yaw)*x-std::sin(yaw)*y);
        return result;
    }
    // UE's reversed-Z row-vector projection. Every tile has the same eye,
    // orientation and focal length in pixels. Shift just the principal point.
    using Matrix=std::array<double,16>;
    Matrix Projection(std::uint32_t index) const {
        const auto [x,y]=Offset(index);
        const auto focal=settings.width/std::tan(settings.camera.fov*std::numbers::pi/360.);
        return {focal/Width(),0,0,0, 0,focal/Height(),0,0,
            -2*x/Width(),2*y/Height(),0,1, 0,0,10.,0};
    }
};
}
