#pragma once
// Included in plugin.cpp: AHUD supplies current-frame projection; ImGui draws
// the resulting primitives. Render only sends typed intents to the Game owner.
void ANOMALY_CALL DrawAhud(void* raw, const AnomalyUe5AhudFrameV1* native) noexcept {
    if (!raw || !native || native->struct_size < sizeof(*native) || !native->project || !native->viewport_width || !native->viewport_height) return;
    auto& c = *static_cast<Context*>(raw);
    try {
        if (!c.active || !c.ready) { c.editor_frame.store({}); return; }
        const auto controls = c.editor_settings.load();
        if (!controls || !controls->editor_enabled) { c.editor_frame.store({}); return; }
        if (c.pending_pick) {
            const auto mouse = *c.pending_pick; c.pending_pick.reset();
            const auto end = c.pending_rect_end; c.pending_rect_end.reset();
            const auto mode = c.pending_selection_mode;
            double closest = std::numeric_limits<double>::max(); std::uint64_t chosen{};
            std::vector<std::uint64_t> hits;
            // Project full geometry only on a click, rather than projecting all
            // 512 possible objects on every frame. Original world props are excluded.
            for (const auto& item : c.items) {
                const auto box = editor::ProjectBox(*native,item.corners);
                if (end) { if (RectHits(box,mouse,*end)) hits.push_back(item.id); }
                else if (editor::HitBox(box,mouse) && box.depth < closest) { chosen = item.id; closest = box.depth; }
            }
            if (!end && chosen) hits.push_back(chosen);
            Select(c,hits,mode,chosen);
        }
        auto frame = std::make_shared<editor::Frame>(); frame->world = c.world;
        frame->width = native->viewport_width; frame->height = native->viewport_height;
        const LiveItem* selected{};
        for (const auto& item : c.items) if (item.id == c.highlight.load()) {
            selected = &item; frame->selected_box = editor::ProjectBox(*native,item.corners); break;
        }
        if (c.selected_ids.size() > 1) {
            const auto corners = c.selection_assembly && !c.selection_assembly->retiring ? c.selection_assembly->Corners() : ItemBounds(c.items,c.selected_ids);
            frame->selected_box = editor::ProjectBox(*native,corners); frame->uniform_scale_only = true;
            selected = SelectionReady(c) ? &c.selection_assembly->root : nullptr;
        } else if (!SelectionReady(c)) selected = nullptr;
        if (c.preview) { frame->preview_box = editor::ProjectBox(*native,c.preview->corners); selected = &*c.preview; frame->preview = true; }
        if (c.blueprint_preview) {
            const auto& group = *c.blueprint_preview;
            frame->preview_box = editor::ProjectBox(*native,group.Corners()); frame->preview = true; frame->uniform_scale_only = true;
            selected = group.placing ? nullptr : &group.root;
        }
        if (selected) {
            frame->id = selected->id; frame->pose = selected->item.pose; frame->selected = true;
            editor::BuildHandles(*frame,*native,*controls);
        }
        c.editor_frame.store(std::move(frame));
    } catch (...) { c.editor_frame.store({}); }
}
bool SceneInput(Context& c, const AnomalyUiServiceV1& ui) {
    if (!c.input || !c.input->snapshot) return false;
    auto& r = c.render;
    AnomalyInputSnapshotV1 input{sizeof(input)};
    if (c.input->snapshot(c.input->user,&input).code != 0) return false;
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
    const bool control = (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0;
    if (control && !typing && view->ready && (input.capture_flags&(ANOMALY_INPUT_CAPTURE_V1_MOUSE|ANOMALY_INPUT_CAPTURE_V1_KEYBOARD)) && (edge('Z') || edge('Y'))) {
        if (r.drag.Active()) { c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.last_pose,true))); r.drag.Clear(); }
        r.selecting = false; Request(c,{edge('Z') ? Action::undo : Action::redo,view->world,r.settings}); return false;
    }
    if (!r.dragging_asset.empty()) {
        if (r.left_released) {
            if (frame && Same(frame->world,view->world) && captured && !over_ui) {
                Command command{Action::drop_asset,frame->world,r.settings}; command.settings.asset = r.dragging_asset;
                command.cursor = {input.mouse_x,input.mouse_y}; Request(c,std::move(command));
            }
            r.dragging_asset.clear();
        } else if (!(input.mouse_buttons&1)) r.dragging_asset.clear();
        return false;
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
                Command command{rectangle ? Action::select_rect : Action::select_screen,frame->world,r.settings};
                command.cursor = r.selection_start; command.cursor_end = r.selection_end;
                command.selection_mode = r.selection_additive ? (rectangle ? SelectionMode::add : SelectionMode::toggle) : SelectionMode::replace;
                Request(c,std::move(command));
            }
        }
        return false;
    }
    if (r.drag.Active() && (!Same(r.drag.start->world,frame->world) || r.drag.start->id != frame->id || r.drag.start->preview != frame->preview))
        r.drag.Clear();
    if (r.drag.Active()) {
        if (right || (!typing && edge(VK_ESCAPE))) {
            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.start->pose,true)));
            r.drag.Clear(); return false;
        }
        if (!(input.mouse_buttons&1)) {
            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(r.drag.Intent(r.drag.last_pose,true))); r.drag.Clear(); return false;
        }
        const auto intent = r.drag.Move({input.mouse_x,input.mouse_y},
            (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT) != 0,
            (input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0,r.settings);
        // The newest gesture wins; a fast Render loop cannot build a lagging
        // queue of old transforms behind the Game dispatcher.
        c.drag_intent.store(std::make_shared<const editor::TransformIntent>(intent));
        return false;
    }
    bool changed{};
    if (!typing && (input.capture_flags&ANOMALY_INPUT_CAPTURE_V1_KEYBOARD)) {
        if (control) {
            if (edge('C') && !frame->preview) send(Action::copy);
            if (edge('V')) send(Action::paste);
            if (!frame->preview) {
                if (edge('A')) send(Action::select_all);
                if (edge('D')) send(Action::duplicate);
                if (edge('G')) send(input.modifiers&ANOMALY_INPUT_MODIFIER_V1_SHIFT ? Action::ungroup : Action::group);
            }
        }
        if (!control && edge('W')) { r.settings.move_handles = !r.settings.move_handles; changed = true; }
        if (!control && edge('E')) { r.settings.rotate_handles = !r.settings.rotate_handles; changed = true; }
        if (!control && edge('R')) { r.settings.scale_handles = !r.settings.scale_handles; changed = true; }
        if (edge(VK_RETURN) && frame->preview) send(Action::place);
        if (edge(VK_ESCAPE)) {
            if (frame->preview) send(Action::cancel);
            else if (frame->selected || !view->selected_ids.empty()) send(Action::deselect);
        }
        if (edge(VK_DELETE) && !view->selected_ids.empty() && !frame->preview) send(Action::remove);
    }
    r.hover_axis = -1;
    if (over_ui || typing || view->restoring) return changed;
    const editor::Point mouse{input.mouse_x,input.mouse_y};
    const auto pick = editor::PickHandle(*frame,mouse); r.hover_axis = pick.axis; r.hover_mode = pick.mode;
    if (pressed) {
        if (r.drag.Begin(frame,mouse)) {
            r.drag.gesture = ++r.next_gesture;
            if (frame->preview) {
                changed |= r.settings.follow_player; r.settings.follow_player = false;
                send(Action::freeze_preview);
            }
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
    const auto box = [&](const editor::Box& b, std::uint32_t color) {
        for (const auto& edge : editor::Edges) if (b.visible[edge[0]] && b.visible[edge[1]]) segment(b.points[edge[0]],b.points[edge[1]],color,1.6f);
    };
    box(frame->selected_box,ANOMALY_RGBA_V1(70,220,255,255));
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
    if (move.visible && ui.struct_size >= offsetof(AnomalyUiServiceV1,overlay_text)+sizeof(ui.overlay_text) && ui.overlay_text) {
        const std::array labels{c.localizer.Text("editor.axis_x","X"),c.localizer.Text("editor.axis_y","Y"),c.localizer.Text("editor.axis_z","Z")};
        for (std::size_t i = 0; i < 3; ++i) if (move.arrows[i].visible)
            ui.overlay_text(ui.user,move.arrows[i].tip[0]+7,move.arrows[i].tip[1]-8,StringView(labels[i]),colors[i],15);
    }
}
bool DrawEditorToolbar(Context& c, const AnomalyUiServiceV1& ui) {
    if (!c.toolbar_handle.id) return false;
    const auto v = c.view.load();
    AnomalyWindowStateV1 state{sizeof(state)};
    if (c.window->state(c.window->user,c.toolbar_handle,&state).code != 0 || !state.open) return false;
    int visible{};
    if (c.window->begin(c.window->user,c.toolbar_handle,0,&visible).code != 0) return false;
    struct End { Context& c; ~End() { c.window->end(c.window->user,c.toolbar_handle); } } end{c};
    if (!visible) return false;
    auto& s = c.render.settings; bool changed{};
    const auto toggle = [&](const char* key,const char* fallback,bool& value) {
        int checked = value;
        if (!ui.checkbox(ui.user,StringView(c.localizer.Text(key,fallback)),&checked)) return false;
        value = checked != 0; changed = true; return true;
    };
    toggle("editor.move","Move",s.move_handles); ui.same_line(ui.user,0,-1);
    toggle("editor.rotate","Rotate",s.rotate_handles); ui.same_line(ui.user,0,-1);
    toggle("editor.scale","Scale",s.scale_handles); ui.same_line(ui.user,0,-1);
    if (toggle("editor.follow_player","Follow player",s.follow_player)) Request(c,{Action::follow_preview,v->world,s});
    if (v->has_preview) {
        const bool complete = !v->blueprint_preview || (!v->blueprint_placing && v->blueprint_ready == v->blueprint_total);
        if (ui.button_enabled(ui.user,StringView(c.localizer.Text("action.place","Place here")),0,0,v->ready && complete))
            Request(c,{Action::place,v->world,s});
        ui.same_line(ui.user,0,-1);
        if (ui.button(ui.user,StringView(c.localizer.Text("action.cancel","Cancel preview")),0,0)) Request(c,{Action::cancel,v->world,s});
        ui.same_line(ui.user,0,-1);
    }
    if (ui.button_enabled(ui.user,StringView(c.localizer.Text("history.undo","Undo")),0,0,v->ready && v->can_undo && !v->history_busy)) Request(c,{Action::undo,v->world,s});
    ui.same_line(ui.user,0,-1);
    if (ui.button_enabled(ui.user,StringView(c.localizer.Text("history.redo","Redo")),0,0,v->ready && v->can_redo && !v->history_busy)) Request(c,{Action::redo,v->world,s});
    if (!v->has_preview) {
        const auto label = !v->edit_feedback.empty() ? v->edit_feedback : v->selected_ids.empty() ? std::string{} : SelectionLabel(c.localizer,InspectSelection(v->items,v->selected_ids),v->group_names);
        if (!label.empty()) { ui.same_line(ui.user,0,-1); ui.text(ui.user,StringView(label)); }
    }
    const auto hint = [&](std::string_view text) {
        if (ui.text_wrapped) ui.text_wrapped(ui.user,StringView(text)); else ui.text(ui.user,StringView(text));
    };
    hint(c.localizer.Text("editor.gestures","Drag arrows: move · Rings: rotate · Corners: uniform scale"));
    hint(c.localizer.Text("editor.shortcuts","W/E/R: show/hide · Shift: fine · Ctrl: snap · Esc: deselect · Right click: cancel drag"));
    return changed;
}
