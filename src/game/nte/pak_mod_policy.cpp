#include "anomaly/pak_mod_policy.hpp"
namespace anomaly {
namespace {
abc::ue5::PakModCatalogPolicy BuildPolicy() {
    using namespace abc::ue5;
    PakModCatalogPolicy result;
    result.settings_mutex_prefix = L"Local\\Anomaly.PakSettings.";
    result.settings = {true, true};
    result.layout.folders = {"paks",      "content",  "ht",   "windowsnoeditor", "logicmods",
                             "paks_mods", "binaries", "data", "config"};
    result.layout.shipped_files = {"mod.json", "anomaly-source.json", "mod-notes.json"};
    result.container_format.extension = ".anomod";
    result.container_format.magic = {'A', 'N', 'O', 'M', 'O', 'D', 1, 0};
    result.container_format.error_label = "Anomaly";
    result.container_format.key_steps = {
        {2, 0x03169609c74121e9ull, 0x086c9dc9059b3a6aull, 13, 29, ModContainerSeedMix::XorTail},
        {0, 0xe486e80d136b5a3aull, 0x8903720837cadf63ull, 17, 7, ModContainerSeedMix::XorTail},
        {3, 0xf0a5aade9fca271aull, 0x389bfca5f951f35bull, 43, 40, ModContainerSeedMix::XorTail},
        {1, 0xb854c1691706b296ull, 0x26aeef0c4aabb6c3ull, 31, 18, ModContainerSeedMix::XorTail},
        {1, 0x31f40c6f025fe2d4ull, 0x5c23295431208db3ull, 13, 19,
         ModContainerSeedMix::ByteSwapAddTail},
        {3, 0xc4093a0ec3815283ull, 0xe5c171c43fbacb5eull, 17, 41,
         ModContainerSeedMix::ByteSwapAddTail},
        {0, 0x4232bc4c90b147ccull, 0xb46df717018837b3ull, 31, 8,
         ModContainerSeedMix::ByteSwapAddTail},
        {2, 0x1ecae4e37934912aull, 0x6560fee18e004072ull, 43, 30,
         ModContainerSeedMix::ByteSwapAddTail}};
    result.container_format.key_finish = {{0, 0xf953fb31ba378ea0ull, 0x61c312fddf2dfeabull, 13},
                                          {2, 0x523b4b77b72cb589ull, 0x57c5c85396c15509ull, 17},
                                          {1, 0xca4fe305f3202803ull, 0x49f55048116ea691ull, 43},
                                          {3, 0x88ff9f585cd7b24dull, 0x5a574d8cfb39e59cull, 31}};
    result.content_roots = {{"/ht/content/", "/game/"}};
    result.relative_roots = {{"characters/player/", "/game/characters/player/"}};
    result.token_rules = {
        {"vehicle_", "Vehicle_", 6, "/_.", {"/carbody/", "/blueprints/vehicle/"}, ".uasset",
         [](std::string_view path, std::string_view digits) {
             if (path.find("/carbody/") != std::string_view::npos) return false;
             // A first-person camera preset shares the blueprint directory with the model.
             path.remove_suffix(std::string_view(".uasset").size());
             if (!path.ends_with(digits)) return false;
             path.remove_suffix(digits.size());
             return path.ends_with("/da_firstpersonvehiclepreset_v");
         }}};
    result.ownership_rules = {
        {"/game/characters/player/", "Player_", 6, true, "player_", "_skin.uasset"},
        {"/game/characters/pendant_", "Pendant_", 6, false, {}, {}}};
    result.restricted_substrings = {"tank", "panzer"};
    result.restricted_tokens = {"vehicle_045"};
    result.name_families = ProductModGroupFamilies();
    return result;
}
const auto g_policy = BuildPolicy();
} // namespace
std::vector<abc::ue5::ModGroupFamily> ProductModGroupFamilies() {
    return {{"Player_", "Character ", "角色 "},
            {"Vehicle_", "Vehicle ", "车辆 "},
            {"Pendant_", "Pendant ", "挂件 "}};
}
const abc::ue5::PakModCatalogPolicy &ProductPakModPolicy() {
    return g_policy;
}
} // namespace anomaly
