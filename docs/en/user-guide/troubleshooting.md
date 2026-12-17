# Troubleshooting and FAQ

> [简体中文](../../user-guide/troubleshooting.md) · **English**

Jump straight to the symptom you're seeing. When in doubt, these three log files are your best starting point:

- `Anomaly\logs\anomaly-runtime.log` — Runtime startup status, game PID, and diagnostic pipe name.
- `Anomaly\logs\anomaly-runtime.jsonl` — structured log, auto-rotated by size (`.1`…`.3` are older files).
- `Anomaly\anomaly-platform.log` — UI, plugin, and platform service log.

> [!NOTE]
> Old logs are deleted automatically (older than 3 days or pushing the folder over 48 MiB, checked at startup and every hour). Copy logs out early if you want to keep them for a bug report.

## Install and launcher

### Install still fails after picking a folder

Check three things:

- **Game directory** must be the **folder that directly contains `HTGame.exe`**, not the top-level `Neverness To Everness` folder.
- `AnomalyLauncher.exe`, `dwmapi.dll`, and `Anomaly\Anomaly.Core.dll` must all stay together from the same extracted Runtime ZIP — don't move the launcher EXE by itself.
- Exit the game before updating a Proxy install so the old files aren't locked.

### Launcher says "Conflict"

The game directory already has another tool's `dwmapi.dll`, or both `dwmapi.dll` and `dwmapi.dll.disabled` exist at the same time. The launcher won't overwrite or delete them for you — check which tool owns the file and keep only one (Anomaly and RE-UE4SS cannot share `dwmapi.dll`).

### "Launch and attach" is grayed out

**Launch and attach** under **Launch → Inject mode** only attaches to a freshly launched game. If a running `HTGame.exe` is already listed, click **Inject into running process** instead — or close the game first to start fresh.

### "Inject into running process" is grayed out

Click the refresh button next to the status row to rescan. If `HTGame.exe` shows up as unattachable, it's usually a privilege mismatch (the game was launched as administrator — run `AnomalyLauncher.exe` as administrator too) or the process is not x64.

### Injection into running process fails

Check the Win32 error code and stage in the error message. Your running game won't be closed or restarted, so you can:

- Run `AnomalyLauncher.exe` as **administrator** and try again (most common fix when the game runs elevated);
- Retry once, or exit the game and use **Launch and attach** instead;
- Switch to **Proxy mode** if the game blocks process handles from startup.

## Interface and rendering

### Pressing `Insert` does nothing

Check in order:

1. **Confirm Runtime loaded**: check whether `Anomaly\logs\anomaly-runtime.log` was created and shows the game PID. If not, see "No logs are generated" below.
2. **Confirm the toggle key**: check **Anomaly Launcher > Startup settings**, or `[Platform] ToggleKey` in `Anomaly\anomaly.ini` (Win32 virtual-key code; default `45` = `Insert`).
3. **Confirm the platform is enabled**: in `anomaly.ini`, `[Platform]` should have `Enabled=1` and `Embedded=1` (`Visible=0` is normal — it just means the menu starts hidden).
4. **Proxy mode users**: make sure `dwmapi.dll` is right next to `HTGame.exe`, is not renamed to `dwmapi.dll.disabled`, and doesn't conflict with RE-UE4SS.

### Black screen, crash, or D3D12 Present error with DLSS / Frame Generation

**Quick workaround**: exit the game, open `Anomaly\anomaly.ini`, and set the following under `[Platform]`:

```ini
Embedded=0
AttachToProcessWindow=1
```

Save and restart the game. This switches Anomaly to its separate-window overlay backend, bypassing the embedded swap-chain present path (note: mouse input and exclusive-fullscreen coverage behave a little differently in this mode).

**If you're diagnosing or reporting the issue**:

- Test DLSS Super Resolution and Frame Generation separately, as well as toggling settings or changing resolution in-game.
- `E_ABORT` alone only means the present call was aborted — it doesn't pinpoint the failing component. Include `Anomaly\logs`, `Anomaly\crashes`, and the game's crash report when investigating.

### No logs are generated / Runtime didn't load

- **Proxy mode**: make sure the `dwmapi.dll` in your game folder is Anomaly's (not the Windows system DLL) and that the game actually loads `dwmapi.dll` from its directory.
- **Inject mode**: if the game restricts process handles from the moment it starts, switch to **Proxy mode**.

### Conflict with RE-UE4SS

Both Anomaly and RE-UE4SS use `dwmapi.dll` in the game folder, so only one can live there (Anomaly does not load `UE4SS.dll`). If you want to keep RE-UE4SS in the game folder, use Anomaly's **Inject mode** instead.

