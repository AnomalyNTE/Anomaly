#pragma once
std::string Key(const Node& node) { return node.type + "/" + node.name; }

// Parents can appear later in the reflected component list. Keep the path to
// each match visible without changing the user's expansion state.
std::vector<std::pair<int,unsigned>> Tree(const Inspector& c, const AnomalyUiServiceV1& ui,
                                         const std::vector<Node>& nodes) {
    const int count = static_cast<int>(nodes.size());
    std::vector<bool> included(count), visited(count);
    const bool filtering = c.type_filter[0]!=0;
    for (int i=0; i<count; ++i) {
        if (filtering && !ui.filter_match(ui.user,StringView(c.type_filter),StringView(nodes[i].type))) continue;
        for (int j=i; j>=0 && j<count && !included[j]; j=nodes[j].parent) included[j]=true;
    }
    std::vector<std::pair<int,unsigned>> result;
    const auto visit = [&](auto&& self, int item, unsigned depth) -> void {
        if (visited[item] || !included[item]) return;
        visited[item]=true;
        result.emplace_back(item,depth);
        if (!filtering && c.collapsed.contains(Key(nodes[item]))) return;
        for (int i=0; i<count; ++i) if (nodes[i].parent==item) self(self,i,depth+1);
    };
    for (int i=0; i<count; ++i) if (nodes[i].parent<0) visit(visit,i,0);
    return result;
}

void Controls(Inspector& c, const AnomalyUiServiceV1& ui, const Snapshot& snapshot) {
    const auto& localizer = c.localizer;
    const auto& data = snapshot.controls;
    const auto text = [&](const std::string& s) { ui.text(ui.user,StringView(s)); };
    const auto button = [&](const std::string& s) { return ui.button(ui.user,StringView(s),0,0)!=0; };
    const auto next = [&] { ui.same_line(ui.user,0,-1); };
    if (snapshot.busy || data.at("locked").get<bool>())
        return text(localizer.Text("edit.locked","Editing unavailable while busy, locked or hidden"));
    const auto send = [&](std::string_view field, const Json& value, std::uint64_t revision) {
        Refresh(c,Json{{"target",snapshot.target},{"revision",revision},{"field",field},{"value",value},{"index",c.slot}});
    };
    const int slots = data.at("slots").get<int>();
    const bool move = data.at("move").get<bool>();
    const auto load = [&] {
        c.draft_revision = snapshot.revision;
        if (c.field=="slot") {
            const auto& values = data.at("colors");
            c.draft[0] = c.slot < static_cast<int>(values.size()) ? values[c.slot].get<double>() : 0;
        } else c.draft = data.at("pose").at(c.field).get<std::array<double,3>>();
    };
    const auto choose = [&](const char* field, const std::string& caption) {
        if (button((c.field==field ? "> " : "")+caption+"###edit_"+field)) {
            c.field=field;
            load();
        }
        next();
    };
    if (move) {
        choose("position",localizer.Text("edit.position","Position"));
        choose("rotation",localizer.Text("edit.rotation","Rotation"));
        choose("scale",localizer.Text("edit.scale","Scale"));
    }
    if (slots) choose("slot",localizer.Text("edit.colors","Color slots"));
    if (data.contains("collision")) {
        int enabled = data.at("collision").get<bool>();
        if (ui.checkbox(ui.user,StringView(localizer.Text("edit.collision","Collision")),&enabled))
            send("collision",enabled!=0,snapshot.revision);
        next();
    }
    if (move && button(localizer.Text("edit.hide","Hide"))) send("hidden",true,snapshot.revision);
    if (c.field.empty()) return;
    const bool color = c.field=="slot";
    if ((color && c.slot>=slots) || (!color && !move)) { c.field.clear(); return; }
    if (color) {
        if (button("-##slot") && c.slot>0) { --c.slot; load(); }
        next();
        const auto index=std::to_string(c.slot), last=std::to_string(slots-1);
        const std::array args{std::string_view(index),std::string_view(last)};
        text(localizer.Format("edit.slot","Slot {0} (0-{1})",args));
        next();
        if (button("+##slot") && c.slot+1<slots) { ++c.slot; load(); }
    }
    if (ui.begin_table(ui.user,StringView("##draft"+c.field),color ? 1 : 3,0,0,0)) {
        ui.table_next_row(ui.user);
        const std::array axes{"X","Y","Z"};
        const std::array angles{localizer.Text("edit.pitch","Pitch"),localizer.Text("edit.yaw","Yaw"),localizer.Text("edit.roll","Roll")};
        for (int i=0; i<(color ? 1 : 3); ++i) {
            ui.table_next_column(ui.user);
            const std::string label = color ? localizer.Text("edit.value","Value") : c.field=="rotation" ? angles[i] : axes[i];
            ui.input_double(ui.user,StringView(label+"##draft"+std::to_string(c.slot)),&c.draft[i],0,0);
        }
        ui.end_table(ui.user);
    }
    const bool stale = c.draft_revision!=snapshot.revision;
    if (stale) text(localizer.Text("edit.stale","Selection changed. Reload the current value before applying"));
    else {
        if (button(localizer.Text("edit.apply","Apply")))
            send(c.field,color ? Json(c.draft[0]) : Json(c.draft),c.draft_revision);
        next();
        if (button(localizer.Text("edit.restore","Restore original"))) {
            if (color) {
                const auto& original = c.baseline.contains("originalColors") ? c.baseline.at("originalColors") : c.baseline.at("colors");
                send(c.field,c.slot < static_cast<int>(original.size()) ? original[c.slot] : Json(0),c.draft_revision);
            } else {
                const auto& original = c.baseline.contains("original") ? c.baseline.at("original") : c.baseline.at("pose");
                send(c.field,original.at(c.field),c.draft_revision);
            }
        }
        next();
    }
    if (button(localizer.Text("edit.reload","Reload value"))) load();
    next();
    if (button(localizer.Text("edit.close","Close editor"))) c.field.clear();
}
