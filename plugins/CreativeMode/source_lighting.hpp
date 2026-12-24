#pragma once
// Included inside Engine. Source rigs retain physical light settings from the
// engine-loaded component; only their placement and user visibility are edited.
    enum class SourceLightingKind { point,spot,rect };
    struct SourceLightingProperty {
        FieldSpec spec{};
        std::array<std::uint8_t,sizeof(Vector)> bytes{};
        bool boolean{};
        Handle reference{};
    };
    struct SourceLightingSnapshot {
        std::uint64_t generation{};
        SourceLightingKind kind{};
        bool visible{},hidden{};
        std::array<bool,3> channels{};
        std::vector<SourceLightingProperty> properties;
    };
    [[noreturn]] void SourceLightingUnavailable() const {
        LocalizedStatus("error.source_lights","Original lighting is unavailable or incompatible");
    }
    Field SourceLightingField(Address object,const FieldSpec& spec) const {
        try {
            const auto type = Class(object);
            const auto size = Member<std::int32_t>(type,"struct.size");
            const auto field = Property(type,spec,false);
            if (size <= 0 || field.offset > static_cast<std::size_t>(size) ||
                field.size > static_cast<std::size_t>(size)-field.offset) SourceLightingUnavailable();
            return field;
        } catch (...) { LocalizedStatus("error.source_light_field","Original lighting field is unavailable or incompatible: {0}",spec.name); }
    }
    bool SourceLightingFlag(Address object,const char* name) const {
        const auto field = SourceLightingField(object,{name,"BoolProperty",1});
        return (Read<std::uint8_t>(object+field.offset+field.bool_byte)&field.bool_mask) != 0;
    }
    std::optional<bool> FurnitureLightOn(const LiveItem& item) const {
        try {
            if (!item.primary_component.id) return {};
            const auto actor = Resolve(item.actor);
            if (!actor) return {};
            const auto lamp_class = Find("/Game/Blueprints/Level/World/Common/Room/BP_FurnitureActorBase_deng.BP_FurnitureActorBase_deng_C");
            if (!lamp_class) return {};
            auto type = Class(actor);
            for (unsigned depth = 0; type && depth < 64; ++depth,type = Member<Address>(type,"struct.super"))
                if (type == lamp_class) return SourceLightingFlag(actor,"IsOpen");
            return {};
        } catch (const std::exception&) { if (Faulted()) throw; return {}; }
    }
    SourceLightingProperty CaptureSourceLightingField(Address source,const FieldSpec& spec) const {
        SourceLightingProperty value; value.spec = spec;
        const auto field = SourceLightingField(source,spec);
        if (std::string_view(spec.type) == "BoolProperty") {
            value.boolean = (Read<std::uint8_t>(source+field.offset+field.bool_byte)&field.bool_mask) != 0;
        } else if (std::string_view(spec.type) == "ObjectProperty") {
            const auto object = Read<Address>(source+field.offset);
            value.reference = Pin(object);
            if (object && !value.reference.id) SourceLightingUnavailable();
        } else {
            // The whitelist's largest value is FVector; no arbitrary property
            // sizes or addresses are accepted by this copying path.
            if (spec.size > value.bytes.size() || core_.read_memory(core_.user,source+field.offset,{value.bytes.data(),spec.size}).code != 0)
                SourceLightingUnavailable();
        }
        return value;
    }
    void ApplySourceLightingField(const SourceLightingProperty& value,Address target) const {
        const auto& spec = value.spec;
        const auto field = SourceLightingField(target,spec);
        if (std::string_view(spec.type) == "BoolProperty") {
            const auto address = target+field.offset+field.bool_byte;
            const auto true_value = field.bool_mask == 255 ? std::uint8_t{1} : field.bool_mask;
            const auto byte = static_cast<std::uint8_t>((Read<std::uint8_t>(address)&~field.bool_mask)|(value.boolean ? true_value : 0));
            if (!WriteNativeBytes(address,&byte,sizeof(byte))) SourceLightingUnavailable();
        } else if (std::string_view(spec.type) == "ObjectProperty") {
            const auto object = Resolve(value.reference);
            if (value.reference.id && !object) SourceLightingUnavailable();
            if (!WriteNativeBytes(target+field.offset,&object,sizeof(object))) SourceLightingUnavailable();
        } else if (!WriteNativeBytes(target+field.offset,value.bytes.data(),spec.size)) SourceLightingUnavailable();
    }
    std::array<bool,3> CaptureSourceLightingChannels(Address source) const {
        const auto container = SourceLightingField(source,{"LightingChannels","StructProperty",1,"LightingChannels"});
        const auto type = Require("/Script/Engine.LightingChannels");
        std::array<bool,3> channels{}; std::size_t index{};
        for (const char* name : {"bChannel0","bChannel1","bChannel2"}) {
            const auto field = Property(type,{name,"BoolProperty",1},false);
            if (field.offset >= container.size || field.size > container.size-field.offset) SourceLightingUnavailable();
            channels[index++] = (Read<std::uint8_t>(source+container.offset+field.offset+field.bool_byte)&field.bool_mask) != 0;
        }
        return channels;
    }
    void ApplySourceLightingChannels(const std::array<bool,3>& channels,Address target) const {
        const auto container = SourceLightingField(target,{"LightingChannels","StructProperty",1,"LightingChannels"});
        const auto type = Require("/Script/Engine.LightingChannels"); std::size_t index{};
        for (const char* name : {"bChannel0","bChannel1","bChannel2"}) {
            const auto field = Property(type,{name,"BoolProperty",1},false);
            if (field.offset >= container.size || field.size > container.size-field.offset) SourceLightingUnavailable();
            const auto address = target+container.offset+field.offset+field.bool_byte;
            const auto value = static_cast<std::uint8_t>((Read<std::uint8_t>(address)&~field.bool_mask)|(channels[index++] ? field.bool_mask : 0));
            if (!WriteNativeBytes(address,&value,sizeof(value))) SourceLightingUnavailable();
        }
    }
    void BindSourceLightingVisibility() {
        Bind("/Script/Engine.SceneComponent:SetVisibility",{{"bNewVisibility","BoolProperty",1},{"bPropagateToChildren","BoolProperty",1}});
        Bind("/Script/Engine.SceneComponent:SetHiddenInGame",{{"NewHidden","BoolProperty",1},{"bPropagateToChildren","BoolProperty",1}});
    }
    void ApplyOneSourceLightVisibility(const SourceLightActor& light,bool enabled,bool hidden) {
        const auto actor = Resolve(light.actor);
        if (!actor) return;
        const auto component = ObjectField(actor,"RootComponent");
        if (!component) return;
        const bool masked = hidden || !enabled;
        Call("/Script/Engine.SceneComponent:SetVisibility",component,[&](Parameters& p) {
            p.Put("bNewVisibility",light.source_visible && !masked); p.Put("bPropagateToChildren",false);
        });
        Call("/Script/Engine.SceneComponent:SetHiddenInGame",component,[&](Parameters& p) {
            p.Put("NewHidden",light.source_hidden || masked); p.Put("bPropagateToChildren",false);
        });
    }
    void AttachLightToMesh(Handle light_actor,const LiveItem& owner,const Vector& offset,const Vector& rotation) {
        Bind("/Script/Engine.Actor:K2_AttachToComponent",{{"Parent","ObjectProperty",8},{"SocketName","NameProperty",sizeof(NativeName)},
            {"LocationRule","EnumProperty|ByteProperty",1},{"RotationRule","EnumProperty|ByteProperty",1},{"ScaleRule","EnumProperty|ByteProperty",1},
            {"bWeldSimulatedBodies","BoolProperty",1},{"ReturnValue","BoolProperty",1}});
        Bind("/Script/Engine.SceneComponent:SetAbsolute",{{"bNewAbsoluteLocation","BoolProperty",1},{"bNewAbsoluteRotation","BoolProperty",1},{"bNewAbsoluteScale","BoolProperty",1}});
        Bind("/Script/Engine.SceneComponent:K2_SetRelativeTransform",{{"NewTransform","StructProperty",sizeof(Transform),"Transform"},
            {"bSweep","BoolProperty",1},{"SweepHitResult","StructProperty",264,"HitResult"},{"bTeleport","BoolProperty",1}});
        const auto actor = Resolve(light_actor),parent = PrimaryComponent(owner);
        if (!actor || !parent) SourceLightingUnavailable();
        const auto component = ObjectField(actor,"RootComponent");
        Call("/Script/Engine.SceneComponent:SetAbsolute",component,[](Parameters& p) {
            p.Put("bNewAbsoluteLocation",false); p.Put("bNewAbsoluteRotation",false); p.Put("bNewAbsoluteScale",true);
        });
        if (!Call("/Script/Engine.Actor:K2_AttachToComponent",actor,[&](Parameters& p) {
            p.Put("Parent",parent); p.Put("SocketName",NativeName{}); p.Put("LocationRule",std::uint8_t{1});
            p.Put("RotationRule",std::uint8_t{1}); p.Put("ScaleRule",std::uint8_t{1}); p.Put("bWeldSimulatedBodies",false);
        }).Get<bool>("ReturnValue")) SourceLightingUnavailable();
        Pose local; local.position = offset; local.rotation = rotation;
        Call("/Script/Engine.SceneComponent:K2_SetRelativeTransform",component,[&](Parameters& p) {
            p.Put("NewTransform",NativeTransform(local)); p.Put("bSweep",false); p.Put("bTeleport",true);
        });
    }
    std::vector<SourceLightingProperty> CaptureSourceLightingProperties(Address source,bool point,bool spot,bool rect) const {
        std::vector<SourceLightingProperty> values;
        const auto capture = [&](const FieldSpec& spec) { values.push_back(CaptureSourceLightingField(source,spec)); };
        for (const char* name : {"Intensity","AttenuationRadius","InverseExposureBlend","Temperature","IndirectLightingIntensity","VolumetricScatteringIntensity",
                                "SpecularScale","DiffuseScale","MaxDrawDistance","MaxDistanceFadeRange","ShadowResolutionScale",
                                "ShadowBias","ShadowSlopeBias","ShadowSharpen","ContactShadowLength","ContactShadowCastingIntensity",
                                "ContactShadowNonCastingIntensity","IESBrightnessScale","LightFunctionFadeDistance","DisabledBrightness",
                                "PriorLightGatheringDistanceScale","RimLightAttenuationFixDistance","RimLightIntensityScale","DownwardClipDistance"})
            capture({name,"FloatProperty",4});
        capture({"IntensityUnits","EnumProperty|ByteProperty",1});
        capture({"CastRaytracedShadow","EnumProperty|ByteProperty",1});
        capture({"LightColor","StructProperty",4,"Color"});
        capture({"LightFunctionScale","StructProperty",sizeof(Vector),"Vector"});
        for (const char* name : {"IESTexture","LightFunctionMaterial"}) capture({name,"ObjectProperty",8});
        for (const char* name : {"bAffectsWorld","CastShadows","CastStaticShadows","CastDynamicShadows","bAffectTranslucentLighting",
                                "bTransmission","bCastVolumetricShadow","bCastDeepShadow","bCastRaytracedShadow","bAffectReflection","bAffectGlobalIllumination",
                                "bSupportSampledLighting","bLowImpactShadow","bAllowMegaLights","bUseTemperature","ContactShadowLengthInWS","CastTranslucentShadows",
                                "bCastShadowsFromCinematicObjectsOnly","bForceCachedShadowsForMovablePrimitives","bCastSkeletalMeshShadowOnly",
                                "bCastShadowsInLevelInstanceOnly","bUseIESBrightness","bAffectToonDistanceLightingOnly","bPriorLight",
                                "bRimLightAttenuationUseFixDis","bUseRimLight","bOnlyCastRimLight"})
            capture({name,"BoolProperty",1});
        if (point) {
            capture({"bUseInverseSquaredFalloff","BoolProperty",1});
            for (const char* name : {"LightFalloffExponent","SourceRadius","SoftSourceRadius","SourceLength"})
                capture({name,"FloatProperty",4});
        }
        if (spot) for (const char* name : {"InnerConeAngle","OuterConeAngle"}) capture({name,"FloatProperty",4});
        if (rect) {
            for (const char* name : {"SourceWidth","SourceHeight","BarnDoorAngle","BarnDoorLength","LightFunctionConeAngle"})
                capture({name,"FloatProperty",4});
            capture({"SourceTexture","ObjectProperty",8});
            for (const char* name : {"SourceTextureScale","SourceTextureOffset"})
                capture({name,"StructProperty",sizeof(std::array<float,2>),"Vector2f"});
        }
        return values;
    }
    SourceLightingSnapshot SourceLightingSettings(const std::string& path) {
        const auto generation = objects_.generation(objects_.user);
        auto source = Find(path);
        if (!source) {
            const auto found = source_lighting_cache_.find(path);
            if (found == source_lighting_cache_.end() || found->second.generation != generation) SourceLightingUnavailable();
            return found->second;
        }
        if (IsA(source,"SpotLight")) source = ObjectField(source,"SpotLightComponent");
        else if (IsA(source,"PointLight")) source = ObjectField(source,"PointLightComponent");
        else if (IsA(source,"RectLight")) source = ObjectField(source,"RectLightComponent");
        const bool spot = IsA(source,"SpotLightComponent"),point = IsA(source,"PointLightComponent"),rect = IsA(source,"RectLightComponent");
        if (!point && !rect) SourceLightingUnavailable();
        SourceLightingSnapshot snapshot;
        snapshot.generation = generation;
        snapshot.kind = spot ? SourceLightingKind::spot : rect ? SourceLightingKind::rect : SourceLightingKind::point;
        snapshot.visible = SourceLightingFlag(source,"bVisible");
        snapshot.hidden = SourceLightingFlag(source,"bHiddenInGame");
        auto outer = Member<Address>(source,"object.outer");
        for (unsigned depth = 0; outer && depth < 32; ++depth) {
            if (IsA(outer,"Actor")) { snapshot.hidden |= SourceLightingFlag(outer,"bHidden"); break; }
            outer = Member<Address>(outer,"object.outer");
        }
        snapshot.properties = CaptureSourceLightingProperties(source,point,spot,rect);
        snapshot.channels = CaptureSourceLightingChannels(source);
        if (source_lighting_cache_.size() >= Limits::SourceLightingCacheEntries && !source_lighting_cache_.contains(path))
            source_lighting_cache_.erase(source_lighting_cache_.begin());
        source_lighting_cache_.insert_or_assign(path,snapshot);
        return snapshot;
    }
    void DestroySourceLights(std::vector<SourceLightActor>& lights) {
        std::exception_ptr failure;
        for (const auto& light : lights) {
            try {
                if (const auto actor = Resolve(light.actor); actor && ActorAlive(light.actor))
                    Call("/Script/Engine.Actor:K2_DestroyActor",actor);
            } catch (...) { if (!failure) failure = std::current_exception(); }
        }
        lights.clear();
        if (failure) std::rethrow_exception(failure);
    }
    void RenewSourceLights(const LiveItem& item) {
        for (const auto& light : item.source_light_actors) {
            try { if (const auto actor = Resolve(light.actor)) Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_); }
            catch (const std::exception&) { if (Faulted()) throw; }
        }
        // The original lamp BP changes IsOpen during its normal interaction.
        // Renewal follows that state without changing the user's source mask.
        if (item.primary_component.id) ApplySourceVisibility(item,item.item.hidden);
    }
    void ApplySourceVisibility(const LiveItem& item,bool hidden,const std::vector<LightSource>* update = nullptr) {
        if (item.source_light_actors.empty()) return;
        const auto& sources = update ? *update : item.item.source_lights;
        if (item.source_light_actors.size() != sources.size()) SourceLightingUnavailable();
        BindSourceLightingVisibility();
        const bool furniture_on = FurnitureLightOn(item).value_or(true);
        for (std::size_t i = 0; i < item.source_light_actors.size(); ++i) {
            try { ApplyOneSourceLightVisibility(item.source_light_actors[i],sources[i].enabled && furniture_on,hidden); }
            catch (const std::exception&) { if (update || Faulted()) throw; }
        }
    }
