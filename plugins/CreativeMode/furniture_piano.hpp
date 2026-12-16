#pragma once
// Included inside Engine. Spawn resolves the local controller only for piano seats.
    std::vector<FurnitureInteractionRoute> FurniturePianoInteractionRoutes(const LiveItem& item,Address root,
        Address controller,bool initialize,bool& has_piano) {
        std::vector<Address> seats;
        const auto piano_class = Find("/Game/Blueprints/Level/World/Interact/Piano/BP/BP_Furniture_PianoSeat.BP_Furniture_PianoSeat_C");
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            if (actor && actor != root && piano_class && Class(actor) == piano_class && IsA(actor,"HTSittableActor") &&
                !IsA(actor,"HTOneInteractSittableActor")) seats.push_back(actor);
        }
        has_piano = !seats.empty();
        std::vector<FurnitureInteractionRoute> routes;
        if (!has_piano) return routes;
        ValidateFurnitureLocalInterface(root);
        for (const auto seat : seats) {
            ValidateFurnitureLocalInterface(seat);
            const auto role = FurnitureInteractionField(Class(seat),{"Role","EnumProperty|ByteProperty",1});
            if (Read<std::uint8_t>(seat+role.offset) != 3) FurnitureInteractionUnavailable();
        }
        RequireOfflineFurniturePlayer(controller ? controller : Resolve(active_controller_));
        const auto value_type = Find("/Script/HTGame.HTSeatInfo"),entry_type = Find("/Script/HTGame.InteractEntry");
        if (!IsA(value_type,"ScriptStruct") || !IsA(entry_type,"ScriptStruct")) FurnitureInteractionUnavailable();
        const auto value_size = Member<std::int32_t>(value_type,"struct.size"),entry_size = Member<std::int32_t>(entry_type,"struct.size");
        if (value_size != static_cast<std::int32_t>(Offset("pianoSeatMap.valueSize")) || value_size <= 0 || entry_size <= 0)
            FurnitureInteractionUnavailable();
        const auto weak_owner = FurnitureInteractionField(value_type,{"WeakOwner","WeakObjectProperty",sizeof(std::array<std::uint32_t,2>)});
        const auto entry_index = FurnitureInteractionField(entry_type,{"InteractIndex","IntProperty",sizeof(std::int32_t)});
        const auto entry_client = FurnitureInteractionField(entry_type,{"bClientSideOnly","BoolProperty",1});
        const auto entry_disabled = FurnitureInteractionField(entry_type,{"bIsDisabled","BoolProperty",1});
        const auto stride = Offset("pianoSeatMap.elementStride"),key_offset = Offset("pianoSeatMap.keyOffset"),value_offset = Offset("pianoSeatMap.valueOffset");
        if (key_offset > stride || sizeof(std::int32_t) > stride-key_offset || value_offset > stride ||
            static_cast<std::size_t>(value_size) > stride-value_offset ||
            (key_offset < value_offset+static_cast<std::size_t>(value_size) && value_offset < key_offset+sizeof(std::int32_t)))
            FurnitureInteractionUnavailable();
        Bind("/Script/Engine.ActorComponent:GetOwner",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        for (const auto seat : seats) {
            const auto map = FurnitureInteractionField(Class(seat),{"SeatInteractMap","MapProperty",Offset("pianoSeatMap.size")});
            if (!map.definition) FurnitureInteractionUnavailable();
            const auto key = Read<Address>(map.definition+Offset("property.mapKey"));
            const auto value = Read<Address>(map.definition+Offset("property.mapValue"));
            const auto shape = [&](Address field,const char* kind,std::int32_t size) {
                return field && NameValue(Member<NativeName>(Member<Address>(field,"field.class"),"fieldClass.name")) == kind &&
                    Member<std::int32_t>(field,"property.arrayDim") == 1 && Member<std::int32_t>(field,"property.size") == size;
            };
            if (!shape(key,"IntProperty",sizeof(std::int32_t)) || !shape(value,"StructProperty",value_size) ||
                Member<Address>(value,"property.struct") != value_type) FurnitureInteractionUnavailable();
            std::unordered_set<std::int32_t> keys;
            for (const auto element : FurnitureInteractionMapElements(seat+map.offset,map.size,stride)) {
                const auto index = Read<std::int32_t>(element+key_offset);
                if (index < 0 || !keys.insert(index).second) FurnitureInteractionUnavailable();
                const auto weak = Read<std::array<std::uint32_t,2>>(element+value_offset+weak_owner.offset);
                if (!weak[1]) FurnitureInteractionUnavailable();
                std::uint32_t serial{};
                const auto sphere = ObjectAt(weak[0],serial);
                if (!sphere || serial != weak[1] || !IsA(sphere,"HTVehicleSeatInteractableSphereComponent") ||
                    Call("/Script/Engine.ActorComponent:GetOwner",sphere).Get<Address>("ReturnValue") != seat)
                    FurnitureInteractionUnavailable();
                const auto enabled = FurnitureInteractionField(Class(sphere),{"bSeatEnable","BoolProperty",1});
                const auto nested = FurnitureInteractionField(Class(sphere),{"InteractEntry","StructProperty",static_cast<std::size_t>(entry_size),"InteractEntry"});
                if (!nested.definition || Member<Address>(nested.definition,"property.struct") != entry_type)
                    FurnitureInteractionUnavailable();
                const auto entry = sphere+nested.offset;
                if (Read<std::int32_t>(entry+entry_index.offset) != index) FurnitureInteractionUnavailable();
                const auto client_address = entry+entry_client.offset+entry_client.bool_byte;
                const auto client_bits = Read<std::uint8_t>(client_address);
                const auto disabled = (Read<std::uint8_t>(entry+entry_disabled.offset+entry_disabled.bool_byte)&entry_disabled.bool_mask) != 0;
                if (!(Read<std::uint8_t>(sphere+enabled.offset+enabled.bool_byte)&enabled.bool_mask) || disabled) continue;
                FurnitureInteractionRoute route;
                route.actor = seat; route.index = index; route.path = Path(seat);
                route.client_address = client_address; route.client_bits = client_bits; route.client_mask = entry_client.bool_mask;
                route.client_only = (client_bits&entry_client.bool_mask) != 0; route.kind = FurnitureRouteKind::seat;
                routes.push_back(std::move(route));
            }
        }
        // Validate every map/component before changing an eligible owned entry.
        // TriggerInteract then preserves the native seat and piano UI delegates.
        for (auto& route : routes) if (initialize && !route.client_only) {
            const auto bits = route.client_mask == 255 ? std::uint8_t{1} : static_cast<std::uint8_t>(route.client_bits|route.client_mask);
            if (!core_.write_memory || core_.write_memory(core_.user,route.client_address,{&bits,sizeof(bits)}).code != 0)
                FurnitureInteractionUnavailable();
            route.client_only = true;
        }
        if (initialize) routes.erase(std::remove_if(routes.begin(),routes.end(),[](const auto& route) { return !route.client_only; }),routes.end());
        return routes;
    }
