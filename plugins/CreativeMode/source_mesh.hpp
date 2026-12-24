#pragma once
// Included inside Engine. Preserve the source component's lighting participation
// without inheriting its visibility, culling distances or scene transform.
    struct SourceMeshLightingSnapshot {
        std::uint64_t generation{};
        std::string mesh_asset;
        bool emissive{},indirect{},distance_field{},shadow{},ray_tracing{};
        std::array<bool,3> channels{};
    };
    [[noreturn]] void SourceMeshLightingUnavailable() const {
        LocalizedStatus("error.source_mesh","Original mesh lighting is unavailable or incompatible");
    }
    bool SourceMeshLightingFlag(Address object,const char* name) const {
        try { return SourceLightingFlag(object,name); }
        catch (...) { LocalizedStatus("error.source_mesh_field","Original mesh lighting field is unavailable or incompatible: {0}",name); }
    }
    Address SourceMeshLightingMesh(Address object) const {
        try {
            const auto field = SourceLightingField(object,{"StaticMesh","ObjectProperty",sizeof(Address)});
            return Read<Address>(object+field.offset);
        } catch (...) { LocalizedStatus("error.source_mesh_field","Original mesh lighting field is unavailable or incompatible: {0}","StaticMesh"); }
    }
    SourceMeshLightingSnapshot SourceMeshLightingSettings(const MeshSource& source,Address mesh) {
        const auto generation = objects_.generation(objects_.user);
        const auto mesh_path = Path(mesh);
        const auto component = Find(source.object);
        if (!component) {
            const auto cached = source_mesh_lighting_cache_.find(source.object);
            if (cached == source_mesh_lighting_cache_.end() || cached->second.generation != generation ||
                cached->second.mesh_asset != mesh_path) SourceMeshLightingUnavailable();
            return cached->second;
        }
        if (!IsA(component,"StaticMeshComponent") || SourceMeshLightingMesh(component) != mesh) SourceMeshLightingUnavailable();
        SourceMeshLightingSnapshot snapshot;
        snapshot.generation = generation; snapshot.mesh_asset = mesh_path;
        snapshot.emissive = SourceMeshLightingFlag(component,"bEmissiveLightSource");
        snapshot.indirect = SourceMeshLightingFlag(component,"bAffectDynamicIndirectLighting");
        snapshot.distance_field = SourceMeshLightingFlag(component,"bAffectDistanceFieldLighting");
        snapshot.shadow = SourceMeshLightingFlag(component,"CastShadow");
        snapshot.ray_tracing = SourceMeshLightingFlag(component,"bVisibleInRayTracing");
        try { snapshot.channels = CaptureSourceLightingChannels(component); }
        catch (...) { LocalizedStatus("error.source_mesh_field","Original mesh lighting field is unavailable or incompatible: {0}","LightingChannels"); }
        if (source_mesh_lighting_cache_.size() >= Limits::SourceLightingCacheEntries && !source_mesh_lighting_cache_.contains(source.object))
            source_mesh_lighting_cache_.erase(source_mesh_lighting_cache_.begin());
        source_mesh_lighting_cache_.insert_or_assign(source.object,snapshot);
        return snapshot;
    }
    void ApplySourceMesh(LiveItem& item,const MeshSource& source) {
        if (!ValidMeshSource(source)) SourceMeshLightingUnavailable();
        if (item.ism_managed) EnsureActor(item);
        const auto component = PrimaryComponent(item);
        const auto mesh = LoadedMesh(item.item.asset);
        if (!IsA(component,"StaticMeshComponent") || !IsA(mesh,"StaticMesh") || SourceMeshLightingMesh(component) != mesh)
            SourceMeshLightingUnavailable();
        const auto settings = SourceMeshLightingSettings(source,mesh);
        Bind("/Script/Engine.PrimitiveComponent:SetEmissiveLightSource",{{"NewEmissiveLightSource","BoolProperty",1}});
        Bind("/Script/Engine.PrimitiveComponent:SetAffectDynamicIndirectLighting",{{"bNewAffectDynamicIndirectLighting","BoolProperty",1}});
        Bind("/Script/Engine.PrimitiveComponent:SetAffectDistanceFieldLighting",{{"NewAffectDistanceFieldLighting","BoolProperty",1}});
        Bind("/Script/Engine.PrimitiveComponent:SetCastShadow",{{"NewCastShadow","BoolProperty",1}});
        Bind("/Script/Engine.PrimitiveComponent:SetVisibleInRayTracing",{{"bNewVisibleInRayTracing","BoolProperty",1}});
        Bind("/Script/Engine.PrimitiveComponent:SetLightingChannels",{{"bChannel0","BoolProperty",1},{"bChannel1","BoolProperty",1},{"bChannel2","BoolProperty",1}});
        Set(component,"PrimitiveComponent:SetEmissiveLightSource","NewEmissiveLightSource",settings.emissive);
        Set(component,"PrimitiveComponent:SetAffectDynamicIndirectLighting","bNewAffectDynamicIndirectLighting",settings.indirect);
        Set(component,"PrimitiveComponent:SetAffectDistanceFieldLighting","NewAffectDistanceFieldLighting",settings.distance_field);
        Set(component,"PrimitiveComponent:SetCastShadow","NewCastShadow",settings.shadow);
        Set(component,"PrimitiveComponent:SetVisibleInRayTracing","bNewVisibleInRayTracing",settings.ray_tracing);
        Call("/Script/Engine.PrimitiveComponent:SetLightingChannels",component,[&](Parameters& p) {
            p.Put("bChannel0",settings.channels[0]); p.Put("bChannel1",settings.channels[1]); p.Put("bChannel2",settings.channels[2]);
        });
    }
private:
    // Source Worlds may be collected before Alt-drag duplicates the placed item.
    // Keep only semantic flags and a mesh path, scoped to this object generation.
    std::unordered_map<std::string,SourceMeshLightingSnapshot> source_mesh_lighting_cache_;
