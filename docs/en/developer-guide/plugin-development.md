# Plugin development

> [简体中文](../../developer-guide/plugin-development.md) · **English**

This page walks you through writing an Anomaly plugin from scratch with the SDK. For full interface signatures see the [API reference](../api-reference/README.md); this page covers the workflow and key boundaries. Five ready-to-build examples live in [`examples/`](../../../examples/README.md).

To start a standalone plugin repository, use the [Anomaly Plugin Template](https://github.com/AnomalyNTE/Anomaly-Plugin-Template): click **Use this template** on GitHub, then replace the plugin ID, name, author, and capabilities as instructed. The template ships a working CMake project, manifest, localization catalog, and UI Gallery example.

## Core concepts

Every plugin is a **directory package**:

```text
Anomaly\plugins\MyPlugin\
  manifest.json     declares ID, version, API range, dependencies, required services, and capabilities
  plugin.dll        exports AnomalyPluginEntryV1
  assets\           (optional) assets
  locales\          (optional) localization catalogs
  profile\          (optional) signatures, layouts, and compatibility data
  dependency.dll    (optional) native dependency
```

- On load, the entire package is copied into an **immutable shadow generation**, so assets, native dependencies, and the DLL share the same snapshot.
- Bare DLLs placed directly under `plugins\` and directories without `manifest.json` **are not loaded**.
- A plugin attaches by exporting `AnomalyPluginEntryV1` and populating `AnomalyPluginDescriptorV1`. The ABI v1 entry point handles only **lifecycle** and **`query_service`**.

## 1. Install the SDK

A standalone plugin repository only needs the installed SDK — no Runtime source tree or import library:

```powershell
cmake --install C:\path\to\anomaly-build --prefix C:\AnomalySDK --component SDK
```

## 2. Minimal plugin project and compatibility Profile

```cmake
cmake_minimum_required(VERSION 3.22)
project(MyPlugin LANGUAGES CXX)
find_package(AnomalySDK CONFIG REQUIRED)
anomaly_add_plugin(my_plugin
  SOURCES plugin.cpp
  MANIFEST manifest.json
  PACKAGE_NAME MyPlugin)
```

`anomaly_add_plugin` always outputs `plugin.dll`, copies `manifest.json` along with sibling `locales/`, `assets/`, and `profile/` directories into the package, and installs to `<prefix>/Anomaly/plugins/<PACKAGE_NAME>` (`GameRuntime` component) by default. Two optional keywords alter installation:
- `NO_RELEASE`: build only, no install rule;
- `TEST_PLUGIN`: install into the separate `TestPlugins` component, built and installed only when `ANOMALY_BUILD_TEST_PLUGINS=ON`.

Extra custom directories (such as `data\`) must still be copied explicitly in CMake. Include `<anomaly/sdk/anomaly_sdk.h>` for C or `<anomaly/sdk/cpp.hpp>` for C++ lightweight wrappers (`Host`, `ServiceRef`, `UiWindow`).

### Compatibility Profile (`profile/`)

`profile/` is the shared compatibility directory automatically packaged by CMake. Group related features into one JSON file organized by `symbols` and compatibility `candidates`. Every file must conform to [`plugin-profile.schema.json`](../../../schemas/plugin-profile.schema.json).

- **Data in Profile, validation in code**: Keep signatures, entry bytes, call offsets, offset seeds, and version differences in the profile — never hardcode them in C++. Keep calling conventions, semantic contracts, and layout validation in code.
- **Load through the host**: Declare `anomaly.profile`, `anomaly.json` v1, and the `json` capability in `manifest.json`. Call `anomaly::sdk::LoadProfile` during startup in the Lifecycle/Worker domain without a `profile/` prefix. The host reads from the current DLL generation's package snapshot and validates paths and schema; plugins must not open or parse profile files themselves. The returned `Profile` is an owned C++ snapshot (temporary JSON handles are already released) that later callbacks read directly.

```cpp
#include <anomaly/sdk/profile.hpp>

const auto loaded = anomaly::sdk::LoadProfile(host, "my-plugin.profile.json",
    {"my-game", "Game.exe", ".text", "my-plugin-v1"});
if (!loaded) { /* Report loaded.error(); disable dependent features. */ return; }
const auto& profile = loaded.value();
// Verify required layout/values match your implementation before resolving addresses and installing hooks.
const auto symbol = anomaly::sdk::ResolveProfileSymbol(signature, core, profile, "query");
if (!symbol) { /* Report symbol.error; disable dependent features. */ return; }
```

The shared resolver checks for a unique candidate, optional E8 relative call, and exact entry bytes; ambiguous matches or changed entries are rejected. `contract` names semantic compatibility, never Build identity.

When you want to cache resolved results, use `ProfileSnapshot` from the same public header (a pure C++ helper inside your plugin DLL that still talks to the host strictly over the C ABI — no Anomaly source tree required):

```cpp
anomaly::sdk::ProfileSnapshot compatibility;  // member of your plugin Context
if (!compatibility.Load(api, "my-plugin.profile.json",
        {"my-game", "Game.exe", ".text", "my-plugin-v1"},
        {"owned-entry"}, true, "layout-selector")) return;
const auto offset = compatibility.Value("actor.component", 65536, alignof(void*));
const auto address = compatibility.Address("query");
if (!address) return;  // Regular symbols may fail independently; caller decides how to degrade.
```

Key arguments and lifetime rules:
- `known_entries`: Lists symbols whose addresses come from controlled objects or vtables, skipping only the global scan. You must still call `MatchesEntry(core, name, address)` before using them.
- `batch_signatures=true`: Prefers V3 batch scanning and falls back to V1 if the service is unavailable or the batch request fails; individual signature conflicts are still rejected.
- `layout_symbol` (optional): When specified, it must be declared and resolve uniquely; its matched candidate's `values` override shared `layout`. The SDK never presets game, module, or layout symbol names.
- **Replacement and borrowing**: `Load` replaces the snapshot only on success; on failure the previous snapshot stays intact, but callers must handle the failure rather than treating the new profile as loaded. `Selected`, `Pattern`, and `Document` return borrowed views valid until the next successful load, assignment, or destruction. `Pattern` can still return a seed for an unresolved single candidate, which does not mean the address or layout is usable. After initialization, callbacks only read the snapshot and must never run concurrently with `Load`.
- **Staged validation**: Plugins that need staged resolution can scan selected symbols with `ProfileScanCache` and `Resolve` them one by one. Contract checks, range/alignment checks, and entry checks share `LoadProfile(..., ProfileContract)`, `Profile::Value`, and `MatchesProfileEntry`.

Re-run configure and build after adding a `profile/` directory; profile updates take effect on the next package generation and are never written back. See the [profile service](../api-reference/platform-services.md#anomalyprofile) for the C ABI and fields, and [`SummonLab/profile/compatibility.profile.json`](../../../plugins/SummonLab/profile/compatibility.profile.json) for a combined example.

## 3. Lifecycle and entry point

A minimal text-displaying plugin (adapted from [`examples/tick_counter`](../../../examples/tick_counter/plugin.cpp)):

```cpp
#include "anomaly/sdk/cpp.hpp"

namespace {
const AnomalyUiServiceV1* g_ui{};

AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host, void** context) {
    const auto ui = anomaly::sdk::Host(host).Query<AnomalyUiServiceV1>(
        ANOMALY_UI_SERVICE_V1_ID, ANOMALY_UI_SERVICE_V1_VERSION);
    if (!ui) return {ANOMALY_STATUS_V1_UNAVAILABLE, 0, {}};
    g_ui = ui.get();
    *context = &g_ui;
    return anomaly::sdk::Ok();
}
AnomalyStatusV1 ANOMALY_CALL Start(void*) { return anomaly::sdk::Ok(); }
AnomalyStatusV1 ANOMALY_CALL Stop(void*, std::uint32_t) { return anomaly::sdk::Ok(); }
void ANOMALY_CALL Unload(void*) { g_ui = nullptr; }
void ANOMALY_CALL Draw(void*, const AnomalyUiServiceV1* ui) {
    if (ui == nullptr) ui = g_ui;
    anomaly::sdk::UiWindow window(ui, "My Plugin");
    if (!window) return;
    ui->text(ui->user, anomaly::sdk::StringView("Hello from a plugin"));
}
}  // namespace

ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(
    AnomalyPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor))
        return {ANOMALY_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {
        sizeof(*descriptor), ANOMALY_PLUGIN_API_V1_MAJOR, ANOMALY_PLUGIN_API_V1_MINOR,
        anomaly::sdk::StringView("example.my-plugin"),
        anomaly::sdk::StringView("My Plugin"),
        anomaly::sdk::StringView("Me"), anomaly::sdk::StringView("1.0.0"),
        Load, Start, Stop, Unload, /*on_update*/ nullptr, Draw,
        /*on_overlay*/ nullptr};
    return anomaly::sdk::Ok();
}
```

Lifecycle callbacks and their thread affinities:

| Callback | When | Thread domain |
| --- | --- | --- |
| `on_load` | After loading; query services and register resources | Lifecycle |
| `on_start` | Activation | Lifecycle |
| `on_update(delta)` | Per-tick logic update | Game |
| `on_draw(ui)` | Per-frame plugin window rendering | Render |
| `on_overlay(ui)` | Per-frame persistent overlay (called even when the window is closed) | Render |
| `on_stop(deadline)` | Stop and commit state | Lifecycle |
| `on_unload` | Cleanup before unloading | Lifecycle |

Keep Render callbacks strictly for drawing. Run game-semantic queries, cursor advancement, paging, name resolution, and aggregation in Game-domain `on_update`, producing an immutable display snapshot; `on_draw` and `on_overlay` copy that snapshot under a brief lock and issue UI calls outside the lock. Use `on_overlay` for persistent world markers and `on_draw` for normal plugin windows. [`nte_combat_demo`](../../../examples/nte_combat_demo/plugin.cpp) illustrates this split: it resolves sources and participants only when new damage arrives, so idle frames make zero NTE service calls.

See [Lifecycle and core services](../api-reference/lifecycle-and-core.md) for complete entry and descriptor definitions.

## 4. Query services and degrade gracefully

Fetch services via `query_service` (currently version 1). The C++ wrapper `Host::Query` validates `struct_size`, `api_major`, and `service_version` automatically, returning an empty `ServiceRef` on failure:

```cpp
const auto config = anomaly::sdk::Host(host).Query<AnomalyConfigServiceV1>(
    ANOMALY_CONFIG_SERVICE_V1_ID, ANOMALY_CONFIG_SERVICE_V1_VERSION);
