# User Guide

> [简体中文](../../user-guide/README.md) · **English**

Everything here is for everyday Anomaly users: installing, turning on plugins, hot-loading mods, customizing the look, and fixing common hiccups. If you want to build from source or write plugins, head to the [Developer guide](../developer-guide/README.md).

## Suggested reading order

1. [Installation and updates](installation.md) — grab the right ZIP, attach to the game, and update through the launcher.
2. [Quickstart](quickstart.md) — press `Insert` in game, accept the notice, and enable your first plugins.
3. [Built-in plugins](built-in-plugins.md) — what all 49 bundled plugins do and how to use them.
4. [BetterPose × Blender bridge](better-pose-blender.md) — link your in-game rig and camera directly to Blender.
5. [Third-party plugins](third-party-plugins.md) — browse, install, update, and manage plugin sources in game.
6. [Mods](mods.md) — manage and hot-load `.pak` mods without restarting the game.
7. [Themes and backgrounds](theme.md) — switch palettes (default: Milk Frog / Naiwa), add wallpapers and stickers, or use the offline layout editor.
8. [Configuration reference](configuration.md) — change hotkeys, language, and find where settings live.
9. [Troubleshooting and FAQ](troubleshooting.md) — fixes for missing UI, failed downloads, crashes, and conflicts.
10. [NTE Build Profile](nte-profiles.md) — why some features gray out after a game patch and how to check their status.
11. [Diagnostics CLI](diagnostics-cli.md) — command-line tool for inspecting runtime state when debugging.

## Plain-English glossary

| Term | What it actually means |
| --- | --- |
| **Runtime / Core** | `Anomaly.Core.dll` running inside the game process; it hosts the menu and all plugins. |
| **Inject mode** | The default launch method: attaches Core on demand without putting any files in your game folder. |
| **Proxy mode** | Optional install method: places `dwmapi.dll` in the game folder so normal game shortcuts load Anomaly automatically. |
| **Plugin** | A folder containing `manifest.json` and `plugin.dll` that can be toggled and reloaded in game. |
| **Plugin source** | An online catalog URL (`pluginmaster.json`) that populates the **Available** tab with third-party plugins. |
| **Profile** | A compatibility map that tells Anomaly where coordinates, HP, entities, and other game data live in the current game build. |

> Please read the disclaimer in the root [README](../../../README.en.md) before using Anomaly.