public:
    void SetSourceLights(LiveItem& item,const std::vector<LightSource>& sources) {
        if (sources.size() > MaxSourceLights || !std::all_of(sources.begin(),sources.end(),ValidLightSource)) SourceLightingUnavailable();
        if (item.ism_managed) {
            if (sources.empty()) { item.item.source_lights.clear(); return; }
            EnsureActor(item);
        }
        // Visibility changes need only the live components, even after the source World is collected.
        if (item.source_light_actors.size() == sources.size() && SameSourceLightLayout(item.item.source_lights,sources)) {
            if (item.item.source_lights == sources) return;
            try { ApplySourceVisibility(item,item.item.hidden,&sources); }
            catch (...) {
                if (!Faulted()) { try { ApplySourceVisibility(item,item.item.hidden); } catch (...) {} }
                throw;
            }
            for (std::size_t i = 0; i < sources.size(); ++i) item.item.source_lights[i].enabled = sources[i].enabled;
            return;
        }
        auto settings = sources;
        std::vector<SourceLightActor> fresh; fresh.reserve(sources.size());
        Address world{};
        if (!sources.empty()) {
            Preflight(); BindSourceLightingVisibility(); world = World();
            if (!world || !IsA(world,"World")) SourceLightingUnavailable();
        }
        const bool furniture_on = sources.empty() ? true : FurnitureLightOn(item).value_or(true);
        try {
            for (const auto& source : sources) {
                const auto snapshot = SourceLightingSettings(source.object);
                const bool spot = snapshot.kind == SourceLightingKind::spot,rect = snapshot.kind == SourceLightingKind::rect;
                SourceLightActor light;
                light.source_visible = snapshot.visible;
                light.source_hidden = snapshot.hidden;
                const char* class_path = spot ? "/Script/Engine.SpotLight" : rect ? "/Script/Engine.RectLight" : "/Script/Engine.PointLight";
                const char* component_name = spot ? "SpotLightComponent" : rect ? "RectLightComponent" : "PointLightComponent";
                const auto statics = Require("/Script/Engine.Default__GameplayStatics");
                const auto transform = NativeTransform(Pose{});
                const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass",statics,[&](Parameters& p) {
                    p.Put("WorldContextObject",world); p.Put("ActorClass",Require(class_path)); p.Put("SpawnTransform",transform);
                    p.Put("CollisionHandlingOverride",std::uint8_t{1}); p.Put("Owner",Address{}); p.Put("TransformScaleMethod",std::uint8_t{0});
                }).Get<Address>("ReturnValue");
                if (!actor) SourceLightingUnavailable();
                try {
                    Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
                    Set(actor,"Actor:SetReplicates","bInReplicates",false);
                    Set(actor,"Actor:SetReplicateMovement","bInReplicateMovement",false);
                    Set(actor,"Actor:SetActorEnableCollision","bNewActorEnableCollision",false);
                    const auto target = ObjectField(actor,component_name);
                    if (!IsA(target,spot ? "SpotLightComponent" : rect ? "RectLightComponent" : "PointLightComponent")) SourceLightingUnavailable();
                    // Keep the native proxy off until the complete physical
                    // configuration is copied and deferred spawning finishes.
                    Call("/Script/Engine.SceneComponent:SetVisibility",target,[](Parameters& p) {
                        p.Put("bNewVisibility",false); p.Put("bPropagateToChildren",false);
                    });
                    Set(target,"SceneComponent:SetMobility","NewMobility",std::uint8_t{2});
                    for (const auto& value : snapshot.properties) ApplySourceLightingField(value,target);
                    ApplySourceLightingChannels(snapshot.channels,target);
                    if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor",statics,[&](Parameters& p) {
                        p.Put("Actor",actor); p.Put("SpawnTransform",transform); p.Put("TransformScaleMethod",std::uint8_t{0});
                    }).Get<Address>("ReturnValue") != actor) SourceLightingUnavailable();
                    light.actor = Pin(actor);
                    if (!light.actor.id) SourceLightingUnavailable();
                    Set(actor,"Actor:SetLifeSpan","InLifespan",lease_seconds_);
                    AttachLightToMesh(light.actor,item,source.offset,source.rotation);
                    ApplyOneSourceLightVisibility(light,source.enabled && furniture_on,item.item.hidden);
                    fresh.push_back(light);
                } catch (...) {
                    try { Call("/Script/Engine.Actor:K2_DestroyActor",actor); } catch (...) {}
                    throw;
                }
            }
        } catch (...) {
            try { DestroySourceLights(fresh); } catch (...) {}
            throw;
        }
        auto retired = std::move(item.source_light_actors);
        item.source_light_actors = std::move(fresh);
        item.item.source_lights = std::move(settings);
        DestroySourceLights(retired);
    }
private:
    // Original source Worlds can be collected between an explicit apply and a
    // synchronous duplicate. Retain only generation-scoped POD and opaque
    // references; never keep a raw component or referenced-asset pointer here.
    std::unordered_map<std::string,SourceLightingSnapshot> source_lighting_cache_;
