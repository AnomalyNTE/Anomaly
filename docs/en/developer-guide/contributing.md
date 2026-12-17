# Contributing guide

> [简体中文](../../developer-guide/contributing.md) · **English**

Contributions are welcome. This page summarizes the day-to-day workflow and the architecture rules that cannot be bent. **The authoritative collaboration guide is [`AGENTS.md`](../../../AGENTS.md) in the repository root** — read it before making changes.

## Delivery workflow

1. Run `git status --short --branch` before starting, and leave unrelated modified or untracked files untouched.
2. Identify the **module and public boundary** before editing. Keep changes minimal — do not mix in unrelated refactoring or reformatting.
3. Add or update validation in the **layer you changed**. Start with the narrowest relevant check, and widen scope only when crossing shared boundaries or changing the build graph, public ABI, or release packaging.
4. Run `git diff --check` before finishing, review your diff, and clearly state what validation you ran (or why it was skipped).

## Commit conventions

**Creating a Git commit is not required for every change** — only commit when explicitly requested by the user or task workflow. When committing, use **Conventional Commits**:

```text
fix(plugin): drain callbacks before unload
build(cmake): unify the local preset entry point
docs(sdk): document the config schema migration flow
```

- Stage explicit files only — **`git add -A` is forbidden**.
- Never rewrite others' commits, and never use `reset --hard` or a forced checkout to hide work.
- `.local/` is for local temporary fixtures only; never stage, commit, or force-add (`git add -f`) anything from `.local/`.

## Code boundaries that cannot be crossed

These rules come from [`AGENTS.md`](../../../AGENTS.md) and protect architectural integrity:

- **`src/bootstrap/dwmapi/`**: Must run **outside the loader lock**. Forward system exports and start Core asynchronously only — no configuration, hooks, UI, scanning, or plugin loading.
- **`src/runtime/`**: Owns session state, stop propagation, service lifecycle, and Dispatcher ownership. If startup fails partway through, services that already started must still stop in **reverse** dependency order.
- **`src/platform/`, `src/services/`, `src/diagnostics/`**: Stay **game-agnostic** — no dependency on NTE layouts or game-specific policy.
- **`src/game/ue5/` and `src/game/nte/`**: `ue5/` owns validated generic UE symbols; `nte/` selects the active Profile and Feature Gate by source priority. New offsets or signatures require a **Profile, validator, and degrade path** — never hardcode them in plugins or UI.
- **`src/plugin/`**: Owns the Catalog, packages, generations, Scope, hot reload, and fault isolation. Every plugin-visible resource must register in `PluginScope`, and callbacks must never outlive their generation lease.
- **`src/render/` and `src/ui/`**: Render callbacks **must not** scan packages, load DLLs, wait on lifecycle tasks, or perform synchronous file or network I/O.
- **`include/anomaly/sdk/`**: Public DLL boundary — pure C ABI only, with fixed-width types, opaque handles, clear ownership, and version / `struct_size` checks. Never expose STL, exceptions, RTTI, raw UE objects, `ImGuiContext*`, or internal headers.
- **Manual-map TLS-free Core rule**: `anomaly_core` runs via manual mapping and cannot carry loader-managed static TLS. Code linked into `anomaly_core` **must not** use `thread_local` or function-local dynamic-initialized statics (which pull in `_Init_thread_epoch`); use the FLS wrapper in [`include/anomaly/thread_local_value.hpp`](../../../include/anomaly/thread_local_value.hpp) instead. Register any new target linked into Core in `ANOMALY_MANUAL_MAP_TLS_FREE_TARGETS` in the root `CMakeLists.txt`, and verify the built core image has no `.tls` section and an empty TLS directory.

See the [architecture overview](architecture.md) and `.agents/architecture.md` for the full module, thread, and impact map.

## Build and validation

The main repository uses the `windows-vs2022` (configure) and `windows-relwithdebinfo` (build) presets; `build.cmd` wraps the exact same CI command sequence. Creating temporary NMake, Ninja, `build/`, or phase-named main build trees is **forbidden**. See [Building from source](building.md) for commands.

## Live targets and data safety

> [!CAUTION]
> Live process tools are for explicitly authorized diagnostics only — never use them for routine validation. `anomaly-cli` `write` / `patch` / `protect` / `alloc` / `free` modify other processes, require explicit authorization, and must target **only a test process you own**. Profile rescans and entity scans are mostly reads, but still require an explicit request and an active Profile context.

Logs, dumps, Profile data, and diagnostic bundles can contain sensitive data; review and redact before sharing.

## Keeping docs in sync

- Update the [user guide](../user-guide/README.md) for user-visible behavior changes.
- Update the [API reference](../api-reference/README.md) for public interface changes.
- Document stable contracts and workflows; leave volatile values (fingerprints, release manifests) in code and build outputs so docs do not drift.
