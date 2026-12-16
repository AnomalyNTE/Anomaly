#pragma once
// Included inside Engine. Inspection never initializes entries or performs an interaction.
    nlohmann::json FurnitureCapabilities(const LiveItem& item,Handle controller) {
        using Json = nlohmann::json;
        Json result{{"status","unknown"},{"actions",Json::array()},{"readiness","not_verified"},
            {"native_conditions_unchecked",Json::array({"distance","angle","movement","state_transition"})}};
        if (item.item.furniture_class.empty()) { result["status"] = "unbound"; return result; }
        const auto root = FurnitureOwnedActor(item),pc = Resolve(controller);
        if (!IsA(pc,"HTPlayerController")) { result["reason"] = "player_unavailable"; return result; }
        Bind("/Script/HTGame.HTPlayerController:GetPlayerCharacter",{{"ReturnValue","ObjectProperty",sizeof(Address)}});
        const auto player = Call("/Script/HTGame.HTPlayerController:GetPlayerCharacter",pc).Get<Address>("ReturnValue");
        if (!IsA(player,"HTPlayerCharacter")) { result["reason"] = "player_unavailable"; return result; }
        Bind("/Script/HTGame.HTSittableActor:IsSitting",{{"InPlayerCharacter","ObjectProperty",sizeof(Address)},{"ReturnValue","BoolProperty",1}});
        for (const auto& owned : item.furniture_actors) {
            const auto actor = Resolve(owned.actor);
            if (IsA(actor,"HTSittableActor") && Call("/Script/HTGame.HTSittableActor:IsSitting",actor,[&](Parameters& p) {
                p.Put("InPlayerCharacter",player);
            }).Get<bool>("ReturnValue")) {
                result["actions"].push_back({{"kind","stand_up"},{"availability",item.item.hidden ? "blocked" : "conditional"}});
            }
        }
        bool has_beds{},has_piano{},has_seats{};
        auto routes = FurnitureBedInteractionRoutes(item,root,pc,player,has_beds);
        if (!has_beds) routes = FurniturePianoInteractionRoutes(item,root,pc,false,has_piano);
        if (!has_beds && !has_piano) routes = FurnitureChildInteractionRoutes(item,root,false,has_seats);
        if (!has_beds && !has_piano && !has_seats) {
            ValidateFurnitureLocalInterface(root);
            for (const auto& entry : FurnitureConfiguredEntries(root)) if (entry.index >= 0 && entry.client_side_only && !entry.disabled)
                routes.push_back({root,entry.index,Path(root),0,0,0,true});
        }
        std::string parameter;
        for (const auto& route : routes) {
            const bool seat = route.kind == FurnitureRouteKind::seat;
            bool free = true;
            if (seat) {
                if (parameter.empty()) parameter = FurnitureSeatIndexParameter();
                free = Call("/Script/HTGame.HTSittableActor:IsSeatFree",route.actor,[&](Parameters& p) {
                    p.Put(parameter.c_str(),route.index);
                }).Get<bool>("ReturnValue");
            }
            Json action{{"kind",has_beds ? "rest" : has_piano ? "play_piano" : seat ? "sit" : "interact"},
                {"index",route.index},{"availability",item.item.hidden || !free ? "blocked" : "conditional"},
                {"requires_client_initialization",!route.client_only}};
            if (item.item.hidden) action["reason"] = "hidden";
            else if (!free) action["reason"] = "occupied";
            result["actions"].push_back(std::move(action));
        }
        if (has_beds && routes.empty()) {
            // A sleeping bed/state gate is temporary; it does not erase its capability.
            result["status"] = "unavailable"; result["reason"] = "sleep_or_state_gate";
        } else result["status"] = result["actions"].empty() ? "no_supported_route" : "supported";
        result["readiness"] = item.item.hidden ? "blocked" : "conditional";
        return result;
    }
