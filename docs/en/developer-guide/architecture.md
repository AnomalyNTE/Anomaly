# Architecture overview

> [简体中文](../../developer-guide/architecture.md) · **English**

This page outlines Anomaly's architecture so you have a clear mental model before making changes. For an implementation-level reference on module ownership, dependencies, and thread boundaries, see `.agents/architecture.md`.

## Design principles

1. **Separate ownership domains**: Bootstrap, Runtime, rendering, UE5 integration, NTE integration, and the plugin host each manage their own lifecycle.
2. **Game-agnostic kernel**: The Runtime kernel knows nothing about a specific game; build-specific signatures, offsets, and validators belong to adapter Profiles.
3. **Single ownership and reverse teardown**: Every long-lived resource has one owner and shuts down deterministically in reverse dependency order.
4. **Pure C ABI boundary**: The public plugin interface is pure C ABI; C++ implementation types never cross the DLL boundary.
5. **Thread domain separation**: Game callbacks and render callbacks have distinct thread affinities and never share a callback path.
6. **One current contract**: Advance one testable module at a time. The repository exposes only the current contract and keeps no legacy ABI, manifest, or protocol adapter layers.

## Component model

```mermaid
flowchart TD
    Game["NTE / HTGame.exe"] --> Bootstrap["Bootstrap: dwmapi proxy"]
    Bootstrap --> Runtime["Runtime entry / RuntimeSession"]
    Runtime --> Graph["ServiceGraph"]
    Graph --> Platform["Windows platform services"]
    Graph --> Dispatch["Lifecycle / Game / Render / Worker Dispatcher"]
    Graph --> Hook["HookManager"]
    Graph --> Render["D3D11 / D3D12 rendering, input and UI"]
    Graph --> PluginHost["Plugin catalog and Runtime"]
    Graph --> Diagnostics["Logging / metrics / pipes / recovery"]
    Graph --> Repository["Repository index / network worker / update transactions"]
    Graph --> UE5["UE5 adapter"]
    UE5 --> NTE["NTE adapter"]
    NTE --> Profiles["Build Profile and validator"]
    PluginHost --> Scope["PluginScope and resource ledger"]
    Scope --> SDK["Versioned C service table"]
```

## Layers and dependency direction

Dependencies flow **downward** along declared interfaces. The Runtime kernel publishes interfaces to adapters and never includes NTE adapter headers. Cross-layer callbacks go through a Dispatcher rather than reaching into another layer's internal owners.

| Layer | Owns | Must not depend on |
| --- | --- | --- |
| Bootstrap | System DLL forwarding, Runtime discovery, launch requests | Configuration, scanning, hooks, plugins, UI |
| Runtime kernel | `RuntimeSession`, lifecycle state, `ServiceGraph`, stop propagation | UE5/NTE symbols, Direct3D details, plugin implementations |
| Platform services | Modules, memory, files, logging, worker primitives | NTE semantics, plugin policy |
| Plugin host | Catalog, compatibility, state machine, Scope, hot reload | Direct3D backends, fixed NTE addresses |
| Repository / updates | Signed index, bounded bundle, staging, rollback | Game objects, render submission, plugin callbacks |
| Render / input / UI | Swap chain lifecycle, input routing, UI services | Plugin discovery, package I/O, game update scheduling |
| UE5 adapter | Engine-generic world/object/name and game thread anchors | NTE-specific fields, plugin management |
| NTE adapter | Active Profile selection, feature gate, high-level NTE services | Runtime ownership decisions |
| Plugins | Plugin-owned state and callbacks | Internal headers, service graph changes, Runtime singletons |

## Thread domains

Every public callback declares a **single thread affinity**. Dispatcher tasks carry an owner, generation, cancellation state, and in-flight lease. Runtime code **must not** call plugin code while holding a service graph, plugin catalog, or hook manager lock.

| Domain | Primary work | Forbidden work |
| --- | --- | --- |
| Bootstrap | Resolve and start Runtime outside the loader lock | Long loops, plugin callbacks |
| Lifecycle | Service and plugin state transitions, reload commit, stop | Direct game object access or render submission |
| Game | UE5 / NTE tick and world events | Package scanning, synchronous file I/O |
| Render | D3D11 / D3D12 submission, UI drawing, texture uploads | DLL loading, plugin discovery, game updates |
| Worker | Hashing, scanning, parsing, compression, background computation | Pointers valid only on the game/render thread |
| Diagnostics | Parsing requests, collecting snapshots | Direct game/render mutation (use dispatch instead) |

## Ownership and lifecycle

`RuntimeSession` is the process-level owner of `ServiceGraph` and the stop source. Services start in dependency order and stop in reverse dependency order; even if a later service fails to start, every service that already started must still stop in reverse order.

### Process single-instance and attach coordination

