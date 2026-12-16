#pragma once
// Included inside Engine after furniture_interaction.hpp. The controller and
// player arguments have already been resolved and validated by the dispatcher.
    bool TryStandUpFurniture(const LiveItem& item,Address root,Address controller,Address player) {
        bool bound{};
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            if (!IsA(actor,"HTSittableActor")) continue;
            if (!bound) {
                Bind("/Script/HTGame.HTSittableActor:IsSitting",{{"InPlayerCharacter","ObjectProperty",sizeof(Address)},
                    {"ReturnValue","BoolProperty",1}});
                bound = true;
            }
            const auto sitting = [&] {
                return Call("/Script/HTGame.HTSittableActor:IsSitting",actor,[&](Parameters& p) {
                    p.Put("InPlayerCharacter",player);
                }).Get<bool>("ReturnValue");
            };
            if (!sitting()) continue;
            ValidateFurnitureLocalInterface(root);
            if (actor != root) ValidateFurnitureLocalInterface(actor);
            RequireOfflineFurniturePlayer(controller);
            Bind("/Script/HTGame.HTPlayerController:LeavePianoChairStandUp",{});
            // Break the original sitting state while its player record still
            // exists, so OnStateBroken can release the SmartObject claim.
            Call("/Script/HTGame.HTPlayerController:LeavePianoChairStandUp",controller);
            if (sitting()) FurnitureInteractionUnavailable();
            return true;
        }
        return false;
    }
    std::vector<FurnitureEntryState> FurnitureBedEntries(Address actor) const {
        const auto array = FurnitureInteractionField(Class(actor),{"StartInteract Entries","ArrayProperty",sizeof(NativeArray)});
        if (!array.definition) FurnitureInteractionUnavailable();
        const auto inner = Read<Address>(array.definition+Offset("property.arrayInner"));
        const auto entry_type = Find("/Script/HTGame.InteractEntry");
        if (!inner || !IsA(entry_type,"ScriptStruct") ||
            NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name")) != "StructProperty" ||
            Member<std::int32_t>(inner,"property.arrayDim") != 1 ||
            Member<Address>(inner,"property.struct") != entry_type) FurnitureInteractionUnavailable();
        const auto stride = Member<std::int32_t>(entry_type,"struct.size");
        if (stride <= 0 || Member<std::int32_t>(inner,"property.size") != stride) FurnitureInteractionUnavailable();
        const auto index = FurnitureInteractionField(entry_type,{"InteractIndex","IntProperty",sizeof(std::int32_t)});
        const auto client = FurnitureInteractionField(entry_type,{"bClientSideOnly","BoolProperty",1});
        const auto disabled = FurnitureInteractionField(entry_type,{"bIsDisabled","BoolProperty",1});
        const auto entries = Read<NativeArray>(actor+array.offset);
        ValidateFurniturePODArray(entries);
        std::vector<FurnitureEntryState> result;
        result.reserve(static_cast<std::size_t>(entries.count));
        for (std::int32_t position = 0; position < entries.count; ++position) {
            const auto entry = entries.data+static_cast<std::size_t>(position)*static_cast<std::size_t>(stride);
            result.push_back({Read<std::int32_t>(entry+index.offset),
                (Read<std::uint8_t>(entry+client.offset+client.bool_byte)&client.bool_mask) != 0,
                (Read<std::uint8_t>(entry+disabled.offset+disabled.bool_byte)&disabled.bool_mask) != 0});
        }
        // FText/FString contents stay owned by the existing blueprint array.
        return result;
    }
    std::vector<Address> FurnitureBedActors(const LiveItem& item,Address root) const {
        std::vector<Address> beds;
        const auto bed_class = Find("/Game/Blueprints/Actors/Sleep/BP_BedActor_Furniture.BP_BedActor_Furniture_C");
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            if (actor && actor != root && bed_class && Class(actor) == bed_class && IsA(actor,"HTBedActor")) beds.push_back(actor);
        }
        return beds;
    }
    bool HasFurnitureBed(const LiveItem& item) const { return !FurnitureBedActors(item,Resolve(item.actor)).empty(); }
    std::vector<FurnitureInteractionRoute> FurnitureBedInteractionRoutes(const LiveItem& item,Address root,
        Address controller,Address player,bool& has_beds) {
        static_cast<void>(controller);
        const auto beds = FurnitureBedActors(item,root);
        has_beds = !beds.empty();
        std::vector<FurnitureInteractionRoute> result;
        if (!has_beds) return result;
        ValidateFurnitureLocalInterface(root);
        for (const auto bed : beds) ValidateFurnitureLocalInterface(bed);
        const auto manager_field = FurnitureInteractionField(Class(player),{"StateManagerComponent","ObjectProperty",sizeof(Address)});
        const auto manager = Read<Address>(player+manager_field.offset);
        if (!IsA(manager,"HTCharacterStateManagerComponent")) FurnitureInteractionUnavailable();
        Bind("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",{{"InStateType","EnumProperty|ByteProperty",1},
            {"ReturnValue","BoolProperty",1}});
        // This is the same SmartObject state gate as BPGetInteractEntries.
        if (Call("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",manager,[&](Parameters& p) {
            p.Put("InStateType",FurnitureStates().smart_object);
        }).Get<bool>("ReturnValue")) return result;
        for (const auto bed : beds) {
            const auto sleeping = FurnitureInteractionField(Class(bed),{"bIsSleeping","BoolProperty",1});
            if ((Read<std::uint8_t>(bed+sleeping.offset+sleeping.bool_byte)&sleeping.bool_mask) != 0) continue;
            std::unordered_set<std::int32_t> keys;
            for (const auto& entry : FurnitureBedEntries(bed)) {
                if (!keys.insert(entry.index).second) FurnitureInteractionUnavailable();
                if (entry.index < 0 || !entry.client_side_only || entry.disabled) continue;
                FurnitureInteractionRoute route;
                route.actor = bed; route.index = entry.index; route.path = Path(bed);
                route.client_only = true; route.kind = FurnitureRouteKind::bed;
                result.push_back(std::move(route));
            }
        }
        // TriggerInteract runs the bed's original sleep/time-adjust blueprint.
        return result;
    }