if (!config) { /* service unavailable; run the degraded path */ }
```

> [!IMPORTANT]
> Every plugin must tolerate unavailable services. The UI service may not be ready yet, and NTE services return `UNAVAILABLE` when no active Profile is loaded or a Feature check fails. Validate `struct_size` before calling and check the returned status afterward.

Unauthorized services return `ANOMALY_STATUS_V1_PERMISSION_DENIED`, distinct from `ANOMALY_STATUS_V1_UNAVAILABLE` for services not yet published.

## 5. Manifest v2

Every plugin requires a `manifest.json`:

```json
{
  "schemaVersion": 2,
  "id": "example.my-plugin",
  "name": "My Plugin",
  "description": "Shows current player and session diagnostics.",
  "author": "Me",
  "license": "MIT",
  "version": "1.0.0",
  "entry": "plugin.dll",
  "api": {"major": 1, "minMinor": 0, "maxMinor": 0},
  "games": ["nte"],
  "builds": ["nte-*"],
  "loadPhase": "game-ready",
  "services": [
    {"id": "anomaly.ui", "minVersion": 1},
    {"id": "anomaly.config", "minVersion": 1}
  ],
  "capabilities": ["ui", "configuration"]
}
```

See [Manifest and capabilities](../api-reference/manifest-and-capabilities.md) and [`schemas/plugin-manifest.schema.json`](../../../schemas/plugin-manifest.schema.json) for full field specifications.

- `id`: Exactly two lowercase kebab labels `<author>.<plugin>` (e.g., `CCYellowStar` becomes `ccyellowstar`). Third segments, `local` / `builtin` / `plugin` prefixes, and reverse-domain forms are rejected.
- `description`: English fallback blurb for the management UI's "About" area; provide translations via `plugin.description` in your localization catalog.
- `builds`: Build compatibility declaration (`nte-*` or an exact fingerprint). The current production Runtime does not compute fingerprints or block loading based on this field, so do not rely on it as a runtime safety gate.
- `license`: Single SPDX identifier (required for public distribution).

### Localized text

Route all user-visible text through [`anomaly.localization`](../api-reference/lifecycle-and-core.md#anomalylocalization) (shares the `ui` capability). C++ plugins use `anomaly::sdk::Localizer`:

```cpp
#include "anomaly/sdk/localization.hpp"

