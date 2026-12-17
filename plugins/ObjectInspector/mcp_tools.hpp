#pragma once
// Included inside ObjectInspector's private namespace in plugin.cpp after Inspector and Query<T>.

class InspectorMcp {
    using Json = nlohmann::json;
    struct Binding {
        InspectorMcp* self{};
        std::string name;
        AnomalyGenerationHandleV1 handle{};
    };
    struct CallRequest {
        AnomalyGenerationHandleV1 request{};
        std::string name;
        Json arguments;
    };
    struct Reply {
        AnomalyGenerationHandleV1 request{};
        Json data;
        bool error{};
    };
    static constexpr std::size_t MaxQueuedCalls = 32;
    static constexpr std::size_t MaxResultBytes = 12 * 1024 * 1024;

public:
    explicit InspectorMcp(Inspector& context) : c_(context) {}
    ~InspectorMcp() { Stop(); }

    bool Start(const AnomalyHostApiV1* host) {
        Stop();
        const auto* svc = Query<AnomalyMcpServiceV1>(host, ANOMALY_MCP_SERVICE_V1_ID);
        const auto* sched = Query<AnomalySchedulerServiceV1>(host, ANOMALY_SCHEDULER_SERVICE_V1_ID);
        if (!svc || !svc->register_tool || !svc->release_tool ||
            !svc->complete || !svc->request_active ||
            !sched || !sched->schedule) {
            return false;
        }
        {
            std::scoped_lock lock(replies_mutex_);
            service_ = svc;
            scheduler_ = sched;
        }

        using F = AnomalyMcpToolFlagsV1;
        constexpr auto read = ANOMALY_MCP_TOOL_V1_READ_ONLY;
        constexpr auto write = ANOMALY_MCP_TOOL_V1_NONE;
        constexpr auto destructive = ANOMALY_MCP_TOOL_V1_DESTRUCTIVE;

        const auto target_props = [&]() {
            return Json{
                {"object_token", {{"type", "integer"}, {"minimum", 1}}},
                {"index", {{"type", "integer"}, {"minimum", 0}}},
                {"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}},
                {"node", {{"type", "string"}, {"maxLength", 256}}},
                {"ref_path", {{"type", "array"}, {"maxItems", anomaly::plugins::selection::MaxRefDepth},
                              {"items", {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}}}}}
            };
        };

        const auto add = [&](const char* name, std::string title, std::string description,
                             Json properties, Json required, F flags) {
            Binding binding;
            binding.self = this;
            binding.name = name;
            bindings_.push_back(std::move(binding));
            auto& stored = bindings_.back();
            const auto schema = Json{
                {"type", "object"},
                {"additionalProperties", false},
                {"properties", std::move(properties)},
                {"required", std::move(required)}
            }.dump();
            AnomalyMcpToolSpecV1 spec{sizeof(spec)};
            spec.domain = ANOMALY_MCP_DOMAIN_V1_WORKER;
            spec.flags = flags;
            spec.name = StringView(name);
            spec.title = StringView(title);
            spec.description = StringView(description);
            spec.input_schema = StringView(schema);
            if (service_->register_tool(service_->user, &spec, Invoke, &stored, &stored.handle).code != 0)
                throw std::runtime_error("MCP tool registration failed");
        };

        const auto& localizer = c_.localizer;
        try {
            add("status",
                localizer.Text("mcp.status", "Inspector status"),
                localizer.Text("mcp.status.description", "Read Object Inspector readiness, world/controller/pawn indices, currently focused UI object tab, CreativeMode selection snapshot, active hooks count and whether MCP write/invoke is enabled"),
                Json::object(), Json::array(), read);

            add("objects.search",
                localizer.Text("mcp.objects_search", "Search UE5 objects"),
                localizer.Text("mcp.objects_search.description", "Search live GObjects by name/path substring, class filter, CDO-only filter or outer GObjects index with pagination"),
                {
                    {"query", {{"type", "string"}, {"maxLength", 256}}},
                    {"class_filter", {{"type", "string"}, {"maxLength", 256}}},
                    {"cdo_only", {{"type", "boolean"}}},
                    {"outer_index", {{"type", "integer"}, {"minimum", 0}}},
                    {"page", {{"type", "integer"}, {"minimum", 0}}},
                    {"start_index", {{"type", "integer"}, {"minimum", 0}}}
                }, Json::array(), read);

            add("world.actors",
                localizer.Text("mcp.world_actors", "List world actors"),
                localizer.Text("mcp.world_actors.description", "List live AActors in the current UWorld levels with optional name and class filters and pagination"),
                {
                    {"query", {{"type", "string"}, {"maxLength", 256}}},
                    {"class_filter", {{"type", "string"}, {"maxLength", 256}}},
                    {"page", {{"type", "integer"}, {"minimum", 0}}}
                }, Json::array(), read);

            add("objects.open",
                localizer.Text("mcp.objects_open", "Pin UE5 object"),
                localizer.Text("mcp.objects_open.description", "Resolve a live UObject by GObjects index or exact UE object path and return a pinned object_token for inspection, hooking or invocation"),
                {
                    {"index", {{"type", "integer"}, {"minimum", 0}}},
                    {"path", {{"type", "string"}, {"minLength", 1}, {"maxLength", 512}}}
                }, Json::array(), read);

            {
                auto p = target_props();
                p["tab"] = {{"type", "string"}, {"enum", Json::array({"properties", "methods"})}};
                p["filter"] = {{"type", "string"}, {"maxLength", 256}};
                p["page"] = {{"type", "integer"}, {"minimum", 0}};
                p["prop_page"] = {{"type", "integer"}, {"minimum", 0}};
                p["method_page"] = {{"type", "integer"}, {"minimum", 0}};
                p["array_page"] = {{"type", "integer"}, {"minimum", 0}};
                p["own_only"] = {{"type", "boolean"}};
                p["callable_only"] = {{"type", "boolean"}};
                p["enum_prop"] = {{"type", "string"}, {"maxLength", 256}};
                add("objects.inspect",
                    localizer.Text("mcp.objects_inspect", "Inspect UE5 object"),
                    localizer.Text("mcp.objects_inspect.description", "Read reflected properties, component tree, nested structs, TArray/TMap/TSet elements, enum options, class hierarchy or callable methods for a live UObject identified by object_token, index or path"),
                    std::move(p), Json::array(), read);
            }

            add("pick.world",
                localizer.Text("mcp.pick_world", "Pick 3D world objects"),
                localizer.Text("mcp.pick_world.description", "Raycast the 3D game world at screen coordinates (defaults to current cursor position) and return hit Actors, Components, bones and distances"),
                {
                    {"screen_x", {{"type", "number"}}},
                    {"screen_y", {{"type", "number"}}},
                    {"filter_junk", {{"type", "boolean"}}},
                    {"include_obb", {{"type", "boolean"}}}
                }, Json::array(), read);

            add("pick.ui",
                localizer.Text("mcp.pick_ui", "Pick UMG widgets"),
                localizer.Text("mcp.pick_ui.description", "List visible UMG UserWidgets under the cursor, or set all_visible=true with optional filter/limit to search all visible UI widgets on screen"),
                {
                    {"all_visible", {{"type", "boolean"}}},
                    {"filter", {{"type", "string"}, {"maxLength", 256}}},
                    {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 512}}}
                }, Json::array(), read);

