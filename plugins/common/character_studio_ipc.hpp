#pragma once

#include "character_ipc.hpp"

namespace anomaly::plugins::character_ipc {

// Spawns run asynchronously. Poll kSpawnResult with the returned receipt.
// Placement and cleanup have empty replies.
struct StudioModelQuery {
    std::uint64_t after_id{}; // Start at 0, continue with the returned id.
};
struct StudioModel {
    std::uint64_t generation{}; // CharacterStudio's IPC provider generation.
    std::uint64_t id{};
    std::array<double, 3> position_cm{};
    double yaw_degrees{};
    std::array<char, 192> label{}; // NUL-terminated UTF-8; empty if oversized.
};
struct StudioPlacement {
    std::uint64_t generation{}; // CharacterStudio's IPC provider generation.
    std::uint64_t id{};
    std::array<double, 3> position_cm{};
    double yaw_degrees{};
};
// Character codes survive reloads. Actor handles and spawn receipts do not.
using CharacterCode = std::array<char, 64>;
struct CatalogEntry {
    CharacterCode code{};
    std::array<char, 128> name{};
};
struct CatalogPage {
    std::uint64_t generation{};
    std::uint32_t count{}, more{};
    std::array<CatalogEntry, 8> entries{};
};
struct SpawnRequest {
    std::uint64_t generation{};
    CharacterCode code{};
};
struct SpawnReceipt {
    std::uint64_t generation{}, request{};
};
struct ModelRef {
    std::uint64_t generation{}, id{};
};
static_assert(sizeof(CatalogPage)==1552 && sizeof(SpawnRequest)==72 &&
              sizeof(SpawnReceipt)==16 && sizeof(ModelRef)==16);

// Use the catalog spelling across sessions. An empty fashion means default.
using FashionCode = std::array<char,128>;
struct FashionQuery {
    SpawnRequest character{};
    std::uint64_t model_id{}; // A live model takes precedence over the character code.
    std::uint32_t offset{}, reserved{};
};
struct FashionPage {
    CharacterCode code{};
    FashionCode current{};
    std::uint32_t count{}, more{};
    std::array<FashionCode,8> options{};
};
struct FashionSpawn {
    SpawnRequest character{};
    FashionCode fashion{};
    std::uint64_t replace_id{}; // The current model in this role, zero for a new spawn.
};
// Recasting may retire only a model created by the calling plugin. A manually
// created model stays in the Studio list and gets a zero retired_id.
struct RecastReceipt {
    SpawnReceipt spawn{};
    std::uint64_t retired_id{}; // Effective only after a successful spawn result.
};
static_assert(sizeof(RecastReceipt)==24);
static_assert(sizeof(FashionQuery)==88 && sizeof(FashionPage)==1224 && sizeof(FashionSpawn)==208);

// A model's authored attachment list is immutable for its lifetime.
enum class PartMode : std::uint8_t { automatic, show, hide, keep }; // keep is request-only.
struct PartsRequest {
    ModelRef model{};
    std::uint32_t offset{}, count{}; // Zero count queries a page without changing it.
    std::array<PartMode,8> modes{};
};
struct PartEntry {
    FashionCode asset{};
    PartMode mode{};
    std::uint8_t hidden{};
};
struct PartsPage {
    FashionCode body{};
    std::uint32_t count{}, more{};
    std::array<PartEntry,8> parts{};
};
static_assert(sizeof(PartsRequest)==32 && sizeof(PartsPage)==1176);

static_assert(sizeof(StudioModelQuery) == 8 && sizeof(StudioModel) == 240 && sizeof(StudioPlacement) == 48);

inline constexpr Endpoint kStudioModel{
    "anomaly.character-studio.duet-model", 1, sizeof(StudioModelQuery), sizeof(StudioModel)};
inline constexpr Endpoint kStudioPlacement{
    "anomaly.character-studio.duet-placement", 2, sizeof(StudioPlacement), 0};
inline constexpr Endpoint kCatalog{
    "anomaly.character-studio.duet-catalog", 6, sizeof(std::uint32_t), sizeof(CatalogPage)};
inline constexpr Endpoint kSpawn{
    "anomaly.character-studio.duet-spawn", 7, sizeof(SpawnRequest), sizeof(SpawnReceipt)};
// A zero model ID means the request is pending.
inline constexpr Endpoint kSpawnResult{
    "anomaly.character-studio.duet-spawn-result", 8, sizeof(SpawnReceipt), sizeof(StudioModel)};
inline constexpr Endpoint kActor{
    "anomaly.character-studio.duet-actor", 9, sizeof(ModelRef), sizeof(Actor)};
inline constexpr Endpoint kFashions{
    "anomaly.character-studio.duet-fashions", 12, sizeof(FashionQuery), sizeof(FashionPage)};
inline constexpr Endpoint kSpawnFashion{
    "anomaly.character-studio.duet-spawn-fashion", 13, sizeof(FashionSpawn), sizeof(SpawnReceipt)};
inline constexpr Endpoint kRecast{
    "anomaly.character-studio.duet-recast", 14, sizeof(FashionSpawn), sizeof(RecastReceipt)};
inline constexpr Endpoint kParts{
    "anomaly.character-studio.duet-parts", 20, sizeof(PartsRequest), sizeof(PartsPage)};
// Remove only models spawned by the calling plugin.
inline constexpr Endpoint kClearOwned{
    "anomaly.character-studio.duet-reset", 21, 0, 0};

} // namespace anomaly::plugins::character_ipc
