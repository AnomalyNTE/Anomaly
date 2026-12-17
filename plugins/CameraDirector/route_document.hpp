#pragma once
#include "camera_path.hpp"
#include <numbers>

namespace camera_director {
struct RouteOrigin {
    std::array<double,3> position{};
    double yaw{};
    std::string world;
    bool operator==(const RouteOrigin&) const = default;
};
struct RouteDocument {
    CameraPath path;
    bool relative{};
    RouteOrigin origin;
    bool operator==(const RouteDocument&) const = default;
};
inline bool ValidOrigin(const RouteOrigin& origin) {
    return std::all_of(origin.position.begin(),origin.position.end(),[](double v){return std::isfinite(v);}) &&
        std::isfinite(origin.yaw) && origin.world.size()<=1024 && origin.world.find('\0')==std::string::npos;
}
// Relative X/Y rotate about world Z by the anchor yaw; pitch/roll remain UE angles.
inline CameraKeyframe TransformKey(CameraKeyframe key,const RouteOrigin& origin,bool to_world) {
    const auto angle=origin.yaw*std::numbers::pi/180.0*(to_world?1:-1);
    auto p=key.position;
    if (!to_world) for(std::size_t a=0;a<3;++a) p[a]-=origin.position[a];
    key.position={p[0]*std::cos(angle)-p[1]*std::sin(angle),p[0]*std::sin(angle)+p[1]*std::cos(angle),p[2]};
    if (to_world) for(std::size_t a=0;a<3;++a) key.position[a]+=origin.position[a];
    key.rotation[1]=std::remainder(key.rotation[1]+(to_world?origin.yaw:-origin.yaw),360.0);
    return key;
}
inline CameraPath ResolveRoute(const RouteDocument& document) {
    auto path=document.path;
    if(document.relative) {
        for(auto& key:path.keyframes) key=TransformKey(key,document.origin,true);
        path.world=document.origin.world;
    }
    return path;
}
inline void SetCoordinateMode(RouteDocument& document,bool relative,const RouteOrigin& origin) {
    if(document.relative==relative) return;
    document.path=ResolveRoute(document);
    document.origin=origin;
    document.relative=relative;
    if(relative) {
        for(auto& key:document.path.keyframes) key=TransformKey(key,origin,false);
        document.path.world.clear();
    }
}
inline nlohmann::json EncodeOrigin(const RouteOrigin& origin) {
    return {{"position",origin.position},{"yaw",origin.yaw},{"world",origin.world}};
}
inline RouteOrigin DecodeOrigin(const nlohmann::json& json) {
    RouteOrigin origin;
    const auto& position=json.at("position");
    if(!position.is_array() || position.size()!=3) throw std::runtime_error("Invalid route origin");
    position.get_to(origin.position); origin.yaw=json.at("yaw").get<double>(); origin.world=json.value("world",std::string{});
    if(!ValidOrigin(origin)) throw std::runtime_error("Invalid route origin");
    return origin;
}
inline nlohmann::json EncodeRouteDocument(const RouteDocument& document) {
    if(!ValidOrigin(document.origin)) throw std::runtime_error("Invalid route origin");
    return {{"version",1},{"coordinates",document.relative?"relative":"absolute"},
        {"origin",EncodeOrigin(document.origin)},{"path",EncodeCameraPath(document.path)}};
}
inline RouteDocument DecodeRouteDocument(const nlohmann::json& json) {
    if(json.at("version")!=1 ||
        (json.at("coordinates")!="absolute" && json.at("coordinates")!="relative"))
        throw std::runtime_error("Unsupported camera route file");
    RouteDocument document;
    document.relative=json.at("coordinates")=="relative";
    document.path=DecodeCameraPath(json.at("path")); document.origin=DecodeOrigin(json.at("origin"));
    if(!ValidCameraPath(ResolveRoute(document))) throw std::runtime_error("Invalid resolved route");
    return document;
}
inline nlohmann::json OriginSchema() {
    return {{"type","object"},{"additionalProperties",false},{"required",{"position","yaw"}},
        {"properties",{{"position",{{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"}}}}},
        {"yaw",{{"type","number"}}},{"world",{{"type","string"},{"maxLength",1024}}}}}};
}
inline nlohmann::json RouteDocumentSchema() {
    return {{"type","object"},{"additionalProperties",false},{"required",{"version","coordinates","origin","path"}},
        {"properties",{{"version",{{"const",1}}},
        {"coordinates",{{"type","string"},{"enum",{"absolute","relative"}}}},
        {"origin",OriginSchema()},{"path",CameraPathSchema()}}}};
}
}