            add("hooks.list",
                localizer.Text("mcp.hooks_list", "List ProcessEvent watches and log"),
                localizer.Text("mcp.hooks_list.description", "Read active ProcessEvent call watch rules, hit counts and recent captured calls with arguments"),
                {
                    {"filter", {{"type", "string"}, {"maxLength", 256}}},
                    {"limit", {{"type", "integer"}, {"minimum", 1}, {"maximum", 120}}}
                }, Json::array(), read);

            {
                auto p = target_props();
                p["owner"] = {{"type", "string"}, {"maxLength", 256}};
                p["method"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
                p["object_only"] = {{"type", "boolean"}};
                add("hooks.watch",
                    localizer.Text("mcp.hooks_watch", "Watch ProcessEvent calls"),
                    localizer.Text("mcp.hooks_watch.description", "Add a ProcessEvent call watch rule for a specific method or wildcard '*' on a target object (object_token/index/path), or across all instances of an owner class"),
                    std::move(p), Json::array({"method"}), write);
            }

            add("hooks.remove",
                localizer.Text("mcp.hooks_remove", "Remove ProcessEvent watch"),
                localizer.Text("mcp.hooks_remove.description", "Remove an active ProcessEvent watch rule by rule id"),
                {
                    {"id", {{"type", "integer"}, {"minimum", 1}}}
                }, Json::array({"id"}), write);

            add("hooks.configure",
                localizer.Text("mcp.hooks_configure", "Configure ProcessEvent monitor"),
                localizer.Text("mcp.hooks_configure.description", "Pause or resume capture, toggle Tick filtering, clear captured log entries or remove all watch rules"),
                {
                    {"paused", {{"type", "boolean"}}},
                    {"ignore_tick", {{"type", "boolean"}}},
                    {"clear_log", {{"type", "boolean"}}},
                    {"clear_all", {{"type", "boolean"}}}
                }, Json::array(), write);

            {
                auto p = target_props();
                p["prop"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
                p["type"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 128}};
                p["value"] = Json::object();
                add("properties.write",
                    localizer.Text("mcp.properties_write", "Write reflected property"),
                    localizer.Text("mcp.properties_write.description", "Write a reflected property or container element on a live UObject with automatic original-value backup; requires 'Allow MCP write/invoke' enabled in Object Inspector"),
                    std::move(p), Json::array({"prop", "type", "value"}), write);
            }

            {
                auto p = target_props();
                p["prop"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
                p["all"] = {{"type", "boolean"}};
                add("properties.restore",
                    localizer.Text("mcp.properties_restore", "Restore modified properties"),
                    localizer.Text("mcp.properties_restore.description", "Restore one modified property (prop) or all modified properties (all=true) on a live UObject back to their backed-up original values; requires 'Allow MCP write/invoke' enabled in Object Inspector"),
                    std::move(p), Json::array(), write);
            }

            {
                auto p = target_props();
                p["owner"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
                p["method"] = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
                p["args"] = {{"type", "array"}, {"maxItems", 32}};
                add("methods.invoke",
                    localizer.Text("mcp.methods_invoke", "Invoke UE5 method"),
                    localizer.Text("mcp.methods_invoke.description", "Invoke a reflected UFunction via ProcessEvent on the Game thread and return its value, out parameters and returned object/array details; requires 'Allow MCP write/invoke' enabled in Object Inspector"),
                    std::move(p), Json::array({"owner", "method"}), destructive);
            }

            accepting_.store(true);
            return true;
        } catch (...) {
            accepting_.store(false);
            const AnomalyMcpServiceV1* s{};
            {
                std::scoped_lock lock(replies_mutex_);
                s = service_;
                service_ = nullptr;
                scheduler_ = nullptr;
                replies_.clear();
                reply_scheduled_ = false;
            }
            if (s && s->release_tool) {
                for (auto& binding : bindings_) {
                    if (binding.handle.id) {
                        static_cast<void>(s->release_tool(s->user, binding.handle));
                        binding.handle = {};
                    }
                }
            }
            return false;
        }
    }

    void Stop() noexcept {
        accepting_.store(false);
        const AnomalyMcpServiceV1* svc{};
        {
            std::scoped_lock lock(replies_mutex_);
            svc = service_;
            service_ = nullptr;
            scheduler_ = nullptr;
            replies_.clear();
            reply_scheduled_ = false;
        }
        if (svc && svc->release_tool) {
            for (auto& binding : bindings_) {
                if (binding.handle.id) {
                    static_cast<void>(svc->release_tool(svc->user, binding.handle));
                    binding.handle = {};
                }
            }
        }
        bindings_.clear();
        {
            std::scoped_lock lock(activity_mutex_);
            activity_log_.clear();
        }
        {
            std::scoped_lock lock(calls_mutex_);
            calls_.clear();
        }
    }

    void Tick() {
        if (!accepting_.load()) return;
        const AnomalyMcpServiceV1* svc{};
        {
            std::scoped_lock lock(replies_mutex_);
            svc = service_;
        }
        if (!svc || !svc->request_active) return;
        for (int processed = 0; processed < 4; ++processed) {
            std::optional<CallRequest> call;
            {
                std::scoped_lock lock(calls_mutex_);
                if (calls_.empty()) break;
                call = std::move(calls_.front());
                calls_.pop_front();
            }
            std::int32_t active{};
            if (svc->request_active(svc->user, call->request, &active).code != 0 || !active) continue;
            try {
                ReplyData(call->request, Execute(call->name, call->arguments), false);
            } catch (const std::exception& error) {
                ReplyData(call->request, {{"error", {{"code", "operation_failed"}, {"message", error.what()}}}}, true);
            } catch (...) {
                ReplyData(call->request, {{"error", {{"code", "operation_failed"},
                    {"message", c_.localizer.Text("mcp.error_failed", "Inspector MCP operation failed")}}}}, true);
            }
        }
    }

private:
    static bool ContainsCaseInsensitive(std::string_view haystack, std::string_view needle) noexcept {
        if (needle.empty()) return true;
        if (needle.size() > haystack.size()) return false;
        for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
            bool match = true;
            for (std::size_t j = 0; j < needle.size(); ++j) {
                const auto a = static_cast<unsigned char>(haystack[i + j]);
                const auto b = static_cast<unsigned char>(needle[j]);
                const auto la = (a >= 'A' && a <= 'Z') ? static_cast<unsigned char>(a - 'A' + 'a') : a;
                const auto lb = (b >= 'A' && b <= 'Z') ? static_cast<unsigned char>(b - 'A' + 'a') : b;
                if (la != lb) { match = false; break; }
            }
            if (match) return true;
        }
        return false;
    }

