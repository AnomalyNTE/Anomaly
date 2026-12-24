#pragma once
#include "engine.hpp"
#include <unordered_set>

namespace creative_mode {
inline void AppendIgnoredItemActors(Engine& engine,const LiveItem& item,std::vector<Address>& ignored) {
    const auto append = [&](Handle handle) { if (const auto actor = engine.Resolve(handle)) ignored.push_back(actor); };
    if (!item.ism_managed) append(item.actor);
    append(item.light_actor);
    for (const auto& child : item.furniture_actors) append(child.actor);
    for (const auto& light : item.source_light_actors) append(light.actor);
}

// Ground traces ignore only the containers represented by the selection.
struct GroundTraceIgnore {
    Engine& engine;
    std::vector<Address>& ignored;
    std::unordered_set<std::uint64_t> containers;
    void operator()(const LiveItem& item) {
        if (!item.ism_managed) return AppendIgnoredItemActors(engine,item,ignored);
        if (item.actor.id && containers.insert(item.actor.id).second)
            if (const auto actor = engine.Resolve(item.actor)) ignored.push_back(actor);
    }
};
}
