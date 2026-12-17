#pragma once
// Included inside ObjectInspector's anonymous namespace in plugin.cpp.

void DrawSearchView(Inspector& c, const AnomalyUiServiceV1& ui) {
    const auto& localizer = c.localizer;
    const auto text = [&](std::string_view s) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped)
            ui.text_wrapped(ui.user,StringView(s));
        else ui.text(ui.user,StringView(s));
    };
    const auto button = [&](const std::string& s) { return ui.button(ui.user,StringView(s),0,0) != 0; };
    const auto select_button = [&](const std::string& s, bool active) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
            return ui.button_selected(ui.user,StringView(s),0,0,active ? 1 : 0,1) != 0;
        return ui.button(ui.user,StringView((active ? "> " : "") + s),0,0) != 0;
    };
    const auto next = [&] { ui.same_line(ui.user,0,-1); };
    const auto run_search = [&](std::size_t page) {
        c.search_page = page;
        if (c.search_world_mode) {
            SendQuery(c, Json{{"action","list_world_actors"},{"query",c.search_query},{"classFilter",c.search_class},{"page",page}});
        } else {
            Json q{{"action","search_objects"},{"query",c.search_query},{"classFilter",c.search_class},
                   {"cdoOnly",c.search_cdo_only != 0},{"page",page}};
            if (c.search_outer_index >= 0) q["outerIndex"] = c.search_outer_index;
            SendQuery(c, std::move(q));
        }
    };
    if (select_button(localizer.Text("search.gobjects","All GObjects") + "###sm_go", !c.search_world_mode) && c.search_world_mode) {
        c.search_world_mode = false;
        run_search(0);
    }
    next();
    if (select_button(localizer.Text("search.world_actors","World Actors") + "###sm_wa", c.search_world_mode) && !c.search_world_mode) {
        c.search_world_mode = true;
        run_search(0);
    }
    if (!c.search_world_mode) {
        next();
        ui.checkbox(ui.user,StringView(localizer.Text("search.cdo_only","CDO only")),&c.search_cdo_only);
    }
    if (button(localizer.Text("quick.player","Player") + "##q_player"))
        SendQuery(c, Json{{"action","open_object"},{"quick","player"}});
    next();
    if (button(localizer.Text("quick.controller","Controller") + "##q_ctrl"))
        SendQuery(c, Json{{"action","open_object"},{"quick","controller"}});
    next();
    if (button(localizer.Text("quick.world","World") + "##q_world"))
        SendQuery(c, Json{{"action","open_object"},{"quick","world"}});
    ui.input_text(ui.user,StringView(localizer.Text("search.name_filter","Name or class")),c.search_query,sizeof(c.search_query),0);
    next();
    if (button(localizer.Text("search.run","Search") + "##srun")) run_search(0);
    ui.input_text(ui.user,StringView(localizer.Text("search.class_filter","Class filter")),c.search_class,sizeof(c.search_class),0);
    next();
    if (button(localizer.Text("view.clear","Clear") + "##sclr")) {
        c.search_query[0] = 0; c.search_class[0] = 0; c.search_cdo_only = 0;
        c.search_outer_index = -1; c.search_outer_label.clear();
        run_search(0);
    }
    if (!c.search_world_mode && c.search_outer_index >= 0) {
        const std::array oargs{std::string_view(c.search_outer_label)};
        text(localizer.Format("search.outer_badge","Showing children of Outer: {0}",oargs));
        next();
        if (button(localizer.Text("view.clear","Clear") + "##souter_clr")) {
            c.search_outer_index = -1; c.search_outer_label.clear();
            run_search(0);
        }
    }
    const auto res = c.search_world_mode ? c.world_result.load() : c.search_result.load();
    if (!res) {
        if (!c.pending.load()) run_search(0);
        return text(localizer.Text("search.hint","Click Search to browse UE5 objects or World Actors"));
    }
    const auto page_s = std::to_string(res->page + 1);
    const auto cnt_s = std::to_string(res->items.size());
    const std::array info_args{std::string_view(page_s), std::string_view(cnt_s)};
    text(localizer.Format("search.status","Page {0} · {1} results",info_args));
    if (res->page > 0) {
        next();
        if (button(localizer.Text("view.prev","Previous") + "##sprev") && !c.pending.load()) run_search(res->page - 1);
    }
    if (res->has_more) {
        next();
        if (button(localizer.Text("view.next","Next") + "##snext") && !c.pending.load()) run_search(res->page + 1);
    }
    if (ChildScope child(ui, "##search_list"); child) {
        if (res->items.empty()) {
            text(localizer.Text("search.empty","No matching objects"));
        } else {
            std::int32_t open_idx{-1};
            if (TableScope tbl(ui, "##search_tbl", 3); tbl) {
                const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                ui.table_next_row(ui.user);
                cell(localizer.Text("search.col_name","Object"));
                cell(localizer.Text("search.col_type","Class"));
                cell(localizer.Text("search.col_outer","Outer / Level"));
                for (std::size_t i = 0; i < res->items.size(); ++i) {
                    const auto& item = res->items[i];
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (button(localizer.Text("search.open","Inspect") + "###sopen_" + std::to_string(i)))
                        open_idx = item.index;
                    next();
                    text(item.name);
                    cell(item.type);
                    cell(item.outer);
                }
            }
            if (open_idx >= 0) SendQuery(c, Json{{"action","open_object"},{"index",open_idx}});
        }
    }
}

