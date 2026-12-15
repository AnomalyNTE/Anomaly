#pragma once
// Game-thread commands, included after the editor's selection and history helpers.
auto FindTracked(Context& c, const NativeEdit& candidate) {
    return std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const NativeEdit& edit) {
        return SameNativeKey(edit, candidate);
    });
}
NativeEdit& TrackNearby(Context& c, const NativeEdit& candidate) {
    const auto found = FindTracked(c, candidate);
    if (found != c.native_edits.end()) return *found;
    auto& edit = c.native_edits.emplace_back(candidate);
    edit.id = c.next_native_id++;
    if (IsNativeModified(edit)) {
        edit.pose = edit.original_pose;
        edit.custom_data = edit.original_custom_data;
        edit.hidden = false;
        edit.group = 0;
        edit.mobility_changed = false;
        Engine::RefreshNativeBounds(edit,Engine::NativeWorldTransform(edit,edit.pose));
    }
    return edit;
}
void SelectNearby(Context& c, const Command& command) {
    if (!c.nearby || c.nearby != command.nearby) return;
    std::vector<std::uint64_t> ids;
    if (command.selection_mode == SelectionMode::toggle) ids = c.selected_native_ids;
    for (auto index : command.nearby_indices) {
        const auto& candidate = c.nearby->items.at(index);
        if (!c.engine->NativeAlive(candidate)) continue;
        const auto id = TrackNearby(c, candidate).id;
        if (Contains(ids,id)) std::erase(ids,id);
        else ids.push_back(id);
    }
    SetNativeSelection(c,std::move(ids));
}
double NearbyDistance(const Vector& a, const Vector& b) {
    return editor::geometry::Length(editor::geometry::Sub(a,b));
}
void NearbyCommand(Context& c, const Command& command) {
    if (command.action == Action::cancel_nearby) {
        c.nearby_job.reset();
        return;
    }
    if (!c.ready || c.nearby_job || c.history.Current() || HistoryBatch(c)) return;
    const auto& settings = command.settings;
    if (command.action == Action::scan_nearby) {
        if (!c.player_valid && !c.camera_valid) return;
        c.nearby_message.clear();
        CancelPreview(c);
        c.waiting_command.reset();
        c.drop_preview_intent.store({});
        auto& job = c.nearby_job.emplace();
        job.results.center = c.player_valid && (!c.free_cam_active || !c.camera_valid) ? c.player_position :
            Vector{c.camera.position[0],c.camera.position[1],c.camera.position[2]};
        job.radius = settings.nearby_radius * 100;
        job.query = settings.nearby_query;
        job.cursor.kind = settings.nearby_kind;
        job.colorable = settings.nearby_colorable;
        job.revision = c.edit_revision;
        return;
    }
    if (c.preview || c.blueprint_preview) return;
    c.nearby_message.clear();
    if (command.action == Action::select_nearby) {
        SelectNearby(c,command);
        return;
    }
    const auto plans = c.persistence.Plans();
    if (command.plans != plans || c.world_path.empty()) return;
    if (command.action == Action::apply_native_plan) {
        const auto& plan = plans->at(command.id);
        if (plan.world != c.world_path) return;
        NearbyJob job;
        job.plans = plans;
        job.plan_index = command.id;
        job.radius = 20000;
        job.revision = c.edit_revision;
        for (const auto& item : plan.items) {
            job.cursor.assets.insert(item.asset);
            if (std::none_of(job.centers.begin(),job.centers.end(),[&](const Vector& point) {
                return NearbyDistance(point,item.origin.position) < job.radius - 1;
            })) job.centers.push_back(item.origin.position);
        }
        job.results.center = job.centers.front();
        c.nearby_job = std::move(job);
        return;
    }
    auto updated = std::make_shared<NativePlans>(*plans);
    if (command.action == Action::delete_native_plan) {
        if (updated->at(command.id).world != c.world_path) return;
        updated->erase(updated->begin() + command.id);
    } else {
        NativePlan plan{c.world_path,command.plan_name};
        if (plan.name.empty() || plan.name.size() > 96) return;
        for (const auto& edit : c.native_edits) {
            if (!IsNativeModified(edit)) continue;
            if (!AssetPath(edit.asset) || plan.items.size() >= Limits::SpawnBatch) {
                c.nearby_message = c.localizer.Text("plans.invalid", "A model is missing or the plan exceeds 1024 objects");
                return;
            }
            plan.items.push_back({edit.kind,edit.asset,edit.original_pose,edit.pose,edit.scale_signs,
                                  edit.hidden,edit.custom_data,edit.group});
        }
        if (plan.items.empty()) {
            c.nearby_message = c.localizer.Text("plans.empty", "Edit a native object before saving");
            return;
        }
        const auto existing = std::find_if(updated->begin(),updated->end(),[&](const NativePlan& other) {
            return other.world == plan.world && other.name == plan.name;
        });
        if (existing == updated->end()) updated->push_back(std::move(plan));
        else *existing = std::move(plan);
    }
    if (!c.persistence.ChangePlans(updated))
        c.nearby_message = c.localizer.Text("plans.error", "Could not read or save native scene plans");
}
void ApplyNearbyPlan(Context& c, NearbyJob& job) {
    const auto& plan = job.plans->at(job.plan_index);
    if (plan.world != c.world_path || job.plans != c.persistence.Plans()) return;
    auto& candidates = job.results.items;
    for (const auto& edit : c.native_edits)
        if (c.engine->NativeAlive(edit)) candidates.push_back(edit);
    // A second match in either direction makes the assignment ambiguous.
    std::vector<const NativeEdit*> matches(plan.items.size());
    std::unordered_map<const NativeEdit*,std::size_t> uses;
    for (std::size_t i = 0; i < plan.items.size(); ++i) {
        for (const auto& edit : candidates) {
            if (!plan.items[i].Matches(edit)) continue;
            if (matches[i]) { matches[i] = nullptr; break; }
            matches[i] = &edit;
        }
        if (matches[i]) ++uses[matches[i]];
    }
    std::erase_if(uses, [](const auto& pair) { return pair.second != 1; });
    std::vector<NativeEdit> applied;
    std::unordered_map<std::uint32_t,std::uint32_t> groups;
    BeginEdit(c,EditKind::restore);
    try {
        for (std::size_t i = 0; i < matches.size(); ++i) {
            const auto* match = matches[i];
            if (!match || !uses.contains(match) || !c.engine->NativeAlive(*match)) continue;
            const auto& item = plan.items[i];
            if ((!match->can_color && match->custom_data != item.color) ||
                (item.kind != NativeKind::static_mesh && item.color.size() > match->color_slots.value_or(0)) ||
                (!match->can_transform && (!SamePose(match->pose,item.pose) || match->hidden != item.hidden))) continue;
            auto& edit = TrackNearby(c,*match);
            auto target = edit;
            target.pose = item.pose;
            target.custom_data = item.color;
            target.hidden = item.hidden;
            target.group = 0;
            if (item.group) {
                auto& group = groups[item.group];
                if (!group) group = c.next_native_group_id++;
                target.group = group;
            }
            ApplyNativeState(c,edit,target);
            applied.push_back(edit);
        }
        if (!applied.empty()) {
            // Switching presets only retires objects still in their last applied state.
            if (c.applied_plan) for (const auto& previous : *c.applied_plan) {
                if (std::any_of(applied.begin(),applied.end(),[&](const auto& e) { return SameNativeKey(previous,e); })) continue;
                auto found = FindTracked(c,previous);
                if (found != c.native_edits.end() && SameNativeState(*found,previous)) {
                    c.engine->RestoreNative(*found);
                    found->group = 0;
                }
            }
            PruneSingleNativeGroups(c);
            for (auto& edit : applied) edit.group = FindTracked(c,edit)->group;
            c.applied_plan = std::make_shared<const std::vector<NativeEdit>>(applied);
            c.nearby.reset();
            SetNativeSelection(c,{});
        }
    } catch (...) {
        ++c.edit_revision;
        ++c.scene_revision;
        FinishEdit(c);
        throw;
    }
    FinishEdit(c);
    const auto count = std::to_string(applied.size()), skipped = std::to_string(plan.items.size()-applied.size());
    const std::array args{std::string_view(count),std::string_view(skipped)};
    c.nearby_message = c.localizer.Format("plans.applied","Applied {0} objects · Skipped {1}",args);
}
void TickNearby(Context& c, Handle pawn) {
    if (!c.nearby_job) return;
    auto& job = *c.nearby_job;
    if (job.revision != c.edit_revision || c.history.Current() || c.history_replay || c.preview || c.blueprint_preview || HistoryBatch(c)) {
        c.nearby_job.reset();
        c.nearby_message = c.localizer.Text("nearby.changed","Scene changed during scan. Scan again");
        return;
    }
    try {
        std::vector<Address> ignored;
        if (job.cursor.phase == Engine::AreaCursor::Phase::actors && !job.cursor.initialized) {
            const auto ignore = [&](Handle h) { if (const auto address = c.engine->Resolve(h)) ignored.push_back(address); };
            ignore(pawn);
            for (const auto& item : c.items) ignore(item.actor);
            for (const auto& item : c.discarded_previews) ignore(item.actor);
            ignore(c.free_cam_actor.actor);
            ignore(c.load_anchor.actor);
            if (c.selection_assembly) ignore(c.selection_assembly->root.actor);
        }
        auto slice = c.engine->ScanNativeInArea(job.results.center,job.radius,job.query,Limits::SpawnBatch,ignored,&job.cursor);
        auto& results = job.results;
        results.truncated |= slice.truncated;
        for (auto& edit : slice.items) {
            if (job.plans) {
                const auto& items = job.plans->at(job.plan_index).items;
                if (FindTracked(c,edit) != c.native_edits.end() ||
                    std::none_of(items.begin(),items.end(),[&](const auto& item) { return item.Matches(edit); })) continue;
                if (std::any_of(results.items.begin(),results.items.end(),[&](const auto& e) { return SameNativeKey(e,edit); })) continue;
            } else {
                if (job.colorable && !edit.can_color) continue;
                // A rescan of a moved object must not turn its edited pose into
                // the baseline when it is later restored and selected again.
                auto tracked = FindTracked(c,edit);
                if (tracked != c.native_edits.end()) {
                    edit = *tracked;
                    edit.id = 0;
                }
            }
            results.items.push_back(std::move(edit));
        }
        const auto nearer = [&](const NativeEdit& a,const NativeEdit& b) {
            return NearbyDistance(a.pose.position,results.center) < NearbyDistance(b.pose.position,results.center);
        };
        if (!job.plans && results.items.size() > Limits::SpawnBatch) {
            std::nth_element(results.items.begin(),results.items.begin()+Limits::SpawnBatch,results.items.end(),nearer);
            results.items.resize(Limits::SpawnBatch);
            results.truncated = true;
        }
        if (job.cursor.phase != Engine::AreaCursor::Phase::done) return;
        if (job.plans) {
            if (++job.center_index < job.centers.size()) {
                job.cursor.Advance(Engine::AreaCursor::Phase::actors);
                results.center = job.centers[job.center_index];
                return;
            }
            if (results.truncated) c.nearby_message = c.localizer.Text("plans.incomplete","Incomplete scan. Plan application cancelled");
            else ApplyNearbyPlan(c,job);
        } else {
            std::stable_sort(results.items.begin(),results.items.end(),nearer);
            c.nearby = std::make_shared<const NearbyResults>(std::move(results));
        }
        c.nearby_job.reset();
    } catch (...) {
        c.nearby_job.reset();
        throw;
    }
}
