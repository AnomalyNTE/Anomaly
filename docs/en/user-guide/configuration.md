# Configuration reference

> [简体中文](../../user-guide/configuration.md) · **English**

Anomaly's everyday settings live in `Anomaly\anomaly.ini`. Most common options can also be changed directly in the launcher or the in-game Settings page without editing files by hand.

> [!NOTE]
> Game signatures and structure offsets are **not** in `anomaly.ini` — they live in the [NTE Build Profile](nte-profiles.md). `anomaly.ini` only controls hotkeys, language, performance tuning, and directory paths.

## Everyday settings

### Hotkeys

Anomaly provides two global hotkeys. The easiest way to change them is under **Anomaly Launcher > Startup settings** (click and press the key you want), or you can edit `[Platform]` in `anomaly.ini` and restart the Runtime:

| Action | Default key | `anomaly.ini` key | What it does |
| --- | --- | --- | --- |
| Show / collapse UI | `Insert` | `ToggleKey=45` | Expands or collapses all unlocked menu windows (use the title-bar lock button to keep a single window open) |
| Hide / restore everything | `Delete` | `HideAllKey=46` | Independently hides or restores all Anomaly windows and overlays, including locked windows and ESP |

The two keys work independently: pressing `Insert` while hidden updates the menu state in the background, so restoring with `Delete` shows the latest state. Pressing both keys toggles both states. They cannot share the same key (if manually set to the same key in the INI, menu toggle takes priority).

