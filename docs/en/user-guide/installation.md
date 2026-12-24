# Installation and updates

> [简体中文](../../user-guide/installation.md) · **English**

You don't need to build anything from source. Download the Runtime ZIP, extract it completely, and use the launcher to attach to the game.

Anomaly supports two ways to load into the game:

- **Inject mode (recommended, default)**: injects Core directly into `HTGame.exe` and **writes nothing into your game folder** — clean and conflict-free.
- **Proxy mode (optional)**: installs `dwmapi.dll` and `Anomaly\` into the game folder so Anomaly loads automatically whenever you start the game from a normal shortcut.

> [!CAUTION]
> Anomaly enters the game process and reads or modifies runtime state. Read the disclaimer in the root [README](../../../README.en.md) before use.

## 1. Download and extract the Runtime package

A GitHub release usually includes several ZIP files. For everyday use, you only need:

```text
Anomaly-<version>-runtime.zip
```

> `sdk.zip` is for plugin developers, and `tools.zip` contains the diagnostic CLI, offline theme editor, and MCP adapter project. Neither replaces the Runtime package.
>
> If you want to use Anomaly MCP, also download `Anomaly-<version>-tools.zip` and follow its `anomaly-mcp/README.md` to set up the adapter (Python and dependencies are not bundled; see [Anomaly MCP](../../../tools/anomaly_mcp/README.md) in the repo).

**Extract the entire ZIP** into a normal folder. Do not run it from inside the archive, and do not pull out `AnomalyLauncher.exe` by itself — the launcher relies on `dwmapi.dll` and the `Anomaly\` folder right next to it.

The extracted folder contains:

```text
AnomalyLauncher.exe          Launcher (inject, install, and update)
dwmapi.dll                   Proxy entry DLL used by Proxy mode
Anomaly\
  Anomaly.Core.dll           Runtime core
  anomaly.ini
  repository.json
  plugin-repositories.json
  assets\
  locales\
  profiles\
  plugins\                   Built-in plugins shipped with the Runtime
```

If you build from source, the equivalent folder is `.build\windows-vs2022\game-package` (see [Building from source](../developer-guide/building.md)).

## 2. Connect to the game

### Option A: Inject mode (recommended)

Inject mode leaves your game directory untouched. You don't need to copy `AnomalyLauncher.exe` into the game folder, just keep the extracted folder intact so the launcher can load Core and Profiles from it.

1. Close any older `AnomalyLauncher.exe` that is still running.
2. Run the extracted `AnomalyLauncher.exe` (allow the UAC prompt if it appears).
3. On the **Launch** page, check both paths (use the button on the right to reselect if auto-detection missed):
   - **Launcher directory**: select `NTELauncher.exe` for Mainland China, or an `NTE*Launcher.exe` regional launcher for Global, including Taiwan's `NTETWLauncher.exe`. Auto-detection checks saved paths, running launchers, the registry and common install locations, then looks nearby for a game directory containing `HTGame.exe`.
   - **Game directory**: points to the **folder that directly contains `HTGame.exe`**, not the top-level game install root. Typically:
     ```text
     Neverness To Everness\Client\WindowsNoEditor\HT\Binaries\Win64\
     ```
4. Keep the default **Inject mode** selected and click the button that matches your game state:
   - **Game is not running**: click **Launch and attach** — Anomaly starts the selected official launcher and attaches to the newly launched `HTGame.exe`.
   - **Game is already running**: click **Inject into running process** — injects Core without restarting the game (if injection fails, the game keeps running untouched).
5. Enter the game and press **`Insert`** to open the Anomaly menu.

> [!TIP]
> - **Launch and attach** and **Inject into running process** are mutually exclusive: when a running `HTGame.exe` is detected, **Launch and attach** is disabled; when no game is running, **Inject into running process** is disabled.
> - **Inject mode** and **Proxy mode** are also mutually exclusive: if Proxy mode is enabled, both inject buttons are disabled. Click **Disable** under **Launch → Proxy mode** first.
> - If the game restricts process handles from startup and injection fails, use **Proxy mode** below instead.

### Option B: Proxy mode (optional)

Use Proxy mode if you want Anomaly to load automatically whenever you launch the game from its normal shortcut. The trade-off is that `dwmapi.dll` and `Anomaly\` are placed in your game folder, and they cannot coexist with another `dwmapi.dll` proxy such as RE-UE4SS.

1. Exit the game and the official launcher first.
2. Open `AnomalyLauncher.exe`, confirm **Game directory** points to the folder containing `HTGame.exe`, and switch to **Launch → Proxy mode**.
3. Once the status shows "Not installed", click **Install** and wait until it changes to "Enabled" before closing the launcher.
4. Start the game normally, then press **`Insert`** in-game to open the menu.

After installation, your `Win64\` folder will contain at least:

```text
Win64\
  HTGame.exe
  dwmapi.dll
  Anomaly\
    Anomaly.Core.dll
