# Building from source

> [简体中文](../../developer-guide/building.md) · **English**

## Requirements

- **Windows 10 / 11 x64**
- **Visual Studio 2022** C++ build tools (MSVC)
- **Windows SDK**
- **CMake 3.22+**
- **PowerShell 7+ (`pwsh`)** — required by `tools\*.ps1`, test tools, and release scripts

## The only supported build path

> [!IMPORTANT]
> The main repository supports **one** build path: CMake Preset `windows-vs2022` (configure) + `windows-relwithdebinfo` (build). CI, releases, and local development all use it. Do **not** create separate `cmake -S/-B`, NMake, Ninja, or stage-named build trees. [`CMakePresets.json`](../../../CMakePresets.json) is the single source of truth for build configuration.

### One command

`build.cmd` is a thin wrapper around the standard command sequence. By default it builds only the Runtime, Tools, and SDK targets and installs a ready-to-deploy `GameRuntime` tree:

```powershell
.\build.cmd
```

| Argument | Effect |
| --- | --- |
| (none) | Build Runtime, Tools, and SDK, then install a clean runtime package ready to deploy |
| `fixtures` | Also build development fixtures (`anomaly-platform-preview`, BetterPose, and the auto-combat test program) |
| `symbols` | Also generate linker PDBs and stage the Symbols component (local debugging only) |
| `testplugins` | Also build and install developer test plugin packages (`MapSpawnExporter`, `NteMovementHold`, `NteNavmeshDemo`, `NtePickupDemo`, `TeleportLandmarksProbe`); they belong to the separate `TestPlugins` component and never ship in a release |
| `package` | Also install Tools and SDK (plus Symbols when `symbols` is set) into `.build\windows-vs2022\package`, matching the release layout |

Arguments can be combined, for example `.\build.cmd fixtures package`. Development fixtures and PDBs are not part of the released components; they are skipped by default and built only when explicitly requested.

### Equivalent manual commands

```powershell
cmake --preset windows-vs2022
cmake --build --preset windows-relwithdebinfo --parallel
cmake --install .build\windows-vs2022 --config RelWithDebInfo `
  --prefix .build\windows-vs2022\game-package --component GameRuntime
```

Enable optional switches at configure time only when needed:
- `-DANOMALY_BUILD_TEST_FIXTURES=ON` (matches `fixtures`)
- `-DANOMALY_BUILD_SYMBOLS=ON` (matches `symbols`)
- `-DANOMALY_BUILD_TEST_PLUGINS=ON` (matches `testplugins`; requires an extra `--component TestPlugins` install step)

### Output locations

| Content | Path |
| --- | --- |
| Built tools and fixtures (CLI, validation tools, etc.) | `.build\windows-vs2022\bin\RelWithDebInfo` |
| Clean runtime package ready to deploy | `.build\windows-vs2022\game-package` |
| Release component staging directory (`build.cmd package`) | `.build\windows-vs2022\package\{runtime,tools,sdk}` |

See [Installation and updates](../user-guide/installation.md) for the runtime package layout. CLI and validation tools stay in `bin` and never enter the game runtime package.

## Preview UI (no game)

`anomaly-platform-preview.exe` is a development fixture that requires `ANOMALY_BUILD_TEST_FIXTURES` (`.\build.cmd fixtures`). Run it directly to preview and debug the UI and plugins in a standalone process using the same Platform and PluginManager path as inside the game.

- **Background and topmost**: The native menu bar offers green (`#00FF00`), white, and custom background colors without taking canvas space. The Window menu provides an Always on top toggle, and the window appears in the taskbar and Win+Tab. Green and non-topmost are the defaults; closing normally saves `[Preview] BackgroundColor` and `AlwaysOnTop` to `anomaly.ini`.
- **Plugin sync**: The preview mirrors the `GameRuntime` install list (DLLs, manifests, localization, and assets) and excludes `NO_RELEASE` examples and `TestPlugins` packages. Rebuilding the preview target refreshes the mirror and removes plugins no longer in the install list while preserving existing `anomaly.ini`, configuration, and runtime state.

To rebuild only the preview:

```powershell
cmake --preset windows-vs2022 -DANOMALY_BUILD_TEST_FIXTURES=ON
cmake --build --preset windows-relwithdebinfo --target anomaly-platform-preview --parallel
```

Rebuild the preview after changing host localization catalogs so the embedded message definitions match the catalogs; copying a newer catalog next to an older EXE can fail unknown-key validation and fall back to English.

## Release packaging

Produce the official component packages from the same build tree:

```powershell
pwsh -NoProfile -File .\tools\package_release.ps1 `
  -BuildDirectory .build\windows-vs2022 `
  -Version 1.0.0 `
  -OutputDirectory .build\release\1.0.0
```

This deterministically outputs three component ZIPs plus checksum and metadata files:

| Component ZIP | Contents |
| --- | --- |
| **Runtime** | Proxy, Core, configuration, bundled Profiles, default built-in plugin packages, and 1 example plugin package (`NteCombatDemo`); excludes developer test plugin packages (see `build.cmd testplugins`) |
| **SDK** | Headers, CMake package, and five examples (source + standalone CMake projects) |
| **Tools** | `anomaly-cli.exe`, offline theme editor `theme-editor/index.html`, and MCP adapter project `anomaly-mcp/` (without Python or dependencies) |

The output directory also includes `SHA256SUMS.txt`, `release-manifest.json`, and three SPDX 2.3 `sbom/*.spdx.json` files. The tag workflow publishes these three ZIPs with GitHub build provenance attestations. PDBs are not shipped in releases; use `build.cmd symbols` for local debugging.

## Tools package and source-only dev tools

The `Tools` release component contains these three items (plus license and copyright notices):

| Tool | Purpose |
| --- | --- |
| `anomaly-cli.exe` | Named-pipe diagnostic client |
| `theme-editor/index.html` | Offline theme layout editor |
| `anomaly-mcp/` | MCP adapter source, project config, and setup guide |

- `AnomalyLauncher.exe` ships with **Runtime**; `anomaly-platform-preview.exe` is a development fixture built only after `build.cmd fixtures`.
- See the bundled `anomaly-mcp/README.md` for installation and client configuration, or [Anomaly MCP](../../../tools/anomaly_mcp/README.md) in the source tree. Python and dependencies are provided by the user.
- `anomaly_inspect`, `anomaly-plugin`, `anomaly-profile`, `anomaly_abi_snapshot`, `anomaly_test_host`, and `anomaly_injector` are **source-only developer targets** — they are not bundled in `Tools.zip` and can be built individually on demand.

## Related

- [Architecture overview](architecture.md)
- [Contributing guide](contributing.md)
- [Plugin development](plugin-development.md)
