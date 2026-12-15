#pragma once
#include "blueprint_preview.hpp"
#include <unordered_map>
#include <unordered_set>

namespace creative_mode {
enum class SelectionMode { replace,toggle,add };
struct SelectionInfo {
    std::size_t objects{},groups{},independent{};
    std::uint32_t single_group{};
    std::uint32_t partial_group{};
};
inline SelectionInfo InspectSelection(std::span<const LiveItem> items,std::span<const std::uint64_t> ids) {
    const std::unordered_set<std::uint64_t> selected(ids.begin(),ids.end());
    std::unordered_set<std::uint32_t> groups; SelectionInfo result;
    for (const auto& item : items) if (selected.contains(item.id)) {
        ++result.objects;
        if (item.item.group) groups.insert(item.item.group); else ++result.independent;
    }
    result.groups = groups.size();
    if (groups.size() == 1 && !result.independent) {
        const auto gid = *groups.begin();
        result.partial_group = gid;
        std::size_t group_total{};
        for (const auto& item : items) if (item.item.group == gid) ++group_total;
        if (result.objects == group_total) result.single_group = gid;
    }
    return result;
}
inline bool Contains(std::span<const std::uint64_t> ids,std::uint64_t id) { return std::find(ids.begin(),ids.end(),id) != ids.end(); }
inline std::vector<std::uint64_t> SelectItems(std::span<const LiveItem> items,std::span<const std::uint64_t> current,
                                             std::span<const std::uint64_t> hits,SelectionMode mode) {
    const std::unordered_set<std::uint64_t> hit_ids(hits.begin(),hits.end()),selected_ids(current.begin(),current.end());
    std::unordered_set<std::uint32_t> groups;
    for (const auto& item : items) if (hit_ids.contains(item.id) && item.item.group) groups.insert(item.item.group);
    std::unordered_set<std::uint64_t> expanded;
    for (const auto& item : items) {
        if (hit_ids.contains(item.id) || (item.item.group && groups.contains(item.item.group))) expanded.insert(item.id);
    }
    const bool remove = mode == SelectionMode::toggle && !expanded.empty() &&
        std::all_of(expanded.begin(),expanded.end(),[&](auto id) { return selected_ids.contains(id); });
    std::vector<std::uint64_t> result;
    for (const auto& item : items) {
        const bool hit = expanded.contains(item.id), selected = selected_ids.contains(item.id);
        if (mode == SelectionMode::replace ? hit : remove ? (selected && !hit) : (selected || hit)) result.push_back(item.id);
    }
    return result;
}
inline std::uint32_t FreeGroup(std::span<const LiveItem> items,std::span<const std::uint32_t> reserved = {}) {
    std::unordered_set<std::uint32_t> used;
    for (const auto& item : items) { used.insert(item.item.group); for (const auto id : item.item.subgroups) used.insert(id); }
    for (const auto id : reserved) used.insert(id);
    for (std::uint32_t id = 1; id; ++id) if (!used.contains(id)) return id;
    return 0;
}
struct GroupPlacement { std::vector<std::uint32_t> ids; std::vector<std::vector<std::uint32_t>> subgroups; GroupNames names; };
struct GroupLimit {};
inline GroupPlacement PlacementGroups(std::span<const LiveItem> existing,std::span<const Item> source,bool combine,const GroupNames& names = {}) {
    GroupPlacement result; result.ids.reserve(source.size()); result.subgroups.reserve(source.size());
    std::unordered_set<std::uint32_t> used;
    for (const auto& item : existing) { used.insert(item.item.group); for (const auto id : item.item.subgroups) used.insert(id); }
    std::uint32_t next = 1; std::unordered_map<std::uint32_t,std::uint32_t> remapped;
    const auto allocate = [&] { while (next && used.contains(next)) ++next; if (!next) throw GroupLimit{}; return next++; };
    const auto remap = [&](std::uint32_t id) {
        if (!id) return 0u;
        auto [found,inserted] = remapped.try_emplace(id);
        if (inserted) { found->second = allocate(); if (const auto name = names.find(id); name != names.end()) result.names[found->second] = name->second; }
        return found->second;
    };
    for (const auto& item : source) {
        result.ids.push_back(remap(item.group)); result.subgroups.emplace_back();
        for (const auto id : item.subgroups) result.subgroups.back().push_back(remap(id));
    }
    if (combine && source.size() > 1 && !(result.ids.front() && std::all_of(result.ids.begin(),result.ids.end(),[&](auto id) { return id == result.ids.front(); }))) {
        const auto outer = allocate();
        for (std::size_t i = 0; i < result.ids.size(); ++i) { if (result.ids[i]) result.subgroups[i].push_back(result.ids[i]); result.ids[i] = outer; }
    }
    return result;
}
inline void CombineItems(std::span<LiveItem> items,std::span<const std::uint64_t> ids,std::uint32_t group) {
    const std::unordered_set<std::uint64_t> selected(ids.begin(),ids.end());
    for (auto& item : items) if (selected.contains(item.id)) { if (item.item.group) item.item.subgroups.push_back(item.item.group); item.item.group = group; }
}
inline void UngroupItems(std::span<LiveItem> items,std::span<const std::uint64_t> ids) {
    const std::unordered_set<std::uint64_t> selected(ids.begin(),ids.end());
    for (auto& item : items) if (selected.contains(item.id) && item.item.group) {
        auto& path = item.item.subgroups; item.item.group = path.empty() ? 0 : path.back(); if (!path.empty()) path.pop_back();
    }
}
inline void PruneGroupNames(GroupNames& names,std::span<const LiveItem> items) {
    std::unordered_set<std::uint32_t> used;
    for (const auto& item : items) { used.insert(item.item.group); for (const auto id : item.item.subgroups) used.insert(id); }
    std::erase_if(names,[&](const auto& entry) { return !used.contains(entry.first); });
}
inline std::array<Vector,8> ItemBounds(std::span<const LiveItem> items,std::span<const std::uint64_t> ids) {
    Vector minimum{},maximum{}; bool first = true;
    const std::unordered_set<std::uint64_t> selected(ids.begin(),ids.end());
    for (const auto& item : items) if (selected.contains(item.id)) for (const auto& corner : item.corners) {
        if (first) { minimum = maximum = corner; first = false; }
        for (std::size_t a = 0; a < 3; ++a) { minimum[a] = std::min(minimum[a],corner[a]); maximum[a] = std::max(maximum[a],corner[a]); }
    }
    std::array<Vector,8> result{};
    for (std::size_t n = 0; n < 8; ++n) for (std::size_t a = 0; a < 3; ++a) result[n][a] = (n&(std::size_t{1}<<a)) ? maximum[a] : minimum[a];
    return result;
}
struct SelectionAssembly {
    struct Member { LiveItem object; Pose local; std::array<Vector,8> corners; };
    LiveItem root;
    Pose reference;
    std::vector<Member> members;
    std::unordered_map<std::uint64_t,std::size_t> index;
    Vector minimum{},maximum{};
    std::size_t attached{},detached{};
    bool retiring{};
    bool Ready() const { return !retiring && attached == members.size(); }
    void Include(const LiveItem& item) {
        if (members.empty()) reference = root.item.pose;
        const auto parent = NativeTransform(root.item.pose);
        const editor::Quaternion inverse{-parent.rotation[0],-parent.rotation[1],-parent.rotation[2],parent.rotation[3]};
        Member member; member.object = item; member.local = item.item.pose;
        member.local.position = editor::Rotated(inverse,editor::geometry::Sub(item.item.pose.position,parent.translation));
        member.local.rotation = editor::Euler(editor::Multiply(inverse,NativeTransform(item.item.pose).rotation));
        for (std::size_t a = 0; a < 3; ++a) { member.local.position[a] /= parent.scale[a]; member.local.scale[a] /= parent.scale[a]; }
        for (std::size_t n = 0; n < 8; ++n) {
            member.corners[n] = editor::Rotated(inverse,editor::geometry::Sub(item.corners[n],parent.translation));
            for (std::size_t a = 0; a < 3; ++a) member.corners[n][a] /= parent.scale[a];
            if (members.empty() && n == 0) minimum = maximum = member.corners[n];
            for (std::size_t a = 0; a < 3; ++a) { minimum[a] = std::min(minimum[a],member.corners[n][a]); maximum[a] = std::max(maximum[a],member.corners[n][a]); }
        }
        index[item.id] = members.size(); members.push_back(std::move(member));
    }
    void ClampScale(Pose& pose) const {
        double low = 0.01,high = 1000;
        for (const auto& member : members) for (const auto scale : member.local.scale) { low = std::max(low,0.01/scale); high = std::min(high,1000.0/scale); }
        pose.scale.fill(std::clamp(pose.scale[0],low,high));
    }
    std::array<Vector,8> Corners() const {
        std::array<Vector,8> result{}; const auto transform = NativeTransform(root.item.pose);
        for (std::size_t n = 0; n < 8; ++n) {
            Vector point{}; for (std::size_t a = 0; a < 3; ++a) point[a] = (n&(std::size_t{1}<<a)) ? maximum[a] : minimum[a];
            result[n] = editor::TransformPoint(transform,point);
        }
        return result;
    }
    void Synchronize(std::span<LiveItem> items) const {
        const auto transform = NativeTransform(root.item.pose);
        const bool unchanged = root.item.pose.position == reference.position && root.item.pose.rotation == reference.rotation && root.item.pose.scale == reference.scale;
        for (auto& item : items) {
            const auto entry = index.find(item.id); if (entry == index.end()) continue;
            const auto& member = members[entry->second];
            item.item.pose = unchanged ? member.object.item.pose : BlueprintItemPose(root.item.pose,member.local);
            if (unchanged) { item.corners = member.object.corners; item.center = member.object.center; item.extent = member.object.extent; item.anchor = member.object.anchor; continue; }
            for (std::size_t n = 0; n < 8; ++n) item.corners[n] = editor::TransformPoint(transform,member.corners[n]);
            for (std::size_t a = 0; a < 3; ++a) {
                auto low = item.corners[0][a],high = low;
                for (const auto& point : item.corners) { low = std::min(low,point[a]); high = std::max(high,point[a]); }
                item.center[a] = std::midpoint(low,high); item.extent[a] = (high-low)/2;
            }
            item.anchor = item.has_local_anchor ? editor::TransformPoint(PlacedTransform(item.item, item.item.pose),item.local_anchor) : item.center;
        }
    }
};
inline bool RectHits(const editor::Box& box,editor::Point start,editor::Point end) {
    editor::Point minimum{},maximum{}; bool first = true;
    for (std::size_t n = 0; n < box.points.size(); ++n) if (box.visible[n]) {
        if (first) { minimum = maximum = box.points[n]; first = false; }
        for (unsigned a = 0; a < 2; ++a) { minimum[a] = std::min(minimum[a],box.points[n][a]); maximum[a] = std::max(maximum[a],box.points[n][a]); }
    }
    return !first && maximum[0] >= std::min(start[0],end[0]) && minimum[0] <= std::max(start[0],end[0]) &&
        maximum[1] >= std::min(start[1],end[1]) && minimum[1] <= std::max(start[1],end[1]);
}
}
