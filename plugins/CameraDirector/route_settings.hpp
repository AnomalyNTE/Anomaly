#pragma once
#include "route_document.hpp"

namespace camera_director {
struct Settings {
    RouteDocument route;
    CameraVideoSettings video;
    std::string route_file{"camera.json"};
    bool import_at_camera{true},build_enabled{},build_selected{};
    std::string build_order{"height"};
};
inline nlohmann::json EncodeSettings(const Settings& settings) {
    return {{"route",EncodeRouteDocument(settings.route)},{"video",EncodeCameraVideoSettings(settings.video)},
        {"route_file",settings.route_file},{"import_at_camera",settings.import_at_camera},
        {"build_enabled",settings.build_enabled},{"build_selected",settings.build_selected},{"build_order",settings.build_order}};
}
inline Settings DecodeSettings(const nlohmann::json& json) {
    Settings settings;
    settings.route=DecodeRouteDocument(json.at("route")); settings.video=DecodeCameraVideoSettings(json.at("video"));
    settings.route_file=json.at("route_file").get<std::string>();
    if(settings.route_file.ends_with(".anocam")) settings.route_file.replace(settings.route_file.size()-7,7,".json");
    settings.import_at_camera=json.at("import_at_camera").get<bool>();
    settings.build_enabled=json.at("build_enabled").get<bool>(); settings.build_selected=json.at("build_selected").get<bool>();
    settings.build_order=json.at("build_order").get<std::string>();
    if(settings.route_file.size()>4096 || settings.route_file.find('\0')!=std::string::npos ||
        (settings.build_order!="height" && settings.build_order!="groups")) throw std::runtime_error("Invalid camera settings");
    return settings;
}
inline nlohmann::json SettingsSchema() {
    auto route_schema=RouteDocumentSchema();
    // Existing saved settings had this redundant tag; new JSON omits it.
    route_schema["properties"]["format"]={{"type","string"}};
    return {{"type","object"},{"additionalProperties",false},
        {"required",{"route","video","route_file","import_at_camera","build_enabled","build_selected","build_order"}},
        {"properties",{{"route",route_schema},{"video",CameraVideoSettingsSchema()},
        {"route_file",{{"type","string"},{"maxLength",4096}}},{"import_at_camera",{{"type","boolean"}}},
        {"build_enabled",{{"type","boolean"}}},{"build_selected",{{"type","boolean"}}},
        {"build_order",{{"type","string"},{"enum",{"height","groups"}}}}}}};
}
}