void DrawHooksView(Inspector& c, const AnomalyUiServiceV1& ui) {
    const auto& localizer = c.localizer;
    const auto text = [&](std::string_view s) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped)
            ui.text_wrapped(ui.user,StringView(s));
        else ui.text(ui.user,StringView(s));
    };
    const auto button = [&](const std::string& s) { return ui.button(ui.user,StringView(s),0,0) != 0; };
    const auto next = [&] { ui.same_line(ui.user,0,-1); };
    const auto hooks = c.hook_result.load();
    if (!hooks) {
        if (!c.pending.load()) SendQuery(c, Json{{"action","hook_poll"}});
        return text(localizer.Text("hook.loading","Loading ProcessEvent monitor"));
    }
    if (!hooks->available)
        return text(localizer.Text("hook.unavailable","ProcessEvent service is unavailable in this session"));
    if (button(hooks->paused ? localizer.Text("hook.resume","Resume") : localizer.Text("hook.pause","Pause")))
        SendQuery(c, Json{{"action","hook_pause"},{"paused",!hooks->paused}});
    next();
    int ignore_tick = hooks->ignore_tick ? 1 : 0;
    if (ui.checkbox(ui.user,StringView(localizer.Text("hook.ignore_tick","Ignore Tick")),&ignore_tick))
        SendQuery(c, Json{{"action","hook_pause"},{"ignoreTick",ignore_tick != 0}});
    next();
    if (button(localizer.Text("hook.clear_log","Clear log")))
        SendQuery(c, Json{{"action","hook_clear"},{"logOnly",true}});
    next();
    if (button(localizer.Text("hook.clear_all","Remove all")))
        SendQuery(c, Json{{"action","hook_clear"},{"logOnly",false}});
    next();
    if (button(localizer.Text("view.refresh","Refresh") + "##hpoll"))
        SendQuery(c, Json{{"action","hook_poll"}});
    ui.input_text(ui.user,StringView(localizer.Text("hook.filter","Filter log")),c.hook_filter,sizeof(c.hook_filter),0);
    next();
    if (button(localizer.Text("view.clear","Clear") + "##hclr")) c.hook_filter[0] = 0;
    ui.separator(ui.user);
    text(localizer.Text("hook.rules_title","Watched methods (add from any object's Methods tab)"));
    const float rheight = std::min(130.0f, 34.0f + 28.0f * static_cast<float>(std::max<std::size_t>(1, hooks->rules.size())));
    if (ChildScope child(ui, "##hook_rules", 0, rheight); child) {
        if (hooks->rules.empty()) {
            text(localizer.Text("hook.no_rules","No active method watches"));
        } else {
            std::uint64_t remove_id{};
            std::int32_t inspect_rule_idx{-1};
            if (TableScope tbl(ui, "##hook_rules_tbl", 3); tbl) {
                const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                ui.table_next_row(ui.user);
                cell(localizer.Text("view.method_name","Method"));
                cell(localizer.Text("hook.scope","Scope"));
                cell(localizer.Text("hook.hits","Hits"));
                for (const auto& r : hooks->rules) {
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (button(localizer.Text("hook.remove","Stop") + "###hrm_" + std::to_string(r.id)))
                        remove_id = r.id;
                    if (r.object_index >= 0) {
                        next();
                        if (button(localizer.Text("search.open","Inspect") + "###hro_" + std::to_string(r.id)))
                            inspect_rule_idx = r.object_index;
                    }
                    next();
                    if (r.method == "*") text(localizer.Text("hook.all_methods","All methods (object)"));
                    else text(r.owner.empty() ? r.method : (r.owner + "::" + r.method));
                    cell(r.object_label.empty() ? localizer.Text("hook.all_instances","All instances") : r.object_label);
                    cell(std::to_string(r.hits));
                }
            }
            if (remove_id) SendQuery(c, Json{{"action","hook_remove"},{"id",remove_id}});
            else if (inspect_rule_idx >= 0) SendQuery(c, Json{{"action","open_object"},{"index",inspect_rule_idx}});
        }
    }
    ui.separator(ui.user);
    text(localizer.Text("hook.log_title","Recent calls (newest first)"));
    if (ChildScope child(ui, "##hook_events"); child) {
        if (hooks->events.empty()) {
            text(localizer.Text("hook.no_events","No calls captured yet"));
        } else {
            Json pending_ev_action;
            if (TableScope tbl(ui, "##hook_events_tbl", 3); tbl) {
                const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                ui.table_next_row(ui.user);
                cell(localizer.Text("search.col_name","Object"));
                cell(localizer.Text("view.method_name","Method"));
                cell(localizer.Text("hook.args","Arguments"));
                for (auto it = hooks->events.rbegin(); it != hooks->events.rend(); ++it) {
                    if (c.hook_filter[0] && !ui.filter_match(ui.user,StringView(c.hook_filter),
                            StringView(it->object + " " + it->type + " " + it->method + " " + it->args))) continue;
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (it->object_index >= 0) {
                        const auto sid = std::to_string(it->seq);
                        if (button(localizer.Text("search.open","Inspect") + "###heo_" + sid))
                            pending_ev_action = Json{{"action","open_object"},{"index",it->object_index}};
                        next();
                        if (button(localizer.Text("clip.copy","Copy") + "###hec_" + sid))
                            pending_ev_action = Json{{"action","open_object"},{"index",it->object_index},{"clipboard",true}};
                        next();
                    }
                    text("#" + std::to_string(it->seq) + " " + it->object + " (" + it->type + ")");
                    ui.table_next_column(ui.user);
                    if (it->object_index >= 0 && !it->method.empty()) {
                        if (button(localizer.Text("hook.locate_method","Method") + "###hem_" + std::to_string(it->seq))) {
                            c.pending_prefill_method = it->method;
                            c.pending_prefill_args = it->arg_values;
                            pending_ev_action = Json{{"action","open_object"},{"index",it->object_index},{"openMethod",it->method}};
                        }
                        next();
                    }
                    text(it->method);
                    ui.table_next_column(ui.user);
                    if (!it->args.empty()) {
                        if (button(localizer.Text("hook.copy_args","Copy args") + "###hea_" + std::to_string(it->seq))) {
                            c.feedback = CopyTextToSystemClipboard(it->args) ? 1 : -1;
                            c.until = Clock::now() + std::chrono::seconds(2);
                        }
                        next();
                    }
                    text(it->args);
                }
            }
            if (!pending_ev_action.is_null()) SendQuery(c, std::move(pending_ev_action));
        }
    }
}

