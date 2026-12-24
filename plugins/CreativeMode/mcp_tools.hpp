#pragma once
// Included after the private editor command helpers in plugin.cpp.
#include "creative_mcp_guide.hpp"
class CreativeMcp {
    using Json = nlohmann::json;
    static constexpr std::uint32_t CaptureTimeoutMs = 12000;
    struct SceneImage : std::enable_shared_from_this<SceneImage> {
        CreativeMcp* owner{};
        Handle request{},world{},target{},texture{};
        Pose camera;
        Vector look_at{};
        std::uint32_t width{960},height{540};
        float fov{70};
        bool inherit_vignette{};
        std::uint64_t ready_frame{},deadline{};
        std::atomic_bool queued{},done{},finished{};
    };
    struct CollisionReport {
        Handle request{},world{};
        std::uint64_t revision{};
        std::vector<LiveItem> items;
        Handle pawn_actor{};
        std::size_t checked{};
        Json overlaps = Json::array();
    };
    enum class Phase { idle,queue,selection,file_import,preview,placing,file_export };
    struct Binding { CreativeMcp* self{}; std::string name; Handle handle; bool read_only{}; };
    struct CallRequest { Handle request,world; std::string name; Json arguments; bool read_only{}; };
    struct Reply { Handle request; Json data; bool error{}; };
    struct Job {
        std::uint64_t id{}; std::string operation,state{"idle"},error,path;
        Handle world; Phase phase{Phase::idle}; std::size_t initial{},total{};
        std::vector<std::uint64_t> ids;
        std::uint64_t first_new_id{};
        std::vector<std::uint64_t> created_ids;
        std::size_t completed{};
        Json pose;
        bool relative{},anchor{},dry_surfaces{};
        Settings settings;
        std::shared_ptr<const Blueprint> blueprint;
    } job_;
public:
    explicit CreativeMcp(Context& context) : c_(context) {}
    bool EditingScene() const { return job_.phase != Phase::idle || collision_report_ != nullptr; }
    ~CreativeMcp() { Stop(); }
    bool Start(const AnomalyHostApiV1* host) {
        const anomaly::sdk::Host services(host);
        service_ = services.QuerySized<AnomalyMcpServiceV1>(ANOMALY_MCP_SERVICE_V1_ID);
        scheduler_ = services.QuerySized<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID);
        gpu_ = services.QuerySized<AnomalyGpuTextureServiceV1>(ANOMALY_GPU_TEXTURE_SERVICE_V1_ID,
            offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(AnomalyGpuTextureServiceV1::read_rgba8));
        texture_ = services.QuerySized<AnomalyTextureServiceV1>(ANOMALY_TEXTURE_SERVICE_V1_ID);
        if (!service_ || !service_->register_tool || !service_->release_tool || !service_->complete || !service_->request_active || !scheduler_ || !scheduler_->schedule) return false;
        using F = AnomalyMcpToolFlagsV1;
        constexpr auto read = ANOMALY_MCP_TOOL_V1_READ_ONLY,write = ANOMALY_MCP_TOOL_V1_NONE,remove = ANOMALY_MCP_TOOL_V1_DESTRUCTIVE;
        const auto array = Json{{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"}}}};
        const auto pose = Json{{"type","object"},{"additionalProperties",false},{"properties",{{"position",array},{"rotation",array},{"scale",array}}}};
        const auto ids = Json{{"type","array"},{"maxItems",Limits::MaximumSceneItems},{"items",{{"type","integer"},{"minimum",1}}}};
        const auto page = Json{{"offset",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",128}}}};
        const auto custom_data_schema = Json{{"type","array"},{"maxItems",MaxCustomDataFloats},{"items",{{"type","number"}}}};
        const auto variant_schema = Json{{"type","integer"},{"minimum",0},{"maximum",32}};
        const auto light_color = Json{{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"},{"minimum",0},{"maximum",1}}}};
        const auto light_offset = Json{{"type","array"},{"minItems",3},{"maxItems",3},{"items",{{"type","number"},{"minimum",-100000},{"maximum",100000}}}};
        const auto light_settings = Json{{"type","object"},{"additionalProperties",false},
            {"required",Json::array({"intensity","radius","color","offset","enabled","shadows"})},{"properties",{
                {"intensity",{{"type","number"},{"minimum",0},{"maximum",1000000}}},
                {"radius",{{"type","number"},{"minimum",1},{"maximum",20000}}},
                {"color",light_color},{"offset",light_offset},{"enabled",{{"type","boolean"}}},{"shadows",{{"type","boolean"}}}}}};
        const auto light_schema = Json{{"anyOf",Json::array({light_settings,Json{{"type","null"}}})}};
        const auto source_lights_schema = Json{{"type","array"},{"maxItems",MaxSourceLights},{"items",{
            {"type","object"},{"additionalProperties",false},{"required",Json::array({"asset","object","offset","rotation","enabled"})},
            {"properties",{{"asset",{{"type","string"},{"maxLength",512}}},{"object",{{"type","string"},{"maxLength",1024}}},
                {"offset",light_offset},{"rotation",array},{"enabled",{{"type","boolean"}}}}}}}};
        const auto mesh_source_settings = Json{{"type","object"},{"additionalProperties",false},{"required",Json::array({"asset","object"})},
            {"properties",{{"asset",{{"type","string"},{"maxLength",512}}},{"object",{{"type","string"},{"maxLength",1024}}}}}};
        const auto mesh_source_schema = Json{{"anyOf",Json::array({mesh_source_settings,Json{{"type","null"}}})}};
        const auto grid_side = Json{{"type","integer"},{"minimum",2},{"maximum",Terrain::MaxSide}};
        const auto distance_cm = Json{{"type","number"},{"minimum",1},{"maximum",100000}};
        const auto grid = Json{{"type","object"},{"additionalProperties",false},
            {"required",Json::array({"columns","rows","spacing","heights"})},{"properties",{
                {"columns",grid_side},{"rows",grid_side},{"spacing",distance_cm},{"uv_scale",distance_cm},
                {"border",{{"type","integer"},{"minimum",0},{"maximum",1}}},
                {"material_slot",{{"type","integer"},{"minimum",0},{"maximum",255}}},
                {"heights",{{"type","array"},{"minItems",4},{"maxItems",Terrain::MaxSamples},
                    {"items",{{"type","number"},{"minimum",-10000000},{"maximum",10000000}}}}}
            }}};
        const auto numbers = [](int length) {
            return Json{{"type","array"},{"minItems",length},{"maxItems",length},{"items",{{"type","number"}}}};
        };
        const auto strip = Json{{"type","object"},{"additionalProperties",false},{"required",Json::array({"columns","strip"})},
            {"properties",{{"columns",grid_side},{"border",{{"type","integer"},{"minimum",0},{"maximum",1}}},
                {"material_slot",{{"type","integer"},{"minimum",0},{"maximum",255}}},{"uv_scale",distance_cm},
                {"strip_uv",numbers(4)},{"strip",{{"type","array"},{"minItems",2},{"maxItems",Terrain::MaxSide+2},{"items",numbers(6)}}}}}};
        const auto terrain = Json{{"anyOf",Json::array({grid,strip})}};
        const auto fit = Json{{"type","object"},{"additionalProperties",false},{"required",Json::array({"ids","pose","terrain"})},
            {"properties",{{"ids",ids},{"pose",pose},{"terrain",terrain},{"asset",{{"type","string"},{"maxLength",512}}}}}};
        const auto object = Json{{"type","object"},{"additionalProperties",false},{"required",Json::array({"asset"})},{"properties",{
            {"asset",{{"type","string"},{"maxLength",512}}},{"pose",pose},{"collision",{{"type","boolean"}}},{"hidden",{{"type","boolean"}}},
            {"dry_surface",{{"type","boolean"}}},
            {"variant",variant_schema},{"custom_data",custom_data_schema},{"light",light_schema},{"source_lights",source_lights_schema},{"mesh_source",mesh_source_schema},
            {"furniture_class",{{"type","string"},{"maxLength",512}}},{"terrain",terrain},
            {"placement",{{"type","string"},{"enum",Json::array({"raw","anchor","surface"})}}},
            {"align_surface",{{"type","boolean"}}},{"ignore_placed",{{"type","boolean"}}}}}};
        const auto add = [&](const char* name,const char* key,const char* title,const char* description,Json properties,Json required,F flags = ANOMALY_MCP_TOOL_V1_NONE) {
            Binding binding; binding.self = this; binding.name = name; binding.read_only = (flags & read) != 0;
            bindings_.push_back(std::move(binding)); auto& stored = bindings_.back();
            const auto localized_title = c_.localizer.Text(key,title);
            auto localized_description = c_.localizer.Text(std::string(key)+".description",description);
            if (!(flags & ANOMALY_MCP_TOOL_V1_READ_ONLY)) localized_description += " " + c_.localizer.Text("mcp.scope_notice",
                "Scope: guide (once per world)");
            const auto schema = Json{{"type","object"},{"additionalProperties",false},{"properties",std::move(properties)},{"required",std::move(required)}}.dump();
            AnomalyMcpToolSpecV1 spec{sizeof(spec)}; spec.domain = ANOMALY_MCP_DOMAIN_V1_WORKER; spec.flags = flags;
            spec.name = StringView(name); spec.title = StringView(localized_title); spec.description = StringView(localized_description); spec.input_schema = StringView(schema);
            if (service_->register_tool(service_->user,&spec,Invoke,&stored,&stored.handle).code != 0) throw std::runtime_error("MCP tool registration failed");
        };
        try {
            add("status","mcp.status","Scene status","Read world readiness, job progress, selection, camera and undo/redo availability",Json::object(),Json::array(),read);
            add("scene.set_puddles","mcp.puddles","Global puddles","Persist whether to disable puddles worldwide without changing rainfall or weather",{
                {"disabled",{{"type","boolean"}}}},Json::array({"disabled"}),write);
            add("assets.inspect","mcp.asset_inspect","Inspect source asset","Load an asset without placing it and inspect named source objects through validated runtime reflection; poll while loading",{
                {"asset",{{"type","string"},{"maxLength",512}}},
                {"objects",{{"type","array"},{"minItems",1},{"maxItems",8},{"items",{{"type","string"},{"maxLength",1024}}}}}},Json::array({"asset"}),read);
            add("guide","mcp.guide","Scene editing guide","Read once per world session: scope, workflow, tool contracts and acceptance rules",Json::object(),Json::array(),read);
            add("scene.list","mcp.scene","List scene objects","List only CreativeMode-owned objects with stable IDs, exact world poses in centimeters and group hierarchy",page,Json::array(),read);
            add("scene.trace","mcp.trace","Trace world surface","Trace a ray, sweep a Pawn capsule or check a character floor vertically downward in cm. For character_floor set ignore_placed to false. Placed objects are ignored by default",{
                {"start",array},{"end",array},{"ignore_placed",{{"type","boolean"}}},{"trace_complex",{{"type","boolean"}}},
                {"character_floor",{{"type","boolean"}}},
                {"pawn_capsule",{{"type","object"},{"additionalProperties",false},{"required",Json::array({"radius","half_height"})},
                    {"properties",{{"radius",{{"type","number"},{"exclusiveMinimum",0}}},{"half_height",{{"type","number"},{"exclusiveMinimum",0}}}}}}}
            },Json::array({"start","end"}),read);
            add("scene.check_collision","mcp.collision","Report scene intersections","Report native world box sweeps for planned boxes, supplied object IDs or all placed objects, processed incrementally; intentional intersections may be valid and no object is modified",{
                {"ids",ids},{"boxes",{{"type","array"},{"minItems",1},{"maxItems",128},{"items",{{"type","object"},{"additionalProperties",false},{"required",Json::array({"center","extent"})},{"properties",{{"center",array},{"extent",array}}}}}}}},Json::array(),read);
            add("scene.capture","mcp.capture","Capture scene","Render a PNG from an independent camera without UI, widgets or lens vignette. Set inherit_vignette to keep the scene vignette. The player camera is unchanged.",{
                {"position",array},{"look_at",array},{"fov",{{"type","number"},{"minimum",15},{"maximum",120}}},
                {"inherit_vignette",{{"type","boolean"}}},
                {"width",{{"type","integer"},{"minimum",64},{"maximum",1920}}},
                {"height",{{"type","integer"},{"minimum",64},{"maximum",1080}}}},Json::array({"position","look_at"}),read);
            auto search = page; search["query"] = {{"type","string"},{"maxLength",256}}; search["category"] = {{"type","integer"},{"minimum",0},{"maximum",7}};
            add("catalog.search","mcp.catalog","Find model assets","Search the immutable version-cached model catalog; no live process or package scan",search,Json::array(),read);
            add("selection.set","mcp.select","Select objects","Select stable object IDs; complete outer groups are selected together unless expand_group is false",{{"ids",ids},{"mode",{{"type","string"},{"enum",Json::array({"replace","add","toggle"})}}},{"expand_group",{{"type","boolean"}}}},Json::array({"ids"}),write);
            add("objects.spawn","mcp.spawn","Place objects","Place objects in bounded batches asynchronously in one undo step; placement supports raw (default), anchor (compensated visual/surface pivot) or surface (raycast flush on surface with optional align_surface and ignore_placed); optional variant or custom_data sets style variant; poll status until the job completes. For a terrain grid, use raw placement, a static mesh material source and row-major heights in centimetres.",{{"items",{{"type","array"},{"minItems",1},{"maxItems",Limits::SpawnBatch},{"items",object}}}},Json::array({"items"}),write);
            add("terrain.fit","mcp.terrain_fit","Fit a continuous surface","Replace each list of placed IDs with one terrain grid or strip, retaining the first ID, group and collision setting. Strip rows hold left and right XYZ in local centimetres. Poll loading.",{
                {"items",{{"type","array"},{"minItems",1},{"maxItems",16},{"items",fit}}}
            },Json::array({"items"}),remove);
            add("terrain.brush","mcp.terrain_brush","Sculpt terrain","Raise or lower neighbouring axis-aligned terrain tiles with a smooth falloff. Supply all affected tile IDs, an XY centre, radius and signed height change in world centimetres.",{
                {"ids",{{"type","array"},{"minItems",1},{"maxItems",16},{"items",{{"type","integer"},{"minimum",1}}}}},
                {"center",{{"type","array"},{"minItems",2},{"maxItems",2},{"items",{{"type","number"}}}}},
                {"radius",distance_cm},{"delta",{{"type","number"},{"minimum",-100000},{"maximum",100000}}}
            },Json::array({"ids","center","radius","delta"}),write);
            add("objects.set_variant","mcp.variant","Set style variant","Set CustomPrimitiveData style variant (variant integer 0-32 or custom_data float array; 0 or empty resets default) on selected objects or supplied IDs; persists in layouts and blueprints and supports undo",{{"ids",ids},{"variant",variant_schema},{"custom_data",custom_data_schema},{"expand_group",{{"type","boolean"}}}},Json::array(),write);
            add("objects.set_light","mcp.light","Set lighting","Set or remove a real point light on placed objects; persists in layouts and blueprints and supports undo",{{"ids",ids},{"light",light_schema},{"expand_group",{{"type","boolean"}}}},Json::array({"light"}),write);
            add("objects.set_source_lights","mcp.source_lights","Restore original lighting","Recreate original light components from source assets on placed objects, preserving their lighting properties; poll while loading",{
                {"ids",ids},{"source_lights",source_lights_schema},{"mesh_source",mesh_source_schema},{"expand_group",{{"type","boolean"}}}},Json::array({"source_lights"}),write);
            add("objects.set_furniture","mcp.furniture","Restore furniture functionality","Omit furniture_class to bind known unbound meshes individually. Supply a matching class to replace, or an empty string to clear. Asset and collision overrides require an explicit furniture_class. Poll while loading.",{
                {"ids",ids},{"furniture_class",{{"type","string"},{"maxLength",512}}},{"asset",{{"type","string"},{"maxLength",512}}},
                {"collision",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}}},Json::array(),write);
            add("objects.furniture_info","mcp.furniture_info","Inspect furniture functionality","Inspect a placed furniture object's native components and interaction readiness",{{"id",{{"type","integer"},{"minimum",1}}}},Json::array({"id"}),read);
            add("objects.lighting_info","mcp.lighting_info","Inspect placed lighting","Read the placed mesh's lighting flags and its actual light components through validated reflection",{{"id",{{"type","integer"},{"minimum",1}}}},Json::array({"id"}),read);
            add("objects.capabilities","mcp.capabilities","List interaction and lighting capabilities","Read configured native interactions and light configuration, without interacting, initializing entries or verifying rendered effects; filters use stored bindings",{
                {"ids",ids},{"kind",{{"type","string"},{"enum",Json::array({"all","interactive","lights"})}}},
                {"offset",{{"type","integer"},{"minimum",0}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",32}}}},Json::array(),read);
            add("objects.game_ui","mcp.game_ui","Inspect furniture interface","Inspect the original active sleep or piano interface for an owned furniture object",{{"id",{{"type","integer"},{"minimum",1}}}},Json::array({"id"}),read);
            add("objects.close_ui","mcp.close_ui","Close furniture interface","Close the original active sleep or piano interface for an owned furniture object",{
                {"id",{{"type","integer"},{"minimum",1}}},{"kind",{{"type","string"},{"enum",Json::array({"sleep","piano"})}}}},Json::array({"id","kind"}),write);
            add("objects.piano_key","mcp.piano_key","Play an original piano key","Press or release a real key in the active original piano interface for an owned piano",{
                {"id",{{"type","integer"},{"minimum",1}}},{"slot",{{"type","integer"},{"minimum",0},{"maximum",255}}},
                {"scale",{{"type","integer"},{"minimum",0},{"maximum",255}}},{"pressed",{{"type","boolean"}}}},Json::array({"id","slot","scale","pressed"}),write);
            add("objects.interact","mcp.interact","Interact with placed furniture","Use an original client-side interaction on a placed furniture object",{
                {"id",{{"type","integer"},{"minimum",1}}},{"index",{{"type","integer"},{"minimum",0},{"maximum",31}}}},Json::array({"id"}),write);
            add("player.teleport","mcp.player_teleport","Teleport player","Teleport the local player to a world position in centimeters using the host player teleport service",{{"position",array}},Json::array({"position"}),write);
            add("selection.transform","mcp.transform","Transform selection","Move, rotate or scale the selection; ids optionally replaces selection, expand_group=false edits members inside groups without ungrouping, anchor=true pivots a single object around its compensated visual anchor, delta adds position/angles and multiplies scale",{{"ids",ids},{"pose",pose},{"delta",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}},{"anchor",{{"type","boolean"}}}},Json::array({"pose"}),write);
            add("objects.lock","mcp.lock","Lock or unlock objects","Lock or unlock selected objects or supplied IDs to protect them from viewport selection, movement and deletion",{{"ids",ids},{"locked",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}}},Json::array({"locked"}),write);
            add("objects.hide","mcp.hide","Hide or show objects","Hide or show selected objects, supplied IDs, or all objects (all=true); hidden objects are excluded from viewport picking and have collision disabled until shown; persists in layouts and blueprints and supports undo",{{"ids",ids},{"hidden",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}},{"all",{{"type","boolean"}}}},Json::array({"hidden"}),write);
            add("objects.delete","mcp.delete","Delete objects","Delete selected objects or supplied IDs, including complete selected groups; undo is supported",{{"ids",ids}},Json::array(),remove);
            add("selection.copy","mcp.copy","Copy selection","Copy selected objects with their nested groups and custom group names",Json::object(),Json::array(),write);
            add("selection.paste","mcp.paste","Paste selection","Paste clipboard content, prepare it incrementally and place it automatically; an optional world pose sets the copied group's center",{{"pose",pose}},Json::array(),write);
            add("selection.duplicate","mcp.duplicate","Duplicate selection","Duplicate selection along world X while preserving nested groups and names; distance is in centimeters",{{"distance",{{"type","number"},{"minimum",0.1},{"maximum",10000}}}},Json::array(),write);
            add("groups.combine","mcp.group","Group objects","Combine selected objects or IDs into a new outer group, preserving previous groups as children",{{"ids",ids},{"name",{{"type","string"},{"minLength",1},{"maxLength",128}}}},Json::array(),write);
            add("groups.ungroup","mcp.ungroup","Ungroup one level","Remove only the outer group and restore its previous child groups and names",{{"ids",ids}},Json::array(),write);
            add("groups.rename","mcp.rename","Rename group","Rename an outer or nested group by group_id; names persist in saved layouts and blueprints",{{"group_id",{{"type","integer"},{"minimum",1},{"maximum",MaximumGroups}}},{"name",{{"type","string"},{"minLength",1},{"maxLength",128}}}},Json::array({"group_id","name"}),write);
            add("history.undo","mcp.undo","Undo","Undo the previous placement, deletion, transform or group edit; poll status for large jobs",Json::object(),Json::array(),remove);
            add("history.redo","mcp.redo","Redo","Redo a previously undone edit; poll status for large jobs",Json::object(),Json::array(),remove);
            add("layout.save","mcp.save","Save layout","Save the current world layout with exact poses, group hierarchy and names",Json::object(),Json::array(),write);
            add("layout.restore","mcp.restore","Restore layout","Restore the saved layout into the same world when the placement list is empty",Json::object(),Json::array(),write);
            add("blueprint.import","mcp.import","Import blueprint","Load and place an .anobp file asynchronously, using original world positions or in front of the player; an optional pose sets its root before visible objects are placed",{{"path",{{"type","string"},{"maxLength",4096}}},{"placement",{{"type","string"},{"enum",Json::array({"original","front"})}}},{"pose",pose},{"dry_surfaces",{{"type","boolean"}}}},Json::array({"path"}),write);
            add("blueprint.export","mcp.export","Export blueprint","Export all objects or supplied object IDs to an .anobp file asynchronously",{{"path",{{"type","string"},{"maxLength",4096}}},{"ids",ids}},Json::array({"path"}),write);
            add("native.list","mcp.native_list","List native world edits","List tracked native world objects (StaticMesh, ISM foliage and FastGeo) with IDs, poses, groups, hidden state and CustomPrimitiveData variants",page,Json::array(),read);
            add("native.pick_ray","mcp.native_pick","Pick native world object","Pick editable native world props, foliage instances or FastGeo geometry along a world ray (start to end in centimeters), track the chosen candidate and return its ID and candidate list",{{"start",array},{"end",array},{"select",{{"type","boolean"}}},{"candidate_index",{{"type","integer"},{"minimum",0},{"maximum",7}}}},Json::array({"start","end"}),write);
            add("native.scan_area","mcp.native_scan","Scan native objects in area","Scan editable native world props, ISM foliage instances and FastGeo meshes within a sphere (center defaults to player/camera; radius in cm up to 20000), optional query filter and track/select to add matches into native tracking",{{"center",array},{"radius",{{"type","number"},{"minimum",10},{"maximum",20000}}},{"query",{{"type","string"},{"maxLength",256}}},{"limit",{{"type","integer"},{"minimum",1},{"maximum",128}}},{"track",{{"type","boolean"}}},{"select",{{"type","boolean"}}}},Json::array(),write);
            add("native.transform","mcp.native_transform","Transform native objects","Move, rotate, scale or snap tracked native world objects to ground; multiple objects transform rigidly with uniform scale; supports undo",{{"ids",ids},{"pose",pose},{"delta",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}},{"snap_ground",{{"type","boolean"}}},{"align_surface",{{"type","boolean"}}}},Json::array(),write);
            add("native.hide","mcp.native_hide","Hide or show native objects","Hide or show tracked native world objects (or all tracked with all=true) without destroying game actors; supports undo",{{"ids",ids},{"hidden",{{"type","boolean"}}},{"expand_group",{{"type","boolean"}}},{"all",{{"type","boolean"}}}},Json::array({"hidden"}),write);
            add("native.group","mcp.native_group","Group native objects","Combine two or more tracked native world objects into a native group for rigid editing and selection; supports undo",{{"ids",ids}},Json::array(),write);
            add("native.ungroup","mcp.native_ungroup","Ungroup native objects","Remove native group membership from selected or supplied tracked native world objects; supports undo",{{"ids",ids}},Json::array(),write);
            add("native.set_variant","mcp.native_variant","Set native style variant","Modify CustomPrimitiveData style variant (variant integer 0-32 or custom_data float array) in place on tracked native world objects; supports undo and restore",{{"ids",ids},{"variant",variant_schema},{"custom_data",custom_data_schema},{"expand_group",{{"type","boolean"}}}},Json::array(),write);
            add("native.clone_to_placed","mcp.native_clone","Clone native objects as placed","Clone tracked native world objects into CreativeMode-owned placed objects preserving pose, style variant and group; optional offset shifts world XYZ in centimeters; poll status until complete",{{"ids",ids},{"expand_group",{{"type","boolean"}}},{"offset",array}},Json::array(),write);
            add("native.restore","mcp.native_restore","Restore native objects","Restore supplied, selected or all (all=true) tracked native world objects to their original world transforms and visibility; supports undo",{{"ids",ids},{"all",{{"type","boolean"}}}},Json::array(),remove);
            StartCaptureDispatch(host);
            accepting_.store(true); return true;
        } catch (...) {
            for (auto& binding : bindings_) if (binding.handle.id) { static_cast<void>(service_->release_tool(service_->user,binding.handle)); binding.handle = {}; }
            return false;
        }
    }
    void ResetGuide() noexcept { guide_read_.Reset(); }
    void Stop() noexcept {
        accepting_.store(false);
        if (render_subscription_.id) render_ipc_->unsubscribe(render_ipc_->user,render_subscription_);
        if (render_endpoint_.id) render_ipc_->unregister_endpoint(render_ipc_->user,render_endpoint_);
        render_subscription_ = {}; render_endpoint_ = {};
        ResetGuide();
        if (service_) for (const auto& binding : bindings_) if (binding.handle.id) static_cast<void>(service_->release_tool(service_->user,binding.handle));
        bindings_.clear(); service_ = nullptr;
        { std::scoped_lock lock(calls_mutex_); calls_.clear(); }
        std::scoped_lock lock(replies_mutex_); replies_.clear(); reply_scheduled_ = false;
    }
    void Tick() {
        std::optional<CallRequest> call;
        { std::scoped_lock lock(calls_mutex_); if (!calls_.empty()) { call = std::move(calls_.front()); calls_.pop_front(); } }
        if (call) {
            std::int32_t active{};
            if (service_->request_active(service_->user,call->request,&active).code != 0 || !active) call.reset();
        }
        if (call) {
            try {
                Check(call->name == "status" || Same(call->world,c_.world),"error.changed","The world changed; submit the action again");
                if (!call->read_only && !guide_read_.Read()) ReplyGuideRequired(call->request);
                else if (call->name == "scene.capture") BeginSceneImage(call->request,call->arguments);
                else if (call->name == "scene.check_collision") BeginCollisionReport(call->request,call->arguments);
                else ReplyData(call->request,Call(call->name,call->arguments));
            }
            catch (const std::exception& error) { ReplyData(call->request,{{"error",{{"code","operation_failed"},{"message",error.what()}}}},true); }
            catch (...) { ReplyData(call->request,{{"error",{{"code","operation_failed"},{"message",c_.localizer.Text("error.update","The editor operation failed")}}}},true); }
        }
        AdvanceSceneImage();
        AdvanceCollisionReport();
        if (job_.phase == Phase::idle) return;
        if (!Same(c_.world,job_.world) || !c_.ready) { End("cancelled",c_.status); return; }
        try {
            switch (job_.phase) {
            case Phase::queue:
                if (c_.restore_queue.empty()) End(c_.items.size() >= job_.initial+job_.total ? "completed" : "partial",c_.status);
                break;
            case Phase::selection:
                Check(c_.selected_ids == job_.ids,"mcp.error_selection","The selection changed before the transform was ready");
                if (SelectionReady(c_)) {
                    if (AnyLocked(c_, c_.selected_ids)) { End("failed", c_.localizer.Text("status.locked","Selected objects are locked; unlock them first")); break; }
                    Pose base = SelectionPose(c_);
                    if (job_.anchor && c_.selected_ids.size() == 1) {
                        const auto& item = Selected(c_, c_.selected_ids.front());
                        if (Finite(item.anchor)) base.position = item.anchor;
                    }
                    Command command{Action::move,c_.world,SettingsNow(),c_.focus,Patch(base,job_.pose,job_.relative)};
                    command.anchor_pose = job_.anchor && c_.selected_ids.size() == 1;
                    if (c_.selected_ids.size() == 1) command.collision = Selected(c_,c_.selected_ids.front()).item.collision;
                    Execute(c_,command); End("completed");
                }
                break;
            case Phase::file_import: {
                const auto file = c_.blueprint_files.State(); if (file->busy) break;
                Check(file->blueprint && file->path == job_.path && file->blueprint != job_.blueprint,"mcp.error_file","The blueprint file operation failed");
                job_.blueprint = file->blueprint;
                if (job_.dry_surfaces) {
                    auto copy = std::make_shared<Blueprint>(*file->blueprint);
                    for (auto& item : copy->items)
                        if (Engine::RoadSurface(item.asset)) item.dry_surface = true;
                    job_.blueprint = std::move(copy);
                }
                job_.total = job_.blueprint->items.size(); Command command{Action::preview_blueprint,c_.world,job_.settings}; command.blueprint = job_.blueprint;
                Execute(c_,command); Check(c_.blueprint_preview.has_value(),"mcp.error_preview","The blueprint preview could not be started"); job_.phase = Phase::preview;
                if (!job_.pose.empty()) MovePreview(c_,Patch(c_.blueprint_preview->root.item.pose,job_.pose,false));
                break;
            }
            case Phase::preview:
                Check(c_.blueprint_preview && c_.blueprint_preview->blueprint == job_.blueprint,"mcp.error_preview","The blueprint preview was cancelled or replaced");
                if (c_.blueprint_preview->items.size() == c_.blueprint_preview->blueprint->items.size()) {
                    Execute(c_,{Action::place,c_.world,job_.settings}); job_.phase = Phase::placing;
                }
                break;
            case Phase::placing:
                if (!c_.blueprint_preview) End(c_.items.size() >= job_.initial+job_.total ? "completed" : "partial",c_.blueprint_error);
                break;
            case Phase::file_export: {
                const auto file = c_.blueprint_files.State(); if (!file->busy) End(file->path == job_.path && file->blueprint != job_.blueprint ? "completed" : "failed",file->message); break;
            }
            default: break;
            }
        } catch (const std::exception& error) { End("failed",error.what()); }
    }
    // Older hosts can omit the optional IPC service. Never count both Draw
    // and the Render dispatcher as frames for the same capture.
    void DrawCapture() {
        if (!render_subscription_.id) RenderCapture();
    }
private:
    void StartCaptureDispatch(const AnomalyHostApiV1* host) {
        render_ipc_ = anomaly::sdk::Host(host).QuerySized<AnomalyIpcServiceV1>(ANOMALY_IPC_SERVICE_V1_ID);
        if (!render_ipc_ || !render_ipc_->register_endpoint || !render_ipc_->unregister_endpoint ||
            !render_ipc_->subscribe || !render_ipc_->unsubscribe || !render_ipc_->publish) return;
        // A self-published event runs on Render even when Hide All skips plugin Draw.
        // Queue depth one coalesces Game ticks while a render tick is outstanding.
        AnomalyIpcEndpointDescriptorV1 endpoint{sizeof(endpoint)};
        endpoint.endpoint_id = StringView("anomaly.creative-mode.capture-render");
        endpoint.major_version = 1;
        endpoint.event_schema = {{0x43,0x4d,0x52,0x01}};
        endpoint.modes = ANOMALY_IPC_MODE_V1_EVENT;
        endpoint.affinity = ANOMALY_IPC_AFFINITY_V1_RENDER;
        endpoint.timeout_milliseconds = CaptureTimeoutMs;
        endpoint.maximum_queue_depth = 1;
        if (render_ipc_->register_endpoint(render_ipc_->user,&endpoint,nullptr,nullptr,&render_endpoint_).code != 0) return;
        AnomalyIpcEndpointSelectorV1 selector{sizeof(selector)};
        selector.endpoint_id = endpoint.endpoint_id;
        selector.major_version = endpoint.major_version;
        selector.event_schema = endpoint.event_schema;
        if (render_ipc_->subscribe(render_ipc_->user,&selector,OnCaptureRender,this,&render_subscription_).code != 0) {
            render_ipc_->unregister_endpoint(render_ipc_->user,render_endpoint_);
            render_endpoint_ = {};
        }
    }
    static void ANOMALY_CALL OnCaptureRender(void* raw,AnomalyStringViewV1,AnomalyByteSpanV1) noexcept {
        try { static_cast<CreativeMcp*>(raw)->RenderCapture(); } catch (...) {}
    }
    void RenderCapture() {
        const auto frame = render_frame_.fetch_add(1)+1;
        if (const auto previous = encoding_image_.load(); previous && previous->finished) encoding_image_.store({});
        const auto image = render_image_.load();
        if (!image || image->queued || image->done || frame < image->ready_frame) return;
        const auto view = c_.view.load();
        if (!view->ready || !Same(image->world,view->world)) return;
        try {
            std::uint32_t stage{}; const auto shared = c_.engine->ShareTarget(image->target,stage);
            if (!shared) return;
            const auto status = gpu_->request_shared_d3d12(gpu_->user,shared,image->width,image->height,
                ANOMALY_GPU_TEXTURE_V1_FORCE_OPAQUE|ANOMALY_GPU_TEXTURE_V1_ALL_SHADER_STAGES,&image->texture);
            CloseSharedNative(shared);
            Check(status.code == 0,"mcp.error_capture","Scene capture failed");
            image->queued = true;
            encoding_image_.store(image);
            Handle task{};
            if (scheduler_->schedule(scheduler_->user,0,EncodeSceneImage,image.get(),&task).code != 0) {
                texture_->release(texture_->user,image->texture); image->texture = {};
                image->finished = true;
                Check(false,"mcp.error_capture","Scene capture failed");
            }
        } catch (const std::exception& error) { FailCapture(*image,{{"code","capture_failed"},{"message",error.what()}}); }
    }
    void FailCapture(SceneImage& image,Json error) {
        if (!image.done.exchange(true)) ReplyData(image.request,{{"error",std::move(error)}},true);
    }
    void BeginCollisionReport(Handle request,const Json& args) {
        Check(c_.active && c_.ready && !Busy() && !collision_report_,"mcp.error_busy","Another scene operation is still running; poll status before editing again");
        auto report = std::make_unique<CollisionReport>(); report->request = request; report->world = c_.world; report->revision = c_.edit_revision;
        Check(!(args.contains("ids") && args.contains("boxes")),"mcp.error_arguments","Invalid tool arguments");
        const auto wanted = args.contains("ids") ? Ids(args) : std::vector<std::uint64_t>{};
        if (args.contains("boxes")) {
            const auto& boxes = args.at("boxes");
            Check(boxes.is_array() && !boxes.empty() && boxes.size() <= 128,"mcp.error_arguments","Invalid tool arguments");
            for (const auto& box : boxes) {
                LiveItem item; item.center = box.at("center").get<Vector>(); item.extent = box.at("extent").get<Vector>();
                Check(Finite(item.center) && Finite(item.extent) && std::all_of(item.extent.begin(),item.extent.end(),[](double value) { return value > 0; }),"mcp.error_arguments","Invalid tool arguments");
                report->items.push_back(std::move(item));
            }
        }
        if (!args.contains("boxes")) {
            if (args.contains("ids")) {
                report->items.reserve(wanted.size());
                for (const auto id : wanted) if (const auto* item = c_.items.Find(id)) report->items.push_back(*item);
            } else {
                report->items.reserve(c_.items.size());
                c_.items.ForEach([&](std::size_t, const LiveItem& item) { report->items.push_back(item); });
            }
        }
        Handle pawn{},controller{};
        if (HasObjectHandles(c_.player) && c_.player->get_object_handles(c_.player->user,&pawn,&controller).code == 0)
            report->pawn_actor = pawn;
        collision_report_ = std::move(report);
    }
    void AdvanceCollisionReport() {
        if (!collision_report_) return;
        auto& report = *collision_report_; std::int32_t active{};
        if (service_->request_active(service_->user,report.request,&active).code != 0 || !active) { collision_report_.reset(); return; }
        try {
            Check(c_.ready && Same(report.world,c_.world) && report.revision == c_.edit_revision && !Busy(),"error.changed","The world changed; submit the action again");
            const auto started = std::chrono::steady_clock::now();
            const auto pawn_addr = report.pawn_actor.id ? c_.engine->Resolve(report.pawn_actor) : Address{};
            std::vector<Address> local_ignored;
            for (unsigned count = 0; report.checked < report.items.size() && count < 64; ++count) {
                const auto& item = report.items[report.checked];
                local_ignored.clear();
                if (pawn_addr) local_ignored.push_back(pawn_addr);
                c_.engine->AppendIsmContainerActors(local_ignored);
                if (c_.items.ActorCount() > 0) {
                    const double radius = editor::geometry::Length(item.extent) + 10.0;
                    c_.items.QuerySphereCandidates(item.center, radius, [&](std::size_t, const LiveItem& nearby) {
                        if (!nearby.ism_managed) AppendIgnoredItemActors(*c_.engine, nearby, local_ignored);
                    });
                }
                const auto hit = c_.engine->TraceBox(item.center,item.extent,local_ignored);
                if (hit.blocked) report.overlaps.push_back({{"id",item.id ? Json(item.id) : Json(nullptr)},{"index",report.checked},{"center",item.center},{"extent",item.extent},
                    {"position",hit.point},{"normal",hit.normal},{"initial_overlap",hit.initial},{"penetration_depth",hit.depth}});
                ++report.checked;
                if (std::chrono::steady_clock::now()-started >= std::chrono::milliseconds(2)) break;
            }
            if (report.checked == report.items.size()) {
                ReplyData(report.request,{{"checked",report.checked},{"overlaps",std::move(report.overlaps)},{"world",c_.world_path},{"revision",report.revision}});
                collision_report_.reset();
            }
        } catch (const std::exception& error) { ReplyData(report.request,{{"error",{{"code","collision_query_failed"},{"message",error.what()}}}},true); collision_report_.reset(); }
    }
    bool ImagesAvailable() const {
        return gpu_ && gpu_->struct_size >= offsetof(AnomalyGpuTextureServiceV1,read_rgba8)+sizeof(gpu_->read_rgba8) &&
            gpu_->read_rgba8 && texture_ && texture_->release;
    }
    void BeginSceneImage(Handle request,const Json& args) {
        Check(ImagesAvailable(),"mcp.error_capture_restart","Restart the game to load the host image readback service");
        Check(c_.active && c_.ready && !Busy(),"mcp.error_world","The current world is not ready for editing");
        if (scene_image_ && scene_image_->done) AdvanceSceneImage();
        if (const auto previous = encoding_image_.load(); previous && previous->finished) encoding_image_.store({});
        Check(!scene_image_ && !encoding_image_.load(),"mcp.error_capture_busy","A scene capture is already running");
        auto image = std::make_shared<SceneImage>(); image->owner = this; image->request = request; image->world = c_.world;
        image->camera.position = args.at("position").get<Vector>(); image->look_at = args.at("look_at").get<Vector>();
        image->width = args.value("width",960u); image->height = args.value("height",540u); image->fov = args.value("fov",70.0f);
        image->inherit_vignette = args.value("inherit_vignette",false);
        Check(image->camera.Valid() && Finite(image->look_at) && image->width >= 64 && image->width <= 1920 && image->height >= 64 && image->height <= 1080 &&
            std::isfinite(image->fov) && image->fov >= 15 && image->fov <= 120,"mcp.error_arguments","Invalid tool arguments");
        const auto direction = editor::geometry::Sub(image->look_at,image->camera.position);
        Check(editor::geometry::Length(direction) >= 1,"mcp.error_arguments","Invalid tool arguments");
        const auto degrees = 180.0/std::numbers::pi;
        image->camera.rotation = {std::atan2(direction[2],std::hypot(direction[0],direction[1]))*degrees,std::atan2(direction[1],direction[0])*degrees,0};
        image->deadline = GetTickCount64()+CaptureTimeoutMs; scene_image_ = image; image_phase_ = 0;
    }
    void AdvanceSceneImage() {
        const auto image = scene_image_; if (!image) return;
        const bool same_world = c_.ready && Same(image->world,c_.world);
        if (!image->done) {
            std::int32_t active{};
            if (service_->request_active(service_->user,image->request,&active).code != 0 || !active) {
                image->done = true;
            } else if (!same_world) {
                FailCapture(*image,{{"code","world_changed"},{"message",c_.localizer.Text("error.changed","The world changed; submit the action again")}});
            } else if (GetTickCount64() >= image->deadline) {
                FailCapture(*image,{{"code","capture_timeout"},{"message",c_.localizer.Text("mcp.error_capture_timeout","Scene capture timed out")}});
            } else try {
                if (scene_camera_.actor.id) c_.engine->Renew(scene_camera_);
                switch (image_phase_++) {
                case 0: {
                    c_.engine->PreviewPreflight();
                    scene_camera_ = c_.engine->SpawnAuxiliary("/Script/Engine.SceneCapture2D",image->camera);
                    const auto component = c_.engine->ObjectField(c_.engine->Resolve(scene_camera_.actor),"CaptureComponent2D");
                    Check(c_.engine->IsA(component,"SceneCaptureComponent2D"),"mcp.error_capture","Scene capture failed");
                    image_component_ = c_.engine->Pin(component); c_.engine->ConfigureSceneCapture(component,image->fov,image->inherit_vignette); break;
                }
                case 1: image->target = c_.engine->CreateSharedTarget(c_.engine->Resolve(image_component_),image->width,image->height); break;
                case 2: case 3: case 4: c_.engine->CaptureDeferred(image_component_); break;
                case 5:
                    c_.engine->CaptureDeferred(image_component_); image->ready_frame = render_frame_.load()+2; render_image_.store(image); break;
                default: break;
                }
                if (render_subscription_.id && image->ready_frame && !image->queued) {
                    const auto status = render_ipc_->publish(render_ipc_->user,render_endpoint_,{});
                    Check(!status.code || status.reserved == ANOMALY_IPC_ERROR_V1_QUEUE_FULL,"mcp.error_capture","Scene capture failed");
                }
            } catch (const std::exception& error) {
                FailCapture(*image,{{"code","capture_failed"},{"message",error.what()},{"phase",image_phase_},{"camera_handle",scene_camera_.actor.id}});
            }
        }
        if (image->done) {
            render_image_.store({});
            if (same_world) {
                try { if (image->target.id) c_.engine->ReleaseSharedTarget(image_component_,image->target); } catch (...) {}
                try { if (scene_camera_.actor.id) c_.engine->Destroy(scene_camera_); } catch (...) {}
            }
            scene_camera_ = {}; image_component_ = {}; scene_image_.reset();
        }
    }
    static void ANOMALY_CALL EncodeSceneImage(void* raw,Handle) noexcept {
        const auto image = static_cast<SceneImage*>(raw)->shared_from_this(); auto& self = *image->owner;
        struct Finish { std::shared_ptr<SceneImage> image; CreativeMcp& self; ~Finish() {
            if (image->texture.id) self.texture_->release(self.texture_->user,image->texture);
            image->done = true; image->finished = true;
        } } finish{image,self};
        try {
            if (image->done) return;
            std::vector<std::uint8_t> rgba(static_cast<std::size_t>(image->width)*image->height*4);
            std::uint32_t width{},height{};
            CheckImage(self,self.gpu_->read_rgba8(self.gpu_->user,image->texture,{rgba.data(),rgba.size()},&width,&height).code == 0 && width == image->width && height == image->height);
            const auto png = capture_image::Png(rgba,width,height); CheckImage(self,!png.empty());
            const auto meta = Json{{"width",width},{"height",height},{"position",image->camera.position},{"rotation",image->camera.rotation},{"look_at",image->look_at},{"fov",image->fov},{"inherit_vignette",image->inherit_vignette},{"ui_hidden",true},{"independent_camera",true},{"world",self.c_.view.load()->world_path}};
            const auto result = Json{{"content",Json::array({{{"type","image"},{"mimeType","image/png"},{"data",capture_image::Base64(png)}},{{"type","text"},{"text",meta.dump()}}})},{"structuredContent",meta}}.dump();
            if (!image->done.exchange(true)) static_cast<void>(self.service_->complete(self.service_->user,image->request,StringView(result)));
        } catch (const std::exception& error) { self.FailCapture(*image,{{"code","capture_failed"},{"message",error.what()}}); }
        catch (...) { try { self.FailCapture(*image,{{"code","capture_failed"},{"message",self.c_.localizer.Text("mcp.error_capture","Scene capture failed")}}); } catch (...) {} }
    }
    static void CheckImage(CreativeMcp& self,bool value) { self.Check(value,"mcp.error_capture","Scene capture failed"); }
    void Check(bool condition,const char* key,const char* fallback) const { if (!condition) throw std::runtime_error(c_.localizer.Text(key,fallback)); }
    std::optional<PointLightSettings> ParseLight(const Json& value) const {
        if (value.is_null()) return {};
        try { return DecodePointLight(value); }
        catch (const std::exception&) { throw std::runtime_error(c_.localizer.Text("error.light_settings","Point lighting settings are invalid")); }
    }
    std::vector<LightSource> ParseSourceLights(const Json& value) const {
        Check(value.is_array() && value.size() <= MaxSourceLights,"error.source_lights","Original lighting is unavailable or incompatible");
        std::vector<LightSource> result; result.reserve(value.size());
        try { for (const auto& source : value) result.push_back(DecodeLightSource(source)); }
        catch (const std::exception&) { throw std::runtime_error(c_.localizer.Text("error.source_lights","Original lighting is unavailable or incompatible")); }
        return result;
    }
    std::optional<MeshSource> ParseMeshSource(const Json& value) const {
        if (value.is_null()) return {};
        try { return DecodeMeshSource(value); }
        catch (const std::exception&) { throw std::runtime_error(c_.localizer.Text("error.source_mesh","Original mesh lighting is unavailable or incompatible")); }
    }
    bool PrepareItem(Item& item,FurniturePolicy policy = FurniturePolicy::strict) {
        c_.asset_inspection_loading = true;
        try { if (!EnsurePlacementAssets(c_,item,policy)) return false; }
        catch (...) { c_.asset_inspection_loading = false; throw; }
        c_.asset_inspection_loading = false;
        return true;
    }
    Handle PlayerController() const {
        Handle pawn{},controller{};
        if (HasObjectHandles(c_.player)) static_cast<void>(c_.player->get_object_handles(c_.player->user,&pawn,&controller));
        return controller;
    }
    Json InspectFurniture(const Json& args) {
        const auto id = args.at("id").get<std::uint64_t>();
        const auto* found = c_.items.Find(id);
        Check(found && c_.engine->Alive(*found),"mcp.error_ids","Invalid or missing object IDs");
        auto info = c_.engine->FurnitureInfo(*found,PlayerController()); info["id"] = id;
        return info;
    }
    Json InspectLightComponents(const LiveItem& item) {
        Json lights = Json::array();
        const auto inspect = [&](Handle actor) {
            const auto object = c_.engine->Resolve(actor);
            if (object) if (const auto component = c_.engine->ObjectField(object,"RootComponent"))
                lights.push_back(c_.engine->InspectObject(c_.engine->Path(component)));
        };
        if (item.light_actor.id) inspect(item.light_actor);
        for (const auto& light : item.source_light_actors) inspect(light.actor);
        return lights;
    }
    Json InspectLighting(const Json& args) {
        const auto id = args.at("id").get<std::uint64_t>();
        const auto* found = c_.items.Find(id);
        Check(found && c_.engine->Alive(*found),"mcp.error_ids","Invalid or missing object IDs");
        const auto mesh = c_.engine->PrimaryComponent(*found);
        return {{"id",id},{"mesh",mesh ? c_.engine->InspectObject(c_.engine->Path(mesh)) : Json(nullptr)},{"lights",InspectLightComponents(*found)}};
    }
    Json Capabilities(const Json& args) {
        const auto kind = args.value("kind",std::string("all"));
        Check(kind == "all" || kind == "interactive" || kind == "lights","mcp.error_arguments","Invalid tool arguments");
        const auto offset = args.value("offset",std::size_t{}),limit = args.value("limit",std::size_t{16});
        Check(limit > 0 && limit <= 32,"mcp.error_arguments","Invalid tool arguments");
        const auto ids = args.contains("ids") ? Ids(args) : std::vector<std::uint64_t>{};
        const std::unordered_set<std::uint64_t> requested(ids.begin(),ids.end());
        std::vector<const LiveItem*> matched;
        if (args.contains("ids")) {
            for (const auto id : requested) {
                const auto* live = c_.items.Find(id);
                if (!live) continue;
                if (kind == "interactive" && live->item.furniture_class.empty()) continue;
                if (kind == "lights" && !live->item.light && live->item.source_lights.empty()) continue;
                matched.push_back(live);
            }
        } else {
            c_.items.ForEach([&](std::size_t, const LiveItem& live) {
                if (kind == "interactive" && live.item.furniture_class.empty()) return;
                if (kind == "lights" && !live.item.light && live.item.source_lights.empty()) return;
                matched.push_back(&live);
            });
        }
        std::sort(matched.begin(),matched.end(),[](auto left,auto right) { return left->id < right->id; });
        const auto controller = PlayerController(); Json items = Json::array();
        for (std::size_t at = std::min(offset,matched.size()); at < matched.size() && items.size() < limit; ++at) {
            const auto& live = *matched[at];
            Json row{{"id",live.id},{"asset",live.item.asset},{"hidden",live.item.hidden},{"collision",live.item.collision},
                {"interaction",{{"status","unknown"},{"reason","runtime_inspection_unavailable"}}},
                {"lighting",{{"status","unknown"},{"reason","runtime_inspection_unavailable"}}}};
            if (live.item.furniture_class.empty()) {
                const auto binding = DefaultFurnitureClass(live.item.asset);
                if (!binding.empty()) row["suggested_furniture_class"] = binding;
            }
            if (!c_.engine->Alive(live)) { row["reason"] = "object_unavailable"; items.push_back(std::move(row)); continue; }
            try { row["interaction"] = c_.engine->FurnitureCapabilities(live,controller); } catch (const std::exception&) {}
            try {
                const auto expected = static_cast<std::size_t>(live.item.light.has_value())+live.item.source_lights.size();
                const Json observed{{"lights",expected ? InspectLightComponents(live) : Json::array()}};
                row["lighting"] = LightingCapabilities(observed,expected,live.item.hidden);
            } catch (const std::exception&) {}
            items.push_back(std::move(row));
        }
        const auto next = std::min(offset,matched.size())+items.size();
        return {{"total",matched.size()},{"offset",offset},{"next_offset",next < matched.size() ? Json(next) : Json(nullptr)},
            {"filter_basis","stored_bindings"},{"items",std::move(items)}};
    }
    Settings SettingsNow() const { const auto settings = c_.editor_settings.load(); return settings ? *settings : Settings{}; }
    bool Busy() const { return c_.terrain_editor.down || c_.camera_build.active || job_.phase != Phase::idle || c_.nearby_job.has_value() || HistoryBatch(c_) || c_.history_replay.has_value() || c_.waiting_command.has_value() || c_.history.Current().has_value(); }
    Json JobInfo() const {
        return {{"id",job_.id},{"operation",job_.operation},{"state",job_.state},{"total",job_.total},
            {"placed",job_.phase == Phase::idle ? job_.completed : c_.items.size() >= job_.initial ? c_.items.size()-job_.initial : 0},{"created_ids",job_.created_ids},{"error",job_.error}};
    }
    Json StatusInfo() const {
        RefreshSelectionCache(c_);
        Json camera = nullptr;
        if (c_.camera_valid) camera = {{"position",Vector{c_.camera.position[0],c_.camera.position[1],c_.camera.position[2]}},{"rotation",Vector{c_.camera.rotation[0],c_.camera.rotation[1],c_.camera.rotation[2]}}};
        return {{"ready",c_.ready},{"busy",Busy()},{"world",c_.world_path},{"revision",c_.edit_revision},{"count",c_.items.size()},{"locked_count",c_.locked_ids.size()},{"hidden_count",c_.hidden_ids.size()},{"native_edit_count",c_.native_edits.size()},{"limit",SceneLimit(c_)},
            {"selected_ids",c_.selected_ids},{"selected_native_ids",c_.selected_native_ids},{"selection_pose",c_.published_selection_pose},{"selection_ready",SelectionReady(c_)},{"clipboard_count",c_.clipboard ? c_.clipboard->items.size() : 0},{"can_undo",c_.history.UndoCount() != 0 || c_.history.Current().has_value()},
            {"can_redo",c_.history.RedoCount() != 0},{"history_busy",c_.history_replay.has_value()},{"job",JobInfo()},{"camera",std::move(camera)},
            {"player",{{"valid",c_.player_valid},{"position",c_.player_position}}},
            {"puddles_disabled",c_.engine->PuddlesDisabled()},
            {"units",{{"position","centimeters"},{"rotation","pitch_yaw_roll_degrees"},{"scale","multipliers"}}},{"game_screenshot_available",ImagesAvailable()}};
    }
    void Begin(std::string operation,Phase phase,std::size_t total = 0) {
        job_ = {}; job_.id = ++next_job_; job_.operation = std::move(operation); job_.state = "running"; job_.phase = phase;
        job_.world = c_.world; job_.initial = c_.items.size(); job_.total = total; job_.settings = SettingsNow();
        job_.first_new_id = c_.next_id;
    }
    void End(std::string state,std::string error = {}) {
        if (Same(c_.world,job_.world) && c_.next_id > job_.first_new_id) {
            const auto span = c_.next_id - job_.first_new_id;
            if (span <= c_.items.size()) {
                job_.created_ids.reserve(static_cast<std::size_t>(span));
                for (std::uint64_t id = job_.first_new_id; id < c_.next_id; ++id) {
                    if (c_.items.Contains(id)) job_.created_ids.push_back(id);
                }
            } else {
                c_.items.ForEach([&](std::size_t, const LiveItem& item) {
                    if (item.id >= job_.first_new_id) job_.created_ids.push_back(item.id);
                });
            }
        }
        job_.completed = job_.created_ids.size(); if (state == "completed") error.clear();
        job_.state = std::move(state); job_.error = std::move(error); job_.phase = Phase::idle;
    }
    Pose Patch(Pose current,const Json& patch,bool delta) const {
        Check(patch.is_object(),"mcp.error_arguments","Invalid tool arguments");
        for (const auto* field : {"position","rotation","scale"}) if (patch.contains(field)) {
            const auto values = patch.at(field).get<Vector>();
            auto& vector = std::string_view(field) == "position" ? current.position : std::string_view(field) == "rotation" ? current.rotation : current.scale;
            for (std::size_t axis = 0; axis < 3; ++axis) vector[axis] = !delta ? values[axis] : std::string_view(field) == "scale" ? vector[axis]*values[axis] : vector[axis]+values[axis];
        }
        Check(current.Valid(),"error.pose","Position, angles and positive scale must be valid numbers"); return current;
    }
    std::vector<std::uint64_t> Ids(const Json& args,bool required = false) const {
        if (!args.contains("ids")) { Check(!required,"mcp.error_ids","Object IDs are required"); return c_.selected_ids; }
        auto ids = args.at("ids").get<std::vector<std::uint64_t>>();
        Check(ids.size() <= Limits::MaximumSceneItems,"mcp.error_ids","Invalid or missing object IDs");
        for (const auto id : ids) Check(c_.items.Contains(id),"mcp.error_ids","Invalid or missing object IDs");
        return ids;
    }
    std::vector<std::uint64_t> SelectionIds(const Json& args,bool required = false) const {
        const auto ids = Ids(args,required); const auto mode = args.value("mode",std::string{"replace"});
        const bool expand = args.value("expand_group",true);
        Check(mode == "replace" || mode == "add" || mode == "toggle","mcp.error_arguments","Invalid tool arguments");
        if (expand) {
            return SelectItems(c_.items,c_.selected_ids,c_.selected_set,ids,mode == "add" ? SelectionMode::add : mode == "toggle" ? SelectionMode::toggle : SelectionMode::replace);
        } else if (mode == "replace") {
            return ids;
        } else {
            auto next = c_.selected_ids;
            std::unordered_set<std::uint64_t> present = c_.selected_set;
            std::unordered_set<std::uint64_t> removed;
            for (const auto id : ids) {
                if (mode == "toggle" && present.contains(id)) {
                    present.erase(id);
                    removed.insert(id);
                } else if (present.insert(id).second) {
                    removed.erase(id);
                    next.push_back(id);
                }
            }
            if (!removed.empty()) std::erase_if(next, [&](std::uint64_t id) { return removed.contains(id); });
            return next;
        }
    }
    std::vector<float> ParseCustomData(const Json& args, bool& provided) const {
        provided = false;
        if (args.contains("custom_data")) {
            provided = true;
            auto data = args.at("custom_data").get<std::vector<float>>();
            Check(data.size() <= MaxCustomDataFloats && ValidCustomData(data), "mcp.error_arguments", "Invalid tool arguments");
            NormalizeCustomData(data);
            return data;
        }
        if (args.contains("variant")) {
            provided = true;
            const auto v = args.at("variant").get<std::int64_t>();
            Check(v >= 0 && v <= 32, "mcp.error_arguments", "Invalid tool arguments");
            if (v == 0) return {};
            return {static_cast<float>(v)};
        }
        return {};
    }
    static const char* NativeKindName(NativeKind kind) noexcept {
        switch (kind) {
        case NativeKind::static_mesh: return "static_mesh";
        case NativeKind::ism_instance: return "ism_instance";
        case NativeKind::fastgeo_static_mesh: return "fastgeo_static_mesh";
        case NativeKind::fastgeo_ism_instance: return "fastgeo_ism_instance";
        }
        return "static_mesh";
    }
    static Json NativeEditJson(const NativeEdit& edit) {
        return {
            {"id", edit.id},
            {"kind", NativeKindName(edit.kind)},
            {"asset", edit.asset},
            {"actor_name", edit.actor_name},
            {"instance_index", edit.instance_index},
            {"pose", edit.pose},
            {"original_pose", edit.original_pose},
            {"scale_signs", edit.scale_signs},
            {"mirror_axes", edit.MirrorAxes()},
            {"color_slots", edit.color_slots ? Json(*edit.color_slots) : Json(nullptr)},
            {"can_color", edit.can_color},
            {"can_transform", edit.can_transform},
            {"anchor", Finite(edit.anchor) ? edit.anchor : edit.center},
            {"bounds", {{"center", edit.center}, {"extent", edit.extent}}},
            {"hidden", edit.hidden},
            {"group", edit.group},
            {"custom_data", edit.custom_data},
            {"original_custom_data", edit.original_custom_data},
            {"modified", IsNativeModified(edit)}
        };
    }
    std::vector<std::uint64_t> NativeTargetIds(const Json& args, bool default_expand = true) const {
        const bool expand = args.value("expand_group", default_expand);
        std::vector<std::uint64_t> seed;
        if (args.contains("ids")) {
            seed = args.at("ids").get<std::vector<std::uint64_t>>();
            Check(seed.size() <= Limits::MaximumSceneItems, "mcp.error_ids", "Invalid or missing object IDs");
            for (const auto id : seed) {
                Check(std::any_of(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; }),
                    "mcp.error_ids", "Invalid or missing object IDs");
            }
        } else {
            seed = c_.selected_native_ids;
        }
        std::vector<std::uint64_t> out;
        for (const auto id : seed) {
            const auto found = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
            if (found == c_.native_edits.end()) continue;
            if (expand && found->group) {
                for (const auto& edit : c_.native_edits) {
                    if (edit.group == found->group && !Contains(out, edit.id)) out.push_back(edit.id);
                }
            } else if (!Contains(out, id)) {
                out.push_back(id);
            }
        }
        return out;
    }
    Json NativeList(const Json& args) const {
        const auto view = c_.view.load();
        const auto offset = args.value("offset", std::size_t{}), limit = std::min(args.value("limit", std::size_t{100}), std::size_t{128});
        Json items = Json::array();
        const std::size_t total = view->native_edits ? view->native_edits->size() : 0;
        if (view->native_edits) {
            const auto& edits = *view->native_edits;
            for (std::size_t i = std::min(offset, edits.size()); i < edits.size() && items.size() < limit; ++i) {
                items.push_back(NativeEditJson(edits[i]));
            }
        }
        return {{"world", view->world_path}, {"revision", view->edit_revision}, {"total", total}, {"offset", offset},
            {"items", std::move(items)}, {"selected_native_ids", view->selected_native_ids}};
    }
    void SelectIds(const Json& args,bool required = false) { SetSelection(c_,SelectionIds(args,required)); }
    Json Scene(const Json& args) const {
        const auto view = c_.view.load(); const auto& objects = view->items;
        const auto offset = args.value("offset",std::size_t{}),limit = std::min(args.value("limit",std::size_t{100}),std::size_t{128});
        Json items = Json::array();
        for (std::size_t i = std::min(offset,objects.size()); i < objects.size() && items.size() < limit; ++i) {
            const auto& item = objects[i];
            Json value;
            if (item.item.terrain && limit != 1) {
                auto summary = item.item; summary.terrain.reset();
                value = summary; value["terrain"] = TerrainInfo(*item.item.terrain);
            } else value = item.item;
            value["id"] = item.id; value["collision_available"] = item.has_collision_data;
            value["locked"] = item.item.locked;
            value["hidden"] = item.item.hidden;
            value["anchor"] = Finite(item.anchor) ? item.anchor : item.center;
            value["bounds"] = {{"center",item.center},{"extent",item.extent}}; items.push_back(std::move(value));
        }
        Json groups = Json::array();
        if (const auto& parents = view->scene->GroupParents()) {
            for (const auto& [id,parent] : *parents) {
                const auto name = view->group_names->find(id);
                groups.push_back({{"id",id},{"parent",parent},{"name",name == view->group_names->end() ? std::string{} : name->second}});
            }
        }
        return {{"world",view->world_path},{"revision",view->edit_revision},{"total",objects.size()},{"offset",offset},{"items",std::move(items)},{"groups",std::move(groups)},{"selected_ids",*view->selected_ids_ptr}};
    }
    Json Catalog(const Json& args) const {
        const auto view = c_.view.load(); auto query = args.value("query",std::string{});
        for (auto& ch : query) if (ch >= 'A' && ch <= 'Z') ch += 'a'-'A';
        const auto category = args.value("category",0u);
        const auto offset = args.value("offset",std::size_t{}),limit = std::min(args.value("limit",std::size_t{50}),std::size_t{128});
        const auto& catalog = *view->catalog;
        Json assets = Json::array();
        if (!category && query.empty()) {
            for (std::size_t i = std::min(offset, catalog.size()); i < catalog.size() && assets.size() < limit; ++i) {
                const auto& asset = catalog[i];
                assets.push_back({{"asset",asset.path},{"name",asset.name.label},{"short_name",std::string(CatalogNames::ShortName(asset.path))},{"category",static_cast<std::uint32_t>(asset.name.category)},{"skeletal",asset.skeletal}});
            }
            return {{"total",catalog.size()},{"offset",offset},{"assets",std::move(assets)},{"scanning",view->scanning}};
        }
        std::size_t matched{};
        for (const auto& asset : catalog) {
            if ((category && static_cast<std::uint32_t>(asset.name.category) != category) || (!query.empty() && asset.search.find(query) == std::string::npos)) continue;
            if (matched++ < offset || assets.size() >= limit) continue;
            assets.push_back({{"asset",asset.path},{"name",asset.name.label},{"short_name",std::string(CatalogNames::ShortName(asset.path))},{"category",static_cast<std::uint32_t>(asset.name.category)},{"skeletal",asset.skeletal}});
        }
        return {{"total",matched},{"offset",offset},{"assets",std::move(assets)},{"scanning",view->scanning}};
    }
    Json TerrainBrush(const Json& args) {
        const auto& center = args.at("center");
        const auto radius = args.at("radius").get<double>(), delta = args.at("delta").get<double>();
        Check(center.is_array() && center.size() == 2 && radius >= 1 && radius <= 100000 && std::abs(delta) <= 100000 &&
            args.at("ids").is_array() && !args.at("ids").empty() && args.at("ids").size() <= 16,
            "mcp.error_arguments","Invalid tool arguments");
        const auto ids = Ids(args,true);
        Check(!AnyLocked(c_,ids),"status.locked","Selected objects are locked; unlock them first");
        std::vector<std::pair<std::size_t,Item>> edits;
        for (const auto id : ids) {
            const auto idx = c_.items.FindIndex(id);
            if (!idx) continue;
            const auto& live = c_.items[*idx];
            const auto& item = live.item;
            Check(item.terrain && !item.terrain->IsStrip() && !item.mirror_axes && item.pose.rotation == Vector{} && item.pose.scale == Vector{1,1,1},
                "error.terrain_pose","Use unrotated terrain tiles with unit scale");
            auto grid = SculptTerrain(*item.terrain,item.pose.position,center.at(0).get<double>(),center.at(1).get<double>(),radius,delta);
            if (!grid) continue;
            Check(grid->Valid(),"error.terrain_spec","Use raw placement, a static mesh and a valid terrain grid");
            Item next = item; next.terrain = std::move(grid);
            if (!PrepareItem(next)) return {{"loading",true},{"asset",c_.loading_path}};
            edits.emplace_back(*idx,std::move(next));
        }
        return ReplaceTerrain(edits,EditKind::terrain,{});
    }
    Json FitTerrain(const Json& args) {
        const auto& source = args.at("items");
        Check(source.is_array() && !source.empty() && source.size()<=16,"mcp.error_arguments","Invalid tool arguments");
        std::vector<std::pair<std::size_t,Item>> edits;
        std::vector<std::uint64_t> absorbed;
        std::unordered_set<std::uint64_t> seen;
        for (const auto& value : source) {
            const auto ids = Ids(value,true);
            Check(!ids.empty() && ids.size()<=256,"mcp.error_ids","Invalid or missing object IDs");
            Check(!AnyLocked(c_,ids),"status.locked","Selected objects are locked; unlock them first");
            const auto index = *c_.items.FindIndex(ids.front());
            Item next = c_.items[index].item;
            for (auto id : ids) {
                const auto& item = c_.items.Find(id)->item;
                Check(seen.insert(id).second && item.group==next.group && item.subgroups==next.subgroups &&
                    item.collision==next.collision && !item.hidden && !item.mirror_axes && !item.source_mesh &&
                    item.furniture_class.empty() && !item.light && item.source_lights.empty(),
                    "mcp.error_arguments","Invalid tool arguments");
                if (id!=ids.front()) absorbed.push_back(id);
            }
            next.pose = Patch({},value.at("pose"),false);
            next.asset = value.value("asset",next.asset);
            Check(AssetPath(next.asset),"error.mesh","The engine did not accept this mesh");
            try { next.terrain = DecodeTerrain(value.at("terrain")); }
            catch (const std::exception&) {
                throw std::runtime_error(c_.localizer.Text("error.terrain_spec","Use raw placement, a static mesh and a valid terrain grid"));
            }
            if (!PrepareItem(next)) return {{"loading",true},{"asset",c_.loading_path}};
            edits.emplace_back(index,std::move(next));
        }
        return ReplaceTerrain(edits,EditKind::replace,absorbed);
    }
    Json ReplaceTerrain(const std::vector<std::pair<std::size_t,Item>>& edits,EditKind kind,
                        const std::vector<std::uint64_t>& absorbed) {
        if (edits.empty()) return {{"loading",false},{"updated",0}};
        // Prepare the complete stroke before replacing a tile. A failed cook
        // must not leave half a seam at the old height.
        std::vector<LiveItem> fresh;
        fresh.reserve(edits.size());
        try {
            for (const auto& [idx,next] : edits) fresh.push_back(c_.engine->Spawn(next,c_.items[idx].id,false));
            BeginEdit(c_,kind);
            SetSelection(c_,{});
            for (std::size_t i=0;i<edits.size();++i) {
                LiveItem old = c_.items[edits[i].first];
                ReplaceSceneItem(c_, edits[i].first, std::move(fresh[i]));
                fresh[i] = std::move(old);
            }
            for (auto id : absorbed) {
                auto old = EraseSceneItem(c_,id);
                c_.discarded_previews.push_back(std::move(*old));
            }
            ++c_.edit_revision; ++c_.scene_revision; c_.editor_frame.store({});
            FinishEdit(c_);
        } catch (...) {
            for (const auto& actor : fresh) { try { c_.engine->Destroy(actor); } catch (...) {} }
            FinishEdit(c_); throw;
        }
        for (auto& actor : fresh) c_.discarded_previews.push_back(std::move(actor));
        return {{"loading",false},{"updated",edits.size()},{"merged",absorbed.size()}};
    }
    Json Call(std::string_view name,const Json& args) {
        if (name == "catalog.search") return Catalog(args);
        if (name == "status") return StatusInfo();
        if (name == "scene.list") return Scene(args);
        if (name == "native.list") return NativeList(args);
        Check(c_.active && c_.ready,"mcp.error_world","The current world is not ready for editing");
        if (name == "scene.set_puddles") {
            c_.pending_disable_puddles.store(args.at("disabled").get<bool>() ? 1 : 0);
            return {{"accepted",true}};
        }
        if (name == "objects.furniture_info") return InspectFurniture(args);
        if (name == "objects.lighting_info") return InspectLighting(args);
        if (name == "objects.capabilities") return Capabilities(args);
        if (name == "objects.game_ui") {
            const auto id = args.at("id").get<std::uint64_t>();
            const auto* item = c_.items.Find(id);
            Check(item && c_.engine->Alive(*item),"mcp.error_ids","Invalid or missing object IDs");
            auto info = c_.engine->FurnitureGameUI(*item,PlayerController()); info["id"] = id; return info;
        }
        if (name == "scene.trace") {
            const auto start = args.at("start").get<Vector>(),end = args.at("end").get<Vector>();
            Check(Finite(start) && Finite(end),"mcp.error_arguments","Invalid tool arguments");
            std::vector<Address> ignored;
            Handle pawn{},controller{};
            if (HasObjectHandles(c_.player) && c_.player->get_object_handles(c_.player->user,&pawn,&controller).code == 0)
                if (const auto actor = c_.engine->Resolve(pawn)) ignored.push_back(actor);
            if (args.value("character_floor",false)) {
                Check(!args.value("ignore_placed",true) && !args.contains("pawn_capsule") && !args.contains("trace_complex") &&
                    start[0]==end[0] && start[1]==end[1] && start[2]>end[2] && start[2]-end[2]<=100000,
                    "mcp.error_arguments","Invalid tool arguments");
                return c_.engine->CharacterFloor(pawn,start,static_cast<float>(start[2]-end[2]));
            }
            if (args.value("ignore_placed",true)) {
                c_.engine->AppendIsmContainerActors(ignored);
                if (c_.items.ActorCount() > 0) {
                    c_.items.QuerySegmentXY(start, end, 10.0, [&](std::size_t, const LiveItem& item) {
                        if (!item.ism_managed) AppendIgnoredItemActors(*c_.engine, item, ignored);
                    });
                }
            }
            if (args.contains("pawn_capsule")) {
                const auto& capsule = args.at("pawn_capsule");
                const auto radius = capsule.at("radius").get<float>(),half_height = capsule.at("half_height").get<float>();
                Check(radius > 0 && half_height >= radius && std::isfinite(half_height),"mcp.error_arguments","Invalid tool arguments");
                const auto hit = c_.engine->TracePawn(start,end,ignored,radius,half_height,args.value("trace_complex",false));
                if (!hit) return {{"hit",false}};
                return {{"hit",true},{"position",hit->point},{"normal",hit->normal},{"center",hit->center},
                        {"distance",hit->distance},{"initial_overlap",hit->initial}};
            }
            const auto hit = c_.engine->TraceRay(start,end,ignored,nullptr,args.value("trace_complex",true));
            if (!hit) return {{"hit",false}};
            return {{"hit",true},{"position",hit->first},{"normal",hit->second},{"distance",editor::geometry::Length(editor::geometry::Sub(hit->first,start))}};
        }
        Check(!Busy(),"mcp.error_busy","Another scene operation is still running; poll status before editing again");
        if (name == "objects.close_ui" || name == "objects.piano_key") {
            const auto id = args.at("id").get<std::uint64_t>();
            const auto* item = c_.items.Find(id);
            Check(item && c_.engine->Alive(*item),"mcp.error_ids","Invalid or missing object IDs");
            if (name == "objects.close_ui") c_.engine->FurnitureCloseUI(*item,PlayerController(),args.at("kind").get<std::string>());
            else {
                Check(args.at("slot").is_number_integer() && args.at("scale").is_number_integer(),"mcp.error_arguments","Invalid tool arguments");
                const auto slot = args.at("slot").get<std::int64_t>(),scale = args.at("scale").get<std::int64_t>();
                Check(slot >= 0 && slot <= 255 && scale >= 0 && scale <= 255,"mcp.error_arguments","Invalid tool arguments");
                c_.engine->FurniturePianoKey(*item,PlayerController(),static_cast<std::uint8_t>(slot),static_cast<std::uint8_t>(scale),args.at("pressed").get<bool>());
            }
            return {{"accepted",true}};
        }
        if (name == "assets.inspect") {
            const auto asset = args.at("asset").get<std::string>();
            Check(AssetPath(asset),"mcp.error_arguments","Invalid tool arguments");
            const auto paths = args.value("objects",std::vector<std::string>{asset});
            const auto package = asset.substr(0,asset.rfind('.'))+".";
            Check(!paths.empty() && paths.size() <= 8 && std::all_of(paths.begin(),paths.end(),[&](const auto& path) {
                return path.size() <= 1024 && path.starts_with(package);
            }),"mcp.error_arguments","Invalid tool arguments");
            c_.asset_inspection_loading = true;
            try {
                if (!EnsureWorldAsset(c_,asset)) return {{"loading",true},{"asset",asset}};
            } catch (...) { c_.asset_inspection_loading = false; throw; }
            c_.asset_inspection_loading = false;
            Json objects = Json::array();
            for (const auto& path : paths) objects.push_back(c_.engine->InspectObject(path));
            return {{"loading",false},{"asset",asset},{"objects",std::move(objects)}};
        }
        if (name == "selection.set") { SelectIds(args,true); return StatusInfo(); }
        if (name == "terrain.fit") return FitTerrain(args);
        if (name == "terrain.brush") return TerrainBrush(args);
        if (name == "player.teleport") {
            const auto& position = args.at("position");
            Check(position.is_array() && position.size() == 3,"mcp.error_arguments","Invalid tool arguments");
            Pose destination; destination.position = position.get<Vector>();
            Check(destination.Valid(),"mcp.error_arguments","Invalid tool arguments");
            Check(c_.player && c_.player->snapshot && c_.player_teleport && c_.player_teleport->teleport && c_.session_world.id,
                "error.teleport_unavailable","Player teleport is unavailable");
            AnomalyNtePlayerSnapshotV1 player{sizeof(player)};
            Check(c_.player->snapshot(c_.player->user,&player).code == 0 && (player.flags&ANOMALY_NTE_SNAPSHOT_V1_VALID) &&
                !(player.flags&ANOMALY_NTE_SNAPSHOT_V1_STALE) && player.handle.id,"error.teleport_unavailable","Player teleport is unavailable");
            AnomalyNtePlayerTeleportRequestV1 request{sizeof(request)};
            request.world = c_.session_world; request.player = player.handle;
            std::copy(destination.position.begin(),destination.position.end(),request.position);
            Check(c_.player_teleport->teleport(c_.player_teleport->user,&request).code == 0,
                "error.player_teleport_failed","Could not teleport the player");
            return {{"accepted",true},{"position",destination.position}};
        }
        if (name == "objects.spawn") {
            const auto& source = args.at("items"); Check(source.is_array() && !source.empty() && source.size() <= Limits::SpawnBatch,"mcp.error_arguments","Invalid tool arguments");
            Check(c_.items.size()+source.size() <= SceneLimit(c_),"error.limit","The scene object limit has been reached");
            std::vector<QueuedSpawn> items; items.reserve(source.size());
            for (const auto& value : source) {
                Item item; item.asset = value.at("asset").get<std::string>(); item.pose = Patch({},value.value("pose",Json::object()),false); item.collision = value.value("collision",true); item.hidden = value.value("hidden",false);
                item.dry_surface = value.value("dry_surface",false);
                bool has_cd{}; item.custom_data = ParseCustomData(value, has_cd);
                if (value.contains("light")) item.light = ParseLight(value.at("light"));
                if (value.contains("source_lights")) item.source_lights = ParseSourceLights(value.at("source_lights"));
                if (value.contains("mesh_source")) item.source_mesh = ParseMeshSource(value.at("mesh_source"));
                item.furniture_class = value.contains("furniture_class")
                    ? value.at("furniture_class").get<std::string>() : DefaultFurnitureClass(item.asset);
                Check(item.furniture_class.empty() || FurnitureClassPath(item.furniture_class),"error.furniture_class","The furniture class is unavailable or incompatible");
                Check(AssetPath(item.asset),"error.mesh","The engine did not accept this mesh");
                const auto placement = value.value("placement",std::string{"raw"});
                Check(placement == "raw" || placement == "anchor" || placement == "surface","mcp.error_arguments","Invalid tool arguments");
                if (value.contains("terrain")) {
                    if (!value.contains("furniture_class")) item.furniture_class.clear();
                    Check(placement == "raw" && !item.source_mesh && item.furniture_class.empty(),
                        "error.terrain_spec","Use raw placement, a static mesh and a valid terrain grid");
                    try { item.terrain = DecodeTerrain(value.at("terrain")); }
                    catch (const std::exception&) {
                        throw std::runtime_error(c_.localizer.Text("error.terrain_spec","Use raw placement, a static mesh and a valid terrain grid"));
                    }
                }
                const SpawnMode mode = placement == "surface" ? SpawnMode::surface : placement == "anchor" ? SpawnMode::anchor : SpawnMode::raw;
                items.emplace_back(std::move(item), mode, value.value("align_surface",false), value.value("ignore_placed",false));
                if (!value.contains("furniture_class") && !value.contains("terrain")) items.back().furniture_policy = FurniturePolicy::automatic;
            }
            Begin("spawn",Phase::queue,items.size()); BeginEdit(c_,EditKind::place); c_.restore_queue.assign(items.begin(),items.end()); c_.spawn_selection.clear(); c_.select_spawned = true;
            return {{"accepted",true},{"job",JobInfo()}};
        }
        if (name == "objects.set_furniture" || name == "objects.set_source_lights") {
            const bool furniture = name == "objects.set_furniture";
            std::optional<std::string> actor_class;
            std::optional<bool> collision;
            if (furniture && args.contains("furniture_class")) actor_class = args.at("furniture_class").get<std::string>();
            if (furniture && args.contains("collision")) collision = args.at("collision").get<bool>();
            Check(!actor_class || actor_class->empty() || FurnitureClassPath(*actor_class),"error.furniture_class","The furniture class is unavailable or incompatible");
            const auto asset = furniture ? args.value("asset",std::string{}) : std::string{};
            Check(!furniture || actor_class || (!args.contains("asset") && !collision.has_value()),"mcp.error_arguments","Invalid tool arguments");
            Check(asset.empty() || AssetPath(asset),"error.asset","Only valid /Game or /Engine asset paths are accepted");
            const auto sources = furniture ? std::vector<LightSource>{} : ParseSourceLights(args.at("source_lights"));
            const bool set_mesh_source = !furniture && args.contains("mesh_source");
            const auto mesh_source = set_mesh_source ? ParseMeshSource(args.at("mesh_source")) : std::optional<MeshSource>{};
            const auto target_ids = args.contains("ids")
                ? (args.value("expand_group",!furniture || actor_class.has_value()) ? SelectItems(c_.items,{},Ids(args),SelectionMode::replace) : Ids(args))
                : c_.selected_ids;
            Check(!target_ids.empty(),"mcp.error_ids","Invalid or missing object IDs");
            Check(!AnyLocked(c_,target_ids),"status.locked","Selected objects are locked; unlock them first");
            const std::unordered_set<std::uint64_t> targets(target_ids.begin(),target_ids.end());
            std::unordered_map<std::uint64_t,Item> replacements;
            const bool automatic = furniture && !actor_class.has_value();
            std::vector<std::uint64_t> fallback_ids;
            for (const auto id : target_ids) {
                const auto* live_ptr = c_.items.Find(id);
                if (!live_ptr) continue;
                const auto& live = *live_ptr;
                if (furniture) {
                    auto next = FurnitureReplacement(live.item,actor_class,asset,collision);
                    if (!next) continue;
                    if (!PrepareItem(*next,automatic ? FurniturePolicy::automatic : FurniturePolicy::strict))
                        return {{"loading",true},{"asset",c_.loading_path}};
                    // A failed class load ends preflight before any existing actor is replaced.
                    if (automatic && next->furniture_class.empty())
                        return {{"loading",false},{"updated",0},{"count",c_.items.size()},{"fallback_ids",Json::array({live.id})}};
                    replacements.emplace(live.id,std::move(*next));
                } else {
                    auto spec = live.item;
                    Check(!spec.terrain || !mesh_source,"error.terrain_spec","Use raw placement, a static mesh and a valid terrain grid");
                    spec.source_lights = sources;
                    if (set_mesh_source) spec.source_mesh = mesh_source;
                    if ((live.item.source_mesh != spec.source_mesh || !SameSourceLightLayout(live.item.source_lights,sources)) &&
                        !PrepareItem(spec)) return {{"loading",true},{"asset",c_.loading_path}};
                    if (set_mesh_source && live.item.source_mesh != mesh_source)
                        replacements.emplace(live.id,std::move(spec));
                }
            }
            if (furniture && replacements.empty()) return {{"loading",false},{"updated",0},{"count",c_.items.size()}};
            BeginEdit(c_,furniture ? EditKind::furniture : EditKind::lighting);
            std::size_t updated{};
            bool selection_cleared{};
            try {
                for (const auto id : target_ids) {
                    const auto idx = c_.items.FindIndex(id);
                    if (!idx) continue;
                    if (const auto next = replacements.find(id); next != replacements.end()) {
                        LiveItem replacement;
                        try { replacement = c_.engine->Spawn(next->second,id,false); }
                        catch (const std::runtime_error& error) {
                            if (!automatic || c_.engine->Faulted()) throw;
                            // The original object is already a mesh. Keep it and its stable actor handle.
                            WarnFurnitureFallback(c_,next->second.furniture_class,error.what());
                            fallback_ids.push_back(id);
                            continue;
                        }
                        try { if (!selection_cleared) { SetSelection(c_,{}); selection_cleared = true; } }
                        catch (...) { try { c_.engine->Destroy(replacement); } catch (...) {} throw; }
                        try { c_.discarded_previews.push_back(c_.items[*idx]); }
                        catch (...) { try { c_.engine->Destroy(replacement); } catch (...) {} throw; }
                        ReplaceSceneItem(c_, *idx, std::move(replacement));
                    } else {
                        if (furniture || c_.items[*idx].item.source_lights == sources) continue;
                        auto& live = MutableSceneItem(c_, *idx);
                        TrackIsmChange track{c_, *idx};
                        c_.engine->SetSourceLights(live,sources);
                    }
                    ++updated;
                }
            } catch (...) {
                FinishEdit(c_);
                if (updated) { ++c_.edit_revision; ++c_.scene_revision; c_.editor_frame.store({}); }
                throw;
            }
            FinishEdit(c_);
            if (updated) { ++c_.edit_revision; ++c_.scene_revision; c_.editor_frame.store({}); }
            Json result{{"loading",false},{"updated",updated},{"count",c_.items.size()}};
            if (!fallback_ids.empty()) result["fallback_ids"] = std::move(fallback_ids);
            return result;
        }
        if (name == "objects.interact") {
            const auto id = args.at("id").get<std::uint64_t>();
            const auto* found = c_.items.Find(id);
            Check(found && c_.engine->Alive(*found),"mcp.error_ids","Invalid or missing object IDs");
            Check(!c_.locked_ids.contains(id),"status.locked","Selected objects are locked; unlock them first");
            const auto controller = PlayerController();
            if (args.contains("index")) {
                Check(args.at("index").is_number_integer(),"mcp.error_arguments","Invalid tool arguments");
                const auto index = args.at("index").get<std::int64_t>();
                Check(index >= 0 && index <= 31,"mcp.error_arguments","Invalid tool arguments");
                c_.engine->InteractFurniture(*found,controller,static_cast<std::int32_t>(index));
            } else c_.engine->InteractFurniture(*found,controller);
            auto info = c_.engine->FurnitureInfo(*found,controller); info["id"] = id;
            return info;
        }
        if (name == "objects.set_light") {
            const auto light = ParseLight(args.at("light"));
            const auto target_ids = args.contains("ids")
                ? (args.value("expand_group",true) ? SelectItems(c_.items,{},Ids(args),SelectionMode::replace) : Ids(args))
                : c_.selected_ids;
            Check(!target_ids.empty(),"mcp.error_ids","Invalid or missing object IDs");
            Check(!AnyLocked(c_,target_ids),"status.locked","Selected objects are locked; unlock them first");
            BeginEdit(c_,EditKind::lighting);
            std::size_t updated{};
            try {
                for (const auto id : target_ids) {
                    const auto idx = c_.items.FindIndex(id);
                    if (idx && c_.items[*idx].item.light != light) {
                        auto& item = MutableSceneItem(c_, *idx);
                        TrackIsmChange track{c_, *idx};
                        c_.engine->SetLight(item,light);
                        ++updated;
                    }
                }
            } catch (...) {
                FinishEdit(c_);
                if (updated) { ++c_.edit_revision; ++c_.scene_revision; c_.editor_frame.store({}); }
                throw;
            }
            FinishEdit(c_);
            if (updated) { ++c_.edit_revision; ++c_.scene_revision; c_.editor_frame.store({}); }
            return StatusInfo();
        }
        if (name == "objects.set_variant") {
            bool provided{};
            const auto cdata = ParseCustomData(args, provided);
            Check(provided, "mcp.error_arguments", "Invalid tool arguments");
            const auto target_ids = args.contains("ids")
                ? (args.value("expand_group", true) ? SelectItems(c_.items, {}, Ids(args), SelectionMode::replace) : Ids(args))
                : c_.selected_ids;
            Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            Check(!AnyLocked(c_, target_ids), "status.locked", "Selected objects are locked; unlock them first");
            BeginEdit(c_, EditKind::variant);
            try {
                Engine::IsmFlush flush{*c_.engine};
                for (const auto id : target_ids) {
                    const auto idx = c_.items.FindIndex(id);
                    if (idx && c_.engine->Alive(c_.items[*idx]) && c_.items[*idx].item.custom_data != cdata) {
                        auto& item = MutableSceneItem(c_, *idx);
                        c_.engine->SetCustomData(item, cdata, true);
                    }
                }
            } catch (...) { FinishEdit(c_); throw; }
            FinishEdit(c_);
            ++c_.edit_revision; ++c_.scene_revision;
            return StatusInfo();
        }
        if (name == "native.pick_ray") {
            const auto start = args.at("start").get<Vector>(), end = args.at("end").get<Vector>();
            Check(Finite(start) && Finite(end), "mcp.error_arguments", "Invalid tool arguments");
            const auto diff = editor::geometry::Sub(end, start);
            const double dist = editor::geometry::Length(diff);
            Check(dist > 1.0, "mcp.error_arguments", "Invalid tool arguments");
            const bool do_select = args.value("select", true);
            const auto cand_idx = args.value("candidate_index", std::size_t{});
            Check(cand_idx < 8, "mcp.error_arguments", "Invalid tool arguments");
            std::vector<Address> ignored;
            const auto add_ign = [&](Handle h) { if (const auto a = c_.engine->Resolve(h)) ignored.push_back(a); };
            Handle pawn{}, controller{};
            if (HasObjectHandles(c_.player) && c_.player->get_object_handles(c_.player->user, &pawn, &controller).code == 0) add_ign(pawn);
            c_.engine->AppendIsmContainerActors(ignored);
            if (c_.items.ActorCount() > 0) {
                c_.items.QuerySegmentXY(start, end, 10.0, [&](std::size_t, const LiveItem& item) {
                    if (!item.ism_managed) AppendIgnoredItemActors(*c_.engine, item, ignored);
                });
            }
            auto pick_res = c_.engine->PickNativeAlongRay(start, diff, dist, ignored);
            if (pick_res.candidates.empty()) {
                return {{"hit", false}, {"hit_fastgeo", pick_res.hit_fastgeo}, {"picked_id", nullptr}, {"candidates", Json::array()}};
            }
            const std::size_t chosen = std::min(cand_idx, pick_res.candidates.size() - 1);
            std::uint64_t picked_id{};
            {
                auto picked = pick_res.candidates[chosen];
                const auto existing = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) {
                    return SameNativeKey(e, picked);
                });
                if (existing != c_.native_edits.end()) {
                    picked_id = existing->id;
                } else {
                    picked.id = c_.next_native_id++;
                    picked_id = picked.id;
                    c_.native_edits.push_back(std::move(picked));
                }
            }
            if (do_select) {
                SelectNative(c_, picked_id, SelectionMode::replace, true);
            } else {
                ++c_.edit_revision; ++c_.scene_revision;
            }
            Json cand_list = Json::array();
            for (std::size_t i = 0; i < pick_res.candidates.size(); ++i) {
                auto entry = NativeEditJson(pick_res.candidates[i]);
                entry["index"] = i;
                const auto tracked = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) {
                    return SameNativeKey(e, pick_res.candidates[i]);
                });
                entry["id"] = tracked != c_.native_edits.end() ? Json(tracked->id) : Json(nullptr);
                cand_list.push_back(std::move(entry));
            }
            return {{"hit", true}, {"hit_fastgeo", pick_res.hit_fastgeo}, {"picked_id", picked_id},
                {"candidates", std::move(cand_list)}, {"selected_native_ids", c_.selected_native_ids}};
        }
        if (name == "native.scan_area") {
            Vector center{};
            if (args.contains("center")) {
                center = args.at("center").get<Vector>();
                Check(Finite(center), "mcp.error_arguments", "Invalid tool arguments");
            } else if (c_.player_valid) {
                center = c_.player_position;
            } else if (c_.camera_valid) {
                center = {c_.camera.position[0], c_.camera.position[1], c_.camera.position[2]};
            } else {
                Check(false, "mcp.error_arguments", "Invalid tool arguments");
            }
            const double radius = args.value("radius", 1500.0);
            Check(std::isfinite(radius) && radius >= 10.0 && radius <= 20000.0, "mcp.error_arguments", "Invalid tool arguments");
            const auto query = args.value("query", std::string{});
            Check(query.size() <= 256, "mcp.error_arguments", "Invalid tool arguments");
            const auto limit = std::clamp<std::size_t>(args.value("limit", std::size_t{32}), 1, 128);
            const bool track = args.value("track", false);
            const bool do_select = track && args.value("select", false);
            std::vector<Address> ignored;
            const auto add_ign = [&](Handle h) { if (const auto a = c_.engine->Resolve(h)) ignored.push_back(a); };
            Handle pawn{}, controller{};
            if (HasObjectHandles(c_.player) && c_.player->get_object_handles(c_.player->user, &pawn, &controller).code == 0) add_ign(pawn);
            AppendIgnoredSceneActors(c_,ignored);
            auto scan = c_.engine->ScanNativeInArea(center, radius, query, limit, ignored);
            Json items = Json::array();
            std::vector<std::uint64_t> tracked_ids;
            bool added_any{};
            for (auto& candidate : scan.items) {
                const auto existing = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) {
                    return SameNativeKey(e, candidate);
                });
                // New entries use the independent scan result, even if tracking reallocates.
                const bool tracked = existing != c_.native_edits.end();
                const NativeEdit& src = tracked ? *existing : candidate;
                if (!tracked && track) {
                    candidate.id = c_.next_native_id++;
                    c_.native_edits.push_back(candidate);
                    added_any = true;
                }
                const auto id = src.id;
                if (id && track && !Contains(tracked_ids, id)) tracked_ids.push_back(id);
                auto entry = NativeEditJson(src);
                entry["id"] = id ? Json(id) : Json(nullptr);
                entry["tracked"] = id != 0;
                entry["name"] = AssetPath(src.asset) ? c_.names->Name(src.asset).label : src.actor_name;
                entry["distance"] = editor::geometry::Length(editor::geometry::Sub(src.pose.position, center));
                items.push_back(std::move(entry));
            }
            if (do_select && !tracked_ids.empty()) {
                SetNativeSelection(c_, tracked_ids);
            } else if (added_any) {
                ++c_.edit_revision; ++c_.scene_revision;
            }
            return {{"center", center}, {"radius", radius}, {"total_matched", scan.total_matched}, {"truncated", scan.truncated},
                {"items", std::move(items)}, {"tracked_ids", tracked_ids}, {"selected_native_ids", c_.selected_native_ids}};
        }
        if (name == "native.transform") {
            const bool has_pose = args.contains("pose");
            const bool snap_ground = args.value("snap_ground", false);
            const bool align_surface = args.value("align_surface", false);
            const bool delta = args.value("delta", false);
            Check(has_pose || snap_ground, "mcp.error_arguments", "Invalid tool arguments");
            const auto target_ids = NativeTargetIds(args, true);
            Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            std::vector<NativeEdit*> targets;
            for (const auto id : target_ids) {
                const auto found = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                if (found != c_.native_edits.end() && !found->hidden && c_.engine->NativeAlive(*found)) targets.push_back(&*found);
            }
            Check(!targets.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            BeginEdit(c_, EditKind::transform);
            try {
                if (has_pose) {
                    if (targets.size() == 1) {
                        const Pose next = Patch(targets.front()->pose, args.at("pose"), delta);
                        c_.engine->MoveNative(*targets.front(), next, true);
                    } else {
                        Vector low{1e30, 1e30, 1e30}, high{-1e30, -1e30, -1e30};
                        for (auto* edit : targets) {
                            for (const auto& pt : edit->corners) {
                                for (std::size_t a = 0; a < 3; ++a) { low[a] = std::min(low[a], pt[a]); high[a] = std::max(high[a], pt[a]); }
                            }
                        }
                        Pose root_start;
                        for (std::size_t a = 0; a < 3; ++a) root_start.position[a] = std::midpoint(low[a], high[a]);
                        Pose root_target = Patch(root_start, args.at("pose"), delta);
                        double min_ratio = 0.0, max_ratio = 1e9;
                        for (auto* edit : targets) {
                            for (std::size_t a = 0; a < 3; ++a) {
                                min_ratio = std::max(min_ratio, 0.01 / edit->pose.scale[a]);
                                max_ratio = std::min(max_ratio, 1000.0 / edit->pose.scale[a]);
                            }
                        }
                        if (min_ratio <= max_ratio) {
                            const double avg = (root_target.scale[0] + root_target.scale[1] + root_target.scale[2]) / 3.0;
                            root_target.scale.fill(std::clamp(avg, min_ratio, max_ratio));
                        }
                        for (auto* edit : targets) {
                            const Pose next = Engine::NativePoseUnderDelta(edit->pose, root_start, root_target);
                            if (next.Valid()) c_.engine->MoveNative(*edit, next, true);
                        }
                    }
                }
                if (snap_ground) {
                    std::vector<Address> ignored;
                    Handle pawn{}, controller{};
                    if (HasObjectHandles(c_.player) && c_.player->get_object_handles(c_.player->user, &pawn, &controller).code == 0) {
                        if (const auto a = c_.engine->Resolve(pawn)) ignored.push_back(a);
                    }
                    for (auto* edit : targets) {
                        if (edit->kind == NativeKind::static_mesh && edit->actor.id) {
                            if (const auto a = c_.engine->Resolve(edit->actor)) ignored.push_back(a);
                        }
                    }
                    if (targets.size() > 1 && NativeSelectionSingleGroup(c_.native_edits, target_ids)) {
                        NativeEdit* lowest{};
                        double lowest_z = 1e30;
                        for (auto* edit : targets) {
                            double z = edit->corners[0][2];
                            for (const auto& pt : edit->corners) z = std::min(z, pt[2]);
                            if (!lowest || z < lowest_z) { lowest = edit; lowest_z = z; }
                        }
                        if (lowest) {
                            const auto hit = c_.engine->TraceGroundForNative(*lowest, ignored);
                            if (hit && Finite(hit->first) && Finite(hit->second)) {
                                const double dz = hit->first[2] - lowest_z;
                                if (std::abs(dz) > 0.05) {
                                    for (auto* edit : targets) {
                                        Pose next = edit->pose;
                                        next.position[2] += dz;
                                        if (next.Valid()) c_.engine->MoveNative(*edit, next, true);
                                    }
                                }
                            }
                        }
                    } else {
                        for (auto* edit : targets) {
                            double bottom_z = edit->corners[0][2];
                            for (const auto& pt : edit->corners) bottom_z = std::min(bottom_z, pt[2]);
                            const auto hit = c_.engine->TraceGroundForNative(*edit, ignored);
                            if (!hit || !Finite(hit->first) || !Finite(hit->second)) continue;
                            Pose next = edit->pose;
                            if (align_surface) {
                                next = editor::AlignPoseToSurface(edit->pose, edit->anchor, edit->corners, hit->first, hit->second, edit->pose.rotation[1]);
                            } else {
                                const double dz = hit->first[2] - bottom_z;
                                if (std::abs(dz) > 0.05) next.position[2] += dz;
                            }
                            if (next.Valid() && !SamePose(next, edit->pose)) c_.engine->MoveNative(*edit, next, true);
                        }
                    }
                }
            } catch (...) { FinishEdit(c_); throw; }
            FinishEdit(c_);
            c_.ground_cache = {};
            c_.editor_frame.store({});
            ++c_.edit_revision; ++c_.scene_revision;
            return StatusInfo();
        }
        if (name == "native.hide") {
            const bool hide = args.at("hidden").get<bool>();
            const bool all = args.value("all", false);
            std::vector<std::uint64_t> target_ids;
            if (all) {
                target_ids.reserve(c_.native_edits.size());
                for (const auto& edit : c_.native_edits) target_ids.push_back(edit.id);
            } else {
                target_ids = NativeTargetIds(args, true);
                Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            }
            if (!target_ids.empty()) {
                BeginEdit(c_, EditKind::hide);
                try {
                    for (const auto id : target_ids) {
                        const auto found = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                        if (found == c_.native_edits.end() || !c_.engine->NativeAlive(*found)) continue;
                        if (found->hidden != hide) c_.engine->SetNativeHidden(*found, hide);
                        if (hide) std::erase(c_.selected_native_ids, found->id);
                    }
                    c_.native_drag = {};
                    PruneUnmodifiedNative(c_);
                } catch (...) { FinishEdit(c_); throw; }
                FinishEdit(c_);
                c_.ground_cache = {};
                c_.editor_frame.store({});
                ++c_.edit_revision; ++c_.scene_revision;
            }
            return StatusInfo();
        }
        if (name == "native.group") {
            const auto target_ids = NativeTargetIds(args, false);
            Check(target_ids.size() > 1, "mcp.error_ids", "Invalid or missing object IDs");
            if (!NativeSelectionSingleGroup(c_.native_edits, target_ids)) {
                BeginEdit(c_, EditKind::group);
                try {
                    const auto group_id = c_.next_native_group_id++;
                    for (auto& edit : c_.native_edits) {
                        if (Contains(target_ids, edit.id)) edit.group = group_id;
                    }
                    PruneSingleNativeGroups(c_);
                    SetNativeSelection(c_, target_ids);
                } catch (...) { FinishEdit(c_); throw; }
                FinishEdit(c_);
            }
            return StatusInfo();
        }
        if (name == "native.ungroup") {
            const auto target_ids = NativeTargetIds(args, true);
            Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            if (NativeSelectionHasAnyGroup(c_.native_edits, target_ids)) {
                BeginEdit(c_, EditKind::ungroup);
                try {
                    for (auto& edit : c_.native_edits) {
                        if (Contains(target_ids, edit.id)) edit.group = 0;
                    }
                    PruneSingleNativeGroups(c_);
                    PruneUnmodifiedNative(c_);
                } catch (...) { FinishEdit(c_); throw; }
                FinishEdit(c_);
                ++c_.edit_revision; ++c_.scene_revision;
            }
            return StatusInfo();
        }
        if (name == "native.set_variant") {
            bool provided{};
            const auto cdata = ParseCustomData(args, provided);
            Check(provided, "mcp.error_arguments", "Invalid tool arguments");
            const auto target_ids = NativeTargetIds(args, true);
            Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            std::size_t updated{}, unsupported{};
            BeginEdit(c_, EditKind::variant);
            try {
                for (const auto id : target_ids) {
                    const auto found = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                    if (found == c_.native_edits.end() || !c_.engine->NativeAlive(*found)) continue;
                    if (found->custom_data == cdata) continue;
                    if (c_.engine->SetNativeCustomData(*found, cdata)) ++updated;
                    else ++unsupported;
                }
            } catch (...) { FinishEdit(c_); throw; }
            FinishEdit(c_);
            if (updated > 0) { ++c_.edit_revision; ++c_.scene_revision; }
            auto resp = StatusInfo();
            resp["updated"] = updated;
            resp["unsupported"] = unsupported;
            return resp;
        }
        if (name == "native.clone_to_placed") {
            const auto target_ids = NativeTargetIds(args, true);
            Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            Vector offset{};
            if (args.contains("offset")) {
                offset = args.at("offset").get<Vector>();
                Check(Finite(offset), "mcp.error_arguments", "Invalid tool arguments");
            }
            std::vector<const NativeEdit*> targets;
            for (const auto id : target_ids) {
                const auto found = std::find_if(c_.native_edits.begin(), c_.native_edits.end(), [&](const NativeEdit& e) { return e.id == id; });
                if (found != c_.native_edits.end() && AssetPath(found->asset) && c_.engine->NativeAlive(*found)) targets.push_back(&*found);
            }
            Check(!targets.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            Check(targets.size() <= Limits::SpawnBatch && c_.items.size() + targets.size() <= SceneLimit(c_),
                "error.limit", "The scene object limit has been reached");
            std::vector<QueuedSpawn> queued;
            queued.reserve(targets.size());
            for (auto& spec : NativeCloneItems(c_, targets, offset))
                queued.emplace_back(std::move(spec), SpawnMode::raw);
            Begin("clone_native", Phase::queue, queued.size());
            BeginEdit(c_, EditKind::place);
            c_.restore_queue.assign(queued.begin(), queued.end());
            c_.spawn_selection.clear();
            c_.select_spawned = true;
            return {{"accepted", true}, {"job", JobInfo()}};
        }
        if (name == "native.restore") {
            const bool all = args.value("all", false);
            std::vector<std::uint64_t> target_ids;
            if (!all) {
                target_ids = NativeTargetIds(args, true);
                Check(!target_ids.empty(), "mcp.error_ids", "Invalid or missing object IDs");
            }
            NativeRestoreResult result;
            if (!c_.native_edits.empty()) {
                BeginEdit(c_, EditKind::restore);
                try {
                    result = RestoreNativeTargets(c_, target_ids, all);
                } catch (...) { FinishEdit(c_); throw; }
                FinishEdit(c_);
            }
            auto response = StatusInfo();
            response["restored"] = result.restored;
            response["skipped"] = result.skipped;
            return response;
        }
        if (name == "selection.transform") {
            auto ids = SelectionIds(args); Check(!ids.empty(),"mcp.error_ids","Invalid or missing object IDs");
            Check(!AnyLocked(c_, ids),"status.locked","Selected objects are locked; unlock them first");
            SetSelection(c_, std::move(ids));
            Begin("transform",Phase::selection); job_.ids = c_.selected_ids; job_.pose = args.at("pose"); job_.relative = args.value("delta",false); job_.anchor = args.value("anchor",false);
            return {{"accepted",true},{"job",JobInfo()}};
        }
        if (name == "objects.lock") {
            const auto target_ids = args.contains("ids")
                ? (args.value("expand_group",true) ? SelectItems(c_.items,{},Ids(args),SelectionMode::replace) : Ids(args))
                : c_.selected_ids;
            Check(!target_ids.empty(),"mcp.error_ids","Invalid or missing object IDs");
            const bool lock = args.at("locked").get<bool>();
            BeginEdit(c_, EditKind::lock);
            SetItemsLocked(c_, target_ids, lock);
            FinishEdit(c_);
            ++c_.edit_revision; ++c_.scene_revision;
            return StatusInfo();
        }
        if (name == "objects.hide") {
            const bool hide = args.at("hidden").get<bool>();
            const bool all = args.value("all", false);
            std::vector<std::uint64_t> target_ids;
            if (all) {
                if (!hide) {
                    target_ids.assign(c_.hidden_ids.begin(), c_.hidden_ids.end());
                } else {
                    target_ids.reserve(c_.items.size());
                    c_.items.ForEach([&](std::size_t, const LiveItem& item) {
                        if (!item.item.hidden) target_ids.push_back(item.id);
                    });
                }
            } else {
                target_ids = args.contains("ids")
                    ? (args.value("expand_group",true) ? SelectItems(c_.items,{},Ids(args),SelectionMode::replace) : Ids(args))
                    : c_.selected_ids;
                Check(!target_ids.empty(),"mcp.error_ids","Invalid or missing object IDs");
            }
            if (!target_ids.empty()) {
                BeginEdit(c_, EditKind::hide);
                try {
                    SetItemsHidden(c_, target_ids, hide);
                    if (hide) {
                        const std::unordered_set<std::uint64_t> hidden_set(target_ids.begin(), target_ids.end());
                        std::vector<std::uint64_t> remaining;
                        for (const auto id : c_.selected_ids) if (!hidden_set.contains(id)) remaining.push_back(id);
                        if (remaining.size() != c_.selected_ids.size()) SetSelection(c_, std::move(remaining));
                    }
                } catch (...) { FinishEdit(c_); throw; }
                FinishEdit(c_);
                ++c_.edit_revision; ++c_.scene_revision;
            }
            return StatusInfo();
        }
        if (name == "blueprint.import") {
            const auto path = args.at("path").get<std::string>(); const auto placement = args.value("placement",std::string{"original"});
            Check(!c_.blueprint_files.State()->busy && (placement == "original" || placement == "front"),"mcp.error_arguments","Invalid tool arguments");
            if (args.contains("pose")) static_cast<void>(Patch({},args.at("pose"),false));
            Begin("blueprint_import",Phase::file_import); job_.path = path; job_.pose = args.value("pose",Json::object()); job_.dry_surfaces = args.value("dry_surfaces",false); job_.settings.blueprint_relative = placement == "front"; job_.blueprint = c_.blueprint_files.State()->blueprint; c_.blueprint_files.Import(path);
            return {{"accepted",true},{"job",JobInfo()}};
        }
        if (name == "blueprint.export") {
            Check(!c_.blueprint_files.State()->busy,"mcp.error_busy","Another scene operation is still running; poll status before editing again");
            std::vector<LiveItem> items;
            if (args.contains("ids")) {
                const auto wanted = Ids(args);
                items.reserve(wanted.size());
                for (const auto id : wanted) if (const auto* item = c_.items.Find(id)) items.push_back(*item);
            } else {
                items.reserve(c_.items.size());
                c_.items.ForEach([&](std::size_t, const LiveItem& item) { items.push_back(item); });
            }
            Check(!items.empty(),"mcp.error_ids","Invalid or missing object IDs"); const auto path = args.at("path").get<std::string>();
            Begin("blueprint_export",Phase::file_export); job_.path = path; job_.blueprint = c_.blueprint_files.State()->blueprint; c_.blueprint_files.Export(path,std::move(items),c_.world_path,c_.group_names);
            return {{"accepted",true},{"job",JobInfo()}};
        }
        if (name == "groups.rename") {
            const auto id = args.at("group_id").get<std::uint64_t>();
            Check(id && id <= MaximumGroups && c_.items.IsGroupUsed(static_cast<std::uint32_t>(id)),"mcp.error_group","Select a group to rename it");
            Command command{Action::rename_group,c_.world,SettingsNow(),id}; command.group_name = args.at("name").get<std::string>(); Check(!command.group_name.empty() && command.group_name.size() <= 128,"mcp.error_arguments","Invalid tool arguments"); Execute(c_,command); return StatusInfo();
        }
        Action action;
        if (name == "objects.delete") {
            auto ids = SelectionIds(args);
            Check(!AnyLocked(c_, ids),"status.locked","Selected objects are locked; unlock them first");
            SetSelection(c_, std::move(ids)); action = Action::remove;
        }
        else if (name == "selection.copy") { Check(!c_.selected_ids.empty(),"mcp.error_ids","Invalid or missing object IDs"); action = Action::copy; }
        else if (name == "selection.paste") { Check(c_.clipboard && !c_.clipboard->items.empty(),"mcp.error_arguments","Invalid tool arguments"); action = Action::paste; }
        else if (name == "selection.duplicate") { Check(!c_.selected_ids.empty(),"mcp.error_ids","Invalid or missing object IDs"); action = Action::duplicate; }
        else if (name == "groups.combine") { SelectIds(args); action = Action::group; }
        else if (name == "groups.ungroup") { SelectIds(args); action = Action::ungroup; }
        else if (name == "history.undo") action = Action::undo;
        else if (name == "history.redo") action = Action::redo;
        else if (name == "layout.save") action = Action::save;
        else if (name == "layout.restore") action = Action::restore;
        else throw std::invalid_argument("Unknown MCP tool");
        Command command{action,c_.world,SettingsNow(),c_.focus,SelectionPose(c_)};
        if (action == Action::duplicate) { command.settings.move_step = args.value("distance",50.0); command.settings.snap = false; command.repeat_duplicate = false; Check(Valid(command.settings),"mcp.error_arguments","Invalid tool arguments"); }
        if (action == Action::group) { command.group_name = args.value("name",std::string{}); Check(command.group_name.size() <= 128,"mcp.error_arguments","Invalid tool arguments"); }
        if (action == Action::paste && args.contains("pose")) static_cast<void>(Patch({},args.at("pose"),false));
        const auto initial = c_.items.size(); Execute(c_,command);
        if (action == Action::paste && c_.blueprint_preview) {
            Begin("paste",Phase::preview,c_.blueprint_preview->blueprint->items.size()); job_.blueprint = c_.blueprint_preview->blueprint;
            if (args.contains("pose")) MovePreview(c_,Patch(c_.blueprint_preview->root.item.pose,args.at("pose"),false));
            return {{"accepted",true},{"job",JobInfo()}};
        }
        if (action == Action::duplicate || action == Action::restore) {
            Begin(action == Action::duplicate ? "duplicate" : "restore",Phase::queue,c_.restore_queue.size()); job_.initial = initial; return {{"accepted",true},{"job",JobInfo()}};
        }
        return StatusInfo();
    }
    void ReplyData(Handle request,Json data,bool error = false) {
        bool schedule{};
        { std::scoped_lock lock(replies_mutex_); replies_.push_back({request,std::move(data),error}); schedule = !reply_scheduled_; reply_scheduled_ = true; }
        if (schedule) { Handle task{}; if (scheduler_->schedule(scheduler_->user,0,Flush,this,&task).code != 0) { std::scoped_lock lock(replies_mutex_); reply_scheduled_ = false; replies_.clear(); } }
    }
    void ReplyGuideRequired(Handle request) {
        ReplyData(request,{{"error",{{"code","guide_required"},{"message",c_.localizer.Text("mcp.error_guide_required",
            "Call anomaly.creative-mode.guide before changing this scene")}}}},true);
    }
    static void ANOMALY_CALL Invoke(void* raw,Handle request,AnomalyStringViewV1 arguments) noexcept {
        auto& binding = *static_cast<Binding*>(raw); auto& self = *binding.self;
        try {
            if (!self.accepting_.load()) { self.ReplyData(request,{{"error",{{"code","tools_initializing"}}}},true); return; }
            const auto view = self.c_.view.load();
            auto args = Json::parse(arguments.data,arguments.data+arguments.size);
            if (!binding.read_only && !self.guide_read_.ReadAfterDelivery()) { self.ReplyGuideRequired(request); return; }
            if (binding.name == "guide") {
                const auto snapshot = self.guide_read_.Snapshot();
                const auto result = Json{{"content",Json::array({{{"type","text"},{"text",ScopedMcpGuide(McpGuideText)}}})}}.dump();
                self.guide_read_.Deliver(snapshot,[&] {
                    return self.service_->complete(self.service_->user,request,StringView(result)).code == 0;
                });
            } else if (binding.name == "catalog.search") self.ReplyData(request,self.Catalog(args));
            else if (binding.name == "scene.list") self.ReplyData(request,self.Scene(args));
            else if (binding.name == "native.list") self.ReplyData(request,self.NativeList(args));
            else if (!view->ready) {
                if (binding.name == "status") self.ReplyData(request,{{"ready",false},{"busy",false},{"world",view->world_path},{"count",view->items.size()},{"native_edit_count",view->native_edits ? view->native_edits->size() : 0},{"status",view->status},{"revision",view->edit_revision},{"selected_ids",*view->selected_ids_ptr},{"selected_native_ids",view->selected_native_ids},{"game_screenshot_available",false}});
                else self.ReplyData(request,{{"error",{{"code","world_not_ready"},{"message",view->status}}}},true);
            } else { std::scoped_lock lock(self.calls_mutex_); self.calls_.push_back({request,view->world,binding.name,std::move(args),binding.read_only}); }
        }
        catch (const std::exception& error) { try { self.ReplyData(request,{{"error",{{"code","operation_failed"},{"message",error.what()}}}},true); } catch (...) {} }
        catch (...) { try { self.ReplyData(request,{{"error",{{"code","operation_failed"},{"message",self.c_.localizer.Text("error.update","The editor operation failed")}}}},true); } catch (...) {} }
    }
    static void ANOMALY_CALL Flush(void* raw,Handle) noexcept {
        auto& self = *static_cast<CreativeMcp*>(raw);
        try {
            std::vector<Reply> replies;
            { std::scoped_lock lock(self.replies_mutex_); replies.swap(self.replies_); self.reply_scheduled_ = false; }
            for (const auto& reply : replies) {
                const auto text = reply.data.dump(); const auto result = Json{{"content",Json::array({{{"type","text"},{"text",text}}})},{"structuredContent",reply.data},{"isError",reply.error}}.dump();
                if (self.service_) static_cast<void>(self.service_->complete(self.service_->user,reply.request,StringView(result)));
            }
        } catch (...) {}
    }
    Context& c_;
    const AnomalyMcpServiceV1* service_{};
    const AnomalySchedulerServiceV1* scheduler_{};
    const AnomalyGpuTextureServiceV1* gpu_{};
    const AnomalyTextureServiceV1* texture_{};
    const AnomalyIpcServiceV1* render_ipc_{};
    Handle render_endpoint_{},render_subscription_{};
    std::shared_ptr<SceneImage> scene_image_;
    std::unique_ptr<CollisionReport> collision_report_;
    std::atomic<std::shared_ptr<SceneImage>> render_image_;
    std::atomic<std::shared_ptr<SceneImage>> encoding_image_;
    std::atomic<std::uint64_t> render_frame_{};
    LiveItem scene_camera_{};
    Handle image_component_{};
    unsigned image_phase_{};
    std::deque<Binding> bindings_;
    std::atomic_bool accepting_{};
    McpGuideGate guide_read_;
    std::mutex calls_mutex_;
    std::deque<CallRequest> calls_;
    std::mutex replies_mutex_;
    std::vector<Reply> replies_;
    bool reply_scheduled_{};
    std::uint64_t next_job_{};
};
