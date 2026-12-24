#pragma once
inline bool FastFilterMatch(std::string_view lower_needle, std::string_view haystack) noexcept {
    if (lower_needle.empty()) return true;
    if (lower_needle.size() > haystack.size()) return false;
    const std::size_t limit = haystack.size() - lower_needle.size();
    const char first = lower_needle[0];
    for (std::size_t i = 0; i <= limit; ++i) {
        char c = haystack[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (c != first) continue;
        std::size_t j = 1;
        for (; j < lower_needle.size(); ++j) {
            char h = haystack[i + j];
            if (h >= 'A' && h <= 'Z') h = static_cast<char>(h + ('a' - 'A'));
            if (h != lower_needle[j]) break;
        }
        if (j == lower_needle.size()) return true;
    }
    return false;
}
inline std::string FoldLowerAscii(std::string_view text) {
    std::string out(text);
    for (auto& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
    return out;
}
inline std::string FormatSceneRowLabel(Context& c, const View& view, const SceneRow& row,
                                       const std::string& lock_tag, const std::string& hide_tag) {
    std::string prefix;
    if (row.hidden) { prefix += hide_tag; prefix.push_back(' '); }
    if (row.locked) { prefix += lock_tag; prefix.push_back(' '); }
    if (row.group && !row.member) {
        return prefix + GroupLabel(c.localizer, row.group, row.count, *view.group_names);
    }
    const auto& item = view.items[row.index];
    const auto id = std::to_string(item.id);
    const auto label = c.names->Name(item.item.asset).label;
    const std::array args{std::string_view(id), std::string_view(label)};
    return prefix + c.localizer.Format("text.item", "#{0} {1}", args);
}
void UpdateSceneRows(Context& c,const View& view,const AnomalyUiServiceV1&) {
    auto& r = c.render;
    if (r.scene_snapshot == view.scene && r.scene_locked_snapshot == view.locked_ids &&
        r.scene_hidden_snapshot == view.hidden_ids && r.scene_names_snapshot == view.group_names &&
        r.scene_query == r.settings.scene_filter && r.scene_built_expanded_revision == r.scene_expanded_revision &&
        r.scene_built_status_filter == r.scene_status_filter) return;
    r.scene_snapshot = view.scene; r.scene_locked_snapshot = view.locked_ids; r.scene_hidden_snapshot = view.hidden_ids;
    r.scene_names_snapshot = view.group_names;
    r.scene_query = r.settings.scene_filter; r.scene_built_expanded_revision = r.scene_expanded_revision;
    r.scene_built_status_filter = r.scene_status_filter;
    r.scene_rows.clear(); r.scene_matches.clear();

    const bool has_query = !r.scene_query.empty();
    const bool has_status = r.scene_status_filter != RenderState::SceneFilter::all;
    const auto lower_query = has_query ? FoldLowerAscii(r.scene_query) : std::string{};
    const auto matches_status = [&](const LiveItem& item, bool locked, bool hidden) {
        switch (r.scene_status_filter) {
        case RenderState::SceneFilter::hidden: return hidden;
        case RenderState::SceneFilter::locked: return locked;
        case RenderState::SceneFilter::no_collision: return !item.item.collision;
        default: return true;
        }
    };

    // Ultra-fast single-pass path when no text filter, no status filter, and no expanded groups:
    // Zero intermediate vectors, zero hash lookups for locked/hidden, writes SceneRow directly.
    if (!has_query && !has_status && r.expanded_groups.empty()) {
        std::unordered_map<std::uint32_t, std::size_t> group_row;
        r.scene_rows.reserve(view.items.size());
        view.scene->ForEach([&](std::size_t i, const LiveItem& item) {
            const bool item_locked = item.item.locked;
            const bool item_hidden = item.item.hidden;
            if (item.item.group) {
                auto [found, first] = group_row.try_emplace(item.item.group, r.scene_rows.size());
                if (first) {
                    r.scene_rows.push_back({i, 1, item.item.group, false, item_locked, item_hidden});
                } else {
                    auto& hdr = r.scene_rows[found->second];
                    ++hdr.count;
                    hdr.locked |= item_locked;
                    hdr.hidden |= item_hidden;
                }
            } else {
                r.scene_rows.push_back({i, 1, 0, false, item_locked, item_hidden});
            }
        });
        const auto n_rows = r.scene_rows.size();
        r.scene_matches.resize(n_rows);
        for (std::size_t k = 0; k < n_rows; ++k) r.scene_matches[k] = k;
        return;
    }

    // Fast path when no text filter is active (with status filter or expanded groups).
    if (!has_query) {
        struct EntryRef { std::uint32_t group{}; std::uint32_t ref{}; bool locked{}, hidden{}; };
        struct GroupBucket { std::size_t first_index{}; std::vector<std::size_t> members; bool any_locked{}, any_hidden{}, status_matches{}; };
        std::unordered_map<std::uint32_t, std::uint32_t> group_pos;
        std::vector<GroupBucket> buckets;
        std::vector<EntryRef> ordered_entries;
        ordered_entries.reserve(view.items.size());
        view.scene->ForEach([&](std::size_t i, const LiveItem& item) {
            const bool item_locked = item.item.locked;
            const bool item_hidden = item.item.hidden;
            const bool item_status = !has_status || matches_status(item, item_locked, item_hidden);
            if (item.item.group) {
                auto [found, first] = group_pos.try_emplace(item.item.group, static_cast<std::uint32_t>(buckets.size()));
                if (first) {
                    ordered_entries.push_back({item.item.group, found->second, false, false});
                    buckets.push_back({i, {}, false, false, false});
                }
                auto& bucket = buckets[found->second];
                bucket.members.push_back(i);
                bucket.status_matches |= item_status;
                bucket.any_locked |= item_locked;
                bucket.any_hidden |= item_hidden;
            } else if (item_status) {
                ordered_entries.push_back({0u, static_cast<std::uint32_t>(i), item_locked, item_hidden});
            }
        });
        r.scene_rows.reserve(ordered_entries.size());
        r.scene_matches.reserve(ordered_entries.size());
        for (const auto& entry : ordered_entries) {
            if (!entry.group) {
                const auto row_idx = r.scene_rows.size();
                r.scene_rows.push_back({entry.ref, 1, 0, false, entry.locked, entry.hidden});
                r.scene_matches.push_back(row_idx);
            } else {
                const auto& bucket = buckets[entry.ref];
                if (!bucket.status_matches) continue;
                const auto header_idx = r.scene_rows.size();
                r.scene_rows.push_back({bucket.first_index, bucket.members.size(), entry.group, false, bucket.any_locked, bucket.any_hidden});
                r.scene_matches.push_back(header_idx);
                if (r.expanded_groups.contains(entry.group) || has_status) {
                    for (const auto mem_idx : bucket.members) {
                        const auto& mem = view.items[mem_idx];
                        const bool mem_locked = mem.item.locked;
                        const bool mem_hidden = mem.item.hidden;
                        if (has_status && !matches_status(mem, mem_locked, mem_hidden)) continue;
                        const auto row_idx = r.scene_rows.size();
                        r.scene_rows.push_back({mem_idx, 1, entry.group, true, mem_locked, mem_hidden});
                        r.scene_matches.push_back(row_idx);
                    }
                }
            }
        }
        return;
    }

    // O(1) flat array cache indexed by interned asset_id (zero string hashing across 180k items!).
    std::vector<std::int8_t> asset_matched(static_cast<std::size_t>(view.scene->MaxAssetId()) + 1, -1);
    std::unordered_map<std::string_view, bool> asset_matched_fallback;
    const auto check_asset = [&](const LiveItem& item) -> bool {
        if (item.asset_id && item.asset_id < asset_matched.size()) {
            auto& slot = asset_matched[item.asset_id];
            if (slot < 0) {
                const auto label = c.names->Name(item.item.asset).label;
                slot = (FastFilterMatch(lower_query, label) || FastFilterMatch(lower_query, item.item.asset)) ? 1 : 0;
            }
            return slot != 0;
        }
        auto [it, ins] = asset_matched_fallback.try_emplace(item.item.asset, false);
        if (ins) {
            const auto label = c.names->Name(item.item.asset).label;
            it->second = FastFilterMatch(lower_query, label) || FastFilterMatch(lower_query, item.item.asset);
        }
        return it->second;
    };

    struct EntryRef { std::uint32_t group{}; std::uint32_t ref{}; bool locked{}, hidden{}; };
    struct GroupBucket { std::size_t first_index{}; std::vector<std::size_t> members; bool member_matches{}, any_locked{}, any_hidden{}, status_matches{}; };
    std::unordered_map<std::uint32_t, std::uint32_t> group_pos;
    std::vector<GroupBucket> buckets;
    std::vector<EntryRef> ordered_entries;
    const auto lock_tag = c.localizer.Text("scene.locked_tag","[Locked]");
    const auto hide_tag = c.localizer.Text("scene.hidden_tag","[Hidden]");
    const bool lock_tag_matches = FastFilterMatch(lower_query, lock_tag);
    const bool hide_tag_matches = FastFilterMatch(lower_query, hide_tag);
    const bool query_can_match_id = std::all_of(lower_query.begin(), lower_query.end(), [](char ch) {
        return ch == '#' || (ch >= '0' && ch <= '9');
    });
    const auto item_id_matches = [&](std::uint64_t id) {
        if (!query_can_match_id) return false;
        char buf[32];
        char* end = buf + sizeof(buf);
        char* p = end;
        std::uint64_t v = id;
        do { *--p = static_cast<char>('0' + (v % 10)); v /= 10; } while (v != 0);
        *--p = '#';
        return FastFilterMatch(lower_query, std::string_view(p, static_cast<std::size_t>(end - p)));
    };
    const auto item_matches_query = [&](const LiveItem& item, bool locked, bool hidden) {
        if (check_asset(item)) return true;
        if (locked && lock_tag_matches) return true;
        if (hidden && hide_tag_matches) return true;
        return item_id_matches(item.id);
    };
    view.scene->ForEach([&](std::size_t i, const LiveItem& item) {
        const bool item_locked = item.item.locked;
        const bool item_hidden = item.item.hidden;
        const bool item_status = !has_status || matches_status(item, item_locked, item_hidden);
        const bool item_match = item_status && item_matches_query(item, item_locked, item_hidden);
        if (item.item.group) {
            auto [found, first] = group_pos.try_emplace(item.item.group, static_cast<std::uint32_t>(buckets.size()));
            if (first) {
                ordered_entries.push_back({item.item.group, found->second, false, false});
                buckets.push_back({i, {}, false, false, false, false});
            }
            auto& bucket = buckets[found->second];
            bucket.members.push_back(i);
            bucket.member_matches |= item_match;
            bucket.status_matches |= item_status;
            bucket.any_locked |= item_locked;
            bucket.any_hidden |= item_hidden;
        } else if (item_match) {
            ordered_entries.push_back({0u, static_cast<std::uint32_t>(i), item_locked, item_hidden});
        }
    });
    r.scene_rows.reserve(ordered_entries.size());
    r.scene_matches.reserve(ordered_entries.size());
    for (const auto& entry : ordered_entries) {
        if (!entry.group) {
            const auto row_idx = r.scene_rows.size();
            r.scene_rows.push_back({entry.ref, 1, 0, false, entry.locked, entry.hidden});
            r.scene_matches.push_back(row_idx);
        } else {
            const auto& bucket = buckets[entry.ref];
            const bool header_matched = bucket.status_matches && (bucket.member_matches ||
                (bucket.any_locked && lock_tag_matches) || (bucket.any_hidden && hide_tag_matches) ||
                FastFilterMatch(lower_query, GroupLabel(c.localizer, entry.group, bucket.members.size(), *view.group_names)));
            if (!header_matched) continue;
            const auto header_idx = r.scene_rows.size();
            r.scene_rows.push_back({bucket.first_index, bucket.members.size(), entry.group, false, bucket.any_locked, bucket.any_hidden});
            r.scene_matches.push_back(header_idx);
            for (const auto mem_idx : bucket.members) {
                const auto& mem = view.items[mem_idx];
                const bool mem_locked = mem.item.locked;
                const bool mem_hidden = mem.item.hidden;
                if (has_status && !matches_status(mem, mem_locked, mem_hidden)) continue;
                if (!item_matches_query(mem, mem_locked, mem_hidden)) continue;
                const auto row_idx = r.scene_rows.size();
                r.scene_rows.push_back({mem_idx, 1, entry.group, true, mem_locked, mem_hidden});
                r.scene_matches.push_back(row_idx);
            }
        }
    }
}
void DrawContents(Context& c,const AnomalyUiServiceV1& ui) {
    auto& r = c.render; auto& s = r.settings; const auto view = c.view.load();
    const auto TextLocalized = [&](const char* key,const char* fallback) { return c.localizer.Text(key,fallback); };
    const auto text = [&](std::string_view value) { ui.text(ui.user,StringView(value)); };
    const auto wrapped = [&](std::string_view value) {
        DrawWrappedText(ui, value);
    };
    const auto button = [&](std::string_view label,bool enabled = true,float width = 0,float height = 0) {
        return ui.button_enabled(ui.user,StringView(label),width,height,enabled) != 0;
    };
    const auto selected_button = [&](std::string_view label,bool selected,float width = -1.0f,bool enabled = true,float height = 0) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,button_selected)+sizeof(ui.button_selected) && ui.button_selected)
            return ui.button_selected(ui.user,StringView(label),width,height,selected,enabled) != 0;
        return button(label,enabled,width,height);
    };
    const auto line = [&] { ui.same_line(ui.user,0,-1); };
    const auto check = [&](std::string_view label,bool& value) {
        int flag = value; if (!ui.checkbox(ui.user,StringView(label),&flag)) return false; value = flag != 0; return true;
    };
    const auto set_width = ui.struct_size >= offsetof(AnomalyUiServiceV1,set_next_item_width)+sizeof(ui.set_next_item_width)
        ? ui.set_next_item_width : nullptr;
    const auto number = [&](std::string_view label,double& value,double step,bool buttons = true) {
        wrapped(label);
        if (set_width) set_width(ui.user,-1);
        return ui.input_double(ui.user,StringView("##"+std::string(label)),&value,buttons ? step : 0,buttons ? step*10 : 0) != 0;
    };
    const auto uniform_scale = [&](Vector& scale) {
        double percent = scale[0]*100;
        if (!number(TextLocalized("label.scale_percent","Scale (%)"),percent,0.01) || !std::isfinite(percent) || percent <= 0 || !Pose{{},{},scale}.Valid()) return false;
        ScaleUniformly(scale,percent/(scale[0]*100));
        return true;
    };
    if (r.variant_asset != s.asset) {
        r.variant_asset = s.asset;
        r.catalog_custom_data.clear();
    }
    const auto send = [&](Action action,std::uint64_t id = 0) {
        Command command{action,view->world,s,id,r.pose,r.collision};
        if ((action == Action::preview || action == Action::place || action == Action::replace_asset) && s.asset == r.variant_asset) {
            command.custom_data = r.catalog_custom_data;
        }
        command.anchor_pose = (action == Action::move || action == Action::duplicate) && view->selected_ids.size() == 1;
        if (action == Action::select_item && (r.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL)) command.selection_mode = SelectionMode::toggle;
        Request(c,std::move(command));
    };
    std::string hovered_tooltip;
    bool changed{};
    const auto color_value = [](float value) {
        char buf[32]{};
        std::snprintf(buf, sizeof(buf), "%.7g", value);
        return std::string(buf);
    };
    const auto draw_colors = [&](const std::string& scope, bool& open, std::size_t& page,
                                 const std::vector<float>& values, const NativeEdit* original,
                                 std::size_t count, bool multi, bool editable, bool can_reset,
                                 const std::string& reset_label, auto&& apply) {
        const float first_value = ColorSlot(values,0);
        const auto value_text = color_value(first_value);
        const std::array args{std::string_view(value_text)};
        const auto title = values.empty() ? TextLocalized("variant.section","Color / style")
            : c.localizer.Format("variant.section_active","Color / style · {0}",args);
        const auto header = std::string(open ? "[-] " : "[+] ") + title + "###var-sec-" + scope;
        if (selected_button(header,open)) open = !open;
        if (!open) return;
        if (!count) {
            wrapped(TextLocalized("variant.no_common","No writable slots shared by the selection"));
            return;
        }
        if (TablePanel tabs{ui,("variant-mode-"+scope).c_str(),2}; tabs.visible) {
            ui.table_next_row(ui.user);
            ui.table_next_column(ui.user);
            if (selected_button(TextLocalized("variant.quick","Quick")+"###quick-"+scope,!s.edit_color_slots)) {
                s.edit_color_slots = false;
                changed = true;
            }
            ui.table_next_column(ui.user);
            if (selected_button(TextLocalized("variant.advanced","Slots")+"###slots-"+scope,s.edit_color_slots)) {
                s.edit_color_slots = true;
                changed = true;
            }
        }
        if (!s.edit_color_slots) {
            const int columns = Layout(ui).available_width >= 24 * Layout(ui).font_size ? 6 : 3;
            if (TablePanel grid{ui,("var-grid-"+scope).c_str(),columns}; grid.visible) {
                for (int index = 0; index < 6; ++index) {
                    if (index % columns == 0) ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    const auto label = index == 0 ? TextLocalized("variant.default","Default") : std::to_string(index);
                    if (selected_button(label+"###var-v-"+scope+"-"+std::to_string(index),
                                        first_value == static_cast<float>(index),-1,editable))
                        apply(0,static_cast<float>(index),false,0);
                }
            }
            const int variant = static_cast<int>(std::lround(std::clamp(first_value,0.0f,32.0f)));
            if (TablePanel steps{ui,("var-step-"+scope).c_str(),2}; steps.visible) {
                ui.table_next_row(ui.user);
                ui.table_next_column(ui.user);
                if (button("-###var-dec-"+scope,editable && variant > 0,-1))
                    apply(0,static_cast<float>(variant-1),false,0);
                ui.table_next_column(ui.user);
                if (button("+###var-inc-"+scope,editable && variant < 32,-1))
                    apply(0,static_cast<float>(variant+1),false,0);
            }
        } else {
            if (multi) wrapped(TextLocalized("variant.multi","Showing the primary value. Edits apply to all selected objects"));
            constexpr std::size_t page_size = 4;
            const auto last_page = (count-1)/page_size;
            page = std::min(page,last_page);
            if (last_page) {
                if (button("<###slot-prev-"+scope,page > 0)) --page;
                line();
                if (button(">###slot-next-"+scope,page < last_page)) ++page;
                line();
                const auto start = std::to_string(page*page_size);
                const auto stop = std::to_string(std::min(count,(page+1)*page_size)-1);
                const std::array range{std::string_view(start),std::string_view(stop)};
                text(c.localizer.Format("variant.slot_range","Slots {0}–{1}",range));
            }
            const auto space = Layout(ui);
            const bool show_original = original && original->color_slots && space.available_width >= 16*space.font_size;
            const float label_width = space.font_size * 2.3f;
            const float reset_width = std::max(48.0f,space.font_size*3.0f);
            const float original_width = show_original ? space.font_size * 5.5f : 0;
            const float field_width = space.available_width-label_width-reset_width-original_width-space.item_spacing_x;
            if (show_original) {
                text(TextLocalized("variant.slot","Slot"));
                ui.same_line(ui.user,space.cursor_x+label_width,0);
                text(TextLocalized("variant.original","Original"));
                ui.same_line(ui.user,space.cursor_x+label_width+original_width,0);
                text(TextLocalized("variant.current","Current"));
            }
            for (auto index = page*page_size; index < std::min(count,(page+1)*page_size); ++index) {
                const auto id = scope + "-" + std::to_string(index);
                const auto current = ColorSlot(values,index);
                const auto initial = original ? ColorSlot(original->original_custom_data,index) : 0.0f;
                text("#"+std::to_string(index));
                if (show_original) {
                    ui.same_line(ui.user,space.cursor_x+label_width,0);
                    text(FitLabel(ui,color_value(initial),original_width-space.item_spacing_x));
                }
                ui.same_line(ui.user,space.cursor_x+label_width+original_width,0);
                if (!editable) { text(color_value(current)); continue; }
                if (set_width) set_width(ui.user,std::max(30.0f,field_width));
                double value = current;
                const bool edited = ui.input_double(ui.user,StringView("##slot-value-"+id),&value,0,0) != 0;
                const bool active = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_ACTIVE);
                if (active) {
                    if (r.active_slot != id) {
                        r.active_slot = id;
                        ++r.next_gesture;
                    }
                    r.slot_gesture = r.next_gesture;
                }
                line();
                if (button(TextLocalized("variant.one_reset","Reset")+"###slot-reset-"+id,multi || current != initial,reset_width))
                    apply(static_cast<int>(index),0.0f,true,0);
                else if (edited && std::isfinite(value) && std::abs(value) <= std::numeric_limits<float>::max())
                    apply(static_cast<int>(index),static_cast<float>(value),false,active ? r.slot_gesture : 0);
            }
        }
        if (button(reset_label+"###var-rst-"+scope,editable && can_reset,-1)) apply(-1,0.0f,true,0);
    };
    const auto request_slot = [&](Action action, int index, float value, bool reset, std::uint64_t gesture) {
        Command cmd{action,view->world,s};
        cmd.custom_data_index = index;
        cmd.custom_data_value = value;
        cmd.reset_color_slot = reset;
        cmd.color_gesture = gesture;
        if (action == Action::set_native_custom_data) cmd.color_targets = view->selected_native_ids;
        else cmd.color_targets.assign(view->selected_ids.begin(), view->selected_ids.end());
        Request(c,std::move(cmd));
    };
    const auto choose = [&](const Asset& asset) {
        s.asset = asset.path; std::fill(std::begin(r.asset),std::end(r.asset),'\0'); std::copy(asset.path.begin(),asset.path.end(),r.asset);
    };
    const auto select_item = [&](const LiveItem& item) {
        r.selected = item.id; r.pose = item.item.pose;
        if (Finite(item.anchor)) r.pose.position = item.anchor;
        r.collision = item.item.collision;
    };
    if (view->focus != r.last_focus || (!r.drag.Active() && view->edit_revision != r.last_edit_revision)) {
        r.selected = view->focus;
        r.last_focus = view->focus; r.last_edit_revision = view->edit_revision;
        if (view->focused_item && view->focused_item->id == r.selected) select_item(*view->focused_item);
        else if (r.selected) {
            for (const auto& item : view->items) if (item.id == r.selected) { select_item(item); break; }
        }
        if (view->selected_ids.size() > 1) r.pose = view->selection_pose;
    }
    Tabs tabs{&ui,ui.begin_tab_bar(ui.user,StringView("creative-mode-tabs"),0) != 0};
    if (!tabs.open) return;
    {
        const auto label = TextLocalized("browser.assets","Asset browser");
        const std::uint32_t tab_flags = r.focus_browse_tab ? ANOMALY_UI_TAB_ITEM_V1_SET_SELECTED : ANOMALY_UI_TAB_ITEM_V1_NONE;
        r.focus_browse_tab = false;
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,tab_flags,1) != 0};
        if (tab.open) {
            if (r.textures.Available() && view->ready) r.textures.Active();
            const auto body = Layout(ui);
            text(TextLocalized("label.search","Search models"));
            const float refresh_width = std::max(140.0f,body.font_size*7.5f);
            if (set_width) set_width(ui.user,body.available_width-refresh_width-body.item_spacing_x);
            if (ui.input_text(ui.user,StringView("##asset-search"),r.filter,sizeof(r.filter),0)) { s.filter = r.filter; r.catalog_page = 0; changed = true; }
            line();
            if (selected_button(TextLocalized("action.refresh","Refresh"),false,refresh_width,view->ready && !view->scanning)) send(Action::refresh);
            if (view->scanning) {
                text(TextLocalized("status.catalog_work","Preparing the versioned asset catalog in the background..."));
            }
            const auto panes = Layout(ui);
            const auto sidebar_width = std::clamp(panes.available_width*0.21f,184.0f,268.0f);
            const auto inspector_width = std::clamp(panes.available_width*0.24f,180.0f,256.0f);
            const auto pane_height = -panes.item_spacing_y-std::ceil(panes.tab_bar_trailing_height);
            const auto middle_width = std::max(180.0f, panes.available_width-sidebar_width-inspector_width-2*panes.item_spacing_x);
            const std::array categories{TextLocalized("category.all","All assets"),TextLocalized("category.shapes","Basic shapes"),
                TextLocalized("category.furniture","Furniture"),TextLocalized("category.roads","Roads"),
                TextLocalized("category.vehicles","Vehicles"),TextLocalized("category.buildings","Architecture"),
                TextLocalized("category.nature","Nature"),TextLocalized("category.props","Props")};
            const std::uint32_t tree_category = (s.category == 8 || s.category == 9) ? 0u : s.category;
            if (r.folder_tree_catalog != view->catalog || r.folder_tree_category != tree_category ||
                r.folder_tree_search != s.filter || r.folder_tree_sort_by_count != s.folder_sort_by_count) {
                r.folder_tree_catalog = view->catalog;
                r.folder_tree_category = tree_category;
                r.folder_tree_search = s.filter;
                r.folder_tree_sort_by_count = s.folder_sort_by_count;
                const AssetFilter tree_filter(s.filter);
                r.folder_tree.BuildFiltered(
                    view->catalog->begin(), view->catalog->end(),
                    [](const Asset& a) -> std::string_view { return a.path; },
                    [&](const Asset& asset) {
                        if (tree_category && static_cast<std::uint32_t>(asset.name.category) != tree_category) return false;
                        return tree_filter.Match(asset);
                    },
                    s.folder_sort_by_count);
                ++r.folder_tree_revision;
            }
            const std::string_view folder_query_view(r.folder_filter);
            if (r.folder_rows_revision != r.folder_tree_revision || r.folder_rows_filter != folder_query_view) {
                r.folder_rows_revision = r.folder_tree_revision;
                r.folder_rows_filter.assign(folder_query_view);
                r.folder_rows = r.folder_tree.Flatten(r.expanded_folders, folder_query_view);
            }
            const auto select_folder = [&](const std::string& path) {
                s.folder = path;
                if (s.category == 8 || s.category == 9) s.category = 0;
                if (!path.empty()) {
                    ExpandFolderAncestors(r.expanded_folders, path);
                    ++r.folder_tree_revision;
                }
                r.catalog_page = 0;
                changed = true;
            };
            const auto select_category = [&](std::uint32_t next_cat) {
                s.category = next_cat;
                r.catalog_page = 0;
                changed = true;
            };
            {
                ChildPanel sidebar{ui,"asset-sidebar",sidebar_width,pane_height};
                if (sidebar.visible) {
                    const auto section_toggle = [&](const char* id, std::string_view title, bool& open) {
                        const std::string label = std::string(open ? "[-] " : "[+] ") + std::string(title) + "###sec-" + id;
                        if (selected_button(label, false)) open = !open;
                    };
                    if (TablePanel shortcuts{ui,"asset-shortcuts",2}; shortcuts.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (selected_button(TextLocalized("category.favorites","Favorites")+"###category-8", s.category == 8, -1.0f))
                            select_category(s.category == 8 ? 0u : 8u);
                        ui.table_next_column(ui.user);
                        if (selected_button(TextLocalized("category.recent","Recent")+"###category-9", s.category == 9, -1.0f))
                            select_category(s.category == 9 ? 0u : 9u);
                    }
                    if (!s.favorite_folders.empty()) {
                        ui.separator(ui.user);
                        section_toggle("bookmarks", TextLocalized("browser.favorite_folders","Bookmarked folders"), r.bookmarks_open);
                        if (r.bookmarks_open) {
                            std::string remove_bookmark;
                            for (const auto& path : s.favorite_folders) {
                                const auto row_space = Layout(ui);
                                const float remove_w = row_space.frame_height;
                                const float btn_w = std::max(40.0f, row_space.available_width - remove_w - row_space.item_spacing_x);
                                const auto count_str = " (" + std::to_string(r.folder_tree.CountOf(path)) + ")";
                                const auto short_label = FolderShortLabel(path);
                                const float text_budget = std::max(24.0f, btn_w - 2.0f * row_space.frame_padding_x - static_cast<float>(count_str.size()) * row_space.font_size * 0.55f);
                                const std::string bookmark_label = FitLabel(ui, short_label, text_budget) + count_str + "###fav-folder-" + path;
                                if (selected_button(bookmark_label, s.category < 8 && s.folder == path, btn_w)) select_folder(path);
                                if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) hovered_tooltip = path;
                                line();
                                if (selected_button("x###unfav-folder-"+path, false, remove_w, true, row_space.frame_height)) remove_bookmark = path;
                            }
                            if (!remove_bookmark.empty() && ToggleFavoriteFolder(s, remove_bookmark)) changed = true;
                        }
                    }
                    ui.separator(ui.user);
                    section_toggle("categories", TextLocalized("browser.categories","Categories"), r.categories_open);
                    if (r.categories_open) {
                        for (std::size_t i = 0; i < categories.size(); ++i) {
                            const auto category_label = categories[i]+"###category-"+std::to_string(i);
                            if (selected_button(category_label,s.category == i)) select_category(static_cast<std::uint32_t>(i));
                        }
                    }
                    ui.separator(ui.user);
                    section_toggle("folders", TextLocalized("browser.folders","Folders"), r.folders_open);
                    if (r.folders_open) {
                        const auto ctrl_space = Layout(ui);
                        const auto sort_label = s.folder_sort_by_count
                            ? TextLocalized("browser.sort_count","Sort: Count")
                            : TextLocalized("browser.sort_name","Sort: Name");
                        if (selected_button(sort_label+"###folder-sort", false, -1.0f)) {
                            s.folder_sort_by_count = !s.folder_sort_by_count;
                            changed = true;
                        }
                        text(TextLocalized("browser.filter_folders","Filter folders"));
                        const bool has_folder_filter = r.folder_filter[0] != '\0';
                        const float clear_w = has_folder_filter ? ctrl_space.frame_height : 0.0f;
                        if (set_width) set_width(ui.user, has_folder_filter ? std::max(40.0f, ctrl_space.available_width - clear_w - ctrl_space.item_spacing_x) : -1.0f);
                        static_cast<void>(ui.input_text(ui.user, StringView("##folder-filter"), r.folder_filter, sizeof(r.folder_filter), 0));
                        if (has_folder_filter) {
                            line();
                            if (selected_button("x###clear-folder-filter", false, clear_w, true, ctrl_space.frame_height)) r.folder_filter[0] = '\0';
                        }
                        const auto all_count = std::to_string(r.folder_tree.Total());
                        const std::array all_args{std::string_view(all_count)};
                        const auto all_label = c.localizer.Format("browser.all_folders_count","All folders ({0})",all_args);
                        if (selected_button(all_label+"###folder-all", s.category < 8 && s.folder.empty())) select_folder({});
                        const bool flat_search = r.folder_filter[0] != '\0';
                        for (const auto& row : r.folder_rows) {
                            const auto row_space = Layout(ui);
                            const float indent = flat_search ? 0.0f : static_cast<float>(std::min(row.depth, 5)) * 10.0f;
                            const float toggle_w = flat_search ? 0.0f : row_space.frame_height;
                            if (indent > 0.0f) ui.set_cursor_pos_x(ui.user, row_space.cursor_x + indent);
                            if (!flat_search) {
                                if (row.has_children) {
                                    const std::string exp_label = std::string(row.expanded ? "-" : "+") + "###folder-exp-" + row.path;
                                    if (selected_button(exp_label, row.expanded, toggle_w, true, row_space.frame_height)) {
                                        if (row.expanded) r.expanded_folders.erase(row.path);
                                        else r.expanded_folders.insert(row.path);
                                        ++r.folder_tree_revision;
                                    }
                                    line();
                                } else {
                                    ui.set_cursor_pos_x(ui.user, row_space.cursor_x + indent + toggle_w + row_space.item_spacing_x);
                                }
                            }
                            const float used_w = indent + (flat_search ? 0.0f : (toggle_w + row_space.item_spacing_x));
                            const float btn_w = std::max(40.0f, row_space.available_width - used_w);
                            const auto count_str = " (" + std::to_string(row.count) + ")";
                            const float text_budget = std::max(24.0f, btn_w - 2.0f * row_space.frame_padding_x - static_cast<float>(count_str.size()) * row_space.font_size * 0.55f);
                            const std::string btn_label = FitLabel(ui, row.label, text_budget) + count_str + "###folder-" + row.path;
                            if (selected_button(btn_label, s.category < 8 && row.Matches(s.folder), btn_w, true, row_space.frame_height)) select_folder(row.path);
                            if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) hovered_tooltip = row.path;
                        }
                        if (r.folder_rows.empty()) wrapped(TextLocalized("browser.folders_empty","No matching folders"));
                    }
                    ui.separator(ui.user); text(TextLocalized("browser.quick_shapes","Quick shapes"));
                    const auto shape = [&](const char* key,const char* fallback,const char* path) {
                        if (selected_button(c.localizer.Text(key,fallback),s.asset == path,-1.0f)) { choose(Asset{path}); changed = true; }
                    };
                    if (TablePanel shapes{ui,"quick-shapes-grid",2}; shapes.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        shape("primitive.cube","Cube","/Engine/BasicShapes/Cube.Cube");
                        ui.table_next_column(ui.user);
                        shape("primitive.sphere","Sphere","/Engine/BasicShapes/Sphere.Sphere");
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        shape("primitive.cylinder","Cylinder","/Engine/BasicShapes/Cylinder.Cylinder");
                        ui.table_next_column(ui.user);
                        shape("primitive.cone","Cone","/Engine/BasicShapes/Cone.Cone");
                    }
                }
            }
            line();
            {
                ChildPanel assets{ui,"asset-cards",middle_width,pane_height};
                if (assets.visible) {
                    if (!view->ready) wrapped(view->status);
                    if (!view->catalog_error.empty()) wrapped(view->catalog_error);
                    if (r.filtered_catalog != view->catalog || r.filtered_text != s.filter || r.filtered_folder != s.folder ||
                        r.filtered_category != s.category || r.filtered_built_revision != r.filtered_revision) {
                        r.filtered_catalog = view->catalog; r.filtered_text = s.filter; r.filtered_folder = s.folder;
                        r.filtered_category = s.category; r.filtered_built_revision = r.filtered_revision; r.filtered.clear();
                        const AssetFilter filter(s.filter);
                        const auto& catalog = *view->catalog;
                        if (s.category == 8 || s.category == 9) {
                            // Catalog is sorted by path; binary search each favorite/recent path directly.
                            const auto& source = s.category == 8 ? s.favorites : s.recent_assets;
                            r.filtered.reserve(source.size());
                            for (const auto& path : source) {
                                const auto it = std::lower_bound(catalog.begin(), catalog.end(), path,
                                    [](const Asset& a, const std::string& p) { return a.path < p; });
                                if (it == catalog.end() || it->path != path) continue;
                                if (filter.Match(*it)) r.filtered.push_back(static_cast<std::size_t>(it - catalog.begin()));
                            }
                        } else if (!s.folder.empty()) {
                            // Catalog is sorted by path; assets with prefix s.folder form one contiguous range.
                            const auto begin_it = std::lower_bound(catalog.begin(), catalog.end(), s.folder,
                                [](const Asset& a, const std::string& prefix) { return a.path < prefix; });
                            for (auto it = begin_it; it != catalog.end(); ++it) {
                                if (!it->path.starts_with(s.folder)) break;
                                if (s.category && static_cast<std::uint32_t>(it->name.category) != s.category) continue;
                                if (filter.Match(*it)) r.filtered.push_back(static_cast<std::size_t>(it - catalog.begin()));
                            }
                        } else {
                            for (std::size_t i = 0; i < catalog.size(); ++i) {
                                const auto& asset = catalog[i];
                                if (s.category && static_cast<std::uint32_t>(asset.name.category) != s.category) continue;
                                if (filter.Match(asset)) r.filtered.push_back(i);
                            }
                        }
                    }
                    const auto count = std::to_string(r.filtered.size()); const std::array args{std::string_view(count)};
                    text(c.localizer.Format("browser.results","{0} matching assets",args));
                    if (s.category < 8 && !s.folder.empty()) {
                        const auto crumbs = FolderBreadcrumbs(s.folder);
                        const auto bar_space = Layout(ui);
                        const auto measure_btn = [&](std::string_view label) {
                            float tw{}, th{};
                            if (ui.overlay_measure_text) ui.overlay_measure_text(ui.user, StringView(label), 0, &tw, &th);
                            else tw = static_cast<float>(label.size()) * bar_space.font_size * 0.55f;
                            return tw + 2.0f * bar_space.frame_padding_x + 8.0f;
                        };
                        float row_used = 0.0f;
                        const auto place_inline = [&](float item_w) {
                            if (row_used > 0.0f && row_used + bar_space.item_spacing_x + item_w <= bar_space.available_width) {
                                line();
                                row_used += bar_space.item_spacing_x + item_w;
                            } else {
                                row_used = item_w;
                            }
                        };
                        const auto all_crumb = TextLocalized("browser.breadcrumb_all","All");
                        const float all_w = measure_btn(all_crumb);
                        place_inline(all_w);
                        if (selected_button(all_crumb+"###crumb-all", false, all_w, true, bar_space.frame_height)) select_folder({});
                        for (std::size_t ci = 0; ci < crumbs.size(); ++ci) {
                            const auto& crumb = crumbs[ci];
                            const std::string seg = "/" + crumb.name;
                            const float seg_w = measure_btn(seg);
                            place_inline(seg_w);
                            const bool active = ci + 1 == crumbs.size();
                            if (selected_button(seg+"###crumb-"+crumb.path, active, seg_w, true, bar_space.frame_height)) select_folder(crumb.path);
                            if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) hovered_tooltip = crumb.path;
                        }
                        const bool folder_starred = std::find(s.favorite_folders.begin(), s.favorite_folders.end(), s.folder) != s.favorite_folders.end();
                        const auto star_label = folder_starred
                            ? TextLocalized("browser.favorited_folder","Bookmarked")
                            : TextLocalized("browser.favorite_folder","Bookmark");
                        const float star_w = measure_btn(star_label);
                        place_inline(star_w);
                        if (selected_button(star_label+"###crumb-star", folder_starred, star_w, true, bar_space.frame_height)) {
                            if (ToggleFavoriteFolder(s, s.folder)) changed = true;
                        }
                        const float clear_w = measure_btn("x");
                        place_inline(clear_w);
                        if (selected_button("x###crumb-clear", false, clear_w, true, bar_space.frame_height)) select_folder({});
                    }
                    const auto space = Layout(ui);
                    const auto grid_height = space.available_height-space.frame_height-2*space.item_spacing_y;
                    const auto row_spacing = space.item_spacing_y+space.frame_height+2*space.cell_padding_y;
                    const auto preferred_width = std::clamp(grid_height-row_spacing,64.0f,160.0f);
                    const auto columns = std::max(1,static_cast<int>(space.available_width/(preferred_width+2*space.cell_padding_x)));
                    const auto cell_width = std::min(220.0f,space.available_width/columns-2*space.cell_padding_x);
                    const auto rows = std::max(1,static_cast<int>(std::ceil(grid_height/(cell_width+row_spacing))));
                    // Fit complete rows, including captions; a nearly fitting row
                    // shrinks its thumbnails instead of leaving a large empty band.
                    const auto card_width = std::floor(std::max(1.0f,std::min(cell_width,grid_height/rows-row_spacing)));
                    const auto page_size = static_cast<std::size_t>(columns*rows);
                    if (r.catalog_page_size != page_size) {
                        r.catalog_page = r.catalog_page*r.catalog_page_size/page_size;
                        r.catalog_page_size = page_size;
                    }
                    if (!r.pending_locate_asset.empty()) {
                        if (s.category < 8) {
                            const auto it = std::lower_bound(r.filtered.begin(), r.filtered.end(), r.pending_locate_asset,
                                [&](std::size_t idx, const std::string& path) { return (*view->catalog)[idx].path < path; });
                            if (it != r.filtered.end() && (*view->catalog)[*it].path == r.pending_locate_asset) {
                                r.catalog_page = static_cast<std::size_t>(it - r.filtered.begin()) / page_size;
                            }
                        } else {
                            for (std::size_t idx = 0; idx < r.filtered.size(); ++idx) {
                                if ((*view->catalog)[r.filtered[idx]].path == r.pending_locate_asset) {
                                    r.catalog_page = idx / page_size;
                                    break;
                                }
                            }
                        }
                        r.pending_locate_asset.clear();
                    }
                    const auto pages = (r.filtered.size()+page_size-1)/page_size;
                    if (r.catalog_page >= pages) r.catalog_page = pages ? pages-1 : 0;
                    if (button(TextLocalized("action.previous","Previous"),r.catalog_page > 0)) --r.catalog_page;
                    line();
                    if (button(TextLocalized("action.next","Next"),r.catalog_page+1 < pages)) ++r.catalog_page;
                    line();
                    const auto current = std::to_string(pages ? r.catalog_page+1 : 0), total = std::to_string(pages);
                    const std::array page_args{std::string_view(current),std::string_view(total)};
                    text(c.localizer.Format("text.page","Page {0} / {1}",page_args));
                    ChildPanel grid{ui,"asset-grid-rows",0,-space.item_spacing_y};
                    if (grid.visible && ui.begin_table(ui.user,StringView("asset-grid"),columns,0,0,0)) {
                        struct EndTable { const AnomalyUiServiceV1& ui; ~EndTable() { ui.end_table(ui.user); } } end{ui};
                        for (std::size_t i = r.catalog_page*page_size; i < r.filtered.size() && i < (r.catalog_page+1)*page_size; ++i) {
                            if ((i-r.catalog_page*page_size)%static_cast<std::size_t>(columns) == 0) ui.table_next_row(ui.user);
                            ui.table_next_column(ui.user);
                            const auto cell = Layout(ui);
                            ui.set_cursor_pos_x(ui.user,cell.cursor_x+(cell.available_width-card_width)/2);
                            const auto& asset = (*view->catalog)[r.filtered[i]];
                            auto& image = r.textures.Need(asset.path);
                            const bool drawn = r.textures.Draw(image,card_width,c.localizer);
                            bool clicked{};
                            if (drawn && ui.struct_size >= offsetof(AnomalyUiServiceV1,button_over_last_item)+sizeof(ui.button_over_last_item) && ui.button_over_last_item)
                                clicked = ui.button_over_last_item(ui.user,StringView("asset-preview-"+asset.path)) != 0;
                            if (!drawn) {
                                const bool loading = r.textures.Available() && view->ready && image.error.empty();
                                const auto card_label = (loading ? (image.active ? TextLocalized("browser.thumbnail_loading","Loading") : TextLocalized("browser.thumbnail_queued","Queued")) : TextLocalized("browser.thumbnail_failed","No preview"))+"###asset-preview-"+asset.path;
                                clicked = selected_button(card_label,false,card_width,true,card_width);
                            }
                            const bool thumb_hovered = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED);
                            if (thumb_hovered) hovered_tooltip = std::string(CatalogNames::ShortName(asset.path));
                            if (thumb_hovered && r.left_pressed) {
                                if (r.brush_mode) ExitBrushMode(c);
                                choose(asset); changed = true; r.dragging_asset = asset.path;
                                r.dragging_start = {r.input.mouse_x,r.input.mouse_y}; r.dragging_live = false;
                                r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1; r.dragging_wheel_sequence = r.input.sequence;
                            }
                            if (clicked) { choose(asset); changed = true; }
                            ui.set_cursor_pos_x(ui.user,cell.cursor_x+(cell.available_width-card_width)/2);
                            const auto caption = FitLabel(ui,asset.name.label,card_width-2*space.frame_padding_x);
                            if (selected_button(caption+"###asset-name-"+asset.path,s.asset == asset.path,card_width,true,space.frame_height)) { choose(asset); changed = true; }
                            const bool name_hovered = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED);
                            if (name_hovered) hovered_tooltip = std::string(CatalogNames::ShortName(asset.path));
                            if (name_hovered && r.left_pressed) {
                                if (r.brush_mode) ExitBrushMode(c);
                                choose(asset); changed = true; r.dragging_asset = asset.path;
                                r.dragging_start = {r.input.mouse_x,r.input.mouse_y}; r.dragging_live = false;
                                r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1; r.dragging_wheel_sequence = r.input.sequence;
                            }
                        }
                    }
                    if (r.filtered.empty()) wrapped(TextLocalized("browser.empty","No matching models. Change the filter or refresh the asset catalog."));
                }
            }
            line();
            {
                ChildPanel inspector{ui,"asset-inspector",inspector_width,pane_height};
                if (inspector.visible) {
                    const auto name = c.names->Name(s.asset);
                    wrapped(name.label);
                    const auto short_name = CatalogNames::ShortName(s.asset);
                    if (!short_name.empty() && short_name != name.label) wrapped(std::string(short_name));
                    const auto now = GetTickCount64();
                    auto& detail = r.textures.Detail(s.asset,s.preview_yaw,s.preview_elevation,s.preview_zoom,now >= r.next_viewer_capture,r.catalog_custom_data);
                    if (now >= r.next_viewer_capture) r.next_viewer_capture = now+33;
                    const auto preview_space = Layout(ui);
                    const float max_preview_height = std::max(120.0f, preview_space.available_height * 0.48f);
                    const auto detail_size = std::min(preview_space.available_width, max_preview_height);
                    if (detail_size < preview_space.available_width) {
                        ui.set_cursor_pos_x(ui.user, preview_space.cursor_x + (preview_space.available_width - detail_size) / 2);
                    }
                    const bool drawn = r.textures.Draw(detail,detail_size,c.localizer);
                    if (drawn && ui.struct_size >= offsetof(AnomalyUiServiceV1,button_over_last_item)+sizeof(ui.button_over_last_item) && ui.button_over_last_item)
                        static_cast<void>(ui.button_over_last_item(ui.user,StringView("detail-preview")));
                    const bool hovered = drawn && ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED);
                    if (!drawn) selected_button(((r.textures.Available() && view->ready && detail.error.empty()) ? TextLocalized("browser.rendering","Rendering model...") : TextLocalized("browser.preview_failed","Preview unavailable"))+"###detail-preview",false,detail_size,false,detail_size);
                    if (!r.textures.Available()) wrapped(TextLocalized("error.preview_host","GPU preview support requires the updated Host. Restart the game after updating the runtime."));
                    else if (!detail.error.empty()) wrapped(detail.error);
                    if (drawn && !r.preview_reported && c.core && c.core->log) {
                        r.preview_reported = true;
                        const auto size = std::to_string(PreviewSize); const std::array preview_args{std::string_view(size),std::string_view(size)};
                        c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_INFO,StringView("CreativeMode: "+c.localizer.Format("status.preview_rendered","Native model preview rendered ({0} x {1})",preview_args)));
                    }
                    const bool right = (r.input.mouse_buttons&2) != 0;
                    const editor::Point mouse{r.input.mouse_x,r.input.mouse_y};
                    if (hovered && right && !r.orbit_dragging) { r.orbit_dragging = true; r.orbit_mouse = mouse; }
                    if (r.orbit_dragging && right) {
                        const auto dx = mouse[0]-r.orbit_mouse[0],dy = mouse[1]-r.orbit_mouse[1]; r.orbit_mouse = mouse;
                        if (dx != 0 || dy != 0) { s.preview_yaw = std::remainder(s.preview_yaw+dx*0.6,360); s.preview_elevation = std::clamp(s.preview_elevation+dy*0.4,-85.0,85.0); changed = true; }
                    } else if (!right) r.orbit_dragging = false;
                    if (r.orbit_dragging) r.textures.Interacting();
                    if (hovered && r.input.sequence != r.viewer_input_sequence && r.input.mouse_wheel) {
                        s.preview_zoom = std::clamp(s.preview_zoom*std::pow(0.9,r.input.mouse_wheel/120.0),0.25,4.0); changed = true;
                    }
                    r.viewer_input_sequence = r.input.sequence;
                    wrapped(TextLocalized("browser.orbit_help","Right drag: rotate · Wheel: zoom"));
                    ChildPanel controls{ui,"asset-inspector-controls",0,-preview_space.item_spacing_y};
                    if (controls.visible) {
                        const auto control_width = Layout(ui).available_width;
                        if (selected_button(TextLocalized("browser.start_placement","Place"),false,control_width,view->ready && view->camera_valid && view->items.size() < s.object_limit && Valid(s))) {
                            if (r.brush_mode) ExitBrushMode(c);
                            if (RecordRecentAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                            send(Action::preview);
                        }
                        if (selected_button(TextLocalized("browser.brush_place","Brush placement"), r.brush_mode, control_width, view->ready && !view->blueprint_preview && AssetPath(s.asset) && Valid(s))) {
                            if (r.brush_mode) ExitBrushMode(c);
                            else EnterBrushMode(c);
                        }
                        changed |= check(TextLocalized("browser.brush_random_yaw","Random yaw"), s.brush_random_yaw);
                        changed |= check(TextLocalized("browser.brush_random_scale","Random scale"), s.brush_random_scale);
                        if (selected_button(TextLocalized("terrain.mode","Terrain brush"),r.terrain_mode,control_width,
                            r.terrain_mode || (view->ready && !view->restoring && !view->has_preview && !r.drag.Active())))
                            changed |= ToggleTerrainMode(c);
                        const bool favorited = std::find(s.favorites.begin(), s.favorites.end(), s.asset) != s.favorites.end();
                        if (selected_button(favorited ? TextLocalized("browser.favorited","Favorited") : TextLocalized("browser.favorite","Add to favorites"), favorited, control_width, AssetPath(s.asset))) {
                            if (ToggleFavoriteAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                        }
                        if (selected_button(TextLocalized("browser.open_folder","Open containing folder"), false, control_width, !AssetFolder(s.asset).empty())) {
                            changed |= OpenAssetFolder(c, s.asset, r.catalog_custom_data);
                        }
                        if (selected_button(TextLocalized("editor.show_tools","Controls"),false,control_width)) ShowEditorToolbar(c);
                        if (selected_button(TextLocalized("editor.free_cam","Free cam"), r.free_cam_active, control_width, view->ready && (r.free_cam_active || view->camera_valid))) {
                            if (r.free_cam_active) ExitFreeCam(c);
                            else EnterFreeCam(c);
                        }
                        if (selected_button(TextLocalized("browser.reset_view","Reset preview view"),false,control_width)) { s.preview_yaw = 35; s.preview_elevation = 20; s.preview_zoom = 1; r.next_viewer_capture = 0; changed = true; }
                        if (selected_button(TextLocalized("browser.render_again","Refresh images"),false,control_width,r.textures.Available())) r.textures.Refresh();
                        changed |= check(TextLocalized("label.collision","Enable collision"),s.collision);
                        ui.separator(ui.user);
                        {
                            const auto sync_live_preview = [&](std::uint64_t gesture = 0) {
                                r.next_viewer_capture = 0;
                                if (view->preview && view->preview->item.asset == s.asset) {
                                    Command cmd{Action::set_preview_custom_data, view->world, s};
                                    cmd.custom_data = r.catalog_custom_data;
                                    cmd.color_gesture = gesture;
                                    Request(c, std::move(cmd));
                                }
                            };
                            draw_colors("catalog-"+s.asset,r.variant_picker_open,r.catalog_slot_page,
                                r.catalog_custom_data,nullptr,MaxCustomDataFloats,false,view->ready && AssetPath(s.asset),
                                !r.catalog_custom_data.empty(),TextLocalized("variant.reset","Reset all slots"),
                                [&](int index,float value,bool reset,std::uint64_t gesture) {
                                    if (index < 0) r.catalog_custom_data.clear();
                                    else SetColorSlot(r.catalog_custom_data,index,reset ? 0.0f : value);
                                    sync_live_preview(gesture);
                                });
                        }
                        ui.separator(ui.user);
                        changed |= check(TextLocalized("browser.details","Fine adjustment"),s.fine_tune);
                        if (s.fine_tune) {
                            wrapped(TextLocalized("label.asset","Mesh asset path"));
                            if (set_width) set_width(ui.user,-1);
                            if (ui.input_text(ui.user,StringView("##mesh-asset-path"),r.asset,sizeof(r.asset),0) && AssetPath(r.asset)) { s.asset = r.asset; changed = true; }
                            changed |= number(TextLocalized("label.distance","View distance (cm)"),s.distance,50);
                            changed |= number(TextLocalized("label.height","Vertical offset (cm)"),s.height,10);
                            changed |= number(TextLocalized("label.pitch","Pitch (degrees)"),s.rotation[0],s.angle_step);
                            changed |= number(TextLocalized("label.yaw","Yaw (degrees)"),s.rotation[1],s.angle_step);
                            changed |= number(TextLocalized("label.roll","Roll (degrees)"),s.rotation[2],s.angle_step);
                            auto scale = view->preview ? view->preview->item.pose.scale : s.scale;
                            bool scale_changed = uniform_scale(scale);
                            scale_changed |= number(TextLocalized("label.scale_x","Scale X"),scale[0],0.1);
                            scale_changed |= number(TextLocalized("label.scale_y","Scale Y"),scale[1],0.1);
                            scale_changed |= number(TextLocalized("label.scale_z","Scale Z"),scale[2],0.1);
                            if (scale_changed) {
                                s.scale = scale; changed = true;
                                if (view->preview) {
                                    s.follow_player = false;
                                    auto pose = view->preview->item.pose; pose.scale = scale;
                                    if (pose.Valid()) c.drag_intent.store(std::make_shared<const editor::TransformIntent>(editor::TransformIntent{view->world,0,true,pose}));
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    {
        const auto label = TextLocalized("tab.edit","Edit placements");
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,0,1) != 0};
        if (tab.open) {
            PagePanel content{ui,"scene-content",1040};
            if (!content.visible) return;
            const auto area = Layout(ui);
            const bool compact = area.available_width < 800;
            const auto list_width = std::min(440.0f,(area.available_width-area.item_spacing_x)*0.45f);
            const int action_columns = area.available_width >= 640 ? 7 : 4;
            if (TablePanel table{ui,"scene-actions",action_columns}; table.visible) {
                ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("scene.pick","Pick"),false,-1,view->ready && !view->history_busy)) send(Action::select_aim);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("scene.select_all","All"),false,-1,view->ready && !view->history_busy && !view->items.empty() && !view->has_preview)) send(Action::select_all);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("selection.paste","Paste"),false,-1,view->ready && view->clipboard_count && !view->restoring)) send(Action::paste);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("history.undo","Undo"),false,-1,view->ready && view->can_undo && !view->history_busy)) send(Action::undo);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("history.redo","Redo"),false,-1,view->ready && view->can_redo && !view->history_busy)) send(Action::redo);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("scene.unhide_all","Show all"),false,-1,view->ready && !view->history_busy && view->hidden_ids && !view->hidden_ids->empty())) send(Action::unhide_all);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("scene.clear","Clear"),false,-1,view->ready && !view->history_busy && (!view->items.empty() || view->has_preview))) send(Action::clear);

            }
            if (compact) {
                if (selected_button(TextLocalized("scene.list_view","Objects"),!r.scene_properties,0)) r.scene_properties = false;
                line(); if (selected_button(TextLocalized("scene.properties","Properties"),r.scene_properties,0)) r.scene_properties = true;
            }
            const float feedback_reserve = area.frame_height + area.item_spacing_y * 2.0f;
            const LiveItem* selected = (view->focused_item && view->focused_item->id == r.selected) ? &*view->focused_item : nullptr;
            if (!selected && r.selected) {
                for (const auto& item : view->items) if (item.id == r.selected) { selected = &item; break; }
            }
            std::vector<const NativeEdit*> selected_natives;
            std::size_t native_modified_count{};
            if (view->native_edits) {
                for (const auto& edit : *view->native_edits) {
                    if (Contains(view->selected_native_ids, edit.id)) selected_natives.push_back(&edit);
                    if (IsNativeModified(edit)) ++native_modified_count;
                }
            }
            const NativeEdit* selected_native = selected_natives.size() == 1 ? selected_natives.front() : nullptr;
            const std::uint32_t native_single_group = view->native_edits ? NativeSelectionSingleGroup(*view->native_edits, view->selected_native_ids) : 0u;
            const bool native_any_group = view->native_edits && NativeSelectionHasAnyGroup(*view->native_edits, view->selected_native_ids);
            if (!compact || !r.scene_properties) {
                const auto remaining = Layout(ui);
                const auto pane_width = compact ? std::min(440.0f,remaining.available_width) : list_width;
                if (compact) ui.set_cursor_pos_x(ui.user,remaining.cursor_x+(remaining.available_width-pane_width)/2);
                ChildPanel list{ui,"scene-list-pane",pane_width,-feedback_reserve};
                if (list.visible) {
                    if (view->native_edits && !view->native_edits->empty()) {
                        auto& filters = s.native_filters;
                        const auto& edits = *view->native_edits;
                        const auto matches = std::count_if(edits.begin(), edits.end(), [&](const NativeEdit& edit) {
                            return MatchesNativeFilters(edit, filters);
                        });
                        const auto nat_count_str = (filters.Active() ? std::to_string(matches) + "/" : std::string{}) +
                            std::to_string(edits.size());
                        const std::array nat_args{std::string_view(nat_count_str)};
                        text(c.localizer.Format("native.list_header","Native scene edits ({0})",nat_args));
                        if (filters.Active()) {
                            line();
                            if (button(TextLocalized("native.filter_clear", "Clear filters") + "###native-filter-clear")) {
                                filters = {};
                                changed = true;
                            }
                        } else if (native_modified_count > 0) {
                            line();
                            if (button(TextLocalized("native.restore_all","Restore all") + "###scene-nat-restore-all", view->ready)) {
                                Request(c, {Action::restore_all_native, view->world, s});
                            }
                        }
                        if (TablePanel types{ui,"native-types",2}; types.visible) {
                            for (const auto kind : {NativeKind::static_mesh, NativeKind::ism_instance,
                                                   NativeKind::fastgeo_static_mesh, NativeKind::fastgeo_ism_instance}) {
                                if (!IsIsmNative(kind)) ui.table_next_row(ui.user);
                                ui.table_next_column(ui.user);
                                const bool active = filters.kind == kind;
                                if (selected_button(NativeTypeLabel(c.localizer, kind) + "###native-kind-" +
                                        std::to_string(static_cast<int>(kind)), active)) {
                                    if (active) filters.kind.reset();
                                    else filters.kind = kind;
                                    changed = true;
                                }
                            }
                        }
                        if (TablePanel flags{ui,"native-filters",3}; flags.visible) {
                            ui.table_next_row(ui.user);
                            const auto toggle = [&](const std::string& label, bool& flag) {
                                ui.table_next_column(ui.user);
                                if (selected_button(label, flag)) {
                                    flag = !flag;
                                    changed = true;
                                }
                            };
                            toggle(TextLocalized("native.modified", "Modified") + "###nat-modified", filters.modified);
                            toggle(TextLocalized("scene.filter_hidden", "Hidden") + "###nat-hidden", filters.hidden);
                            toggle(TextLocalized("native.colorable", "Colorable") + "###nat-color", filters.colorable);
                        }
                        struct NativeDisplayRow {
                            std::uint32_t group{};
                            bool member{};
                            std::size_t count{};
                            std::size_t edit_index{};
                            bool all_selected{};
                        };
                        std::vector<NativeDisplayRow> nat_display;
                        {
                            std::unordered_set<std::uint32_t> seen_groups;
                            for (std::size_t idx = 0; idx < edits.size(); ++idx) {
                                const auto& edit = edits[idx];
                                if (filters.Active()) {
                                    // Filtered rows select individual members, never hidden matches' siblings.
                                    if (MatchesNativeFilters(edit, filters)) nat_display.push_back({0, false, 1, idx, false});
                                } else if (edit.group) {
                                    if (!seen_groups.insert(edit.group).second) continue;
                                    std::vector<std::size_t> members;
                                    bool all_sel = true;
                                    for (std::size_t j = idx; j < edits.size(); ++j) {
                                        if (edits[j].group == edit.group) {
                                            members.push_back(j);
                                            if (!Contains(view->selected_native_ids, edits[j].id)) all_sel = false;
                                        }
                                    }
                                    nat_display.push_back({edit.group, false, members.size(), idx, all_sel});
                                    if (r.expanded_native_groups.contains(edit.group)) {
                                        for (const auto m_idx : members) {
                                            nat_display.push_back({edit.group, true, 1, m_idx, false});
                                        }
                                    }
                                } else {
                                    nat_display.push_back({0, false, 1, idx, false});
                                }
                            }
                        }
                        const float nat_box_h = std::min(200.0f, static_cast<float>(std::max<std::size_t>(1, nat_display.size())) *
                            (remaining.frame_height + remaining.item_spacing_y) + remaining.item_spacing_y);
                        if (ChildPanel nat_rows{ui,"scene-native-rows",0,nat_box_h}; nat_rows.visible) {
                            if (nat_display.empty()) text(TextLocalized("native.no_match", "No matching native objects"));
                            for (const auto& nrow : nat_display) {
                                const auto& edit = edits[nrow.edit_index];
                                const auto row_space = Layout(ui);
                                if (nrow.group && !nrow.member) {
                                    const bool expanded = r.expanded_native_groups.contains(nrow.group);
                                    const std::string toggle_id = std::string(expanded ? "-" : "+") + "###nat-group-expand-" + std::to_string(nrow.group);
                                    if (selected_button(toggle_id, expanded, row_space.frame_height, true, row_space.frame_height)) {
                                        if (expanded) r.expanded_native_groups.erase(nrow.group);
                                        else r.expanded_native_groups.insert(nrow.group);
                                    }
                                    line();
                                    const float main_w = std::max(24.0f, row_space.available_width - row_space.frame_height - row_space.item_spacing_x);
                                    const auto gid = std::to_string(nrow.group);
                                    const auto cnt = std::to_string(nrow.count);
                                    const std::array gargs{std::string_view(gid), std::string_view(cnt)};
                                    const auto header_text = c.localizer.Format("native.selected_group", "Native group #{0} ({1} objects)", gargs);
                                    const auto fitted = FitLabel(ui, header_text, main_w - 2 * row_space.frame_padding_x) + "###scene-nat-grp-" + std::to_string(nrow.group);
                                    if (selected_button(fitted, nrow.all_selected, main_w, view->ready, row_space.frame_height)) {
                                        Command cmd{Action::select_native, view->world, s, edit.id};
                                        cmd.expand_group = true;
                                        if (r.input.modifiers & ANOMALY_INPUT_MODIFIER_V1_CONTROL) cmd.selection_mode = SelectionMode::toggle;
                                        Request(c, std::move(cmd));
                                    }
                                    continue;
                                }
                                float indent = 0.0f;
                                if (nrow.member) {
                                    indent = row_space.frame_height + row_space.item_spacing_x;
                                    if (ui.set_cursor_pos_x) ui.set_cursor_pos_x(ui.user, row_space.cursor_x + indent);
                                }
                                const bool modified = IsNativeModified(edit);
                                const float restore_w = modified ? std::max(56.0f, row_space.frame_height * 2.2f) : 0.0f;
                                const float main_w = std::max(24.0f, row_space.available_width - indent - (modified ? (restore_w + row_space.item_spacing_x) : 0.0f));
                                std::string nat_label = "#" + std::to_string(edit.id) + " " + NativeTypeLabel(c.localizer, edit.kind) +
                                    " · " + (AssetPath(edit.asset) ? c.names->Name(edit.asset).label : edit.actor_name);
                                if (IsIsmNative(edit.kind)) nat_label += " [#" + std::to_string(edit.instance_index) + "]";
                                if (edit.hidden) nat_label = TextLocalized("scene.hidden_tag","[Hidden]") + " " + nat_label;
                                const auto suffix = nrow.member ? ("###scene-nat-member-" + std::to_string(edit.id)) : ("###scene-nat-" + std::to_string(edit.id));
                                const auto fitted = FitLabel(ui, nat_label, main_w - 2 * row_space.frame_padding_x) + suffix;
                                const bool row_selected = Contains(view->selected_native_ids, edit.id);
                                if (selected_button(fitted, row_selected, main_w, view->ready, row_space.frame_height)) {
                                    Command cmd{Action::select_native, view->world, s, edit.id};
                                    cmd.expand_group = false;
                                    if (r.input.modifiers & ANOMALY_INPUT_MODIFIER_V1_CONTROL) cmd.selection_mode = SelectionMode::toggle;
                                    Request(c, std::move(cmd));
                                }
                                if (AssetPath(edit.asset) && ui.frame_state && (ui.frame_state(ui.user) & ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) {
                                    hovered_tooltip = std::string(CatalogNames::ShortName(edit.asset));
                                }
                                if (modified) {
                                    line();
                                    if (selected_button(TextLocalized("native.restore","Restore") + "###scene-nat-rst-" + std::to_string(edit.id), false, restore_w, view->ready, row_space.frame_height)) {
                                        Request(c, {Action::restore_native, view->world, s, edit.id});
                                    }
                                }
                            }
                        }
                        ui.separator(ui.user);
                    }
                    text(TextLocalized("scene.search","Search objects, groups, IDs or asset paths"));
                    if (set_width) set_width(ui.user,-1);
                    if (ui.input_text(ui.user,StringView("##scene-search"),r.scene_filter,sizeof(r.scene_filter),0)) {
                        s.scene_filter = r.scene_filter; r.item_page = 0; changed = true;
                    }
                    {
                        const std::size_t n_hidden = view->hidden_ids ? view->hidden_ids->size() : 0;
                        const std::size_t n_locked = view->locked_ids ? view->locked_ids->size() : 0;
                        if (TablePanel status_filters{ui,"scene-status-filters",4}; status_filters.visible) {
                            const auto filter_chip = [&](RenderState::SceneFilter kind, std::string label) {
                                if (selected_button(label + "###scene-flt-" + std::to_string(static_cast<int>(kind)), r.scene_status_filter == kind, -1)) {
                                    r.scene_status_filter = kind;
                                    r.item_page = 0;
                                }
                            };
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            filter_chip(RenderState::SceneFilter::all, TextLocalized("scene.filter_all","All"));
                            ui.table_next_column(ui.user);
                            filter_chip(RenderState::SceneFilter::hidden, TextLocalized("scene.filter_hidden","Hidden") + (n_hidden ? (" (" + std::to_string(n_hidden) + ")") : ""));
                            ui.table_next_column(ui.user);
                            filter_chip(RenderState::SceneFilter::locked, TextLocalized("scene.filter_locked","Locked") + (n_locked ? (" (" + std::to_string(n_locked) + ")") : ""));
                            ui.table_next_column(ui.user);
                            filter_chip(RenderState::SceneFilter::no_collision, TextLocalized("scene.filter_no_col","No col"));
                        }
                    }
                    UpdateSceneRows(c,*view,ui);
                    const auto space = Layout(ui);
                    const auto page_size = static_cast<std::size_t>(std::max(1.0f,std::floor((space.available_height-space.frame_height-2*space.item_spacing_y)/(space.frame_height+space.item_spacing_y))));
                    if (r.item_page_size != page_size) {
                        r.item_page = r.item_page*r.item_page_size/page_size;
                        r.item_page_size = page_size;
                    }
                    if (r.scene_focus != view->focus) {
                        r.scene_focus = view->focus;
                        if (selected) for (std::size_t i = 0; i < r.scene_matches.size(); ++i) {
                            const auto& entry = view->items[r.scene_rows[r.scene_matches[i]].index];
                            if (entry.id == selected->id || (selected->item.group && entry.item.group == selected->item.group)) { r.item_page = i/page_size; break; }
                        }
                    }
                    const auto pages = (r.scene_matches.size()+page_size-1)/page_size;
                    r.item_page = std::min(r.item_page,pages ? pages-1 : 0);
                    const auto matches = std::to_string(r.scene_matches.size());
                    const auto current = std::to_string(pages ? r.item_page+1 : 0),total = std::to_string(pages);
                    const std::array args{std::string_view(current),std::string_view(total),std::string_view(matches)};
                    if (selected_button(TextLocalized("scene.previous","Prev"),false,space.frame_height*2,r.item_page > 0)) --r.item_page;
                    line(); if (selected_button(TextLocalized("scene.next","Next"),false,space.frame_height*2,r.item_page+1 < pages)) ++r.item_page;
                    line(); text(c.localizer.Format("scene.page_compact","{0} / {1} · {2} entries",args));
                    ChildPanel rows{ui,"scene-page-rows",0,-space.item_spacing_y};
                    if (rows.visible) {
                        if (r.scene_matches.empty()) text(TextLocalized("scene.empty","No matching objects"));
                        const auto page_lock_tag = c.localizer.Text("scene.locked_tag","[Locked]");
                        const auto page_hide_tag = c.localizer.Text("scene.hidden_tag","[Hidden]");
                        for (std::size_t i = r.item_page*page_size; i < std::min(r.scene_matches.size(),(r.item_page+1)*page_size); ++i) {
                            const auto& row = r.scene_rows[r.scene_matches[i]]; const auto& item = view->items[row.index];
                            const auto row_space = Layout(ui);
                            float button_width = row_space.available_width;
                            if (row.group && !row.member) {
                                const bool expanded = r.expanded_groups.contains(row.group);
                                const std::string toggle_id = std::string(expanded ? "-" : "+") + "###group-expand-" + std::to_string(row.group);
                                if (selected_button(toggle_id, expanded, row_space.frame_height, true, row_space.frame_height)) {
                                    if (expanded) r.expanded_groups.erase(row.group);
                                    else r.expanded_groups.insert(row.group);
                                    ++r.scene_expanded_revision;
                                }
                                line();
                                button_width = std::max(24.0f, row_space.available_width - row_space.frame_height - row_space.item_spacing_x);
                            } else if (row.member) {
                                const float indent = row_space.frame_height + row_space.item_spacing_x;
                                if (ui.set_cursor_pos_x) ui.set_cursor_pos_x(ui.user, row_space.cursor_x + indent);
                                button_width = std::max(24.0f, row_space.available_width - indent);
                            }
                            const auto suffix = row.member ? ("###scene-member-" + std::to_string(item.id)) : ("###scene-object-" + std::to_string(item.id));
                            const auto row_text = FormatSceneRowLabel(c, *view, row, page_lock_tag, page_hide_tag);
                            const auto row_label = FitLabel(ui, row_text, button_width-2*row_space.frame_padding_x)+suffix;
                            bool row_selected{};
                            if (row.group && !row.member) {
                                if (view->selection_summary) {
                                    const auto it = view->selection_summary->group_counts.find(row.group);
                                    row_selected = it != view->selection_summary->group_counts.end() && it->second == row.count;
                                }
                            } else {
                                row_selected = view->selected_set && view->selected_set->contains(item.id);
                            }
                            if (selected_button(row_label,row_selected,button_width,!view->history_busy,row_space.frame_height)) {
                                select_item(item);
                                Command cmd{Action::select_item,view->world,s,item.id,r.pose,r.collision};
                                cmd.expand_group = !row.member;
                                if (r.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) cmd.selection_mode = SelectionMode::toggle;
                                Request(c,std::move(cmd));
                                selected = &item;
                            }
                            if ((!row.group || row.member) && ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) {
                                hovered_tooltip = std::string(CatalogNames::ShortName(item.item.asset));
                            }
                        }
                    }
                }
            }
            if (!compact) line();
            if (!compact || r.scene_properties) {
                ChildPanel properties{ui,"placement-properties",0,-feedback_reserve};
                if (properties.visible && selected) {
                    const auto count = std::max(std::size_t{1},view->selected_ids.size());
                    const auto& info = view->selection_info;
                    wrapped(SelectionLabel(c.localizer,info,*view->group_names));
                    if (info.single_group) {
                        if (r.naming_group != info.single_group || r.naming_revision != view->edit_revision) {
                            r.naming_group = info.single_group; r.naming_revision = view->edit_revision;
                            std::fill(std::begin(r.group_name),std::end(r.group_name),'\0');
                            if (const auto name = view->group_names->find(info.single_group); name != view->group_names->end()) std::copy(name->second.begin(),name->second.end(),r.group_name);
                        }
                        text(TextLocalized("selection.group_name","Group name"));
                        if (set_width) set_width(ui.user,-100);
                        ui.input_text(ui.user,StringView("##group-name"),r.group_name,sizeof(r.group_name),0); line();
                        if (button(TextLocalized("selection.rename","Rename"),view->ready && !view->restoring && r.group_name[0],90)) {
                            Command rename{Action::rename_group,view->world,s}; rename.group_name = r.group_name; Request(c,std::move(rename));
                        }
                    }
                    if (count == 1) {
                        const auto selected_name = c.names->Name(selected->item.asset);
                        wrapped(selected_name.label);
                        const auto short_name = CatalogNames::ShortName(selected->item.asset);
                        if (!short_name.empty() && short_name != selected_name.label) wrapped(std::string(short_name));
                        auto& thumb = r.textures.Need(selected->item.asset);
                        const float thumb_size = std::min(128.0f, Layout(ui).available_width);
                        static_cast<void>(r.textures.Draw(thumb, thumb_size, c.localizer));
                    }
                    if (!view->selection_ready) text(TextLocalized("selection.preparing","Preparing selection"));
                    const auto& sel_sum = *view->selection_summary;
                    const bool any_locked = sel_sum.any_locked;
                    const bool any_hidden = sel_sum.any_hidden;
                    const bool editable = view->ready && !view->has_preview && !view->restoring;
                    const bool can_replace = editable && !any_locked && !view->selected_ids.empty() && AssetPath(s.asset) &&
                        (sel_sum.multiple_assets || (!sel_sum.uniform_asset.empty() && sel_sum.uniform_asset != s.asset));
                    if (TablePanel table{ui,"selection-actions",2}; table.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.copy","Copy"),editable,-1)) send(Action::copy);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("action.duplicate","Create duplicate"),editable && view->items.size()+count <= s.object_limit && Valid(s),-1)) send(Action::duplicate,r.selected);
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.group","Group"),editable && count > 1 && !info.single_group,-1)) send(Action::group);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.ungroup","Ungroup"),editable && info.groups,-1)) send(Action::ungroup);
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (selected_button(any_locked ? TextLocalized("selection.unlock","Unlock") : TextLocalized("selection.lock","Lock"), any_locked, -1, editable && !view->selected_ids.empty())) send(Action::toggle_lock);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("action.remove","Delete selected"),editable && !any_locked,-1)) send(Action::remove,r.selected);
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.locate_asset","Locate in catalog"),count == 1,-1)) {
                            changed |= LocateAssetInCatalog(c, selected->item.asset, selected->item.custom_data);
                        }
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.open_folder","Open folder"),count == 1 && !AssetFolder(selected->item.asset).empty(),-1)) {
                            changed |= OpenAssetFolder(c, selected->item.asset, selected->item.custom_data);
                        }
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.replace_asset","Replace mesh"),can_replace,-1)) {
                            if (RecordRecentAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                            send(Action::replace_asset,r.selected);
                        }
                        ui.table_next_column(ui.user);
                        if (selected_button(any_hidden ? TextLocalized("selection.unhide","Show") : TextLocalized("selection.hide","Hide"), any_hidden, -1, editable && !view->selected_ids.empty())) send(Action::toggle_hide);
                    }
                    if (count == 1) {
                        const std::size_t same_count = sel_sum.focused_same_asset_count;
                        const auto same_str = std::to_string(same_count);
                        const std::array same_args{std::string_view(same_str)};
                        if (button(c.localizer.Format("selection.select_same_asset","Select all same mesh ({0})",same_args), editable && same_count > 1, -1)) {
                            send(Action::select_same_asset, selected->id);
                        }
                    }
                    {
                        text(TextLocalized("selection.naturalize_title","Batch naturalize"));
                        if (TablePanel nat_table{ui,"selection-naturalize-actions",3}; nat_table.visible) {
                            const bool can_nat = editable && !any_locked && !view->selected_ids.empty();
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.naturalize_ground","Snap ground"), can_nat, -1)) send(Action::naturalize_ground);
                            ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.naturalize_yaw","Random yaw"), can_nat, -1)) send(Action::naturalize_yaw);
                            ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.naturalize_scale","Random scale"), can_nat, -1)) send(Action::naturalize_scale);
                        }
                    }
                    {
                        const std::size_t col_on = sel_sum.collision_on, col_off = sel_sum.collision_off;
                        const auto on_str = std::to_string(col_on), total_str = std::to_string(col_on + col_off);
                        const std::array col_args{std::string_view(on_str), std::string_view(total_str)};
                        text(c.localizer.Format("selection.collision_summary","Collision: {0} / {1} enabled",col_args));
                        if (TablePanel col_table{ui,"selection-collision-actions",2}; col_table.visible) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.collision_on","Enable collision"),editable && !any_locked && col_off > 0,-1)) {
                                Command cmd{Action::set_collision,view->world,s,r.selected,r.pose,true};
                                Request(c,std::move(cmd));
                            }
                            ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.collision_off","Disable collision"),editable && !any_locked && col_on > 0,-1)) {
                                Command cmd{Action::set_collision,view->world,s,r.selected,r.pose,false};
                                Request(c,std::move(cmd));
                            }
                        }
                    }
                    if (AssetPath(s.asset)) {
                        const auto target_name = c.names->Name(s.asset).label;
                        const auto target_short = CatalogNames::ShortName(s.asset);
                        const auto display = (!target_short.empty() && target_short != target_name)
                            ? (target_name + " (" + std::string(target_short) + ")") : target_name;
                        const std::array replace_args{std::string_view(display)};
                        wrapped(c.localizer.Format("selection.replace_target","Replace target: {0}",replace_args));
                    }
                    ui.separator(ui.user);
                    {
                        const bool any_sel_var = sel_sum.any_custom_data;
                        draw_colors("placed-"+std::to_string(r.selected),r.scene_variant_picker_open,r.placed_slot_page,
                            selected->item.custom_data,nullptr,MaxCustomDataFloats,count > 1,
                            editable && !any_locked && !view->selected_ids.empty(),any_sel_var || !selected->item.custom_data.empty(),
                            TextLocalized("variant.reset","Reset all slots"),
                            [&](int index,float value,bool reset,std::uint64_t gesture) {
                                request_slot(Action::set_custom_data,index,value,reset,gesture);
                            });
                    }
                    ui.separator(ui.user);
                    changed |= check(TextLocalized("browser.details","Details and fine adjustment"),s.fine_tune);
                    if (s.fine_tune) {
                        if (count == 1) {
                            wrapped(TextLocalized("label.asset","Mesh asset path"));
                            wrapped(selected->item.asset);
                        }
                        if (TablePanel table{ui,"position-fields",3}; table.visible) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.x","X (cm)"),r.pose.position[0],s.move_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.y","Y (cm)"),r.pose.position[1],s.move_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.z","Z (cm)"),r.pose.position[2],s.move_step,false);

                        }
                        if (TablePanel table{ui,"rotation-fields",3}; table.visible) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.pitch","Pitch (degrees)"),r.pose.rotation[0],s.angle_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.yaw","Yaw (degrees)"),r.pose.rotation[1],s.angle_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.roll","Roll (degrees)"),r.pose.rotation[2],s.angle_step,false);

                        }
                        uniform_scale(r.pose.scale);
                        if (count == 1) {
                            if (TablePanel table{ui,"scale-fields",3}; table.visible) {
                                ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.scale_x","Scale X"),r.pose.scale[0],0.01,false);
                                ui.table_next_column(ui.user); number(TextLocalized("label.scale_y","Scale Y"),r.pose.scale[1],0.01,false);
                                ui.table_next_column(ui.user); number(TextLocalized("label.scale_z","Scale Z"),r.pose.scale[2],0.01,false);

                            }
                            check(TextLocalized("label.collision","Enable collision"),r.collision);
                        }
                        if (button(TextLocalized("action.apply","Apply transform"),editable && !any_locked && view->selection_ready && r.pose.Valid(),-1)) send(Action::move,r.selected);
                        if (button(TextLocalized("action.snap","Snap to grid"),editable && !any_locked && view->selection_ready && r.pose.Valid() && Valid(s),-1)) {
                            Request(c,{Action::snap_selection,view->world,s});
                        }
                    }
                } else if (properties.visible && !selected_natives.empty()) {
                    const bool nat_any_visible = std::any_of(selected_natives.begin(), selected_natives.end(), [](const NativeEdit* e) { return !e->hidden; });
                    const bool nat_any_modified = std::any_of(selected_natives.begin(), selected_natives.end(), [](const NativeEdit* e) {
                        return IsNativeModified(*e);
                    });
                    const bool nat_any_cloneable = std::any_of(selected_natives.begin(), selected_natives.end(), [](const NativeEdit* e) {
                        return AssetPath(e->asset);
                    });
                    const bool can_restore_variant = std::any_of(selected_natives.begin(), selected_natives.end(), [](const NativeEdit* e) {
                        return e->custom_data != e->original_custom_data;
                    });
                    const std::uint64_t nat_head_id = selected_natives.front()->id ^ (static_cast<std::uint64_t>(selected_natives.size()) << 32);
                    if (!r.drag.Active() && (r.native_pose_revision != view->edit_revision || r.native_pose_id != nat_head_id)) {
                        r.native_pose_revision = view->edit_revision;
                        r.native_pose_id = nat_head_id;
                        if (selected_native) {
                            r.native_pose = selected_native->pose;
                        } else {
                            Vector low{1e30, 1e30, 1e30}, high{-1e30, -1e30, -1e30};
                            for (const auto* e : selected_natives) {
                                for (const auto& pt : e->corners) {
                                    for (std::size_t a = 0; a < 3; ++a) { low[a] = std::min(low[a], pt[a]); high[a] = std::max(high[a], pt[a]); }
                                }
                            }
                            r.native_pose = {};
                            for (std::size_t a = 0; a < 3; ++a) r.native_pose.position[a] = std::midpoint(low[a], high[a]);
                        }
                    }
                    if (selected_native) {
                        const std::string display = AssetPath(selected_native->asset) ? c.names->Name(selected_native->asset).label : selected_native->actor_name;
                        std::string header;
                        if (IsIsmNative(selected_native->kind)) {
                            const auto idx_str = std::to_string(selected_native->instance_index);
                            const std::array args{std::string_view(display), std::string_view(idx_str)};
                            header = c.localizer.Format("native.selected_ism", "Native: {0} [ISM #{1}]", args);
                        } else {
                            const std::array args{std::string_view(display)};
                            header = c.localizer.Format("native.selected_mesh", "Native: {0}", args);
                        }
                        if (selected_native->group) {
                            const auto gid = std::to_string(selected_native->group);
                            const std::array gargs{std::string_view(gid)};
                            header += " " + c.localizer.Format("native.group_tag", "[G{0}]", gargs);
                        }
                        wrapped(header);
                        const auto& edit = *selected_native;
                        const auto type = NativeTypeLabel(c.localizer, edit.kind);
                        const auto state = IsNativeModified(edit) ? TextLocalized("native.modified", "Modified")
                            : TextLocalized("native.unchanged", "Unmodified");
                        const auto visibility = edit.hidden ? TextLocalized("scene.filter_hidden", "Hidden")
                            : TextLocalized("native.visible", "Visible");
                        wrapped(type + " · " + state + " · " + visibility);
                        const auto yes = TextLocalized("native.yes", "Yes");
                        const auto no = TextLocalized("native.no", "No");
                        const std::array capabilities{std::string_view(edit.can_transform && !edit.hidden ? yes : no),
                            std::string_view(edit.can_transform ? yes : no), std::string_view(edit.can_color ? yes : no)};
                        wrapped(c.localizer.Format("native.capabilities", "Move: {0} · Hide/show: {1} · Color: {2}", capabilities));
                        const auto slots = edit.color_slots ? std::to_string(*edit.color_slots) : TextLocalized("native.unknown", "Unknown");
                        const std::array slot_args{std::string_view(slots)};
                        wrapped(c.localizer.Format("native.slots", "Color slots: {0}", slot_args));
                        if (AssetPath(selected_native->asset)) {
                            const auto short_name = CatalogNames::ShortName(selected_native->asset);
                            if (!short_name.empty() && short_name != display) wrapped(std::string(short_name));
                            auto& thumb = r.textures.Need(selected_native->asset);
                            const float thumb_size = std::min(128.0f, Layout(ui).available_width);
                            static_cast<void>(r.textures.Draw(thumb, thumb_size, c.localizer));
                        }
                    } else if (native_single_group) {
                        const auto gid = std::to_string(native_single_group);
                        const auto cnt = std::to_string(selected_natives.size());
                        const std::array args{std::string_view(gid), std::string_view(cnt)};
                        wrapped(c.localizer.Format("native.selected_group", "Native group #{0} ({1} objects)", args));
                    } else {
                        const auto cnt = std::to_string(selected_natives.size());
                        const std::array args{std::string_view(cnt)};
                        wrapped(c.localizer.Format("native.selected_multi", "Native: {0} selected", args));
                    }
                    if (TablePanel table{ui,"native-selection-actions",2}; table.visible) {
                        if (selected_native) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (button(TextLocalized("native.locate","Locate mesh"), AssetPath(selected_native->asset), -1)) {
                                changed |= LocateAssetInCatalog(c, selected_native->asset, selected_native->custom_data);
                            }
                            ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.open_folder","Open folder"), AssetPath(selected_native->asset) && !AssetFolder(selected_native->asset).empty(), -1)) {
                                changed |= OpenAssetFolder(c, selected_native->asset, selected_native->custom_data);
                            }
                        }
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("native.clone_to_placed","Clone as placed"), view->ready && nat_any_cloneable, -1)) {
                            Request(c, {Action::clone_native_to_placed, view->world, s});
                        }
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("editor.snap_ground","Ground"), view->ready && nat_any_visible, -1)) {
                            Request(c, {Action::snap_native_ground, view->world, s});
                        }
                        if (selected_natives.size() > 1 || native_any_group) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.group","Group"), view->ready && selected_natives.size() > 1 && !native_single_group, -1)) {
                                Request(c, {Action::group, view->world, s});
                            }
                            ui.table_next_column(ui.user);
                            if (button(TextLocalized("selection.ungroup","Ungroup"), view->ready && native_any_group, -1)) {
                                Request(c, {Action::ungroup, view->world, s});
                            }
                        }
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (selected_button(nat_any_visible ? TextLocalized("native.hide","Hide") : TextLocalized("native.show","Show"), !nat_any_visible, -1, view->ready)) {
                            Request(c, {Action::toggle_native_hide, view->world, s});
                        }
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("native.restore","Restore"), view->ready && nat_any_modified, -1)) {
                            Request(c, {Action::restore_native, view->world, s});
                        }
                        if (native_modified_count > 0) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (button(TextLocalized("native.restore_all","Restore all"), view->ready, -1)) {
                                Request(c, {Action::restore_all_native, view->world, s});
                            }
                            ui.table_next_column(ui.user);
                        }
                    }
                    {
                        const auto& lead_cd = selected_native ? selected_native->custom_data : selected_natives.front()->custom_data;
                        std::size_t slots = MaxCustomDataFloats;
                        for (const auto* edit : selected_natives) slots = std::min(slots,WritableColorSlots(*edit));
                        draw_colors("native-"+std::to_string(selected_natives.front()->id),r.native_variant_picker_open,
                            r.native_slot_page,lead_cd,selected_native,slots,selected_natives.size()>1,
                            view->ready && !view->has_preview && !view->restoring,can_restore_variant,
                            TextLocalized("native.restore_variant","Restore original colors"),
                            [&](int index,float value,bool reset,std::uint64_t gesture) {
                                request_slot(Action::set_native_custom_data,index,value,reset,gesture);
                            });
                    }
                    if (nat_any_visible) {
                        ui.separator(ui.user);
                        if (TablePanel table{ui,"native-transform",3}; table.visible) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.x","X (cm)"),r.native_pose.position[0],s.move_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.y","Y (cm)"),r.native_pose.position[1],s.move_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.z","Z (cm)"),r.native_pose.position[2],s.move_step,false);
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.pitch","Pitch (degrees)"),r.native_pose.rotation[0],s.angle_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.yaw","Yaw (degrees)"),r.native_pose.rotation[1],s.angle_step,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.roll","Roll (degrees)"),r.native_pose.rotation[2],s.angle_step,false);
                        }
                        if (selected_natives.size() > 1) {
                            uniform_scale(r.native_pose.scale);
                        } else if (TablePanel table{ui,"native-scale",3}; table.visible) {
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user); number(TextLocalized("label.scale_x","Scale X"),r.native_pose.scale[0],0.01,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.scale_y","Scale Y"),r.native_pose.scale[1],0.01,false);
                            ui.table_next_column(ui.user); number(TextLocalized("label.scale_z","Scale Z"),r.native_pose.scale[2],0.01,false);
                        }
                        if (button(TextLocalized("action.apply","Apply transform"), view->ready && !view->has_preview && !view->restoring && r.native_pose.Valid(), -1)) {
                            Command cmd{Action::move_native, view->world, s};
                            cmd.pose = r.native_pose;
                            Request(c, std::move(cmd));
                        }
                    }
                    if (selected_native) {
                        ui.separator(ui.user);
                        if (!selected_native->actor_name.empty()) wrapped(selected_native->actor_name);
                        if (AssetPath(selected_native->asset)) wrapped(selected_native->asset);
                    }
                } else if (properties.visible) text(TextLocalized("selection.none","No object selected"));
            }
            if (!view->edit_feedback.empty()) text(FitLabel(ui, view->edit_feedback, area.available_width));
        }
    }
    {
        const auto label = TextLocalized("nearby.tab","Nearby");
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,0,1) != 0};
        if (tab.open) {
            PagePanel content{ui,"nearby-content",960};
            if (content.visible) {
                const bool enabled = view->ready && !view->has_preview && !view->restoring && !view->nearby_busy;
                if (TablePanel search{ui,"nearby-search",2}; search.visible) {
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    double radius = s.nearby_radius;
                    if (number(TextLocalized("nearby.radius","Radius in meters (10–200)"),radius,10) && std::isfinite(radius)) {
                        s.nearby_radius = std::clamp(radius,10.0,200.0);
                        changed = true;
                    }
                    ui.table_next_column(ui.user);
                    text(TextLocalized("label.search","Search models"));
                    if (set_width) set_width(ui.user,-1);
                    if (ui.input_text(ui.user,StringView("##nearby-query"),r.nearby_query,sizeof(r.nearby_query),0)) {
                        s.nearby_query = r.nearby_query;
                        changed = true;
                    }
                }
                if (TablePanel types{ui,"nearby-types",5}; types.visible) {
                    ui.table_next_row(ui.user);
                    ui.table_next_column(ui.user);
                    if (selected_button(TextLocalized("scene.filter_all","All"),!s.nearby_kind)) {
                        s.nearby_kind.reset();
                        changed = true;
                    }
                    for (auto kind : {NativeKind::static_mesh,NativeKind::ism_instance,NativeKind::fastgeo_static_mesh,NativeKind::fastgeo_ism_instance}) {
                        ui.table_next_column(ui.user);
                        if (selected_button(NativeTypeLabel(c.localizer,kind),s.nearby_kind == kind)) {
                            s.nearby_kind = kind;
                            changed = true;
                        }
                    }
                }
                changed |= check(TextLocalized("nearby.color","Only colorable objects"),s.nearby_colorable);
                line();
                if (view->nearby_busy) {
                    if (button(TextLocalized("nearby.cancel","Cancel scan"))) send(Action::cancel_nearby);
                } else if (button(TextLocalized("nearby.scan","Scan nearby"),view->ready && !view->restoring && !view->blueprint_placing &&
                                  (view->player_valid || view->camera_valid))) {
                    ExitBrushMode(c);
                    send(Action::scan_nearby);
                }
                line();
                if (selected_button(TextLocalized("editor.free_cam","Free cam"), r.free_cam_active, 0,
                                    view->ready && (r.free_cam_active || view->camera_valid))) {
                    if (r.free_cam_active) ExitFreeCam(c);
                    else EnterFreeCam(c);
                }
                DrawScanProgress(c,ui,*view);
                if (view->nearby) {
                    const auto& rows = view->nearby->items;
                    if (r.nearby_page_source.lock() != view->nearby) {
                        r.nearby_page = 0;
                        r.nearby_page_source = view->nearby;
                    }
                    const auto select = [&](std::size_t first,std::size_t last,bool toggle) {
                        Command cmd{Action::select_nearby,view->world,s};
                        cmd.nearby = view->nearby;
                        cmd.selection_mode = toggle ? SelectionMode::toggle : SelectionMode::replace;
                        for (auto index = first; index < last; ++index) cmd.nearby_indices.push_back(index);
                        ExitBrushMode(c);
                        r.world_edit_mode = true;
                        if (!s.editor_enabled) { s.editor_enabled = true; changed = true; }
                        ShowEditorToolbar(c);
                        Request(c,std::move(cmd));
                    };
                    const auto pages = std::max<std::size_t>(1,(rows.size()+Limits::ScenePage-1)/Limits::ScenePage);
                    if (button(TextLocalized("scene.previous","Previous"),r.nearby_page > 0)) --r.nearby_page;
                    line();
                    if (button(TextLocalized("scene.next","Next"),r.nearby_page+1 < pages)) ++r.nearby_page;
                    const auto current = std::to_string(r.nearby_page+1), total = std::to_string(pages), count = std::to_string(rows.size());
                    const std::array args{std::string_view(current),std::string_view(total),std::string_view(count)};
                    line(); text(c.localizer.Format("scene.page_compact","{0} / {1} · {2} entries",args));
                    if (view->nearby->truncated) wrapped(TextLocalized("nearby.partial","Partial results. Narrow the radius or search by model"));
                    const auto first = r.nearby_page * Limits::ScenePage;
                    const auto last = std::min(first + Limits::ScenePage,rows.size());
                    const auto& ids = view->selected_native_ids;
                    const bool any = enabled && !ids.empty();
                    const bool visible = std::any_of(view->native_edits->begin(),view->native_edits->end(),
                        [&](const NativeEdit& e) { return !e.hidden && Contains(ids,e.id); });
                    if (TablePanel actions{ui,"nearby-actions",3}; actions.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(TextLocalized("nearby.page","Select page"),enabled && first < last,-1)) select(first,last,false);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("nearby.clear","Deselect"),any,-1)) send(Action::deselect_native);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("native.clone_to_placed","Clone as placed"),any,-1)) send(Action::clone_native_to_placed);
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (button(visible ? TextLocalized("native.hide","Hide") : TextLocalized("native.show","Show"),any,-1)) send(Action::toggle_native_hide);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.group","Group"),any && ids.size()>1,-1)) send(Action::group);
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.ungroup","Ungroup"),any && NativeSelectionHasAnyGroup(*view->native_edits,ids),-1)) send(Action::ungroup);
                    }
                    const auto selected_count = std::to_string(ids.size());
                    const std::array selected_args{std::string_view(selected_count)};
                    wrapped(c.localizer.Format("nearby.selection","{0} selected · Ctrl+click to toggle · Actions affect the whole selection",selected_args));
                    if (rows.empty()) wrapped(TextLocalized("native.no_match","No matching native objects"));
                    for (auto i = first; i < last; ++i) {
                        const auto& candidate = rows[i];
                        const auto tracked = std::find_if(view->native_edits->begin(),view->native_edits->end(),
                            [&](const auto& edit) { return SameNativeKey(edit,candidate); });
                        const auto& edit = tracked == view->native_edits->end() ? candidate : *tracked;
                        const auto distance = std::to_string(std::lround(NearbyDistance(candidate.pose.position,view->nearby->center)/100));
                        const auto model = AssetPath(edit.asset) ? c.names->Name(edit.asset).label : edit.actor_name;
                        const auto type = NativeTypeLabel(c.localizer,edit.kind);
                        const std::array row_args{std::string_view(distance),std::string_view(type),std::string_view(model)};
                        auto title = c.localizer.Format("nearby.row","{0} m · {1} · {2}",row_args);
                        if (IsIsmNative(edit.kind)) title += " #" + std::to_string(edit.instance_index);
                        if (edit.hidden) title = TextLocalized("scene.hidden_tag","[Hidden]") + " " + title;
                        if (edit.can_color) title += " · " + TextLocalized("native.colorable","Colorable");
                        const auto metrics = Layout(ui);
                        const float width = std::max(50.0f,metrics.available_width - 104.0f - metrics.item_spacing_x);
                        if (selected_button(FitLabel(ui,title,width-2*metrics.frame_padding_x)+"###nearby-item-"+std::to_string(i),
                                Contains(ids,edit.id),width,enabled))
                            select(i,i+1,(r.input.modifiers & ANOMALY_INPUT_MODIFIER_V1_CONTROL) != 0);
                        if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) hovered_tooltip = edit.asset;
                        line();
                        if (button(TextLocalized("nearby.focus","Focus")+"###nearby-focus-"+std::to_string(i),enabled && view->camera_valid,104)) {
                            select(i,i+1,false);
                            if (!r.free_cam_active) EnterFreeCam(c);
                            FreeCamFocus(r.free_cam_pose,edit.center,editor::geometry::Length(edit.extent));
                            PublishFreeCam(c);
                        }
                    }
                }
            }
        }
    }
    {
        const auto label = TextLocalized("plans.tab","Native plans");
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,0,1) != 0};
        if (tab.open) {
            PagePanel content{ui,"native-plans",760};
            if (content.visible) {
                const bool enabled = view->ready && !view->has_preview && !view->restoring && !view->nearby_busy;
                text(TextLocalized("plans.name","Plan name"));
                if (set_width) set_width(ui.user,-1);
                if (ui.input_text(ui.user,StringView("##native-plan-name"),r.plan_name,sizeof(r.plan_name),0)) r.confirm_delete.clear();
                const auto request_plan = [&](Action action,std::size_t index = 0) {
                    Command cmd{action,view->world,s,index};
                    cmd.plans = view->plans;
                    cmd.plan_name = r.plan_name;
                    Request(c,std::move(cmd));
                };
                const bool exists = std::any_of(view->plans->begin(),view->plans->end(),[&](const auto& plan) {
                    return plan.world == view->world_path && plan.name == r.plan_name;
                });
                if (button(exists ? TextLocalized("plans.overwrite","Update named plan") : TextLocalized("plans.save","Save plan"),
                           enabled && r.plan_name[0])) request_plan(Action::save_native_plan);
                line();
                if (button(TextLocalized("plans.restore","Restore original scene"),enabled && !view->native_edits->empty())) send(Action::restore_all_native);
                line();
                if (button(TextLocalized("history.undo","Undo"),enabled && view->can_undo)) send(Action::undo);
                if (view->nearby_busy && button(TextLocalized("nearby.cancel","Cancel scan"))) send(Action::cancel_nearby);
                DrawScanProgress(c,ui,*view);
                if (c.persistence.PlanError()) wrapped(TextLocalized("plans.error","Could not read or save native scene plans"));
                else if (c.persistence.PlansPending()) text(TextLocalized("plans.saving","Saving plans…"));
                ui.separator(ui.user);
                for (std::size_t i = 0; i < view->plans->size(); ++i) {
                    const auto& plan = view->plans->at(i);
                    if (plan.world != view->world_path) continue;
                    const auto count = std::to_string(plan.items.size());
                    const std::array args{std::string_view(plan.name),std::string_view(count)};
                    wrapped(c.localizer.Format("plans.row","{0} · {1} objects",args));
                    const auto suffix = std::to_string(i);
                    if (button(TextLocalized("plans.apply","Apply")+"###plan-apply-"+suffix,enabled)) request_plan(Action::apply_native_plan,i);
                    line();
                    const bool confirm = r.confirm_delete == plan.name;
                    if (button((confirm ? TextLocalized("plans.confirm","Confirm delete") : TextLocalized("plans.delete","Delete"))+"###plan-delete-"+suffix,enabled)) {
                        if (confirm) request_plan(Action::delete_native_plan,i);
                        r.confirm_delete = confirm ? std::string{} : plan.name;
                    }
                }
            }
        }
    }
    {
        const auto label = TextLocalized("blueprint.tab","Blueprints");
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,0,1) != 0};
        if (tab.open) {
            PagePanel body{ui,"blueprints-content",640};
            if (body.visible) {
                const auto file = c.blueprint_files.State();
                if (file->revision != r.seen_blueprint_revision) {
                    r.seen_blueprint_revision = file->revision;
                    const bool from_ui = r.ui_blueprint_pending;
                    r.ui_blueprint_pending = false;
                    if (from_ui && !file->path.empty() && file->blueprint) {
                        if (RecordRecentBlueprint(s, file->path)) changed = true;
                        if (!r.auto_preview_blueprint_path.empty() && r.auto_preview_blueprint_path == file->path) {
                            r.auto_preview_blueprint_path.clear();
                            const bool fits = view->items.size() + file->blueprint->items.size() <= s.object_limit;
                            const bool location = s.blueprint_relative ? view->camera_valid : (file->blueprint->world == view->world_path);
                            if (view->ready && location && !view->restoring && !view->blueprint_placing && fits && Valid(s)) {
                                if (r.brush_mode) ExitBrushMode(c);
                                if (!s.blueprint_relative && s.follow_player) { s.follow_player = false; changed = true; }
                                Command command{Action::preview_blueprint, view->world, s};
                                command.blueprint = file->blueprint;
                                command.combine = s.blueprint_combine;
                                Request(c, std::move(command));
                            }
                        }
                    } else if (!file->busy) {
                        r.auto_preview_blueprint_path.clear();
                    }
                }
                {
                    std::string current_dir;
                    try {
                        const auto p = std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(s.blueprint_file.data()), s.blueprint_file.size()));
                        if (p.is_absolute()) {
                            const auto parent = p.has_extension() ? p.parent_path() : p;
                            const auto u8 = parent.u8string();
                            current_dir.assign(reinterpret_cast<const char*>(u8.data()), u8.size());
                        }
                    } catch (...) {}
                    if (current_dir != r.last_scanned_blueprint_dir || s.recent_blueprints.size() != r.last_scanned_recent_count) {
                        r.last_scanned_blueprint_dir = current_dir;
                        r.last_scanned_recent_count = s.recent_blueprints.size();
                        c.blueprint_files.ScanDirectory(s.blueprint_file, s.recent_blueprints);
                    }
                }
                text(TextLocalized("blueprint.path","Filename or full path (.anobp)"));
                if (set_width) set_width(ui.user,-1);
                if (ui.input_text(ui.user,StringView("##blueprint-file"),r.blueprint_file,sizeof(r.blueprint_file),0)) {
                    s.blueprint_file = r.blueprint_file; changed = true;
                }
                const bool picking = c.blueprint_picker.Busy();
                const auto pick = [&](BlueprintPicker::Kind kind,const char* key,const char* fallback) {
                    const auto label = TextLocalized(key,fallback);
                    if (selected_button(label,false,-1,!file->busy && !picking)) {
                        r.blueprint_picker_error.clear();
                        c.blueprint_picker.Open(kind,s.blueprint_file,label,TextLocalized("blueprint.file_type","CreativeMode blueprint (*.anobp)"));
                    }
                };
                if (TablePanel table{ui,"blueprint-file-actions",2}; table.visible) {
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    pick(BlueprintPicker::Kind::file,"blueprint.choose_file","Choose file");
                    ui.table_next_column(ui.user); pick(BlueprintPicker::Kind::folder,"blueprint.choose_folder","Choose folder");
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    if (selected_button(TextLocalized("blueprint.import","Import"),false,-1,!file->busy && !picking && !s.blueprint_file.empty())) { r.ui_blueprint_pending = true; c.blueprint_files.Import(s.blueprint_file); }
                    ui.table_next_column(ui.user);
                    if (selected_button(TextLocalized("blueprint.export","Export placed objects"),false,-1,!file->busy && !picking && !s.blueprint_file.empty() && !view->items.empty() && !view->restoring && !view->blueprint_placing)) {
                        r.ui_blueprint_pending = true;
                        c.blueprint_files.Export(s.blueprint_file,view->scene->Materialize(),view->world_path,*view->group_names);
                    }
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    const auto sel_count = std::to_string(view->selected_ids.size());
                    const std::array sel_args{std::string_view(sel_count)};
                    const auto export_selected_label = view->selected_ids.empty()
                        ? TextLocalized("blueprint.export_selected","Export selected")
                        : c.localizer.Format("blueprint.export_selected_count","Export selected ({0})",sel_args);
                    if (selected_button(export_selected_label,false,-1,!file->busy && !picking && !s.blueprint_file.empty() && !view->selected_ids.empty() && !view->restoring && !view->blueprint_placing)) {
                        std::vector<LiveItem> chosen;
                        chosen.reserve(view->selected_ids.size());
                        if (view->selected_set) {
                            view->scene->ForEach([&](std::size_t, const LiveItem& item) {
                                if (view->selected_set->contains(item.id)) chosen.push_back(item);
                            });
                        }
                        if (!chosen.empty()) { r.ui_blueprint_pending = true; c.blueprint_files.Export(s.blueprint_file,std::move(chosen),view->world_path,*view->group_names); }
                    }
                    ui.table_next_column(ui.user);
                }
                if (!r.blueprint_picker_error.empty()) wrapped(r.blueprint_picker_error);
                const auto mode = [&](const char* key,const char* fallback,bool relative) {
                    if (selected_button(TextLocalized(key,fallback),s.blueprint_relative == relative,-1,!view->blueprint_placing)) {
                        s.blueprint_relative = relative; if (!relative) s.follow_player = false; changed = true;
                        if (view->blueprint_preview) {
                            Command cmd{Action::blueprint_mode,view->world,s}; cmd.combine = s.blueprint_combine; Request(c,std::move(cmd));
                        }
                    }
                };
                if (TablePanel table{ui,"blueprint-placement-mode",2}; table.visible) {
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    mode("blueprint.absolute","Restore original position",false);
                    ui.table_next_column(ui.user); mode("blueprint.relative","Place in front of player",true);
                }
                if (check(TextLocalized("blueprint.combine_on_import","Combine imported items into one group"), s.blueprint_combine)) {
                    changed = true;
                    if (view->blueprint_preview && !view->blueprint_placing) {
                        Command cmd{Action::blueprint_mode,view->world,s}; cmd.combine = s.blueprint_combine; Request(c,std::move(cmd));
                    }
                }
                if (number(TextLocalized("blueprint.load_speed","Blueprint loading speed (x)"),s.blueprint_load_speed,0.1)) {
                    s.blueprint_load_speed = std::isfinite(s.blueprint_load_speed) ? std::clamp(s.blueprint_load_speed,0.1,100.0) : 1.0;
                    changed = true;
                }
                wrapped(TextLocalized("blueprint.load_speed_hint","0.1x–100x, default 1x"));
                if (file->busy) text(TextLocalized("blueprint.working","Processing file"));
                else if (!file->message.empty()) wrapped(file->message);
                if (file->blueprint) {
                    if (file->path != s.blueprint_file) wrapped(file->path);
                    const auto count = std::to_string(file->blueprint->items.size()),size = std::to_string(file->file_size);
                    const std::array args{std::string_view(count),std::string_view(size)};
                    text(c.localizer.Format("blueprint.summary","{0} objects · {1} bytes",args));
                    const bool fits = view->items.size()+file->blueprint->items.size() <= s.object_limit;
                    const bool same_world = file->blueprint->world == view->world_path;
                    const bool location = s.blueprint_relative ? view->camera_valid : (same_world);
                    if (!s.blueprint_relative && !same_world) wrapped(TextLocalized("blueprint.error_world","Return to the blueprint's original world to restore its saved positions"));
                    if (TablePanel table{ui,"blueprint-preview-actions",2}; table.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (selected_button(TextLocalized("blueprint.preview","Preview blueprint"),false,-1,!file->busy && !picking && view->ready && location && !view->restoring && !view->blueprint_placing && fits && Valid(s))) {
                            if (!s.blueprint_relative && s.follow_player) { s.follow_player = false; changed = true; }
                            Command command{Action::preview_blueprint,view->world,s}; command.blueprint = file->blueprint; command.combine = s.blueprint_combine; Request(c,std::move(command));
                        }
                        ui.table_next_column(ui.user);
                        if (selected_button(TextLocalized("editor.show_tools","Controls"),false)) ShowEditorToolbar(c);
                    }
                    if (!fits) wrapped(TextLocalized("error.limit","The scene object limit has been reached"));
                }
                if (!view->blueprint_error.empty()) wrapped(view->blueprint_error);
                if (view->blueprint_preview) {
                    const auto count = std::to_string(view->blueprint_ready),total = std::to_string(view->blueprint_total);
                    const std::array args{std::string_view(count),std::string_view(total)};
                    if (view->blueprint_placing) text(c.localizer.Format("blueprint.placing","Placing {0} / {1}",args));
                    else if (view->blueprint_ready != view->blueprint_total) text(c.localizer.Format("blueprint.loading","Preparing {0} / {1}",args));
                    if (TablePanel table{ui,"blueprint-confirm-actions",2}; table.visible) {
                        ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                        if (selected_button(TextLocalized("action.place","Place here"),false,-1,view->ready && !view->blueprint_placing && view->blueprint_ready == view->blueprint_total && view->items.size()+view->blueprint_total <= s.object_limit)) send(Action::place);
                        ui.table_next_column(ui.user); if (selected_button(TextLocalized("action.cancel","Cancel preview"),false,-1,view->ready)) send(Action::cancel);
                    }
                    if (!view->blueprint_placing) {
                        if (TablePanel quick{ui,"blueprint-quick-adjust",3}; quick.visible) {
                            const auto rotate_bp = [&](double degrees) {
                                auto pose = view->blueprint_pose;
                                pose.rotation[1] = std::remainder(pose.rotation[1] + degrees, 360.0);
                                if (pose.Valid()) {
                                    s.follow_player = false; changed = true;
                                    c.drag_intent.store(std::make_shared<const editor::TransformIntent>(
                                        editor::TransformIntent{view->world, view->blueprint_id, true, pose}));
                                }
                            };
                            ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                            if (selected_button(TextLocalized("blueprint.snap_ground","Snap to ground"),false,-1,view->ready && view->blueprint_ready == view->blueprint_total)) {
                                Request(c,{Action::snap_preview,view->world,s});
                            }
                            ui.table_next_column(ui.user);
                            if (selected_button(TextLocalized("blueprint.rotate_ccw","-90°"),false,-1,view->ready)) rotate_bp(-90.0);
                            ui.table_next_column(ui.user);
                            if (selected_button(TextLocalized("blueprint.rotate_cw","+90°"),false,-1,view->ready)) rotate_bp(90.0);
                        }
                    }
                    changed |= check(TextLocalized("browser.details","Details and fine adjustment"),s.fine_tune);
                    if (s.fine_tune && !view->blueprint_placing) {
                        auto pose = view->blueprint_pose; bool edited{};
                        edited |= number(TextLocalized("label.x","X (cm)"),pose.position[0],s.move_step);
                        edited |= number(TextLocalized("label.y","Y (cm)"),pose.position[1],s.move_step);
                        edited |= number(TextLocalized("label.z","Z (cm)"),pose.position[2],s.move_step);
                        edited |= number(TextLocalized("label.pitch","Pitch (degrees)"),pose.rotation[0],s.angle_step);
                        edited |= number(TextLocalized("label.yaw","Yaw (degrees)"),pose.rotation[1],s.angle_step);
                        edited |= number(TextLocalized("label.roll","Roll (degrees)"),pose.rotation[2],s.angle_step);
                        edited |= uniform_scale(pose.scale);
                        if (edited && pose.Valid()) {
                            s.follow_player = false; changed = true;
                            c.drag_intent.store(std::make_shared<const editor::TransformIntent>(editor::TransformIntent{view->world,view->blueprint_id,true,pose}));
                        }
                    }
                }
                ui.separator(ui.user);
                text(TextLocalized("blueprint.library","Blueprint library (recent files and current folder)"));
                const auto lib = c.blueprint_files.Library();
                {
                    const auto lib_space = Layout(ui);
                    const float refresh_w = std::max(100.0f, lib_space.font_size * 5.5f);
                    if (set_width) set_width(ui.user, std::max(80.0f, lib_space.available_width - refresh_w - lib_space.item_spacing_x));
                    static_cast<void>(ui.input_text(ui.user, StringView("##blueprint-filter"), r.blueprint_filter, sizeof(r.blueprint_filter), 0));
                    line();
                    if (selected_button(TextLocalized("blueprint.library_refresh","Refresh list"), false, refresh_w, !lib->busy)) {
                        c.blueprint_files.ScanDirectory(s.blueprint_file, s.recent_blueprints);
                    }
                }
                std::vector<BlueprintFiles::LibraryEntry> lib_rows;
                std::unordered_set<std::string> seen_paths;
                const auto selected_key = BlueprintLibraryKey(s.blueprint_file);
                std::string selected_path;
                const auto include_path = [&](std::string_view path) {
                    auto key = BlueprintLibraryKey(path);
                    if (s.hidden_blueprints.contains(key)) return false;
                    const auto [it,inserted] = seen_paths.insert(std::move(key));
                    if (inserted && *it == selected_key) selected_path = path;
                    return inserted;
                };
                const auto short_bp_name = [](std::string_view p) {
                    const auto slash = p.find_last_of("/\\");
                    return std::string(slash == std::string_view::npos ? p : p.substr(slash + 1));
                };
                for (const auto& entry : lib->entries) {
                    if (include_path(entry.path)) lib_rows.push_back(entry);
                }
                for (const auto& path : s.recent_blueprints) {
                    if (!include_path(path)) continue;
                    if (const auto it = lib->extra_summaries.find(path); it != lib->extra_summaries.end()) {
                        lib_rows.push_back(it->second);
                    } else {
                        lib_rows.push_back({short_bp_name(path),path});
                    }
                }
                std::sort(lib_rows.begin(),lib_rows.end(),BlueprintFiles::LibraryEntryLess);
                const auto remove_label = TextLocalized("blueprint.library_remove","x");
                std::size_t shown_bp{};
                for (const auto& entry : lib_rows) {
                    const auto world_short = std::string(BlueprintFiles::WorldShortName(entry.world));
                    if (r.blueprint_filter[0] != '\0' && ui.filter_match &&
                        !ui.filter_match(ui.user, StringView(r.blueprint_filter), StringView(entry.name + " " + entry.path + " " + world_short))) {
                        continue;
                    }
                    ++shown_bp;
                    const auto row_space = Layout(ui);
                    const float rm_w = row_space.frame_height;
                    const float btn_w = std::max(60.0f, row_space.available_width - rm_w - row_space.item_spacing_x);
                    std::string label_text = entry.name;
                    if (entry.summary_valid) {
                        const auto ic = std::to_string(entry.item_count), gc = std::to_string(entry.group_count);
                        if (entry.group_count > 0) {
                            const std::array m_args{std::string_view(ic), std::string_view(gc)};
                            label_text += " · " + c.localizer.Format("blueprint.library_meta_groups", "{0} objs · {1} groups", m_args);
                        } else {
                            const std::array m_args{std::string_view(ic)};
                            label_text += " · " + c.localizer.Format("blueprint.library_meta", "{0} objs", m_args);
                        }
                        if (!world_short.empty()) label_text += " · " + world_short;
                    }
                    if (entry.bytes > 0) {
                        char sz[32]{};
                        if (entry.bytes >= 1024) std::snprintf(sz, sizeof(sz), " (%.1f KB)", static_cast<double>(entry.bytes) / 1024.0);
                        else std::snprintf(sz, sizeof(sz), " (%zu B)", entry.bytes);
                        label_text += sz;
                    }
                    const std::string row_btn = FitLabel(ui, label_text, btn_w - 2.0f * row_space.frame_padding_x) + "###bp-lib-" + entry.path;
                    if (selected_button(row_btn, selected_path == entry.path, btn_w, !file->busy && !picking, row_space.frame_height)) {
                        s.blueprint_file = entry.path;
                        std::fill(std::begin(r.blueprint_file), std::end(r.blueprint_file), '\0');
                        std::copy_n(s.blueprint_file.begin(), std::min(s.blueprint_file.size(), sizeof(r.blueprint_file) - 1), r.blueprint_file);
                        changed = true;
                        r.auto_preview_blueprint_path = entry.path;
                        r.ui_blueprint_pending = true;
                        c.blueprint_files.Import(entry.path);
                    }
                    if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) {
                        if (entry.summary_valid) {
                            std::string tip = entry.path;
                            const auto ic = std::to_string(entry.item_count), gc = std::to_string(entry.group_count);
                            const auto lc = std::to_string(entry.locked_count), hc = std::to_string(entry.hidden_count);
                            const std::array t_args{std::string_view(ic), std::string_view(gc), std::string_view(lc), std::string_view(hc), std::string_view(world_short)};
                            tip += " | " + c.localizer.Format("blueprint.library_tooltip", "{0} objs · {1} groups · {2} locked · {3} hidden · World: {4}", t_args);
                            hovered_tooltip = std::move(tip);
                        } else {
                            hovered_tooltip = entry.path;
                        }
                    }
                    line();
                    if (selected_button(remove_label+"###bp-lib-rm-"+entry.path, false, rm_w, !file->busy, row_space.frame_height)) {
                        RemoveBlueprintFromLibrary(s,entry.path);
                        changed = true;
                    }
                    if (ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED))
                        hovered_tooltip = TextLocalized("blueprint.library_remove_hint","Remove from the list and keep the file. Import it again to restore it.");
                }
                if (shown_bp == 0) wrapped(TextLocalized("blueprint.library_empty","No blueprints to show"));
            }
        }
    }
    {
        const auto label = TextLocalized("tab.layout","Layout and settings");
        Tab tab{&ui,ui.begin_tab_item(ui.user,StringView(label),nullptr,0,1) != 0};
        if (tab.open) {
            PagePanel content{ui,"preferences-content",640};
            if (!content.visible) return;
            if (c.persistence.Failed()) wrapped(TextLocalized("error.config","Settings or layout could not be saved; existing saved data is preserved"));
            changed |= check(TextLocalized("editor.enabled","Show world editor handles"),s.editor_enabled);
            changed |= check(TextLocalized("label.snap","Ctrl snap"),s.snap);
            changed |= check(TextLocalized("label.disable_puddles","Disable puddles worldwide"),s.disable_puddles);
            wrapped(TextLocalized("label.object_limit","Scene object limit"));
            if (set_width) set_width(ui.user,-1);
            if (ui.input_uint32(ui.user,StringView("##scene-object-limit"),&s.object_limit,0,0)) {
                s.object_limit = std::max(1u,s.object_limit); changed = true;
            }
            changed |= number(TextLocalized("label.grid","Grid size (cm)"),s.grid,10);
            changed |= number(TextLocalized("label.move_step","Move step (cm)"),s.move_step,10);
            changed |= number(TextLocalized("label.angle_step","Angle step (degrees)"),s.angle_step,5);
            changed |= number(TextLocalized("label.free_cam_speed","Free cam move speed"),s.free_cam_speed,0.1);
            changed |= number(TextLocalized("label.free_cam_sensitivity","Free cam look sensitivity"),s.free_cam_sensitivity,0.05);
            if (check(TextLocalized("label.free_cam_stream","Load world around free camera"),s.free_cam_stream)) {
                changed = true;
                if (r.free_cam_active) PublishFreeCam(c);
            }
            if (TablePanel table{ui,"layout-file-actions",2}; table.visible) {
                ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("action.save","Save current layout"),false,-1,view->ready && !view->restoring && !view->blueprint_placing)) send(Action::save);
                ui.table_next_column(ui.user);
                if (selected_button(TextLocalized("action.restore","Restore saved layout"),false,-1,view->ready && view->items.empty() && !view->has_preview && !view->restoring && view->saved.world == view->world_path && view->saved.count != 0 && view->saved.count <= s.object_limit)) send(Action::restore);
            }
            if (view->restoring && !view->history_busy && button(TextLocalized("action.stop_restore","Stop restoring"))) send(Action::stop_restore);
            const auto placed = std::to_string(view->items.size()),saved = std::to_string(view->saved.count),limit = std::to_string(s.object_limit);
            const std::array args{std::string_view(placed),std::string_view(saved),std::string_view(limit)};
            text(c.localizer.Format("text.counts","Placed: {0} / {2} · Saved: {1}",args));
        }
    }
    if (changed && Valid(s)) c.persistence.SettingsChanged(s);
    if (!Valid(s)) wrapped(TextLocalized("error.settings","Enter valid distances, steps and positive scale values before placing objects"));
    constexpr std::uint64_t HoverTooltipDelayMs = 500;
    if (hovered_tooltip.empty() || r.dragging_live) {
        r.hovered_asset.clear();
        r.hovered_asset_since = 0;
    } else {
        const auto now = GetTickCount64();
        if (r.hovered_asset != hovered_tooltip) {
            r.hovered_asset = hovered_tooltip;
            r.hovered_asset_since = now;
        }
        if (now - r.hovered_asset_since >= HoverTooltipDelayMs &&
            ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
            float tw{}, th{};
            ui.overlay_measure_text(ui.user, StringView(hovered_tooltip), 0, &tw, &th);
            float px = r.input.mouse_x + 14.0f, py = r.input.mouse_y + 18.0f;
            if (ui.overlay_viewport_size) {
                float vw{}, vh{};
                ui.overlay_viewport_size(ui.user, &vw, &vh);
                if (vw > 0 && px + tw + 16.0f > vw) px = std::max(8.0f, vw - tw - 16.0f);
                if (vh > 0 && py + th + 10.0f > vh) py = std::max(8.0f, r.input.mouse_y - th - 14.0f);
            }
            ui.overlay_rect_filled(ui.user, px - 8.0f, py - 5.0f, tw + 16.0f, th + 10.0f, ANOMALY_RGBA_V1(18, 22, 28, 232), 6.0f);
            ui.overlay_text(ui.user, px, py, StringView(hovered_tooltip), ANOMALY_RGBA_V1(245, 248, 255, 255), 0);
        }
    }
}
