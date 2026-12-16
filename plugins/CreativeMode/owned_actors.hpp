#pragma once
#include "engine.hpp"

namespace creative_mode {
inline void AppendIgnoredItemActors(Engine& engine,const LiveItem& item,std::vector<Address>& ignored) {
    const auto append = [&](Handle handle) { if (const auto actor = engine.Resolve(handle)) ignored.push_back(actor); };
    append(item.actor);
    append(item.light_actor);
    for (const auto& child : item.furniture_actors) append(child.actor);
    for (const auto& light : item.source_light_actors) append(light.actor);
}
}
