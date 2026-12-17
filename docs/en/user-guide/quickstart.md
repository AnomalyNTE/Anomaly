# Quickstart

> [简体中文](../../user-guide/quickstart.md) · **English**

Once you've set up Anomaly via [Installation and updates](installation.md), it takes five quick steps to get going in-game.

## 1. Start the game

- **Inject mode**: open `AnomalyLauncher.exe` → **Launch → Inject mode**. Click **Launch and attach** if the game isn't running yet, or **Inject into running process** if it's already open (no restart needed).
- **Proxy mode**: just start the game normally.

If `Anomaly\logs\anomaly-runtime.log` and `Anomaly\anomaly-platform.log` appear with the game PID, the Runtime is loaded and ready.

## 2. Press `Insert` to open the menu

Press **`Insert`** to show or collapse the Anomaly management window (opens centered at `1040×700` the first time; position and size are saved in `Anomaly\anomaly-imgui.ini`).

The window has three main pages:

| Page | What it's for |
| --- | --- |
| **Plugins** | Enable, disable, or reload plugins; install and update third-party plugins; manage plugin sources. |
| **Diagnostics** | View Runtime status; the **Developer** section shows services, hooks, memory, and NTE compatibility. |
| **Settings** | Change language, toggle key, and other platform/plugin settings. |

> [!IMPORTANT]
> The first time you open the menu, a **Before you start** card appears. Tick **I have read and accept these notes** and click **Accept and continue** to unlock plugins (saved to `interface.notice_accepted_version` in `Anomaly\config\platform-settings.json`). Clicking **Not now** closes the menu and asks again next time.

> [!NOTE]
> The main window has no close button so you can't lose your way back in — just press `Insert` to collapse or expand it (this also recovers the main window if it closed unexpectedly). Click the lock icon in a window's title bar to keep that window open while collapsing the rest.

## 3. Enable built-in plugins

Open **Plugins** to see the built-in plugins shipped with Anomaly. All plugins start off on a fresh install so you can turn on only what you want; required dependencies are enabled automatically.

- Use **Open / Hide** in the management window to show or reopen a plugin window after closing it with its X button.
- Each plugin must be a folder package with a `manifest.json` — loose DLLs or folders without a manifest are ignored.

See [Built-in plugins](built-in-plugins.md) for what each plugin does.

> [!TIP]
> Coordinates, Entity ESP, and teleport rely on a matching game Profile. If they appear unavailable or degraded, check the symbol and Feature status in [NTE Build Profile](nte-profiles.md).

## 4. Install third-party plugins (optional)

Go to **Plugins > Available**, pick a plugin, and click **Install**. It lands in **Installed** turned off so you can review its description and status before enabling it.

Updates show up under **Updates**, and you can add or toggle plugin sources under **Third-party plugins**. See [Third-party plugins](third-party-plugins.md) for details.

## 5. Press `Insert` to return to the game

Press **`Insert`** again to collapse the menu and hand mouse control back to the game. Plugin overlays (such as ESP) keep rendering even while the menu is collapsed.

---

**Need CLI diagnostics?** `anomaly-cli.exe` (in `tools.zip`) connects to the game's diagnostic pipe by PID to inspect status and modules — see [Diagnostics CLI](diagnostics-cli.md).

## Next steps

- [Configuration reference](configuration.md) — change the toggle key, language, and performance options
- [Built-in plugins](built-in-plugins.md) — what each built-in plugin does
- [Third-party plugins](third-party-plugins.md) — download, update, and manage community plugin sources
- [Troubleshooting and FAQ](troubleshooting.md) — fixes for common UI, plugin, and Feature issues