    void RequireReady() const {
        if (!c_.backend.ready || !c_.backend.engine)
            throw std::runtime_error(c_.localizer.Text("mcp.error_not_ready", "UE5 reflection engine is not ready in this session"));
    }

    void RequireWriteEnabled() const {
        if (!c_.mcp_write_enabled.load())
            throw std::runtime_error(c_.localizer.Text("mcp.error_write_disabled",
                "MCP write and invoke tools are disabled; enable 'Allow MCP write/invoke' in Object Inspector first"));
    }

    std::uint64_t PinTargetToken(const Json& args, bool required) {
        if (args.contains("object_token") && args.at("object_token").is_number_unsigned()) {
            const auto tok = args.at("object_token").get<std::uint64_t>();
            if (tok > 0) return tok;
        }
        if (args.contains("index") && args.at("index").is_number_integer()) {
            const auto idx = args.at("index").get<std::int64_t>();
            if (idx < 0) throw std::invalid_argument(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            const auto opened = object_inspector::backend::OpenObjectAction(c_.backend, Json{{"index", idx}});
            if (!opened.value("ok", false))
                throw std::runtime_error(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            return opened.at("token").get<std::uint64_t>();
        }
        if (args.contains("path") && args.at("path").is_string()) {
            const auto path = args.at("path").get<std::string>();
            if (path.empty()) throw std::invalid_argument(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            const auto addr = c_.backend.engine->Find(path);
            if (!addr) throw std::runtime_error(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            const auto idx = c_.backend.engine->Member<std::int32_t>(addr, "object.internalIndex");
            const auto opened = object_inspector::backend::OpenObjectAction(c_.backend, Json{{"index", idx}});
            if (!opened.value("ok", false))
                throw std::runtime_error(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            return opened.at("token").get<std::uint64_t>();
        }
        if (required)
            throw std::invalid_argument(c_.localizer.Text("mcp.error_missing_target", "Provide object_token, index or path"));
        return 0;
    }

    Json BuildTargetQuery(const Json& args, bool require_target) {
        Json q = Json::object();
        const auto token = PinTargetToken(args, require_target);
        if (token) q["objectToken"] = token;
        if (args.contains("node") && args.at("node").is_string()) q["node"] = args.at("node");
        if (args.contains("ref_path") && args.at("ref_path").is_array()) q["path"] = args.at("ref_path");
        return q;
    }

    void RecordActivity(std::string kind, std::uint64_t token, const Json& q,
                        std::string focus_prop, std::string focus_method, std::string summary, bool ok) {
        if (!token || !c_.backend.engine) return;
        std::string obj_name, obj_type;
        try {
            if (const auto addr = object_inspector::backend::ResolveToken(c_.backend, *c_.backend.engine, token)) {
                obj_name = c_.backend.engine->Name(addr);
                obj_type = c_.backend.engine->Name(c_.backend.engine->Class(addr));
            }
        } catch (...) {}
        std::vector<std::string> ref_path;
        if (q.contains("path") && q.at("path").is_array()) {
            for (const auto& hop : q.at("path")) {
                if (hop.is_string() && !hop.get_ref<const std::string&>().empty())
                    ref_path.push_back(hop.get<std::string>());
            }
        }
        const auto cleared_seq = c_.mcp_activity_cleared_seq.load();
        const auto seq = c_.mcp_activity_seq.fetch_add(1) + 1;
        auto snap = std::make_shared<McpActivitySnapshot>();
        {
            std::scoped_lock lock(activity_mutex_);
            while (!activity_log_.empty() && activity_log_.back().seq <= cleared_seq) activity_log_.pop_back();
            activity_log_.push_front({
                seq, std::move(kind), token, std::move(obj_name), std::move(obj_type),
                q.value("node", std::string{}), std::move(ref_path),
                std::move(focus_prop), std::move(focus_method), std::move(summary), ok
            });
            while (activity_log_.size() > 12) activity_log_.pop_back();
            snap->items.assign(activity_log_.begin(), activity_log_.end());
        }
        c_.mcp_activity.store(std::move(snap));
    }

    Json Execute(const std::string& name, const Json& args) {
        if (name == "status") {
            const bool engine_ready = c_.backend.ready && c_.backend.engine != nullptr;
            const auto world_addr = engine_ready ? c_.backend.engine->World() : object_inspector::Address{};
            const auto ctrl_addr = engine_ready ? c_.backend.engine->Controller() : object_inspector::Address{};
            std::int32_t world_idx{-1}, ctrl_idx{-1}, pawn_idx{-1};
            if (engine_ready) {
                if (world_addr) { try { world_idx = c_.backend.engine->Member<std::int32_t>(world_addr, "object.internalIndex"); } catch (...) {} }
                if (ctrl_addr) { try { ctrl_idx = c_.backend.engine->Member<std::int32_t>(ctrl_addr, "object.internalIndex"); } catch (...) {} }
                if (c_.nte_player && c_.nte_player->get_object_handles) {
                    AnomalyGenerationHandleV1 pawn{}, ctrl{};
                    if (c_.nte_player->get_object_handles(c_.nte_player->user, &pawn, &ctrl).code == 0 && pawn.id) {
                        try {
                            if (const auto pa = c_.backend.engine->Resolve(pawn))
                                pawn_idx = c_.backend.engine->Member<std::int32_t>(pa, "object.internalIndex");
                        } catch (...) {}
                    }
                }
            }
            Json ui_focus_json = nullptr;
            Json open_tabs_json = Json::array();
            if (const auto focus = c_.ui_focus.load()) {
                for (const auto& ot : focus->open_tabs) {
                    open_tabs_json.push_back({
                        {"object_token", ot.token},
                        {"name", ot.title},
                        {"type", ot.type},
                        {"is_pick_tab", ot.pick_slot}
                    });
                }
                ui_focus_json = {
                    {"active_mode", focus->active_mode},
                    {"object_token", focus->object_token},
                    {"name", focus->name},
                    {"type", focus->type},
                    {"node", focus->node},
                    {"ref_path", focus->ref_path},
                    {"tab", focus->tab == 1 ? "methods" : "properties"}
                };
            }
            Json creative_sel = nullptr;
            {
                std::scoped_lock lock(c_.bridge_mutex);
                if (c_.last_bridge.is_object() && !c_.last_bridge.empty()) {
                    creative_sel = {
                        {"state", c_.last_bridge.value("state", std::string{})},
                        {"asset", c_.last_bridge.value("asset", std::string{})},
                        {"actor_index", c_.last_bridge.value("actorIndex", -1)},
                        {"component_index", c_.last_bridge.value("componentIndex", -1)}
                    };
                }
            }
            return {
                {"ready", engine_ready},
                {"world_ready", world_addr != 0},
                {"has_controller", ctrl_addr != 0},
                {"world_index", world_idx},
                {"controller_index", ctrl_idx},
                {"pawn_index", pawn_idx},
                {"ui_focus", std::move(ui_focus_json)},
                {"open_tabs", std::move(open_tabs_json)},
                {"creative_selection", std::move(creative_sel)},
                {"mcp_write_enabled", c_.mcp_write_enabled.load()},
                {"bridge_available", c_.bridge_available.load()},
                {"process_event_available", c_.backend.inspector_pe != nullptr && c_.backend.inspector_pe->struct_size >= sizeof(*c_.backend.inspector_pe)},
                {"hook_count", c_.backend.inspector_hooks.size()},
                {"hook_paused", c_.backend.inspector_hook_paused},
                {"hook_log_count", c_.backend.inspector_hook_log.size()},
                {"pinned_object_count", c_.backend.inspector_pinned.size()},
                {"modified_property_count", c_.backend.inspector_field_backups.size()}
            };
        }

        RequireReady();

        if (name == "objects.search") {
            Json q{{"action", "search_objects"}};
            if (args.contains("query")) q["query"] = args.at("query");
            if (args.contains("class_filter")) q["classFilter"] = args.at("class_filter");
            if (args.contains("cdo_only")) q["cdoOnly"] = args.at("cdo_only");
            if (args.contains("outer_index")) q["outerIndex"] = args.at("outer_index");
            if (args.contains("page")) q["page"] = args.at("page");
            if (args.contains("start_index")) q["startIndex"] = args.at("start_index");
            return object_inspector::backend::HandleRequest(c_.backend, q, nullptr).value("search", Json::object());
        }

        if (name == "world.actors") {
            Json q{{"action", "list_world_actors"}};
            if (args.contains("query")) q["query"] = args.at("query");
            if (args.contains("class_filter")) q["classFilter"] = args.at("class_filter");
            if (args.contains("page")) q["page"] = args.at("page");
            return object_inspector::backend::HandleRequest(c_.backend, q, nullptr).value("worldActors", Json::object());
        }

        if (name == "objects.open") {
            Json q{{"action", "open_object"}};
            if (args.contains("index") && args.at("index").is_number_integer()) {
                q["index"] = args.at("index");
            } else if (args.contains("path") && args.at("path").is_string()) {
                const auto addr = c_.backend.engine->Find(args.at("path").get<std::string>());
                if (!addr) throw std::runtime_error(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
                q["index"] = c_.backend.engine->Member<std::int32_t>(addr, "object.internalIndex");
            } else {
                throw std::invalid_argument(c_.localizer.Text("mcp.error_missing_target", "Provide object_token, index or path"));
            }
            auto opened = object_inspector::backend::HandleRequest(c_.backend, q, nullptr).value("opened", Json::object());
            if (!opened.value("ok", false))
                throw std::runtime_error(c_.localizer.Text("mcp.error_target", "Invalid or stale target object"));
            opened.erase("clipboard");
            opened.erase("reusePickTab");
            opened.erase("openMethod");
            return opened;
        }

        if (name == "objects.inspect") {
            Json q = BuildTargetQuery(args, true);
            if (args.contains("tab")) q["tab"] = args.at("tab");
            if (args.contains("filter")) q["filter"] = args.at("filter");
            if (args.contains("page")) q["page"] = args.at("page");
            if (args.contains("prop_page")) q["propPage"] = args.at("prop_page");
            if (args.contains("method_page")) q["methodPage"] = args.at("method_page");
            if (args.contains("array_page")) q["arrayPage"] = args.at("array_page");
            if (args.contains("own_only")) q["ownOnly"] = args.at("own_only");
            if (args.contains("callable_only")) q["callableOnly"] = args.at("callable_only");
            if (args.contains("enum_prop")) q["enumProp"] = args.at("enum_prop");
            return object_inspector::backend::HandleRequest(c_.backend, q, nullptr);
        }

        if (name == "pick.world") {
            Json q{{"action", "pick_world"},
                   {"filterJunk", args.value("filter_junk", true)},
                   {"includeObb", args.value("include_obb", false)}};
            if (args.contains("screen_x") && args.contains("screen_y")) {
                q["hasScreen"] = true;
                q["screenX"] = args.at("screen_x");
                q["screenY"] = args.at("screen_y");
            } else {
                q["hasScreen"] = c_.has_mouse_pos.load();
                q["screenX"] = c_.last_mouse_x.load();
                q["screenY"] = c_.last_mouse_y.load();
            }
            return object_inspector::backend::HandleRequest(c_.backend, q, nullptr).value("worldPick", Json::object());
        }

        if (name == "pick.ui") {
            Json q{{"action", "pick_ui"}};
            if (args.contains("all_visible")) q["allVisible"] = args.at("all_visible");
            if (args.contains("filter")) q["filter"] = args.at("filter");
            if (args.contains("limit")) q["limit"] = args.at("limit");
            return object_inspector::backend::HandleRequest(c_.backend, q, nullptr).value("uiPick", Json::object());
        }

        if (name == "hooks.list") {
            auto hooks = object_inspector::backend::HandleRequest(c_.backend, Json{{"action", "hook_poll"}}, nullptr).value("hooks", Json::object());
            const auto filter = args.value("filter", std::string{});
            const std::size_t limit = std::clamp<std::size_t>(args.value("limit", std::size_t{60}), 1, 120);
            if (hooks.contains("events") && hooks.at("events").is_array()) {
                Json filtered = Json::array();
                const auto& evs = hooks.at("events");
                for (auto it = evs.rbegin(); it != evs.rend() && filtered.size() < limit; ++it) {
                    if (!filter.empty()) {
                        const auto text = it->value("object", std::string{}) + " " + it->value("type", std::string{}) +
                                          " " + it->value("method", std::string{}) + " " + it->value("args", std::string{});
                        if (!ContainsCaseInsensitive(text, filter)) continue;
                    }
                    filtered.push_back(*it);
                }
                hooks["events"] = std::move(filtered);
            }
            return hooks;
        }

        if (name == "hooks.watch") {
            const auto method = args.at("method").get<std::string>();
            const bool has_target = args.contains("object_token") || args.contains("index") || args.contains("path");
            Json q = BuildTargetQuery(args, method == "*" || args.value("object_only", false));
            q["action"] = "hook_add";
            q["method"] = method;
            if (args.contains("owner")) q["owner"] = args.at("owner");
            q["objectOnly"] = args.value("object_only", has_target);
            const auto res = object_inspector::backend::HandleRequest(c_.backend, q, nullptr);
            if (!res.value("applied", false))
                throw std::runtime_error(c_.localizer.Text("mcp.error_hook", "Failed to add ProcessEvent watch rule"));
            return res.value("hooks", Json::object());
        }

        if (name == "hooks.remove") {
            const auto res = object_inspector::backend::HandleRequest(
                c_.backend, Json{{"action", "hook_remove"}, {"id", args.at("id")}}, nullptr);
            if (!res.value("applied", false))
                throw std::runtime_error(c_.localizer.Text("mcp.error_hook_remove", "Watch rule not found"));
            return res.value("hooks", Json::object());
        }

        if (name == "hooks.configure") {
            if (args.contains("paused") || args.contains("ignore_tick")) {
                Json q{{"action", "hook_pause"}};
                if (args.contains("paused")) q["paused"] = args.at("paused");
                if (args.contains("ignore_tick")) q["ignoreTick"] = args.at("ignore_tick");
                static_cast<void>(object_inspector::backend::HandleRequest(c_.backend, q, nullptr));
            }
            if (args.value("clear_all", false)) {
                static_cast<void>(object_inspector::backend::HandleRequest(
                    c_.backend, Json{{"action", "hook_clear"}, {"logOnly", false}}, nullptr));
            } else if (args.value("clear_log", false)) {
                static_cast<void>(object_inspector::backend::HandleRequest(
                    c_.backend, Json{{"action", "hook_clear"}, {"logOnly", true}}, nullptr));
            }
            return object_inspector::backend::HandleRequest(c_.backend, Json{{"action", "hook_poll"}}, nullptr).value("hooks", Json::object());
        }

        if (name == "properties.write") {
            RequireWriteEnabled();
            Json q = BuildTargetQuery(args, true);
            q["action"] = "write_prop";
            q["prop"] = args.at("prop");
            q["type"] = args.at("type");
            q["value"] = args.at("value");
            const auto res = object_inspector::backend::HandleRequest(c_.backend, q, nullptr);
            const bool applied = res.value("applied", false);
            if (applied) {
                const auto prop_name = args.at("prop").get<std::string>();
                auto val_s = args.at("value").is_string() ? args.at("value").get<std::string>() : args.at("value").dump();
                if (val_s.size() > 48) val_s = val_s.substr(0, 45) + "...";
                RecordActivity("write", q.value("objectToken", std::uint64_t{0}), q,
                               prop_name, {}, prop_name + " = " + val_s, applied);
            }
            return {
                {"applied", applied},
                {"objectToken", q.value("objectToken", std::uint64_t{0})},
                {"state", res.value("state", std::string{})},
                {"modifiedProps", res.value("modifiedProps", Json::object())}
            };
        }

        if (name == "properties.restore") {
            RequireWriteEnabled();
            const bool restore_all = args.value("all", false);
            if (!restore_all && !args.contains("prop"))
                throw std::invalid_argument(c_.localizer.Text("mcp.error_restore_target", "Specify 'prop' or set 'all' to true"));
            Json q = BuildTargetQuery(args, true);
            std::string focus_prop;
            if (restore_all) {
                q["action"] = "restore_all_props";
            } else {
                focus_prop = args.at("prop").get<std::string>();
                q["action"] = "restore_prop";
                q["prop"] = focus_prop;
            }
            const auto res = object_inspector::backend::HandleRequest(c_.backend, q, nullptr);
            const bool applied = res.value("applied", false);
            if (applied) {
                RecordActivity("restore", q.value("objectToken", std::uint64_t{0}), q,
                               focus_prop, {}, restore_all ? "*" : focus_prop, applied);
            }
            return {
                {"applied", applied},
                {"objectToken", q.value("objectToken", std::uint64_t{0})},
                {"state", res.value("state", std::string{})},
                {"modifiedProps", res.value("modifiedProps", Json::object())}
            };
        }

        if (name == "methods.invoke") {
            RequireWriteEnabled();
            Json q = BuildTargetQuery(args, true);
            q["action"] = "invoke_method";
            q["owner"] = args.at("owner");
            q["method"] = args.at("method");
            q["args"] = args.contains("args") ? args.at("args") : Json::array();
            const auto res = object_inspector::backend::HandleRequest(c_.backend, q, nullptr);
            auto inv = res.value("invokeResult", Json::object());
            const auto tok = q.value("objectToken", std::uint64_t{0});
            inv["objectToken"] = tok;
            const auto mname = args.at("method").get<std::string>();
            auto val_s = inv.value("value", std::string{});
            if (val_s.size() > 48) val_s = val_s.substr(0, 45) + "...";
            RecordActivity("invoke", tok, q, {}, mname,
                           mname + "()" + (val_s.empty() ? std::string{} : (" -> " + val_s)),
                           inv.value("ok", false));
            return inv;
        }

        throw std::invalid_argument(c_.localizer.Text("mcp.error_unknown", "Unknown MCP tool"));
    }

    void ReplyData(AnomalyGenerationHandleV1 request, Json data, bool error) {
        const AnomalySchedulerServiceV1* sched{};
        bool schedule{};
        {
            std::scoped_lock lock(replies_mutex_);
            sched = scheduler_;
            if (!sched || !sched->schedule) return;
            replies_.push_back({request, std::move(data), error});
            schedule = !reply_scheduled_;
            reply_scheduled_ = true;
        }
        if (schedule) {
            AnomalyGenerationHandleV1 task{};
            if (sched->schedule(sched->user, 0, Flush, this, &task).code != 0) {
                std::scoped_lock lock(replies_mutex_);
                reply_scheduled_ = false;
                replies_.clear();
            }
        }
    }

    static void ANOMALY_CALL Invoke(void* raw, AnomalyGenerationHandleV1 request, AnomalyStringViewV1 arguments) noexcept {
        if (!raw) return;
        auto& binding = *static_cast<Binding*>(raw);
        if (!binding.self) return;
        auto& self = *binding.self;
        try {
            if (!self.accepting_.load()) {
                self.ReplyData(request, {{"error", {{"code", "tools_initializing"}}}}, true);
                return;
            }
            if (arguments.size && !arguments.data) {
                self.ReplyData(request, {{"error", {{"code", "invalid_arguments"}}}}, true);
                return;
            }
            Json args = arguments.size ? Json::parse(arguments.data, arguments.data + arguments.size) : Json::object();
            if (!args.is_object()) {
                self.ReplyData(request, {{"error", {{"code", "invalid_arguments"}}}}, true);
                return;
            }
            bool full{};
            {
                std::scoped_lock lock(self.calls_mutex_);
                if (self.calls_.size() >= MaxQueuedCalls) full = true;
                else self.calls_.push_back({request, binding.name, std::move(args)});
            }
            if (full) {
                self.ReplyData(request, {{"error", {{"code", "queue_full"},
                    {"message", self.c_.localizer.Text("mcp.error_busy", "Inspector MCP request queue is full; retry shortly")}}}}, true);
            }
        } catch (const std::exception& error) {
            try { self.ReplyData(request, {{"error", {{"code", "invalid_arguments"}, {"message", error.what()}}}}, true); } catch (...) {}
        } catch (...) {
            try { self.ReplyData(request, {{"error", {{"code", "operation_failed"},
                {"message", self.c_.localizer.Text("mcp.error_failed", "Inspector MCP operation failed")}}}}, true); } catch (...) {}
        }
    }

    static void ANOMALY_CALL Flush(void* raw, AnomalyGenerationHandleV1) noexcept {
        if (!raw) return;
        auto& self = *static_cast<InspectorMcp*>(raw);
        try {
            std::vector<Reply> replies;
            const AnomalyMcpServiceV1* svc{};
            {
                std::scoped_lock lock(self.replies_mutex_);
                replies.swap(self.replies_);
                self.reply_scheduled_ = false;
                svc = self.service_;
            }
            if (!self.accepting_.load() || !svc || !svc->complete) return;
            for (const auto& reply : replies) {
                const auto text = reply.data.dump();
                std::string payload = Json{
                    {"content", Json::array({{{"type", "text"}, {"text", text}}})},
                    {"structuredContent", reply.data},
                    {"isError", reply.error}
                }.dump();
                if (payload.size() > MaxResultBytes) {
                    const Json err{{"error", {{"code", "response_too_large"},
                        {"message", self.c_.localizer.Text("mcp.error_too_large", "MCP tool response exceeded size limit; narrow your filter or page size")}}}};
                    payload = Json{
                        {"content", Json::array({{{"type", "text"}, {"text", err.dump()}}})},
                        {"structuredContent", err},
                        {"isError", true}
                    }.dump();
                }
                static_cast<void>(svc->complete(svc->user, reply.request, StringView(payload)));
            }
        } catch (...) {}
    }

    Inspector& c_;
    const AnomalyMcpServiceV1* service_{};
    const AnomalySchedulerServiceV1* scheduler_{};
    std::deque<Binding> bindings_;
    std::mutex activity_mutex_;
    std::deque<McpActivityItem> activity_log_;
    std::atomic<bool> accepting_{false};
    std::mutex calls_mutex_;
    std::deque<CallRequest> calls_;
    std::mutex replies_mutex_;
    std::vector<Reply> replies_;
    bool reply_scheduled_{};
};
