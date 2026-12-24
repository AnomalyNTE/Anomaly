#pragma once
#include "limits.hpp"
#include "terrain.hpp"
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <map>
#include <nlohmann/json.hpp>

namespace creative_mode {
using Vector = std::array<double, 3>;
using GroupNames = std::map<std::uint32_t,std::string>;
inline constexpr float LeaseSeconds = 5.0f;
inline constexpr std::size_t ItemsPerLeaseSecond = 1000;
inline float SceneLeaseSeconds(std::size_t count) {
    return std::max(LeaseSeconds,static_cast<float>(count)/ItemsPerLeaseSecond);
}
// Keep fractional renewals per second. Only round the backlog limit so a
// single static object can accumulate enough credit for one renewal.
inline std::size_t RenewalsDue(double& credit,double rate,double delta,std::size_t maximum) {
    credit = std::min(std::ceil(rate),credit+rate*std::min(delta,1.0));
    return std::min(maximum,static_cast<std::size_t>(credit));
}
struct PlacedRenewals {
    double credit{};
    std::uint64_t revision{};
    std::size_t checked{};
    std::size_t swept_count{};
    bool has_furniture{};

    std::size_t Due(std::size_t count,std::uint64_t scene_revision,bool editing,double delta,bool known_furniture = false,bool furniture_present = false) {
        if (count == 0) {
            checked = 0;
            swept_count = 0;
            has_furniture = false;
            return 0;
        }
        if (known_furniture) {
            has_furniture = furniture_present;
            // Only restart a full high-rate sweep when the scene grew past the
            // count ceiling covered by the previous lease (earlier actors may
            // still hold a shorter lease from before the scene grew).
            if (count > swept_count) {
                checked = 0;
                swept_count = count;
            } else if (count < swept_count) {
                swept_count = count;
            }
            revision = scene_revision;
        } else if (revision != scene_revision) {
            revision = scene_revision;
            checked = 0;
            has_furniture = false;
        }
        // Finish a full pass under the current lease before reducing work. Furniture
        // also polls interactive light state during renewal and keeps its usual rate.
        double rate = static_cast<double>(count);
        if (!has_furniture && checked >= count && (!editing || count > 2048)) {
            // Target two complete passes per lease, subject to the frame budget.
            rate = std::min(rate,2.0 * count / SceneLeaseSeconds(count));
        }
        return RenewalsDue(credit,rate,delta,512);
    }
    void Renewed(bool furniture) {
        has_furniture |= furniture;
        ++checked;
    }
};
inline bool Finite(const Vector& v) {
    return std::all_of(v.begin(), v.end(), [](double n) { return std::isfinite(n); });
}
// Only top-level asset paths are accepted. Soft path conversions then have no
// allocated subobject FString, and the engine retains ownership of loaded assets.
inline bool AssetPath(std::string_view path) {
    if (path.size() > 512 || !(path.starts_with("/Game/") || path.starts_with("/Engine/"))) return false;
    const auto dot = path.rfind('.');
    return dot != std::string_view::npos && dot > path.rfind('/') && dot + 1 < path.size() &&
        path.find('.') == dot && path.find("..") == std::string_view::npos &&
        path.find_first_of(":\\\"'\r\n\t ") == std::string_view::npos &&
        path.find('\0') == std::string_view::npos;
}
inline bool FurnitureClassPath(std::string_view path) {
    return path.starts_with("/Game/") && path.ends_with("_C") && AssetPath(path);
}
inline bool FolderPath(std::string_view path) {
    if (path.size() < 6 || path.size() > 512 || !(path.starts_with("/Game/") || path.starts_with("/Engine/")) || !path.ends_with('/')) return false;
    return path.find("..") == std::string_view::npos && path.find("//") == std::string_view::npos &&
        path.find_first_of(":\\\"'\r\n\t ") == std::string_view::npos && path.find('\0') == std::string_view::npos;
}
inline std::string AssetFolder(std::string_view asset_path) {
    if (!AssetPath(asset_path)) return {};
    const auto slash = asset_path.rfind('/');
    if (slash == std::string_view::npos || slash == 0) return {};
    const auto folder = asset_path.substr(0, slash + 1);
    return FolderPath(folder) ? std::string(folder) : std::string{};
}
struct Pose {
    Vector position{};
    Vector rotation{}; // UE pitch, yaw, roll in degrees.
    Vector scale{1, 1, 1};
    bool Valid() const {
        return Finite(position) && Finite(rotation) && Finite(scale) &&
            std::all_of(scale.begin(), scale.end(), [](double n) { return n >= 0.01 && n <= 1000; });
    }
};
inline void ScaleUniformly(Vector& scale, double ratio) {
    const auto [smallest,largest] = std::minmax_element(scale.begin(),scale.end());
    ratio = std::clamp(ratio,0.01 / *smallest,1000.0 / *largest);
    for (auto& axis : scale) axis = std::clamp(axis*ratio,0.01,1000.0);
}
struct Transform {
    std::array<double, 4> rotation{0, 0, 0, 1};
    Vector translation{};
    double padding{};
    Vector scale{1, 1, 1};
    double padding2{};
};
struct MeshBounds { Vector origin{},extent{}; double radius{}; };
static_assert(sizeof(MeshBounds) == 56);
inline Pose ModelPreviewPose(const MeshBounds& bounds,Pose stage) {
    const auto radius = std::hypot(bounds.extent[0],bounds.extent[1],bounds.extent[2]);
    const auto scale = radius > 1000 ? std::max(0.01,1000/radius) : 1.0;
    stage.scale.fill(scale);
    for (std::size_t axis = 0; axis < 3; ++axis) stage.position[axis] -= bounds.origin[axis]*scale;
    return stage;
}
static_assert(sizeof(Transform) == 96);
inline Transform NativeTransform(const Pose& pose) {
    const auto half = std::numbers::pi / 360.0;
    const auto sp = std::sin(pose.rotation[0] * half), cp = std::cos(pose.rotation[0] * half);
    const auto sy = std::sin(pose.rotation[1] * half), cy = std::cos(pose.rotation[1] * half);
    const auto sr = std::sin(pose.rotation[2] * half), cr = std::cos(pose.rotation[2] * half);
    Transform result;
    result.rotation = {cr * sp * sy - sr * cp * cy, -cr * sp * cy - sr * cp * sy,
                       cr * cp * sy - sr * sp * cy, cr * cp * cy + sr * sp * sy};
    result.translation = pose.position;
    result.scale = pose.scale;
    return result;
}
inline Vector Forward(const Vector& rotation) {
    const auto rad = std::numbers::pi / 180.0;
    const auto pitch = rotation[0] * rad, yaw = rotation[1] * rad;
    return {std::cos(pitch) * std::cos(yaw), std::cos(pitch) * std::sin(yaw), std::sin(pitch)};
}
struct CameraBasis { Vector forward, right, up; };
inline CameraBasis FreeCamBasis(const Vector& rotation) {
    const auto rad = std::numbers::pi / 180.0;
    const auto pitch = rotation[0] * rad, yaw = rotation[1] * rad;
    const auto cp = std::cos(pitch), sp = std::sin(pitch);
    const auto cy = std::cos(yaw), sy = std::sin(yaw);
    return {{cp * cy, cp * sy, sp}, {-sy, cy, 0.0}, {-sp * cy, -sp * sy, cp}};
}
inline void FreeCamLook(Pose& pose, double dx, double dy, double sensitivity) {
    pose.rotation[1] = std::remainder(pose.rotation[1] + dx * sensitivity, 360.0);
    pose.rotation[0] = std::clamp(pose.rotation[0] - dy * sensitivity, -89.0, 89.0);
    pose.rotation[2] = 0.0;
}
inline void FreeCamPan(Pose& pose, double dx, double dy, double cm_per_px) {
    const auto basis = FreeCamBasis(pose.rotation);
    for (std::size_t a = 0; a < 3; ++a)
        pose.position[a] += (-basis.right[a] * dx + basis.up[a] * dy) * cm_per_px;
}
inline void FreeCamDolly(Pose& pose, double notches, double cm_per_notch) {
    const auto basis = FreeCamBasis(pose.rotation);
    for (std::size_t a = 0; a < 3; ++a)
        pose.position[a] += basis.forward[a] * (notches * cm_per_notch);
}
inline void FreeCamOrbit(Pose& pose, const Vector& pivot, double dx, double dy, double sensitivity) {
    const double ox = pose.position[0] - pivot[0], oy = pose.position[1] - pivot[1], oz = pose.position[2] - pivot[2];
    const double dist = std::clamp(std::sqrt(ox * ox + oy * oy + oz * oz), 50.0, 20000.0);
    FreeCamLook(pose, dx, dy, sensitivity);
    const auto fwd = Forward(pose.rotation);
    for (std::size_t a = 0; a < 3; ++a) pose.position[a] = pivot[a] - fwd[a] * dist;
}
inline void FreeCamFocus(Pose& pose, const Vector& target, double radius) {
    const double dist = std::clamp(radius * 2.6, 150.0, 4000.0);
    const auto fwd = Forward(pose.rotation);
    for (std::size_t a = 0; a < 3; ++a) pose.position[a] = target[a] - fwd[a] * dist;
    pose.rotation[2] = 0.0;
}
inline void Snap(Pose& pose, double grid, double angle) {
    if (grid > 0) for (auto& n : pose.position) n = std::round(n / grid) * grid;
    if (angle > 0) for (auto& n : pose.rotation) n = std::round(n / angle) * angle;
}
inline constexpr std::size_t MaxCustomDataFloats = 32;
inline void NormalizeCustomData(std::vector<float>& data) {
    for (auto& v : data) {
        if (!std::isfinite(v)) v = 0.0f;
        else if (v == 0.0f) v = 0.0f; // normalize -0.0f
    }
    while (!data.empty() && data.back() == 0.0f) data.pop_back();
}
inline bool ValidCustomData(const std::vector<float>& data) {
    if (data.size() > MaxCustomDataFloats) return false;
    return std::all_of(data.begin(), data.end(), [](float v) { return std::isfinite(v); });
}
inline float ColorSlot(const std::vector<float>& data, std::size_t index) {
    return index < data.size() ? data[index] : 0.0f;
}
inline void SetColorSlot(std::vector<float>& data, std::size_t index, float value) {
    if (index >= MaxCustomDataFloats || !std::isfinite(value)) return;
    if (data.size() <= index) data.resize(index + 1, 0.0f);
    data[index] = value;
    NormalizeCustomData(data);
}
struct PointLightSettings {
    double intensity{1500};
    double radius{500};
    Vector color{1,0.78,0.55};
    Vector offset{}; // Local mesh coordinates, in centimeters.
    bool enabled{true};
    bool shadows{true};
    bool operator==(const PointLightSettings&) const = default;
};
inline bool ValidPointLight(const PointLightSettings& light) {
    const auto range = [](double value,double low,double high) { return std::isfinite(value) && value >= low && value <= high; };
    return range(light.intensity,0,1000000) && range(light.radius,1,20000) &&
        std::all_of(light.color.begin(),light.color.end(),[&](double value) { return range(value,0,1); }) &&
        std::all_of(light.offset.begin(),light.offset.end(),[&](double value) { return range(value,-100000,100000); });
}
inline nlohmann::json EncodePointLight(const PointLightSettings& light) {
    if (!ValidPointLight(light)) throw std::runtime_error("Invalid point light settings");
    return {{"intensity",light.intensity},{"radius",light.radius},{"color",light.color},{"offset",light.offset},
        {"enabled",light.enabled},{"shadows",light.shadows}};
}
inline PointLightSettings DecodePointLight(const nlohmann::json& json) {
    PointLightSettings light;
    json.at("intensity").get_to(light.intensity); json.at("radius").get_to(light.radius);
    const auto& color = json.at("color"); const auto& offset = json.at("offset");
    if (!color.is_array() || color.size() != 3 || !offset.is_array() || offset.size() != 3)
        throw std::runtime_error("Invalid point light vector");
    color.get_to(light.color); offset.get_to(light.offset);
    json.at("enabled").get_to(light.enabled); json.at("shadows").get_to(light.shadows);
    if (!ValidPointLight(light)) throw std::runtime_error("Invalid point light settings");
    return light;
}
inline bool SourceObjectPath(std::string_view asset,std::string_view object) {
    if (!asset.starts_with("/Game/") || !AssetPath(asset)) return false;
    const auto package = asset.substr(0,asset.rfind('.'));
    const auto control = [](unsigned char value) { return value < 0x20 || value == 0x7f; };
    return object.size() > package.size()+1 && object.size() <= 1024 && object.starts_with(package) &&
        object[package.size()] == '.' && !object.ends_with('.') && !object.ends_with(':') &&
        object.find("..") == std::string_view::npos && object.find("::") == std::string_view::npos &&
        object.find_first_of("\\\"' ") == std::string_view::npos &&
        std::none_of(asset.begin(),asset.end(),control) && std::none_of(object.begin(),object.end(),control);
}
struct MeshSource {
    std::string asset;
    std::string object;
    bool operator==(const MeshSource&) const = default;
};
inline bool ValidMeshSource(const MeshSource& mesh) { return SourceObjectPath(mesh.asset,mesh.object); }
inline nlohmann::json EncodeMeshSource(const MeshSource& mesh) {
    if (!ValidMeshSource(mesh)) throw std::runtime_error("Invalid source mesh reference");
    return {{"asset",mesh.asset},{"object",mesh.object}};
}
inline MeshSource DecodeMeshSource(const nlohmann::json& json) {
    MeshSource mesh;
    json.at("asset").get_to(mesh.asset); json.at("object").get_to(mesh.object);
    if (!ValidMeshSource(mesh)) throw std::runtime_error("Invalid source mesh reference");
    return mesh;
}
inline constexpr std::size_t MaxSourceLights = 32;
struct LightSource {
    std::string asset;
    std::string object;
    Vector offset{};
    Vector rotation{};
    bool enabled{true};
    bool operator==(const LightSource&) const = default;
};
inline bool SameSourceLightLayout(const std::vector<LightSource>& a,const std::vector<LightSource>& b) {
    return std::equal(a.begin(),a.end(),b.begin(),b.end(),[](const LightSource& x,const LightSource& y) {
        return x.asset == y.asset && x.object == y.object && x.offset == y.offset && x.rotation == y.rotation;
    });
}
inline bool ValidLightSource(const LightSource& light) {
    const auto range = [](double value,double limit) { return std::isfinite(value) && value >= -limit && value <= limit; };
    return SourceObjectPath(light.asset,light.object) &&
        std::all_of(light.offset.begin(),light.offset.end(),[&](double value) { return range(value,100000); }) &&
        std::all_of(light.rotation.begin(),light.rotation.end(),[&](double value) { return range(value,360000); });
}
inline nlohmann::json EncodeLightSource(const LightSource& light) {
    if (!ValidLightSource(light)) throw std::runtime_error("Invalid source light reference");
    return {{"asset",light.asset},{"object",light.object},{"offset",light.offset},{"rotation",light.rotation},{"enabled",light.enabled}};
}
inline LightSource DecodeLightSource(const nlohmann::json& json) {
    LightSource light;
    json.at("asset").get_to(light.asset); json.at("object").get_to(light.object);
    const auto& offset = json.at("offset"); const auto& rotation = json.at("rotation");
    if (!offset.is_array() || offset.size() != 3 || !rotation.is_array() || rotation.size() != 3)
        throw std::runtime_error("Invalid source light transform");
    offset.get_to(light.offset); rotation.get_to(light.rotation); json.at("enabled").get_to(light.enabled);
    if (!ValidLightSource(light)) throw std::runtime_error("Invalid source light reference");
    return light;
}
struct Item {
    std::string asset;
    Pose pose;
    bool collision{true};
    std::uint32_t group{};
    std::vector<std::uint32_t> subgroups;
    bool locked{};
    bool hidden{};
    std::vector<float> custom_data;
    // Keep editor scale positive. Bits 0..2 mirror the mesh along local X/Y/Z.
    std::uint8_t mirror_axes{};
    std::optional<PointLightSettings> light;
    std::string furniture_class;
    std::vector<LightSource> source_lights;
    std::optional<MeshSource> source_mesh;
    TerrainPtr terrain;
    bool dry_surface{};
};
inline bool ValidTerrainItem(const Item& item) {
    return !item.terrain || (item.furniture_class.empty() && !item.source_mesh && item.terrain->Valid());
}
inline Transform PlacedTransform(const Item& item, const Pose& pose) {
    auto transform = NativeTransform(pose);
    for (unsigned axis = 0; axis < 3; ++axis)
        if (item.mirror_axes & (1u << axis)) transform.scale[axis] *= -1;
    return transform;
}
enum class NativeKind : std::uint8_t { static_mesh, ism_instance, fastgeo_static_mesh, fastgeo_ism_instance };
struct NativeFilters {
    std::optional<NativeKind> kind;
    bool modified{}, hidden{}, colorable{};
    bool Active() const { return kind || modified || hidden || colorable; }
};
struct Settings {
    std::string filter, scene_filter, asset{"/Engine/BasicShapes/Cube.Cube"}, folder;
    std::string blueprint_file{"blueprint.anobp"};
    bool blueprint_relative{};
    bool disable_puddles{};
    bool blueprint_combine{};
    double blueprint_load_speed{1};
    double distance{500}, height{}, move_step{50}, angle_step{15}, grid{50};
    bool snap{true}, collision{true}, follow_player{};
    Vector rotation{}, scale{1, 1, 1};
    std::uint32_t category{};
    std::uint32_t object_limit{Limits::DefaultSceneItems};
    bool editor_enabled{true}, fine_tune{};
    bool move_handles{true},rotate_handles{true},scale_handles{true},local_move{},align_surface{};
    double preview_yaw{35},preview_elevation{20},preview_zoom{1};
    std::vector<std::string> favorites,recent_assets,favorite_folders,recent_blueprints;
    std::set<std::string> hidden_blueprints;
    bool folder_sort_by_count{true};
    bool brush_random_yaw{},brush_random_scale{};
    TerrainOp terrain_op{TerrainOp::raise};
    float terrain_radius{24},terrain_strength{35};
    double free_cam_speed{1.0}, free_cam_sensitivity{0.25};
    bool free_cam_stream{};
    NativeFilters native_filters;
    double nearby_radius{30};
    std::string nearby_query;
    std::optional<NativeKind> nearby_kind;
    bool nearby_colorable{};
    bool edit_color_slots{};
};
inline bool BlueprintFilePath(std::string_view path) {
    if (path.size() < 7 || path.size() > 4096 || path.find('\0') != std::string_view::npos) return false;
    const auto dot = path.rfind('.');
    if (dot == std::string_view::npos || path.size() - dot != 6) return false;
    std::string ext(path.substr(dot));
    for (auto& ch : ext) if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    return ext == ".anobp";
}
inline bool Valid(const Settings& s) {
    const auto range = [](double n, double low, double high) { return std::isfinite(n) && n >= low && n <= high; };
    const auto valid_paths = [](const std::vector<std::string>& list, std::size_t limit) {
        return list.size() <= limit && std::all_of(list.begin(), list.end(), [](const std::string& p) { return AssetPath(p); });
    };
    const auto valid_folders = [](const std::vector<std::string>& list, std::size_t limit) {
        return list.size() <= limit && std::all_of(list.begin(), list.end(), [](const std::string& p) { return FolderPath(p); });
    };
    return s.terrain_op >= TerrainOp::raise && s.terrain_op <= TerrainOp::flatten &&
        range(s.terrain_radius,1,200) && range(s.terrain_strength,1,100) &&
        range(s.nearby_radius, 10, 200) && s.nearby_query.size() <= 128 &&
        (!s.nearby_kind || *s.nearby_kind <= NativeKind::fastgeo_ism_instance) &&
        (!s.native_filters.kind || *s.native_filters.kind <= NativeKind::fastgeo_ism_instance) &&
        s.filter.size() <= 128 && s.scene_filter.size() <= 128 && s.blueprint_file.size() <= 4096 &&
        range(s.blueprint_load_speed,0.1,100) && AssetPath(s.asset) && range(s.distance, 10, 100000) &&
        range(s.height, -100000, 100000) && range(s.move_step, 0.1, 10000) &&
        range(s.angle_step, 0.1, 180) && range(s.grid, 0.1, 10000) &&
        Pose{{}, s.rotation, s.scale}.Valid() && s.category <= 9 && s.object_limit > 0 && s.folder.size() <= 512 &&
        (s.folder.empty() || FolderPath(s.folder)) &&
        std::isfinite(s.preview_yaw) && range(s.preview_elevation,-85,85) && range(s.preview_zoom,0.25,4) &&
        range(s.free_cam_speed, 0.1, 10.0) && range(s.free_cam_sensitivity, 0.05, 2.0) &&
        valid_paths(s.favorites, 128) && valid_paths(s.recent_assets, 32) && valid_folders(s.favorite_folders, 32) &&
        s.recent_blueprints.size() <= 32 && std::all_of(s.recent_blueprints.begin(),s.recent_blueprints.end(),BlueprintFilePath) &&
        std::all_of(s.hidden_blueprints.begin(),s.hidden_blueprints.end(),BlueprintFilePath);
}
inline bool RecordRecentAsset(Settings& s, std::string_view path) {
    if (!AssetPath(path)) return false;
    if (!s.recent_assets.empty() && s.recent_assets.front() == path) return false;
    std::erase(s.recent_assets, path);
    s.recent_assets.insert(s.recent_assets.begin(), std::string(path));
    if (s.recent_assets.size() > 24) s.recent_assets.resize(24);
    return true;
}
inline bool ToggleFavoriteAsset(Settings& s, std::string_view path) {
    if (!AssetPath(path)) return false;
    if (const auto it = std::find(s.favorites.begin(), s.favorites.end(), path); it != s.favorites.end()) {
        s.favorites.erase(it);
        return true;
    }
    if (s.favorites.size() >= 128) return false;
    s.favorites.insert(s.favorites.begin(), std::string(path));
    return true;
}
inline bool ToggleFavoriteFolder(Settings& s, std::string_view folder) {
    if (!FolderPath(folder)) return false;
    if (const auto it = std::find(s.favorite_folders.begin(), s.favorite_folders.end(), folder); it != s.favorite_folders.end()) {
        s.favorite_folders.erase(it);
        return true;
    }
    if (s.favorite_folders.size() >= 32) return false;
    s.favorite_folders.insert(s.favorite_folders.begin(), std::string(folder));
    return true;
}
inline std::string BlueprintLibraryKey(std::string_view path) {
    // Bare names are storage keys. Disk paths may be typed or returned by the Windows picker.
    std::string key(path);
    if (key.find_first_of("/\\") != std::string::npos) {
        for (auto& ch : key) {
            if (ch == '/') ch = '\\';
            else if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        }
    }
    return key;
}
inline void EraseRecentBlueprint(Settings& s, std::string_view key) {
    std::erase_if(s.recent_blueprints,[&](const auto& path) { return BlueprintLibraryKey(path) == key; });
}
inline bool RecordRecentBlueprint(Settings& s, std::string_view path) {
    if (!BlueprintFilePath(path)) return false;
    const auto key = BlueprintLibraryKey(path);
    const bool restored = s.hidden_blueprints.erase(key) != 0;
    if (!s.recent_blueprints.empty() && s.recent_blueprints.front() == path) return restored;
    EraseRecentBlueprint(s,key);
    s.recent_blueprints.insert(s.recent_blueprints.begin(), std::string(path));
    if (s.recent_blueprints.size() > 32) s.recent_blueprints.resize(32);
    return true;
}
inline void RemoveBlueprintFromLibrary(Settings& s, std::string_view path) {
    auto key = BlueprintLibraryKey(path);
    EraseRecentBlueprint(s,key);
    // Only disk files can be rediscovered by a directory scan.
    if (key.find('\\') != std::string::npos) s.hidden_blueprints.insert(std::move(key));
}
struct SavedLayout { std::string world; std::vector<Item> items; GroupNames group_names; };
struct Document { Settings settings; SavedLayout saved; };
inline void to_json(nlohmann::json& j, const Pose& p) {
    j = {{"position", p.position}, {"rotation", p.rotation}, {"scale", p.scale}};
}
inline void from_json(const nlohmann::json& j, Pose& p) {
    j.at("position").get_to(p.position); j.at("rotation").get_to(p.rotation); j.at("scale").get_to(p.scale);
    if (!p.Valid()) throw std::runtime_error("Invalid placement transform");
}
inline void to_json(nlohmann::json& j, const Item& i) {
    j = {{"asset", i.asset}, {"pose", i.pose}, {"collision", i.collision}};
    if (i.mirror_axes) j["mirrorAxes"] = i.mirror_axes;
    if (i.group) j["group"] = i.group;
    if (!i.subgroups.empty()) j["subgroups"] = i.subgroups;
    if (i.locked) j["locked"] = true;
    if (i.hidden) j["hidden"] = true;
    if (!i.custom_data.empty()) j["customData"] = i.custom_data;
    if (i.light) j["light"] = EncodePointLight(*i.light);
    if (!i.furniture_class.empty()) {
        if (!FurnitureClassPath(i.furniture_class)) throw std::runtime_error("Invalid furniture class path");
        j["furnitureClass"] = i.furniture_class;
    }
    if (i.source_lights.size() > MaxSourceLights) throw std::runtime_error("Too many source lights");
    if (!i.source_lights.empty()) {
        auto lights = nlohmann::json::array();
        for (const auto& light : i.source_lights) lights.push_back(EncodeLightSource(light));
        j["sourceLights"] = std::move(lights);
    }
    if (i.source_mesh) j["sourceMesh"] = EncodeMeshSource(*i.source_mesh);
    if (i.dry_surface) j["drySurface"] = true;
    if (i.terrain) {
        j["terrain"] = TerrainInfo(*i.terrain);
        if (i.terrain->IsStrip()) j["terrain"]["strip"] = i.terrain->strip;
        else j["terrain"]["heights"] = i.terrain->heights;
    }
}
inline void from_json(const nlohmann::json& j, Item& i) {
    j.at("asset").get_to(i.asset); j.at("pose").get_to(i.pose); j.at("collision").get_to(i.collision);
    const auto axes = j.value("mirrorAxes",0);
    if (axes < 0 || axes > 7) throw std::runtime_error("Invalid mirror axes");
    i.mirror_axes = static_cast<std::uint8_t>(axes);
    i.group = j.value("group",0u);
    i.subgroups = j.value("subgroups",std::vector<std::uint32_t>{});
    i.locked = j.value("locked",false);
    i.hidden = j.value("hidden",false);
    i.custom_data = j.value("customData",std::vector<float>{});
    NormalizeCustomData(i.custom_data);
    if (const auto light = j.find("light"); light != j.end() && !light->is_null()) i.light = DecodePointLight(*light);
    else i.light.reset();
    i.furniture_class = j.value("furnitureClass",std::string{});
    i.source_lights.clear();
    if (const auto lights = j.find("sourceLights"); lights != j.end()) {
        if (!lights->is_array() || lights->size() > MaxSourceLights) throw std::runtime_error("Invalid source light list");
        i.source_lights.reserve(lights->size());
        for (const auto& light : *lights) i.source_lights.push_back(DecodeLightSource(light));
    }
    if (const auto mesh = j.find("sourceMesh"); mesh != j.end() && !mesh->is_null()) i.source_mesh = DecodeMeshSource(*mesh);
    else i.source_mesh.reset();
    i.terrain = j.contains("terrain") ? DecodeTerrain(j.at("terrain")) : nullptr;
    i.dry_surface = j.value("drySurface",false);
    if (!AssetPath(i.asset) || (i.terrain && (!i.furniture_class.empty() || i.source_mesh)) ||
        !ValidCustomData(i.custom_data) || i.subgroups.size() > Limits::HierarchyDepth ||
        (!i.furniture_class.empty() && !FurnitureClassPath(i.furniture_class)) ||
        std::any_of(i.subgroups.begin(),i.subgroups.end(),[](auto id) { return !id || id > MaximumGroups; })) throw std::runtime_error("Invalid placement asset path or group");
}
inline nlohmann::json EncodeSettings(const Settings& s) {
    return {{"filter",s.filter},{"sceneFilter",s.scene_filter},{"asset",s.asset},{"distance",s.distance},
        {"nativeKind",s.native_filters.kind ? static_cast<int>(*s.native_filters.kind) : -1},
        {"nearbyRadius",s.nearby_radius},{"nearbyQuery",s.nearby_query},{"nearbyColorable",s.nearby_colorable},
        {"editColorSlots",s.edit_color_slots},
        {"nearbyKind",s.nearby_kind ? static_cast<int>(*s.nearby_kind) : -1},
        {"nativeModified",s.native_filters.modified},{"nativeHidden",s.native_filters.hidden},{"nativeColorable",s.native_filters.colorable},
        {"height",s.height},{"moveStep",s.move_step},{"angleStep",s.angle_step},{"grid",s.grid},{"snap",s.snap},
        {"collision",s.collision},{"rotation",s.rotation},{"scale",s.scale},{"editorEnabled",s.editor_enabled},
        {"fineTune",s.fine_tune},{"category",s.category},{"objectLimit",s.object_limit},{"followPlayer",s.follow_player},
        {"disablePuddles",s.disable_puddles},
        {"moveHandles",s.move_handles},{"rotateHandles",s.rotate_handles},{"scaleHandles",s.scale_handles},{"localMove",s.local_move},{"alignSurface",s.align_surface},
        {"folder",s.folder},{"blueprintFile",s.blueprint_file},{"blueprintRelative",s.blueprint_relative},{"blueprintCombine",s.blueprint_combine},
        {"blueprintLoadSpeed",s.blueprint_load_speed},
        {"previewYaw",s.preview_yaw},{"previewElevation",s.preview_elevation},{"previewZoom",s.preview_zoom},
        {"favorites",s.favorites},{"recentAssets",s.recent_assets},{"favoriteFolders",s.favorite_folders},
        {"recentBlueprints",s.recent_blueprints},{"hiddenBlueprints",s.hidden_blueprints},{"folderSortByCount",s.folder_sort_by_count},
        {"brushRandomYaw",s.brush_random_yaw},{"brushRandomScale",s.brush_random_scale},
        {"terrainOp",static_cast<int>(s.terrain_op)},{"terrainRadius",s.terrain_radius},{"terrainStrength",s.terrain_strength},
        {"freeCamSpeed",s.free_cam_speed},{"freeCamSensitivity",s.free_cam_sensitivity},{"freeCamStream",s.free_cam_stream}};
}
inline Settings DecodeSettings(const nlohmann::json& s) {
    Settings result;
    s.at("filter").get_to(result.filter); s.at("asset").get_to(result.asset);
    s.at("distance").get_to(result.distance); s.at("height").get_to(result.height);
    s.at("moveStep").get_to(result.move_step); s.at("angleStep").get_to(result.angle_step);
    s.at("grid").get_to(result.grid); s.at("snap").get_to(result.snap);
    s.at("collision").get_to(result.collision); s.at("rotation").get_to(result.rotation); s.at("scale").get_to(result.scale);
    result.scene_filter = s.value("sceneFilter",std::string{});
    result.nearby_radius = s.value("nearbyRadius", 30.0);
    result.nearby_query = s.value("nearbyQuery", std::string{});
    result.nearby_colorable = s.value("nearbyColorable", false);
    result.edit_color_slots = s.value("editColorSlots", false);
    const int nearby_kind = s.value("nearbyKind", -1);
    if (nearby_kind < -1 || nearby_kind > static_cast<int>(NativeKind::fastgeo_ism_instance))
        throw std::runtime_error("Invalid nearby type filter");
    if (nearby_kind >= 0) result.nearby_kind = static_cast<NativeKind>(nearby_kind);
    const int kind = s.value("nativeKind", -1);
    if (kind < -1 || kind > static_cast<int>(NativeKind::fastgeo_ism_instance))
        throw std::runtime_error("Invalid CreativeMode native type filter");
    if (kind >= 0) result.native_filters.kind = static_cast<NativeKind>(kind);
    result.native_filters.modified = s.value("nativeModified", false);
    result.native_filters.hidden = s.value("nativeHidden", false);
    result.native_filters.colorable = s.value("nativeColorable", false);
    result.editor_enabled = s.value("editorEnabled",true); result.follow_player = s.value("followPlayer",false);
    result.move_handles = s.value("moveHandles",true); result.rotate_handles = s.value("rotateHandles",true); result.scale_handles = s.value("scaleHandles",true); result.local_move = s.value("localMove",false); result.align_surface = s.value("alignSurface",false);
    result.fine_tune = s.value("fineTune",false); result.category = s.value("category",0u);
    const auto object_limit = s.value("objectLimit",std::uint64_t{Limits::DefaultSceneItems});
    if (!object_limit || object_limit > Limits::MaximumSceneItems) throw std::runtime_error("Invalid CreativeMode object limit");
    result.object_limit = static_cast<std::uint32_t>(object_limit);
    result.folder = s.value("folder",std::string{}); result.blueprint_file = s.value("blueprintFile",std::string{"blueprint.anobp"});
    result.blueprint_relative = s.value("blueprintRelative",false);
    result.disable_puddles = s.value("disablePuddles",false);
    result.blueprint_combine = s.value("blueprintCombine",false);
    result.blueprint_load_speed = s.value("blueprintLoadSpeed",1.0);
    result.preview_yaw = s.value("previewYaw",35.0); result.preview_elevation = s.value("previewElevation",20.0); result.preview_zoom = s.value("previewZoom",1.0);
    const auto decode_paths = [&](const char* key, std::size_t limit) {
        std::vector<std::string> out;
        if (const auto it = s.find(key); it != s.end() && it->is_array()) {
            for (const auto& entry : *it) {
                if (out.size() >= limit) break;
                if (entry.is_string()) {
                    const auto path = entry.get<std::string>();
                    if (AssetPath(path) && std::find(out.begin(), out.end(), path) == out.end()) out.push_back(path);
                }
            }
        }
        return out;
    };
    result.favorites = decode_paths("favorites", 128);
    result.recent_assets = decode_paths("recentAssets", 32);
    if (const auto it = s.find("favoriteFolders"); it != s.end() && it->is_array()) {
        for (const auto& entry : *it) {
            if (result.favorite_folders.size() >= 32) break;
            if (entry.is_string()) {
                const auto path = entry.get<std::string>();
                if (FolderPath(path) && std::find(result.favorite_folders.begin(), result.favorite_folders.end(), path) == result.favorite_folders.end())
                    result.favorite_folders.push_back(path);
            }
        }
    }
    if (const auto it = s.find("recentBlueprints"); it != s.end() && it->is_array()) {
        for (const auto& entry : *it) {
            if (result.recent_blueprints.size() >= 32) break;
            if (entry.is_string()) {
                const auto path = entry.get<std::string>();
                if (BlueprintFilePath(path) && std::find(result.recent_blueprints.begin(), result.recent_blueprints.end(), path) == result.recent_blueprints.end())
                    result.recent_blueprints.push_back(path);
            }
        }
    }
    result.hidden_blueprints = s.value("hiddenBlueprints",std::set<std::string>{});
    result.folder_sort_by_count = s.value("folderSortByCount", true);
    result.brush_random_yaw = s.value("brushRandomYaw", false);
    result.brush_random_scale = s.value("brushRandomScale", false);
    result.terrain_op = static_cast<TerrainOp>(s.value("terrainOp",0));
    result.terrain_radius = s.value("terrainRadius",result.terrain_radius);
    result.terrain_strength = s.value("terrainStrength",result.terrain_strength);
    result.free_cam_speed = s.value("freeCamSpeed", 1.0);
    result.free_cam_sensitivity = s.value("freeCamSensitivity", 0.25);
    result.free_cam_stream = s.value("freeCamStream", false);
    if (!Valid(result)) throw std::runtime_error("Invalid CreativeMode settings");
    return result;
}
}