- **Core single-instance ownership**: Inside `AnomalyStart`, before starting any service or hook, Core acquires a PID-named kernel object so different images cannot create separate Runtimes in the same process. Sessions inside the same Core image can stop and restart while ownership stays held across sessions (process-wide signatures and cached hooks remain owned by that image). A second Core image returns `ERROR_ALREADY_INITIALIZED`, which the launcher treats as "already attached" without terminating the game. Startup logs record the Core image address and bootstrap type so duplicate entry points can be distinguished.
- **External manual-map short-lived lock and `attach` records**: External manual-map entry points hold an additional short-lived lock named by target PID covering the entire "check existing image → map → start" sequence, preventing two launchers or injectors from passing the check at the same time. If startup times out while keeping the image mapped, the attach marker is also retained so a still-running Core is not mapped again. The `attach` entry in `anomaly-runtime.log` logs caller path, PID/TID, target PID, image address, and result, letting you tell apart repeated calls from one launcher, multiple launchers, or other external attachers — do not assume double-clicking solely from seeing two Runtime logs.
- **Stop propagation on launcher close**: When the launcher closes, the Controller's stop request must propagate to game capture and loader wait. Capture runs directly on that worker thread instead of spawning an unlinked thread that joins immediately; otherwise an old task can stay alive after the window closes and capture the next game launch. Cancellation applies before mapping begins; an already-running remote bootstrap must finish and return its result rather than freeing an image it is still using.

### Plugin generations and safe unload

Each plugin generation gets a host-created `PluginScope` that tracks every host resource it allocates (subscriptions, tasks, hooks, commands, UI callbacks, textures, patches, IPC endpoints). Unload runs in five steps:

1. Block new callbacks and cancel queued tasks;
2. Reclaim tracked resources in dependency-safe order;
3. Wait for callbacks still holding the current generation lease;
4. Call the plugin's `stop` / `unload`;
5. Unload the DLL only after both the resource ledger and in-flight count reach zero.

If draining times out, that generation is **quarantined** and its DLL stays mapped — executing code after unmapping its DLL is far more dangerous than keeping one isolated module resident.

## ABI boundary

The installed SDK uses only fixed-width integer fields, C-compatible structs, function tables, string views, and opaque handles. It **excludes** STL containers, C++ exceptions, RTTI objects, internal classes, and memory with ambiguous ownership.

The plugin ABI keeps a tiny lifecycle core and fetches independently versioned service tables via `query_service`. Consumers must validate `struct_size` and `service_version` before reading any table. Cross-plugin communication goes through `anomaly.ipc`, with resources bound to plugin ID and generation. See the [API reference](../api-reference/README.md) for full signatures.

## Source layout

```text
src/bootstrap/dwmapi/   Ultra-thin proxy entry, export forwarding, and Runtime bootstrap
src/runtime/            RuntimeSession, ServiceGraph, and thread domain dispatchers
src/services/           Structured logging, reliable storage, and other game-agnostic services
src/platform/           Windows modules, memory, pattern matching, configuration, and web services
src/diagnostics/        Pipes, command analysis, CrashReporter, and recovery
src/hook/               Owner-scoped HookManager and MinHook backend
src/render/             DXGI bridge, input, frame scheduling, UI resources, and glass capture planning
src/render/dx11/        D3D11 device, immediate context submission, texture uploads, and glass rendering
src/render/dx12/        D3D12 discovery, command queues, synchronization, texture transfers, and glass rendering
src/ui/                 Host UI services, management UI, and Win32 platform host
src/plugin/             Catalog, dependencies, Scope, Runtime, Shadow, and hot reload
src/repository/         Index, signatures, bundle, network worker, and atomic update transactions
src/game/ue5/           Build Profile, Symbol Resolver, and UE5 adapter
src/game/nte/           NTE Profile selection, degrade, and high-level service wiring
```

## Runtime directory boundaries

```text
Game\Binaries\Win64\
  dwmapi.dll                        Entry point and system export trampoline
  Anomaly\
    Anomaly.Core.dll                Analysis, memory API, D3D11 / D3D12 ImGui, plugin host
    anomaly.ini                     Platform, Profile directory, and development override config
    plugin-repositories.json        Third-party plugin channels and per-channel enablement state
    repository.json                 Profile update source and trust root
    profiles\                       NTE Profiles and migration templates
    profiles-local\                 Highest-priority local Profile overrides
    state\profiles\managed\         Signed Profiles published by the repository
    state\repository\               Plugin channel list and signed index cache
    .anomaly-plugin-transactions\   Staging / rollback temporary state for plugin installs
    state\update-rollback\          Previous usable generation of plugins and Profiles
    config\plugin-enablement.json   Global plugin enablement defaults and per-plugin overrides
    config\plugins\                 Plugin JSON settings managed by anomaly.config
    plugins\                        Standalone plugin packages, resources, and process isolation cache
    logs\anomaly-runtime.log        Runtime and pipe service log
    anomaly-platform.log            Platform and plugin log
    anomaly-imgui.ini               Floating window layout
```

The log directory is bounded by both size and age: `logs\anomaly-runtime.jsonl` rolls at 8 MiB (keeping 3 historical files), and `StructuredLogger` runs `PruneLogFiles` at startup and hourly — deleting files older than 3 days first, then pruning the oldest files until total `.log` / `.jsonl` usage is at most 48 MiB. The active jsonl file is never deleted. Any new log file with those extensions is pruned automatically; other files are untouched.

## Architecture checks

- A clean `configure → build → install` is the integration gate.
- The ABI snapshot freezes Windows x64 struct layouts and callback signatures.
- New services must declare dependencies and thread affinity explicitly.
- New NTE addresses require a Build Profile and a validator.
- New plugin-visible resources must register with the `PluginScope` ledger and implement teardown.
- The Present / Draw path must never scan packages, load DLLs, or drive game updates.

## Design decisions

The [design principles](#design-principles) and layer boundaries above are the core architecture decisions: single ownership, a game-agnostic Runtime kernel, a pure C ABI, thread domain separation, and a single current contract. Follow the matching [architecture checks](#architecture-checks) whenever adding a service, NTE address, or plugin-visible resource.