anomaly::sdk::Localizer localizer;  // falls back to English when the service is absent

// Query once in on_load:
localizer = anomaly::sdk::Localizer(host);

const std::string title = localizer.Text("window.title", "My Plugin");
const std::array arguments{std::string_view(std::to_string(count))};
const std::string status =
    localizer.Format("status.cached", "Cached {0} entries", arguments);
```

Store catalogs in `locales/<locale>.json` next to `manifest.json`:

```json
{
  "schemaVersion": 1,
  "locale": "zh-CN",
  "messages": {
    "window.title": "我的插件",
    "plugin.description": "展示当前玩家与会话诊断",
    "status.cached": "已缓存 {0} 条"
  }
}
```

- Keys may use only `[a-z0-9._-]`, up to 255 bytes; messages cannot be empty.
- Placeholders `{0}`..`{7}` must match the English fallback **exactly**, otherwise the host silently serves the English fallback; escape literal braces as `{{` and `}}`.
- The host renders `window.title` as the management-UI display name and `plugin.description` as the blurb, falling back to manifest `name` / `description` only when absent (keep those manifest fields in English).
- Declare `{"id": "anomaly.localization", "minVersion": 1}` in `manifest.services`.
- The active language is fixed for the process lifetime (changing it requires restarting the game), so resolve text where it is produced rather than deferring to draw time.
- Validate key coverage, placeholder masks, stray Chinese literals, and manifest fallback language in one pass:
  `pwsh -NoProfile -File tools/check_plugin_i18n.ps1 -Plugin <name>` (omit `-Plugin` to check all plugins).

## 6. Capabilities and authorization

**Every non-optional required service must declare its matching capability**, or the package is rejected before its DLL is mapped. Unknown capabilities or unmapped required services also make the package unloadable. `anomaly.core` requires no capability.

See [Manifest and capabilities · capability mapping](../api-reference/manifest-and-capabilities.md#capability-mapping) for the full table.

Raw memory access is granted **separately**:
- `read_memory` requires `memory-read`
- `write_memory` requires `memory-write`

Missing grants return `PERMISSION_DENIED`.

> [!NOTE]
> Capabilities govern service visibility and resource ownership; they are **not** a security sandbox for in-process native code. Prefer semantic NTE snapshot services over reading game object memory directly.

### Nearby pickup

To pick up nearby `PropBox_`, `InteractBox_`, or random item Actors, declare `nte-pickup` and query `anomaly.nte.pickup`. Submit `AnomalyNtePickupRequestV1` in Game Update and read `AnomalyNtePickupSnapshotV1` in Draw/UI. Submission only queues the request; the Host tracks confirmation counts and the 2-second deadline. Do not resubmit while `QUEUED` or `CHECKING`.

Plugins must not scan GObjects/World, parse `BPGetInteractEntries` or `BPCanTryInteract`, call UE `ProcessEvent` directly, mutate UFunction flags, or read `bInteractFinish`. That logic belongs to the NTE adapter's Profile gate and thread domain so entity generations, object lifetimes, and confirmation rules stay unified. Confirmation reuses the entity cache and direct state bytes first, calling `BPCanTryInteract` at most once at the deadline.

### Clicking game UI buttons

To click game buttons (opening screens, claiming rewards, etc.), declare `nte-ui-buttons` and query `anomaly.nte.ui-buttons`. Follow the sequence: `request_scan` → wait for `COMPLETE` → `find` by name / text / screen → `request_click` → wait for `COMPLETE` and check `status`. Chain multi-step flows in this order and rescan after every screen transition. Before clicking, the Host re-checks whether another screen occludes the button; `CONFLICT` means it cannot be clicked right now — wait or rescan instead of passing `FORCE`.

Never scan GObjects for buttons, invoke button UFunctions directly, or fake mouse clicks: bypassing Slate hit testing lets occluded clicks put the game into a broken state. See [`anomaly.nte.ui-buttons`](../api-reference/nte-services.md#anomalynteui-buttons).

### Map landmark teleport

To list teleportable map landmarks, declare `nte-map-landmarks` and query `anomaly.nte.map-landmarks`. The Host builds the catalog from the active Profile's validated `TeleportPoint` DataTable; plugins consume `TeleportID`, owning world, world position, valid destination position, floor, and type without scanning GObjects, parsing DataTables, or calling `ProcessEvent`.

`sequence` identifies an immutable catalog version. Cache one full enumeration, re-read only when `sequence()` changes, and verify every `snapshot_at()` returns the same `snapshot.sequence`. Store selections as `sequence + index`, never as UE pointers or UI text:

```cpp
const auto sequence = service->sequence(service->user);
if (sequence != 0 && sequence != cached_sequence) {
    std::vector<AnomalyNteMapLandmarkSnapshotV1> next;
    const auto count = service->count(service->user);
    next.reserve(count);
    bool complete = true;
    for (std::uint32_t index = 0; index < count; ++index) {
        AnomalyNteMapLandmarkSnapshotV1 item{sizeof(item)};
        const auto status = service->snapshot_at(service->user, index, &item);
        if (status.code != ANOMALY_STATUS_V1_OK || item.sequence != sequence) {
            complete = false;
            break;
        }
        next.push_back(item);
    }
    if (complete && service->sequence(service->user) == sequence) {
        landmarks = std::move(next);
        cached_sequence = sequence;
    }
}
```

`on_draw` (Render domain) displays options and records the selected `sequence`, `index`, and mode into pending state; `on_update` (Game domain) constructs `AnomalyNteMapLandmarkTeleportRequestV1` and calls `teleport` after developer-mode confirmation. If the catalog refreshed, stale requests return `NOT_FOUND` — refresh the list and ask the user to pick again instead of guessing the new index.

`plugins/TeleportLandmarksProbe` is the developer debug reference for this pattern: it depends only on `anomaly.ui` and `anomaly.nte.map-landmarks`, with zero signatures, offsets, raw memory reads, or UE calls.

## 7. Signature recovery, layout learning, and resource ownership

### Signature v1 (automatic address recovery)

In call domains that permit synchronous state I/O, `anomaly.interop.signature` v1 automatically learns matched instructions and attempts recovery if the original signature stops matching. Knowledge is stored in `signature-knowledge/signatures.json` under the plugin state directory with no changes needed to plugin signatures, code, manifest, or C ABI. Game/Render callbacks skip learning and recovery, so resolve signatures during startup. Multi-match originals still return `CONFLICT`; insufficient evidence or non-unique recovery returns `NOT_FOUND`.

Because raw signature resolution returns only addresses without a layout contract, it wildcards only RIP-relative addresses and relative branch operands while preserving member and stack displacements (existing wildcards stay as declared). If the learned window fails to match, the framework also re-derives from the original pattern's full instructions, eliminating hand-written fallbacks. Compile-time offset constants in existing DLLs cannot be patched by signature recovery, and unconstrained layout shifts cannot be validated here; plugins that bypass the service do not get recovery.

### Signature v2 (joint address and field offset learning)

Plugins that need automatic field offset learning can opt into signature v2: set `minVersion` to `2` in `manifest.json` and include `anomaly/sdk/signature.hpp`. Load signatures and offset seeds from your shared profile, call the framework once at startup, and read only the local snapshot afterward. Given a validated `profile` with single-candidate `pause` / `resume` symbols:

```cpp
const AnomalySignatureFieldV2 fields[]{
    anomaly::sdk::FieldSeed("PlayingID", profile.layout.at("PlayingID"), 4),
    anomaly::sdk::FieldSeed("Paused", profile.layout.at("Paused")),
};
inline constexpr AnomalySignatureMemberV2 members[]{
    anomaly::sdk::MemberUse(0, 4, ANOMALY_SIGNATURE_MEMBER_READ_V2),
    anomaly::sdk::MemberUse(1, 1, ANOMALY_SIGNATURE_MEMBER_WRITE_V2),
};
const AnomalySignatureWitnessV2 witnesses[]{
    anomaly::sdk::Witness("pause", profile.symbol("pause").candidates.front().pattern, members),
    anomaly::sdk::Witness("resume", profile.symbol("resume").candidates.front().pattern, members),
};
const anomaly::sdk::LayoutSchema schema{
    profile.module, profile.section, fields, witnesses};

