#include "anomaly/symbol_resolver.hpp"
#include <abc/ue5/profile_validation.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
namespace anomaly {
namespace {
using namespace abc::ue5::validation_detail;
FeatureValidationResult ValidateNtePlayerLayout(const BuildProfile &profile,
                                                const ProfileResolutionSnapshot &snapshot,
                                                const SymbolMemory &memory) {
    Ue5LocalPlayerChain chain;
    bool complete{};
    std::string error;
    return ReadUe5LocalPlayerChain(profile, snapshot, memory, chain, complete, error)
               ? FeatureValidationResult{true, {}}
               : FeatureFailure(std::move(error));
}

FeatureValidationResult ValidateNtePlayerTeleport(const BuildProfile &profile,
                                                  const ProfileResolutionSnapshot &snapshot,
                                                  const SymbolMemory &memory) {
    Ue5LocalPlayerChain chain;
    bool complete{};
    std::string error;
    if (!ReadUe5LocalPlayerChain(profile, snapshot, memory, chain, complete, error)) {
        return FeatureFailure(std::move(error));
    }
    if (!complete)
        return FeatureFailure("local player chain is incomplete");

    // This validates only the reflected parameter layout. Invocation itself
    // requires a separately verified engine-owned bridge in the adapter.
    constexpr std::array<std::string_view, 17> kRequiredLayout{"object.class",
                                                               "object.nameOffset",
                                                               "object.outer",
                                                               "ustruct.propertyLink",
                                                               "ufunction.numParms",
                                                               "ufunction.parmsSize",
                                                               "ufunction.returnValueOffset",
                                                               "ffield.name",
                                                               "fproperty.arrayDim",
                                                               "fproperty.elementSize",
                                                               "fproperty.offsetInternal",
                                                               "fproperty.propertyLinkNext",
                                                               "fstructProperty.struct",
                                                               "fboolProperty.fieldSize",
                                                               "fboolProperty.byteOffset",
                                                               "fboolProperty.byteMask",
                                                               "fboolProperty.fieldMask"};
    for (const std::string_view key : kRequiredLayout) {
        std::uint64_t value{};
        if (!SemanticLayoutValue(profile, key, value, error)) {
            return FeatureFailure(std::move(error));
        }
    }

    return {true, {}};
}

FeatureValidationResult ValidateNteMapLandmarks(const BuildProfile &profile,
                                                const ProfileResolutionSnapshot &,
                                                const SymbolMemory &) {
    constexpr std::array<std::string_view, 36> kRequiredLayout{"object.internalIndex",
                                                               "object.class",
                                                               "object.nameOffset",
                                                               "object.outer",
                                                               "controller.playerState",
                                                               "uclass.classDefaultObject",
                                                               "ustruct.propertyLink",
                                                               "ufunction.numParms",
                                                               "ufunction.parmsSize",
                                                               "ufunction.returnValueOffset",
                                                               "ffield.name",
                                                               "fproperty.arrayDim",
                                                               "fproperty.elementSize",
                                                               "fproperty.offsetInternal",
                                                               "fproperty.propertyLinkNext",
                                                               "gameData.teleportPointDataTable",
                                                               "dataTable.rowStruct",
                                                               "dataTable.rowMap",
                                                               "dataTable.rowMapData",
                                                               "dataTable.rowMapNum",
                                                               "dataTable.rowMapNumFree",
                                                               "dataTable.rowMapMax",
                                                               "dataTable.rowMapElementStride",
                                                               "dataTable.rowMapRowOffset",
                                                               "dataTable.rowMapInlineFlags",
                                                               "dataTable.rowMapFlagsData",
                                                               "dataTable.rowMapFlagsNum",
                                                               "dataTable.rowMapFlagsMax",
                                                               "dataTable.maxRows",
                                                               "teleportPoint.belongsLevel",
                                                               "teleportPoint.floor",
                                                               "teleportPoint.transformTranslation",
                                                               "teleportPoint.type",
                                                               "teleportPoint.overrideTransform",
                                                               "teleportPoint.overrideTranslation",
                                                               "teleportPoint.canTeleport"};
    std::string error;
    for (const std::string_view key : kRequiredLayout) {
        std::uint64_t value{};
        if (!SemanticLayoutValue(profile, key, value, error)) {
            return FeatureFailure(std::move(error));
        }
    }
    return {true, {}};
}

FeatureValidationResult ValidateNtePlayerEspLayout(const BuildProfile &profile,
                                                   const ProfileResolutionSnapshot &snapshot,
                                                   const SymbolMemory &memory) {
    std::uint64_t camera_manager_offset{};
    std::uint64_t bounds_origin_offset{};
    std::uint64_t bounds_extent_offset{};
    std::uint64_t camera_location_offset{};
    std::uint64_t camera_rotation_offset{};
    std::uint64_t camera_fov_offset{};
    std::string error;
    if (!SemanticLayoutValue(profile, "controller.cameraManager", camera_manager_offset, error) ||
        !SemanticLayoutValue(profile, "sceneComponent.boundsOrigin", bounds_origin_offset, error) ||
        !SemanticLayoutValue(profile, "sceneComponent.boundsExtent", bounds_extent_offset, error) ||
        !SemanticLayoutValue(profile, "cameraManager.location", camera_location_offset, error) ||
        !SemanticLayoutValue(profile, "cameraManager.rotation", camera_rotation_offset, error) ||
        !SemanticLayoutValue(profile, "cameraManager.fov", camera_fov_offset, error)) {
        return {false, std::move(error)};
    }

    Ue5LocalPlayerChain chain;
    bool complete{};
    if (!ReadUe5LocalPlayerChain(profile, snapshot, memory, chain, complete, error)) {
        return {false, std::move(error)};
    }
    if (!complete)
        return {true, {}};
    std::uintptr_t camera_manager{};
    std::array<double, 3> bounds_origin{};
    std::array<double, 3> bounds_extent{};
    std::array<double, 3> camera_location{};
    std::array<double, 3> camera_rotation{};
    float camera_fov{};
    if (!ReadPointerAt(memory, chain.controller, camera_manager_offset, camera_manager,
                       "controller camera manager", error) ||
        !ReadAt(memory, chain.root, bounds_origin_offset, bounds_origin, "player bounds origin",
                error) ||
        !ReadAt(memory, chain.root, bounds_extent_offset, bounds_extent, "player bounds extent",
                error) ||
        !ReadAt(memory, camera_manager, camera_location_offset, camera_location, "camera location",
                error) ||
        !ReadAt(memory, camera_manager, camera_rotation_offset, camera_rotation, "camera rotation",
                error) ||
        !ReadAt(memory, camera_manager, camera_fov_offset, camera_fov, "camera horizontal FOV",
                error)) {
        return {false, std::move(error)};
    }
    if (!FiniteVector(bounds_origin) || !FiniteVector(bounds_extent) ||
        !FiniteVector(camera_location) || !FiniteVector(camera_rotation) ||
        !std::isfinite(camera_fov) ||
        std::ranges::any_of(bounds_extent, [](double value) { return value <= 0.0; }) ||
        camera_fov <= 5.0F || camera_fov >= 175.0F) {
        return {false, "camera or bounds shape is implausible"};
    }
    return {true, {}};
}

FeatureValidationResult ValidateNteEntitiesLayout(const BuildProfile &profile,
                                                  const ProfileResolutionSnapshot &snapshot,
                                                  const SymbolMemory &memory) {
    std::string error;
    std::uintptr_t world{};
    if (!ReadUe5World(snapshot, memory, world, error))
        return FeatureFailure(std::move(error));

    std::uint64_t persistent_level_offset{};
    std::uint64_t actors_offset{};
    std::uint64_t root_component_offset{};
    std::uint64_t bounds_origin_offset{};
    std::uint64_t bounds_extent_offset{};
    std::uint64_t mobility_offset{};
    std::uint64_t internal_index_offset{};
    std::uint64_t class_offset{};
    std::uint64_t name_offset{};
    if (!SemanticLayoutValue(profile, "world.persistentLevel", persistent_level_offset, error) ||
        !SemanticLayoutValue(profile, "level.actors", actors_offset, error) ||
        !SemanticLayoutValue(profile, "actor.rootComponent", root_component_offset, error) ||
        !SemanticLayoutValue(profile, "sceneComponent.boundsOrigin", bounds_origin_offset, error) ||
        !SemanticLayoutValue(profile, "sceneComponent.boundsExtent", bounds_extent_offset, error) ||
        !SemanticLayoutValue(profile, "sceneComponent.mobility", mobility_offset, error) ||
        !SemanticLayoutValue(profile, "object.internalIndex", internal_index_offset, error) ||
        !SemanticLayoutValue(profile, "object.class", class_offset, error) ||
        !SemanticLayoutValue(profile, "object.nameOffset", name_offset, error)) {
        return FeatureFailure(std::move(error));
    }

    std::uintptr_t level{};
    std::uintptr_t actors{};
    std::uintptr_t actors_field{};
    std::int32_t actor_count{};
    if (!ReadPointerAt(memory, world, persistent_level_offset, level, "world persistent level",
                       error) ||
        !AddAddress(level, actors_offset, actors_field) ||
        !ReadAt(memory, level, actors_offset, actors, "level actors", error) ||
        !ReadAt(memory, actors_field, sizeof(std::uintptr_t), actor_count, "level actor count",
                error)) {
        if (error.empty())
            error = "level actor array address overflows";
        return FeatureFailure(std::move(error));
    }
    if (actor_count < 0 || actor_count > kMaximumSemanticActors) {
        return FeatureFailure("level actor count is outside the supported bound");
    }
    if (actor_count == 0) {
        if (actors != 0 && !ValidatePointer(memory, actors, "level actors", error)) {
            return FeatureFailure(std::move(error));
        }
        return {true, {}};
    }
    if (!ValidatePointer(memory, actors, "level actors", error)) {
        return FeatureFailure(std::move(error));
    }

    const auto probe_count = (std::min)(actor_count, kMaximumSemanticActorProbe);
    bool saw_implausible_bounds{};
    for (std::int32_t index{}; index < probe_count; ++index) {
        const std::uint64_t slot = static_cast<std::uint64_t>(index) * sizeof(std::uintptr_t);
        std::uintptr_t actor{};
        if (!ReadAt(memory, actors, slot, actor, "actor array slot", error)) {
            return FeatureFailure(std::move(error));
        }
        if (actor == 0)
            continue;
        if (!ValidatePointer(memory, actor, "actor", error))
            return FeatureFailure(std::move(error));

        std::uintptr_t root{};
        if (!ReadAt(memory, actor, root_component_offset, root, "actor root component", error)) {
            return FeatureFailure(std::move(error));
        }
        if (root == 0)
            continue;
        if (!ValidatePointer(memory, root, "actor root component", error)) {
            return FeatureFailure(std::move(error));
        }

        std::array<double, 3> bounds_origin{};
        std::array<double, 3> bounds_extent{};
        std::uint8_t mobility{};
        std::int32_t internal_index{};
        std::uint32_t actor_name{};
        std::uintptr_t class_object{};
        if (!ReadAt(memory, root, bounds_origin_offset, bounds_origin, "actor bounds origin",
                    error) ||
            !ReadAt(memory, root, bounds_extent_offset, bounds_extent, "actor bounds extent",
                    error) ||
            !ReadAt(memory, root, mobility_offset, mobility, "actor mobility", error) ||
            !ReadAt(memory, actor, internal_index_offset, internal_index, "actor internal index",
                    error) ||
            !ReadAt(memory, actor, name_offset, actor_name, "actor name", error) ||
            !ReadAt(memory, actor, class_offset, class_object, "actor class", error)) {
            return FeatureFailure(std::move(error));
        }
        if (class_object == 0)
            continue;
        if (!ValidatePointer(memory, class_object, "actor class", error)) {
            return FeatureFailure(std::move(error));
        }
        std::int32_t class_index{};
        std::uint32_t class_name{};
        if (!ReadAt(memory, class_object, internal_index_offset, class_index,
                    "actor class internal index", error) ||
            !ReadAt(memory, class_object, name_offset, class_name, "actor class name", error)) {
            return FeatureFailure(std::move(error));
        }
        if (!FiniteVector(bounds_origin) || !FiniteVector(bounds_extent) ||
            std::ranges::any_of(
                bounds_extent, [](double value) { return value <= 0.0 || value > 1000000000.0; })) {
            // A single unbounded or not-yet-initialized actor must not reject
            // the layout while other actors in the same array are usable.
            saw_implausible_bounds = true;
            continue;
        }
        static_cast<void>(mobility);
        static_cast<void>(internal_index);
        static_cast<void>(actor_name);
        static_cast<void>(class_index);
        static_cast<void>(class_name);
        return {true, {}};
    }
    if (saw_implausible_bounds) {
        return FeatureFailure("actor bounds shape is implausible");
    }
    return {true, {}};
}

FeatureValidationResult ValidateNteEntitiesAllLevelsLayout(
    const BuildProfile &profile, const ProfileResolutionSnapshot &snapshot,
    const SymbolMemory &memory) {
    const FeatureValidationResult base = ValidateNteEntitiesLayout(profile, snapshot, memory);
    if (!base.valid)
        return base;

    std::string error;
    std::uintptr_t world{};
    if (!ReadUe5World(snapshot, memory, world, error))
        return FeatureFailure(std::move(error));
    std::uint64_t levels_offset{};
    std::uint64_t actors_offset{};
    std::uint64_t maximum_levels{};
    std::uint64_t maximum_actors{};
    if (!SemanticLayoutValue(profile, "world.levels", levels_offset, error) ||
        !SemanticLayoutValue(profile, "level.actors", actors_offset, error) ||
        !SemanticLayoutValue(profile, "entities.maxLevels", maximum_levels, error) ||
        !SemanticLayoutValue(profile, "entities.maxCount", maximum_actors, error)) {
        return FeatureFailure(std::move(error));
    }
    if (maximum_levels == 0 || maximum_levels > 4096 || maximum_actors == 0 ||
        maximum_actors > static_cast<std::uint64_t>((std::numeric_limits<std::int32_t>::max)())) {
        return FeatureFailure("entity traversal bounds are outside the supported range");
    }

    std::uintptr_t levels{};
    std::int32_t level_count{};
    if (!ReadAt(memory, world, levels_offset, levels, "world levels", error) ||
        !ReadAt(memory, world, levels_offset + sizeof(std::uintptr_t), level_count,
                "world level count", error)) {
        return FeatureFailure(std::move(error));
    }
    if (level_count < 0 || static_cast<std::uint64_t>(level_count) > maximum_levels ||
        (level_count != 0 && !ValidatePointer(memory, levels, "world levels", error))) {
        return FeatureFailure(error.empty() ? "world level count is outside the supported bound"
                                            : std::move(error));
    }

    std::uint64_t total_actors{};
    for (std::int32_t index = 0; index < level_count; ++index) {
        std::uintptr_t level{};
        if (!ReadAt(memory, levels, static_cast<std::uint64_t>(index) * sizeof(std::uintptr_t),
                    level, "world level entry", error) ||
            level == 0) {
            return FeatureFailure(error.empty() ? "world level entry is null" : std::move(error));
        }
        std::uintptr_t actors{};
        std::int32_t actor_count{};
        if (!ReadAt(memory, level, actors_offset, actors, "level actors", error) ||
            !ReadAt(memory, level, actors_offset + sizeof(std::uintptr_t), actor_count,
                    "level actor count", error)) {
            return FeatureFailure(std::move(error));
        }
        if (actor_count < 0 ||
            static_cast<std::uint64_t>(actor_count) > maximum_actors - total_actors ||
            (actor_count != 0 && !ValidatePointer(memory, actors, "level actors", error))) {
            return FeatureFailure(error.empty()
                                      ? "loaded-level actor count exceeds the supported bound"
                                      : std::move(error));
        }
        total_actors += static_cast<std::uint64_t>(actor_count);
    }

    constexpr std::array<std::string_view, 11> kReflectionLayout{"object.class",
                                                                 "ustruct.propertyLink",
                                                                 "ffield.name",
                                                                 "fproperty.arrayDim",
                                                                 "fproperty.elementSize",
                                                                 "fproperty.offsetInternal",
                                                                 "fproperty.propertyLinkNext",
                                                                 "fboolProperty.fieldSize",
                                                                 "fboolProperty.byteOffset",
                                                                 "fboolProperty.byteMask",
                                                                 "fboolProperty.fieldMask"};
    for (const std::string_view key : kReflectionLayout) {
        std::uint64_t value{};
        if (!SemanticLayoutValue(profile, key, value, error)) {
            return FeatureFailure(std::move(error));
        }
    }
    return {true, {}};
}

} // namespace
void RegisterNteSymbolLayoutValidators(abc::ue5::FeatureLayoutValidatorRegistry &registry) {
    registry.Register("nte-player-layout-v1",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNtePlayerLayout(profile, snapshot, memory);
                      });
    registry.Register("nte-player-teleport-layout-v1",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNtePlayerTeleport(profile, snapshot, memory);
                      });
    registry.Register("nte-map-landmarks-layout-v1",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNteMapLandmarks(profile, snapshot, memory);
                      });
    registry.Register("nte-player-esp-layout-v1",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNtePlayerEspLayout(profile, snapshot, memory);
                      });
    registry.Register("nte-entities-layout-v1",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNteEntitiesLayout(profile, snapshot, memory);
                      });
    registry.Register("nte-entities-layout-v2",
                      [](const BuildProfile &profile, std::string_view,
                         const ProfileResolutionSnapshot &snapshot, const SymbolMemory &memory) {
                          return ValidateNteEntitiesAllLevelsLayout(profile, snapshot, memory);
                      });
}
} // namespace anomaly
