/* AUTO-GENERATED from ABCFramework/sdk/templates/services/mods.h.in - DO NOT EDIT DIRECTLY */
#pragma once
#include "anomaly/sdk/base.h"
#define ANOMALY_MODS_SERVICE_V1_ID "anomaly.mods"
#define ANOMALY_MODS_SERVICE_V1_VERSION 1u
#ifdef __cplusplus
extern "C" {
#endif
typedef enum AnomalyModHotStateV1 {
    ANOMALY_MOD_HOT_V1_UNKNOWN = 0,
    ANOMALY_MOD_HOT_V1_APPLIED = 1,
    ANOMALY_MOD_HOT_V1_RELOAD_REQUIRED = 2,
    ANOMALY_MOD_HOT_V1_FAILED = 3
} AnomalyModHotStateV1;
typedef struct AnomalyModEntryV1 {
    uint32_t struct_size;
    uint32_t enabled;
    uint32_t disabled_files;
    uint32_t index_complete;
    AnomalyStringViewV1 key;
    AnomalyStringViewV1 name;
    // Comma-separated vehicle identifiers, derived from container paths; vehicle cleanup only.
    AnomalyStringViewV1 vehicles;
    AnomalyStringViewV1 analysis_error;
    // Optional tail: comma-separated classification identifiers from resource directories.
    // Presentation only; a shared group does not imply a conflict or support for cleanup.
    AnomalyStringViewV1 resource_groups;
    // Optional tail: the directory containing this mod, relative to ~mods, with '/' separators.
    // Empty for a mod directly under ~mods. Preserves the original folder name casing.
    AnomalyStringViewV1 parent_folder;
#if 1
    // Optional tail. Changes when the source directory or container set changes.
    // Compare only within this service lifetime. Zero means unavailable.
    uint64_t catalog_revision;
#endif
    // Optional tail: AnomalyModHotStateV1 for this selection after a hot pass.
    // APPLIED includes successful disables. It does not imply resident objects were refreshed.
    uint32_t hot_state;
} AnomalyModEntryV1;
typedef int (ANOMALY_CALL *AnomalyModVisitorV1)(void* user, const AnomalyModEntryV1* entry);
typedef int (ANOMALY_CALL *AnomalyModAssetVisitorV1)(void* user, AnomalyStringViewV1 package_path);
typedef struct AnomalyModsServiceV1 {
    uint32_t struct_size; uint32_t service_version; void* user;
    // Any thread, immutable process startup mode: 1 = compatibility, 0 = hot.
    uint32_t (ANOMALY_CALL *compatibility_mode)(void* user);
    // Lifecycle/Worker only. Visitors run synchronously without internal locks held;
    // all views expire on callback return. No callbacks are retained.
    AnomalyStatusV1 (ANOMALY_CALL *enumerate)(void* user, AnomalyModVisitorV1 visitor, void* visitor_user);
    // Writes the same settings as Launcher; enabling atomically disables conflicting mods unless the
    // selection is forced (`forceLoad`), when they stay enabled and engine read priority settles overlaps.
    // The runtime watcher applies the selection. OK is a saved choice, not proof of mounting/GC.
    AnomalyStatusV1 (ANOMALY_CALL *set_enabled)(void* user, AnomalyStringViewV1 key, uint32_t enabled);
    // Enumerates package paths from the complete index; fails if any container is unreadable.
    AnomalyStatusV1 (ANOMALY_CALL *assets)(void* user, AnomalyStringViewV1 key,
        AnomalyModAssetVisitorV1 visitor, void* visitor_user);
    // Worker only. Applies and verifies the effective selection. Conflicting mods keep their
    // current mounts and are reported in pak-mods.json; a forced selection mounts them instead and
    // reports them under `forcedConflicts`. Unrelated mods still synchronize.
    // A failed preflight or mount leaves other candidates eligible after safe cleanup.
    // A failure's status.message is valid until the next synchronize call on this thread.
    // Does not clear resident UObjects. Compatibility mode returns CONFLICT.
    // Hot mode also returns CONFLICT when selected scripts require world reload.
    AnomalyStatusV1 (ANOMALY_CALL *synchronize)(void* user);
    // Optional V1 tail. Worker: freezes a full-fidelity mount selection and visits
    // its package referencer closure. Returning zero cancels preparation. No UObject work.
    AnomalyStatusV1 (ANOMALY_CALL *prepare_world_reload)(void* user,
        AnomalyModAssetVisitorV1 visitor, void* visitor_user, AnomalyGenerationHandleV1* transaction);
    // Game only, after the requested old world has ended actors: swaps the prepared
    // containers without schema-retention overlays. Caller retires package names first.
    // UNAVAILABLE / NOT_FOUND reject before mutation, so restore the retired names.
    // FAILED can mean a partial swap. CONFLICT indicates an already committed token.
    AnomalyStatusV1 (ANOMALY_CALL *commit_world_reload)(void* user, AnomalyGenerationHandleV1 transaction);
    // Any thread: releases an unused/completed transaction. After commit, subsequent
    // selection changes remain staged until the next full world reload in this process.
    AnomalyStatusV1 (ANOMALY_CALL *finish_world_reload)(void* user, AnomalyGenerationHandleV1 transaction);
} AnomalyModsServiceV1;
#ifdef __cplusplus
}
#endif
