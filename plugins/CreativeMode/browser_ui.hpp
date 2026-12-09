#pragma once
void UpdateSceneRows(Context& c,const View& view,const AnomalyUiServiceV1& ui) {
    auto& r = c.render;
    if (r.scene_snapshot == view.scene && r.scene_locked_snapshot == view.locked_ids &&
        r.scene_query == r.settings.scene_filter && r.scene_built_expanded_revision == r.scene_expanded_revision) return;
    r.scene_snapshot = view.scene; r.scene_locked_snapshot = view.locked_ids;
    r.scene_query = r.settings.scene_filter; r.scene_built_expanded_revision = r.scene_expanded_revision;
    r.scene_rows.clear(); r.scene_matches.clear();
    struct ModelName { std::string label; bool matches{}; };
    std::unordered_map<std::string,ModelName> models;
    struct GroupBucket { std::size_t first_index{}; std::vector<std::size_t> members; bool member_matches{}, any_locked{}; };
    std::unordered_map<std::uint32_t,std::size_t> group_pos;
    std::vector<std::pair<std::uint32_t,GroupBucket>> ordered_entries; // group==0 => standalone at first_index
    const auto matches = [&](const std::string& text) {
        return ui.filter_match(ui.user,StringView(r.scene_query),StringView(text)) != 0;
    };
    const auto is_locked = [&](std::uint64_t id) { return view.locked_ids && view.locked_ids->contains(id); };
    const auto lock_tag = c.localizer.Text("scene.locked_tag","[Locked]");
    const auto decorate = [&](std::string label, bool locked) {
        return locked ? (lock_tag + " " + label) : label;
    };
    for (std::size_t i = 0; i < view.items.size(); ++i) {
        const auto& item = view.items[i];
        auto [model,inserted] = models.try_emplace(item.item.asset);
        if (inserted) {
            model->second.label = c.names->Name(item.item.asset).label;
            model->second.matches = matches(model->second.label+" "+item.item.asset);
        }
        const auto id = std::to_string(item.id);
        const bool item_match = model->second.matches || matches("#"+id);
        const bool item_locked = is_locked(item.id);
        if (item.item.group) {
            auto [found,first] = group_pos.try_emplace(item.item.group, ordered_entries.size());
            if (first) ordered_entries.push_back({item.item.group, GroupBucket{i,{},false,false}});
            auto& bucket = ordered_entries[found->second].second;
            bucket.members.push_back(i);
            bucket.member_matches |= item_match;
            bucket.any_locked |= item_locked;
        } else {
            ordered_entries.push_back({0u, GroupBucket{i,{i},item_match,item_locked}});
        }
    }
    const bool has_query = !r.scene_query.empty();
    for (const auto& [gid, bucket] : ordered_entries) {
        if (!gid) {
            const auto& item = view.items[bucket.first_index];
            const auto id = std::to_string(item.id);
            const auto& m = models[item.item.asset];
            const std::array args{std::string_view(id),std::string_view(m.label)};
            auto label = decorate(c.localizer.Format("text.item","#{0} {1}",args), bucket.any_locked);
            const bool matched = bucket.member_matches || matches(label);
            const auto row_idx = r.scene_rows.size();
            r.scene_rows.push_back({bucket.first_index, 1, 0, false, bucket.any_locked, std::move(label), matched});
            if (matched) r.scene_matches.push_back(row_idx);
        } else {
            auto label = decorate(GroupLabel(c.localizer, gid, bucket.members.size(), *view.group_names), bucket.any_locked);
            const bool header_matched = bucket.member_matches || matches(label);
            const auto header_idx = r.scene_rows.size();
            r.scene_rows.push_back({bucket.first_index, bucket.members.size(), gid, false, bucket.any_locked, std::move(label), header_matched});
            if (header_matched) r.scene_matches.push_back(header_idx);
            const bool show_members = r.expanded_groups.contains(gid) || (has_query && bucket.member_matches);
            if (show_members) {
                for (const auto mem_idx : bucket.members) {
                    const auto& mem = view.items[mem_idx];
                    const auto id = std::to_string(mem.id);
                    const auto& m = models[mem.item.asset];
                    const bool mem_locked = is_locked(mem.id);
                    const std::array args{std::string_view(id),std::string_view(m.label)};
                    auto mem_label = "  " + decorate(c.localizer.Format("text.item","#{0} {1}",args), mem_locked);
                    const bool mem_matched = !has_query || m.matches || matches("#"+id) || matches(mem_label);
                    const auto row_idx = r.scene_rows.size();
                    r.scene_rows.push_back({mem_idx, 1, gid, true, mem_locked, std::move(mem_label), mem_matched});
                    if (mem_matched) r.scene_matches.push_back(row_idx);
                }
            }
        }
    }
}
void DrawContents(Context& c,const AnomalyUiServiceV1& ui) {
    auto& r = c.render; auto& s = r.settings; const auto view = c.view.load();
    const auto TextLocalized = [&](const char* key,const char* fallback) { return c.localizer.Text(key,fallback); };
    const auto text = [&](std::string_view value) { ui.text(ui.user,StringView(value)); };
    const auto wrapped = [&](std::string_view value) {
        if (ui.struct_size >= offsetof(AnomalyUiServiceV1,text_wrapped)+sizeof(ui.text_wrapped) && ui.text_wrapped) ui.text_wrapped(ui.user,StringView(value));
        else text(value);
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
    const auto send = [&](Action action,std::uint64_t id = 0) {
        Command command{action,view->world,s,id,r.pose,r.collision};
        command.anchor_pose = (action == Action::move || action == Action::duplicate) && view->selected_ids.size() == 1;
        if (action == Action::select_item && (r.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL)) command.selection_mode = SelectionMode::toggle;
        Request(c,std::move(command));
    };
    const auto choose = [&](const Asset& asset) {
        s.asset = asset.path; std::fill(std::begin(r.asset),std::end(r.asset),'\0'); std::copy(asset.path.begin(),asset.path.end(),r.asset);
    };
    bool changed{};
    std::string_view hovered_asset_path;
    const auto select_item = [&](const LiveItem& item) {
        r.selected = item.id; r.pose = item.item.pose;
        if (Finite(item.anchor)) r.pose.position = item.anchor;
        r.collision = item.item.collision;
    };
    if (view->focus != r.last_focus || (!r.drag.Active() && view->edit_revision != r.last_edit_revision)) {
        r.selected = view->focus;
        r.last_focus = view->focus; r.last_edit_revision = view->edit_revision;
        for (const auto& item : view->items) if (item.id == r.selected) select_item(item);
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
            const auto sidebar_width = std::clamp(panes.available_width*0.16f,128.0f,208.0f);
            const auto inspector_width = std::clamp(panes.available_width*0.24f,180.0f,256.0f);
            const auto pane_height = -panes.item_spacing_y-std::ceil(panes.tab_bar_trailing_height);
            const auto middle_width = panes.available_width-sidebar_width-inspector_width-2*panes.item_spacing_x;
            const std::array categories{TextLocalized("category.all","All assets"),TextLocalized("category.shapes","Basic shapes"),
                TextLocalized("category.furniture","Furniture"),TextLocalized("category.roads","Roads"),
                TextLocalized("category.vehicles","Vehicles"),TextLocalized("category.buildings","Architecture"),
                TextLocalized("category.nature","Nature"),TextLocalized("category.props","Props")};
            {
                ChildPanel sidebar{ui,"asset-sidebar",sidebar_width,pane_height};
                if (sidebar.visible) {
                    text(TextLocalized("browser.categories","Categories"));
                    if (selected_button(categories[0]+"###category-0",s.category == 0)) { s.category = 0; r.catalog_page = 0; changed = true; }
                    if (selected_button(TextLocalized("category.favorites","Favorites")+"###category-8",s.category == 8)) { s.category = 8; r.catalog_page = 0; changed = true; }
                    if (selected_button(TextLocalized("category.recent","Recent")+"###category-9",s.category == 9)) { s.category = 9; r.catalog_page = 0; changed = true; }
                    for (std::size_t i = 1; i < categories.size(); ++i) {
                        const auto category_label = categories[i]+"###category-"+std::to_string(i);
                        if (selected_button(category_label,s.category == i)) { s.category = static_cast<std::uint32_t>(i); r.catalog_page = 0; changed = true; }
                    }
                    ui.separator(ui.user); text(TextLocalized("browser.folders","Folders"));
                    const auto folder = [&](const std::string& path,std::string_view name) {
                        if (selected_button(std::string(name)+"##folder-"+path,s.folder == path)) { s.folder = path; r.catalog_page = 0; changed = true; }
                    };
                    folder({},TextLocalized("browser.all_folders","All folders"));
                    if (s.folder.empty()) {
                        folder("/Game/",TextLocalized("browser.game_content","Game content"));
                        folder("/Engine/",TextLocalized("browser.engine_content","Engine content"));
                    } else {
                        auto parent = s.folder.substr(0,s.folder.size()-1); const auto slash = parent.rfind('/');
                        parent = slash > 0 ? parent.substr(0,slash+1) : std::string{};
                        folder(parent,TextLocalized("browser.parent",".. Parent folder"));
                        if (r.folder_catalog != view->catalog || r.folder_query != s.folder) {
                            std::set<std::string> children;
                        for (const auto& asset : *view->catalog) if (asset.path.starts_with(s.folder)) {
                            const auto slash_at = asset.path.find('/',s.folder.size());
                            if (slash_at != std::string::npos) children.insert(asset.path.substr(0,slash_at+1));
                        }
                            r.child_folders.assign(children.begin(),children.end()); r.folder_catalog = view->catalog; r.folder_query = s.folder;
                        }
                        for (const auto& path : r.child_folders) {
                            // Folder paths are engine identifiers; moving or translating them would break asset lookup.
                            auto name = path.substr(s.folder.size()); if (!name.empty()) name.pop_back(); folder(path,name);
                        }
                    }
                    ui.separator(ui.user); text(TextLocalized("browser.quick_shapes","Quick shapes"));
                    const auto shape = [&](const char* key,const char* fallback,const char* path) {
                        if (selected_button(c.localizer.Text(key,fallback),s.asset == path)) { choose(Asset{path}); changed = true; }
                    };
                    shape("primitive.cube","Cube","/Engine/BasicShapes/Cube.Cube");
                    shape("primitive.sphere","Sphere","/Engine/BasicShapes/Sphere.Sphere");
                    shape("primitive.cylinder","Cylinder","/Engine/BasicShapes/Cylinder.Cylinder");
                    shape("primitive.cone","Cone","/Engine/BasicShapes/Cone.Cone");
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
                        if (s.category == 8 || s.category == 9) {
                            std::unordered_map<std::string_view, std::size_t> by_path;
                            by_path.reserve(view->catalog->size());
                            for (std::size_t i = 0; i < view->catalog->size(); ++i) by_path.emplace((*view->catalog)[i].path, i);
                            const auto& source = s.category == 8 ? s.favorites : s.recent_assets;
                            for (const auto& path : source) {
                                const auto found = by_path.find(path);
                                if (found == by_path.end()) continue;
                                const auto& asset = (*view->catalog)[found->second];
                                if (!s.folder.empty() && !asset.path.starts_with(s.folder)) continue;
                                if (filter.Match(asset)) r.filtered.push_back(found->second);
                            }
                        } else {
                            for (std::size_t i = 0; i < view->catalog->size(); ++i) {
                                const auto& asset = (*view->catalog)[i];
                                if ((!s.folder.empty() && !asset.path.starts_with(s.folder)) || (s.category && static_cast<std::uint32_t>(asset.name.category) != s.category)) continue;
                                if (filter.Match(asset)) r.filtered.push_back(i);
                            }
                        }
                    }
                    const auto count = std::to_string(r.filtered.size()); const std::array args{std::string_view(count)};
                    text(c.localizer.Format("browser.results","{0} matching assets",args));
                    if (!s.folder.empty()) text(s.folder);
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
                        for (std::size_t idx = 0; idx < r.filtered.size(); ++idx) {
                            if ((*view->catalog)[r.filtered[idx]].path == r.pending_locate_asset) {
                                r.catalog_page = idx / page_size;
                                break;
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
                            if (!drawn) {
                                const bool loading = r.textures.Available() && view->ready && image.error.empty();
                                const auto card_label = (loading ? (image.active ? TextLocalized("browser.thumbnail_loading","Loading") : TextLocalized("browser.thumbnail_queued","Queued")) : TextLocalized("browser.thumbnail_failed","No preview"))+"###asset-preview-"+asset.path;
                                clicked = selected_button(card_label,false,card_width,true,card_width);
                            }
                            const bool thumb_hovered = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED);
                            if (thumb_hovered) hovered_asset_path = asset.path;
                            if (thumb_hovered && r.left_pressed) {
                                choose(asset); changed = true; r.dragging_asset = asset.path;
                                r.dragging_start = {r.input.mouse_x,r.input.mouse_y}; r.dragging_live = false;
                                r.dragging_yaw_delta = 0; r.dragging_scale_ratio = 1; r.dragging_wheel_sequence = r.input.sequence;
                            }
                            if (clicked) { choose(asset); changed = true; }
                            ui.set_cursor_pos_x(ui.user,cell.cursor_x+(cell.available_width-card_width)/2);
                            const auto caption = FitLabel(ui,asset.name.label,card_width-2*space.frame_padding_x);
                            if (selected_button(caption+"###asset-name-"+asset.path,s.asset == asset.path,card_width,true,space.frame_height)) { choose(asset); changed = true; }
                            const bool name_hovered = ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED);
                            if (name_hovered) hovered_asset_path = asset.path;
                            if (name_hovered && r.left_pressed) {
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
                    auto& detail = r.textures.Detail(s.asset,s.preview_yaw,s.preview_elevation,s.preview_zoom,now >= r.next_viewer_capture);
                    if (now >= r.next_viewer_capture) r.next_viewer_capture = now+33;
                    const auto preview_space = Layout(ui);
                    const float max_preview_height = std::max(120.0f, preview_space.available_height * 0.48f);
                    const auto detail_size = std::min(preview_space.available_width, max_preview_height);
                    if (detail_size < preview_space.available_width) {
                        ui.set_cursor_pos_x(ui.user, preview_space.cursor_x + (preview_space.available_width - detail_size) / 2);
                    }
                    const bool drawn = r.textures.Draw(detail,detail_size,c.localizer);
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
                            if (RecordRecentAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                            send(Action::preview);
                        }
                        const bool favorited = std::find(s.favorites.begin(), s.favorites.end(), s.asset) != s.favorites.end();
                        if (selected_button(favorited ? TextLocalized("browser.favorited","Favorited") : TextLocalized("browser.favorite","Add to favorites"), favorited, control_width, AssetPath(s.asset))) {
                            if (ToggleFavoriteAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                        }
                        if (selected_button(TextLocalized("editor.show_tools","Controls"),false,control_width)) ShowEditorToolbar(c);
                        if (selected_button(TextLocalized("browser.reset_view","Reset preview view"),false,control_width)) { s.preview_yaw = 35; s.preview_elevation = 20; s.preview_zoom = 1; r.next_viewer_capture = 0; changed = true; }
                        if (selected_button(TextLocalized("browser.render_again","Refresh images"),false,control_width,r.textures.Available())) r.textures.Refresh();
                        changed |= check(TextLocalized("label.collision","Enable collision"),s.collision);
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
            const int action_columns = area.available_width >= 560 ? 6 : 3;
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
                if (selected_button(TextLocalized("scene.clear","Clear"),false,-1,view->ready && !view->history_busy && (!view->items.empty() || view->has_preview))) send(Action::clear);

            }
            if (!view->edit_feedback.empty()) wrapped(view->edit_feedback);
            if (compact) {
                if (selected_button(TextLocalized("scene.list_view","Objects"),!r.scene_properties,0)) r.scene_properties = false;
                line(); if (selected_button(TextLocalized("scene.properties","Properties"),r.scene_properties,0)) r.scene_properties = true;
            }
            const LiveItem* selected{};
            for (const auto& item : view->items) if (item.id == r.selected) { selected = &item; break; }
            if (!compact || !r.scene_properties) {
                const auto remaining = Layout(ui);
                const auto pane_width = compact ? std::min(440.0f,remaining.available_width) : list_width;
                if (compact) ui.set_cursor_pos_x(ui.user,remaining.cursor_x+(remaining.available_width-pane_width)/2);
                ChildPanel list{ui,"scene-list-pane",pane_width,-remaining.item_spacing_y};
                if (list.visible) {
                    text(TextLocalized("scene.search","Search objects, groups, IDs or asset paths"));
                    if (set_width) set_width(ui.user,-1);
                    if (ui.input_text(ui.user,StringView("##scene-search"),r.scene_filter,sizeof(r.scene_filter),0)) {
                        s.scene_filter = r.scene_filter; r.item_page = 0; changed = true;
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
                            }
                            const auto suffix = row.member ? ("###scene-member-" + std::to_string(item.id)) : ("###scene-object-" + std::to_string(item.id));
                            const auto row_label = FitLabel(ui,row.label,button_width-2*row_space.frame_padding_x)+suffix;
                            const bool row_selected = row.member
                                ? (view->selected_ids.size() == 1 && view->selected_ids.front() == item.id) || (Contains(view->selected_ids,item.id) && view->selection_info.single_group != row.group)
                                : Contains(view->selected_ids,item.id);
                            if (selected_button(row_label,row_selected,button_width,!view->history_busy,row_space.frame_height)) {
                                select_item(item);
                                Command cmd{Action::select_item,view->world,s,item.id,r.pose,r.collision};
                                cmd.expand_group = !row.member;
                                if (r.input.modifiers&ANOMALY_INPUT_MODIFIER_V1_CONTROL) cmd.selection_mode = SelectionMode::toggle;
                                Request(c,std::move(cmd));
                                selected = &item;
                            }
                            if ((!row.group || row.member) && ui.frame_state && (ui.frame_state(ui.user)&ANOMALY_UI_FRAME_V1_ITEM_HOVERED)) {
                                hovered_asset_path = item.item.asset;
                            }
                        }
                    }
                }
            }
            if (!compact) line();
            if (!compact || r.scene_properties) {
                ChildPanel properties{ui,"placement-properties",0,-area.item_spacing_y};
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
                    const bool any_locked = view->locked_ids && std::any_of(view->selected_ids.begin(), view->selected_ids.end(), [&](std::uint64_t id) { return view->locked_ids->contains(id); });
                    const bool editable = view->ready && !view->has_preview && !view->restoring;
                    const bool can_replace = editable && !any_locked && !view->selected_ids.empty() && AssetPath(s.asset) &&
                        std::any_of(view->items.begin(), view->items.end(), [&](const LiveItem& item) {
                            return Contains(view->selected_ids, item.id) && item.item.asset != s.asset;
                        });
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
                            changed |= LocateAssetInCatalog(c, selected->item.asset);
                        }
                        ui.table_next_column(ui.user);
                        if (button(TextLocalized("selection.replace_asset","Replace mesh"),can_replace,-1)) {
                            if (RecordRecentAsset(s, s.asset)) { ++r.filtered_revision; changed = true; }
                            send(Action::replace_asset,r.selected);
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
                } else if (properties.visible) text(TextLocalized("selection.none","No object selected"));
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
                    if (selected_button(TextLocalized("blueprint.import","Import"),false,-1,!file->busy && !picking && !s.blueprint_file.empty())) c.blueprint_files.Import(s.blueprint_file);
                    ui.table_next_column(ui.user);
                    if (selected_button(TextLocalized("blueprint.export","Export placed objects"),false,-1,!file->busy && !picking && !s.blueprint_file.empty() && !view->items.empty() && !view->restoring && !view->blueprint_placing))
                        c.blueprint_files.Export(s.blueprint_file,std::vector<LiveItem>(view->items.begin(),view->items.end()),view->world_path,*view->group_names);
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    const auto sel_count = std::to_string(view->selected_ids.size());
                    const std::array sel_args{std::string_view(sel_count)};
                    const auto export_selected_label = view->selected_ids.empty()
                        ? TextLocalized("blueprint.export_selected","Export selected")
                        : c.localizer.Format("blueprint.export_selected_count","Export selected ({0})",sel_args);
                    if (selected_button(export_selected_label,false,-1,!file->busy && !picking && !s.blueprint_file.empty() && !view->selected_ids.empty() && !view->restoring && !view->blueprint_placing)) {
                        std::vector<LiveItem> chosen;
                        chosen.reserve(view->selected_ids.size());
                        for (const auto& item : view->items) if (Contains(view->selected_ids, item.id)) chosen.push_back(item);
                        if (!chosen.empty()) c.blueprint_files.Export(s.blueprint_file,std::move(chosen),view->world_path,*view->group_names);
                    }
                    ui.table_next_column(ui.user);
                }
                if (!r.blueprint_picker_error.empty()) wrapped(r.blueprint_picker_error);
                const auto mode = [&](const char* key,const char* fallback,bool relative) {
                    if (selected_button(TextLocalized(key,fallback),s.blueprint_relative == relative,-1,!view->blueprint_placing)) {
                        s.blueprint_relative = relative; if (!relative) s.follow_player = false; changed = true;
                        if (view->blueprint_preview) send(Action::blueprint_mode);
                    }
                };
                if (TablePanel table{ui,"blueprint-placement-mode",2}; table.visible) {
                    ui.table_next_row(ui.user); ui.table_next_column(ui.user);
                    mode("blueprint.absolute","Restore original position",false);
                    ui.table_next_column(ui.user); mode("blueprint.relative","Place in front of player",true);
                }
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
                            Command command{Action::preview_blueprint,view->world,s}; command.blueprint = file->blueprint; Request(c,std::move(command));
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
            wrapped(TextLocalized("label.object_limit","Scene object limit"));
            if (set_width) set_width(ui.user,-1);
            if (ui.input_uint32(ui.user,StringView("##scene-object-limit"),&s.object_limit,0,0)) {
                s.object_limit = std::max(1u,s.object_limit); changed = true;
            }
            changed |= number(TextLocalized("label.grid","Grid size (cm)"),s.grid,10);
            changed |= number(TextLocalized("label.move_step","Move step (cm)"),s.move_step,10);
            changed |= number(TextLocalized("label.angle_step","Angle step (degrees)"),s.angle_step,5);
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
    if (hovered_asset_path.empty() || r.dragging_live) {
        r.hovered_asset.clear();
        r.hovered_asset_since = 0;
    } else {
        const auto now = GetTickCount64();
        if (r.hovered_asset != hovered_asset_path) {
            r.hovered_asset.assign(hovered_asset_path);
            r.hovered_asset_since = now;
        }
        const auto hovered_asset_name = CatalogNames::ShortName(hovered_asset_path);
        if (!hovered_asset_name.empty() && now - r.hovered_asset_since >= HoverTooltipDelayMs &&
            ui.overlay_rect_filled && ui.overlay_text && ui.overlay_measure_text) {
            float tw{}, th{};
            ui.overlay_measure_text(ui.user, StringView(hovered_asset_name), 0, &tw, &th);
            float px = r.input.mouse_x + 14.0f, py = r.input.mouse_y + 18.0f;
            if (ui.overlay_viewport_size) {
                float vw{}, vh{};
                ui.overlay_viewport_size(ui.user, &vw, &vh);
                if (vw > 0 && px + tw + 16.0f > vw) px = std::max(8.0f, vw - tw - 16.0f);
                if (vh > 0 && py + th + 10.0f > vh) py = std::max(8.0f, r.input.mouse_y - th - 14.0f);
            }
            ui.overlay_rect_filled(ui.user, px - 8.0f, py - 5.0f, tw + 16.0f, th + 10.0f, ANOMALY_RGBA_V1(18, 22, 28, 232), 6.0f);
            ui.overlay_text(ui.user, px, py, StringView(hovered_asset_name), ANOMALY_RGBA_V1(245, 248, 255, 255), 0);
        }
    }
}
