#pragma once
#include "model.hpp"
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/profile.hpp>
#include <map>
#include <cstring>
#include <span>
#include <type_traits>

namespace camera_director {
using Address = std::uintptr_t;
using Handle = AnomalyGenerationHandleV1;
inline bool Same(Handle a,Handle b) { return a.id==b.id && a.generation==b.generation; }
bool InvokeNative(Address,Address,Address,void*,std::uint32_t*) noexcept;
bool InvokeAccessor(Address,Address,Address*) noexcept;
bool ExportSharedNative(Address,Address*) noexcept;
void CloseSharedNative(Address) noexcept;
struct NativeArray { Address data{}; std::int32_t count{},capacity{}; };
struct ShowFlagSetting { NativeArray name; bool enabled{}; std::array<std::uint8_t,7> padding{}; };
static_assert(sizeof(ShowFlagSetting)==24 && offsetof(ShowFlagSetting,enabled)==16);
enum class CaptureSource : std::uint8_t { FinalColorLDR=2 };
struct FieldSpec { const char* name; const char* type; std::size_t size; const char* structure{}; };
struct Field {
    std::size_t offset{}, size{};
    std::array<std::uint32_t,2> name{};
    std::uint8_t bool_byte{},bool_mask{255};
    Address definition{};
};
struct Function { Handle handle; std::size_t size{}; std::map<std::string, Field, std::less<>> fields; };
struct Parameters {
    Parameters(const Function& f, const anomaly::sdk::Localizer& localizer) : function(f), localizer(localizer) {}
    template<class T> void Put(std::string_view name, const T& value) {
        const auto& f = function.fields.at(std::string(name));
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        std::memcpy(bytes.data() + f.offset, &value, sizeof(T));
    }
    template<class T> T Get(std::string_view name) const {
        const auto& f = function.fields.at(std::string(name));
        if (f.size != sizeof(T)) throw std::runtime_error(localizer.Text("error.parameter_size", "Engine argument size mismatch"));
        T value{}; std::memcpy(&value, bytes.data() + f.offset, sizeof(T)); return value;
    }
    alignas(16) std::array<std::uint8_t, 1024> bytes{};
    const Function& function;
    const anomaly::sdk::Localizer& localizer;
};
struct Item { std::string asset; Pose pose; bool collision{}; };
struct LiveItem { std::uint64_t id{}; Item item; Handle actor{}; };
class Engine {
public:
    Engine(const AnomalyCoreServiceV1& core,const AnomalyUe5ObjectsServiceV1& objects,
           const AnomalyUe5NamesServiceV1& names,const AnomalyUe5FrameworkServiceV1& framework,
           const anomaly::sdk::Localizer& localizer)
        : core_(core),objects_(objects),names_(names),framework_(framework),l10n_(localizer) {}
    void Initialize(const AnomalyHostApiV1* host) {
        if (!profile_.Load(host, "compatibility.profile.json", {"nte", "HTGame.exe", ".text", "camera-director-v1"},
                           {"ue5.ProcessEvent.prologue","ue5.RenderTarget.RhiRef.entry","ue5.RHITexture.NativeResource.entry"}))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        registry_ = Rip("ue5.GObjects");
        const auto* selected = profile_.Selected("ue5.ProcessEvent");
        if (!selected || !profile_.Address("ue5.ProcessEvent") || selected->values.at("entryOffset") != 5)
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        entry_ = profile_.Address("ue5.ProcessEvent") - selected->values.at("entryOffset");
        if (!profile_.MatchesEntry(&core_, "ue5.ProcessEvent.prologue", entry_, true))
            LocalizedStatus("error.entry", "The engine invocation entry did not validate");
        // All offsets come from the package Profile. Structural constraints are
        // implementation contracts; there is no numeric layout fallback.
        if (Offset("objects.itemStride") < sizeof(Address) || !Offset("objects.chunkSize") ||
            Offset("objects.objectOffset") + sizeof(Address) > Offset("objects.itemStride") ||
            Offset("objects.serialOffset") + sizeof(std::uint32_t) > Offset("objects.itemStride"))
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
    }
    template<class T> T Read(Address address) const {
        T value{};
        if (!address || core_.read_memory(core_.user, address,
                {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}).code != 0)
            LocalizedStatus("error.memory", "Engine object memory is unavailable");
        return value;
    }
    std::uint32_t Offset(std::string_view key) const { return profile_.Value(key, 1048576); }
    template<class T> T Member(Address object, std::string_view key) const { return Read<T>(object + Offset(key)); }
    Address ObjectAt(std::uint32_t index, std::uint32_t& serial) const {
        const auto count = Member<std::int32_t>(registry_, "objects.countOffset");
        const auto chunk_count = Member<std::int32_t>(registry_, "objects.numChunksOffset");
        const auto chunk_size = Offset("objects.chunkSize");
        if (count <= 0 || index >= static_cast<std::uint32_t>(count) || chunk_count <= 0 ||
            index / chunk_size >= static_cast<std::uint32_t>(chunk_count)) return 0;
        const auto chunks = Member<Address>(registry_, "objects.itemsOffset");
        const auto chunk = Read<Address>(chunks + (index / chunk_size) * sizeof(Address));
        if (!chunk) return 0;
        const auto item = chunk + (index % chunk_size) * Offset("objects.itemStride");
        serial = Member<std::uint32_t>(item, "objects.serialOffset");
        return Member<Address>(item, "objects.objectOffset");
    }
    Handle Pin(Address object) const {
        if (!object) return {};
        const auto index = Member<std::int32_t>(object, "object.internalIndex");
        if (index < 0) return {};
        std::uint32_t serial{};
        if (ObjectAt(static_cast<std::uint32_t>(index), serial) != object) return {};
        return {(std::uint64_t(serial) << 32) | (std::uint64_t(index) + 1), objects_.generation(objects_.user)};
    }
    Address Resolve(Handle handle) const {
        if (!handle.id || !static_cast<std::uint32_t>(handle.id) || !handle.generation ||
            handle.generation != objects_.generation(objects_.user)) return 0;
        std::uint32_t serial{};
        const auto object = ObjectAt(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle), serial);
        return object && serial == ANOMALY_UE5_OBJECT_HANDLE_SERIAL(handle) &&
            Member<std::int32_t>(object, "object.internalIndex") ==
                static_cast<std::int32_t>(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle)) ? object : 0;
    }
    Address Find(std::string_view path) const {
        Handle handle{};
        if (objects_.find_exact(objects_.user, anomaly::sdk::StringView(path), &handle).code != 0) return 0;
        return Resolve(handle);
    }
    Address Require(std::string_view path) const {
        const auto result = Find(path);
        if (!result) LocalizedStatus("error.missing", "Engine object not found: {0}", path);
        return result;
    }
    std::string Name(Address object) const { return NameValue(Member<std::array<std::uint32_t, 2>>(object, "object.name")); }
    std::string Path(Address object) const {
        std::string path = Name(object);
        auto outer = Member<Address>(object, "object.outer");
        for (unsigned depth = 0; outer && depth < 32; ++depth) {
            path = Name(outer) + "." + path; outer = Member<Address>(outer, "object.outer");
        }
        return outer ? std::string{} : path;
    }
    Address Class(Address object) const { return Member<Address>(object, "object.class"); }
    bool IsA(Address object, std::string_view wanted) const {
        if (!object) return false;
        auto type = Class(object);
        for (unsigned depth = 0; type && depth < 64; ++depth) {
            if (Name(type) == wanted) return true;
            type = Member<Address>(type, "struct.super");
        }
        return false;
    }
    Field Property(Address type, const FieldSpec& spec, bool native_bool = true) const {
        auto field = Member<Address>(type, "struct.propertyLink");
        for (unsigned count = 0; field && count < 4096; ++count) {
            const auto name = Member<std::array<std::uint32_t,2>>(field,"field.name");
            if (NameValue(name) == spec.name) {
                const auto field_class = Member<Address>(field, "field.class");
                const auto kind = NameValue(Member<std::array<std::uint32_t, 2>>(field_class, "fieldClass.name"));
                const auto offset = Member<std::int32_t>(field, "property.offset");
                const auto size = Member<std::int32_t>(field, "property.size");
                const auto kinds = "|" + std::string(spec.type) + "|";
                if (offset < 0 || offset > 1048576 || size != static_cast<std::int32_t>(spec.size) ||
                    Member<std::int32_t>(field, "property.arrayDim") != 1 ||
                    kinds.find("|" + kind + "|") == std::string::npos)
                    LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                if (spec.structure) {
                    const auto structure = Member<Address>(field, "property.struct");
                    if (!structure || Name(structure) != spec.structure ||
                        Member<std::int32_t>(structure, "struct.size") != size)
                        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                }
                Field result{static_cast<std::size_t>(offset),spec.size,name};
                result.definition = field;
                if (kind == "BoolProperty") {
                    result.bool_byte = Member<std::uint8_t>(field,"bool.byteOffset");
                    result.bool_mask = Member<std::uint8_t>(field,"bool.fieldMask");
                    if (result.bool_byte >= result.size || !result.bool_mask ||
                        (native_bool && (result.bool_byte != 0 || result.bool_mask != 255)))
                        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
                }
                return result;
            }
            field = Member<Address>(field, "property.next");
        }
        LocalizedStatus("error.property", "Engine field contract mismatch: {0}", spec.name);
    }
    Address ObjectField(Address object, const char* name) const {
        return Read<Address>(object + Property(Class(object), {name, "ObjectProperty", sizeof(Address)}).offset);
    }
    Function& Bind(const std::string& path, std::initializer_list<FieldSpec> specs) {
        auto found = functions_.find(path);
        if (found != functions_.end() && Resolve(found->second.handle)) return found->second;
        const auto function = Require(path);
        if (!IsA(function, "Function")) LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        Function bound{Pin(function), Member<std::uint16_t>(function, "function.size"), {}};
        if (!bound.handle.id || bound.size > 1024 ||
            Member<std::uint8_t>(function, "function.count") != specs.size() ||
            !(Member<std::uint32_t>(function, "function.flags") & Offset("function.nativeFlag")))
            LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        std::size_t end{};
        std::uint16_t returned = 0xffff;
        for (const auto& spec : specs) {
            const auto field = Property(function, spec);
            if (field.offset > bound.size || field.size > bound.size - field.offset)
                LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
            for (const auto& [unused, previous] : bound.fields) {
                static_cast<void>(unused);
                if (field.offset < previous.offset + previous.size && previous.offset < field.offset + field.size)
                    LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
            }
            bound.fields.emplace(spec.name, field);
            end = std::max(end, field.offset + field.size);
            if (std::string_view(spec.name) == "ReturnValue") returned = static_cast<std::uint16_t>(field.offset);
        }
        if (end != bound.size || returned != Member<std::uint16_t>(function, "function.return"))
            LocalizedStatus("error.function", "Engine function contract mismatch: {0}", path);
        return functions_.insert_or_assign(path, std::move(bound)).first->second;
    }
    template<class Fill> Parameters Call(const std::string& path, Address receiver, Fill fill) {
        auto& function = functions_.at(path);
        Parameters parameters(function, l10n_); fill(parameters);
        const auto target = Resolve(function.handle);
        std::string guard = faulted_ ? "previous-native-fault" : !framework_.is_game_thread(framework_.user) ? "game-thread" : "";
        if (guard.empty()) {
            const auto pinned = Pin(receiver);
            if (!pinned.id) guard = receiver ? "receiver-unregistered-"+std::to_string(Member<std::int32_t>(receiver,"object.internalIndex")) : "receiver-null";
            else if (!pinned.generation) guard = "receiver-generation";
            else if (!Resolve(pinned)) guard = "receiver-stale";
            else if (!target) guard = "function";
        }
        if (!guard.empty()) {
            const std::array<std::string_view,2> arguments{path,guard};
            throw std::runtime_error(l10n_.Format("error.call_guard","Engine call failed: {0}, stage {1}",arguments));
        }
        std::uint32_t exception{};
        if (!InvokeNative(entry_, receiver, target, function.size ? parameters.bytes.data() : nullptr,&exception)) {
            faulted_ = true;
            const auto stage = "native-exception-"+std::to_string(exception);
            const std::array<std::string_view,2> arguments{path,stage};
            throw std::runtime_error(l10n_.Format("error.call_guard","Engine call failed: {0}, stage {1}",arguments));
        }
        return parameters;
    }
    Parameters Call(const std::string& path, Address receiver) { return Call(path, receiver, [](Parameters&) {}); }
    template<class T> void Set(Address object, const char* method, const char* argument, T value) {
        Call(std::string("/Script/Engine.") + method, object, [&](Parameters& p) { p.Put(argument, value); });
    }
    void Preflight() {
        Bind("/Script/Engine.Actor:K2_DestroyActor", {});
        Bind("/Script/Engine.Actor:IsActorBeingDestroyed", {{"ReturnValue", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetLifeSpan", {{"InLifespan", "FloatProperty", 4}});
        Bind("/Script/Engine.Actor:SetReplicates", {{"bInReplicates", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetReplicateMovement", {{"bInReplicateMovement", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:SetActorEnableCollision", {{"bNewActorEnableCollision", "BoolProperty", 1}});
        Bind("/Script/Engine.Actor:GetTransform", {{"ReturnValue", "StructProperty", sizeof(Transform), "Transform"}});
        Bind("/Script/Engine.Actor:K2_SetActorTransform", {{"NewTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bSweep", "BoolProperty", 1}, {"SweepHitResult", "StructProperty", 264, "HitResult"},
            {"bTeleport", "BoolProperty", 1}, {"ReturnValue", "BoolProperty", 1}});
        Bind("/Script/Engine.SceneComponent:SetMobility", {{"NewMobility", "EnumProperty|ByteProperty", 1}});
        Bind("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", {{"WorldContextObject", "ObjectProperty", 8},
            {"ActorClass", "ClassProperty", 8}, {"SpawnTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"CollisionHandlingOverride", "EnumProperty|ByteProperty", 1}, {"Owner", "ObjectProperty", 8},
            {"TransformScaleMethod", "EnumProperty|ByteProperty", 1}, {"ReturnValue", "ObjectProperty", 8}});
        Bind("/Script/Engine.GameplayStatics:FinishSpawningActor", {{"Actor", "ObjectProperty", 8},
            {"SpawnTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"TransformScaleMethod", "EnumProperty|ByteProperty", 1}, {"ReturnValue", "ObjectProperty", 8}});
    }
    bool ReadPlayerView(Handle controller, Vector& position, Vector& rotation, float& fov) {
        // The controller's final view includes camera adjustments applied after
        // the manager populated the snapshot used by the player service.
        Address pc{};
        try {
            const char* view="/Script/Engine.Controller:GetPlayerViewPoint";
            pc=Resolve(controller);
            if (!IsA(pc,"PlayerController") || !TryBindOptional(player_view_state_,view,{
                {"Location","StructProperty",sizeof(Vector),"Vector"},
                {"Rotation","StructProperty",sizeof(Vector),"Rotator"}})) return false;
            const auto result=Call(view,pc);
            const auto location=result.Get<Vector>("Location"), angles=result.Get<Vector>("Rotation");
            if (!Finite(location) || !Finite(angles)) return false;
            position=location;
            rotation=angles;
        } catch (...) { return false; }

        // Keep the caller's snapshot lens if this controller has no usable getter.
        try {
            const char* lens="/Script/Engine.PlayerCameraManager:GetFOVAngle";
            if (!TryBindOptional(player_fov_state_,lens,{{"ReturnValue","FloatProperty",sizeof(float)}})) return true;
            if (!Same(controller,view_controller_)) {
                camera_manager_=Property(Class(pc),{"PlayerCameraManager","ObjectProperty",sizeof(Address)});
                view_controller_=controller;
            }
            const auto manager=Read<Address>(pc+camera_manager_.offset);
            if (IsA(manager,"PlayerCameraManager")) {
                const auto value=Call(lens,manager).Get<float>("ReturnValue");
                if (std::isfinite(value) && value>=5.0f && value<=170.0f) fov=value;
            }
        } catch (...) {}
        return true;
    }
    Pose DrivingVehiclePose(Handle controller) {
        const auto pc=Resolve(controller);
        if (!IsA(pc,"HTPlayerController"))
            LocalizedStatus("camera.vehicle_unavailable","The player is not driving a wheeled vehicle");
        const char* current="/Script/HTGame.HTPlayerController:BP_GetCurrentDriveVehicle";
        const char* location="/Script/Engine.Actor:K2_GetActorLocation";
        const char* rotation="/Script/Engine.Actor:K2_GetActorRotation";
        Bind(current,{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto actor=Call(current,pc).Get<Address>("ReturnValue");
        if (!IsA(actor,"HTWheeledVehicleBase") || Call("/Script/Engine.Actor:IsActorBeingDestroyed",actor).Get<bool>("ReturnValue"))
            LocalizedStatus("camera.vehicle_unavailable","The player is not driving a wheeled vehicle");
        Bind(location,{{"ReturnValue","StructProperty",sizeof(Vector),"Vector"}});
        Bind(rotation,{{"ReturnValue","StructProperty",sizeof(Vector),"Rotator"}});
        Pose pose{Call(location,actor).Get<Vector>("ReturnValue"),Call(rotation,actor).Get<Vector>("ReturnValue")};
        if (!pose.Valid()) LocalizedStatus("error.pose","Position and angles must be finite");
        return pose;
    }
    void TimePreflight() {
        Bind("/Script/Engine.World:K2_GetWorldSettings",{{"ReturnValue","ObjectProperty",8}});
        Bind("/Script/Engine.GameplayStatics:GetTimeSeconds",{{"WorldContextObject","ObjectProperty",8},{"ReturnValue","DoubleProperty",8}});
        Bind("/Script/Engine.GameplayStatics:IsGamePaused",{{"WorldContextObject","ObjectProperty",8},{"ReturnValue","BoolProperty",1}});
        Bind("/Script/HTGame.HTWorldSettings:SetWorldTimeDilation",{{"DilationTime","FloatProperty",4},{"bNextTick","BoolProperty",1}});
    }
    Address WorldSettings() { return Call("/Script/Engine.World:K2_GetWorldSettings",World()).Get<Address>("ReturnValue"); }
    double GameSeconds() {
        return Call("/Script/Engine.GameplayStatics:GetTimeSeconds",Require("/Script/Engine.Default__GameplayStatics"),[&](Parameters& p){p.Put("WorldContextObject",World());}).Get<double>("ReturnValue");
    }
    bool GamePaused() {
        return Call("/Script/Engine.GameplayStatics:IsGamePaused",Require("/Script/Engine.Default__GameplayStatics"),[&](Parameters& p){p.Put("WorldContextObject",World());}).Get<bool>("ReturnValue");
    }
    void WorldDilation(Address settings,float value) {
        Call("/Script/HTGame.HTWorldSettings:SetWorldTimeDilation",settings,[&](Parameters& p){p.Put("DilationTime",value);p.Put("bNextTick",false);});
    }
    float FloatProperty(Address object,const char* name) const {
        return Read<float>(object+Property(Class(object),{name,"FloatProperty",4}).offset);
    }
    void PreviewPreflight() {
        if (!core_.write_memory || !profile_.Address("ue5.Texture.GetResource"))
            LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
        Bind("/Script/Engine.GameplayStatics:SpawnObject",{{"ObjectClass","ClassProperty",8},{"Outer","ObjectProperty",8},{"ReturnValue","ObjectProperty",8}});
        Bind("/Script/Engine.KismetRenderingLibrary:ResizeRenderTarget2D",{{"TextureRenderTarget","ObjectProperty",8},{"Width","IntProperty",4},{"Height","IntProperty",4}});
        Bind("/Script/Engine.KismetRenderingLibrary:ReleaseRenderTarget2D",{{"TextureRenderTarget","ObjectProperty",8}});
        Bind("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",{{"InShowFlagSettings","ArrayProperty",16}});
        Bind("/Script/Engine.KismetSystemLibrary:SetObjectPropertyByName",{{"Object","ObjectProperty",8},{"PropertyName","NameProperty",8},{"Value","ObjectProperty",8}});
        Bind("/Script/Engine.KismetSystemLibrary:SetBoolPropertyByName",{{"Object","ObjectProperty",8},{"PropertyName","NameProperty",8},{"Value","BoolProperty",1}});
        const auto flags = Require("/Script/Engine.EngineShowFlagsSetting");
        if (Member<std::int32_t>(flags,"struct.size") != sizeof(ShowFlagSetting) ||
            Property(flags,{"ShowFlagName","StrProperty",sizeof(NativeArray)}).offset != offsetof(ShowFlagSetting,name) ||
            Property(flags,{"Enabled","BoolProperty",sizeof(bool)}).offset != offsetof(ShowFlagSetting,enabled))
            LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
    }
    void CaptureScene(Handle component) {
        // Video samples must enqueue their own view immediately. The deferred
        // capture list can be consumed before this Game callback, leaving the
        // previous camera image in the shared target for another frame.
        Bind("/Script/Engine.SceneCaptureComponent2D:CaptureScene",{});
        Call("/Script/Engine.SceneCaptureComponent2D:CaptureScene",Resolve(component));
    }
    LiveItem SpawnAuxiliary(const char* class_path,const Pose& pose) {
        const auto statics = Require("/Script/Engine.Default__GameplayStatics");
        const auto transform = NativeTransform(pose);
        const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass",statics,[&](Parameters& p) {
            p.Put("WorldContextObject",World()); p.Put("ActorClass",Require(class_path)); p.Put("SpawnTransform",transform);
            p.Put("CollisionHandlingOverride",std::uint8_t{1}); p.Put("Owner",Address{}); p.Put("TransformScaleMethod",std::uint8_t{0});
        }).Get<Address>("ReturnValue");
        if (!actor) LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
        try {
            // Complete deferred construction before invoking actor/component
            // instance methods: capture actors are not usable before this step.
            if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor",statics,[&](Parameters& p) {
                p.Put("Actor",actor); p.Put("SpawnTransform",transform); p.Put("TransformScaleMethod",std::uint8_t{0});
            }).Get<Address>("ReturnValue") != actor) LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
            Set(actor,"Actor:SetReplicates","bInReplicates",false);
            Set(actor,"Actor:SetReplicateMovement","bInReplicateMovement",false);
            Set(actor,"Actor:SetActorEnableCollision","bNewActorEnableCollision",false);
            Set(ObjectField(actor,"RootComponent"),"SceneComponent:SetMobility","NewMobility",std::uint8_t{2});
            Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
            const auto handle = Pin(actor);
            if (!handle.id) LocalizedStatus("error.spawn", "The engine could not create this object");
            return {0,Item{{},pose,false},handle};
        } catch (...) { try { Call("/Script/Engine.Actor:K2_DestroyActor",actor); } catch (...) {} throw; }
    }
    template<class T> void SetNamed(Address object,const char* property,const char* method,const T& value) {
        const auto field = Property(Class(object),{property,std::is_same_v<T,bool> ? "BoolProperty" : "ObjectProperty",sizeof(T)},false);
        Call(std::string("/Script/Engine.KismetSystemLibrary:")+method,Require("/Script/Engine.Default__KismetSystemLibrary"),[&](Parameters& p) {
            p.Put("Object",object); p.Put("PropertyName",field.name); p.Put("Value",value);
        });
    }
    template<class T> void WriteProperty(Address object,const FieldSpec& spec,const T& value) {
        const auto type = Class(object); const auto field = Property(type,spec);
        const auto size = Member<std::int32_t>(type,"struct.size");
        if (field.size != sizeof(value) || size <= 0 || field.offset+sizeof(value) > static_cast<std::size_t>(size) ||
            core_.write_memory(core_.user,object+field.offset,{reinterpret_cast<const std::uint8_t*>(&value),sizeof(value)}).code != 0)
            LocalizedStatus("error.property","Engine field contract mismatch: {0}",spec.name);
    }
    void ConfigureSceneCapture(Address component,float fov) {
        SetNamed(component,"bCaptureEveryFrame","SetBoolPropertyByName",false);
        SetNamed(component,"bCaptureOnMovement","SetBoolPropertyByName",false);
        SetNamed(component,"bAlwaysPersistRenderingState","SetBoolPropertyByName",true);
        SetNamed(component,"bUseRayTracingIfEnabled","SetBoolPropertyByName",false);
        WriteProperty(component,{"PrimitiveRenderMode","EnumProperty|ByteProperty",1},std::uint8_t{1});
        WriteProperty(component,{"CaptureSource","EnumProperty|ByteProperty",1},CaptureSource::FinalColorLDR);
        WriteProperty(component,{"FOVAngle","FloatProperty",4},fov);
        WriteProperty(component,{"LODDistanceFactor","FloatProperty",4},1.0f);
        WriteProperty(component,{"PostProcessBlendWeight","FloatProperty",4},0.0f);
        // Engine show-flag names are runtime data. Screen HUDs and host ImGui
        // are never part of this scene view; in-world widgets are disabled too.
        const std::wstring_view hidden[]{L"WidgetComponents",L"MotionBlur",L"DepthOfField",L"TemporalAA"};
        std::array<ShowFlagSetting,std::size(hidden)> flags{};
        for (std::size_t i = 0; i < flags.size(); ++i) {
            const auto count = static_cast<std::int32_t>(hidden[i].size()+1);
            flags[i].name = {reinterpret_cast<Address>(hidden[i].data()),count,count};
        }
        Call("/Script/Engine.SceneCaptureComponent:SetShowFlagSettings",component,[&](Parameters& p) {
            p.Put("InShowFlagSettings",NativeArray{reinterpret_cast<Address>(flags.data()),
                static_cast<std::int32_t>(flags.size()),static_cast<std::int32_t>(flags.size())});
        });
    }
    Handle CreateSharedTarget(Address capture_component,std::uint32_t size,std::uint32_t height = 0) {
        const auto target = Call("/Script/Engine.GameplayStatics:SpawnObject",Require("/Script/Engine.Default__GameplayStatics"),[&](Parameters& p) {
            p.Put("ObjectClass",Require("/Script/Engine.TextureRenderTarget2D")); p.Put("Outer",World());
        }).Get<Address>("ReturnValue");
        if (!IsA(target,"TextureRenderTarget2D")) LocalizedStatus("error.preview_api","Camera capture interfaces are unavailable");
        // Set sharing before the first RHI allocation. Resize enqueues creation;
        // there is no ReadPixels, FlushRenderingCommands or CPU readback here.
        SetNamed(target,"bGPUSharedFlag","SetBoolPropertyByName",true);
        SetNamed(target,"bAutoGenerateMips","SetBoolPropertyByName",false);
        WriteProperty(target,{"RenderTargetFormat","EnumProperty|ByteProperty",1},std::uint8_t{2});
        WriteProperty(target,{"TargetGamma","FloatProperty",4},2.2f);
        WriteProperty(target,{"ClearColor","StructProperty",16,"LinearColor"},std::array<float,4>{0.04f,0.045f,0.055f,1});
        SetNamed(capture_component,"TextureTarget","SetObjectPropertyByName",target);
        Call("/Script/Engine.KismetRenderingLibrary:ResizeRenderTarget2D",Require("/Script/Engine.Default__KismetRenderingLibrary"),[&](Parameters& p) {
            p.Put("TextureRenderTarget",target); p.Put("Width",static_cast<std::int32_t>(size)); p.Put("Height",static_cast<std::int32_t>(height ? height : size));
        });
        return Pin(target);
    }
    void ReleaseSharedTarget(Handle component,Handle target) {
        const auto texture = Resolve(target);
        if (!texture) return;
        if (const auto receiver = Resolve(component)) SetNamed(receiver,"TextureTarget","SetObjectPropertyByName",Address{});
        Call("/Script/Engine.KismetRenderingLibrary:ReleaseRenderTarget2D",Require("/Script/Engine.Default__KismetRenderingLibrary"),[&](Parameters& p) {
            p.Put("TextureRenderTarget",texture);
        });
    }
    // Render-domain access to this plugin's pinned capture target. Both virtual
    // getters are validated at their controlled entries; only the native D3D12
    // resource is exported to a temporary shared NT handle, never to the SDK.
    Address ShareTarget(Handle target,std::uint32_t& pending_stage) const {
        pending_stage = 0;
        const auto texture = Resolve(target);
        if (!texture || !IsA(texture,"TextureRenderTarget2D")) return 0;
        pending_stage = 1; Address resource{};
        if (!InvokeAccessor(profile_.Address("ue5.Texture.GetResource"),texture,&resource))
            LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        if (!resource) return 0;
        const auto base = resource+Offset("renderTarget.baseOffset");
        const auto getter = Read<Address>(Read<Address>(base)+Offset("renderTarget.rhiRefVtableOffset"));
        if (!profile_.MatchesEntry(&core_,"ue5.RenderTarget.RhiRef.entry",getter,true))
            LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        Address reference{};
        if (!InvokeAccessor(getter,base,&reference) || !reference)
            LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        pending_stage = 2; const auto rhi = Read<Address>(reference);
        if (!rhi) return 0;
        const auto native_getter = Read<Address>(Read<Address>(rhi)+Offset("rhiTexture.nativeResourceVtableOffset"));
        if (!profile_.MatchesEntry(&core_,"ue5.RHITexture.NativeResource.entry",native_getter,true))
            LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        pending_stage = 3; Address native{},shared{};
        if (!InvokeAccessor(native_getter,rhi,&native)) LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        if (!native) return 0;
        if (!ExportSharedNative(native,&shared)) LocalizedStatus("error.preview_gpu","The camera GPU resource is unavailable");
        return shared;
    }
    Handle WorldForActor(Handle actor) {
        const auto object = Resolve(actor); if (!object) return {};
        const auto level = Member<Address>(object,"object.outer"); if (!level) return {};
        if (level != level_) {
            if (!IsA(level,"Level")) return {};
            level_world_ = Property(Class(level),{"OwningWorld","ObjectProperty",sizeof(Address)});
            level_ = level;
        }
        const auto world = Read<Address>(level+level_world_.offset);
        if (!world || !IsA(world,"World")) return {};
        return Pin(world);
    }
    void SetWorld(Handle world,Handle) { active_world_=world; }
    Address World() const {
        const auto world = Resolve(active_world_);
        if (!world) LocalizedStatus("error.changed","The world changed; submit the action again");
        return world;
    }
    bool Alive(const LiveItem& item) {
        const auto actor=Resolve(item.actor);
        return actor && !Call("/Script/Engine.Actor:IsActorBeingDestroyed",actor).Get<bool>("ReturnValue");
    }
    void Destroy(const LiveItem& item) {
        if (Alive(item)) Call("/Script/Engine.Actor:K2_DestroyActor",Resolve(item.actor));
    }
    void Renew(const LiveItem& item) {
        if (const auto actor=Resolve(item.actor)) Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
    }
    void Move(LiveItem& item,const Pose& pose,bool=false) {
        if (!pose.Valid()) LocalizedStatus("error.pose","Position and angles must be finite");
        const auto actor=Resolve(item.actor);
        if (!actor) LocalizedStatus("error.stale","The camera no longer exists");
        const auto requested=NativeTransform(pose);
        if (!Call("/Script/Engine.Actor:K2_SetActorTransform",actor,[&](Parameters& p) {
            p.Put("NewTransform",requested); p.Put("bSweep",false); p.Put("bTeleport",true);
        }).Get<bool>("ReturnValue")) LocalizedStatus("error.move","The engine rejected the camera transform");
        item.item.pose=pose;
    }
    bool EnsureFreeCamera() {
        if (!Find("/Script/Engine.CameraActor")) return false;
        const bool ok_set = TryBindOptional(view_target_set_state_, "/Script/Engine.PlayerController:SetViewTargetWithBlend", {
            {"NewViewTarget", "ObjectProperty", 8},
            {"BlendTime", "FloatProperty", 4},
            {"BlendFunc", "EnumProperty|ByteProperty", 1},
            {"BlendExp", "FloatProperty", 4},
            {"bLockOutgoing", "BoolProperty", 1}
        });
        if (!ok_set) return false;
        if (!TryBindOptional(view_target_get_state_, "/Script/Engine.Controller:GetViewTarget", {
            {"ReturnValue", "ObjectProperty", 8}
        })) {
            TryBindOptional(view_target_get_pc_state_, "/Script/Engine.PlayerController:GetViewTarget", {
                {"ReturnValue", "ObjectProperty", 8}
            });
        }
        return true;
    }
    LiveItem SpawnFreeCamera(const Pose& pose, float fov) {
        auto camera = SpawnAuxiliary("/Script/Engine.CameraActor", pose);
        try {
            const auto actor = Resolve(camera.actor);
            if (actor) {
                const auto component = ObjectField(actor, "CameraComponent");
                if (component) {
                    if (fov >= 20.0f && fov <= 150.0f) {
                        try { WriteProperty(component, {"FieldOfView", "FloatProperty", 4}, fov); } catch (...) {}
                    }
                    try {
                        if (TryBindOptional(set_bool_prop_state_, "/Script/Engine.KismetSystemLibrary:SetBoolPropertyByName", {
                            {"Object", "ObjectProperty", 8}, {"PropertyName", "NameProperty", 8}, {"Value", "BoolProperty", 1}
                        })) SetNamed(component, "bConstrainAspectRatio", "SetBoolPropertyByName", false);
                    } catch (...) {}
                }
            }
        } catch (...) { try { Destroy(camera); } catch (...) {} throw; }
        return camera;
    }
    void SetFreeCameraFov(const LiveItem& camera, float fov) {
        const auto actor = Resolve(camera.actor);
        const auto component = actor ? ObjectField(actor,"CameraComponent") : 0;
        if (!component || !IsA(component,"CameraComponent"))
            LocalizedStatus("error.free_cam", "Free camera could not be initialized in the current world");
        WriteProperty(component,{"FieldOfView","FloatProperty",4},fov);
    }
    Handle GetViewTarget(Handle controller) {
        if (!EnsureFreeCamera()) return {};
        const auto pc = Resolve(controller);
        if (!pc) return {};
        const char* fn = view_target_get_state_ > 0 ? "/Script/Engine.Controller:GetViewTarget"
            : (view_target_get_pc_state_ > 0 ? "/Script/Engine.PlayerController:GetViewTarget" : nullptr);
        if (!fn) return {};
        const auto target = Call(fn, pc).Get<Address>("ReturnValue");
        return target ? Pin(target) : Handle{};
    }
    bool SetViewTarget(Handle controller, Handle target) {
        if (!EnsureFreeCamera()) return false;
        const auto pc = Resolve(controller);
        const auto actor = Resolve(target);
        if (!pc || !actor) return false;
        Call("/Script/Engine.PlayerController:SetViewTargetWithBlend", pc, [&](Parameters& p) {
            p.Put("NewViewTarget", actor);
            p.Put("BlendTime", 0.0f);
            p.Put("BlendFunc", std::uint8_t{0});
            p.Put("BlendExp", 0.0f);
            p.Put("bLockOutgoing", false);
        });
        return true;
    }
    bool Faulted() const { return faulted_; }
private:
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback) const { throw std::runtime_error(l10n_.Text(key, fallback)); }
    [[noreturn]] void LocalizedStatus(const char* key, const char* fallback, std::string_view detail) const {
        const std::array args{detail}; throw std::runtime_error(l10n_.Format(key, fallback, args));
    }
    std::string NameValue(std::array<std::uint32_t, 2> value) const {
        std::array<char, 1024> bytes{}; std::size_t size = bytes.size();
        if (names_.resolve_utf8(names_.user, value[0], bytes.data(), &size).code != 0 || !size || size > bytes.size())
            LocalizedStatus("error.name", "An engine object name could not be resolved");
        std::string name(bytes.data(), size - 1);
        if (value[1]) name += "_" + std::to_string(value[1] - 1);
        return name;
    }
    Address Rip(std::string_view name) const {
        const auto address = profile_.Address(name); const auto* selected = profile_.Selected(name);
        if (!address || !selected) LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        const auto& values = selected->values;
        const auto displacement = values.at("displacementOffset"), length = values.at("instructionSize");
        if (displacement > length || length - displacement < 4 || length > 16 || values.at("subtract") > 256)
            LocalizedStatus("error.profile", "The compatibility profile could not be loaded");
        return address + length + Read<std::int32_t>(address + displacement) - values.at("subtract");
    }
    bool TryBindOptional(std::int8_t& state, const std::string& path, std::initializer_list<FieldSpec> specs) {
        if (state < 0) return false;
        try { Bind(path, specs); state = 1; return true; }
        catch (...) { state = -1; return false; }
    }
    const AnomalyCoreServiceV1& core_;
    const AnomalyUe5ObjectsServiceV1& objects_;
    const AnomalyUe5NamesServiceV1& names_;
    const AnomalyUe5FrameworkServiceV1& framework_;
    const anomaly::sdk::Localizer& l10n_;
    anomaly::sdk::ProfileSnapshot profile_;
    float lease_seconds_{5.0f};
    Address registry_{},entry_{},level_{};
    Field level_world_{};
    Handle active_world_{};
    Handle view_controller_{};
    Field camera_manager_{};
    std::int8_t player_view_state_{},player_fov_state_{};
    bool faulted_{};
    std::int8_t view_target_set_state_{},view_target_get_state_{},view_target_get_pc_state_{},set_bool_prop_state_{};
    std::map<std::string,Function,std::less<>> functions_;
};
}
