#pragma once
// Included inside CreativeMode's private namespace. Runs on Game only.
// Exposes only CreativeMode's active selection state, transform/color controls,
// and GObjects indices so ObjectInspector can perform all reflection locally.
namespace inspection {
using Json = nlohmann::json;
using namespace anomaly::plugins::selection;

Json Target(const Context& c) {
    const bool native = !c.selected_native_ids.empty();
    return {{"generation", c.inspector_endpoint.generation}, {"native", native},
            {"id", native ? c.selected_native_ids.front() : c.selected_ids.front()}};
}

bool Busy(const Context& c) {
    return c.camera_build.active || c.history_replay || c.history.Current() || HistoryBatch(c) || c.preview || c.blueprint_preview ||
           c.nearby_job || c.waiting_command || c.selection_assembly;
}

bool Apply(Context& c, const Json& request) {
    if (!c.ready || !c.engine || Busy(c) || c.selected_native_ids.size() + c.selected_ids.size() != 1 ||
        request.at("target") != Target(c) || request.at("revision") != c.edit_revision) return false;
    const bool native = !c.selected_native_ids.empty();
    const auto id = native ? c.selected_native_ids.front() : c.selected_ids.front();
    const auto& field = request.at("field");
    const auto& value = request.at("value");
    Command cmd{};
    cmd.world = c.world;
    cmd.id = id;
    bool can_move = true;
    std::size_t slots = MaxCustomDataFloats;
    const std::vector<float>* colors{};
    if (native) {
        const auto it = std::find_if(c.native_edits.begin(), c.native_edits.end(), [&](const auto& e) { return e.id == id; });
        if (it == c.native_edits.end() || it->hidden || !c.engine->NativeAlive(*it)) return false;
        cmd.pose = it->pose;
        can_move = it->can_transform;
        slots = WritableColorSlots(*it);
        colors = &it->custom_data;
    } else {
        if (c.focus != id || AnyLocked(c, c.selected_ids)) return false;
        const auto& item = Selected(c, id);
        if (!c.engine->Alive(item) || item.item.hidden) return false;
        cmd.pose = item.item.pose;
        cmd.collision = item.item.collision;
        colors = &item.item.custom_data;
    }
    if (field == "position" || field == "rotation" || field == "scale") {
        if (!can_move || !value.is_array() || value.size() != 3) return false;
        auto& v = field == "position" ? cmd.pose.position : field == "rotation" ? cmd.pose.rotation : cmd.pose.scale;
        v = value.get<Vector>();
        if (!cmd.pose.Valid()) return false;
        cmd.action = native ? Action::move_native : Action::move;
    } else if (field == "slot") {
        const auto index = request.at("index").get<std::size_t>();
        if (index >= slots || !value.is_number()) return false;
        cmd.custom_data_index = static_cast<int>(index);
        cmd.custom_data_value = value.get<float>();
        if (!std::isfinite(cmd.custom_data_value)) return false;
        if (ColorSlot(*colors, index) == cmd.custom_data_value) return true;
        cmd.action = native ? Action::set_native_custom_data : Action::set_custom_data;
    } else if (field == "collision" && !native) {
        cmd.action = Action::set_collision;
        cmd.collision = value.get<bool>();
    } else if (field == "hidden" && can_move && value == true) {
        cmd.action = native ? Action::toggle_native_hide : Action::toggle_hide;
    } else return false;
    Execute(c, cmd);
    if (field == "slot") return ColorSlot(*colors, cmd.custom_data_index) == cmd.custom_data_value;
    return true;
}

Json SelectionBridgeSnapshot(Context& c) {
    if (!c.ready || !c.engine) return {{"state", "waiting"}};
    auto& engine = *c.engine;
    const auto count = c.selected_ids.size() + c.selected_native_ids.size();
    if (count != 1) return {{"state", count ? "multiple" : "empty"}};

    Json out{
        {"state", "ready"},
        {"target", Target(c)},
        {"revision", c.edit_revision},
        {"busy", Busy(c)},
        {"actorIndex", -1},
        {"componentIndex", -1}
    };
    Address actor{}, comp{};
    if (!c.selected_native_ids.empty()) {
        const auto it = std::find_if(c.native_edits.begin(), c.native_edits.end(),
            [&](const auto& item) { return item.id == c.selected_native_ids.front(); });
        if (it == c.native_edits.end() || !engine.NativeAlive(*it)) return {{"state", "stale"}};
        out["asset"] = it->asset;
        out["controls"] = {{"pose", it->pose}, {"original", it->original_pose}, {"colors", it->custom_data},
                           {"originalColors", it->original_custom_data}, {"slots", WritableColorSlots(*it)},
                           {"move", it->can_transform}, {"locked", it->hidden}};
        if (!IsFastGeo(it->kind)) {
            actor = engine.Resolve(it->actor);
            comp = engine.Resolve(it->component);
        }
        const auto kind = IsFastGeo(it->kind) ? (IsIsmNative(it->kind) ? "FastGeo ISM" : "FastGeo") :
                          (IsIsmNative(it->kind) ? "ISM" : "StaticMesh");
        out["selectionNode"] = {{"name", kind}, {"type", "selection"}, {"rows", Json::array({
            {"InstanceIndex", "int", it->instance_index}, {"Position", "Vector", it->pose.position},
            {"Rotation", "Rotator", it->pose.rotation}, {"Scale", "Vector", it->pose.scale},
            {"ScaleSigns", "Vector", it->scale_signs}, {"Hidden", "bool", it->hidden},
            {"Group", "uint", it->group}, {"CustomData", "float[]", it->custom_data}
        })}};
    } else {
        const auto it = std::find_if(c.items.begin(), c.items.end(),
            [&](const auto& item) { return item.id == c.selected_ids.front(); });
        if (it == c.items.end() || !engine.Alive(*it)) return {{"state", "stale"}};
        out["asset"] = it->item.asset;
        out["controls"] = {{"pose", it->item.pose}, {"colors", it->item.custom_data}, {"slots", MaxCustomDataFloats},
                           {"move", true}, {"collision", it->item.collision}, {"locked", it->item.locked || it->item.hidden}};
        actor = engine.Resolve(it->actor);
    }
    if (actor) {
        try { out["actorIndex"] = engine.Member<std::int32_t>(actor, "object.internalIndex"); } catch (...) {}
    }
    if (comp) {
        try { out["componentIndex"] = engine.Member<std::int32_t>(comp, "object.internalIndex"); } catch (...) {}
    }
    return out;
}

AnomalyStatusV1 ANOMALY_CALL Inspect(void* raw, const AnomalyIpcRequestContextV1* request,
    AnomalyByteSpanV1 input, AnomalyMutableByteSpanV1 output, std::size_t* size) noexcept {
    if (!size) return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    *size = 0;
    if (!raw || !request || request->struct_size < sizeof(*request) ||
        (input.size && !input.data) || (output.size && !output.data))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT};
    auto& c = *static_cast<Context*>(raw);
    if ((request->caller_plugin_id.size && !request->caller_plugin_id.data) ||
        std::string_view(request->caller_plugin_id.data ? request->caller_plugin_id.data : "", request->caller_plugin_id.size) != "anomaly.object-inspector")
        return {ANOMALY_STATUS_V1_PERMISSION_DENIED};
    if (!c.framework || !c.framework->is_game_thread || !c.framework->is_game_thread(c.framework->user))
        return {ANOMALY_STATUS_V1_UNAVAILABLE};
    try {
        const auto query = input.size ? Json::parse(input.data, input.data + input.size) : Json::object();
        const bool editing = query.contains("field");
        bool applied{};
        if (editing) {
            try { applied = Apply(c, query); } catch (...) { applied = false; }
        }
        auto result = SelectionBridgeSnapshot(c);
        if (editing) result["applied"] = applied;
        const auto bytes = result.dump();
        if (bytes.size() > output.size) return {ANOMALY_STATUS_V1_BUFFER_TOO_SMALL};
        if (!bytes.empty()) std::memcpy(output.data, bytes.data(), bytes.size());
        *size = bytes.size();
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

void Register(Context& c) {
    c.inspector_ipc = anomaly::sdk::Host(c.host).QuerySized<AnomalyIpcServiceV1>(ANOMALY_IPC_SERVICE_V1_ID);
    if (!c.inspector_ipc || !c.inspector_ipc->register_endpoint || !c.inspector_ipc->unregister_endpoint) return;
    AnomalyIpcEndpointDescriptorV1 spec{sizeof(spec)};
    spec.endpoint_id = Endpoint;
    spec.major_version = 1;
    spec.request_schema = Request;
    spec.response_schema = Response;
    spec.modes = ANOMALY_IPC_MODE_V1_ASYNC_REQUEST;
    spec.affinity = ANOMALY_IPC_AFFINITY_V1_GAME;
    spec.timeout_milliseconds = 1500;
    spec.maximum_request_bytes = MaxEditBytes;
    spec.maximum_response_bytes = MaxBytes;
    spec.maximum_queue_depth = 1;
    c.inspector_ipc->register_endpoint(c.inspector_ipc->user, &spec, Inspect, &c, &c.inspector_endpoint);
}

void Stop(Context&) {}
}