## Third-party plugin download and updates

### The "Available" page is empty

1. Open **Plugins > Third-party plugins** and verify the master switch, at least one source, and its HTTPS URL are enabled.
2. Click **Apply**, go back to **Available**, and click refresh in the top-right corner.
3. If a source is offline, you may only see the last cached list (or an empty page on first use).
4. A single missing plugin usually means its entry in `pluginmaster.json` is missing a required field or has an invalid ID / SemVer format.

### Installation or update fails

Read the error line right under the plugin first, then check `Anomaly\anomaly-platform.log`. Common errors:

- `plugin package URL must use HTTPS` — the download URL isn't HTTPS or is invalid.
- `manifest id/version does not match` — the catalog and the ZIP's `manifest.json` are out of sync.
- `package has no manifest.json at its root` — the ZIP has an extra wrapper folder around `manifest.json`.
- `manifest plugin API does not match` / `not published for this game` — the plugin doesn't support your Runtime version or game.
- **Missing dependency** — the installer doesn't auto-download dependencies; install the required plugin from **Available** first.

See [Third-party plugins](third-party-plugins.md) for the full guide.

## Plugins

### A plugin won't load

- A plugin must be a **folder package containing `manifest.json`** (loose DLLs and folders without a manifest are ignored).
- Check the plugin's **status reason** on the **Plugins** page. Common rejection reasons:
  - **unknown capability** — the manifest declares a capability Anomaly doesn't recognize.
  - **required service missing mapping / capability** — a required service is missing its matching capability.
  - **DLL preflight conflict** — a module with the same name is already loaded, or a native dependency conflict can't be isolated.

For capability-to-service mappings, see [Plugin development](../developer-guide/plugin-development.md) and [Manifest and capabilities](../api-reference/manifest-and-capabilities.md).

### Plugin loaded, but some features are grayed out / unavailable

This is usually [Feature degradation](nte-profiles.md#feature-degradation): the active Profile is missing a declaration, or symbol/layout/ABI validation didn't pass for this game build. The plugin still loads, while affected features stay `unavailable`.

Check which features are affected under **Diagnostics > Developer > NTE Compatibility** or by running the CLI `ue` command.

### Strange behavior after reloading plugins

- Updating one plugin reloads only that plugin **and any plugins that depend on it**; use **Reload all** to reload everything.
- If an older version of a plugin doesn't finish shutting down in time during a reload, Anomaly safely leaves its DLL in memory until you exit the game rather than forcibly unloading it (which could crash the game). Restart the game to clear it out completely.

## CLI and diagnostics

### `anomaly-cli` can't connect

- Make sure `--pid` is the **game process** PID (check `anomaly-runtime.log`).
- The pipe is restricted to the **same Windows user** (ACL). A normal non-admin terminal works even if the game is running as administrator (the Runtime exposes the pipe at medium integrity).
- Getting `pipe connection failed: 5` even with the right PID? Confirm you're on the same Windows user, then check whether `anomaly-cli.exe` was marked low integrity (common for freshly downloaded EXEs). Fix it with:
  ```powershell
  icacls <path>\anomaly-cli.exe /setintegritylevel Medium
  ```
- Confirm `[Analyzer] PipePrefix` in `anomaly.ini` matches what you expect.

### A command returns an error

`error.code` and `error.message` in the response are stable error identifiers. Memory write commands require the target memory page to be present and writable.

## Configuration

### Changed `Language` but nothing changed

`Language` changes take effect only after you **restart the process**. Valid values are `auto`, `en-US`, and `zh-CN`.

### Where are saved plugin settings?

- Per-plugin JSON settings saved via `anomaly.config`: `Anomaly\config\plugins\`
- Global plugin enable/disable state: `Anomaly\config\plugin-enablement.json`

## Crashes

- When the crash reporter is active, unhandled exceptions write a `MiniDumpNormal` plus sidecar metadata.
- If the system `DbgHelp` / `DbgCore` libraries are unavailable, Anomaly disables crash dumps only and still starts normally; `crash_reporter.disabled` in the log records the load error code.

> [!CAUTION]
> Diagnostic bundles, crash dumps, and Profile data may contain sensitive information. Review and redact them before sharing.

## Still stuck?

- Double-check [Installation and updates](installation.md), [Third-party plugins](third-party-plugins.md), and [Configuration reference](configuration.md).
- For build or development issues, see the [developer documentation](../developer-guide/README.md).
