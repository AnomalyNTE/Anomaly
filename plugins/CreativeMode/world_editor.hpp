#pragma once
#include <cstdio>
// Included in plugin.cpp: AHUD supplies current-frame projection; ImGui draws
// the resulting primitives. Render only sends typed intents to the Game owner.
void ANOMALY_CALL DrawAhud(void* raw, const AnomalyUe5AhudFrameV1* native) noexcept {
    if (!raw || !native || native->struct_size < sizeof(*native) || !native->project || !native->viewport_width || !native->viewport_height) return;
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!c.active || !c.ready || !c.editor_interactive.load()) { c.editor_frame.store({}); return; }
        const auto controls = c.editor_settings.load();
        if (!controls || !controls->editor_enabled) { c.editor_frame.store({}); return; }
        AnomalyInputSnapshotV1 current_input{sizeof(current_input)};
        if (!c.input || !c.input->snapshot || c.input->snapshot(c.input->user,&current_input).code != 0 ||
            !(current_input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_MOUSE)) { c.editor_frame.store({}); return; }
        if (c.pending_pick) {
            const auto mouse = *c.pending_pick; c.pending_pick.reset();
            const auto end = c.pending_rect_end; c.pending_rect_end.reset();
            const auto mode = c.pending_selection_mode;
            double closest = std::numeric_limits<double>::max(); std::uint64_t chosen{};
            std::vector<std::uint64_t> hits;
            // Project full geometry only on a click, rather than projecting all
            // placed objects on every frame. Original world props are excluded.
            const auto locked_groups = (end || c.pending_expand_group) ? LockedGroups(c) : std::unordered_set<std::uint32_t>{};
            const auto is_locked_pick = [&](const LiveItem& item) {
                return c.locked_ids.contains(item.id) ||
                    ((end || c.pending_expand_group) && item.item.group && locked_groups.contains(item.item.group));
            };
            double locked_closest = std::numeric_limits<double>::max();
            std::uint64_t locked_chosen{};
            const FastProjector projector = (c.camera_valid && c.items.size() > 64)
                ? FastProjector::Fit(*native,
                    {c.camera.position[0], c.camera.position[1], c.camera.position[2]},
                    {c.camera.rotation[0], c.camera.rotation[1], c.camera.rotation[2]})
                : FastProjector{};
            const float pick_min_x = end ? std::min(mouse[0], (*end)[0]) : mouse[0];
            const float pick_max_x = end ? std::max(mouse[0], (*end)[0]) : mouse[0];
            const float pick_min_y = end ? std::min(mouse[1], (*end)[1]) : mouse[1];
            const float pick_max_y = end ? std::max(mouse[1], (*end)[1]) : mouse[1];
            const auto frustum = projector.valid ? projector.MakeQueryFrustum(pick_min_x, pick_max_x, pick_min_y, pick_max_y) : FastProjector::QueryFrustum{};
            const auto test_candidate = [&](std::size_t idx, std::uint64_t id) {
                if (c.hidden_ids.contains(id)) return;
                const auto& item = c.items[idx];
                const bool locked_item = is_locked_pick(item);
                if (locked_item && (end || mode != SelectionMode::replace)) return;
                if (projector.valid && !projector.CouldOverlap(item.corners, pick_min_x, pick_max_x, pick_min_y, pick_max_y, !end)) return;
                const auto box = editor::ProjectBox(*native,item.corners);
                if (end) { if (RectHits(box,mouse,*end)) hits.push_back(item.id); }
                else if (editor::HitBox(box,mouse)) {
                    if (locked_item) {
                        if (box.depth < locked_closest) { locked_chosen = item.id; locked_closest = box.depth; }
                    } else if (box.depth < closest) {
                        chosen = item.id; closest = box.depth;
                    }
                }
            };
            if (projector.valid) {
                projector.ForEachFrustumCandidate(frustum, c.items, test_candidate);
            } else {
                const auto bounds_cache = c.items.BoundsCache();
                for (std::size_t idx = 0; idx < bounds_cache.size(); ++idx) test_candidate(idx, bounds_cache[idx].id);
            }
            if (!end && !chosen && locked_chosen) chosen = locked_chosen;
            if (!end && chosen) hits.push_back(chosen);
            if (!end && !c.pending_expand_group) {
                if (chosen) SetSelection(c,{chosen},chosen);
                else ClearSelection(c);
            } else {
                Select(c,hits,mode,chosen);
            }
            c.pending_expand_group = true;
        }
        auto frame = std::make_shared<editor::Frame>(); frame->world = c.world;
        frame->width = native->viewport_width; frame->height = native->viewport_height;
        if (const auto& ring = c.terrain_editor.ring; !ring.empty()) {
            frame->terrain_spacing = c.terrain_editor.spacing;
            frame->terrain_ring.reserve(ring.size());
            editor::Point a{},b{};
            bool previous = editor::Project(*native,ring.back(),a);
            for (const auto& point : ring) {
                const bool visible = editor::Project(*native,point,b);
                if (previous && visible) frame->terrain_ring.emplace_back(a,b);
                previous = visible; a = b;
            }
            c.editor_frame.store(std::move(frame));
            return;
        }
        const LiveItem* selected{};
        bool has_native_selection{};
        bool native_all_hidden{true};
        std::uint64_t native_sel_id{};
        Pose native_sel_pose{};
        Vector native_sel_anchor{};
        std::array<Vector,8> active_corners{};
        bool has_active_corners{};
        const auto highlighted = c.highlight.load();
        if (highlighted) if (const auto* item = c.items.Find(highlighted)) {
            selected = item; frame->selected_box = editor::ProjectBox(*native,item->corners);
            active_corners = item->corners; has_active_corners = true;
        }
        if (c.selected_ids.size() > 1) {
            const auto corners = c.selection_assembly && !c.selection_assembly->retiring ? c.selection_assembly->Corners() : ItemBounds(c.items,c.selected_ids);
            frame->selected_box = editor::ProjectBox(*native,corners); frame->uniform_scale_only = true;
            active_corners = corners; has_active_corners = true;
            selected = SelectionReady(c) ? &c.selection_assembly->root : nullptr;
        } else if (!SelectionReady(c)) selected = nullptr;
        if (c.preview) {
            frame->preview_box = editor::ProjectBox(*native,c.preview->corners); selected = &*c.preview; frame->preview = true;
            active_corners = c.preview->corners; has_active_corners = true;
        }
        if (c.blueprint_preview) {
            const auto& group = *c.blueprint_preview;
            const bool loading_bp = group.placing || (group.blueprint && group.items.size() < group.blueprint->items.size());
            const auto corners = group.Corners();
            frame->preview_box = editor::ProjectBox(*native,corners); frame->preview = true; frame->uniform_scale_only = true;
            active_corners = corners; has_active_corners = true;
            selected = loading_bp ? nullptr : &group.root;
        }
        if (!selected && !c.preview && !c.blueprint_preview && !c.selected_native_ids.empty()) {
            if (c.selected_native_ids.size() == 1) {
                const auto target_id = c.selected_native_ids.front();
                for (const auto& edit : c.native_edits) {
                    if (edit.id == target_id) {
                        has_native_selection = true;
                        native_all_hidden = edit.hidden;
                        native_sel_id = edit.id;
                        native_sel_pose = edit.pose;
                        native_sel_anchor = Finite(edit.anchor) ? edit.anchor : edit.pose.position;
                        frame->selected_box = editor::ProjectBox(*native, edit.corners);
                        active_corners = edit.corners;
                        has_active_corners = true;
                        break;
                    }
                }
            } else {
                std::size_t found_count{};
                for (const auto nid : c.selected_native_ids) {
                    for (const auto& edit : c.native_edits) {
                        if (edit.id == nid) {
                            ++found_count;
                            if (!edit.hidden) native_all_hidden = false;
                            break;
                        }
                    }
                }
                if (found_count > 0) {
                    has_native_selection = true;
                    native_sel_id = c.selected_native_ids.front();
                    const auto corners = NativeSelectionCorners(c);
                    native_sel_pose = NativeSelectionPose(c);
                    native_sel_anchor = native_sel_pose.position;
                    frame->selected_box = editor::ProjectBox(*native, corners);
                    frame->uniform_scale_only = true;
                    active_corners = corners;
                    has_active_corners = true;
                }
            }
        }
        if (selected || has_native_selection) {
            const bool native_world = has_native_selection;
            frame->id = native_world ? native_sel_id : selected->id;
            frame->scene_revision = c.scene_revision;
            frame->pose = native_world ? native_sel_pose : selected->item.pose;
            frame->selected = true;
            frame->native_world = native_world;
            frame->anchor = native_world
                ? native_sel_anchor
                : ((!frame->uniform_scale_only && Finite(selected->anchor)) ? selected->anchor : selected->item.pose.position);
            frame->ground_z = c.ground_anchor_z;
            frame->ground_point = c.ground_point;
            frame->ground_normal = c.ground_normal;
            frame->local_move = controls->local_move;
            frame->snap_enabled = controls->snap;
            frame->active_corners = active_corners; frame->has_active_corners = has_active_corners;
            const bool selection_locked = native_world ? native_all_hidden : (!frame->preview && (c.published_selection_summary ? c.published_selection_summary->any_locked : AnyLocked(c, c.selected_ids)));
            frame->handle_visibility = selection_locked ? std::array<bool,3>{false,false,false}
                : std::array<bool,3>{controls->move_handles,controls->rotate_handles,controls->scale_handles};
            frame->snap_guides = !selection_locked && controls->move_handles && c.snap_grid_requested.load(); frame->grid_step = controls->grid;
            const auto previous = c.editor_frame.load();
            const auto same_box = [](const editor::Box& a,const editor::Box& b) {
                return a.points == b.points && a.visible == b.visible && a.depth == b.depth && a.complete == b.complete;
            };
            // Use current native projections as the cache key. No UE callback or
            // pointer escapes its AHUD frame, and moving the camera invalidates it.
            if (previous && Same(previous->world,frame->world) && previous->id == frame->id && previous->scene_revision == frame->scene_revision &&
                previous->width == frame->width && previous->height == frame->height && SamePose(previous->pose,frame->pose) &&
                previous->anchor == frame->anchor && previous->ground_z == frame->ground_z && previous->ground_point == frame->ground_point && previous->ground_normal == frame->ground_normal && previous->local_move == frame->local_move &&
                previous->preview == frame->preview && previous->native_world == frame->native_world && previous->uniform_scale_only == frame->uniform_scale_only && previous->snap_enabled == frame->snap_enabled &&
                previous->handle_visibility == frame->handle_visibility && previous->snap_guides == frame->snap_guides && previous->grid_step == frame->grid_step &&
                same_box(previous->selected_box,frame->selected_box) && same_box(previous->preview_box,frame->preview_box)) return;
            if (has_active_corners && controls->move_handles && controls->snap && !c.items.empty()) {
                double active_radius{};
                for (const auto& pt : active_corners) active_radius = std::max(active_radius, editor::geometry::Length(editor::geometry::Sub(pt, frame->anchor)));
                std::vector<std::pair<double, std::size_t>> candidates;
                const double base_reach = active_radius + 2500.0;
                c.items.QuerySphereCandidates(frame->anchor, base_reach, [&](std::size_t i, const LiveItem& item) {
                    if (c.hidden_ids.contains(item.id)) return;
                    if (!frame->preview && !frame->native_world && c.selected_set.contains(item.id)) return;
                    const double dx = item.center[0] - frame->anchor[0];
                    const double dy = item.center[1] - frame->anchor[1];
                    const double dz = item.center[2] - frame->anchor[2];
                    const double item_radius = editor::geometry::Length(item.extent);
                    const double limit = base_reach + item_radius;
                    const double dist2 = dx * dx + dy * dy + dz * dz;
                    if (dist2 <= limit * limit) candidates.emplace_back(dist2, i);
                });
                if (candidates.size() > 64) {
                    std::nth_element(candidates.begin(), candidates.begin() + 64, candidates.end());
                    candidates.resize(64);
                }
                frame->snap_targets.reserve(candidates.size());
                for (const auto& [dist2, index] : candidates) frame->snap_targets.push_back(c.items[index].corners);
            }
            if (!selection_locked) editor::BuildHandles(*frame,*native,*controls);
            if (frame->snap_guides) {
                const auto step = controls->grid;
                if (frame->local_move) {
                    const auto q = NativeTransform(frame->pose).rotation;
                    const std::array axes{editor::Rotated(q,{1,0,0}), editor::Rotated(q,{0,1,0})};
                    for (std::size_t axis = 0; axis < 2; ++axis) for (int n = -6; n <= 6; ++n) {
                        const auto mid = editor::geometry::Add(frame->anchor, editor::geometry::Scale(axes[axis], n*step));
                        const auto span = editor::geometry::Scale(axes[1-axis], 6*step);
                        editor::Point screen_a{},screen_b{};
                        if (editor::Project(*native,editor::geometry::Sub(mid,span),screen_a) && editor::Project(*native,editor::geometry::Add(mid,span),screen_b))
                            frame->snap_grid.emplace_back(screen_a,screen_b);
                    }
                } else {
                    auto center = frame->anchor;
                    for (std::size_t a = 0; a < 2; ++a) center[a] = std::round(center[a]/step)*step;
                    for (std::size_t axis = 0; axis < 2; ++axis) for (int n = -6; n <= 6; ++n) {
                        auto a = center,b = center;
                        a[axis] += n*step; b[axis] += n*step;
                        a[1-axis] -= 6*step; b[1-axis] += 6*step;
                        editor::Point screen_a{},screen_b{};
                        if (editor::Project(*native,a,screen_a) && editor::Project(*native,b,screen_b)) frame->snap_grid.emplace_back(screen_a,screen_b);
                    }
                }
            }
        }
        c.editor_frame.store(std::move(frame));
    } catch (...) { c.editor_frame.store({}); }
}
bool LocateAssetInCatalog(Context& c, std::string_view asset_path, std::vector<float> custom_data = {}) {
    if (!AssetPath(asset_path)) return false;
    auto& r = c.render;
    auto& s = r.settings;
    s.asset.assign(asset_path.begin(), asset_path.end());
    std::fill(std::begin(r.asset), std::end(r.asset), '\0');
    std::copy(s.asset.begin(), s.asset.end(), r.asset);
    NormalizeCustomData(custom_data);
    r.variant_asset = s.asset;
    r.catalog_custom_data = std::move(custom_data);
    if (!r.catalog_custom_data.empty()) r.variant_picker_open = true;
    s.filter.clear();
    r.filter[0] = '\0';
    s.folder.clear();
    s.category = 0;
    r.catalog_page = 0;
    ++r.filtered_revision;
    r.pending_locate_asset = s.asset;
    r.focus_browse_tab = true;
    if (c.window && c.window->set_open && c.window_handle.id) {
        static_cast<void>(c.window->set_open(c.window->user, c.window_handle, 1));
    }
    return true;
}
bool OpenAssetFolder(Context& c, std::string_view asset_path, std::vector<float> custom_data = {}) {
    const auto folder = AssetFolder(asset_path);
    if (folder.empty()) return LocateAssetInCatalog(c, asset_path, std::move(custom_data));
    auto& r = c.render;
    auto& s = r.settings;
    s.asset.assign(asset_path.begin(), asset_path.end());
    std::fill(std::begin(r.asset), std::end(r.asset), '\0');
    std::copy(s.asset.begin(), s.asset.end(), r.asset);
    NormalizeCustomData(custom_data);
    r.variant_asset = s.asset;
    r.catalog_custom_data = std::move(custom_data);
    if (!r.catalog_custom_data.empty()) r.variant_picker_open = true;
    s.filter.clear();
    r.filter[0] = '\0';
    r.folder_filter[0] = '\0';
    s.folder = folder;
    s.category = 0;
    r.catalog_page = 0;
    ExpandFolderAncestors(r.expanded_folders, folder);
    ++r.folder_tree_revision;
    ++r.filtered_revision;
    r.pending_locate_asset = s.asset;
    r.focus_browse_tab = true;
    if (c.window && c.window->set_open && c.window_handle.id) {
        static_cast<void>(c.window->set_open(c.window->user, c.window_handle, 1));
    }
    return true;
}
double NextBrushUnit(std::uint64_t& state) {
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    const auto value = state * 2685821657736338717ull;
    return static_cast<double>(value >> 11) * (1.0 / 9007199254740992.0);
}
void RollBrushTransform(RenderState& r) {
    if (r.settings.brush_random_yaw) {
        r.brush_yaw_delta = std::round((NextBrushUnit(r.brush_rng) * 360.0 - 180.0) * 10.0) / 10.0;
    }
    if (r.settings.brush_random_scale) {
        r.brush_scale_ratio = std::round((0.85 + NextBrushUnit(r.brush_rng) * 0.30) * 100.0) / 100.0;
    }
}
void PauseTerrainMode(Context& c) {
    auto& r = c.render;
    if (r.terrain_hover) QueueTerrainInput(c,{});
    r.terrain_hover = r.terrain_drawing = false;
}
void ExitTerrainMode(Context& c) {
    PauseTerrainMode(c);
    c.render.terrain_mode = false;
}
void EnterBrushMode(Context& c) {
    auto& r = c.render;
    if (!AssetPath(r.settings.asset)) return;
    ExitTerrainMode(c);
    r.world_edit_mode = false;
    r.brush_mode = true;
    r.brush_yaw_delta = 0.0;
    r.brush_scale_ratio = 1.0;
    r.brush_rng ^= GetTickCount64() * 0x9e3779b97f4a7c15ull;
    if (!r.brush_rng) r.brush_rng = 0x9e3779b97f4a7c15ull;
    RollBrushTransform(r);
    r.brush_wheel_sequence = r.input.sequence;
    ShowEditorToolbar(c);
}
void ExitBrushMode(Context& c) {
    auto& r = c.render;
    if (!r.brush_mode) return;
    r.brush_mode = false;
    r.brush_yaw_delta = 0.0;
    r.brush_scale_ratio = 1.0;
    c.drop_preview_intent.store({});
    const auto view = c.view.load();
    if (view && view->has_preview && !view->blueprint_preview) {
        Request(c, {Action::cancel, view->world, r.settings});
    }
}
bool ToggleTerrainMode(Context& c) {
    auto& r = c.render;
    if (r.terrain_mode) { ExitTerrainMode(c); return false; }
    ExitBrushMode(c);
    r.world_edit_mode = r.selecting = false;
    r.terrain_mode = true;
    r.hover_axis = -1;
    const bool changed = !r.settings.editor_enabled;
    r.settings.editor_enabled = true;
    Request(c,{Action::deselect,c.view.load()->world,r.settings});
    ShowEditorToolbar(c);
    return changed;
}
void PublishFreeCam(Context& c) {
    const auto& r = c.render;
    if (r.free_cam_active && r.free_cam_world.id && r.free_cam_pose.Valid()) {
        c.free_cam_intent.store(std::make_shared<const FreeCamIntent>(
            FreeCamIntent{r.free_cam_world, true, r.settings.free_cam_stream, r.free_cam_pose}));
    } else {
        c.free_cam_intent.store({});
    }
}
void EnterFreeCam(Context& c) {
    auto& r = c.render;
    const auto view = c.view.load();
    if (!view || !view->ready || !view->camera_valid || !view->camera_pose.Valid()) return;
    r.free_cam_active = true;
    r.free_cam_world = view->world;
    r.free_cam_pose = view->camera_pose;
    r.free_cam_entry_pose = view->camera_pose;
    r.free_cam_drag = RenderState::FreeCamDrag::none;
    r.free_cam_moved = false;
    r.free_cam_wheel_sequence = r.input.sequence;
    PublishFreeCam(c);
    ShowEditorToolbar(c);
}
void ReturnFreeCamToPlayer(Context& c, const View& view) {
    auto& r = c.render;
    if (!r.free_cam_active) return;
    if (view.player_valid) {
        const auto& p = view.player_position;
        const auto& entry = r.free_cam_entry_pose.position;
        const double moved = std::hypot(p[0] - entry[0], p[1] - entry[1], p[2] - entry[2]);
        if (moved < 800.0 && r.free_cam_entry_pose.Valid()) {
            r.free_cam_pose = r.free_cam_entry_pose;
        } else {
            const auto fwd = Forward(r.free_cam_pose.rotation);
            r.free_cam_pose.position = {p[0] - fwd[0] * 260.0, p[1] - fwd[1] * 260.0, p[2] + 160.0 - fwd[2] * 260.0};
            r.free_cam_pose.rotation[2] = 0.0;
        }
        PublishFreeCam(c);
    } else if (r.free_cam_entry_pose.Valid()) {
        r.free_cam_pose = r.free_cam_entry_pose;
        PublishFreeCam(c);
    }
}
void ExitFreeCam(Context& c) {
    auto& r = c.render;
    if (!r.free_cam_active && !r.free_cam_world.id) return;
    r.free_cam_active = false;
    r.free_cam_world = {};
    r.free_cam_drag = RenderState::FreeCamDrag::none;
    r.free_cam_moved = false;
    PublishFreeCam(c);
}
void FocusFreeCam(Context& c, const editor::Frame* frame, const View& view) {
    auto& r = c.render;
    if (!r.free_cam_active) return;
    Vector target{};
    double radius = 120.0;
    if (frame && frame->has_active_corners) {
        Vector low = frame->active_corners[0], high = frame->active_corners[0];
        for (const auto& pt : frame->active_corners) {
            for (std::size_t a = 0; a < 3; ++a) {
                low[a] = std::min(low[a], pt[a]);
                high[a] = std::max(high[a], pt[a]);
            }
        }
        for (std::size_t a = 0; a < 3; ++a) target[a] = (low[a] + high[a]) * 0.5;
        radius = std::hypot(high[0] - low[0], high[1] - low[1], high[2] - low[2]) * 0.5;
    } else if (frame && frame->selected) {
        target = frame->anchor;
    } else if (!view.selected_ids.empty()) {
        target = view.selection_pose.position;
    } else {
        return;
    }
    FreeCamFocus(r.free_cam_pose, target, radius);
    PublishFreeCam(c);
}
bool SceneInput(Context& c, const AnomalyUiServiceV1& ui) {
    if (!c.input || !c.input->snapshot) { PauseTerrainMode(c); c.snap_input = false; c.snap_grid_requested = false; return false; }
    auto& r = c.render;
    AnomalyInputSnapshotV1 input{sizeof(input)};
    if (c.input->snapshot(c.input->user,&input).code != 0) { PauseTerrainMode(c); c.snap_input = false; c.snap_grid_requested = false; return false; }
    struct Remember { RenderState& r; const AnomalyInputSnapshotV1& input; ~Remember() { r.previous_input = input; } } remember{r,input};
    const bool pressed = (input.mouse_buttons&1) && !(r.previous_input.mouse_buttons&1);
    const bool right = (input.mouse_buttons&2) && !(r.previous_input.mouse_buttons&2);
    r.input = input; r.left_pressed = pressed; r.left_released = !(input.mouse_buttons&1) && (r.previous_input.mouse_buttons&1);
    const auto frame = c.editor_frame.load(); const auto view = c.view.load();
    const auto key = [&](unsigned code, const AnomalyInputSnapshotV1& state) { return (state.keys[code/8] & (1u << (code%8))) != 0; };
    const auto edge = [&](unsigned code) { return key(code,input) && !key(code,r.previous_input); };
    const auto flags = ui.frame_state ? ui.frame_state(ui.user) : 0u;
    const bool typing = (flags&ANOMALY_UI_FRAME_V1_WANT_TEXT_INPUT) != 0;
    const bool over_ui = (flags&ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE) != 0;
    const bool captured = (input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_MOUSE) != 0;
    const bool ui_kb = (input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_KEYBOARD) != 0;
    const bool control = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0;
    const bool fine_input = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0;
    const bool alt_input = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_ALT) != 0;
    if (!Same(r.cam_bookmarks_world, view->world)) {
        ExitTerrainMode(c);
        r.cam_bookmarks_world = view->world;
        for (auto& slot : r.cam_bookmarks) slot.reset();
        r.world_edit_mode = false;
    }
    if (r.free_cam_active && (!captured || !view->ready || view->free_cam_failed || !Same(r.free_cam_world, view->world))) {
        ExitFreeCam(c);
    }
    // Render intent survives a handoff. Do not move the parked editor camera
    // with input intended for the owner currently on screen.
    const bool driving_camera = r.free_cam_active && view->free_cam_active;
    bool rmb_short_click{};
    if (driving_camera && captured && !r.drag.Active() && !r.selecting && r.dragging_asset.empty()) {
        const bool rmb_down = (input.mouse_buttons & 2) != 0;
        const bool mmb_down = (input.mouse_buttons & 4) != 0;
        const bool rmb_released = !rmb_down && (r.previous_input.mouse_buttons & 2) != 0;
        const bool mmb_pressed = mmb_down && !(r.previous_input.mouse_buttons & 4);
        if (r.free_cam_drag == RenderState::FreeCamDrag::none && !over_ui && !typing) {
            if (mmb_pressed) {
                r.free_cam_drag = RenderState::FreeCamDrag::pan;
                r.free_cam_drag_start = r.free_cam_last_mouse = {input.mouse_x, input.mouse_y};
                r.free_cam_moved = false;
            } else if (right) {
                r.free_cam_drag = alt_input ? RenderState::FreeCamDrag::orbit
                    : (fine_input ? RenderState::FreeCamDrag::pan : RenderState::FreeCamDrag::look);
                r.free_cam_drag_start = r.free_cam_last_mouse = {input.mouse_x, input.mouse_y};
                r.free_cam_moved = false;
                if (r.free_cam_drag == RenderState::FreeCamDrag::orbit) {
                    if (frame && frame->selected) {
                        r.free_cam_orbit_pivot = frame->anchor;
                    } else if (!view->selected_ids.empty()) {
                        r.free_cam_orbit_pivot = view->selection_pose.position;
                    } else {
                        const auto fwd = Forward(r.free_cam_pose.rotation);
                        for (std::size_t a = 0; a < 3; ++a) r.free_cam_orbit_pivot[a] = r.free_cam_pose.position[a] + fwd[a] * 500.0;
                    }
                }
            }
        }
        if (r.free_cam_drag != RenderState::FreeCamDrag::none) {
            if (rmb_down || mmb_down) {
                const double dx = static_cast<double>(input.mouse_x) - r.free_cam_last_mouse[0];
                const double dy = static_cast<double>(input.mouse_y) - r.free_cam_last_mouse[1];
                r.free_cam_last_mouse = {input.mouse_x, input.mouse_y};
                if (!r.free_cam_moved && std::hypot(input.mouse_x - r.free_cam_drag_start[0], input.mouse_y - r.free_cam_drag_start[1]) > 4.0) {
                    r.free_cam_moved = true;
                }
                if (dx != 0.0 || dy != 0.0) {
                    const double mult = (mmb_down && fine_input) ? 2.5 : (control ? 0.25 : 1.0);
                    if (r.free_cam_drag == RenderState::FreeCamDrag::pan || mmb_down) {
                        FreeCamPan(r.free_cam_pose, dx, dy, 1.5 * r.settings.free_cam_speed * mult);
                    } else if (r.free_cam_drag == RenderState::FreeCamDrag::orbit) {
                        FreeCamOrbit(r.free_cam_pose, r.free_cam_orbit_pivot, dx, dy, r.settings.free_cam_sensitivity);
                    } else {
                        FreeCamLook(r.free_cam_pose, dx, dy, r.settings.free_cam_sensitivity);
                    }
                    PublishFreeCam(c);
                }
            } else {
                if (rmb_released && !r.free_cam_moved) rmb_short_click = true;
                r.free_cam_drag = RenderState::FreeCamDrag::none;
                r.free_cam_moved = false;
            }
        }
        if (input.sequence != r.free_cam_wheel_sequence) {
            r.free_cam_wheel_sequence = input.sequence;
            const bool brush_owns_wheel = r.brush_mode && !rmb_down && !mmb_down;
            if (!over_ui && input.mouse_wheel && !brush_owns_wheel) {
                const double notches = input.mouse_wheel / 120.0;
                const double mult = fine_input ? 2.5 : (control ? 0.25 : 1.0);
                FreeCamDolly(r.free_cam_pose, notches, 180.0 * r.settings.free_cam_speed * mult);
                PublishFreeCam(c);
            }
        }
    } else {
        r.free_cam_drag = RenderState::FreeCamDrag::none;
        r.free_cam_moved = false;
        r.free_cam_wheel_sequence = input.sequence;
    }
    const bool full_kb = !typing && (ui_kb || (captured && driving_camera));
    const bool chord_kb = !typing && (ui_kb || captured);
    if (full_kb) {
        if (!control && driving_camera && edge('F')) FocusFreeCam(c, frame.get(), *view);
        if (driving_camera) {
            for (std::size_t slot = 0; slot < r.cam_bookmarks.size(); ++slot) {
                if (edge(static_cast<unsigned>('1' + slot))) {
                    if (control) {
                        r.cam_bookmarks[slot] = r.free_cam_pose;
                    } else if (r.cam_bookmarks[slot]) {
                        r.free_cam_pose = *r.cam_bookmarks[slot];
                        PublishFreeCam(c);
                    }
                }
            }
            if (!control && edge('0')) ReturnFreeCamToPlayer(c, *view);
        }
    }
    c.snap_input = r.settings.snap && control && !fine_input && captured;
    c.snap_grid_requested = c.snap_input && ((frame && frame->preview) || (r.drag.Active() && r.drag.mode == editor::Mode::Move));
    if (control && !typing && view->ready && (input.capture_flags&(ANOMALY_INPUT_CAPTURE_V1_MOUSE|ANOMALY_INPUT_CAPTURE_V1_KEYBOARD)) && (edge('Z') || edge('Y'))) {
        PauseTerrainMode(c);
        if (r.drag.Active()) { c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.last_pose,true))); r.drag.Clear(); }
        r.selecting = false; Request(c,{edge('Z') ? Action::undo : Action::redo,view->world,r.settings}); return false;
    }
    if (r.terrain_mode && (!r.dragging_asset.empty() || r.pending_drop || r.world_edit_mode || view->has_preview))
        ExitTerrainMode(c);
    if (r.terrain_mode) {
        const bool right_exit = r.free_cam_active ? rmb_short_click : (!over_ui && right);
        if (!captured || !r.settings.editor_enabled || !view->ready || (!typing && edge(VK_ESCAPE)) || right_exit) {
            ExitTerrainMode(c); return false;
        }
        if (typing || over_ui || view->restoring || view->history_busy || !c.editor_interactive ||
            !frame || !Same(frame->world,view->world) ||
            r.free_cam_drag!=RenderState::FreeCamDrag::none || (input.mouse_buttons&6)) {
            PauseTerrainMode(c); return false;
        }
        r.terrain_hover = true;
        if (pressed) r.terrain_drawing = true;
        const bool released = r.terrain_drawing && r.left_released;
        if (!(input.mouse_buttons&1)) r.terrain_drawing = false;
        QueueTerrainInput(c,{view->world,{input.mouse_x,input.mouse_y},r.settings.terrain_op,
            r.settings.terrain_radius*100.,r.settings.terrain_strength*.01,pressed,r.terrain_drawing,released});
        return false;
    }
    const auto apply_drag_transform = [](Settings settings, double yaw_delta, double scale_ratio) {
        if (yaw_delta != 0) settings.rotation[1] = std::remainder(settings.rotation[1] + yaw_delta, 360.0);
        if (std::abs(scale_ratio - 1.0) > 1e-6) ScaleUniformly(settings.scale, scale_ratio);
        return settings;
    };
    if (r.pending_drop) {
        auto drop = std::move(*r.pending_drop); r.pending_drop.reset();
        if (frame && Same(frame->world,view->world) && Same(drop.world,view->world) && captured && !over_ui) {
            if (RecordRecentAsset(r.settings, drop.asset)) {
                ++r.filtered_revision;
                if (Valid(r.settings)) c.persistence.SettingsChanged(r.settings);
            }
            Command command{Action::drop_asset,drop.world,apply_drag_transform(r.settings,drop.yaw_delta,drop.scale_ratio)};
            if (drop.asset == r.variant_asset) command.custom_data = r.catalog_custom_data;
            command.settings.asset = std::move(drop.asset);
            command.settings.snap = drop.snap;
            command.cursor = drop.cursor;
            Request(c,std::move(command));
        } else if (drop.had_live_preview && frame && Same(frame->world,view->world)) {
            Request(c,{Action::cancel,drop.world,r.settings});
        }
    }
    if (!r.dragging_asset.empty()) {
        if (right || (!typing && edge(VK_ESCAPE))) {
            c.drop_preview_intent.store({});
            if (r.dragging_live && frame && Same(frame->world,view->world)) Request(c,{Action::cancel,frame->world,r.settings});
            r.dragging_asset.clear(); r.dragging_live = false; r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1;
            return false;
        }
        if (r.left_released) {
            c.drop_preview_intent.store({});
            if (frame && Same(frame->world,view->world) && captured) {
                r.pending_drop = RenderState::PendingDrop{
                    std::move(r.dragging_asset), {input.mouse_x,input.mouse_y}, frame->world, c.snap_input.load(), r.dragging_live,
                    r.dragging_yaw_delta, r.dragging_scale_ratio
                };
            }
            r.dragging_asset.clear(); r.dragging_live = false; r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1;
        } else if (!(input.mouse_buttons&1)) {
            c.drop_preview_intent.store({});
            if (r.dragging_live && frame && Same(frame->world,view->world)) Request(c,{Action::cancel,frame->world,r.settings});
            r.dragging_asset.clear(); r.dragging_live = false; r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1;
        } else {
            if (!r.dragging_live && std::hypot(input.mouse_x-r.dragging_start[0],input.mouse_y-r.dragging_start[1]) > 8.0) r.dragging_live = true;
            if (r.dragging_live) {
                const bool alt = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_ALT) != 0;
                const double yaw_step = fine_input ? r.settings.angle_step * 0.1 : r.settings.angle_step;
                if (chord_kb) {
                    if (edge('Q')) r.dragging_yaw_delta = std::remainder(r.dragging_yaw_delta - yaw_step, 360.0);
                    if (edge('E')) r.dragging_yaw_delta = std::remainder(r.dragging_yaw_delta + yaw_step, 360.0);
                    if (edge('R')) { r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1; }
                }
                if (input.sequence != r.dragging_wheel_sequence) {
                    r.dragging_wheel_sequence = input.sequence;
                    if (input.mouse_wheel) {
                        const double notches = input.mouse_wheel / 120.0;
                        if (alt) {
                            r.dragging_yaw_delta = std::remainder(r.dragging_yaw_delta + notches * yaw_step, 360.0);
                        } else {
                            const double base = fine_input ? 1.02 : 1.1;
                            r.dragging_scale_ratio = std::clamp(r.dragging_scale_ratio * std::pow(base, notches), 0.01, 1000.0);
                            if (c.snap_input.load()) r.dragging_scale_ratio = std::max(0.1, std::round(r.dragging_scale_ratio * 10.0) / 10.0);
                        }
                    }
                }
                if (frame && Same(frame->world,view->world) && captured && r.settings.editor_enabled) {
                    c.drop_preview_intent.store(std::make_shared<const DropPreviewIntent>(
                        DropPreviewIntent{frame->world, r.dragging_asset, {input.mouse_x,input.mouse_y},
                            apply_drag_transform(r.settings, r.dragging_yaw_delta, r.dragging_scale_ratio), c.snap_input.load(),
                            r.dragging_asset == r.variant_asset ? r.catalog_custom_data : std::vector<float>{}}));
                }
            } else {
                r.dragging_wheel_sequence = input.sequence;
            }
        }
        return false;
    }
    if (r.brush_mode) {
        const bool brush_rmb_exit = r.free_cam_active ? rmb_short_click : (!over_ui && right);
        if (!captured || !r.settings.editor_enabled || view->blueprint_preview || (!typing && edge(VK_ESCAPE)) ||
            (!typing && !control && edge('B')) || brush_rmb_exit) {
            ExitBrushMode(c);
            return false;
        }
        bool brush_changed{};
        const bool alt = alt_input;
        const double yaw_step = fine_input ? r.settings.angle_step * 0.1 : r.settings.angle_step;
        if (!over_ui && chord_kb) {
            if (edge('Q')) r.brush_yaw_delta = std::remainder(r.brush_yaw_delta - yaw_step, 360.0);
            if (edge('E')) r.brush_yaw_delta = std::remainder(r.brush_yaw_delta + yaw_step, 360.0);
            if (edge('R')) {
                r.brush_yaw_delta = 0.0;
                r.brush_scale_ratio = 1.0;
                RollBrushTransform(r);
            }
        }
        if (input.sequence != r.brush_wheel_sequence) {
            r.brush_wheel_sequence = input.sequence;
            const bool cam_using_wheel = r.free_cam_active && ((input.mouse_buttons & 6) != 0);
            if (!over_ui && input.mouse_wheel && !cam_using_wheel) {
                const double notches = input.mouse_wheel / 120.0;
                if (alt) {
                    r.brush_yaw_delta = std::remainder(r.brush_yaw_delta + notches * yaw_step, 360.0);
                } else {
                    const double base = fine_input ? 1.02 : 1.1;
                    r.brush_scale_ratio = std::clamp(r.brush_scale_ratio * std::pow(base, notches), 0.01, 1000.0);
                    if (c.snap_input.load()) r.brush_scale_ratio = std::max(0.1, std::round(r.brush_scale_ratio * 10.0) / 10.0);
                }
            }
        }
        if (r.free_cam_drag != RenderState::FreeCamDrag::none) return brush_changed;
        if (!over_ui && !typing && frame && Same(frame->world, view->world) && AssetPath(r.settings.asset)) {
            const auto brush_settings = apply_drag_transform(r.settings, r.brush_yaw_delta, r.brush_scale_ratio);
            const auto brush_cdata = (r.settings.asset == r.variant_asset) ? r.catalog_custom_data : std::vector<float>{};
            c.drop_preview_intent.store(std::make_shared<const DropPreviewIntent>(
                DropPreviewIntent{frame->world, r.settings.asset, {input.mouse_x, input.mouse_y}, brush_settings, c.snap_input.load(), brush_cdata}));
            if (pressed && view->ready && view->items.size() < r.settings.object_limit && Valid(r.settings)) {
                if (RecordRecentAsset(r.settings, r.settings.asset)) {
                    ++r.filtered_revision;
                    brush_changed = true;
                }
                Command command{Action::drop_asset, frame->world, brush_settings};
                command.custom_data = brush_cdata;
                command.settings.snap = c.snap_input.load();
                command.cursor = {input.mouse_x, input.mouse_y};
                command.keep_preview = true;
                Request(c, std::move(command));
                RollBrushTransform(r);
            }
        } else {
            c.drop_preview_intent.store({});
        }
        return brush_changed;
    }
    if (!frame || !Same(frame->world,view->world) || !captured || !r.settings.editor_enabled) {
        if (r.drag.Active()) c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.last_pose,true)));
        r.drag.Clear(); r.selecting = false; r.hover_axis = -1; return false;
    }
    const auto send = [&](Action action) { Request(c,{action,frame->world,r.settings,frame->id,frame->pose}); };
    if (r.selecting) {
        r.selection_end = {input.mouse_x,input.mouse_y};
        if (right || (!typing && edge(VK_ESCAPE))) { r.selecting = false; return false; }
        if (!(input.mouse_buttons&1)) {
            r.selecting = false;
            if (!over_ui && !typing && r.left_released) {
                const bool rectangle = std::hypot(r.selection_end[0]-r.selection_start[0],r.selection_end[1]-r.selection_start[1]) > 4;
                const auto now = GetTickCount64();
                const bool double_click = !rectangle && !r.selection_additive &&
                    r.last_pick_time != 0 && (now - r.last_pick_time) <= 350 &&
                    std::hypot(r.selection_end[0]-r.last_pick_pos[0], r.selection_end[1]-r.last_pick_pos[1]) <= 6.0;
                if (!rectangle && !r.selection_additive) {
                    r.last_pick_time = double_click ? 0 : now;
                    r.last_pick_pos = r.selection_end;
                } else {
                    r.last_pick_time = 0;
                }
                Command command{rectangle ? Action::select_rect : Action::select_screen,frame->world,r.settings};
                command.cursor = r.selection_start; command.cursor_end = r.selection_end;
                command.expand_group = !double_click;
                command.selection_mode = r.selection_additive ? (rectangle ? SelectionMode::add : SelectionMode::toggle) : SelectionMode::replace;
                Request(c,std::move(command));
            }
        }
        return false;
    }
    if (r.drag.Active() && (!Same(r.drag.start->world,frame->world) || r.drag.start->id != frame->id || r.drag.start->preview != frame->preview || r.drag.start->native_world != frame->native_world))
        r.drag.Clear();
    if (r.drag.Active()) {
        if (right || (!typing && edge(VK_ESCAPE))) {
            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.start->pose,true,true)));
            r.drag.Clear(); return false;
        }
        if (!(input.mouse_buttons&1)) {
            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.last_pose,true))); r.drag.Clear(); return false;
        }
        const bool fine = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0;
        const bool snap = !fine && control && r.settings.snap;
        const auto intent = r.drag.Move({input.mouse_x,input.mouse_y},fine,snap,r.settings);
        // The newest gesture wins; a fast Render loop cannot build a lagging
        // queue of old transforms behind the Game dispatcher.
        c.drag_intent.store(std::make_shared<const editor::TransformIntent>(intent));
        return false;
    }
    bool changed{};
    if (chord_kb) {
        if (control) {
            if (edge('C') && !frame->preview) send(Action::copy);
            if (edge('V')) send(Action::paste);
            if (!frame->preview) {
                if (edge('A')) send(Action::select_all);
                if (edge('D')) send(Action::duplicate);
                if (edge('G')) send(input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT ? Action::ungroup : Action::group);
            }
        }
        if (!control && frame->preview && (edge(VK_OEM_4) || edge(VK_OEM_6))) {
            const double delta = (edge(VK_OEM_4) ? -1.0 : 1.0) * (fine_input ? r.settings.angle_step * 0.1 : r.settings.angle_step);
            const auto rotated = editor::RotatedAround(frame->pose, frame->anchor, {0.0, 0.0, 1.0}, delta * std::numbers::pi / 180.0);
            changed |= r.settings.follow_player;
            r.settings.follow_player = false;
            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(
                editor::TransformIntent{frame->world, frame->id, true, rotated}));
        }
        if (!control && alt_input && edge('H') && !frame->preview) {
            if (view->hidden_ids && !view->hidden_ids->empty()) send(Action::unhide_all);
        }
        if (edge(VK_RETURN) && frame->preview) send(Action::place);
        if ((edge(VK_DELETE) || edge(VK_BACK)) && !frame->preview) {
            if (!view->selected_ids.empty()) send(Action::remove);
            else if (!view->selected_native_ids.empty()) Request(c, {Action::toggle_native_hide, frame->world, r.settings});
        }
    }
    if (full_kb) {
        if (!control && edge('W')) { r.settings.move_handles = !r.settings.move_handles; changed = true; }
        if (!control && edge('E')) { r.settings.rotate_handles = !r.settings.rotate_handles; changed = true; }
        if (!control && edge('R')) { r.settings.scale_handles = !r.settings.scale_handles; changed = true; }
        if (!control && edge('X')) { r.settings.local_move = !r.settings.local_move; changed = true; }
        if (!control && edge('B') && !frame->preview && view->ready && AssetPath(r.settings.asset)) EnterBrushMode(c);
        if (!control && edge('L') && !view->selected_ids.empty() && !frame->preview) send(Action::toggle_lock);
        if (!control && !alt_input && edge('H') && !frame->preview) {
            if (!view->selected_ids.empty()) send(Action::toggle_hide);
            else if (!view->selected_native_ids.empty()) Request(c, {Action::toggle_native_hide, frame->world, r.settings});
        }
        if (!control && edge('I') && !frame->preview) {
            if (view->selected_ids.size() == 1) {
                const auto target_id = view->selected_ids.front();
                if (view->focused_item && view->focused_item->id == target_id) {
                    changed |= LocateAssetInCatalog(c, view->focused_item->item.asset, view->focused_item->item.custom_data);
                } else {
                    for (const auto& item : view->items) {
                        if (item.id == target_id) {
                            changed |= LocateAssetInCatalog(c, item.item.asset, item.item.custom_data);
                            break;
                        }
                    }
                }
            } else if (view->selected_native_ids.size() == 1 && view->native_edits) {
                const auto target_id = view->selected_native_ids.front();
                for (const auto& edit : *view->native_edits) {
                    if (edit.id == target_id && AssetPath(edit.asset)) {
                        changed |= LocateAssetInCatalog(c, edit.asset, edit.custom_data);
                        break;
                    }
                }
            }
        }
        if (edge(VK_ESCAPE)) {
            if (frame->preview) send(Action::cancel);
            else if (!view->selected_ids.empty()) send(Action::deselect);
            else if (!view->selected_native_ids.empty()) Request(c, {Action::deselect_native, frame->world, r.settings});
            else if (r.world_edit_mode) r.world_edit_mode = false;
        }
    }
    r.hover_axis = -1;
    if (over_ui || typing || view->restoring || r.free_cam_drag != RenderState::FreeCamDrag::none) return changed;
    const editor::Point mouse{input.mouse_x,input.mouse_y};
    const auto pick = editor::PickHandle(*frame,mouse); r.hover_axis = pick.axis; r.hover_mode = pick.mode;
    if (pressed) {
        if (r.drag.Begin(frame,mouse)) {
            r.drag.gesture = ++r.next_gesture;
            r.drag.clone = !frame->preview && (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_ALT) != 0;
            if (frame->preview) {
                changed |= r.settings.follow_player; r.settings.follow_player = false;
                send(Action::freeze_preview);
            }
        } else if (!frame->preview && r.world_edit_mode) {
            const auto now = GetTickCount64();
            const bool double_click = !control && r.last_pick_time != 0 && (now-r.last_pick_time) <= 350 &&
                std::hypot(mouse[0]-r.last_pick_pos[0],mouse[1]-r.last_pick_pos[1]) <= 6.0;
            r.last_pick_time = control || double_click ? 0 : now;
            r.last_pick_pos = mouse;
            Command command{Action::pick_native,frame->world,r.settings};
            command.cursor = mouse;
            command.expand_group = !double_click;
            command.selection_mode = control ? SelectionMode::toggle : SelectionMode::replace;
            Request(c,std::move(command));
        } else if (!frame->preview) {
            r.selecting = true; r.selection_start = r.selection_end = mouse;
            r.selection_additive = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0;
        }
    }
    return changed;
}
void DrawSceneEditor(Context& c, const AnomalyUiServiceV1& ui) {
    if (ui.struct_size < offsetof(AnomalyUiServiceV1,draw_screen_primitives)+sizeof(ui.draw_screen_primitives) || !ui.draw_screen_primitives) return;
    const auto frame = c.editor_frame.load(); const auto view = c.view.load();
    if (!frame || !Same(frame->world,view->world)) return;
    std::vector<AnomalyUiScreenPrimitiveV1> lines;
    const auto segment = [&](editor::Point a, editor::Point b, std::uint32_t color, float width) {
        lines.push_back({sizeof(AnomalyUiScreenPrimitiveV1),ANOMALY_UI_SCREEN_PRIMITIVE_V1_LINE,color,a[0],a[1],b[0],b[1],width});
    };
    const auto rect = [&](editor::Point p, float size, std::uint32_t color) {
        lines.push_back({sizeof(AnomalyUiScreenPrimitiveV1),ANOMALY_UI_SCREEN_PRIMITIVE_V1_FILLED_RECT,color,p[0]-size/2,p[1]-size/2,size,size,1});
    };
    if (c.render.terrain_mode) {
        if (!c.render.terrain_hover) return;
        const auto color = c.render.terrain_drawing ? ANOMALY_RGBA_V1(255,210,68,255) : ANOMALY_RGBA_V1(94,237,255,255);
        for (const auto& [a,b] : frame->terrain_ring) {
            segment(a,b,ANOMALY_RGBA_V1(0,0,0,200),4);
            segment(a,b,color,2);
        }
        const editor::Point cursor{c.render.input.mouse_x,c.render.input.mouse_y};
        rect(cursor,7,ANOMALY_RGBA_V1(0,0,0,225));
        rect(cursor,4,frame->terrain_spacing==0 ? ANOMALY_RGBA_V1(255,108,90,255) : color);
        ui.draw_screen_primitives(ui.user,lines.data(),lines.size());
        return;
    }
    const auto box = [&](const editor::Box& b, std::uint32_t color) {
        for (const auto& edge : editor::Edges) if (b.visible[edge[0]] && b.visible[edge[1]]) segment(b.points[edge[0]],b.points[edge[1]],color,1.6f);
    };
    const bool fine = (c.render.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0;
    const bool control = (c.render.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0;
    if (!fine && control && c.render.settings.snap && (frame->preview || (c.render.drag.Active() && c.render.drag.mode == editor::Mode::Move)))
        for (const auto& edge : frame->snap_grid) segment(edge.first,edge.second,ANOMALY_RGBA_V1(95,190,235,115),1);
    box(frame->selected_box, frame->native_world ? ANOMALY_RGBA_V1(95,245,165,255) : ANOMALY_RGBA_V1(70,220,255,255));
    if (c.render.selecting && std::hypot(c.render.selection_end[0]-c.render.selection_start[0],c.render.selection_end[1]-c.render.selection_start[1]) > 4) {
        const auto a = c.render.selection_start,b = c.render.selection_end;
        constexpr auto color = ANOMALY_RGBA_V1(70,180,255,255);
        segment(a,{b[0],a[1]},color,1.5f); segment({b[0],a[1]},b,color,1.5f);
        segment(b,{a[0],b[1]},color,1.5f); segment({a[0],b[1]},a,color,1.5f);
    }
    if (frame->preview) box(frame->preview_box,ANOMALY_RGBA_V1(255,210,60,255));
    constexpr std::array<std::uint32_t,3> colors{ANOMALY_RGBA_V1(255,85,95,255),ANOMALY_RGBA_V1(85,230,125,255),ANOMALY_RGBA_V1(75,160,255,255)};
    for (std::size_t kind = 0; kind < frame->gizmos.size(); ++kind) {
        const auto mode = static_cast<editor::Mode>(kind);
        const auto& g = frame->gizmos[kind];
        if (!g.visible) continue;
        const int active = c.render.drag.Active() ? c.render.drag.axis : c.render.hover_axis;
        const auto active_mode = c.render.drag.Active() ? c.render.drag.mode : c.render.hover_mode;
        for (std::size_t axis = 0; axis < 3; ++axis) {
            const auto highlighted = active_mode == mode && active == static_cast<int>(axis);
            const auto color = highlighted ? ANOMALY_RGBA_V1(255,245,160,255) : colors[axis];
            if (mode == editor::Mode::Rotate) {
                const auto& ring = g.rings[axis];
                for (std::size_t i = 1; i < ring.points.size(); ++i) if (ring.visible[i-1] && ring.visible[i])
                    segment(ring.points[i-1],ring.points[i],ring.front[i-1] || ring.front[i] ? color : (color&0x00ffffffu)|0x50000000u,highlighted ? 3.5f : 2.0f);
            } else if (g.arrows[axis].visible && !(mode == editor::Mode::Scale && frame->uniform_scale_only)) {
                const auto& a = g.arrows[axis]; const auto dx = a.tip[0]-a.base[0], dy = a.tip[1]-a.base[1];
                const auto length = std::hypot(dx,dy);
                if (length < 12) continue;
                const editor::Point stem = mode == editor::Mode::Scale ? editor::Point{a.base[0]+dx*0.88f,a.base[1]+dy*0.88f} : a.base;
                segment(stem,a.tip,color,highlighted ? 4 : 2.5f);
                if (mode == editor::Mode::Scale) rect(a.tip,9,color);
                else {
                    const auto x = dx/length, y = dy/length;
                    segment(a.tip,{a.tip[0]-x*11+y*5,a.tip[1]-y*11-x*5},color,2.5f);
                    segment(a.tip,{a.tip[0]-x*11-y*5,a.tip[1]-y*11+x*5},color,2.5f);
                }
            }
        }
        if (mode == editor::Mode::Scale) {
            const auto color = active_mode == mode && active == 3 ? ANOMALY_RGBA_V1(255,245,160,255) : ANOMALY_RGBA_V1(245,245,245,255);
            rect(g.origin,10,color);
            const auto& bounds = frame->preview ? frame->preview_box : frame->selected_box;
            for (std::size_t i = 0; i < bounds.points.size(); ++i)
                if (bounds.visible[i]) rect(bounds.points[i],8,color);
        }
    }
    if (!lines.empty()) ui.draw_screen_primitives(ui.user,lines.data(),lines.size());
    const auto& move = frame->gizmos[static_cast<std::size_t>(editor::Mode::Move)];
    if (move.visible && ui.struct_size >= offsetof(AnomalyUiServiceV1,draw_screen_text)+sizeof(ui.draw_screen_text) && ui.draw_screen_text) {
        const std::array labels{c.localizer.Text("editor.axis_x","X"),c.localizer.Text("editor.axis_y","Y"),c.localizer.Text("editor.axis_z","Z")};
        for (std::size_t i = 0; i < 3; ++i) if (move.arrows[i].visible)
            ui.draw_screen_text(ui.user,move.arrows[i].tip[0]+7,move.arrows[i].tip[1]-8,StringView(labels[i]),colors[i],15);
    }
    if (c.render.dragging_live && !c.render.dragging_asset.empty() && ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
        auto label = c.names->Name(c.render.dragging_asset).label;
        if (std::abs(c.render.dragging_yaw_delta) >= 0.05) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), " · %+.1f°", c.render.dragging_yaw_delta);
            label += buf;
        }
        if (std::abs(c.render.dragging_scale_ratio - 1.0) >= 0.005) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), " · %.2gx", c.render.dragging_scale_ratio);
            label += buf;
        }
        float tw{}, th{};
        ui.overlay_measure_text(ui.user, StringView(label), 0, &tw, &th);
        float px = c.render.input.mouse_x + 16.0f, py = c.render.input.mouse_y + 14.0f;
        if (ui.overlay_viewport_size) {
            float vw{}, vh{};
            ui.overlay_viewport_size(ui.user, &vw, &vh);
            if (vw > 0 && px + tw + 16.0f > vw) px = std::max(8.0f, vw - tw - 16.0f);
            if (vh > 0 && py + th + 10.0f > vh) py = std::max(8.0f, c.render.input.mouse_y - th - 14.0f);
        }
        ui.overlay_rect_filled(ui.user, px - 8.0f, py - 5.0f, tw + 16.0f, th + 10.0f, ANOMALY_RGBA_V1(18, 22, 28, 220), 6.0f);
        ui.overlay_text(ui.user, px, py, StringView(label), ANOMALY_RGBA_V1(245, 248, 255, 255), 0);
    } else if (c.render.brush_mode && AssetPath(c.render.settings.asset) &&
        !(ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_WANT_CAPTURE_MOUSE)) &&
        ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
        auto label = c.localizer.Text("editor.hud_brush","Brush") + " · " + c.names->Name(c.render.settings.asset).label;
        if (std::abs(c.render.brush_yaw_delta) >= 0.05) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), " · %+.1f°", c.render.brush_yaw_delta);
            label += buf;
        }
        if (std::abs(c.render.brush_scale_ratio - 1.0) >= 0.005) {
            char buf[32]{};
            std::snprintf(buf, sizeof(buf), " · %.2gx", c.render.brush_scale_ratio);
            label += buf;
        }
        if (c.render.settings.align_surface) label += " · " + c.localizer.Text("editor.hud_snap_slope","Slope");
        if (c.snap_input.load()) label += " · " + c.localizer.Text("editor.hud_snap_grid","Grid");
        float tw{}, th{};
        ui.overlay_measure_text(ui.user, StringView(label), 0, &tw, &th);
        float px = c.render.input.mouse_x + 16.0f, py = c.render.input.mouse_y + 14.0f;
        if (ui.overlay_viewport_size) {
            float vw{}, vh{};
            ui.overlay_viewport_size(ui.user, &vw, &vh);
            if (vw > 0 && px + tw + 16.0f > vw) px = std::max(8.0f, vw - tw - 16.0f);
            if (vh > 0 && py + th + 10.0f > vh) py = std::max(8.0f, c.render.input.mouse_y - th - 14.0f);
        }
        ui.overlay_rect_filled(ui.user, px - 8.0f, py - 5.0f, tw + 16.0f, th + 10.0f, ANOMALY_RGBA_V1(18, 22, 28, 220), 6.0f);
        ui.overlay_text(ui.user, px, py, StringView(label), ANOMALY_RGBA_V1(245, 248, 255, 255), 0);
    } else if (c.render.drag.Active() && ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
        const auto& drag = c.render.drag;
        const std::array axis_names{
            c.localizer.Text("editor.axis_x","X"),
            c.localizer.Text("editor.axis_y","Y"),
            c.localizer.Text("editor.axis_z","Z")
        };
        std::string label;
        char value[48]{};
        if (drag.mode == editor::Mode::Move) {
            if (drag.start && drag.start->local_move) label = c.localizer.Text("editor.hud_local","Local") + " ";
            if (drag.axis >= 0 && drag.axis < 3) label += axis_names[static_cast<std::size_t>(drag.axis)];
            std::snprintf(value, sizeof(value), " %+.1f cm", drag.last_delta);
            label += value;
        } else if (drag.mode == editor::Mode::Rotate) {
            if (drag.axis >= 0 && drag.axis < 3) label = axis_names[static_cast<std::size_t>(drag.axis)];
            std::snprintf(value, sizeof(value), " %+.1f°", drag.last_delta);
            label += value;
        } else {
            if (drag.axis == 3) label = c.localizer.Text("editor.hud_uniform","Uniform");
            else if (drag.axis >= 0 && drag.axis < 3) label = axis_names[static_cast<std::size_t>(drag.axis)];
            std::snprintf(value, sizeof(value), " %.2fx", drag.last_delta);
            label += value;
        }
        if (drag.clone) label += " · " + c.localizer.Text("editor.hud_copy","Copy");
        if (drag.last_fine) label += " · " + c.localizer.Text("editor.hud_fine","Fine");
        switch (drag.last_snap) {
        case editor::SnapKind::grid: label += " · " + c.localizer.Text("editor.hud_snap_grid","Grid"); break;
        case editor::SnapKind::ground: label += " · " + c.localizer.Text("editor.hud_snap_ground","Ground"); break;
        case editor::SnapKind::slope: label += " · " + c.localizer.Text("editor.hud_snap_slope","Slope"); break;
        case editor::SnapKind::edge: label += " · " + c.localizer.Text("editor.hud_snap_edge","Edge"); break;
        case editor::SnapKind::angle: label += " · " + c.localizer.Text("editor.hud_snap_angle","Angle snap"); break;
        case editor::SnapKind::scale: label += " · " + c.localizer.Text("editor.hud_snap_scale","Scale snap"); break;
        default: break;
        }
        float tw{}, th{};
        ui.overlay_measure_text(ui.user, StringView(label), 0, &tw, &th);
        float px = c.render.input.mouse_x + 16.0f, py = c.render.input.mouse_y + 14.0f;
        if (ui.overlay_viewport_size) {
            float vw{}, vh{};
            ui.overlay_viewport_size(ui.user, &vw, &vh);
            if (vw > 0 && px + tw + 16.0f > vw) px = std::max(8.0f, vw - tw - 16.0f);
            if (vh > 0 && py + th + 10.0f > vh) py = std::max(8.0f, c.render.input.mouse_y - th - 14.0f);
        }
        ui.overlay_rect_filled(ui.user, px - 8.0f, py - 5.0f, tw + 16.0f, th + 10.0f, ANOMALY_RGBA_V1(18, 22, 28, 220), 6.0f);
        ui.overlay_text(ui.user, px, py, StringView(label), ANOMALY_RGBA_V1(245, 248, 255, 255), 0);
    }
}
inline void DrawWrappedText(const AnomalyUiServiceV1& ui, std::string_view text) {
    if (ui.struct_size >= offsetof(AnomalyUiServiceV1, text_wrapped) + sizeof(ui.text_wrapped) && ui.text_wrapped) {
        ui.text_wrapped(ui.user, StringView(text));
        return;
    }
    const auto metrics = Layout(ui);
    const float max_width = std::max(80.0f, metrics.available_width - 8.0f);
    const bool can_measure = ui.struct_size >= offsetof(AnomalyUiServiceV1, overlay_measure_text) + sizeof(ui.overlay_measure_text) && ui.overlay_measure_text;
    const auto measure = [&](std::string_view s) {
        if (s.empty()) return 0.0f;
        if (can_measure) {
            float w{}, h{};
            ui.overlay_measure_text(ui.user, StringView(s), 0.0f, &w, &h);
            return w;
        }
        float est{};
        for (std::size_t i = 0; i < s.size();) {
            const auto c = static_cast<unsigned char>(s[i]);
            const std::size_t step = (c < 0x80u) ? 1u : ((c & 0xE0u) == 0xC0u ? 2u : ((c & 0xF0u) == 0xE0u ? 3u : 4u));
            est += (step > 1u ? 1.0f : 0.55f) * metrics.font_size;
            i += std::min(step, s.size() - i);
        }
        return est;
    };
    const auto utf8_step = [](std::string_view s, std::size_t pos) {
        const auto c = static_cast<unsigned char>(s[pos]);
        const std::size_t step = (c < 0x80u) ? 1u : ((c & 0xE0u) == 0xC0u ? 2u : ((c & 0xF0u) == 0xE0u ? 3u : 4u));
        return std::min(step, s.size() - pos);
    };
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto nl = text.find('\n', pos);
        const std::size_t para_end = (nl == std::string_view::npos) ? text.size() : nl;
        std::size_t line_start = pos;
        if (line_start == para_end) {
            ui.text(ui.user, StringView(""));
        }
        while (line_start < para_end) {
            const auto remaining = text.substr(line_start, para_end - line_start);
            if (measure(remaining) <= max_width) {
                ui.text(ui.user, StringView(remaining));
                break;
            }
            std::size_t cur = line_start;
            std::size_t last_fit = line_start;
            std::size_t last_break = line_start;
            while (cur < para_end) {
                const auto step = utf8_step(text, cur);
                const std::size_t next = cur + step;
                if (measure(text.substr(line_start, next - line_start)) > max_width) break;
                last_fit = next;
                const auto ch = static_cast<unsigned char>(text[cur]);
                if (ch == ' ' || ch == '/' || step > 1u) last_break = next;
                cur = next;
            }
            if (last_fit == line_start) last_fit = line_start + utf8_step(text, line_start);
            const std::size_t split = (last_break > line_start && (last_break - line_start) * 2 >= (last_fit - line_start)) ? last_break : last_fit;
            auto piece = text.substr(line_start, split - line_start);
            while (!piece.empty() && piece.back() == ' ') piece.remove_suffix(1);
            ui.text(ui.user, StringView(piece));
            line_start = split;
            while (line_start < para_end && text[line_start] == ' ') ++line_start;
        }
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;
    }
}
void DrawEditorHelp(Context& c,const AnomalyUiServiceV1& ui,const std::string& help);
bool DrawEditorToolbar(Context& c, const AnomalyUiServiceV1& ui) {
    if (!c.toolbar_handle.id) return false;
    const auto v = c.view.load();
    AnomalyWindowStateV1 state{sizeof(state)};
    if (c.window->state(c.window->user,c.toolbar_handle,&state).code != 0 || !state.open) {
        ExitTerrainMode(c); return false;
    }
    int visible{};
    if (c.window->begin(c.window->user,c.toolbar_handle,0,&visible).code != 0) return false;
    struct End { Context& c; ~End() { c.window->end(c.window->user,c.toolbar_handle); } } end{c};
    if (!visible) return false;
    auto& s = c.render.settings; bool changed{};
    const auto toggle = [&](const char* key,const char* fallback,bool& value) {
        const auto label = c.localizer.Text(key,fallback);
        const bool styled = ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected;
        int checked = value;
        const bool pressed = styled ? ui.button_selected(ui.user,StringView(label),-1,Layout(ui).frame_height,value,1) != 0 : ui.checkbox(ui.user,StringView(label),&checked) != 0;
        if (!pressed) return false;
        value = styled ? !value : checked != 0; changed = true; return true;
    };
    const auto controls_width = std::min(840.0f,Layout(ui).available_width);
    if (!c.render.terrain_mode) if (TablePanel table{ui,"editor-switches",6,0,controls_width}; table.visible) {
        ui.table_next_row(ui.user); ui.table_next_column(ui.user); toggle("editor.move","Move",s.move_handles);
        ui.table_next_column(ui.user); toggle("editor.rotate","Rotate",s.rotate_handles);
        ui.table_next_column(ui.user); toggle("editor.scale","Scale",s.scale_handles);
        ui.table_next_column(ui.user); toggle("editor.local_axes","Local axes",s.local_move);
        ui.table_next_column(ui.user);
        if (toggle("editor.follow_player","Follow",s.follow_player)) Request(c,{Action::follow_preview,v->world,s});
        ui.table_next_column(ui.user); toggle("editor.align_surface","Align slope",s.align_surface);
    }
    const auto flow_metrics = Layout(ui);
    const float flow_budget = std::max(160.0f, flow_metrics.available_width);
    const bool can_measure_btn = ui.struct_size >= offsetof(AnomalyUiServiceV1, overlay_measure_text) + sizeof(ui.overlay_measure_text) && ui.overlay_measure_text;
    const auto estimate_btn_width = [&](std::string_view label) {
        const auto hash = label.find("##");
        const auto visible_text = (hash == std::string_view::npos) ? label : label.substr(0, hash);
        float tw{};
        if (can_measure_btn) {
            float th{};
            ui.overlay_measure_text(ui.user, StringView(visible_text), 0.0f, &tw, &th);
        } else {
            for (std::size_t i = 0; i < visible_text.size();) {
                const auto ch = static_cast<unsigned char>(visible_text[i]);
                const std::size_t step = (ch < 0x80u) ? 1u : ((ch & 0xE0u) == 0xC0u ? 2u : ((ch & 0xF0u) == 0xE0u ? 3u : 4u));
                tw += (step > 1u ? 1.0f : 0.55f) * flow_metrics.font_size;
                i += std::min(step, visible_text.size() - i);
            }
        }
        return tw + 2.0f * flow_metrics.frame_padding_x + 8.0f;
    };
    float row_used = 0.0f;
    const auto place_next = [&](std::string_view label) {
        const float w = estimate_btn_width(label);
        if (row_used > 0.0f) {
            if (row_used + flow_metrics.item_spacing_x + w <= flow_budget) {
                ui.same_line(ui.user, 0, -1);
                row_used += flow_metrics.item_spacing_x + w;
            } else {
                row_used = w;
            }
        } else {
            row_used = w;
        }
    };
    const auto flow_button = [&](const std::string& label, bool enabled) {
        place_next(label);
        return ui.button_enabled(ui.user, StringView(label), 0, 0, enabled) != 0;
    };
    const bool brush_styled = ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected;
    const auto flow_toggle = [&](const std::string& label, bool active, bool enabled) {
        place_next(label);
        return brush_styled
            ? ui.button_selected(ui.user, StringView(label), 0, 0, active, enabled) != 0
            : ui.button_enabled(ui.user, StringView(label), 0, 0, enabled) != 0;
    };
    if (v->has_preview && !c.render.brush_mode) {
        const bool complete = (!v->blueprint_preview || (!v->blueprint_placing && v->blueprint_ready == v->blueprint_total)) &&
            v->items.size()+(v->blueprint_preview ? v->blueprint_total : 1) <= s.object_limit;
        if (flow_button(c.localizer.Text("action.place","Place here"), v->ready && complete))
            Request(c,{Action::place,v->world,s});
        if (flow_button(c.localizer.Text("blueprint.snap_ground","Snap to ground"), v->ready && (!v->blueprint_preview || !v->blueprint_placing)))
            Request(c,{Action::snap_preview,v->world,s});
        if (flow_button(c.localizer.Text("action.cancel","Cancel preview"), true))
            Request(c,{Action::cancel,v->world,s});
    }
    const bool free_cam_enabled = v->ready && (c.render.free_cam_active || v->camera_valid);
    if (flow_toggle(c.localizer.Text("editor.free_cam","Free cam"), c.render.free_cam_active, free_cam_enabled)) {
        if (c.render.free_cam_active) ExitFreeCam(c);
        else EnterFreeCam(c);
    }
    const bool brush_enabled = v->ready && !v->blueprint_preview && AssetPath(s.asset);
    if (flow_toggle(c.localizer.Text("editor.brush_mode","Brush"), c.render.brush_mode, brush_enabled)) {
        if (c.render.brush_mode) ExitBrushMode(c);
        else EnterBrushMode(c);
    }
    if (flow_toggle(c.localizer.Text("terrain.mode","Terrain brush"),c.render.terrain_mode,
        c.render.terrain_mode || (v->ready && !v->restoring && !v->has_preview && !c.render.drag.Active())))
        changed |= ToggleTerrainMode(c);
    if (flow_toggle(c.localizer.Text("editor.world_edit_mode","Edit native"), c.render.world_edit_mode, v->ready && !v->has_preview)) {
        if (c.render.world_edit_mode) {
            c.render.world_edit_mode = false;
            if (!v->selected_native_ids.empty()) Request(c, {Action::deselect_native, v->world, s});
        } else {
            ExitBrushMode(c);
            ExitTerrainMode(c);
            c.render.world_edit_mode = true;
        }
    }
    const bool editable = v->ready && !v->has_preview && !v->restoring;
    const bool has_selection = !v->selected_ids.empty();
    const bool any_locked = has_selection && v->selection_summary && v->selection_summary->any_locked;
    const bool any_hidden = has_selection && v->selection_summary && v->selection_summary->any_hidden;
    const std::size_t hidden_total = v->hidden_ids ? v->hidden_ids->size() : 0;
    const bool is_single_group = v->selection_info.single_group != 0;
    if (flow_button(c.localizer.Text("history.undo","Undo"), v->ready && v->can_undo && !v->history_busy)) Request(c,{Action::undo,v->world,s});
    if (flow_button(c.localizer.Text("history.redo","Redo"), v->ready && v->can_redo && !v->history_busy)) Request(c,{Action::redo,v->world,s});
    const auto help = c.localizer.Text("editor.help","Help");
    if (c.render.terrain_mode) {
        if (flow_button(help,true)) ui.open_popup(ui.user,StringView(help));
        ui.separator(ui.user); row_used = 0;
        const auto mode = [&](TerrainOp op,const std::string& label) {
            if (flow_toggle(label,s.terrain_op==op,true)) { s.terrain_op = op; changed = true; }
        };
        mode(TerrainOp::raise,c.localizer.Text("terrain.raise","Raise"));
        mode(TerrainOp::lower,c.localizer.Text("terrain.lower","Lower"));
        mode(TerrainOp::smooth,c.localizer.Text("terrain.smooth","Smooth"));
        mode(TerrainOp::flatten,c.localizer.Text("terrain.flatten","Flatten"));
        const auto slider = [&](const std::string& label,float& value,float maximum) {
            if (ui.slider_float(ui.user,StringView(label),&value,1,maximum)) {
                value = std::clamp(value,1.f,maximum);
                changed = true;
            }
        };
        slider(c.localizer.Text("terrain.radius","Radius (m)"),s.terrain_radius,200);
        slider(c.localizer.Text("terrain.strength","Strength (%)"),s.terrain_strength,100);
        DrawWrappedText(ui,c.localizer.Text("terrain.help","Left drag to sculpt · Flatten uses the starting height · Ctrl+Z / Y to undo / redo · Esc to exit"));
        const auto frame = c.editor_frame.load();
        if (!v->edit_feedback.empty()) DrawWrappedText(ui,v->edit_feedback);
        else if (frame && frame->terrain_spacing>s.terrain_radius*100) {
            char spacing[32]{};
            std::snprintf(spacing,sizeof(spacing),"%.4g",frame->terrain_spacing/100.);
            const std::array args{std::string_view(spacing)};
            DrawWrappedText(ui,c.localizer.Format("terrain.spacing","Sample spacing is {0} m. Increase the radius to cover more vertices.",args));
        }
        DrawEditorHelp(c,ui,help);
        return changed;
    }
    if (is_single_group) {
        if (flow_button(c.localizer.Text("selection.ungroup","Ungroup"), editable))
            Request(c,{Action::ungroup,v->world,s});
    } else {
        if (flow_button(c.localizer.Text("selection.group","Group"), editable && v->selected_ids.size() > 1))
            Request(c,{Action::group,v->world,s});
    }
    if (flow_button(any_locked ? c.localizer.Text("selection.unlock","Unlock") : c.localizer.Text("selection.lock","Lock"), editable && has_selection))
        Request(c,{Action::toggle_lock,v->world,s});
    if (flow_button(any_hidden ? c.localizer.Text("selection.unhide","Show") : c.localizer.Text("selection.hide","Hide"), editable && has_selection))
        Request(c,{Action::toggle_hide,v->world,s});
    if (hidden_total > 0) {
        const auto h_str = std::to_string(hidden_total);
        const std::array h_args{std::string_view(h_str)};
        if (flow_button(c.localizer.Format("selection.unhide_all_count","Show all ({0})",h_args), editable))
            Request(c,{Action::unhide_all,v->world,s});
    }
    const auto ground_label = v->selected_ids.size() > 1
        ? c.localizer.Text("selection.naturalize_ground","Snap ground")
        : c.localizer.Text("editor.snap_ground","Ground");
    if (flow_button(ground_label, editable && !any_locked && has_selection))
        Request(c,{Action::naturalize_ground,v->world,s});
    if (flow_button(c.localizer.Text("action.snap","Snap to grid"), editable && !any_locked && has_selection && v->selection_ready && Valid(s)))
        Request(c,{Action::snap_selection,v->world,s});
    if (flow_button(c.localizer.Text("editor.delete","Delete"), editable && !any_locked && has_selection))
        Request(c,{Action::remove,v->world,s});
    if (flow_button(help, true)) ui.open_popup(ui.user,StringView(help));
    if (editable && !any_locked && v->selected_ids.size() == 1) {
        const LiveItem* selected = (v->focused_item && v->focused_item->id == v->selected_ids.front()) ? &*v->focused_item : nullptr;
        if (!selected) {
            for (const auto& item : v->items) if (item.id == v->selected_ids.front()) { selected = &item; break; }
        }
        if (selected) {
            if (!selected->item.furniture_class.empty() && flow_button(c.localizer.Text("furniture.interact","Interact"),!selected->item.hidden))
                Request(c,{Action::interact_furniture,v->world,s,selected->id});
            ui.separator(ui.user);
            if (!selected->item.source_lights.empty()) {
                int enabled = std::any_of(selected->item.source_lights.begin(),selected->item.source_lights.end(),[](const auto& source) { return source.enabled; });
                if (ui.checkbox(ui.user,StringView(c.localizer.Text("light.original_enabled","Original lighting")),&enabled)) {
                    Command command{Action::set_source_light_enabled,v->world,s,selected->id};
                    command.source_light_enabled = enabled != 0;
                    Request(c,std::move(command));
                }
            }
            bool has_light = selected->item.light.has_value();
            auto light = selected->item.light.value_or(PointLightSettings{});
            if (!has_light) {
                const auto transform = PlacedTransform(selected->item,selected->item.pose);
                const editor::Quaternion inverse{-transform.rotation[0],-transform.rotation[1],-transform.rotation[2],transform.rotation[3]};
                light.offset = editor::Rotated(inverse,editor::geometry::Sub(selected->center,transform.translation));
                for (std::size_t axis = 0; axis < 3; ++axis)
                    light.offset[axis] = std::clamp(light.offset[axis]/transform.scale[axis],-100000.0,100000.0);
            }
            bool light_changed{};
            std::uint64_t light_gesture{};
            const auto light_check = [&](const std::string& label,bool& value) {
                int checked = value;
                if (!ui.checkbox(ui.user,StringView(label),&checked)) return false;
                value = checked != 0;
                return true;
            };
            if (TablePanel switches{ui,"point-light-switches",3,0,controls_width}; switches.visible) {
                ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                light_changed |= light_check(c.localizer.Text("light.present","Lighting"),has_light);
                if (has_light) {
                    ui.table_next_column(ui.user);
                    light_changed |= light_check(c.localizer.Text("light.enabled","Enabled"),light.enabled);
                    ui.table_next_column(ui.user);
                    light_changed |= light_check(c.localizer.Text("light.shadows","Cast shadows"),light.shadows);
                }
            }
            const auto light_set_width = ui.struct_size >= offsetof(AnomalyUiServiceV1,set_next_item_width)+sizeof(ui.set_next_item_width)
                ? ui.set_next_item_width : nullptr;
            const auto light_number = [&](const std::string& label,const char* id,double& value,double step,double minimum,double maximum) {
                ui.text(ui.user,StringView(label));
                if (light_set_width) light_set_width(ui.user,-1);
                const bool changed = ui.input_double(ui.user,StringView(id),&value,step,step*10) != 0;
                const bool active = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_ACTIVE);
                if (active) {
                    const auto key = std::to_string(selected->id)+id;
                    if (c.render.active_slot != key) { c.render.active_slot = key; ++c.render.next_gesture; }
                    c.render.slot_gesture = c.render.next_gesture;
                    if (changed) light_gesture = c.render.slot_gesture;
                }
                if (!changed) return false;
                if (std::isfinite(value)) value = std::clamp(value,minimum,maximum);
                return true;
            };
            if (has_light) {
                if (TablePanel power{ui,"point-light-power",2,0,controls_width}; power.visible) {
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.intensity","Intensity (lm)"),"##point-light-intensity",light.intensity,100,0,1000000);
                    ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.radius","Radius (cm)"),"##point-light-radius",light.radius,50,1,20000);
                }
                if (TablePanel vectors{ui,"point-light-vectors",3,0,controls_width}; vectors.visible) {
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.red","Linear red (0–1)"),"##point-light-red",light.color[0],0.05,0,1);
                    ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.green","Linear green (0–1)"),"##point-light-green",light.color[1],0.05,0,1);
                    ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.blue","Linear blue (0–1)"),"##point-light-blue",light.color[2],0.05,0,1);
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.offset_x","Local X offset (cm)"),"##point-light-offset-x",light.offset[0],10,-100000,100000);
                    ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.offset_y","Local Y offset (cm)"),"##point-light-offset-y",light.offset[1],10,-100000,100000);
                    ui.table_next_column(ui.user);
                    light_changed |= light_number(c.localizer.Text("light.offset_z","Local Z offset (cm)"),"##point-light-offset-z",light.offset[2],10,-100000,100000);
                }
            }
            if (light_changed && (!has_light || ValidPointLight(light))) {
                Command command{Action::set_light,v->world,s,selected->id};
                if (has_light) command.light = light;
                command.color_gesture = light_gesture;
                command.color_targets = {selected->id};
                Request(c,std::move(command));
            }
        }
    }
    if (c.render.free_cam_active) {
        ui.separator(ui.user);
        const bool ctrl_down = (c.render.input.modifiers & ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0;
        const bool shift_down = (c.render.input.modifiers & ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0;
        const auto cam_btn = [&](const std::string& label, bool enabled, bool first = false) {
            if (!first) ui.same_line(ui.user, 0, -1);
            return ui.button_enabled(ui.user, StringView(label), 0, 0, enabled) != 0;
        };
        const auto cam_toggle = [&](const std::string& label, bool active, bool enabled, bool first = false) {
            if (!first) ui.same_line(ui.user, 0, -1);
            return brush_styled
                ? ui.button_selected(ui.user, StringView(label), 0, 0, active, enabled) != 0
                : ui.button_enabled(ui.user, StringView(label), 0, 0, enabled) != 0;
        };
        for (std::size_t slot = 0; slot < c.render.cam_bookmarks.size(); ++slot) {
            const auto num = std::to_string(slot + 1);
            const std::array b_args{std::string_view(num)};
            const bool saved = c.render.cam_bookmarks[slot].has_value();
            const auto label = c.localizer.Format("editor.cam_slot", "Cam {0}", b_args) + "###cam-slot-" + num;
            if (cam_toggle(label, saved, true, slot == 0)) {
                if (!saved || ctrl_down) {
                    c.render.cam_bookmarks[slot] = c.render.free_cam_pose;
                } else if (shift_down) {
                    c.render.cam_bookmarks[slot].reset();
                } else {
                    c.render.free_cam_pose = *c.render.cam_bookmarks[slot];
                    PublishFreeCam(c);
                }
            }
        }
        if (cam_btn(c.localizer.Text("editor.cam_return_player", "To player"), true)) {
            ReturnFreeCamToPlayer(c, *v);
        }
        if (cam_btn(c.localizer.Text("editor.cam_teleport_player", "Teleport here"), v->ready && v->teleport_available)) {
            Command tp{Action::teleport_to_camera, v->world, s};
            tp.pose = c.render.free_cam_pose;
            Request(c, std::move(tp));
        }
        if (cam_toggle(c.localizer.Text("editor.cam_stream", "Load around cam"), s.free_cam_stream, v->streaming_available)) {
            s.free_cam_stream = !s.free_cam_stream;
            changed = true;
            PublishFreeCam(c);
        }
    }
    const auto hint = [&](std::string_view text) {
        DrawWrappedText(ui, text);
    };
    const std::size_t native_count = v->native_edits ? v->native_edits->size() : 0;
    std::vector<const NativeEdit*> sel_natives;
    std::size_t native_modified_count{};
    if (v->native_edits) {
        for (const auto& edit : *v->native_edits) {
            if (Contains(v->selected_native_ids, edit.id)) sel_natives.push_back(&edit);
            if (IsNativeModified(edit)) ++native_modified_count;
        }
    }
    const NativeEdit* sel_native = sel_natives.size() == 1 ? sel_natives.front() : nullptr;
    const std::uint32_t native_single_group = v->native_edits ? NativeSelectionSingleGroup(*v->native_edits, v->selected_native_ids) : 0u;
    const bool native_any_group = v->native_edits && NativeSelectionHasAnyGroup(*v->native_edits, v->selected_native_ids);
    const bool native_any_visible = std::any_of(sel_natives.begin(), sel_natives.end(), [](const NativeEdit* e) { return !e->hidden; });
    const bool native_any_modified = std::any_of(sel_natives.begin(), sel_natives.end(), [](const NativeEdit* e) {
        return IsNativeModified(*e);
    });
    const bool native_any_cloneable = std::any_of(sel_natives.begin(), sel_natives.end(), [](const NativeEdit* e) {
        return AssetPath(e->asset);
    });
    if (c.render.world_edit_mode || !sel_natives.empty() || native_count > 0) {
        ui.separator(ui.user);
        if (sel_native) {
            const std::string display = AssetPath(sel_native->asset) ? c.names->Name(sel_native->asset).label : sel_native->actor_name;
            std::string label;
            if (IsIsmNative(sel_native->kind)) {
                const auto idx_str = std::to_string(sel_native->instance_index);
                const std::array args{std::string_view(display), std::string_view(idx_str)};
                label = c.localizer.Format("native.selected_ism", "Native: {0} [ISM #{1}]", args);
            } else {
                const std::array args{std::string_view(display)};
                label = c.localizer.Format("native.selected_mesh", "Native: {0}", args);
            }
            if (sel_native->group) {
                const auto gid = std::to_string(sel_native->group);
                const std::array gargs{std::string_view(gid)};
                label += " " + c.localizer.Format("native.group_tag", "[G{0}]", gargs);
            }
            hint(NativeTypeLabel(c.localizer, sel_native->kind) + " · " + label);
        } else if (native_single_group) {
            const auto gid = std::to_string(native_single_group);
            const auto cnt = std::to_string(sel_natives.size());
            const std::array args{std::string_view(gid), std::string_view(cnt)};
            hint(c.localizer.Format("native.selected_group", "Native group #{0} ({1} objects)", args));
        } else if (!sel_natives.empty()) {
            const auto cnt = std::to_string(sel_natives.size());
            const std::array args{std::string_view(cnt)};
            hint(c.localizer.Format("native.selected_multi", "Native: {0} selected", args));
        } else if (!v->edit_feedback.empty()) {
            hint(v->edit_feedback);
        } else {
            hint(c.localizer.Text("native.prompt", "Native edit mode: click to select; Ctrl+click adds or removes objects"));
        }
        bool native_first = true;
        const auto native_btn = [&](const std::string& label, bool enabled) {
            if (!native_first) ui.same_line(ui.user, 0, -1);
            native_first = false;
            return ui.button_enabled(ui.user, StringView(label), 0, 0, enabled) != 0;
        };
        if (!sel_natives.empty()) {
            if (sel_native && native_btn(c.localizer.Text("native.locate", "Locate mesh") + "###nat-locate", AssetPath(sel_native->asset))) {
                changed |= LocateAssetInCatalog(c, sel_native->asset, sel_native->custom_data);
            }
            if (native_btn(c.localizer.Text("native.clone_to_placed", "Clone as placed") + "###nat-clone", v->ready && native_any_cloneable)) {
                Request(c, {Action::clone_native_to_placed, v->world, s});
            }
            if (sel_natives.size() > 1 && !native_single_group) {
                if (native_btn(c.localizer.Text("selection.group", "Group") + "###nat-group", v->ready)) {
                    Request(c, {Action::group, v->world, s});
                }
            }
            if (native_any_group) {
                if (native_btn(c.localizer.Text("selection.ungroup", "Ungroup") + "###nat-ungroup", v->ready)) {
                    Request(c, {Action::ungroup, v->world, s});
                }
            }
            if (native_btn((native_any_visible ? c.localizer.Text("native.hide", "Hide") : c.localizer.Text("native.show", "Show")) + "###nat-hide", v->ready)) {
                Request(c, {Action::toggle_native_hide, v->world, s});
            }
            if (native_btn(c.localizer.Text("editor.snap_ground", "Ground") + "###nat-ground", v->ready && native_any_visible)) {
                Request(c, {Action::snap_native_ground, v->world, s});
            }
            if (native_btn(c.localizer.Text("native.restore", "Restore") + "###nat-restore", v->ready && native_any_modified)) {
                Request(c, {Action::restore_native, v->world, s});
            }
        }
        if (native_modified_count > 0) {
            const auto cnt = std::to_string(native_modified_count);
            const std::array args{std::string_view(cnt)};
            if (native_btn(c.localizer.Format("native.restore_all_count", "Restore all native ({0})", args) + "###nat-restore-all", v->ready)) {
                Request(c, {Action::restore_all_native, v->world, s});
            }
        }
    }
    hint(c.render.free_cam_active
        ? c.localizer.Text("editor.free_cam_hint","Free cam active (all shortcuts swallowed from game): Right drag look · Middle / Shift+Right drag pan · Alt+Right orbit · Wheel fly · F focus · 1-4 / Ctrl+1-4 views (Shift+click clear) · 0 return to player")
        : c.localizer.Text("editor.gestures","Drag arrows: move · Rings: rotate · Corners: uniform scale · Alt+drag: duplicate & transform"));
    DrawEditorHelp(c,ui,help);
    return changed;
}
void DrawEditorHelp(Context& c,const AnomalyUiServiceV1& ui,const std::string& help) {
    const auto& s = c.render.settings;
    const auto remaining = Layout(ui);
    const auto hint = [&](std::string_view text) { DrawWrappedText(ui,text); };
    float vw = 1280.0f, vh = 720.0f;
    if (ui.overlay_viewport_size) {
        float w{}, h{};
        ui.overlay_viewport_size(ui.user, &w, &h);
        if (w > 0.0f) vw = w;
        if (h > 0.0f) vh = h;
    }
    const float max_w = std::clamp(vw * 0.85f, 480.0f, 920.0f);
    const float max_h = std::clamp(vh * 0.80f, 320.0f, 760.0f);
    const float init_w = std::clamp(remaining.font_size * 38.0f, std::min(540.0f, max_w), max_w);
    const float init_h = std::clamp(remaining.font_size * 22.0f, std::min(360.0f, max_h), max_h);
    if (ui.struct_size >= offsetof(AnomalyUiServiceV1, set_next_window_size_constraints) + sizeof(ui.set_next_window_size_constraints) &&
        ui.set_next_window_size_constraints) {
        ui.set_next_window_size_constraints(ui.user, 420.0f, 240.0f, max_w, max_h);
    }
    // ImGuiCond_Appearing (8): reset to a clean initial size on open without locking user resize.
    ui.set_next_window_size(ui.user, init_w, init_h, 8u);
    int help_open = 1;
    if (ui.begin_popup_modal(ui.user,StringView(help),&help_open,0)) {
        struct EndPopup { const AnomalyUiServiceV1& ui; ~EndPopup() { ui.end_popup(ui.user); } } end_popup{ui};
        const auto modal = Layout(ui);
        {
            ChildPanel body{ui,"editor-help-body",0.0f,-(modal.frame_height + modal.item_spacing_y * 2.0f)};
            if (body.visible) {
                hint(c.localizer.Text("terrain.guide","Terrain brush · Choose Raise, Lower, Smooth or Flatten and drag with the left mouse button · Radius sets the area and strength sets the rate · Flatten uses the starting height · Right click or Esc to exit"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.gestures","Drag arrows: move · Rings: rotate · Corners: uniform scale · Alt+drag: duplicate & transform"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.free_cam_help","Free cam (mouse only, swallows all shortcuts from game): Right drag look · Middle / Shift+Right drag pan · Alt+Right orbit selected · Wheel fly forward/back (Shift boost / Ctrl slow) · F focus selected · 1-4 / Ctrl+1-4 camera slots (Ctrl+click overwrite / Shift+click clear) · 0 return to player"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.selection_shortcuts","Click / box drag: select · Double-click: select group member · Ctrl+click/drag: multi-select · Drag card to ground: live preview (Q/E or Alt+wheel: rotate · Wheel: scale · R: reset)"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.shortcuts","W/E/R: toggle handles · X: local/world move axes · B: brush placement · [/]: rotate preview · Shift: fine · Hold Ctrl: snap (grid / ground / object edges) · Enter: place · Esc: cancel / deselect · Right click: cancel drag or brush"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.edit_shortcuts","Ctrl+C / V: copy / paste · Ctrl+D: duplicate (repeats last move/rotate) · Ctrl+A: select all · Ctrl+G / Ctrl+Shift+G: group / ungroup · L: lock / unlock · H / Alt+H: hide / show all · I: locate asset in catalog"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.history_shortcuts","Ctrl+Z / Y: undo / redo · Backspace / Delete: delete selected"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.follow_help","Follow moves the placement preview with the player · Align slope tilts dragged assets to match ramps or walls"));
                ui.separator(ui.user);
                hint(c.localizer.Text("editor.native_help","Edit native: click world static meshes or individual foliage instances to move, rotate, scale, hide (H / Del), eyedropper (I), or restore without deleting game actors; supports Ctrl+click multi-select, Ctrl+G / Ctrl+Shift+G group/ungroup, and double-click to pick a group member"));
                if (s.snap) {
                    char grid[32]{},angle[32]{};
                    std::snprintf(grid,sizeof(grid),"%.6g",s.grid); std::snprintf(angle,sizeof(angle),"%.6g",s.angle_step);
                    const std::array args{std::string_view(grid),std::string_view(angle)};
                    hint(c.localizer.Format("editor.snap_steps","Grid {0} cm · Angle {1}°",args));
                }
            }
        }
        if (ui.button(ui.user,StringView(c.localizer.Text("editor.close_help","Close")),0,0) || !help_open) ui.close_current_popup(ui.user);
    }
}
