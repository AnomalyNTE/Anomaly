#pragma once
#include "engine.hpp"
#include "blueprint.hpp"
#include <numeric>
#include <span>
#include <unordered_set>

namespace creative_mode {
inline Blueprint CaptureBlueprint(std::span<const LiveItem> items,std::string world,const GroupNames& names = {}) {
    Blueprint result; result.world = std::move(world);
    result.group_names = names;
    if (items.empty()) return result;
    auto minimum = items.front().corners.front(), maximum = minimum;
    for (const auto& item : items) for (const auto& corner : item.corners)
        for (std::size_t axis = 0; axis < 3; ++axis) { minimum[axis] = std::min(minimum[axis],corner[axis]); maximum[axis] = std::max(maximum[axis],corner[axis]); }
    result.origin = {std::midpoint(minimum[0],maximum[0]),std::midpoint(minimum[1],maximum[1]),std::midpoint(minimum[2],maximum[2])};
    result.items.reserve(items.size());
    for (const auto& live : items) {
        result.items.push_back(live.item);
    }
    std::unordered_set<std::uint32_t> referenced;
    for (const auto& item : result.items) { referenced.insert(item.group); for (const auto id : item.subgroups) referenced.insert(id); }
    std::erase_if(result.group_names,[&](const auto& entry) { return !referenced.contains(entry.first); });
    return result;
}
inline Pose BlueprintItemPose(const Pose& root,const Pose& local) {
    const auto transform = NativeTransform(root); auto result = local;
    result.position = editor::TransformPoint(transform,local.position);
    result.rotation = editor::Euler(editor::Multiply(transform.rotation,NativeTransform(local).rotation));
    for (std::size_t axis = 0; axis < 3; ++axis) result.scale[axis] = std::clamp(result.scale[axis]*root.scale[axis],0.01,1000.0);
    return result;
}
struct BlueprintPreview {
    std::shared_ptr<const Blueprint> blueprint;
    LiveItem root;
    std::vector<LiveItem> items;
    std::vector<std::array<Vector,8>> local_corners;
    Vector minimum{},maximum{};
    std::size_t committed{},renewal_cursor{};
    double renewal_credit{};
    bool placing{};
    bool keep_root{};
    std::vector<std::uint32_t> placement_groups;
    std::vector<std::vector<std::uint32_t>> placement_subgroups;
    GroupNames placement_names;
    std::vector<std::uint64_t> placed_ids;
    Pose ItemPose(std::size_t index) const {
        const auto& pose = root.item.pose;
        if (pose.position == blueprint->origin && pose.rotation == Vector{} && pose.scale == Vector{1,1,1}) return blueprint->items[index].pose;
        return BlueprintItemPose(pose,blueprint->LocalPose(index));
    }
    void ClampScale(Pose& pose) const {
        double low = 0.01, high = 1000;
        for (const auto& item : blueprint->items) for (const auto scale : item.pose.scale) {
            low = std::max(low,0.01/scale); high = std::min(high,1000.0/scale);
        }
        pose.scale.fill(std::clamp(pose.scale[0],low,high));
    }
    void Include(const LiveItem& item) {
        const auto transform = NativeTransform(root.item.pose);
        const editor::Quaternion inverse{-transform.rotation[0],-transform.rotation[1],-transform.rotation[2],transform.rotation[3]};
        std::array<Vector,8> corners{};
        for (std::size_t n = 0; n < corners.size(); ++n) {
            corners[n] = editor::Rotated(inverse,editor::geometry::Sub(item.corners[n],transform.translation));
            for (std::size_t axis = 0; axis < 3; ++axis) corners[n][axis] /= transform.scale[axis];
            if (items.empty() && n == 0) minimum = maximum = corners[n];
            for (std::size_t axis = 0; axis < 3; ++axis) { minimum[axis] = std::min(minimum[axis],corners[n][axis]); maximum[axis] = std::max(maximum[axis],corners[n][axis]); }
        }
        local_corners.push_back(corners);
    }
    std::array<Vector,8> Corners() const {
        std::array<Vector,8> corners{}; const auto transform = NativeTransform(root.item.pose);
        for (std::size_t n = 0; n < corners.size(); ++n) {
            Vector local{}; for (std::size_t axis = 0; axis < 3; ++axis) local[axis] = (n&(std::size_t{1}<<axis)) ? maximum[axis] : minimum[axis];
            corners[n] = editor::TransformPoint(transform,local);
        }
        return corners;
    }
    // Attached actors follow the root natively. Only plugin metadata and the
    // selection box need recalculation; dragging makes one engine transform call.
    void Synchronize() {
        const auto transform = NativeTransform(root.item.pose);
        for (std::size_t i = 0; i < items.size(); ++i) {
            items[i].item.pose = ItemPose(i);
            for (std::size_t n = 0; n < 8; ++n) items[i].corners[n] = editor::TransformPoint(transform,local_corners[i][n]);
            for (std::size_t a = 0; a < 3; ++a) {
                auto low = items[i].corners[0][a],high = low;
                for (const auto& corner : items[i].corners) { low = std::min(low,corner[a]); high = std::max(high,corner[a]); }
                items[i].center[a] = std::midpoint(low,high); items[i].extent[a] = (high-low)/2;
            }
            items[i].anchor = items[i].has_local_anchor ? editor::TransformPoint(PlacedTransform(items[i].item, items[i].item.pose),items[i].local_anchor) : items[i].center;
        }
    }
};
}
