<div align="center">

<img src="logo.png" alt="Anomaly" width="256" height="256" />

# Anomaly

**A stable, flexible, and open plugin platform for Neverness to Everness (NTE)**

<p align="center">
  Powered by <a href="https://github.com/DetourWorks/ABCFramework"><strong>ABCFramework</strong></a>
</p>

<a href="https://discord.gg/tfeh8QQ9Vy"><img src="https://img.shields.io/badge/Discord-Join%20the%20community-5865F2?style=for-the-badge&logo=discord&logoColor=white" alt="Join the Anomaly Discord" /></a>

<p align="center">
  <a href="README.md">简体中文</a> · <strong>English</strong>
</p>

<p align="center">
  <a href="docs/en/user-guide/quickstart.md">Quickstart</a> ·
  <a href="docs/en/user-guide/README.md">User guide</a> ·
  <a href="docs/en/user-guide/built-in-plugins.md">Built-in plugins</a> ·
  <a href="docs/en/user-guide/third-party-plugins.md">Third-party plugins</a> ·
  <a href="docs/en/developer-guide/README.md">Developer guide</a> ·
  <a href="docs/en/api-reference/README.md">API reference</a>
</p>

<p align="center">
  <a href="https://github.com/DetourWorks/ABCFramework"><img src="https://img.shields.io/badge/Powered%20by-ABCFramework-7C3AED" alt="Powered by ABCFramework" /></a>
  <img src="https://img.shields.io/badge/platform-Windows%20x64-0078D6?logo=windows" alt="Platform" />
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus" alt="C++20" />
  <img src="https://img.shields.io/badge/plugin%20ABI-v1-success" alt="Plugin ABI v1" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0--only-blue" alt="License" /></a>
</p>

<img src="docs/images/launcher-launch-page.en-US.png" alt="Anomaly Launcher: inject mode on the Launch page" width="100%" />

<p align="center">
  <sub>Anomaly Launcher interface</sub>
</p>

</div>

---

## ⚠️ Disclaimer and risk notice

> [!NOTE]
> Anomaly is built **for research, diagnostics, and plugin development**, not for cheating.
> Reading or writing memory, hooking functions, patching code, and scanning entities interact directly with another process and can cause crashes, data corruption, or account bans.
> Logs, crash dumps, Profile files, and diagnostic bundles **may contain sensitive information** — review and redact them before sharing.