void DrawUiPickView(Inspector& c, const AnomalyUiServiceV1& ui) {
    const auto& localizer = c.localizer;
    const auto text = [&](std::string_view s) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped)
            ui.text_wrapped(ui.user,StringView(s));
        else ui.text(ui.user,StringView(s));
    };
    const auto button = [&](const std::string& s) { return ui.button(ui.user,StringView(s),0,0) != 0; };
    const auto select_button = [&](const std::string& s, bool active) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
            return ui.button_selected(ui.user,StringView(s),0,0,active ? 1 : 0,1) != 0;
        return ui.button(ui.user,StringView((active ? "> " : "") + s),0,0) != 0;
    };
    const auto next = [&] { ui.same_line(ui.user,0,-1); };

    if (select_button(localizer.Text("pick.mode_world","3D World") + "###pm_world", c.pick_submode == 0) && c.pick_submode != 0) {
        c.pick_submode = 0;
        SendQuery(c, Json{{"action","pick_world"}});
    }
    next();
    if (select_button(localizer.Text("pick.mode_ui","UMG UI") + "###pm_ui", c.pick_submode == 1) && c.pick_submode != 1) {
        c.pick_submode = 1;
        SendQuery(c, Json{{"action","pick_ui"}});
    }
    next();
    const char* cur_action = c.pick_submode == 0 ? "pick_world" : "pick_ui";
    if (select_button((c.ui_picking ? localizer.Text("uipick.stop","Freeze list (F8 / Middle click)")
                                    : localizer.Text("uipick.start","Start live hover pick")) + "###uip_tog", c.ui_picking)) {
        c.ui_picking = !c.ui_picking;
        if (c.ui_picking) {
            c.ui_pick_next = Clock::now();
            SendQuery(c, Json{{"action", cur_action}});
        }
    }
    next();
    if (button(localizer.Text("uipick.once","Capture once") + "##uip_once"))
        SendQuery(c, Json{{"action", cur_action}});
    next();
    if (button(localizer.Text("uipick.clear_list","Clear list") + "##uip_clrl")) {
        c.ui_picking = false;
        if (c.pick_submode == 0) {
            auto empty = std::make_shared<WorldPickSnapshot>();
            empty->available = true;
            c.world_pick_result.store(std::move(empty));
        } else {
            auto empty = std::make_shared<UiPickSnapshot>();
            empty->available = true;
            c.ui_pick_result.store(std::move(empty));
        }
    }
    if (c.pick_submode == 0) {
        next();
        if (ui.checkbox(ui.user, StringView(localizer.Text("worldpick.filter_junk", "Filter junk")), &c.pick_filter_junk)) {
            SaveSettings(c);
            SendQuery(c, Json{{"action", "pick_world"}});
        }
    }
    if (c.pick_submode == 0) {
        text(localizer.Text("worldpick.hint","Start live pick, point at any 3D actor or native scene object, then press F8 or Middle-click to freeze results"));
    } else {
        text(localizer.Text("uipick.hint","Start live pick, hover over any game UI widget, then press F8 or Middle-click to freeze results"));
    }
    ui.input_text(ui.user,StringView(c.pick_submode == 0 ? localizer.Text("worldpick.filter","Filter hits")
                                                         : localizer.Text("uipick.filter","Filter widgets")),
                  c.ui_pick_filter,sizeof(c.ui_pick_filter),0);
    next();
    if (button(localizer.Text("view.clear","Clear") + "##uip_clr")) c.ui_pick_filter[0] = 0;
    ui.separator(ui.user);

    if (c.pick_submode == 0) {
        const auto ws = c.world_pick_result.load();
        if (!ws) return text(localizer.Text("worldpick.loading","Tracing 3D world actors under cursor"));
        if (!ws->available) return text(localizer.Text("worldpick.unavailable","3D world picking is unavailable in this state"));

        const auto sx = std::to_string(static_cast<int>(std::llround(ws->screen_x)));
        const auto sy = std::to_string(static_cast<int>(std::llround(ws->screen_y)));
        const auto cnt = std::to_string(ws->items.size());
        const std::array sargs{std::string_view(sx), std::string_view(sy), std::string_view(cnt)};
        text(localizer.Format("worldpick.status","Cursor ({0}, {1}) · {2} hits (nearest first)",sargs));
        if (ws->fastgeo_hit) {
            char dbuf[32]{};
            std::snprintf(dbuf, sizeof(dbuf), "%.1f", ws->fastgeo_dist / 100.0);
            const std::array fargs{std::string_view(dbuf)};
            text(localizer.Format("worldpick.fastgeo_note","Note: Ray also hit a FastGeo static mesh surface at {0} m (no UObject Actor)",fargs));
        }

        if (ChildScope child(ui, "##worldpick_list"); child) {
            if (ws->items.empty()) {
                text(localizer.Text("worldpick.empty","No 3D world actors hit under cursor"));
            } else {
                Json pending_action;
                if (TableScope tbl(ui, "##worldpick_tbl", 3); tbl) {
                    const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                    ui.table_next_row(ui.user);
                    cell(localizer.Text("worldpick.col_actor","Actor"));
                    cell(localizer.Text("worldpick.col_component","Component"));
                    cell(localizer.Text("worldpick.col_info","Class / Distance"));
                    for (std::size_t i = 0; i < ws->items.size(); ++i) {
                        const auto& it = ws->items[i];
                        if (c.ui_pick_filter[0] && !ui.filter_match(ui.user,StringView(c.ui_pick_filter),
                                StringView(it.actor_name + " " + it.actor_type + " " + it.comp_name + " " + it.comp_type + " " + it.bone_name))) continue;
                        ui.table_next_row(ui.user);
                        ui.table_next_column(ui.user);
                        if (it.actor_index >= 0) {
                            if (button(localizer.Text("search.open","Inspect") + "###wpa_" + std::to_string(i)))
                                pending_action = Json{{"action","open_object"},{"index",it.actor_index}};
                            next();
                            if (button(localizer.Text("clip.copy","Copy") + "###wpac_" + std::to_string(i)))
                                pending_action = Json{{"action","open_object"},{"index",it.actor_index},{"clipboard",true}};
                            next();
                            text(it.actor_name);
                        } else {
                            text("-");
                        }
                        ui.table_next_column(ui.user);
                        if (it.comp_index >= 0) {
                            if (button(localizer.Text("search.open","Inspect") + "###wpc_" + std::to_string(i)))
                                pending_action = Json{{"action","open_object"},{"index",it.comp_index}};
                            next();
                            if (button(localizer.Text("clip.copy","Copy") + "###wpcc_" + std::to_string(i)))
                                pending_action = Json{{"action","open_object"},{"index",it.comp_index},{"clipboard",true}};
                            next();
                            text(it.comp_name + (it.comp_type.empty() ? std::string{} : (" (" + it.comp_type + ")")));
                        } else {
                            text("-");
                        }
                        char dbuf[32]{};
                        std::snprintf(dbuf, sizeof(dbuf), "%.1fm", it.distance / 100.0);
                        std::string info = it.actor_type + " · " + dbuf;
                        if (it.hit_item >= 0) info += " · #" + std::to_string(it.hit_item);
                        if (!it.bone_name.empty()) info += " · " + it.bone_name;
                        cell(info);
                    }
                }
                if (!pending_action.is_null()) {
                    c.ui_picking = false;
                    SendQuery(c, std::move(pending_action));
                }
            }
        }
        return;
    }

    const auto snap = c.ui_pick_result.load();
    if (!snap) return text(localizer.Text("uipick.loading","Reading UMG widgets under cursor"));
    if (!snap->available) return text(localizer.Text("uipick.unavailable","UMG widget picking is unavailable in this world"));

    const auto mx = std::to_string(static_cast<int>(std::llround(snap->mouse_x)));
    const auto my = std::to_string(static_cast<int>(std::llround(snap->mouse_y)));
    const auto sc = std::to_string(snap->scanned);
    const auto vs = std::to_string(snap->visible);
    const auto cnt = std::to_string(snap->items.size());
    const std::array sargs{std::string_view(mx), std::string_view(my), std::string_view(sc), std::string_view(vs), std::string_view(cnt)};
    text(localizer.Format("uipick.status","Cursor ({0}, {1}) · Scanned {2} ({3} visible) · {4} hits",sargs));

    if (ChildScope child(ui, "##uipick_list"); child) {
        if (snap->items.empty()) {
            text(localizer.Text("uipick.empty","No visible UMG widgets under cursor"));
        } else {
            Json pending_action;
            if (TableScope tbl(ui, "##uipick_tbl", 3); tbl) {
                const auto cell = [&](std::string_view s) { ui.table_next_column(ui.user); text(s); };
                ui.table_next_row(ui.user);
                cell(localizer.Text("uipick.col_widget","Widget"));
                cell(localizer.Text("search.col_type","Class"));
                cell(localizer.Text("uipick.col_info","Size / Outer"));
                for (std::size_t i = 0; i < snap->items.size(); ++i) {
                    const auto& it = snap->items[i];
                    if (c.ui_pick_filter[0] && !ui.filter_match(ui.user,StringView(c.ui_pick_filter),
                            StringView(it.name + " " + it.type + " " + it.outer))) continue;
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (button(localizer.Text("search.open","Inspect") + "###uipo_" + std::to_string(i)))
                        pending_action = Json{{"action","open_object"},{"index",it.index}};
                    next();
                    if (button(localizer.Text("clip.copy","Copy") + "###uipc_" + std::to_string(i)))
                        pending_action = Json{{"action","open_object"},{"index",it.index},{"clipboard",true}};
                    next();
                    text(it.hovered ? ("[*] " + it.name) : it.name);
                    cell(it.type);
                    const std::string info = std::to_string(it.width) + "x" + std::to_string(it.height) +
                                             (it.outer.empty() ? std::string{} : (" · " + it.outer));
                    cell(info);
                }
            }
            if (!pending_action.is_null()) {
                c.ui_picking = false;
                SendQuery(c, std::move(pending_action));
            }
        }
    }
}
