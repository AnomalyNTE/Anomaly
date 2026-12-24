# Mods

> [简体中文](../../user-guide/mods.md) · **English**

Anomaly lets you manage, import, and download pak mods from the Launcher, and toggle or hot-swap appearances live inside the game with the built-in **Mod Manager** plugin.

---

## Quick start

1. Open the Launcher and switch to **Mods** on the top bar (**Launch / Mods / Settings**).
2. Inside **Mods**, use the two sub-tabs: **Manage** (local mods) and **Download** (browse and install from GameBanana).
3. Make sure **Enable mod loading** at the top is turned on (on by default).
4. Click **Import archive** for a local archive, or install one from **Download**.
5. Newly imported or downloaded mods start **disabled**—flip the switch on when you are ready to use them.

---

## Hot mode vs. Compatibility mode

You can switch loading modes at the top of the Mods page. **Leave it on Hot mode for everyday use.**

| Feature | Hot mode (default) | Compatibility mode |
| --- | --- | --- |
| Launch entry points | Proxy launch, launch-and-attach, live attach | Proxy launch only |
| Toggle mods while the game runs | ✅ Yes, with live appearance refresh | ❌ No, exit the game first and restart |
| Custom mods folder | ✅ Yes (can switch while running) | ❌ Always uses default `~mods` |
| In-game **Reload world** | ✅ Available | ❌ Not available |
| How disabled mods are tracked | Saved in config; filenames stay untouched | Adds `.disabled` to files/folders |

- **Close the game before switching modes.** The mode is locked for the lifetime of the game process (restarting Runtime alone does not change it).
- Switching modes preserves your enabled/disabled selections and converts `.disabled` suffixes automatically.

---

## Where mods live and folder layout

### Default and custom folders

By default, mods live in the game client's `~mods` folder (the Launcher detects the right path automatically for CN / Global installs):

```text
<game>\Client\WindowsNoEditor\HT\Content\Paks\~mods
```

In **Hot mode**, click **Choose folder** next to **Open folder** to point Anomaly at any other directory, or **Restore default** to return to `~mods`:

- You can switch folders while the game is running—Anomaly unmounts the old folder's mods and mounts the enabled mods from the new one without a restart.
- Switching folders **never moves or deletes** files in the previous folder.
- You cannot choose the game's `Paks` folder or any parent folder above it (inside `Paks`, only `~mods` and its subfolders are allowed).
- Launcher management, imports, downloads, and the in-game Mod Manager all share the active folder.

### File layout rules

One folder per mod is recommended, though loose files also work:

```text
~mods\
  Mint CSU Prodigy Black\        <- one folder per mod (recommended)
    mod.json                     <- optional metadata (name, version, author, link)
    icon.png                     <- optional cover image
    xxx_P.pak
    xxx_P.utoc
    xxx_P.ucas
  SomeOldMod_P.pak               <- loose files are grouped by full base name
  SomeOldMod_P.utoc
  SomeOldMod_P.ucas
```

- **Supported container files**: `.pak`, `.utoc`, `.ucas` (most modern mods ship as this triplet). Loose files keep their full stem, so `foo` and `foo_P` count as separate mods.
- **Disabled marker**: files or folders ending in `.disabled` are treated as disabled.
- **Mod folders vs. category folders**: Anomaly detects folders by contents, not by name. A folder containing `.pak`/`.utoc`, `mod.json`, `anomaly-source.json`, or a cover image (`icon` / `cover` / `preview` / `thumbnail`) is a mod; a folder containing only subfolders is a category folder. Standard packaging subfolders (`Paks/`, `Content/`, `HT/`, `WindowsNoEditor/`, etc.) stay part of their parent mod.
- **Optional `mod.json`**:

```json
{
  "name": "Display name",
  "version": "1.0",
  "author": "Author",
  "modLink": "https://gamebanana.com/mods/xxxxx"
}
```

---

## Managing mods in the Launcher

Open **Mods → Manage** to organize your library (no running game required):

