#pragma once
#include "model.hpp"
#include <string>
#include <string_view>

namespace creative_mode {
// These are game asset identifiers. The same mesh can appear as a child of a
// table or in different furniture styles. Use one matching blueprint per
// primary mesh, never a match on the display name or a partial package path.
inline std::string DefaultFurnitureClass(std::string_view mesh) {
    struct Binding { std::string_view mesh; std::string_view name; };
    static constexpr Binding bindings[]{
        {"/Game/Environment/Building/Interior/PerfumerHome/Mesh/SM_PianoA_01.SM_PianoA_01","piano1"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_TV_ON.SM_Apartment_TV_ON","TV"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_Bed_01.SM_Apartment_Bed_01","bed1"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_light06.SM_Apartment_light06","deng"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_LargeLevelingApartment_Sofa02.SM_LargeLevelingApartment_Sofa02","yizi1"},
        {"/Game/Environment/Building/Interior/PerfumerHome/Mesh/SM_PerfumerHouser_Sofa_01.SM_PerfumerHouser_Sofa_01","yizi5"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_chair02.SM_Apartment_chair02","yizi6"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_chair04.SM_Apartment_chair04","yizi10"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_LargeLevelingApartment_Sofa03.SM_LargeLevelingApartment_Sofa03","yizi12"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_chair06.SM_Apartment_chair06","yizi14"},
        {"/Game/Environment/Building/Interior/PerfumerHome/Mesh/SM_PianoStoolA_01.SM_PianoStoolA_01","yizi16"},
        {"/Game/Environment/Building/Interior/GamerApartment/Meshes/SM_Apartment_chair01.SM_Apartment_chair01","yizi17"},
        {"/Game/Environment/Building/Interior/LoftApartment/Meshes/SM_LoftApartment_Chair_02.SM_LoftApartment_Chair_02","yizi18"},
        {"/Game/Environment/Building/Interior/LoftApartment/Meshes/SM_LoftApartment_Chair_01.SM_LoftApartment_Chair_01","yizi19"},
        {"/Game/Environment/Building/Interior/LoftApartment/Meshes/SM_LoftApartment_Sofa_01.SM_LoftApartment_Sofa_01","yizi20"},
        {"/Game/Environment/Building/Interior/PerfumerHome/Mesh/SM_PerfumerHouser_Sofa_03.SM_PerfumerHouser_Sofa_03","yizi21"},
        {"/Game/Environment/Building/Interior/PerfumerHome/Mesh/SM_PerfumerHouser_Sofa_02.SM_PerfumerHouser_Sofa_02","yizi22"},
        {"/Game/Environment/Building/Interior/HilltopVillas/Meshes/SM_HilltopVillas_Sofa_01.SM_HilltopVillas_Sofa_01","yizi23"},
        {"/Game/Environment/Props/Seat/SM_Parasol_Chair_02.SM_Parasol_Chair_02","yizi28"},
        {"/Game/Environment/Building/Interior/HilltopVillas/Meshes/SM_HilltopVillas_Chair_03.SM_HilltopVillas_Chair_03","yizi29"},
        {"/Game/BP_RTX/AIUE_V02_003/Meshes/furniture/furniture_Armchair_002_v1_0.furniture_Armchair_002_v1_0","yizi30"},
        {"/Game/Environment/Building/Interior/Interior_Office/ModernStyle/Furniture/SM_Office_Chair_01.SM_Office_Chair_01","yizi31"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_LargeLevelingApartment_Chair01.SM_LargeLevelingApartment_Chair01","yizi32"},
        {"/Game/Environment/Building/Interior/Interior_Office/ModernStyle/Furniture/SM_Sofa_01.SM_Sofa_01","yizi33"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_Lazysofa_01.SM_Lazysofa_01","yizi34"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_LargeLevelingApartment_Chair02.SM_LargeLevelingApartment_Chair02","yizi35"},
        {"/Game/Environment/Building/Interior/Interior_Office/OldStyle/Furniture/SM_Sofa.SM_Sofa","yizi38"},
        {"/Game/Environment/Building/Interior/LargeApartment/LargeLevelingApartment_Meshes/SM_LargeLevelingApartment_Sofa01.SM_LargeLevelingApartment_Sofa01","yizi39"},
    };
    for (const auto& binding : bindings) {
        if (mesh != binding.mesh) continue;
        const auto name = "BP_FurnitureActorBase_" + std::string(binding.name);
        return "/Game/Blueprints/Level/World/Common/Room/" + name + "." + name + "_C";
    }
    return {};
}

// A missing class fills gaps in existing arrangements. Only an explicit
// request may replace a saved class or clear it with an empty string.
inline std::optional<Item> FurnitureReplacement(const Item& current, const std::optional<std::string>& requested,
                                                const std::string& asset, std::optional<bool> collision) {
    if (current.terrain) return {};
    if (!requested && !current.furniture_class.empty()) return {};
    const auto binding = requested ? *requested : DefaultFurnitureClass(current.asset);
    if (!requested && binding.empty()) return {};
    const bool change_mesh = !asset.empty() && asset != current.asset;
    if (!change_mesh && binding == current.furniture_class && collision.value_or(current.collision) == current.collision)
        return {};
    auto next = current;
    if (change_mesh) {
        next.asset = asset;
        next.source_lights.clear();
        next.source_mesh.reset();
    }
    next.furniture_class = binding;
    next.collision = collision.value_or(current.collision);
    return next;
}
} // namespace creative_mode
