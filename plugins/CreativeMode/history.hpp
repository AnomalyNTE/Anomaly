#pragma once
#include "engine.hpp"
#include <deque>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>

namespace creative_mode {
inline bool SamePose(const Pose& a,const Pose& b) { return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale; }
inline bool SameItem(const Item& a,const Item& b) { return a.asset == b.asset && a.mirror_axes == b.mirror_axes && SamePose(a.pose,b.pose) && a.collision == b.collision && a.group == b.group && a.subgroups == b.subgroups && a.locked == b.locked && a.hidden == b.hidden && a.custom_data == b.custom_data && a.light == b.light && a.furniture_class == b.furniture_class && a.source_lights == b.source_lights && a.source_mesh == b.source_mesh; }
inline bool SameNativeKey(const NativeEdit& a,const NativeEdit& b) {
    if (a.kind != b.kind) return false;
    if (IsFastGeo(a.kind)) {
        return a.container.id == b.container.id && a.container.generation == b.container.generation &&
            a.fastgeo_comp == b.fastgeo_comp && a.instance_index == b.instance_index;
    }
    return a.component.id == b.component.id && a.component.generation == b.component.generation && a.instance_index == b.instance_index;
}
inline bool IsNativeModified(const NativeEdit& edit) {
    return edit.hidden || edit.group != 0 || !SamePose(edit.pose,edit.original_pose) || edit.custom_data != edit.original_custom_data;
}
inline bool MatchesNativeFilters(const NativeEdit& edit, const NativeFilters& filters) {
    return (!filters.kind || edit.kind == *filters.kind) && (!filters.modified || IsNativeModified(edit)) &&
        (!filters.hidden || edit.hidden) && (!filters.colorable || edit.can_color);
}
inline bool SameNativeState(const NativeEdit& a,const NativeEdit& b) {
    return SamePose(a.pose,b.pose) && a.hidden == b.hidden && a.group == b.group && a.custom_data == b.custom_data;
}
enum class EditKind { place,remove,transform,duplicate,group,ungroup,restore,clear,rename,lock,replace,collision,hide,variant,lighting,furniture };
struct HistoryObject { std::uint64_t id{}; Item item; };
struct HistoryRoot { std::uint64_t id{}; Pose pose; };
struct HistoryState {
    std::vector<HistoryObject> objects;
    std::vector<std::uint64_t> selection;
    HistoryRoot root;
    GroupNames names;
    std::vector<NativeEdit> native_edits;
    std::vector<std::uint64_t> native_selection;
    std::shared_ptr<const std::vector<NativeEdit>> applied_plan;
};
inline HistoryState CaptureHistory(std::span<const LiveItem> items,std::span<const std::uint64_t> selection,HistoryRoot root = {},const GroupNames& names = {},std::span<const NativeEdit> native_edits = {},std::span<const std::uint64_t> native_selection = {}) {
    HistoryState result; result.objects.reserve(items.size()); result.selection.assign(selection.begin(),selection.end()); result.root = root;
    result.names = names; for (const auto& item : items) result.objects.push_back({item.id,item.item});
    result.native_edits.assign(native_edits.begin(),native_edits.end());
    result.native_selection.assign(native_selection.begin(),native_selection.end());
    return result;
}
struct HistoryChange { std::uint64_t id{}; std::optional<Item> before,after; };
struct HistoryNativeChange { NativeEdit before,after; };
struct HistoryEntry {
    EditKind kind{};
    std::vector<HistoryChange> changes;
    std::vector<std::uint64_t> selection_before,selection_after;
    HistoryRoot root_before,root_after;
    std::optional<GroupNames> names_before,names_after;
    std::vector<HistoryNativeChange> native_changes;
    std::vector<std::uint64_t> native_selection_before,native_selection_after;
    std::shared_ptr<const std::vector<NativeEdit>> plan_before,plan_after;
    bool MetadataOnly() const {
        return native_changes.empty() && std::all_of(changes.begin(),changes.end(),[](const auto& change) {
            return change.before && change.after && change.before->asset == change.after->asset && change.before->mirror_axes == change.after->mirror_axes &&
                SamePose(change.before->pose,change.after->pose) && change.before->collision == change.after->collision &&
                change.before->hidden == change.after->hidden && change.before->custom_data == change.after->custom_data && change.before->light == change.after->light &&
                change.before->furniture_class == change.after->furniture_class && change.before->source_lights == change.after->source_lights &&
                change.before->source_mesh == change.after->source_mesh;
        });
    }
    std::size_t Bytes() const {
        auto size = sizeof(*this) + changes.capacity() * sizeof(HistoryChange) +
            native_changes.capacity() * sizeof(HistoryNativeChange) +
            (selection_before.capacity() + selection_after.capacity() +
             native_selection_before.capacity() + native_selection_after.capacity()) * sizeof(std::uint64_t);
        const auto native_bytes = [](const NativeEdit& edit) {
            return edit.asset.capacity() + 1 + edit.actor_name.capacity() + 1 +
                (edit.custom_data.capacity() + edit.original_custom_data.capacity()) * sizeof(float);
        };
        for (const auto& change : native_changes) size += native_bytes(change.before) + native_bytes(change.after);
        for (const auto* plan : {plan_before.get(),plan_after.get()}) if (plan) {
            size += plan->capacity() * sizeof(NativeEdit);
            for (const auto& edit : *plan) size += native_bytes(edit);
        }
        const auto item_bytes = [](const Item& item) {
            auto size = item.asset.capacity()+1+item.furniture_class.capacity()+1+item.subgroups.capacity()*sizeof(std::uint32_t)+item.custom_data.capacity()*sizeof(float)+
                item.source_lights.capacity()*sizeof(LightSource);
            for (const auto& light : item.source_lights) size += light.asset.capacity()+1+light.object.capacity()+1;
            if (const auto& mesh = item.source_mesh) size += mesh->asset.capacity()+1+mesh->object.capacity()+1;
            return size;
        };
        for (const auto& change : changes) { if (change.before) size += item_bytes(*change.before); if (change.after) size += item_bytes(*change.after); }
        for (const auto* names : {&names_before,&names_after}) if (*names) for (const auto& [id,name] : **names) size += sizeof(GroupNames::value_type)+4*sizeof(void*)+name.capacity()+1;
        return size;
    }
};
inline HistoryEntry HistoryDifference(EditKind kind,const HistoryState& before,const HistoryState& after) {
    HistoryEntry result; result.kind = kind; result.selection_before = before.selection; result.selection_after = after.selection;
    result.root_before = before.root; result.root_after = after.root;
    result.native_selection_before = before.native_selection; result.native_selection_after = after.native_selection;
    if (before.applied_plan != after.applied_plan) {
        result.plan_before = before.applied_plan;
        result.plan_after = after.applied_plan;
    }
    if (before.names != after.names) { result.names_before = before.names; result.names_after = after.names; }
    std::unordered_map<std::uint64_t,const Item*> old,newer;
    for (const auto& object : before.objects) old.emplace(object.id,&object.item);
    for (const auto& object : after.objects) newer.emplace(object.id,&object.item);
    for (const auto& object : before.objects) {
        const auto found = newer.find(object.id);
        if (found == newer.end()) result.changes.push_back({object.id,object.item,{}});
        else if (!SameItem(object.item,*found->second)) result.changes.push_back({object.id,object.item,*found->second});
    }
    for (const auto& object : after.objects) if (!old.contains(object.id)) result.changes.push_back({object.id,{},object.item});
    for (const auto& prev : before.native_edits) {
        const auto found = std::find_if(after.native_edits.begin(),after.native_edits.end(),[&](const NativeEdit& cur) { return SameNativeKey(prev,cur); });
        if (found != after.native_edits.end()) {
            if (!SameNativeState(prev,*found)) result.native_changes.push_back({prev,*found});
        } else if (IsNativeModified(prev)) {
            NativeEdit restored = prev; restored.pose = prev.original_pose; restored.hidden = false; restored.group = 0; restored.custom_data = prev.original_custom_data;
            result.native_changes.push_back({prev,std::move(restored)});
        }
    }
    for (const auto& cur : after.native_edits) {
        const bool had = std::any_of(before.native_edits.begin(),before.native_edits.end(),[&](const NativeEdit& prev) { return SameNativeKey(prev,cur); });
        if (!had && IsNativeModified(cur)) {
            NativeEdit orig = cur; orig.pose = cur.original_pose; orig.hidden = false; orig.group = 0; orig.custom_data = cur.original_custom_data;
            result.native_changes.push_back({std::move(orig),cur});
        }
    }
    result.changes.shrink_to_fit(); result.native_changes.shrink_to_fit(); return result;
}
inline HistoryState HistoryEndpoint(const HistoryEntry& entry,bool after) {
    HistoryState result; result.selection = after ? entry.selection_after : entry.selection_before; result.root = after ? entry.root_after : entry.root_before;
    result.native_selection = after ? entry.native_selection_after : entry.native_selection_before;
    result.applied_plan = after ? entry.plan_after : entry.plan_before;
    for (const auto& change : entry.native_changes) result.native_edits.push_back(after ? change.after : change.before);
    if (const auto& names = after ? entry.names_after : entry.names_before) result.names = *names;
    for (const auto& change : entry.changes) if (const auto& item = after ? change.after : change.before) result.objects.push_back({change.id,*item});
    return result;
}
class EditHistory {
public:
    static constexpr std::size_t MaximumSteps = 64,MaximumBytes = 64*1024*1024;
    struct Pending { EditKind kind; HistoryState before; std::uint64_t gesture{}; };
    const Pending* Current() const { return pending_ ? &*pending_ : nullptr; }
    void ForgetUnavailable(const std::unordered_set<std::uint64_t>& ids) {
        if (!pending_ || ids.empty()) return;
        auto& before = pending_->before;
        std::erase_if(before.native_edits, [&](const NativeEdit& edit) { return ids.contains(edit.id); });
        std::erase_if(before.native_selection, [&](auto id) { return ids.contains(id); });
        if (before.applied_plan) {
            auto plan = std::make_shared<std::vector<NativeEdit>>(*before.applied_plan);
            std::erase_if(*plan, [&](const NativeEdit& edit) { return ids.contains(edit.id); });
            before.applied_plan = plan->empty() ? nullptr : std::move(plan);
        }
    }
    void Begin(EditKind kind,HistoryState state,std::uint64_t gesture = 0) { pending_ = Pending{kind,std::move(state),gesture}; }
    std::optional<EditKind> Commit(HistoryState state) {
        if (!pending_) return {};
        auto entry = HistoryDifference(pending_->kind,pending_->before,state); pending_.reset();
        if (entry.changes.empty() && !entry.names_before && entry.native_changes.empty()) return {};
        const auto kind = entry.kind;
        for (const auto& redo : redo_) bytes_ -= redo.Bytes(); redo_.clear();
        Push(undo_,std::move(entry)); return kind;
    }
    std::optional<HistoryEntry> Take(bool redo) {
        auto& stack = redo ? redo_ : undo_; if (stack.empty()) return {};
        bytes_ -= stack.back().Bytes(); auto entry = std::move(stack.back()); stack.pop_back(); return entry;
    }
    void Complete(HistoryEntry entry,bool redo) { Push(redo ? undo_ : redo_,std::move(entry)); }
    void Interrupted(const HistoryEntry& entry,HistoryState actual,bool redo) {
        // A missing asset can stop a batch after some actors were restored.
        // Keep the remaining work on its original stack and the completed
        // portion on the opposite stack, rather than losing either direction.
        std::unordered_set<std::uint64_t> ids; for (const auto& change : entry.changes) ids.insert(change.id);
        std::erase_if(actual.objects,[&](const auto& object) { return !ids.contains(object.id); });
        std::erase_if(actual.native_edits, [&](const NativeEdit& edit) {
            return std::none_of(entry.native_changes.begin(), entry.native_changes.end(),
                [&](const HistoryNativeChange& change) { return SameNativeKey(edit, change.before); });
        });
        auto before = HistoryEndpoint(entry,false),after = HistoryEndpoint(entry,true);
        if (!entry.plan_before && !entry.plan_after) before.applied_plan = after.applied_plan = actual.applied_plan;
        if (!entry.names_before) before.names = after.names = actual.names;
        auto remaining = redo ? HistoryDifference(entry.kind,actual,after) : HistoryDifference(entry.kind,before,actual);
        auto completed = redo ? HistoryDifference(entry.kind,before,actual) : HistoryDifference(entry.kind,actual,after);
        if (!remaining.changes.empty() || !remaining.native_changes.empty() || remaining.names_before)
            Push(redo ? redo_ : undo_,std::move(remaining));
        if (!completed.changes.empty() || !completed.native_changes.empty() || completed.names_before)
            Push(redo ? undo_ : redo_,std::move(completed));
    }
    std::size_t UndoCount() const { return undo_.size(); }
    std::size_t RedoCount() const { return redo_.size(); }
    std::size_t Bytes() const { return bytes_; }
    void Clear() { undo_.clear(); redo_.clear(); pending_.reset(); bytes_ = 0; }
private:
    void Push(std::deque<HistoryEntry>& stack,HistoryEntry entry) {
        bytes_ += entry.Bytes(); stack.push_back(std::move(entry));
        while (undo_.size()+redo_.size() > MaximumSteps || (bytes_ > MaximumBytes && undo_.size()+redo_.size() > 1)) {
            auto& oldest = undo_.empty() ? redo_ : undo_;
            bytes_ -= oldest.front().Bytes(); oldest.pop_front();
        }
    }
    std::deque<HistoryEntry> undo_,redo_;
    std::optional<Pending> pending_;
    std::size_t bytes_{};
};
struct HistoryReplay {
    HistoryEntry entry;
    bool redo{},metadata_only{};
    std::size_t cursor{};
};
}