```

#### Disabling and uninstalling (Proxy mode)

- **Temporarily disable**: exit the game and click **Disable** under **Launch → Proxy mode**. This renames `dwmapi.dll` to `dwmapi.dll.disabled` (click **Enable** to turn it back on). It only affects the **next** launch and does not unload a running Runtime.
- **Uninstall**: exit the game, click **Uninstall** under **Launch → Proxy mode**, review the path and scope, and confirm. This deletes `dwmapi.dll` (or `dwmapi.dll.disabled`) and the entire `Anomaly\` folder in the game directory, including settings, plugins, and runtime data. Use **Disable** if you only want a temporary pause.

#### Manual install without the launcher

For a clean install without the launcher, exit the game and copy `dwmapi.dll` and the entire `Anomaly\` folder next to `HTGame.exe`.

If a `dwmapi.dll` is already there, check which tool owns it before touching anything — never overwrite an unknown file. For updating an existing install, use the launcher so your settings and custom plugins aren't overwritten.

#### Conflicts with RE-UE4SS and manual cleanup

Both Anomaly and RE-UE4SS use `dwmapi.dll` in the game folder and cannot coexist there. If the launcher finds an unrecognized `dwmapi.dll`, or sees both `dwmapi.dll` and `dwmapi.dll.disabled` at once, it reports **Conflict** and refuses to overwrite anything.

To clean up manually:

1. Exit the game and the launcher.
2. Delete only the `dwmapi.dll` or `dwmapi.dll.disabled` that belongs to Anomaly (do not delete files from other tools).
3. Delete `Anomaly\` in the game directory (back up your settings or custom plugins first if needed).
4. To clear the launcher's saved paths as well, delete `AnomalyLauncher.json` in your extracted folder.

### Confirming Anomaly loaded

After starting the game, two log files should appear and record the game PID:

- `Anomaly\logs\anomaly-runtime.log` — Core startup status, game PID, and diagnostic pipe info.
- `Anomaly\anomaly-platform.log` — UI, plugin, and platform service logs.

Structured logs under `Anomaly\logs\` rotate by size, and old logs (older than 3 days or pushing the folder over 48 MiB) are deleted automatically. Copy out any logs you want to keep before they age out.

If pressing `Insert` does nothing, check whether those two files exist and see [Troubleshooting and FAQ](troubleshooting.md).

## 3. Updating Anomaly

### Option A: Auto-update in the launcher (recommended)

`AnomalyLauncher.exe` checks GitHub for newer releases automatically on startup:

1. When a newer release is found, a dialog shows your current version, the release **notes**, and two buttons: **Skip this version** and **Update to x.y.z**.
2. Nothing downloads until you click **Update to x.y.z**. It downloads `Anomaly-<version>-runtime.zip` (with a progress bar and **Cancel** button — cancelling is safe and leaves the update available), extracts it over the current folder, and restarts the launcher.
3. Clicking **Skip this version** hides the popup for that release (stored in `AnomalyLauncher.json`), while the top bar (Launch / Mods / Settings) still shows "Version x.y.z is available" so you can reopen the dialog anytime. You can also check manually under **Settings → Updates** (if GitHub returns an HTTP 403 rate limit, the page tells you and links to the release page).
4. Turn off **Check for updates automatically** under **Settings → Updates** to keep the launcher offline.

Auto-updates replace only the files shipped in the package and keep your personal files:

- `AnomalyLauncher.json`
- `Anomaly\anomaly.ini`, `repository.json`, `plugin-repositories.json`
- `Anomaly\config\`, `state\`, `logs\`, `crashes\`

> [!NOTE]
> Auto-update only updates **this extracted folder**. If you installed Anomaly into the game folder with **Proxy mode**, also click **Update** under **Launch → Proxy mode** after the new launcher restarts.

#### Mirrors, verification, and direct-download fallbacks

- **Update checks** query GitHub first, then fall back to these gh-proxy mirrors and save the working endpoint to `update.endpoint` in `AnomalyLauncher.json` for next time:
  ```text
  https://v4.gh-proxy.org/<original url>
  https://gh-proxy.org/<original url>
  https://v6.gh-proxy.org/<original url>
  https://cdn.gh-proxy.org/<original url>
  https://axisnow.gh-proxy.org/<original url>
  ```
- **The package itself never goes through mirrors**: it downloads directly from the `github.com` release asset URL and is extracted only after its file size and **SHA-256** (GitHub asset digest) match (logged to `Anomaly\logs\launcher-update.log`). Packages without a valid size or SHA-256 must be downloaded manually from the release page.
- **Can't reach `github.com`?** The update dialog also includes **Quark drive** (`https://pan.quark.cn/s/81a25f50de52?pwd=gGdV`) and **Baidu Netdisk** (`https://pan.baidu.com/s/1x5PpiYT8GM2z0_axmcAJ9w?pwd=hfs5`) buttons for the same release. Download the Runtime ZIP there and follow the manual update steps below.

### Option B: Manual / Proxy update

If you downloaded a new Runtime ZIP manually, or need to update a Proxy-mode install:

1. **Extract the new ZIP into a new folder** (do not overwrite your old extracted folder).
2. Exit the game.
3. Run the new `AnomalyLauncher.exe` and confirm it points to the folder containing `HTGame.exe`.
4. For Inject mode, simply launch/inject from this new folder. For Proxy mode, wait until the status shows "Update available" and click **Update**.

The launcher compares the SHA-256 of the old and new `Anomaly.Core.dll` and shows "Update available" only when Core differs. Updating a Proxy install preserves:

- `anomaly.ini`, repository configs, and user settings under `config\`;
- runtime data in `state\`, `logs\`, and `crashes\`;
- custom plugins and other files you added yourself;
- whether the proxy is enabled or disabled.

Built-in Core, Profiles, and built-in plugins are replaced with the new versions (any edits you made to built-in files will be overwritten; keep long-term changes in custom plugins or local config). Installs and updates swap via temporary and backup directories and roll back if something fails, so you don't need to uninstall the old version first.

## Next steps

- [Quick start](quickstart.md): first launch and opening the menu
- [Third-party plugins](third-party-plugins.md): download, update, and uninstall community plugins in-game
- [Configuration reference](configuration.md): change the toggle key, language, and Profile directory
- [NTE Build Profile](nte-profiles.md): why some game-dependent features may be unavailable
