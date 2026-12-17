#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace camera_director {
inline constexpr std::size_t MaximumCameraKeyframes = 128;
inline constexpr double MaximumCameraPathTime = 86400.0;
struct CameraKeyframe {
    std::array<double,3> position{}, rotation{}; // World centimeters; UE pitch, yaw, roll in degrees.
    double fov{60}, time{}; // Horizontal degrees; seconds on the route timeline.
    bool operator==(const CameraKeyframe&) const = default;
};
struct CameraPath {
    std::vector<CameraKeyframe> keyframes;
    bool smooth{true}, loop{}, timelapse{};
    double sample_interval{1}, playback_rate{1};
    std::string world;
    bool operator==(const CameraPath&) const = default;
};
struct CameraVideoSettings {
    std::string path{"camera.mp4"};
    std::uint32_t width{1920}, height{1080}, fps{60}, bitrate{20000000};
    std::uint32_t capture_fps{60},render_scale{1},settle_frames{1};
    bool sync_game_time{true};
    bool operator==(const CameraVideoSettings&) const = default;
};
inline double CameraPathDuration(const CameraPath& path) {
    return path.keyframes.empty() ? 0.0 : path.keyframes.back().time;
}
inline bool ValidCameraKeyframe(const CameraKeyframe& frame) {
    const auto finite = [](double value) { return std::isfinite(value); };
    return std::all_of(frame.position.begin(),frame.position.end(),finite) &&
        std::all_of(frame.rotation.begin(),frame.rotation.end(),finite) &&
        std::isfinite(frame.fov) && frame.fov >= 5 && frame.fov <= 170 &&
        std::isfinite(frame.time) && frame.time >= 0 && frame.time <= MaximumCameraPathTime;
}
inline bool ValidCameraPath(const CameraPath& path) {
    if (path.keyframes.size() > MaximumCameraKeyframes || path.world.size() > 1024 ||
        path.world.find('\0') != std::string::npos ||
        !std::isfinite(path.sample_interval) || path.sample_interval < 0.001 || path.sample_interval > 60 ||
        !std::isfinite(path.playback_rate) || path.playback_rate < 0.01 || path.playback_rate > 100) return false;
    for (std::size_t index = 0; index < path.keyframes.size(); ++index) {
        const auto& frame = path.keyframes[index];
        if (!ValidCameraKeyframe(frame) || (index ? frame.time <= path.keyframes[index-1].time : frame.time != 0))
            return false;
    }
    return true;
}
inline bool ValidCameraVideoSettings(const CameraVideoSettings& settings) {
    const auto& path = settings.path;
    if (path.size() < 5 || path.size() > 4096 || path.find('\0') != std::string::npos ||
        std::any_of(path.begin(),path.end(),[](unsigned char ch) { return ch < 0x20; })) return false;
    std::string extension = path.substr(path.size()-4);
    for (auto& ch : extension) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch-'A'+'a');
    return extension == ".mp4" && settings.width >= 64 && settings.width <= 1920 && !(settings.width % 2) &&
        settings.height >= 64 && settings.height <= 1080 && !(settings.height % 2) &&
        settings.fps >= 1 && settings.fps <= 60 && settings.bitrate >= 100000 && settings.bitrate <= 100000000 &&
        settings.capture_fps>=1 && settings.capture_fps<=60 && settings.render_scale>=1 && settings.render_scale<=2 &&
        settings.settle_frames>=1 && settings.settle_frames<=8;
}
inline nlohmann::json EncodeCameraPath(const CameraPath& path) {
    if (!ValidCameraPath(path)) throw std::runtime_error("Invalid camera route");
    auto frames = nlohmann::json::array();
    for (const auto& frame : path.keyframes)
        frames.push_back({{"position",frame.position},{"rotation",frame.rotation},{"fov",frame.fov},{"time",frame.time}});
    return {{"keyframes",std::move(frames)},{"smooth",path.smooth},{"loop",path.loop},{"timelapse",path.timelapse},
        {"sample_interval",path.sample_interval},{"playback_rate",path.playback_rate},{"world",path.world}};
}
inline CameraPath DecodeCameraPath(const nlohmann::json& json) {
    CameraPath result;
    const auto& frames = json.at("keyframes");
    if (!frames.is_array() || frames.size() > MaximumCameraKeyframes) throw std::runtime_error("Invalid camera keyframes");
    for (const auto& entry : frames) {
        CameraKeyframe frame;
        const auto& position = entry.at("position"); const auto& rotation = entry.at("rotation");
        if (!position.is_array() || position.size() != 3 || !rotation.is_array() || rotation.size() != 3)
            throw std::runtime_error("Invalid camera keyframe vector");
        position.get_to(frame.position); rotation.get_to(frame.rotation);
        entry.at("time").get_to(frame.time); frame.fov = entry.value("fov",60.0);
        result.keyframes.push_back(frame);
    }
    result.smooth = json.value("smooth",true); result.loop = json.value("loop",false);
    result.timelapse = json.value("timelapse",false);
    result.sample_interval = json.value("sample_interval",1.0); result.playback_rate = json.value("playback_rate",1.0);
    result.world = json.value("world",std::string{});
    if (!ValidCameraPath(result)) throw std::runtime_error("Invalid camera route");
    return result;
}
inline nlohmann::json CameraPathSchema() {
    const nlohmann::json vector = {{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"}}}};
    const nlohmann::json frame = {{"type","object"},{"additionalProperties",false},{"required",{"position","rotation","time"}},
        {"properties",{{"position",vector},{"rotation",vector},
            {"fov",{{"type","number"},{"minimum",5},{"maximum",170}}},
            {"time",{{"type","number"},{"minimum",0},{"maximum",MaximumCameraPathTime}}}}}};
    return {{"type","object"},{"additionalProperties",false},{"required",{"keyframes"}},
        {"properties",{{"keyframes",{{"type","array"},{"maxItems",MaximumCameraKeyframes},{"items",frame}}},
            {"smooth",{{"type","boolean"}}},{"loop",{{"type","boolean"}}},{"timelapse",{{"type","boolean"}}},
            {"sample_interval",{{"type","number"},{"minimum",0.001},{"maximum",60}}},
            {"playback_rate",{{"type","number"},{"minimum",0.01},{"maximum",100}}},
            {"world",{{"type","string"},{"maxLength",1024}}}}}};
}
inline nlohmann::json EncodeCameraVideoSettings(const CameraVideoSettings& settings) {
    if (!ValidCameraVideoSettings(settings)) throw std::runtime_error("Invalid camera video settings");
    return {{"path",settings.path},{"width",settings.width},{"height",settings.height},{"fps",settings.fps},{"bitrate",settings.bitrate},
        {"capture_fps",settings.capture_fps},{"render_scale",settings.render_scale},{"settle_frames",settings.settle_frames},{"sync_game_time",settings.sync_game_time}};
}
inline CameraVideoSettings DecodeCameraVideoSettings(const nlohmann::json& json) {
    CameraVideoSettings result;
    result.path = json.value("path",result.path);
    const auto integer = [&](const char* key,std::uint32_t fallback,std::uint32_t maximum) {
        const auto entry = json.find(key);
        if (entry == json.end()) return fallback;
        if (!entry->is_number()) throw std::runtime_error("Invalid camera video integer");
        const auto value = entry->get<double>();
        if (!std::isfinite(value) || value < 0 || value > maximum || std::trunc(value) != value)
            throw std::runtime_error("Invalid camera video integer");
        return static_cast<std::uint32_t>(value);
    };
    result.width = integer("width",result.width,1920); result.height = integer("height",result.height,1080);
    result.fps = integer("fps",result.fps,60); result.bitrate = integer("bitrate",result.bitrate,100000000);
    result.capture_fps=integer("capture_fps",result.fps,60);
    result.render_scale=integer("render_scale",result.render_scale,2);
    result.settle_frames=integer("settle_frames",result.settle_frames,8);
    result.sync_game_time=json.value("sync_game_time",true);
    if (!ValidCameraVideoSettings(result)) throw std::runtime_error("Invalid camera video settings");
    return result;
}
inline nlohmann::json CameraVideoSettingsSchema() {
    return {{"type","object"},{"additionalProperties",false},
        {"properties",{{"path",{{"type","string"},{"minLength",5},{"maxLength",4096},{"pattern","\\.[mM][pP]4$"}}},
            {"width",{{"type","integer"},{"minimum",64},{"maximum",1920},{"multipleOf",2}}},
            {"height",{{"type","integer"},{"minimum",64},{"maximum",1080},{"multipleOf",2}}},
            {"fps",{{"type","integer"},{"minimum",1},{"maximum",60}}},
            {"capture_fps",{{"type","integer"},{"minimum",1},{"maximum",60}}},
            {"render_scale",{{"type","integer"},{"minimum",1},{"maximum",2}}},
            {"settle_frames",{{"type","integer"},{"minimum",1},{"maximum",8}}},
            {"sync_game_time",{{"type","boolean"}}},
            {"bitrate",{{"type","integer"},{"minimum",100000},{"maximum",100000000}}}}}};
}
// Evaluate exact route time for scrubbing and video output. Validation belongs to
// route edits/decoding, so playback only reads the accepted snapshot.
inline CameraKeyframe SampleCameraPath(const CameraPath& path,double time) {
    if (path.keyframes.empty()) return {};
    if (time <= 0) return path.keyframes.front();
    if (time >= CameraPathDuration(path)) return path.keyframes.back();
    const auto next = std::upper_bound(path.keyframes.begin(),path.keyframes.end(),time,
        [](double value,const CameraKeyframe& frame) { return value < frame.time; });
    const auto& a = *(next-1); const auto& b = *next;
    const auto fraction = (time-a.time)/(b.time-a.time);
    const auto index=static_cast<std::size_t>((next-path.keyframes.begin())-1);
    const auto interpolate=[&](auto value,bool angle=false) {
        const auto delta=[&](double from,double to){return angle?std::remainder(to-from,360.0):to-from;};
        const double av=value(a),bv=av+delta(av,value(b)),dt=b.time-a.time;
        if(!path.smooth) return std::lerp(av,bv,fraction);
        const double slope=(bv-av)/dt;
        // Adjacent spans share a tangent. Unlike per-span smoothstep this does
        // not stop at every key. Limit tangents at holds and extrema to prevent
        // overshoot into a building or past the FOV limits.
        const auto tangent=[](double x,double y) {
            return x*y<=0?0.0:2*x*y/(x+y);
        };
        double start=slope,end=slope;
        if(index) { const auto& previous=path.keyframes[index-1];
            start=tangent(delta(value(previous),av)/(a.time-previous.time),slope); }
        if(index+2<path.keyframes.size()) { const auto& following=path.keyframes[index+2];
            end=tangent(slope,delta(value(b),value(following))/(following.time-b.time)); }
        const double u=fraction,u2=u*u,u3=u2*u;
        return (2*u3-3*u2+1)*av+(u3-2*u2+u)*dt*start+(-2*u3+3*u2)*bv+(u3-u2)*dt*end;
    };
    CameraKeyframe result;
    result.time = time;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        result.position[axis] = interpolate([&](const auto& key){return key.position[axis];});
        result.rotation[axis] = std::remainder(interpolate([&](const auto& key){return key.rotation[axis];},true),360.0);
    }
    result.fov = interpolate([](const auto& key){return key.fov;});
    return result;
}
// elapsed is wall time since preview started. A non-looping route always reaches
// its final key, including when the hold interval does not divide the duration.
inline double CameraPathPlaybackTime(const CameraPath& path,double elapsed) {
    const auto duration = CameraPathDuration(path);
    if (duration <= 0 || elapsed <= 0) return 0;
    if (!path.loop && elapsed >= duration/path.playback_rate) return duration;
    if (path.timelapse) elapsed = std::floor(elapsed/path.sample_interval)*path.sample_interval;
    const auto time = elapsed*path.playback_rate;
    return path.loop ? std::fmod(time,duration) : std::min(time,duration);
}
}