`ToggleKey` and `HideAllKey` use Win32 virtual-key codes. Common values (see Microsoft's [Virtual-Key Codes](https://learn.microsoft.com/windows/win32/inputdev/virtual-key-codes) for the full list):

| Key | Decimal code |
| --- | --- |
| `Insert` (default) | `45` |
| `Delete` (hide-all default) | `46` |
| `Home` | `36` |
| `End` | `35` |
| `F1` | `112` |

### Language

Set `Language` under `[Platform]` to one of three values:

- `auto` — matches your Windows user language at process startup (default).
- `en-US` — English.
- `zh-CN` — Simplified Chinese.

> [!NOTE]
> Changing `Language` requires **restarting the affected process**. The launcher has its own language selector on its **Settings** page, which applies immediately without a restart.

### Interface layout and theme

- The in-game main window is draggable and resizable, with its position and size saved in `Anomaly\anomaly-imgui.ini`. It opens centered at `1040×700` on first use. The main management window has no close button, and any closed state left by an older version is automatically repaired on startup.
- Color palettes are chosen under **Settings > Interface > Color palette** (**Naiwa / Milk Frog is the default**). Background images and stickers live in `Anomaly\config\themes\` (`layout.json` is shared across palettes, `<palette>.json` is palette-specific). Only the Naiwa preset (`naiwa.json` and its stickers) ships out of the box; other files are created the first time you customize a background or sticker. See [Themes and backgrounds](theme.md) for details.

### Third-party plugin sources (`plugin-repositories.json`)

For day-to-day plugin installation, updates, and removal, see [Third-party plugins](third-party-plugins.md). Source URLs are stored in `Anomaly\plugin-repositories.json`, which ships with one enabled GitHub index (check the file in your package for the exact URL):

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "allowInsecureSources": false,
  "repositories": [
    {
      "url": "https://example.com/pluginmaster.json",
      "enabled": true
    }
  ]
}
```

- Sources and download URLs must use HTTPS by default. `file://` is for local testing only and requires `"allowInsecureSources": true`.
- Applying changes in **Plugins > Third-party plugins** refreshes the catalog immediately without restarting the Runtime. If a refresh fails, the last successful list stays visible.
- Installing downloads the package fresh and verifies the ZIP paths, manifest ID, version, game, Plugin API, and entry DLL. Uninstalling removes only the plugin package and keeps its settings in `Anomaly\config\plugins\`.

## Complete `anomaly.ini` reference

Default configuration:

```ini
[Platform]
Enabled=1
Visible=0
Embedded=1
AttachToProcessWindow=1
ToggleKey=45
HideAllKey=46
Language=auto
PluginDirectory=plugins

[Performance]
UpdateSlowMilliseconds=2
DrawSlowMilliseconds=4
PlayerSnapshotTickInterval=1
EntitySnapshotTickInterval=1
ActorSnapshotTickInterval=60

[Profiles]
Game=nte
Directory=profiles
LocalDirectory=profiles-local
ManagedDirectory=state/profiles/managed

[Analyzer]
PipePrefix=Anomaly
MaxScanResults=1024
```

### [Platform]

| Field | Default | Description |
| --- | --- | --- |
| `Enabled` | `1` | Enables or disables the platform (UI and plugin host). |
| `Visible` | `0` | Whether the UI opens automatically at startup (`0` = hidden until you press `Insert`). |
| `Embedded` | `1` | `1` enables D3D12 swapchain embedded mode (in-game overlay). |
| `AttachToProcessWindow` | `1` | Only applies when embedded mode is off and the Win32 fallback backend is used; the standalone demo always uses a normal window. |
| `ToggleKey` | `45` | Virtual-key code to show / collapse the UI (`45` = `Insert`). |
| `HideAllKey` | `46` | Virtual-key code to hide / restore all windows and overlays (`46` = `Delete`). Must differ from `ToggleKey`. |
| `Language` | `auto` | UI language (`auto` / `en-US` / `zh-CN`). |
| `PluginDirectory` | `plugins` | Plugin directory relative to `Anomaly\`. |

### [Performance]

| Field | Default | Description |
| --- | --- | --- |
| `UpdateSlowMilliseconds` | `2` | Threshold (ms) for flagging a plugin `on_update` callback as slow. |
| `DrawSlowMilliseconds` | `4` | Threshold (ms) for flagging a plugin `on_draw` callback as slow. |
| `PlayerSnapshotTickInterval` | `1` | Sampling interval (ticks) for the player snapshot. |
| `EntitySnapshotTickInterval` | `1` | Sampling interval (ticks) for entity snapshots. |
| `ActorSnapshotTickInterval` | `60` | Rescan interval (ticks) for the whole-level actor snapshot. Raise it to reduce scan cost, or lower it to reflect spawned/destroyed actors sooner. |

### [Profiles]

| Field | Default | Description |
| --- | --- | --- |
| `Game` | `nte` | Current game identifier. |
| `Directory` | `profiles` | Profile directory shipped with the runtime package. |
| `LocalDirectory` | `profiles-local` | Local Profile override directory (highest priority). |
| `ManagedDirectory` | `state/profiles/managed` | Profile directory delivered by an update source (middle priority). |

The Runtime picks one active Profile in order: **local override > update source > bundled**. See [NTE Build Profile](nte-profiles.md).

### [Analyzer]

| Field | Default | Description |
| --- | --- | --- |
| `PipePrefix` | `Anomaly` | Named pipe prefix for the diagnostics protocol. Note: `anomaly-cli.exe` always connects to `Anomaly-<PID>`, so changing this prevents the CLI from connecting directly. |
| `MaxScanResults` | `1024` | Maximum hits returned by a single signature scan. |

---

## Advanced configuration (most users can skip this)

The two files below are only for maintainers running signed Profile feeds or advanced users chaining external DLL hosts. Regular users do not need to touch them.

### Signed update source (`repository.json`)

`Anomaly\repository.json` configures the Runtime's signed Profile update source. It ships disabled (`"enabled": false`) with no preset URLs or trust keys:

```json
{
  "schemaVersion": 1,
  "enabled": false,
  "allowFileSources": false,
  "withdrawalPolicy": "block-new",
  "freshness": {
    "maximumClockSkewSeconds": 300,
    "maximumIndexAgeSeconds": 86400,
    "maximumOfflineAgeSeconds": 604800,
    "downgradePolicy": "reject"
  },
  "sources": [],
  "trustKeys": []
}
```

To enable it, you must configure both `sources` and `trustKeys`.

### External host DLLs (`config\hosts.json`)

Some external hosts must install hooks before the game creates its graphics device. The Runtime provides an early load point at the very start of core initialization, separate from the plugin system, configured via `Anomaly\config\hosts.json`:

```json
{
  "schemaVersion": 1,
  "hosts": [
    "D:\\Hosts\\example-host.dll",
    "%LOCALAPPDATA%\\ExampleHost\\host.dll",
    { "path": "..\\Example\\plugin-host.dll", "enabled": false }
  ]
}
```

- `schemaVersion`: only `1` is accepted (defaults to `1` if omitted).
- `hosts`: loaded in array order. Each entry is a path string or `{ "path": ..., "enabled": false }` to keep it disabled.
- Paths: `%ENV%` variables expand; relative paths resolve against `Anomaly\`; duplicate paths (case-insensitive) load only once.
- If the file is missing, `hosts` is empty, or every entry is disabled, the loader returns immediately with no JSON parse and no log output.
- **Scope**: process-start bootstrap only (via the `dwmapi.dll` proxy). Live injection (`anomaly-inject --pid`) always skips it because the device and swapchain already exist.
- **Loading**: uses `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)` so each host resolves dependencies from its own directory first, then pins the module with `GET_MODULE_HANDLE_EX_FLAG_PIN` so it is never unloaded. A single failure does not affect other entries or Runtime startup.
- Keep each host's original filename — do not rename it to a proxy name (`dxgi.dll`, `dwmapi.dll`, etc.), which would conflict with other tools.

Log events are written to `Anomaly\logs\anomaly-runtime.log` (or `event_id` in `anomaly-runtime.jsonl`):

| Event | Meaning |
| --- | --- |
| `hosts.payload.loaded` | Loaded successfully (`pinned=true`) |
| `hosts.payload.skipped` | Not a process-start bootstrap; skipped |
| `hosts.payload.missing` / `hosts.payload.failed` | File missing / `LoadLibrary` failed |
| `hosts.config.invalid` | Invalid JSON or wrong structure |
| `hosts.config.legacy_ignored` | Legacy `hosts.txt` found and ignored |

## Related

- [NTE Build Profile](nte-profiles.md) — signatures and structure offsets
- [Themes and backgrounds](theme.md) — palettes, wallpapers, and stickers
- [Persisting plugin settings](../developer-guide/plugin-development.md) — per-plugin JSON settings live in `Anomaly\config\plugins\`