// Lifecycle / Worker; signature is the queried AnomalySignatureServiceV2.
auto resolved = anomaly::sdk::ResolveLayout(signature, schema);
if (resolved) {
    const auto& layout = resolved.value();
    const auto pause_address = layout.address("pause");
    const auto paused_offset = layout.offset("Paused");
    // Save addresses and offsets in plugin Context; use paused_offset for field access.
}
// On failure, log resolved.error() and disable features depending on this layout group.
```

The framework verifies object provenance, access width, alignment, unique matches, and cross-site agreement before publishing and learning the group. If a game update rewrites one function so neither its signature nor learned data matches, that function publishes as address 0 while remaining fields and addresses still resolve: declaring a second independent witness for the same field keeps that field valid, and a hook needing the missing function retries via `resolve` and skips only itself if that also fails. Seeds are never failure fallbacks. See [Interop and memory](../api-reference/interop-and-memory.md#version-2-resolve-addresses-and-field-layouts-together) for full limits, C ABI ownership, and error codes. HiFi uses this for `PlayingID`, `Paused`, `PlayerType`, `CurrentID`, and `OwnedIDs`, resolving core playback and optional album groups separately so album failure preserves degraded playback.

### Generation-bound resource ownership

Every handle created by Platform, Interop, or IPC is **bound to a plugin generation**:
- Unstarted Scheduler / IPC work is cancelled on stop or reload.
- Tracked patches restore original bytes on release, stop, or reload; recoverable patches must use `anomaly.interop.patch`.
- Function hook detours must wrap execution in `begin_callback` / `end_callback`; only function hooks are currently supported.
- After a plugin callback faults once, further invocations stop; a failed stop generation stays isolated.

Host-allocated memory must be freed by the host allocator. Never pass C++ STL, exceptions, `ImGuiContext*`, raw `UObject*`, or host-internal objects across the public boundary.

## 8. Local development loop

```powershell
cmake -S . -B build -DAnomalySDK_DIR=C:\AnomalySDK\lib\cmake\AnomalySDK
cmake --build build --config Debug
anomaly-plugin validate build\package\MyPlugin
anomaly-plugin pack build\package\MyPlugin --output .\dist
anomaly-test-host --plugin .\dist\example.my-plugin --reload 10 --ticks 60
```

> [!NOTE]
> `anomaly-plugin` and `anomaly-test-host` are **source-built developer tools** compiled on demand from the Anomaly repository — they are not bundled in `Tools.zip` (see [Building from source · Tools package and source-only dev tools](building.md#tools-package-and-source-only-dev-tools)).

`anomaly-test-host` is an offline, **game-free** fixture that loads your package and runs multiple ticks and reloads to test lifecycle and degradation. Because there is no live game adapter, NTE services remain `UNAVAILABLE`, and your plugin must still load and unload cleanly.

## 9. Deployment and hot reload

Copy a TestHost-verified package into `Anomaly\plugins\<package directory>`. Debounced file watching will:

1. Validate the new generation;
2. Stop the old Scope;
3. Reload **only the changed package and downstream packages in its dependency closure**.

Use **Reload all** in the management UI to trigger a full reload manually. Before activation, the host pre-checks static and supported delay-load imports, private CRT/system DLLs, and same-named already-loaded modules; dynamically `LoadLibrary`-loaded modules are not pre-checked, so plugins must avoid process-wide DLL name collisions themselves.

## 10. Distribution

- Set `license` in `manifest.json` to a single SPDX identifier and ship separate licenses for assets or native dependencies.
- Both Debug and Release builds must satisfy the same ABI contract.
- Prefer semantic snapshot services; declare `memory-read` / `memory-write` only when raw memory access is genuinely required.

To make your plugin installable directly from **Plugins > Available**, package it as a root-structured ZIP and publish `pluginmaster.json`. See [Publishing third-party plugins](plugin-distribution.md).

## Examples at a glance

| Example | Demonstrates |
| --- | --- |
| [`hello_ui`](../../../examples/hello_ui/plugin.c) | Pure C scoped Window / Font / Texture / Input / Hotkey with host-owned UI and degraded drawing |
| [`tick_counter`](../../../examples/tick_counter/plugin.cpp) | C++ RAII + Game thread tick |
| [`reliable_config`](../../../examples/reliable_config/plugin.cpp) | Registering a JSON Schema via Config ABI, reading settings, atomic commit in `on_stop` |
| [`nte_inspector`](../../../examples/nte_inspector/plugin.cpp) | Session lifecycle events, bounded EntityPage, class-name resolution, and host snapshot metrics |
| [`nte_combat_demo`](../../../examples/nte_combat_demo/plugin.cpp) | Incremental damage event consumption in Game domain; Render domain draws only the local snapshot |

## Related

- [API reference](../api-reference/README.md) — complete interfaces
- [Publishing third-party plugins](plugin-distribution.md) — ZIP, plugin catalog, and publishing workflow
- [Architecture overview · ABI boundary](architecture.md#abi-boundary)
- [Contributing guide](contributing.md)
