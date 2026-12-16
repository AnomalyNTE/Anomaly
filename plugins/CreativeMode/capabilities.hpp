#pragma once
#include "model.hpp"
namespace creative_mode {
// Classify observed component configuration, not rendered illumination or materials.
inline nlohmann::json LightingCapabilities(const nlohmann::json& observation,std::size_t expected,bool hidden) {
    using Json = nlohmann::json;
    Json components = Json::array(); std::size_t active{},unknown{};
    for (const auto& light : observation.at("lights")) {
        Json value{{"status","unknown"},{"reasons",Json::array()}};
        if (light.contains("light_type")) value["type"] = light.at("light_type");
        const auto props = light.find("properties");
        if (props == light.end() || !props->is_object()) { ++unknown; components.push_back(std::move(value)); continue; }
        const auto& p = *props; bool complete = true;
        const auto flag = [&](const char* name,bool wanted,const char* reason) {
            if (!p.contains(name) || !p.at(name).is_boolean()) complete = false;
            else { value[name] = p.at(name); if (p.at(name).get<bool>() != wanted) value["reasons"].push_back(reason); }
        };
        flag("bVisible",true,"not_visible"); flag("bHiddenInGame",false,"hidden_in_game"); flag("bAffectsWorld",true,"does_not_affect_world");
        for (const auto& [name,reason] : {std::pair{"Intensity","zero_intensity"},std::pair{"AttenuationRadius","zero_radius"}}) {
            if (!p.contains(name) || !p.at(name).is_number() || !std::isfinite(p.at(name).get<double>())) complete = false;
            else { value[name] = p.at(name); if (p.at(name).get<double>() <= 0) value["reasons"].push_back(reason); }
        }
        if (hidden) value["reasons"].push_back("object_hidden");
        const auto channels = p.find("LightingChannels"); bool any_channel{},channels_complete = true;
        if (channels == p.end() || !channels->is_object()) complete = false;
        else {
            value["channels"] = *channels;
            for (const char* key : {"bChannel0","bChannel1","bChannel2"}) {
                if (!channels->contains(key) || !channels->at(key).is_boolean()) channels_complete = complete = false;
                else any_channel |= channels->at(key).get<bool>();
            }
            if (channels_complete && !any_channel) value["reasons"].push_back("no_lighting_channel");
        }
        for (const char* key : {"IntensityUnits","LightColor","CastShadows","MaxDrawDistance","InnerConeAngle","OuterConeAngle"})
            if (p.contains(key)) value[key] = p.at(key);
        if (!value["reasons"].empty()) value["status"] = "inactive";
        else if (complete) { value["status"] = "configured_active"; ++active; }
        else ++unknown;
        components.push_back(std::move(value));
    }
    const auto observed = components.size(),missing = expected > observed ? expected-observed : 0;
    return {{"status",active ? (missing || active < observed ? "partially_active" : "configured_active") : missing || unknown ? "unknown" : observed ? "inactive" : "no_tracked_light_component"},
        {"expected_components",expected},{"observed_components",observed},{"missing_components",missing},{"active_components",active},
        {"components",std::move(components)},{"basis","runtime_configuration"},{"material_emission","not_inspected"}};
}
}
