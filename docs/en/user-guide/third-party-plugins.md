# Third-party plugins

> [简体中文](../../user-guide/third-party-plugins.md) · **English**

Anomaly lets you download, update, and uninstall community plugins directly inside the game — no hunting for DLLs or copying files into the game folder by hand.

## A quick safety check before installing

Third-party plugins run as native DLLs inside the game process, just like built-in plugins. Capabilities in `manifest.json` only restrict which Anomaly services a plugin can call — they are **not a Windows security sandbox**.

> [!WARNING]
> Plugin sources are maintained by the community. Anomaly does not review third-party code, and catalogs/ZIPs do not carry publisher signatures yet. HTTPS, package checks, and manifest validation catch broken or mispackaged files, not unsafe code. **Only add sources you trust and install plugins you know.**

Before clicking Install, quickly check three things:

- The author and source repository look trustworthy and actively maintained.
- The description is clear, and the capabilities requested in the manifest match what the plugin claims to do.
- The plugin supports the current Anomaly Plugin API and `nte`.

## Download and enable a plugin

1. In-game, press **`Insert`** to open Anomaly.
2. Go to **Plugins > Available** to browse plugins from your enabled sources (incompatible ones explain why and gray out the install button).
3. Click **Install** on the plugin you want and wait for it to finish.
4. Switch to **Installed**, select the new plugin, and enable it manually.

Newly installed plugins start disabled so you can review their description, status, and permissions first. If **Install** is grayed out, the plugin usually targets a different game or Plugin API version — the exact reason is shown right on the page.

> [!NOTE]
> Installing a plugin does not automatically download its required dependencies. If enabling it reports missing dependencies, head back to **Available** and install them too.

## Update a plugin

When a source publishes a newer version, it shows up under **Plugins > Updates**:

1. Open **Updates** and verify the version and source.
2. Click **Update** and wait for the download and install to finish.
3. Check the plugin's status under **Installed** (reload manually if needed).

Anomaly validates the new package before replacing the old folder. If a download, extraction, or check fails, your working version stays intact.

## Uninstall a plugin

- **Installed from an active source (still listed in Available)**: uninstall it directly from the action menu or detail page under **Installed**. Your settings (`Anomaly\config\plugins\<plugin ID>`) and data (`Anomaly\state\plugins\<plugin ID>`) are kept so they still work if you reinstall later.
- **Copied by hand, or removed from its source**: remove it manually:
  1. Exit the game.
  2. Delete `Anomaly\plugins\<plugin directory>` (not sure which folder it is? Open its `manifest.json` and check `id` and `name` instead of guessing).
  3. To wipe its settings and data too, also delete `Anomaly\config\plugins\<plugin ID>` and `Anomaly\state\plugins\<plugin ID>`.

## Manage plugin sources

Open **Plugins > Third-party plugins**:

1. Turn on **Enable third-party plugins**.
2. Click **Add source** and paste the `pluginmaster.json` HTTPS URL.
3. Check the sources you want active and click **Apply**.
4. Return to **Available** and click the refresh button in the top-right corner.

The Runtime ships with one default source already enabled (saved in `Anomaly\plugin-repositories.json`). You can toggle any source off without losing its URL.

> [!TIP]
> If multiple sources list the same plugin ID, Anomaly shows only the highest version — another reason not to add untrusted sources. Production sources and downloads must use HTTPS; `file://` is only for local testing by plugin authors. See [Configuration reference](configuration.md) for the config file format.

## What Anomaly checks before installing

To catch broken or badly packaged ZIPs, Anomaly verifies:

- The source and download URLs follow the transport rules (HTTPS).
- The ZIP has no path traversal, duplicate targets, or abnormal size.
- `manifest.json` sits directly at the root of the ZIP.
- The catalog ID and version match the manifest, and both support the current game and Plugin API.
- The entry DLL named in the manifest exists inside the package.

Remember: these checks guard against bad packaging, not malicious behavior.

## Download or refresh failed?

Check these in order:

1. Under **Third-party plugins**, verify the master switch, the source checkbox, and the HTTPS URL.
2. Back in **Available**, click refresh (when offline, the page may keep showing the last cached list).
3. Read the compatibility or error message shown on the page.
4. Check `Anomaly\anomaly-platform.log` for download, extraction, or manifest errors.

Still stuck? See [Troubleshooting and FAQ](troubleshooting.md#third-party-plugin-download-and-updates).

## For plugin authors

To list your plugin on the **Available** page, publish a properly structured ZIP and maintain a `pluginmaster.json`. See [Publishing third-party plugins](../developer-guide/plugin-distribution.md).
