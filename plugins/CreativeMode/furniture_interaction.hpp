#pragma once
// Included inside Engine. These helpers observe owned furniture and dispatch
// validated client-side entries through the game's normal controller path.
    struct FurnitureEntryState { std::int32_t index{}; bool client_side_only{},disabled{}; };
    struct FurnitureFairyEntry {
        FurnitureEntryState interaction;
        std::uint8_t seat_type{},client_bits{},client_mask{};
        bool enabled{};
        Address client_address{};
    };
    struct FurnitureFairySeat { Address actor{}; std::vector<FurnitureFairyEntry> entries; };
    enum class FurnitureRouteKind { root,seat,bed };
    struct FurnitureInteractionRoute {
        Address actor{}; std::int32_t index{}; std::string path;
        Address client_address{}; std::uint8_t client_bits{},client_mask{}; bool client_only{};
        FurnitureRouteKind kind{FurnitureRouteKind::root};
    };
    using FurnitureSlotHandle = std::array<std::uint8_t,20>;
    struct FurniturePODArray {
        NativeArray value;
        Address free_memory{};
        ~FurniturePODArray() { if (value.data && free_memory) FreeNativeMemory(free_memory,value.data); }
    };
    [[noreturn]] void FurnitureInteractionUnavailable() const {
        LocalizedStatus("error.furniture_interact","This furniture interaction is unavailable");
    }
    struct FurnitureStateIds { std::uint8_t smart_object, sleep, sitting; };
    std::optional<FurnitureStateIds> furniture_states_;
    void LoadFurnitureStates() {
        furniture_states_.reset();
        try {
            const auto state = [&](const char* key) { return static_cast<std::uint8_t>(profile_.Value(key,255)); };
            const FurnitureStateIds ids{state("interaction.stateSmartObject"),state("interaction.stateSleep"),state("interaction.stateSitting")};
            if (ids.smart_object && ids.sleep && ids.sitting && ids.smart_object != ids.sleep &&
                ids.sleep != ids.sitting && ids.smart_object != ids.sitting) furniture_states_ = ids;
        } catch (const std::runtime_error&) { /* Only state-dependent interactions are unavailable. */ }
    }
    const FurnitureStateIds& FurnitureStates() const {
        if (!furniture_states_) FurnitureInteractionUnavailable();
        return *furniture_states_;
    }
    void RequireOfflineFurniturePlayer(Address controller) {
        if (!IsA(controller,"HTPlayerController")) FurnitureInteractionUnavailable();
        Bind("/Script/HTGame.HTPlayerController:GetHTPlayerState",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/HTGame.HTPlayerState:IsInOnline",{{"ReturnValue","BoolProperty",1}});
        const auto player_state = Call("/Script/HTGame.HTPlayerController:GetHTPlayerState",controller).Get<Address>("ReturnValue");
        if (!IsA(player_state,"HTPlayerState") ||
            Call("/Script/HTGame.HTPlayerState:IsInOnline",player_state).Get<bool>("ReturnValue")) FurnitureInteractionUnavailable();
    }
    Field FurnitureInteractionField(Address type,const FieldSpec& spec) const {
        const auto field = Property(type,spec,false);
        const auto size = Member<std::int32_t>(type,"struct.size");
        if (size <= 0 || field.offset > static_cast<std::size_t>(size) ||
            field.size > static_cast<std::size_t>(size)-field.offset) FurnitureInteractionUnavailable();
        return field;
    }
    Address FurnitureOwnedActor(const LiveItem& item) const {
        const auto actor = Resolve(item.actor),body = PrimaryComponent(item);
        if (!item.primary_component.id || item.item.furniture_class.empty() || !actor || !body ||
            !IsA(actor,"HTFurnitureActor") || Class(actor) != Find(item.item.furniture_class) ||
            ObjectField(body,"StaticMesh") != Find(item.item.asset)) FurnitureInteractionUnavailable();
        return actor;
    }
    static void ValidateFurniturePODArray(const NativeArray& array) {
        if (array.count < 0 || array.capacity < array.count || array.count > static_cast<std::int32_t>(Limits::SpawnBatch) ||
            (array.count && !array.data)) throw std::runtime_error("invalid_furniture_array");
    }
    std::vector<FurnitureEntryState> FurnitureConfiguredEntries(Address actor,nlohmann::json* diagnostics = nullptr) const {
        const auto stage = [&](const char* value) { if (diagnostics) (*diagnostics)["stage"] = value; };
        if (diagnostics) *diagnostics = {{"stage","array_lookup"},{"arrays",nlohmann::json::array()}};
        const auto type = Class(actor);
        std::optional<Field> array;
        auto property = Member<Address>(type,"struct.propertyLink");
        for (unsigned count = 0; property && count < 4096; ++count,property = Member<Address>(property,"property.next")) {
            const auto name = NameValue(Member<NativeName>(property,"field.name"));
            if (name != "Interact" && name != "InteracEntries") continue;
            if (diagnostics) (*diagnostics)["arrays"].push_back({{"name",name},
                {"kind",NameValue(Member<NativeName>(Member<Address>(property,"field.class"),"fieldClass.name"))},
                {"size",Member<std::int32_t>(property,"property.size")},
                {"array_dimension",Member<std::int32_t>(property,"property.arrayDim")}});
            // The observed furniture blueprints return one of these two arrays.
            // Multiple candidates would not establish which entry the BP uses.
            if (array) { stage("ambiguous_array"); FurnitureInteractionUnavailable(); }
            stage("array_contract");
            array = FurnitureInteractionField(type,{name == "Interact" ? "Interact" : "InteracEntries","ArrayProperty",sizeof(NativeArray)});
        }
        stage("array_found");
        if (property) FurnitureInteractionUnavailable();
        if (!array || !array->definition) FurnitureInteractionUnavailable();
        const auto inner = Read<Address>(array->definition+Offset("property.arrayInner"));
        const auto entry_type = Find("/Script/HTGame.InteractEntry");
        stage("inner_contract");
        if (diagnostics) { (*diagnostics)["inner_found"] = inner != 0; (*diagnostics)["entry_type_found"] = entry_type != 0; }
        if (!inner || !entry_type) FurnitureInteractionUnavailable();
        const auto inner_kind = NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name"));
        if (diagnostics) (*diagnostics)["inner_kind"] = inner_kind;
        if (inner_kind != "StructProperty") FurnitureInteractionUnavailable();
        const auto inner_structure = Member<Address>(inner,"property.struct");
        if (diagnostics) {
            (*diagnostics)["inner_array_dimension"] = Member<std::int32_t>(inner,"property.arrayDim");
            (*diagnostics)["inner_structure"] = inner_structure ? nlohmann::json(Path(inner_structure)) : nlohmann::json(nullptr);
            (*diagnostics)["expected_structure"] = Path(entry_type);
            (*diagnostics)["inner_size"] = Member<std::int32_t>(inner,"property.size");
            (*diagnostics)["structure_size"] = Member<std::int32_t>(entry_type,"struct.size");
        }
        if (Member<std::int32_t>(inner,"property.arrayDim") != 1 || inner_structure != entry_type)
            FurnitureInteractionUnavailable();
        const auto stride = Member<std::int32_t>(entry_type,"struct.size");
        if (stride <= 0 || Member<std::int32_t>(inner,"property.size") != stride) FurnitureInteractionUnavailable();
        stage("entry_fields");
        const auto index_field = FurnitureInteractionField(entry_type,{"InteractIndex","IntProperty",sizeof(std::int32_t)});
        const auto client_field = FurnitureInteractionField(entry_type,{"bClientSideOnly","BoolProperty",1});
        const auto disabled_field = FurnitureInteractionField(entry_type,{"bIsDisabled","BoolProperty",1});
        const auto entries = Read<NativeArray>(actor+array->offset);
        stage("array_data");
        if (diagnostics) { (*diagnostics)["count"] = entries.count; (*diagnostics)["capacity"] = entries.capacity; }
        ValidateFurniturePODArray(entries);
        std::vector<FurnitureEntryState> result;
        result.reserve(static_cast<std::size_t>(entries.count));
        for (std::int32_t index = 0; index < entries.count; ++index) {
            const auto address = entries.data+static_cast<std::size_t>(index)*static_cast<std::size_t>(stride);
            result.push_back({Read<std::int32_t>(address+index_field.offset),
                (Read<std::uint8_t>(address+client_field.offset+client_field.bool_byte)&client_field.bool_mask) != 0,
                (Read<std::uint8_t>(address+disabled_field.offset+disabled_field.bool_byte)&disabled_field.bool_mask) != 0});
        }
        // This is the actor's existing array, not an out-parameter allocation.
        // Its FText/FString members remain untouched and owned by the actor.
        stage("ready");
        return result;
    }
    void ValidateFurnitureLocalInterface(Address actor) const {
        const auto size = Member<std::int32_t>(Class(actor),"struct.size");
        const auto offset = Offset("interaction.interfaceOffset");
        if (size <= 0 || offset > static_cast<std::size_t>(size) || sizeof(Address) > static_cast<std::size_t>(size)-offset)
            FurnitureInteractionUnavailable();
        const auto table = Read<Address>(actor+offset);
        const auto entry = table ? Read<Address>(table+Offset("interaction.serverSlot")) : 0;
        if (!entry || !profile_.MatchesEntry(&core_,"interaction.LocalOnly.entry",entry,false)) FurnitureInteractionUnavailable();
    }
    std::vector<Address> FurnitureInteractionMapElements(Address map,std::size_t size,std::size_t stride) const {
        const auto header = [&](const char* key,std::size_t bytes) {
            const auto offset = Offset(key);
            if (offset > size || bytes > size-offset) FurnitureInteractionUnavailable();
            return map+offset;
        };
        const auto data = Read<Address>(header("interactionMap.data",sizeof(Address)));
        const auto count = Read<std::int32_t>(header("interactionMap.count",sizeof(std::int32_t)));
        const auto capacity = Read<std::int32_t>(header("interactionMap.capacity",sizeof(std::int32_t)));
        const auto free = Read<std::int32_t>(header("interactionMap.numFree",sizeof(std::int32_t)));
        const auto bits = Read<std::int32_t>(header("interactionMap.flagsCount",sizeof(std::int32_t)));
        const auto bit_capacity = Read<std::int32_t>(header("interactionMap.flagsCapacity",sizeof(std::int32_t)));
        auto flags = Read<Address>(header("interactionMap.flagsData",sizeof(Address)));
        const auto maximum = static_cast<std::int32_t>(Limits::SpawnBatch);
        if (!stride || count < 0 || count > maximum || capacity < count || capacity > maximum || free < 0 || free > count ||
            bits < count || bits > maximum || bit_capacity < bits || (count && !data)) FurnitureInteractionUnavailable();
        if (!flags) {
            const auto inline_bits = Offset("interactionMap.inlineBits");
            if (static_cast<std::uint32_t>(bits) > inline_bits) FurnitureInteractionUnavailable();
            flags = header("interactionMap.flagsInline",(static_cast<std::size_t>(inline_bits)+7)/8);
        }
        std::vector<Address> result;
        result.reserve(static_cast<std::size_t>(count-free));
        std::uint32_t word{};
        for (std::int32_t index = 0; index < count; ++index) {
            if (!(index%32)) word = Read<std::uint32_t>(flags+static_cast<std::size_t>(index/32)*sizeof(word));
            if (word&(std::uint32_t{1}<<(index%32))) result.push_back(data+static_cast<std::size_t>(index)*stride);
        }
        if (result.size() != static_cast<std::size_t>(count-free)) FurnitureInteractionUnavailable();
        return result;
    }
    std::vector<FurnitureInteractionRoute> FurnitureChildInteractionRoutes(const LiveItem& item,Address root,bool initialize,bool& has_seats) {
        std::unordered_set<Address> tracked;
        std::vector<Address> children;
        for (const auto& state : item.furniture_actors) {
            const auto actor = state.actor.id == item.actor.id && state.actor.generation == item.actor.generation ? root : Resolve(state.actor);
            if (!actor) continue;
            tracked.insert(actor);
            if (IsA(actor,"HTOneInteractSittableActor")) children.push_back(actor);
        }
        has_seats = !children.empty();
        std::vector<FurnitureInteractionRoute> routes;
        if (!has_seats) return routes;
        ValidateFurnitureLocalInterface(root);
        const auto value_type = Find("/Script/HTGame.HTOneInteractEntryInfo");
        if (!IsA(value_type,"ScriptStruct")) FurnitureInteractionUnavailable();
        const auto value_size = Member<std::int32_t>(value_type,"struct.size");
        if (value_size != static_cast<std::int32_t>(Offset("interactionMap.valueSize"))) FurnitureInteractionUnavailable();
        const auto type_field = FurnitureInteractionField(value_type,{"EntryType","EnumProperty|ByteProperty",1});
        const auto index_field = FurnitureInteractionField(value_type,{"FairySeatIndex","IntProperty",sizeof(std::int32_t)});
        const auto owner_field = FurnitureInteractionField(value_type,{"WeakOwner","WeakObjectProperty",sizeof(std::array<std::uint32_t,2>)});
        const auto stride = Offset("interactionMap.elementStride"),key_offset = Offset("interactionMap.keyOffset"),value_offset = Offset("interactionMap.valueOffset");
        if (key_offset > stride || sizeof(std::int32_t) > stride-key_offset || value_offset > stride ||
            static_cast<std::size_t>(value_size) > stride-value_offset) FurnitureInteractionUnavailable();
        for (const auto actor : children) {
            ValidateFurnitureLocalInterface(actor);
            const auto map = FurnitureInteractionField(Class(actor),{"InteractEntryMap","MapProperty",Offset("interactionMap.size")});
            const auto key = Read<Address>(map.definition+Offset("property.mapKey"));
            const auto value = Read<Address>(map.definition+Offset("property.mapValue"));
            const auto shape = [&](Address field,const char* kind,std::int32_t size) {
                return field && NameValue(Member<NativeName>(Member<Address>(field,"field.class"),"fieldClass.name")) == kind &&
                    Member<std::int32_t>(field,"property.arrayDim") == 1 && Member<std::int32_t>(field,"property.size") == size;
            };
            if (!shape(key,"IntProperty",sizeof(std::int32_t)) || !shape(value,"StructProperty",value_size) ||
                Member<Address>(value,"property.struct") != value_type) FurnitureInteractionUnavailable();
            const auto elements = FurnitureInteractionMapElements(actor+map.offset,map.size,stride);
            if (elements.empty()) continue;
            const auto seats = ReadFurnitureFairySeats(actor);
            std::unordered_set<std::int32_t> keys;
            for (const auto element : elements) {
                const auto index = Read<std::int32_t>(element+key_offset);
                if (!keys.insert(index).second) FurnitureInteractionUnavailable();
                const auto info = element+value_offset;
                if (Read<std::uint8_t>(info+type_field.offset) != 0) continue;
                if (index < 0) FurnitureInteractionUnavailable();
                const auto seat_index = Read<std::int32_t>(info+index_field.offset);
                const auto weak = Read<std::array<std::uint32_t,2>>(info+owner_field.offset);
                if (!weak[1]) FurnitureInteractionUnavailable();
                std::uint32_t serial{};
                const auto owner = ObjectAt(weak[0],serial);
                if (!owner || serial != weak[1] || !tracked.contains(owner)) FurnitureInteractionUnavailable();
                const auto seat = std::find_if(seats.begin(),seats.end(),[&](const auto& entry) { return entry.actor == owner; });
                if (seat == seats.end() || seat_index < 0 || static_cast<std::size_t>(seat_index) >= seat->entries.size() ||
                    std::count_if(seats.begin(),seats.end(),[&](const auto& entry) { return entry.actor == owner; }) != 1)
                    FurnitureInteractionUnavailable();
                const auto& entry = seat->entries[static_cast<std::size_t>(seat_index)];
                if (entry.seat_type != 0 || entry.interaction.index != index) FurnitureInteractionUnavailable();
                if (!entry.enabled || entry.interaction.disabled) continue;
                routes.push_back({actor,index,Path(actor),entry.client_address,entry.client_bits,entry.client_mask,entry.interaction.client_side_only,FurnitureRouteKind::seat});
            }
        }
        for (auto& route : routes) if (!route.client_only && initialize) {
            const auto value = route.client_mask == 255 ? std::uint8_t{1} : static_cast<std::uint8_t>(route.client_bits|route.client_mask);
            if (!core_.write_memory || core_.write_memory(core_.user,route.client_address,{&value,sizeof(value)}).code != 0)
                FurnitureInteractionUnavailable();
            route.client_only = true;
        }
        if (initialize) routes.erase(std::remove_if(routes.begin(),routes.end(),[](const auto& route) { return !route.client_only; }),routes.end());
        return routes;
    }
    void InitializeFurnitureClientSeats(LiveItem& item) {
        const auto root = FurnitureOwnedActor(item);
        if (HasFurnitureBed(item)) return;
        bool has_piano{},has_seats{};
        static_cast<void>(FurniturePianoInteractionRoutes(item,root,0,true,has_piano));
        if (!has_piano) static_cast<void>(FurnitureChildInteractionRoutes(item,root,true,has_seats));
    }
    std::vector<FurnitureFairySeat> ReadFurnitureFairySeats(Address actor) const {
                const auto fairy_entry = Find("/Script/HTGame.HTFairySeatEntry"),interact_entry = Find("/Script/HTGame.InteractEntry");
                if (!IsA(fairy_entry,"ScriptStruct") || !IsA(interact_entry,"ScriptStruct")) FurnitureInteractionUnavailable();
                const auto fairy_stride = Member<std::int32_t>(fairy_entry,"struct.size");
                const auto interact_stride = Member<std::int32_t>(interact_entry,"struct.size");
                if (fairy_stride <= 0 || interact_stride <= 0) FurnitureInteractionUnavailable();
                const auto check_inner = [&](const Field& array,const char* kind,std::size_t size,Address structure = 0) {
                    if (!array.definition) FurnitureInteractionUnavailable();
                    const auto inner = Read<Address>(array.definition+Offset("property.arrayInner"));
                    if (!inner || NameValue(Member<NativeName>(Member<Address>(inner,"field.class"),"fieldClass.name")) != kind ||
                        Member<std::int32_t>(inner,"property.arrayDim") != 1 ||
                        Member<std::int32_t>(inner,"property.size") != static_cast<std::int32_t>(size) ||
                        (structure && Member<Address>(inner,"property.struct") != structure)) FurnitureInteractionUnavailable();
                };
                const auto seats_field = FurnitureInteractionField(Class(actor),{"Seats","ArrayProperty",sizeof(NativeArray)});
                check_inner(seats_field,"ObjectProperty",sizeof(Address));
                const auto seats = Read<NativeArray>(actor+seats_field.offset);
                ValidateFurniturePODArray(seats);
                const auto enabled = FurnitureInteractionField(fairy_entry,{"bSeatEnable","BoolProperty",1});
                const auto seat_type = FurnitureInteractionField(fairy_entry,{"SeatType","EnumProperty|ByteProperty",1});
                const auto nested = FurnitureInteractionField(fairy_entry,{"InteractEntry","StructProperty",static_cast<std::size_t>(interact_stride),"InteractEntry"});
                if (Member<Address>(nested.definition,"property.struct") != interact_entry) FurnitureInteractionUnavailable();
                const auto index = FurnitureInteractionField(interact_entry,{"InteractIndex","IntProperty",sizeof(std::int32_t)});
                const auto client = FurnitureInteractionField(interact_entry,{"bClientSideOnly","BoolProperty",1});
                const auto disabled = FurnitureInteractionField(interact_entry,{"bIsDisabled","BoolProperty",1});
                std::vector<FurnitureFairySeat> observed;
                for (std::int32_t seat_index = 0; seat_index < seats.count; ++seat_index) {
                    const auto seat = Read<Address>(seats.data+static_cast<std::size_t>(seat_index)*sizeof(Address));
                    if (!IsA(seat,"HTFairySeat")) FurnitureInteractionUnavailable();
                    const auto field = FurnitureInteractionField(Class(seat),{"FairySeats","ArrayProperty",sizeof(NativeArray)});
                    check_inner(field,"StructProperty",static_cast<std::size_t>(fairy_stride),fairy_entry);
                    const auto entries = Read<NativeArray>(seat+field.offset);
                    ValidateFurniturePODArray(entries);
                    FurnitureFairySeat value{seat,{}};
                    for (std::int32_t entry_index = 0; entry_index < entries.count; ++entry_index) {
                        const auto entry = entries.data+static_cast<std::size_t>(entry_index)*static_cast<std::size_t>(fairy_stride);
                        const auto interaction = entry+nested.offset;
                        FurnitureFairyEntry item;
                        item.seat_type = Read<std::uint8_t>(entry+seat_type.offset);
                        item.enabled = (Read<std::uint8_t>(entry+enabled.offset+enabled.bool_byte)&enabled.bool_mask) != 0;
                        item.interaction.index = Read<std::int32_t>(interaction+index.offset);
                        item.client_address = interaction+client.offset+client.bool_byte;
                        item.client_bits = Read<std::uint8_t>(item.client_address); item.client_mask = client.bool_mask;
                        item.interaction.client_side_only = (item.client_bits&item.client_mask) != 0;
                        item.interaction.disabled = (Read<std::uint8_t>(interaction+disabled.offset+disabled.bool_byte)&disabled.bool_mask) != 0;
                        value.entries.push_back(item);
                    }
                    observed.push_back(std::move(value));
                }
                // Existing actor-owned arrays contain FText members. Only the
                // validated POD fields above are observed, with no ownership transfer.
                return observed;
    }
    nlohmann::json FurnitureFairySeats(const LiveItem& item) const {
        using Json = nlohmann::json;
        Json result = Json::array();
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            if (!IsA(actor,"HTOneInteractSittableActor")) continue;
            Json value{{"actor",Path(actor)}};
            try {
                auto seats = Json::array();
                for (const auto& seat : ReadFurnitureFairySeats(actor)) {
                    auto entries = Json::array();
                    for (const auto& entry : seat.entries)
                        entries.push_back({{"seat_type",entry.seat_type},{"enabled",entry.enabled},{"index",entry.interaction.index},
                            {"client_side_only",entry.interaction.client_side_only},{"disabled",entry.interaction.disabled}});
                    seats.push_back({{"actor",Path(seat.actor)},{"entries",std::move(entries)}});
                }
                value["seats"] = std::move(seats);
            } catch (const std::exception&) { value["unavailable"] = true; }
            result.push_back(std::move(value));
        }
        return result;
    }
    nlohmann::json FurnitureSmartObjects(const LiveItem& item,Address player) {
        using Json = nlohmann::json;
        const auto free_memory = profile_.Address("ue5.FMemory.Free");
        if (!free_memory) FurnitureInteractionUnavailable();
        Bind("/Script/Engine.Actor:K2_GetComponentsByClass",{{"ComponentClass","ClassProperty|ObjectProperty",sizeof(Address)},
            {"ReturnValue","ArrayProperty",sizeof(NativeArray)}});
        Bind("/Script/SmartObjectsModule.SmartObjectComponent:GetDefinition",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/SmartObjectsModule.SmartObjectComponent:IsBoundToSimulation",{{"ReturnValue","BoolProperty",1}});
        Bind("/Script/SmartObjectsModule.SmartObjectComponent:IsSmartObjectEnabled",{{"ReturnValue","BoolProperty",1}});
        Bind("/Script/HTGame.HTSmartObjectComponent:GetAllSlots",{{"OutSlots","ArrayProperty",sizeof(NativeArray)}});
        Bind("/Script/HTGame.HTSmartObjectComponent:GetSlotState",{{"SoltHandle","StructProperty",sizeof(FurnitureSlotHandle),"SmartObjectSlotHandle"},
            {"ReturnValue","EnumProperty|ByteProperty",1}});
        Bind("/Script/HTGame.HTSmartObjectComponent:GetSlotTransform",{{"SoltHandle","StructProperty",sizeof(FurnitureSlotHandle),"SmartObjectSlotHandle"},
            {"SlotTransformOut","StructProperty",sizeof(Transform),"Transform"},{"ReturnValue","BoolProperty",1}});
        Bind("/Script/HTGame.HTUtil:CanUseSmartObjectSlot",{{"WorldContextObject","ObjectProperty",sizeof(Address)},
            {"SlotHandleIn","StructProperty",sizeof(FurnitureSlotHandle),"SmartObjectSlotHandle"},{"ReturnValue","BoolProperty",1}});
        if (player) {
            Bind("/Script/HTGame.HTSmartObjectComponent:GetFreeSlot",{{"InPlayer","ObjectProperty",sizeof(Address)},
                {"ReturnValue","StructProperty",sizeof(FurnitureSlotHandle),"SmartObjectSlotHandle"}});
            Bind("/Script/SmartObjectsModule.SmartObjectBlueprintFunctionLibrary:IsValidSmartObjectSlotHandle",{
                {"Handle","StructProperty",sizeof(FurnitureSlotHandle),"SmartObjectSlotHandle"},{"ReturnValue","BoolProperty",1}});
        }
        Json result = Json::array();
        std::unordered_set<Address> visited;
        const auto root = Resolve(item.actor),utility = Require("/Script/HTGame.Default__HTUtil");
        const auto component_class = Require("/Script/SmartObjectsModule.SmartObjectComponent");
        for (const auto& owner : item.furniture_actors) {
            const auto actor = Resolve(owner.actor);
            if (!actor) continue;
            FurniturePODArray components{Call("/Script/Engine.Actor:K2_GetComponentsByClass",actor,[&](Parameters& p) {
                p.Put("ComponentClass",component_class);
            }).Get<NativeArray>("ReturnValue"),free_memory};
            ValidateFurniturePODArray(components.value);
            for (std::int32_t index = 0; index < components.value.count; ++index) {
                const auto component = Read<Address>(components.value.data+static_cast<std::size_t>(index)*sizeof(Address));
                if (!component || !visited.insert(component).second) continue;
                if (!IsA(component,"SmartObjectComponent")) FurnitureInteractionUnavailable();
                const auto definition = Call("/Script/SmartObjectsModule.SmartObjectComponent:GetDefinition",component).Get<Address>("ReturnValue");
                Json value{{"path",Path(component)},{"owner",Path(actor)},{"definition",definition ? Json(Path(definition)) : Json(nullptr)},
                    {"bound",Call("/Script/SmartObjectsModule.SmartObjectComponent:IsBoundToSimulation",component).Get<bool>("ReturnValue")},
                    {"enabled",Call("/Script/SmartObjectsModule.SmartObjectComponent:IsSmartObjectEnabled",component).Get<bool>("ReturnValue")}};
                if (IsA(component,"HTSmartObjectComponent")) {
                    FurniturePODArray slots{Call("/Script/HTGame.HTSmartObjectComponent:GetAllSlots",component).Get<NativeArray>("OutSlots"),free_memory};
                    ValidateFurniturePODArray(slots.value);
                    Json states = Json::array(); std::size_t free_slots{},claimed_slots{},occupied_slots{};
                    for (std::int32_t slot_index = 0; slot_index < slots.value.count; ++slot_index) {
                        const auto slot = Read<FurnitureSlotHandle>(slots.value.data+static_cast<std::size_t>(slot_index)*sizeof(FurnitureSlotHandle));
                        const auto state = Call("/Script/HTGame.HTSmartObjectComponent:GetSlotState",component,[&](Parameters& p) {
                            p.Put("SoltHandle",slot);
                        }).Get<std::uint8_t>("ReturnValue");
                        // ESmartObjectSlotState's native semantic values.
                        free_slots += state == 1; claimed_slots += state == 2; occupied_slots += state == 3;
                        Json slot_value{{"state",state},{"can_use",Call("/Script/HTGame.HTUtil:CanUseSmartObjectSlot",utility,[&](Parameters& p) {
                            p.Put("WorldContextObject",root); p.Put("SlotHandleIn",slot);
                        }).Get<bool>("ReturnValue")}};
                        const auto transform = Call("/Script/HTGame.HTSmartObjectComponent:GetSlotTransform",component,[&](Parameters& p) {
                            p.Put("SoltHandle",slot);
                        });
                        if (transform.Get<bool>("ReturnValue")) {
                            const auto world = transform.Get<Transform>("SlotTransformOut");
                            slot_value["position"] = world.translation;
                            slot_value["rotation"] = editor::Euler(world.rotation);
                        }
                        states.push_back(std::move(slot_value));
                    }
                    value["slots"] = std::move(states); value["free_slots"] = free_slots;
                    value["claimed_slots"] = claimed_slots; value["occupied_slots"] = occupied_slots;
                    if (player) {
                        const auto slot = Call("/Script/HTGame.HTSmartObjectComponent:GetFreeSlot",component,[&](Parameters& p) {
                            p.Put("InPlayer",player);
                        }).Get<FurnitureSlotHandle>("ReturnValue");
                        value["has_free_slot_for_player"] = Call("/Script/SmartObjectsModule.SmartObjectBlueprintFunctionLibrary:IsValidSmartObjectSlotHandle",
                            Require("/Script/SmartObjectsModule.Default__SmartObjectBlueprintFunctionLibrary"),[&](Parameters& p) {
                                p.Put("Handle",slot);
                            }).Get<bool>("ReturnValue");
                    }
                }
                result.push_back(std::move(value));
            }
        }
        return result;
    }
public:
    nlohmann::json FurnitureInfo(const LiveItem& item,Handle controller) {
        using Json = nlohmann::json;
        const auto actor = FurnitureOwnedActor(item);
        Bind("/Script/HTGame.HTFurnitureActor:GetItemId",{{"ReturnValue","NameProperty",sizeof(NativeName)}});
        Bind("/Script/HTGame.HTFurnitureActor:GetLayOutState",{{"ReturnValue","BoolProperty",1}});
        Json result{{"class",Path(Class(actor))},{"actor",Path(actor)},{"primary_mesh",Path(ObjectField(PrimaryComponent(item),"StaticMesh"))},
            {"visible_pose",ActorPose(item)},
            {"item_id",NameValue(Call("/Script/HTGame.HTFurnitureActor:GetItemId",actor).Get<NativeName>("ReturnValue"))},
            {"layout",Call("/Script/HTGame.HTFurnitureActor:GetLayOutState",actor).Get<bool>("ReturnValue")}};
        auto flags = Json::object(),unavailable = Json::array();
        for (const char* name : {"bCanShowInteract","bUseBPInteractEntries","bInteractOnlyFromBlueprint","bIsSilent","bInteractFinish"}) {
            try {
                const auto field = FurnitureInteractionField(Class(actor),{name,"BoolProperty",1});
                flags[name] = (Read<std::uint8_t>(actor+field.offset+field.bool_byte)&field.bool_mask) != 0;
            } catch (const std::exception&) { unavailable.push_back(name); }
        }
        try {
            const auto field = FurnitureInteractionField(Class(actor),{"InteractLimitAngle","FloatProperty",sizeof(float)});
            const auto value = Read<float>(actor+field.offset);
            if (!std::isfinite(value)) FurnitureInteractionUnavailable();
            flags["InteractLimitAngle"] = value;
        } catch (const std::exception&) { unavailable.push_back("InteractLimitAngle"); }
        result["interaction_state"] = std::move(flags);
        if (!unavailable.empty()) result["interaction_state_unavailable"] = std::move(unavailable);
        try {
            Bind("/Script/Engine.PrimitiveComponent:GetCollisionEnabled",{{"ReturnValue","EnumProperty|ByteProperty",1}});
            result["primary_collision"] = Call("/Script/Engine.PrimitiveComponent:GetCollisionEnabled",PrimaryComponent(item)).Get<std::uint8_t>("ReturnValue");
        } catch (const std::exception&) { result["primary_collision_unavailable"] = true; }
        try {
            if (const auto state = FurnitureLightOn(item)) result["light_on"] = *state;
        }
        catch (const std::exception&) { result["light_on_unavailable"] = true; }
        try {
            auto entries = Json::array();
            for (const auto& entry : FurnitureConfiguredEntries(actor,&result["entries_diagnostic"]))
                entries.push_back({{"index",entry.index},{"client_side_only",entry.client_side_only},{"disabled",entry.disabled}});
            result["entries"] = std::move(entries);
        } catch (const std::exception& error) { result["entries_unavailable"] = true; result["entries_error"] = error.what(); }
        const auto pc = Resolve(controller);
        Address player{};
        if (pc && IsA(pc,"HTPlayerController")) {
            Bind("/Script/HTGame.HTPlayerController:GetPlayerCharacter",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
            player = Call("/Script/HTGame.HTPlayerController:GetPlayerCharacter",pc).Get<Address>("ReturnValue");
            if (!IsA(player,"HTPlayerCharacter")) player = 0;
        }
        result["player_available"] = player != 0;
        result["fairy_seats"] = FurnitureFairySeats(item);
        if (player) {
            try {
                Bind("/Script/HTGame.HTPlayerCharacter:GetCharacterStateManagerComponent",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
                Bind("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",{{"InStateType","EnumProperty|ByteProperty",1},{"ReturnValue","BoolProperty",1}});
                const auto manager = Call("/Script/HTGame.HTPlayerCharacter:GetCharacterStateManagerComponent",player).Get<Address>("ReturnValue");
                if (!IsA(manager,"HTCharacterStateManagerComponent")) FurnitureInteractionUnavailable();
                result["interact_smart_object_state"] = Call("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",manager,[&](Parameters& p) {
                    p.Put("InStateType",FurnitureStates().smart_object);
                }).Get<bool>("ReturnValue");
                result["sitting_state"] = Call("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",manager,[&](Parameters& p) {
                    p.Put("InStateType",FurnitureStates().sitting);
                }).Get<bool>("ReturnValue");
            } catch (const std::exception&) { result["interact_smart_object_state_unavailable"] = true; result["sitting_state_unavailable"] = true; }
        }
        try {
            const auto free_memory = profile_.Address("ue5.FMemory.Free");
            if (!free_memory) FurnitureInteractionUnavailable();
            Bind("/Script/HTGame.HTUtil:GetSmartObjectSlotNum",{{"WorldContextObject","ObjectProperty",sizeof(Address)},
                {"SlotOwner","ObjectProperty",sizeof(Address)},{"AllSlotHandleOut","ArrayProperty",sizeof(NativeArray)}});
            for (const char* method : {"GetOwner","GetParentActor","GetAttachParentActor"})
                Bind(std::string("/Script/Engine.Actor:")+method,{{"ReturnValue","ObjectProperty",sizeof(Address)}});
            const auto utility = Require("/Script/HTGame.Default__HTUtil");
            auto actors = Json::array();
            for (const auto& state : item.furniture_actors) {
                const auto owned = Resolve(state.actor);
                if (!owned) continue;
                const auto link = [&](const char* method) -> Json {
                    const auto parent = Call(std::string("/Script/Engine.Actor:")+method,owned).Get<Address>("ReturnValue");
                    return parent ? Json(Path(parent)) : Json(nullptr);
                };
                Json value{{"actor",Path(owned)},{"class",Path(Class(owned))},{"owner",link("GetOwner")},
                    {"parent_actor",link("GetParentActor")},{"attach_parent_actor",link("GetAttachParentActor")}};
                try {
                    FurniturePODArray slots{Call("/Script/HTGame.HTUtil:GetSmartObjectSlotNum",utility,[&](Parameters& p) {
                        p.Put("WorldContextObject",actor); p.Put("SlotOwner",owned);
                    }).Get<NativeArray>("AllSlotHandleOut"),free_memory};
                    ValidateFurniturePODArray(slots.value);
                    value["slot_count"] = slots.value.count;
                    if (owned == actor) result["root_slot_count"] = slots.value.count;
                } catch (const std::exception&) {
                    value["slot_count_unavailable"] = true;
                    if (owned == actor) result["root_slot_count_unavailable"] = true;
                }
                actors.push_back(std::move(value));
            }
            result["owned_actors"] = std::move(actors);
        } catch (const std::exception&) { result["owned_actors_unavailable"] = true; result["root_slot_count_unavailable"] = true; }
        try { result["smart_objects"] = FurnitureSmartObjects(item,player); }
        catch (const std::exception& error) { result["smart_objects_unavailable"] = true; result["smart_objects_error"] = error.what(); }
        if (player) {
            Bind("/Script/HTGame.HTSittableActor:IsSitting",{{"InPlayerCharacter","ObjectProperty",sizeof(Address)},{"ReturnValue","BoolProperty",1}});
            auto seats = Json::array();
            for (const auto& owner : item.furniture_actors) if (const auto seat = Resolve(owner.actor); IsA(seat,"HTSittableActor"))
                seats.push_back({{"actor",Path(seat)},{"is_sitting",Call("/Script/HTGame.HTSittableActor:IsSitting",seat,[&](Parameters& p) {
                    p.Put("InPlayerCharacter",player);
                }).Get<bool>("ReturnValue")}});
            result["seats"] = std::move(seats);
        }
        return result;
    }
private:
    std::string FurnitureSeatIndexParameter() {
        const std::string path = "/Script/HTGame.HTSittableActor:IsSeatFree";
        auto property = Member<Address>(Require(path),"struct.propertyLink");
        std::string name;
        for (unsigned count = 0; property && count < 4096; ++count,property = Member<Address>(property,"property.next")) {
            if (NameValue(Member<NativeName>(Member<Address>(property,"field.class"),"fieldClass.name")) != "IntProperty") continue;
            if (!name.empty() || Member<std::int32_t>(property,"property.size") != sizeof(std::int32_t) ||
                Member<std::int32_t>(property,"property.arrayDim") != 1) FurnitureInteractionUnavailable();
            name = NameValue(Member<NativeName>(property,"field.name"));
        }
        if (property || name.empty()) FurnitureInteractionUnavailable();
        Bind(path,{{name.c_str(),"IntProperty",sizeof(std::int32_t)},{"ReturnValue","BoolProperty",1}});
        return name;
    }
    void DispatchFurnitureInteraction(const LiveItem& item,Handle controller,std::optional<std::int32_t> index) {
        const auto actor = FurnitureOwnedActor(item),pc = Resolve(controller);
        if (!pc || !IsA(pc,"HTPlayerController") || item.item.hidden || (index && *index < 0)) FurnitureInteractionUnavailable();
        Bind("/Script/HTGame.HTPlayerController:GetPlayerCharacter",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto player = Call("/Script/HTGame.HTPlayerController:GetPlayerCharacter",pc).Get<Address>("ReturnValue");
        if (!IsA(player,"HTPlayerCharacter")) FurnitureInteractionUnavailable();
        if (TryStandUpFurniture(item,actor,pc,player)) return;
        bool has_beds{};
        auto routes = FurnitureBedInteractionRoutes(item,actor,pc,player,has_beds);
        bool has_piano{};
        if (!has_beds) routes = FurniturePianoInteractionRoutes(item,actor,pc,true,has_piano);
        bool has_seats{};
        if (!has_beds && !has_piano) routes = FurnitureChildInteractionRoutes(item,actor,true,has_seats);
        if (!has_seats && !has_beds && !has_piano) {
            ValidateFurnitureLocalInterface(actor);
            std::unordered_set<std::int32_t> keys;
            for (const auto& entry : FurnitureConfiguredEntries(actor)) {
                if (!keys.insert(entry.index).second) FurnitureInteractionUnavailable();
                if (entry.index >= 0 && entry.client_side_only && !entry.disabled)
                    routes.push_back({actor,entry.index,Path(actor),0,0,0,true});
            }
        }
        routes.erase(std::remove_if(routes.begin(),routes.end(),[&](const auto& route) {
            return index && route.index != *index;
        }),routes.end());
        if (std::any_of(routes.begin(),routes.end(),[](const auto& route) { return route.kind == FurnitureRouteKind::seat; })) {
            const auto parameter = FurnitureSeatIndexParameter();
            routes.erase(std::remove_if(routes.begin(),routes.end(),[&](const auto& route) {
                return route.kind == FurnitureRouteKind::seat && !Call("/Script/HTGame.HTSittableActor:IsSeatFree",route.actor,[&](Parameters& p) {
                    p.Put(parameter.c_str(),route.index);
                }).Get<bool>("ReturnValue");
            }),routes.end());
        }
        if (routes.empty()) FurnitureInteractionUnavailable();
        std::sort(routes.begin(),routes.end(),[](const auto& left,const auto& right) {
            return left.index != right.index ? left.index < right.index : left.path < right.path;
        });
        const auto& route = routes.front();
        Bind("/Script/HTGame.HTPlayerController:TriggerInteract",{{"InteractActor","ObjectProperty",sizeof(Address)},
            {"InteractIndex","IntProperty",sizeof(std::int32_t)},{"bOnlyClientSide","BoolProperty",1}});
        Call("/Script/HTGame.HTPlayerController:TriggerInteract",pc,[&](Parameters& p) {
            p.Put("InteractActor",route.actor); p.Put("InteractIndex",route.index); p.Put("bOnlyClientSide",true);
        });
    }
public:
    void InteractFurniture(const LiveItem& item,Handle controller,std::int32_t index) { DispatchFurnitureInteraction(item,controller,index); }
    void InteractFurniture(const LiveItem& item,Handle controller) { DispatchFurnitureInteraction(item,controller,{}); }
