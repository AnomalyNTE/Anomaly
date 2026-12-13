#pragma once
#include "history.hpp"

namespace creative_mode {
// Persist scene identity and values only. Runtime handles belong to a single world.
struct NativePlanItem {
    NativeKind kind{};
    std::string asset;
    Pose origin, pose;
    Vector signs{};
    bool hidden{};
    std::vector<float> color;
    std::uint32_t group{};

    bool Matches(const NativeEdit& edit) const {
        if (kind != edit.kind || asset != edit.asset || signs != edit.scale_signs) return false;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            if (std::abs(origin.position[axis] - edit.original_pose.position[axis]) > 0.5 ||
                std::abs(origin.scale[axis] - edit.original_pose.scale[axis]) > 0.001 ||
                std::abs(std::remainder(origin.rotation[axis] - edit.original_pose.rotation[axis], 360.0)) > 0.1)
                return false;
        }
        return true;
    }
};
struct NativePlan {
    std::string world, name;
    std::vector<NativePlanItem> items;
};
using NativePlans = std::vector<NativePlan>;
inline void to_json(nlohmann::json& j, const NativePlanItem& item) {
    j = {{"kind",item.kind},{"asset",item.asset},{"origin",item.origin},{"pose",item.pose},
         {"signs",item.signs},{"hidden",item.hidden},{"color",item.color},{"group",item.group}};
}
inline void from_json(const nlohmann::json& j, NativePlanItem& item) {
    const auto kind = j.at("kind").get<int>();
    j.at("asset").get_to(item.asset);
    j.at("origin").get_to(item.origin);
    j.at("pose").get_to(item.pose);
    j.at("signs").get_to(item.signs);
    j.at("hidden").get_to(item.hidden);
    j.at("color").get_to(item.color);
    j.at("group").get_to(item.group);
    if (kind < 0 || kind > static_cast<int>(NativeKind::fastgeo_ism_instance) ||
        !AssetPath(item.asset) || !ValidCustomData(item.color) ||
        !std::all_of(item.signs.begin(),item.signs.end(),[](double v) { return std::abs(v) == 1; }))
        throw std::runtime_error("Invalid native plan object");
    item.kind = static_cast<NativeKind>(kind);
}
inline void to_json(nlohmann::json& j, const NativePlan& plan) {
    j = {{"world",plan.world},{"name",plan.name},{"items",plan.items}};
}
inline void from_json(const nlohmann::json& j, NativePlan& plan) {
    j.at("world").get_to(plan.world);
    j.at("name").get_to(plan.name);
    j.at("items").get_to(plan.items);
    if (plan.world.empty() || plan.name.empty() || plan.name.size() > 96 || plan.items.empty() ||
        plan.items.size() > Limits::SpawnBatch) throw std::runtime_error("Invalid native plan");
}
}
