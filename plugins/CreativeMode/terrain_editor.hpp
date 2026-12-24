#pragma once
// Included in plugin.cpp. Only the input queue crosses Render -> Game.
void QueueTerrainInput(Context& c,TerrainInput event) {
    std::scoped_lock lock(c.requests_mutex);
    auto& queue = c.terrain_input;
    // Coalesce motion only. A click can start and end between two Game ticks.
    if (!queue.empty() && !event.pressed && !event.released && !queue.back().pressed && !queue.back().released &&
        queue.back().held==event.held)
        queue.back() = event;
    else queue.push_back(event);
}

void FinishTerrainStroke(Context& c) {
    auto& brush = c.terrain_editor;
    brush.down = false;
    brush.last.reset();
    if (brush.originals.empty()) return;
    // A stroke only changes grids. Keep a sparse before/after pair so dragging
    // does not copy an entire city into the history buffer for every sample.
    HistoryState before,after;
    before.objects.swap(brush.originals);
    before.selection = after.selection = c.selected_ids;
    before.native_selection = after.native_selection = c.selected_native_ids;
    for (const auto& old : before.objects) {
        if (const auto* found = c.items.Find(old.id)) after.objects.push_back({old.id,found->item});
    }
    if (before.objects.size()!=after.objects.size())
        std::erase_if(before.objects,[&](const auto& obj) {
            return std::none_of(after.objects.begin(),after.objects.end(),[&](const auto& item) { return obj.id==item.id; });
        });
    c.history.Begin(EditKind::terrain,std::move(before));
    if (c.history.Commit(std::move(after))) {
        ++c.edit_revision; ++c.scene_revision;
        c.ground_cache = {};
    }
}

void TerrainCursor(Context& c,Handle controller,Handle pawn,const TerrainInput& event) {
    auto& brush = c.terrain_editor;
    brush.ring.clear();
    if (!Same(c.world,event.world)) { FinishTerrainStroke(c); return; }
    if ((!event.held && !event.released) || event.pressed) FinishTerrainStroke(c);
    if (brush.revision!=c.scene_revision || brush.scene_size!=c.items.size()) {
        const auto locked = LockedGroups(c);
        brush.tiles.clear();
        for (std::size_t i=0;i<c.items.size();++i) {
            const auto& tile = c.items[i].item;
            if (!tile.terrain || tile.terrain->IsStrip() || tile.mirror_axes || tile.pose.rotation!=Vector{} || tile.pose.scale!=Vector{1,1,1}) continue;
            brush.tiles.push_back({i,tile.pose.position,tile.terrain,
                tile.locked || tile.hidden || !tile.collision || locked.contains(tile.group)});
        }
        brush.revision = c.scene_revision;
        brush.scene_size = c.items.size();
    }
    if (brush.tiles.empty()) return;
    const auto [start,direction] = c.engine->CursorRay(controller,event.cursor);
    std::array<Address,1> ignored{c.engine->Resolve(pawn)};
    Address component{};
    const auto ray = c.engine->TraceRay(start,editor::geometry::Add(start,editor::geometry::Scale(direction,2000000)),
        std::span<Address>(ignored.data(),ignored[0] ? 1 : 0),&component);
    if (!ray || !component) { brush.last.reset(); return; }
    const auto& p = ray->first;
    const auto hit = std::find_if(brush.tiles.begin(),brush.tiles.end(),[&](const auto& tile) {
        return !tile.frozen && tile.Contains(p[0],p[1],1) &&
            c.engine->Resolve(c.items[tile.index].terrain_component)==component;
    });
    if (hit==brush.tiles.end()) { brush.last.reset(); return; }
    brush.spacing = hit->grid->spacing;
    const auto now = GetTickCount64();
    if (event.pressed) {
        brush.down = true;
        brush.level = p[2];
        brush.timestamp = now;
    }
    // Losing the hit (for example behind a grandstand) breaks the path.
    // A jump in camera position must not paint across the intervening island.
    Vector from = brush.last.value_or(p);
    if (std::hypot(p[0]-from[0],p[1]-from[1])>std::max(8*event.radius,5000.)) from = p;
    auto region = TerrainRegion(brush.tiles,*hit,from,p,event.radius);
    const bool finish_tail = event.released && event.cursor!=brush.last_cursor;
    if (brush.down && (event.pressed || finish_tail || (!event.released && now-brush.timestamp>=80))) {
        const auto seconds = event.pressed ? .08 : std::clamp((now-brush.timestamp)*.001,.08,.16);
        const TerrainDab dab{from,p,event.op,event.radius,event.strength,brush.level,seconds,finish_tail && brush.last && from==*brush.last};
        std::vector<std::pair<std::size_t,TerrainPtr>> edits;
        for (std::size_t i=0;i<region.size();++i) {
            if (auto grid = PaintTerrain(region[i],region,dab)) {
                const auto& live = c.items[region[i].index];
                if (!c.engine->Alive(live) || !c.engine->Resolve(live.terrain_component))
                    throw std::runtime_error(c.localizer.Text("error.changed","The world changed; submit the action again"));
                edits.emplace_back(i,std::move(grid));
            }
        }
        for (auto& [i,grid] : edits) {
            auto& tile = region[i];
            auto& live = c.items.MutableAt(tile.index);
            if (std::none_of(brush.originals.begin(),brush.originals.end(),[&](const auto& old) { return old.id==live.id; }))
                brush.originals.push_back({live.id,live.item});
            c.engine->ReshapeTerrain(live,grid);
            c.items.UpdateSpatial(tile.index);
            tile.grid = grid;
            for (auto& cached : brush.tiles) if (cached.index==tile.index) { cached.grid = grid; break; }
        }
        brush.timestamp = now;
        brush.last = p;
        brush.last_cursor = event.cursor;
    }
    constexpr int segments = 64;
    brush.ring.reserve(segments);
    for (int i=0;i<segments;++i) {
        const double angle = 2*std::numbers::pi*i/segments;
        const double x = p[0]+event.radius*std::cos(angle), y = p[1]+event.radius*std::sin(angle);
        double z = p[2];
        for (const auto& tile : region) if (tile.Contains(x,y)) { z = tile.Elevation(x,y); break; }
        brush.ring.push_back({x,y,z+3});
    }
}

void TickTerrainEditor(Context& c,Handle controller,Handle pawn) {
    std::vector<TerrainInput> events;
    bool command{};
    {
        std::scoped_lock lock(c.requests_mutex);
        events.swap(c.terrain_input);
        command = !c.requests.empty();
    }
    auto& brush = c.terrain_editor;
    if (events.empty() && !brush.down && brush.ring.empty()) return;
    if (command || !c.editor_interactive || c.preview || c.blueprint_preview || c.waiting_command || c.nearby_job ||
        c.camera_build.active || c.history_replay || c.history.Current() || HistoryBatch(c) || (c.mcp && c.mcp->EditingScene())) {
        FinishTerrainStroke(c); brush.ring.clear(); return;
    }
    try {
        for (const auto& event : events) {
            TerrainCursor(c,controller,pawn,event);
            if (event.released) FinishTerrainStroke(c);
        }
    } catch (...) {
        FinishTerrainStroke(c); brush.ring.clear(); throw;
    }
}