| Action | What it does |
| --- | --- |
| **Grid / List view** | **Grid** (default) shows category cover cards first (and skin cards inside categories with multiple skins), with a clickable breadcrumb bar at the top; **List** shows rows with switch, cover, file count, size, author, version, and action buttons |
| **Enable / Disable** | Turning on a mod automatically turns off conflicting mods for the same vehicle or overlapping assets, and stays synced with the in-game Mod Manager |
| **Import archive** | Supports ZIP, 7z, RAR, and RAR5 out of the box (no external 7-Zip needed) and extracts files into your mods folder |
| **Settings** | Edit display name, folder/file name on disk, custom groups, notes, and GameBanana link in one dialog |
| **Search & Filter** | Fuzzy search by display name, folder name, or author; filter by **All / Enabled / Disabled** |
| **Group by folder** | Off by default (uses automatic categories or custom groups); turn on to browse by actual subfolder paths under `~mods` |
| **Organise folders** | Moves mods into category folders (e.g., `~mods\Vehicle_037 Vehicle 037\ModB\`) and migrates their toggle states. Skips mods with custom groups; if the game locks a folder while running, run it again after closing the game |
| **Pagination** | Off by default (lists everything at once); enable and set page size under **Settings → Mods page** |
| **Check updates / Uninstall** | Checks GameBanana for updates on tracked mods; Uninstall deletes the mod's files or folder |

### Automatic categories and custom groups

- **Automatic categories**: Both the Launcher and in-game Mod Manager read each container's asset index to group mods by **Character → Skin**, Vehicle (`Vehicle_*`), Pendant (`Pendant_*`), or content directory (such as `/game/wwiseaudio`). A mod covering multiple skins is filed once under its first skin.
- **Custom groups**: In a mod's **Settings** dialog, click **+** to add up to 5 group levels and **−** to remove the last level. Saving moves the folder accordingly while keeping its enabled state; **Restore defaults** returns it to automatic classification.
- **Custom category names**: Default names come from `Anomaly\assets\mod-groups\mod-groups.json`. To rename or add a label for a new character or vehicle, add an override in `Anomaly\config\mod-groups.json` (renaming never affects classification or conflict detection):

```json
{
  "schemaVersion": 1,
  "groups": { "Player_051": { "zh-CN": "零", "en-US": "Zero" } },
  "skins": { "female": { "zh-CN": "女装", "en-US": "Female" } }
}
```

### Conflicts and "Load conflicting mods anyway"

- Two mods conflict if they override the same asset or replace the same vehicle body/blueprint. Enabling one automatically disables the other. Mods for the same character that do not touch the same files can stay on together.
- Next to **Compatibility mode** on the top row is **Load conflicting mods anyway** (`forceLoad` in `pak-mods.json`). Turning it on lets conflicting mods stay enabled at the same time (for example, a vehicle model plus a texture patch); overlapping files follow the engine's read priority.
- This switch does not merge models/textures or change priority order. Turning it back off restores conflict protection for future toggles.

---

## Live switching and "Reload world" in game

Open the in-game **Mod Manager** plugin window to toggle mods without leaving the game. Changes stay synced with the Launcher, and the search box matches mod names, category IDs, localized names, and skins.

In ordinary Hot mode, independent mods continue loading if another mod fails or needs a world reload. Check the message next to each mod to see which changes are pending.
If a character mod needs a separate Blueprint framework, extract the framework and each character mod into separate folders so files with identical names don't overwrite each other. Enable them together. The loader mounts the framework first. Disable its dependents before or together with the framework.

### Automatic appearance refresh

In Hot mode, toggling a mod automatically refreshes supported assets that are already loaded:

- Character and vehicle meshes, materials, textures, skeletons, animations, and animation Blueprints
- HUD Blueprint mods (such as teleport HUDs) and vehicle wheels

> If a cutscene or teleport camera currently controls the view, wait for the camera to return to your character before toggling a mod so it does not interrupt camera restoration.

### When to use "Reload world"

In-place refresh covers visual assets. If a mod changes **custom Blueprint scripts, UI Widgets, data tables, structs/enums, or audio**, the plugin will prompt you to click **Reload world** at the top of the window:

- It clears cached assets and reloads the current map in place (without returning to the login screen) so the mod's full scripts and data take effect.
- After a world reload, further mod toggles in the same game session are staged until you click **Reload world** again.
- For startup-level system assets that stay loaded for the whole process, restart the game if a world reload is not enough.

> Anomaly mounts the original mod files and leaves their Blueprints and property indices intact. If a change to a Blueprint definition requires the old objects to be released, click **Reload world** to apply the staged selection. If vehicle defaults fail validation against the current game, use the asset path in the error to identify and update or disable the affected mod.

---

## Browsing and updating from GameBanana

Open **Mods → Download** to browse and install *Neverness To Everness* mods from GameBanana (game ID `23012`):

- **Browse & Sort**: Loads the 15 newest mods automatically and loads more as you scroll; sort by **Name / Downloads / Size / Time**, filter by category, and toggle **Hide NSFW** (on by default).
- **Search**: Filters the currently loaded list by name and author as you type.
- **Preview & Install**: Hover over a thumbnail for a larger preview; click **Page** to open the mod in your browser, or **Install** to download, extract to `~mods\<mod name>\`, and save `icon.png` plus `anomaly-source.json`. Installed mods show **Reinstall**.
- **Update checks**: Click **Check updates** on the **Manage** tab. Anomaly compares `anomaly-source.json` (or a `modLink` in `mod.json`) against GameBanana and shows an **Update** button when a newer file is available, preserving your cover image and enabled state.
- **Network & logs**: Downloads prefer the Windows system proxy, fall back to direct connection, and retry via `curl.exe` on failure. Check `Anomaly\logs\launcher-update.log` if downloads stall or fail.

---

## Supported mod types and known limits

### What works

| Type | Format | Support |
| --- | --- | --- |
| Asset replacement | `.pak` / `.utoc` / `.ucas` | ✅ Ready to use once mod loading is enabled |
| Asset + companion files | Containers + extra image/script folders (e.g., loading screens) | ⚠️ Containers mount normally, but companion files still require their own tool (such as NTEUiSwap Plus) |
| Lua script mods | `.lua` scripts | ❌ Not supported; Anomaly mounts asset containers only |

### Known limits

- **New mods start disabled**: Newly downloaded or imported mods are off by default until you turn them on. Updating an existing mod preserves its previous switch state.
- **Multi-variant archives**: If an archive bundles multiple optional variants (e.g., several wheel finishes for one car), import only the single `.pak/.utoc/.ucas` set you want—all files inside one mod folder are mounted as one unit.
- **Files in use**: Even after unmounting, the game may briefly keep file handles open. If Windows refuses to overwrite, rename, or delete a file, wait a moment or exit the game first.
- **About RE-UE4SS**: Experimental testing with `UE4SS.dll` for Lua mods caused Anomaly's hotkeys to become unreliable whenever UE4SS stayed loaded, so UE4SS integration is not enabled.

---

## Key config files

You can manage everything from the UI, but here are the files behind the scenes for backup or troubleshooting:

| File path | Purpose |
| --- | --- |
| `<game>\...\Binaries\Win64\Anomaly\config\pak-mods.json` | Master toggle (`enabled`), mode (`hot` / `compatibility`), custom folder (`modsDirectory`), per-folder selections (`modStates` / `modStatesByDirectory`), conflict override (`forceLoad`) |
| `Anomaly\config\mod-groups.json` | Custom category/skin display name overrides |
| `Anomaly\state\pak-mods.json` | Live mount status, active conflicts and `lastError`. When ordinary hot loading stages changes, `worldReloadMods` lists the container IDs awaiting a world reload |
| `<launcher>\AnomalyLauncher.json` | Launcher UI preferences (theme, language, grid/list, pagination, group by folder, download sort, NSFW filter) |
| `Anomaly\logs\launcher-update.log` | Network and extraction log for GameBanana browsing/installs |

Example `pak-mods.json`:

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "mode": "hot",
  "modsDirectory": "D:\\NTE-Mods",
  "modStates": { "Sound.pak": true },
  "modStatesByDirectory": {
    "d:/nte-mods": { "OldVehicle/": false, "NewVehicle/": true }
  }
}
```

---

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| Mod is enabled but nothing changes in game | Confirm **Enable mod loading** is on; check if **Reload world** is needed; inspect `lastError` and container states in `Anomaly\state\pak-mods.json` |
| Mod list is empty | Check the active folder path at the top, `.disabled` markers, and whether `pak-mods.json` has a manual `mods` array |
| Cannot overwrite, rename, or uninstall a mod | The game still holds a file handle; disable the mod and wait a moment, or exit the game first |
| Archive import fails | Make sure the archive is intact and **not password-protected**; extraction caps at 16 GiB / 20,000 entries |
| Container refused due to duplicate chunks | Usually a packaging conflict in the mod itself or a chunk over the 128 MiB check limit; the mod author needs to repack it |
| Online downloads are slow or stuck | Check `Anomaly\logs\launcher-update.log` and verify your system proxy settings |

---

## Advanced: Manifests & CLI

### Explicit mount manifest

Advanced users can add a `mods` array to `pak-mods.json` to lock the exact mounted set instead of scanning the folder, and optionally set read order (default starts at `100000`):

```json
{
  "schemaVersion": 1,
  "enabled": true,
  "mods": [
    "MyMod\\MyMod.pak",
    { "id": "Sound", "pak": "Sound.pak", "order": 100100 }
  ]
}
```

> When replacing a multi-file mod (`.pak/.utoc/.ucas`), do not copy files one by one into a live watched folder. Disable the mod (or stage the files in a `.disabled` folder) until all files are in place, then re-enable it.

### `anomaly-cli` commands

In Hot mode, you can inspect or control mounts from the command line (not available in Compatibility mode):

| Command | Description |
| --- | --- |
| `anomaly-cli --pid <PID> pak status` | Show active mode, mounted containers, conflicts, and errors |
| `anomaly-cli --pid <PID> pak performance` | Read sync and cache counters without triggering a scan |
| `anomaly-cli --pid <PID> pak reload` | Re-sync the mods folder and config immediately |
| `anomaly-cli --pid <PID> pak release "<id>"` | Unmount one container and keep it released until files change or you mount it again |
| `anomaly-cli --pid <PID> pak mount "<relative path>" <order>` | Manually mount a `.pak` container |
| `anomaly-cli --pid <PID> pak unmountall` | Unmount all Runtime-managed containers |
| `anomaly-cli --pid <PID> pak prime "<id>"` | Diagnostic only: probe one container's read stage (not a repair command) |
