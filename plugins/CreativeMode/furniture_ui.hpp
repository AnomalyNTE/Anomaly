#pragma once
// Included inside Engine. These operations use the original active game widgets
// for an owned furniture object, without creating replacement interfaces/audio.
    std::vector<Address> FurnitureWidgets(Address controller,const char* type) {
        Bind("/Script/UMG.WidgetBlueprintLibrary:GetAllWidgetsOfClass",{{"WorldContextObject","ObjectProperty",sizeof(Address)},
            {"FoundWidgets","ArrayProperty",sizeof(NativeArray)},{"WidgetClass","ClassProperty|ObjectProperty",sizeof(Address)},
            {"TopLevelOnly","BoolProperty",1}});
        Bind("/Script/UMG.Widget:GetOwningPlayer",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/UMG.Widget:IsVisible",{{"ReturnValue","BoolProperty",1}});
        Bind("/Script/UMG.Widget:GetIsEnabled",{{"ReturnValue","BoolProperty",1}});
        const auto widget_class = Require(type),free_memory = profile_.Address("ue5.FMemory.Free");
        if (!free_memory) FurnitureInteractionUnavailable();
        FurniturePODArray widgets{Call("/Script/UMG.WidgetBlueprintLibrary:GetAllWidgetsOfClass",
            Require("/Script/UMG.Default__WidgetBlueprintLibrary"),[&](Parameters& p) {
                p.Put("WorldContextObject",controller); p.Put("WidgetClass",widget_class); p.Put("TopLevelOnly",false);
            }).Get<NativeArray>("FoundWidgets"),free_memory};
        ValidateFurniturePODArray(widgets.value);
        std::vector<Address> result;
        for (std::int32_t index = 0; index < widgets.value.count; ++index) {
            const auto widget = Read<Address>(widgets.value.data+static_cast<std::size_t>(index)*sizeof(Address));
            if (!IsA(widget,"UserWidget")) FurnitureInteractionUnavailable();
            if (Call("/Script/UMG.Widget:GetOwningPlayer",widget).Get<Address>("ReturnValue") == controller)
                result.push_back(widget);
        }
        return result;
    }
    bool FurnitureWidgetActive(Address widget) {
        if (!Call("/Script/UMG.Widget:IsVisible",widget).Get<bool>("ReturnValue")) return false;
        Bind("/Script/CommonUI.CommonActivatableWidget:IsActivated",{{"ReturnValue","BoolProperty",1}});
        return Call("/Script/CommonUI.CommonActivatableWidget:IsActivated",widget).Get<bool>("ReturnValue");
    }
    Address OwnedFurniturePiano(const LiveItem& item,Address controller) const {
        const auto current = ObjectField(controller,"CurPianoActor");
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            if (actor && actor == current && IsA(actor,"HTPianoActor")) return actor;
        }
        return 0;
    }
    std::optional<bool> FurnitureStateActive(Address controller,std::uint8_t state) {
        Bind("/Script/HTGame.HTPlayerController:GetPlayerCharacter",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/HTGame.HTPlayerCharacter:GetCharacterStateManagerComponent",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",{{"InStateType","EnumProperty|ByteProperty",1},{"ReturnValue","BoolProperty",1}});
        const auto player = Call("/Script/HTGame.HTPlayerController:GetPlayerCharacter",controller).Get<Address>("ReturnValue");
        if (!IsA(player,"HTPlayerCharacter")) return {};
        const auto manager = Call("/Script/HTGame.HTPlayerCharacter:GetCharacterStateManagerComponent",player).Get<Address>("ReturnValue");
        if (!IsA(manager,"HTCharacterStateManagerComponent")) return {};
        return Call("/Script/HTGame.HTCharacterStateManagerComponent:IsInState",manager,[&](Parameters& p) {
            p.Put("InStateType",state);
        }).Get<bool>("ReturnValue");
    }
    bool FurnitureWidgetWithin(Address widget,const std::vector<Address>& roots) const {
        for (unsigned depth = 0; widget && depth < 64; ++depth,widget = Member<Address>(widget,"object.outer"))
            if (std::find(roots.begin(),roots.end(),widget) != roots.end()) return true;
        return false;
    }
    bool FurnitureWidgetShown(Address widget,const std::vector<Address>& roots) {
        Bind("/Script/UMG.Widget:GetParent",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        Bind("/Script/UMG.WidgetSwitcher:GetActiveWidget",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        for (unsigned depth = 0; widget && depth < 64; ++depth) {
            if (!Call("/Script/UMG.Widget:IsVisible",widget).Get<bool>("ReturnValue")) return false;
            if (std::find(roots.begin(),roots.end(),widget) != roots.end()) return true;
            const auto parent = Call("/Script/UMG.Widget:GetParent",widget).Get<Address>("ReturnValue");
            if (parent) {
                if (IsA(parent,"WidgetSwitcher") &&
                    Call("/Script/UMG.WidgetSwitcher:GetActiveWidget",parent).Get<Address>("ReturnValue") != widget) return false;
                widget = parent;
            } else {
                auto owner = Member<Address>(widget,"object.outer");
                for (unsigned nesting = 0; owner && nesting < 64 && !IsA(owner,"UserWidget"); ++nesting)
                    owner = Member<Address>(owner,"object.outer");
                widget = owner;
            }
        }
        return false;
    }
public:
    nlohmann::json FurnitureGameUI(const LiveItem& item,Handle controller) {
        using Json = nlohmann::json;
        static_cast<void>(FurnitureOwnedActor(item));
        const auto pc = Resolve(controller);
        if (!IsA(pc,"HTPlayerController")) return {{"status","unknown"},{"reason","player_unavailable"},
            {"widgets",Json::array()},{"beds",Json::array()},{"piano_buttons",Json::array()},
            {"sleeping_state",nullptr},{"current_piano_owned",false}};
        auto widgets = Json::array(),buttons = Json::array(),beds = Json::array();
        bool has_piano{},has_bed{};
        for (const auto& state : item.furniture_actors) {
            const auto actor = Resolve(state.actor);
            has_piano |= IsA(actor,"HTPianoActor");
            if (IsA(actor,"HTBedActor")) {
                has_bed = true;
                const auto field = FurnitureInteractionField(Class(actor),{"bIsSleeping","BoolProperty",1});
                beds.push_back({{"actor",Path(actor)},{"sleeping",(Read<std::uint8_t>(actor+field.offset+field.bool_byte)&field.bool_mask) != 0}});
            }
        }
        std::vector<Address> active_pianos;
        for (const auto& [enabled,type,kind] : {std::tuple{has_bed,"/Script/HTGame.HTUI_SleepCharacterList","sleep"},
            std::tuple{has_piano,"/Script/HTGame.HTUI_PianoPlayMain","piano"}}) if (enabled)
            for (const auto widget : FurnitureWidgets(pc,type)) {
                const bool active = FurnitureWidgetActive(widget);
                widgets.push_back({{"kind",kind},{"path",Path(widget)},{"class",Path(Class(widget))},{"active",active}});
                if (std::string_view(kind) == "piano" && active) active_pianos.push_back(widget);
            }
        const bool current_piano = has_piano && OwnedFurniturePiano(item,pc) != 0;
        if (current_piano && !active_pianos.empty()) for (const auto button : FurnitureWidgets(pc,"/Script/HTGame.HTUI_PianoButton")) {
            if (!FurnitureWidgetWithin(button,active_pianos) || !FurnitureWidgetShown(button,active_pianos)) continue;
            const auto type = Class(button);
            const auto instrument = FurnitureInteractionField(type,{"InstrumentType","EnumProperty|ByteProperty",1});
            const auto slot = FurnitureInteractionField(type,{"PianoType","EnumProperty|ByteProperty",1});
            const auto scale = FurnitureInteractionField(type,{"PianoScaleType","EnumProperty|ByteProperty",1});
            buttons.push_back({{"path",Path(button)},{"instrument",Read<std::uint8_t>(button+instrument.offset)},
                {"slot",Read<std::uint8_t>(button+slot.offset)},{"scale",Read<std::uint8_t>(button+scale.offset)},
                {"enabled",Call("/Script/UMG.Widget:GetIsEnabled",button).Get<bool>("ReturnValue")}});
        }
        const auto sleeping = FurnitureStateActive(pc,FurnitureStates().sleep);
        Json result{{"widgets",std::move(widgets)},{"beds",std::move(beds)},{"sleeping_state",sleeping ? Json(*sleeping) : Json(nullptr)},
            {"status",sleeping ? "observed" : "unknown"},
            {"current_piano_owned",current_piano},{"piano_buttons",std::move(buttons)}};
        if (!sleeping) result["reason"] = "player_unavailable";
        return result;
    }
    void FurnitureCloseUI(const LiveItem& item,Handle controller,std::string_view kind) {
        const auto info = FurnitureGameUI(item,controller);
        const auto pc = Resolve(controller);
        if (!info.at("sleeping_state").is_boolean()) FurnitureInteractionUnavailable();
        if (kind == "piano") { if (!info.at("current_piano_owned").get<bool>()) FurnitureInteractionUnavailable(); }
        else if (kind == "sleep") {
            if (!info.at("sleeping_state").get<bool>() || !std::any_of(info.at("beds").begin(),info.at("beds").end(),
                [](const auto& bed) { return bed.at("sleeping").template get<bool>(); })) FurnitureInteractionUnavailable();
        } else FurnitureInteractionUnavailable();
        const char* type = kind == "piano" ? "/Script/HTGame.HTUI_PianoPlayMain" : "/Script/HTGame.HTUI_SleepCharacterList";
        const auto widgets = FurnitureWidgets(pc,type);
        std::vector<Address> active;
        for (const auto widget : widgets) if (FurnitureWidgetActive(widget)) active.push_back(widget);
        if (active.size() != 1) FurnitureInteractionUnavailable();
        Bind("/Script/HTGame.HTUIBase:CloseWithAnimation",{});
        Call("/Script/HTGame.HTUIBase:CloseWithAnimation",active.front());
    }
    void FurniturePianoKey(const LiveItem& item,Handle controller,std::uint8_t slot,std::uint8_t scale,bool pressed) {
        const auto root = FurnitureOwnedActor(item),pc = Resolve(controller);
        if (!IsA(pc,"HTPlayerController")) FurnitureInteractionUnavailable();
        const auto piano = OwnedFurniturePiano(item,pc);
        if (!piano) FurnitureInteractionUnavailable();
        ValidateFurnitureLocalInterface(root); ValidateFurnitureLocalInterface(piano);
        const auto role = FurnitureInteractionField(Class(piano),{"Role","EnumProperty|ByteProperty",1});
        if (Read<std::uint8_t>(piano+role.offset) != 3) FurnitureInteractionUnavailable();
        RequireOfflineFurniturePlayer(pc);
        std::vector<Address> roots;
        for (const auto widget : FurnitureWidgets(pc,"/Script/HTGame.HTUI_PianoPlayMain"))
            if (FurnitureWidgetActive(widget)) roots.push_back(widget);
        if (roots.size() != 1) FurnitureInteractionUnavailable();
        std::vector<Address> buttons;
        for (const auto button : FurnitureWidgets(pc,"/Script/HTGame.HTUI_PianoButton")) {
            if (!FurnitureWidgetWithin(button,roots) || !FurnitureWidgetShown(button,roots)) continue;
            const auto type = Class(button);
            const auto instrument = FurnitureInteractionField(type,{"InstrumentType","EnumProperty|ByteProperty",1});
            const auto note = FurnitureInteractionField(type,{"PianoType","EnumProperty|ByteProperty",1});
            const auto octave = FurnitureInteractionField(type,{"PianoScaleType","EnumProperty|ByteProperty",1});
            // EPianoButtonInstrumentType::Piano is the original piano input path.
            if (Read<std::uint8_t>(button+instrument.offset) != 0 || Read<std::uint8_t>(button+note.offset) != slot ||
                Read<std::uint8_t>(button+octave.offset) != scale) continue;
            if (pressed && !Call("/Script/UMG.Widget:GetIsEnabled",button).Get<bool>("ReturnValue")) continue;
            buttons.push_back(button);
        }
        if (buttons.size() != 1) FurnitureInteractionUnavailable();
        const char* method = pressed ? "/Script/HTGame.HTUI_Button:Extern_OnPressed" : "/Script/HTGame.HTUI_Button:Extern_OnReleased";
        Bind(method,{}); Call(method,buttons.front());
    }
