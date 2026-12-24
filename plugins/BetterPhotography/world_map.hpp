#pragma once
#include "photo_plan.hpp"
#include <anomaly/plugin_world_map.hpp>

namespace better_photography {
// Only the two endpoints cross from Render to Game. Resolve both against the
// same visible map on release, with no dependency on the Better Map plugin.
class WorldMap {
public:
    using Point=anomaly::plugins::nte::MapProjection::Point;
    bool Initialize(const AnomalyHostApiV1* host) {
        const anomaly::sdk::Host services(host);
        engine_.core=services.QuerySized<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID);
        engine_.names=services.QuerySized<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID);
        engine_.objects=services.QuerySized<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID);
        engine_.events=services.QuerySized<AnomalyUe5ProcessEventServiceV1>(ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
        if(!engine_.events || !engine_.events->invoke) return false;
        auto profile=anomaly::sdk::LoadProfile(services,"map.profile.json",{"nte","HTGame.exe",".text","nte-world-map-v1"});
        if(!profile) return false;
        try {
            if(!engine_.ResolveProfile(host,profile.value())) return false;
            projection_.Resolve(services,engine_,profile.value());
            return projection_.Available();
        } catch(const std::exception&) { return false; }
    }
    enum class Result { Selected,Unavailable,NotOpen,Invalid };
    Result Select(const AnomalyNtePlayerServiceV1& player,const Point& a,const Point& b,PhotoSettings& settings) {
        if(!projection_.Bind(engine_) || !projection_.FindMapAvailable(false)) return Result::Unavailable;
        AnomalyGenerationHandleV1 pawn{},controller{};
        if(player.get_object_handles(player.user,&pawn,&controller).code) return Result::NotOpen;
        const auto actor=engine_.Resolve(pawn);
        const auto map=projection_.FindMap(engine_,engine_.Resolve(controller),false);
        if(!actor || !map.widget || !projection_.MainMap(engine_,map.widget)) return Result::NotOpen;
        anomaly::plugins::ue5::Ref subsystem;
        if(!projection_.GetSubsystem(engine_,actor,subsystem) || !engine_.IsA(subsystem,"HTMiniMapSubsystem"))
            return Result::Unavailable;
        Vector first{},last{};
        if(!projection_.MapCoordinates(engine_,map.container,map.widget,subsystem,a,first) ||
           !projection_.MapCoordinates(engine_,map.container,map.widget,subsystem,b,last) ||
           !FrameMap(settings,first,last)) return Result::Invalid;
        return Result::Selected;
    }
private:
    anomaly::plugins::ue5::Engine engine_;
    anomaly::plugins::nte::MapProjection projection_;
};
}