> [!CAUTION]
>
> According to the [Neverness to Everness Fair Play Declaration](https://yh.wanmei.com/news/gamebroad/20260202/260701.html):
>
> Using any third-party tool to undermine fair play is strictly prohibited. We will crack down on the use of cheats, speed hacks, cheat software, macro scripts, and other prohibited tools, including but not limited to unattended automation, skill acceleration, invincibility, teleportation, and modifying game data. Once verified, depending on the severity and number of violations, we will take measures including but not limited to reclaiming ill-gotten gains, freezing game accounts, and permanently banning game accounts.
>
> **Make sure you understand and voluntarily accept all risks before using this tool.**

## ✨ What Anomaly does

- 🚀 **Zero-footprint launch with built-in updates**: the default **Inject mode** attaches to the game without writing a single file into the game directory (and **Proxy mode** is still there if you prefer installing into the game folder). Updates happen right inside the launcher.
- 🪟 **In-game control panel**: press `Insert` to open the English or Chinese menu, where you can toggle, reload, and configure plugins without leaving the game.
- 🔥 **Hot mod loading**: enable, swap, or remove mods without restarting the game. Visual mods refresh in place, and anything that cannot be rebound cleanly can fall back to **Mod Manager**'s world reload.
- 🌐 **Built-in third-party plugin catalog**: browse and install community plugins under **Plugins > Available**, upgrade under **Updates**, or add your own trusted HTTPS plugin sources.
- 🔌 **49 built-in plugins ready to toggle**: map markers, DPS meter, web-based equipment optimizer, keyframe camera director with 60 FPS MP4 export, CreativeMode scene building, lossless in-vehicle music, custom residential TV videos, and automation helpers — all disabled by default until you turn them on.
- 🧩 **Open pure-C plugin SDK**: plugin projects target the C ABI v1 SDK directly, with no dependency on the Anomaly runtime source or matching C++ compilers.

## 🚀 Three-step quickstart

> [!NOTE]
> Regular users **do not need to build from source**. Download `Anomaly-<version>-runtime.zip` from the Releases page.

1. **Extract the entire** `Anomaly-<version>-runtime.zip` into a normal folder (do not run it from inside the ZIP, and do not pull out `AnomalyLauncher.exe` by itself).
2. Open `AnomalyLauncher.exe`, verify the official launcher and game directory (the folder directly containing `HTGame.exe`) on the **Launch** page, and keep the default **Inject mode**:
   - Game not running yet → click **Launch and attach**.
   - Game already running → click **Inject into running process** (no restart needed).
3. Press **`Insert`** in game to open the panel, accept the first-run notice, and enable the plugins you want under **Plugins > Installed**.

For proxy mode, auto-updates, and folder details, see [Installation and updates](docs/en/user-guide/installation.md) and [Quickstart](docs/en/user-guide/quickstart.md).

## 🔌 Built-in plugins at a glance

The runtime package ships **49** user-facing plugins (all off by default) plus **6** developer-only plugins visible in developer mode. Full instructions live in the [Built-in plugins guide](docs/en/user-guide/built-in-plugins.md).

| Category | Highlights |
| --- | --- |
| **UI & info** (7) | Better Map, NTE Combat Tracker, Health Display, Entity ESP, Status Bar, Coordinate Display, UI Buttons |
| **Visuals & appearance** (15) | Camera Director, Camera Tools, Better Pose, FPS Unlocker, Camera Blur Fix, Time of Day, SkinChanger Lite, Teleport Camera, Character Studio, Mod Manager, Custom UID, and more |
| **Combat & summoning** (7) | Summon Lab, NPC Summon, Training Dummy, Pink Paw Heist ESP, Quick Ultimate, GodMode, Infinite Stamina |
| **Vehicles & scenes** (6) | CreativeMode, Vehicle Control, HiFi Vehicle Music, Better TV, Scene Loader, Deserted |
| **Equipment & utilities** (2) | Equipment Manager (local web optimizer), Remote Shop |
| **Automation & movement** (12) | Auto Daily, Clone Enter, Resource Auto Pickup, Combat Resource Points, WalletCollector, Auto Fish, AutoTaxi, AutoClaw, Free Fly, Volleyball Win, Night 999, Haunted House |

<details>
<summary>Expand full list of all 49 built-in plugins</summary>

**UI & information**

| Plugin | What it does |
| --- | --- |
| **Coordinate Display** | Shows player/camera coordinates, session state, and sampling stats |
| **Better Map** | Marks Oracle Stones, Twenty-One's Gifts, enemy spawns, and city crime spots on the world map, with filters, hide-completed, and click-to-teleport |
| **Entity ESP** | Draws configurable 2D/3D bounding boxes and labels for entities |
| **Health Display** | Draws monster and character HP bars with current/max values, customizable range and size |
| **NTE Combat Tracker** | FF14-style DPS meter rendered by a bundled standalone overlay window |
| **Status Bar** | Liquid-glass performance bar: FPS, 1% low, clock, CPU/RAM/GPU usage, clocks, temps, and power |
| **UI Buttons** | Lists clickable in-game UI buttons and lets you trigger them directly |

**Visuals & appearance**

| Plugin | What it does |
| --- | --- |
| **FPS Unlocker** | Removes the frame-rate cap, remembers your toggle, and restores the original cap when turned off |
| **Light Draw Distance** | Scales loaded light draw distance (homes, CreativeMode, streets) from 1× to 10× (default 3×) |
| **Camera Blur Fix** | Removes character/NPC/crowd camera fading and close-range hiding |
| **Camera Tools** | Distance/FOV sliders, blocks forced camera turns, free camera, and optional world loading around the free cam |
| **Camera Director** | Keyframe camera routes (also via MCP), normal/time-lapse/construction capture, and 60 FPS MP4 export |
| **Teleport Camera** | Replaces fast-travel loading screens with a GTA-style three-stage aerial transition |
| **Time of Day** | Jumps and locks local world time and weather |
| **Model Scale** | Scales your character mesh without changing movement or collision |
| **SkinChanger Lite** | Swaps character accessories, glider, awakened look, custom license plate, and vehicle appearance |
| **NaiLong** | Replaces player and nearby NPC models with a 36-bone NaiLong mesh, auto-restoring out of range |
| **Jelly** | Squashes and stretches nearby characters, vehicles, and dynamic models with tunable bounce |
| **Better Pose** | Animation speed/pause, joint posing, MMD motion & camera import, and live Blender rig sync |
| **Character Studio** | Spawns local character models from the full catalog with duplicates, idle loops, and follow mode |
| **Mod Manager** | Toggle and organize mods in game, refresh appearances in place, or reload the world |
| **Custom UID** | Customizes the displayed UID text, color, RGB cycle, and typewriter effect without touching account data |

**Combat & summoning**

| Plugin | What it does |
| --- | --- |
| **Pink Paw Heist ESP** | Marks heist loot and extraction points with value filters, bank loop pickup, and intro skip |
| **Quick Ultimate** | Hold `Alt+1..4` to switch characters and keep sending `Q`; release to stop |
| **Summon Lab** | Spawns monsters or playable characters with custom stats, hostile/pet modes, and group fights |
| **NPC Summon** | Searches live NPC classes in the world, spawns them in front of you, and clears your spawns |
| **Training Dummy** | Spawns and controls test dummies from a panel |
| **GodMode** | Local invincibility while enabled (full HP + blocks damage checks); no separate window |
| **Infinite Stamina** | Continuously refills movement stamina while enabled; no separate window |

**Vehicles & scenes**

| Plugin | What it does |
| --- | --- |
| **Vehicle Control** | Browse and summon vehicles, tune speed/torque/grip, and keep land vehicles at full durability |
| **CreativeMode** | Place and group scene objects, interactive furniture, and lights; save layouts or share `.anobp` blueprints |
| **Scene Loader** | Lists game scenes, switches entrances, returns to the open world, and toggles data layers |
| **Deserted** | Stops crowds and traffic from spawning while leaving stationary NPCs untouched |
| **HiFi Vehicle Music** | Plays local lossless audio or NetEase Cloud playlists in vehicles via WASAPI exclusive/shared, DirectSound, or ASIO |
| **Better TV** | Replaces residential TV video with local MP4s or Bilibili links in memory only |

**Equipment & utilities**

| Plugin | What it does |
| --- | --- |
| **Equipment Manager** | Local web UI synced to live inventory for equipping, transfers, single/multi-character optimization, appraisal, rewind, and planning |
| **Remote Shop** | Browse, search, and favorite merchant items, pick branches, and batch-buy quantities |

**Automation & movement**

| Plugin | What it does |
| --- | --- |
| **Resource Auto Pickup** | Auto-collects EXP books, gifts, furniture, food, wallets, Oracle Stones, and more |
| **Combat Resource Points** | Visits combat chests and Anomaly furniture material spots, fights automatically, and tracks completion |
| **Clone Enter** | Enters chosen dungeons/difficulties, fights, claims rewards, exits, and optionally loops |
| **Auto Daily** | Chains Clone Enter, café income, daily activity rewards, and periodic quests; stop anytime |
| **WalletCollector** | Scans wallet spawns, plans a route for your target count, and collects them |
| **Night 999** | Loops enemy farming in Crimson Dragon Castle for a set number of rounds |
| **Haunted House** | One-click 18-step event main flow, boss-room shortcut, and auto-pickup for event supplies |
| **Auto Fish** | Casts, hooks, and reels automatically, with bait restocking and threshold selling |
| **AutoTaxi** | Runs taxi orders automatically, including a multi-character encounter queue |
| **AutoClaw** | Picks a doll in the current claw machine and auto-grabs after you insert a coin |
| **Volleyball Win** | Finishes the current volleyball match with full stars via button or hotkey (default `X`) |
| **Free Fly** | `WASD` noclip flight, `Space` up, `Ctrl` down, customizable toggle hotkey |

</details>

## 📚 Documentation

| Section | Who it's for | What's inside |
| --- | --- | --- |
| [📘 User guide](docs/en/user-guide/README.md) | Players & everyday users | Installation, quickstart, built-in & third-party plugins, mods, themes, troubleshooting |
| [🛠️ Developer guide](docs/en/developer-guide/README.md) | Plugin authors & contributors | Building from source, architecture, plugin development & distribution, contributing |
| [📑 API reference](docs/en/api-reference/README.md) | Plugin authors | Full pure-C ABI v1: lifecycle, service tables, Manifest, and capabilities |

## ❓ Common questions

> [!TIP]
> See [Troubleshooting and FAQ](docs/en/user-guide/troubleshooting.md) for the full list.

- **`Insert` does nothing?** Rebind the hotkey in the launcher under **Settings → Startup settings**, or edit `[Platform] ToggleKey` in `Anomaly\anomaly.ini` (default `45` = `Insert`).
- **Inject buttons are grayed out?** Inject mode is disabled while proxy mode is active — go to **Launch → Proxy mode**, click **Disable**, and close the game first. If the game is already running, use **Inject into running process** instead of **Launch and attach**.
- **Nothing shows under Available?** Check **Plugins > Third-party plugins** to make sure both the master switch and the plugin source are enabled, then refresh **Available**. See [Third-party plugins](docs/en/user-guide/third-party-plugins.md).
- **Coordinates, ESP, or teleport are grayed out?** Usually the active Profile needs updating after a game patch. Check [NTE Build Profile](docs/en/user-guide/nte-profiles.md).

## 💬 Community

**Discord:** [https://discord.gg/tfeh8QQ9Vy](https://discord.gg/tfeh8QQ9Vy)

Releases land on Discord first, and it's the fastest place to get help with setup or plugin issues.

> [!TIP]
> When asking for help, include your **Anomaly version**, the **plugin name**, and the relevant lines from `Anomaly\anomaly-platform.log` or `Anomaly\logs\anomaly-runtime.log` (redacted if needed) — that usually solves things in one round instead of five.

## 💻 For developers

Build from source on Windows x64:

```powershell
.\build.cmd
```

- [Building from source](docs/en/developer-guide/building.md) — prerequisites, `build.cmd`, verification, and release packaging
- [Architecture overview](docs/en/developer-guide/architecture.md) — thread domains, service ownership, and the ABI boundary
- [Plugin development](docs/en/developer-guide/plugin-development.md) — writing a C/C++ plugin with the SDK
- [Distributing third-party plugins](docs/en/developer-guide/plugin-distribution.md) — packaging ZIPs and publishing a plugin source
- [Contributing guide](docs/en/developer-guide/contributing.md) — boundaries, checks, and conventions (also see [`AGENTS.md`](AGENTS.md))

Starting a standalone plugin? Use the [Anomaly Plugin Template](https://github.com/AnomalyNTE/Anomaly-Plugin-Template) or inspect the [5 standalone SDK examples](examples/README.md).

> [!NOTE]
> - **Windows x64** only.
> - Live memory write/patch commands in `anomaly-cli` are strictly for your own test processes, not everyday use.

## 🧾 License and support

Distributed under [**GNU Affero General Public License v3.0 (AGPL-3.0-only)**](LICENSE). Third-party licenses are in [`NOTICE`](NOTICE) and `third_party/licenses/`.

If Anomaly helps you out, you can support ongoing development here:

<p>
  <a href="https://afdian.com/a/bananachicken"><img height="40" style="height:40px;border:0;" src="https://pic1.afdiancdn.com/static/img/welcome/button-sponsorme.png" alt="Support me on Afdian"></a>
  <a href='https://ko-fi.com/L1F621P7S2' target='_blank'><img height='40' style='border:0;height:40px;' src='https://storage.ko-fi.com/cdn/kofi6.png?v=6' alt='Buy Me a Coffee at ko-fi.com' /></a>
</p>

## ❤️ Credits

Anomaly builds on these open-source projects (full license texts in [`NOTICE`](NOTICE) and `third_party/licenses/`):

- **Core framework**: [ABCFramework](https://github.com/DetourWorks/ABCFramework) — cross-engine plugin platform core framework
- **UI & core**: [Dear ImGui](https://github.com/ocornut/imgui), [MinHook](https://github.com/TsudaKageyu/minhook) (with HDE32/64), [nlohmann/json](https://github.com/nlohmann/json), [JSON schema validator](https://github.com/pboettch/json-schema-validator), [BLAKE3](https://github.com/BLAKE3-team/BLAKE3), [miniz](https://github.com/richgel999/miniz), [Noto Sans CJK](https://github.com/notofonts/noto-cjk)
- **Audio & decoding**: [miniaudio](https://github.com/mackron/miniaudio), [RtAudio](https://github.com/thestk/rtaudio) (with ASIO SDK), [Monkey's Audio SDK](https://www.monkeysaudio.com/), [dsd2pcm](https://github.com/GiangLH/dsd2pcm)
- **Archives**: [libarchive](https://github.com/libarchive/libarchive), [XZ Utils liblzma](https://github.com/tukaani-project/xz), [zlib](https://zlib.net/)
- **Inspiration**: [Dalamud](https://github.com/goatcorp/Dalamud)
