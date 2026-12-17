# Anomaly Documentation

> [简体中文](../README.md) · **English**

Pick the section that fits what you are trying to do:

## 📘 [User guide](user-guide/README.md)

**For players and everyday users**: installing, launching, toggling plugins, hot-loading mods, theming, and troubleshooting.

- [Installation and updates](user-guide/installation.md) — download, inject/proxy mode, and launcher updates
- [Quickstart](user-guide/quickstart.md) — press `Insert` in game and turn on your first plugins
- [Built-in plugins](user-guide/built-in-plugins.md) — what each bundled plugin does and how to use it
- [BetterPose × Blender bridge](user-guide/better-pose-blender.md) — live pose and camera syncing with Blender
- [Third-party plugins](user-guide/third-party-plugins.md) — install, update, and manage plugin sources in game
- [Mods](user-guide/mods.md) — hot-loading mods, organizing groups, and downloading from GameBanana
- [Themes and backgrounds](user-guide/theme.md) — palettes, custom wallpapers, stickers, and the offline editor
- [Configuration reference](user-guide/configuration.md) — hotkeys, language, and config files
- [NTE Build Profile](user-guide/nte-profiles.md) — why some features gray out after a game update
- [Diagnostics CLI](user-guide/diagnostics-cli.md) — inspect runtime state with `anomaly-cli`
- [Troubleshooting and FAQ](user-guide/troubleshooting.md) — fixes for missing UI, crashes, and plugin errors

## 🛠️ [Developer guide](developer-guide/README.md)

**For plugin authors and contributors**: building from source, architecture, writing and shipping plugins.

- [Building from source](developer-guide/building.md) — setup, `build.cmd`, verification, and release packaging
- [Architecture overview](developer-guide/architecture.md) — thread domains, service ownership, and module boundaries
- [Plugin development](developer-guide/plugin-development.md) — build a C/C++ plugin from scratch
- [Distributing third-party plugins](developer-guide/plugin-distribution.md) — package ZIPs and publish a plugin source
- [Contributing guide](developer-guide/contributing.md) — workflow, code boundaries, and validation rules

## 📑 [API reference](api-reference/README.md)

**For plugin authors**: complete pure-C ABI v1 reference.

- [Conventions and service index](api-reference/README.md)
- [Lifecycle and core services](api-reference/lifecycle-and-core.md)
- [Platform services (log, config, JSON, Profile, mods, etc.)](api-reference/platform-services.md)
- [Interop and memory](api-reference/interop-and-memory.md)
- [Plugin IPC](api-reference/ipc.md)
- [UI and GPU texture services](api-reference/ui-services.md)
- [UE5 services](api-reference/ue5-services.md)
- [NTE services](api-reference/nte-services.md)
- [Local web service](api-reference/web.md)
- [WebSocket service](api-reference/websocket.md)
- [Manifest and capabilities](api-reference/manifest-and-capabilities.md)

---

> Public ABI headers (`include/anomaly/sdk/`) and schemas (`schemas/`) are always the source of truth. The Chinese edition lives at [`docs/`](../README.md) and mirrors these pages one-to-one.
