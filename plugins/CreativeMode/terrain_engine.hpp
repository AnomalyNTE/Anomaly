#pragma once
// Included inside Engine. A blank StaticMeshActor owns the generated component
// and its collision. Actor expiry and destruction also retire the section.
private:
    [[noreturn]] void TerrainUnavailable() const {
        LocalizedStatus("error.terrain_engine","Terrain geometry or its material is unavailable");
    }
    void CheckTerrainArray(const Function& fn,const char* name,const char* kind,std::size_t size,const char* structure = nullptr) const {
        const auto inner = Member<Address>(fn.fields.at(name).definition,"property.arrayInner");
        if (!inner || Member<std::int32_t>(inner,"property.arrayDim") != 1 ||
            Member<std::int32_t>(inner,"property.size") != static_cast<std::int32_t>(size) ||
            NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name")) != kind)
            TerrainUnavailable();
        if (structure) {
            const auto type = Member<Address>(inner,"property.struct");
            if (!type || Name(type) != structure || Member<std::int32_t>(type,"struct.size") != static_cast<std::int32_t>(size))
                TerrainUnavailable();
        }
    }
    Address CreateTerrainComponent(LiveItem& item,Address actor,Address source) {
        constexpr auto add = "/Script/Engine.Actor:AddComponentByClass";
        constexpr auto get_material = "/Script/Engine.PrimitiveComponent:GetMaterial";
        constexpr auto set_material = "/Script/Engine.PrimitiveComponent:SetMaterial";
        constexpr auto create = "/Script/ProceduralMeshComponent.ProceduralMeshComponent:CreateMeshSection";
        constexpr auto count = "/Script/ProceduralMeshComponent.ProceduralMeshComponent:GetNumSections";
        const auto type = Require("/Script/ProceduralMeshComponent.ProceduralMeshComponent");
        if (!IsA(type,"Class")) TerrainUnavailable();
        Bind(add,{{"Class","ClassProperty",sizeof(Address)},{"bManualAttachment","BoolProperty",1},
            {"RelativeTransform","StructProperty",sizeof(Transform),"Transform"},{"bDeferredFinish","BoolProperty",1},
            {"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind(get_material,{{"ElementIndex","IntProperty",4},{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind(set_material,{{"ElementIndex","IntProperty",4},{"Material","ObjectProperty",sizeof(Address)}});
        Bind(count,{{"ReturnValue","IntProperty",4}});
        const auto& fn = Bind(create,{{"SectionIndex","IntProperty",4},{"Vertices","ArrayProperty",sizeof(NativeArray)},
            {"Triangles","ArrayProperty",sizeof(NativeArray)},{"Normals","ArrayProperty",sizeof(NativeArray)},
            {"UV0","ArrayProperty",sizeof(NativeArray)},{"VertexColors","ArrayProperty",sizeof(NativeArray)},
            {"Tangents","ArrayProperty",sizeof(NativeArray)},{"bCreateCollision","BoolProperty",1}});
        CheckTerrainArray(fn,"Vertices","StructProperty",sizeof(Vector),"Vector");
        CheckTerrainArray(fn,"Triangles","IntProperty",sizeof(std::int32_t));
        CheckTerrainArray(fn,"Normals","StructProperty",sizeof(Vector),"Vector");
        CheckTerrainArray(fn,"UV0","StructProperty",sizeof(std::array<double,2>),"Vector2D");

        const auto& grid = *item.item.terrain;
        const auto material = Call(get_material,source,[&](Parameters& p) {
            p.Put("ElementIndex",static_cast<std::int32_t>(grid.material_slot));
        }).Get<Address>("ReturnValue");
        if (!IsA(material,"MaterialInterface")) TerrainUnavailable();
        const auto component = Call(add,actor,[&](Parameters& p) {
            p.Put("Class",type); p.Put("bManualAttachment",false);
            p.Put("RelativeTransform",Transform{}); p.Put("bDeferredFinish",false);
        }).Get<Address>("ReturnValue");
        if (!IsA(component,"ProceduralMeshComponent")) TerrainUnavailable();
        item.terrain_component = Pin(component);
        if (!item.terrain_component.id) TerrainUnavailable();
        Set(component,"PrimitiveComponent:SetSimulatePhysics","bSimulate",false);
        if (grid.IsStrip() && item.item.collision) SetBlockingProfile(component);
        Set(component,"PrimitiveComponent:SetCollisionEnabled","NewType",std::uint8_t{0});
        Set(component,"PrimitiveComponent:SetCollisionResponseToAllChannels","NewResponse",std::uint8_t{2});
        Call(set_material,component,[&](Parameters& p) { p.Put("ElementIndex",std::int32_t{}); p.Put("Material",material); });
        if (!Call("/Script/Engine.StaticMeshComponent:SetStaticMesh",source,
            [](Parameters& p) { p.Put("NewMesh",Address{}); }).Get<bool>("ReturnValue")) TerrainUnavailable();

        UploadTerrain(component,TerrainMesh(grid,item.item.pose.position));
        if (Call(count,component).Get<std::int32_t>("ReturnValue") != 1) TerrainUnavailable();
        return component;
    }
    // ProcessEvent consumes const array views synchronously. No address in
    // the plugin is retained by the engine after CreateMeshSection returns.
    void UploadTerrain(Address component,const TerrainMesh& geometry) {
        const auto view = [](const auto& v) {
            const auto n = static_cast<std::int32_t>(v.size());
            return NativeArray{reinterpret_cast<Address>(v.data()),n,n};
        };
        Call("/Script/ProceduralMeshComponent.ProceduralMeshComponent:CreateMeshSection",component,[&](Parameters& p) {
            p.Put("SectionIndex",std::int32_t{}); p.Put("Vertices",view(geometry.vertices));
            p.Put("Triangles",view(geometry.triangles)); p.Put("Normals",view(geometry.normals));
            p.Put("UV0",view(geometry.uv)); p.Put("VertexColors",NativeArray{}); p.Put("Tangents",NativeArray{});
            // The preview can become the final actor, and collision can be
            // enabled later. Prepare it here but leave it disabled until commit.
            p.Put("bCreateCollision",true);
        });
    }
public:
    // Sculpting accepts only upright unit-scale tiles. Replace section zero
    // in place so attachments, materials, visibility and collision flags survive.
    void ReshapeTerrain(LiveItem& live,TerrainPtr grid) {
        const auto component = Resolve(live.terrain_component);
        if (!component) TerrainUnavailable();
        const auto& origin = live.item.pose.position;
        const TerrainMesh geometry(*grid,origin);
        UploadTerrain(component,geometry);
        live.item.terrain = std::move(grid);
        for (std::size_t axis=0;axis<3;++axis) {
            live.extent[axis] = (geometry.high[axis]-geometry.low[axis])/2;
            live.center[axis] = origin[axis]+geometry.low[axis]+live.extent[axis];
            for (std::size_t i=0;i<8;++i)
                live.corners[i][axis] = origin[axis]+((i & (std::size_t{1}<<axis)) ? geometry.high[axis] : geometry.low[axis]);
        }
        live.anchor = live.center;
    }
