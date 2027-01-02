# Built-in plugins

> [简体中文](../../user-guide/built-in-plugins.md) · **English**

The Anomaly runtime package ships **49** user-facing built-in plugins (all disabled by default) plus **6** developer-only plugins visible in developer mode. Just like third-party plugins, each one is a standalone package that you can enable, disable, or reload in game under **Plugins > Installed** (press `Insert` to open the panel).

> [!NOTE]
> Features that read coordinates, entities, combat stats, or run automation depend on an [NTE Build Profile](nte-profiles.md). Right after a game update, if the active Profile has not been updated yet, these plugins still load cleanly and simply mark the affected features as unavailable instead of writing blindly.

---

## Quick navigation

- [UI & information (7)](#ui--information)
- [Visuals & appearance (15)](#visuals--appearance)
- [Combat & summoning (7)](#combat--summoning)
- [Vehicles & scenes (6)](#vehicles--scenes)
- [Equipment & utilities (2)](#equipment--utilities)
- [Automation & movement (12)](#automation--movement)
- [Developer-mode plugins (6)](#developer-mode-plugins)
- [Archived plugins](#archived-plugins)
- [Managing plugins](#managing-plugins)

---

## UI & information

### Coordinate Display

`anomaly.nte-position`

Read-only overlay showing your character and camera coordinates, current world state, and sampling info without modifying anything. Handy for verifying that your Profile is working or copying coordinates.

### Better Map

`b1ank.better-map`

Marks **Oracle Stones** and **Twenty-One's Gifts** on the world map, with optional layers for **Enemy patrols** (includes a searchable, paginated monster filter) and **City crimes** (marks possible spawn spots, not currently active events).

- **Hide completed**: hides already collected spots (applies to collectibles only).
- **Map click teleport**: off by default; when enabled, teleport directly to a clicked spot using `Ctrl+Left-click`, pick mode, or a custom hotkey. Briefly loads terrain during arrival and can be cancelled mid-way.
- **Export all points by category**: exports all map points by category to `Anomaly/state/plugins/b1ank.better-map/` for tools such as MaaNTE-Map.

> [!TIP]
> Turn off the display toggles in the panel before disabling the plugin so leftover markers are cleared from the map.

### Entity ESP

`anomaly.entity-esp`

Draws configurable 2D/3D bounding boxes and text labels around entities in the world. Settings live in the plugin window and save automatically, while the boxes and labels stay visible even when you close the main Anomaly panel.

### Health Display

`anomaly.health-display`

Draws overhead HP bars and current/max health numbers for monsters and summoned characters independently of Summon Lab.

- Toggle monsters, characters, bars, and numbers separately, and adjust max distance (default 100 m), bar dimensions, and font size.
- For monsters that already have a native health bar, you can keep numbers only; hidden objects, dead targets, and your own character are skipped.

### NTE Combat Tracker

`shikari.nte-combat-tracker`

FF14-style read-only DPS meter rendered in the bundled standalone overlay (`NteCombatTracker.exe`), keeping your in-game menu uncluttered.

- **Detailed breakdown**: Damage, Damage Taken, Healing, and Healing Received tabs (note: the game currently does not expose healing events, so healing tabs remain at 0), three-level drill-down (character → source → individual hits), sortable columns, per-account history, custom combat names, and single-encounter JSON export.
- **Three DPS metrics**: Encounter DPS (includes downtime), Active DPS (first hit to last hit), and rolling 10-second DPS.
- **Filter & hotkey**: optional filter to count **Summon Lab** damage only; press `Ctrl+Shift+F12` to toggle click-through lock on the overlay.
- **OBS capture**: turn on **OBS capture** in the overlay settings, then add a **Window Capture** source in OBS pointing to `[NteCombatTracker.exe]: NTE Combat Tracker` using **Windows Graphics Capture**.
- **Log location**: saved per account UID under `%LOCALAPPDATA%\NTECombatStats\logs\v2\accounts\<uid>\`.

> [!NOTE]
> Only tracks your own controlled character; multiplayer and teammate stats are not supported.

### Status Bar

`b1ank.status-bar`

Choose Liquid glass or Classic strip under **Style**. Both styles share the same items and six dock positions. Each remembers its own DPI preset (70%, 85%, 100%, 125%, or 150%). New installations start with the classic strip at 85% in the top right. Existing settings from the glass-only version retain the glass style and spacing.

- Open **Items** and click rows to toggle the logo, FPS, 1% low, clock, memory usage, CPU and GPU load, clocks, power draw, and GPU temperature. Hover highlights a row and a checkmark indicates selection. **Compact** and **All** change the selection in one click.
- The bar stays visible when you close settings. Reopen settings from the Plugins page. Disabling the plugin stops both the bar and background polling.
- Sensors update once per second. Unsupported metrics show `--` (GPU clocks, temperature, and power currently target NVIDIA GPUs). On upgrade, the plugin reads the old `settings.txt` if no `anomaly.config` document exists. Your next edit saves the new document.

### UI Buttons

`anomaly.ui-buttons`

Lists all buttons, tabs, and list entries in the current game UI grouped by clickable, non-clickable, and hidden (with reasons), and lets you trigger them directly without moving the mouse.

- **Hover pick**: hover over any in-game button and press `F8` (rebindable in the panel) to inspect what is under your cursor, or use **Pick after 3 seconds** when a hotkey is awkward.
- Enable **Show UI layers** to see which screens occlude layers underneath. **Force click** bypasses disabled/occluded checks and can leave the UI in an unexpected state — use for debugging only.

---

## Visuals & appearance

### FPS Unlocker

`b1ank.fps-unlocker`

Removes the game's built-in frame-rate cap, remembers your toggle across sessions, and restores the original cap when turned off or disabled.

### Light Draw Distance

`anomaly.light-distance`

Scales the visible draw distance of loaded lights in homes, CreativeMode builds, and city streets from **1× to 10×** (0.1× steps; presets for 1×, 2×, 3× default, and 5×). A light that normally fades out at 80 m renders up to 240 m away at 3×.

- Only extends draw distance; brightness, color, and illumination radius remain unchanged.
- Rendering more night-time lights can increase GPU load; disabling the plugin attempts to restore the original values.

### Camera Blur Fix

`anomaly.camera-blur-fix`

Disables camera-induced fading for your character, NPCs, and crowds, including upward-tilt fading and close-range character hiding — great for close-up screenshots.

### Camera Tools

`anomaly.camera-tools`

Adjusts camera distance and FOV, blocks forced camera turns, and provides a free camera.

- **Extra distance & FOV**: both default to `0` (hands-off, using the game's defaults). Custom FOV accepts `15°`–`170°`; enter `0` or click **Restore game default** to revert.
- **Block forced camera turns**: off by default; ignores auto-tracking, recentering, lock-on interpolation, and recoil rotation while keeping your manual look input (does not skip cutscenes or override menu input locks).
- **Free camera**: toggled with `F6` by default; optionally enable **Stream world around camera** so distant areas load around the free cam's position.

When several plugins request the camera, priority runs from **Better Photography (tile streaming) → Camera Director → CreativeMode free camera → Teleport Camera → BetterPose → Camera Tools**. Lower-priority cameras suspend view, FOV and streaming overrides. When the current camera stops or capture ends, the highest-priority camera still enabled resumes.

### Camera Director

`anomaly.camera-director`

Use **Route** and **Coordinates & timing** to build and preview camera routes. **MP4 export** saves H.264 video without the game HUD or editor overlays.

Leave the free camera on while framing a shot. Adding or replacing a keyframe records the current position, rotation and FOV. Camera Director keeps the view while paused, after a seek and at the final frame. Choose **Stop** to return control. If an older route saved the player view in place of a shot, reframe and replace that keyframe.

- **Routes & sharing**: capture your current camera pose as keyframes and fine-tune time, position, rotation, and FOV. Import/export JSON routes in absolute or relative-anchor coordinates (check **Import relative route to current camera** to place someone else's route right where you are).
- **60 FPS & high-quality export**: defaults to `1920×1080`, 60 FPS, 20 Mbps silent MP4 (never overwrites an existing file with the same name). **High quality** mode captures slowly (up to 5 FPS) at 2× supersampling with 4 settling frames per shot, then encodes all 600 frames for a smooth 10-second 60 FPS clip with cleaner edges.
- **Game time sync**: on by default so characters, vehicles, and animations still move at normal speed during slow capture; turn it off for real-time time-lapse shots.
- **Progressive construction**: when **CreativeMode** is also enabled, reveal placed objects by height or group order to record build time-lapses; original visibility is restored automatically afterward.
- **AI / MCP control**: supports automation via `anomaly.camera-director.*` tools — see the [MCP and route format guide](../../../plugins/CameraDirector/assets/mcp-guide.md).

### Better Photography

`anomaly.better-photography`

Choose a new filename and select **Capture PNG** to save a lossless image. Each side can be up to 65,536 pixels in perspective or 131,072 pixels in overhead mode. The window shows tile progress and lets you **Cancel capture**.

- In **Perspective**, choose **Current view 2×**, **3×** or **4×**. The camera stays in place and takes detailed close-ups across the frame. At 3× a 1920 × 1080 view becomes a 5760 × 3240 image with at least nine exposures. Choose **Custom** to enter dimensions and a camera position manually.
- For **Orthographic overhead**, first open the main world map and zoom to the area you want. Click **Select on world map** in the plugin, then drag with the left mouse button. Release to apply or right-click to cancel. The plugin sets the centre and coverage, keeps the long edge in pixels and adjusts the short edge to match the rectangle. Close the map and check that camera Z is above the terrain. Only loaded scenery is visible. This works independently of Better Map. You can also set the centre and coverage width manually. Without tile streaming, only the overhead camera disables dynamic shadows.
- For distant areas, enable **Load detailed scenery for each tile**. The game view follows each tile to load scenery and textures without moving the character. The plugin requests the highest available mesh and foliage detail and temporarily disables cascaded shadow maps in the game to prevent repeated dark rectangles. Other shadows remain enabled, but fine shadows may be missing. The view, shadows and detail settings are restored on completion or cancellation. Keep the game rendering throughout. Stitching a wide streamed image without separate tile output uses up to ~1 GiB of RAM for its working strip buffer inside the game process.
- With **Manual camera** and **Load detailed scenery for each tile** enabled, set **Survey Z** above the highest terrain and enter a positive **Height above surface**. The camera adds that height to the highest collision surface in each tile, or to sea level if no surface is found. Zero keeps a fixed camera Z. The orthographic scale stays the same.
- With **Save separate PNG tiles with overlap** enabled, `map.png` produces `map_0_0.png`, `map_1_0.png` and so on, using zero-based column and row numbers. Each PNG retains its overlapping edges and survives cancellation. No combined file is written. Use a new filename prefix.

**Freeze game time** is on by default. The original clock settings return on completion or cancellation. Wait for synchronized video exports to finish before freezing time. Large images require free disk space and a viewer that can read the image in sections.

For MCP automation, see the [Better Photography guide](../../../plugins/BetterPhotography/assets/mcp-guide.md).

### Teleport Camera

`anomaly.teleport-camera`

Replaces long-distance (>30 m) fast-travel loading screens with a GTA-style three-stage aerial transition: the camera rises to 30 m, 150 m, and 600 m, glides over the destination, and descends in three stages once loading finishes.

- Holds an aerial frame in video memory during longer loads with drifting clouds tinted by the time of day (hidden in rain or heavy cloud), and stops waiting after ~35 seconds if no finish signal arrives.
- If migrating from the older `NTETeleportCamera` mod, disable that mod and restart the game once first.

### Time of Day

`tpwalk1145.time-of-day`

Jumps and locks local world time and weather. Set an exact hour/minute, sync to current time, or use presets (**Dawn 06:00 / Noon 12:00 / Dusk 18:00 / Midnight 00:00**); switch and lock weather between **Default / Sunny / Rain / Snow**.

> [!NOTE]
> Visual and local only; online sessions may resync time or weather from the server. Disabling the plugin releases all locks.

### Model Scale

`anomaly.model-scale`

Resizes your controlled character's mesh by a configurable multiplier without affecting movement speed or collision.

### SkinChanger Lite

`b1ank.skin-changer`

Local-only cosmetic previewer — does not alter account ownership, and awakening previews grant no combat bonuses.

- **Character & HUD**: preview accessories, gliders, and awakened looks; under **HUD**, enable **Use Elyms's Y2K HUD** to keep that theme active across scene changes.
- **Custom license plate**: toggle **Apply plate** to carry your text onto supported vehicles you drive, with optional **Animated plate** scrolling and adjustable speed.
- **Vehicle cosmetics**: sit in the driver's seat of a land vehicle and swap paint, liveries, body parts (splitter, lip, spoiler, wheels, hooks, suspension, etc.), tire smoke, or skid marks under **Vehicle** (only the selected slot is replaced). Click **Restore original look** to revert changes from this session (reloading clears the undo record).

### NaiLong

`yi621yi.nailong`

Replaces your character and nearby NPCs with a 36-bone rigged NaiLong model, automatically restoring NPCs once they leave range (animals are excluded).

### Jelly

`shikari.jelly`

Makes nearby characters, vehicles, and dynamic models continuously squash and stretch like jelly, restoring every model cleanly when stopped.

- Tune **Amplitude**, **Frequency**, **Max models**, and **Pause between bounces**, plus optional **Spin models** with adjustable speed.
- Toggle **Include physics-driven vehicles** to decide whether cars currently being driven deform. Skipped model reasons appear under **Last skip** and in `Anomaly\logs\anomaly-runtime.log` (`jelly:` entries).

### Better Pose

`anomaly.better-pose`

In-game posing, facial expressions, keyframe animation, and MMD dance player for your character and Character Studio models. Six tabs cover **Targets**, **Joints** (with mirroring and direct on-screen bone dragging), **Expression**, **Keyframes**, **MMD motion** (VMD import & bone mapping), and **Library**.

- Every model keeps its own track and base pose; click **A-pose base** on the toolbar to pose relative to the reference A-pose.
- Recorded keyframes (`betterpose-keyframes`) store full local bone transforms, so editing or deleting library presets never breaks existing animations.
- **Live Blender sync**: connects via `http://127.0.0.1:18923` and the `.bpmotion` channel — see [BetterPose × Blender](better-pose-blender.md) for setup.

### Character Studio

`anomaly.character-studio`

Spawns local playable character models on the spot for group photos, posing, or animation testing.

- **Spawn**: pick from the full character catalog, spawn duplicates, switch idle loops, and reposition models individually.
- **Follow mode**: **22 formations** (staggered back, circle, diamond, V-shape, heart, and more) with adjustable follow distance (50–2000 cm), spacing (50–1000 cm), and **Face player when stopped**. Companions blend naturally between idle, walk, and run based on their own movement.
- Spawned models have no collision and do not fight; changing worlds clears the current spawn list.

### Mod Manager

`anomaly.mod-manager`

Toggle and organize mods directly in game, refresh visual appearances in place, or trigger a world reload when an asset cannot be hot-rebound — no game restart required. See [Mod management](mods.md) for the full workflow.

### Custom UID

`anomaly.fake-uid`

Customizes the UID displayed in the bottom-left corner without touching any account data; persists across map changes, teleports, and re-logins.

- **Text & visibility**: set a 1–256 UTF-8 character display UID, hide the `UID:` label, add a custom prefix, and optionally hide the bottom-left ping/signal indicator.
- **Effects**: static color, RGB color cycle (default 3 s), and typewriter animation (default 0.12 s per character).
- Click **Apply** to update immediately or **Revert** to restore the original UID.

---

## Combat & summoning

### Pink Paw Heist ESP

`anomaly.pink-paw-heist-esp`

Highlights loot boxes, per-item values, coordinates, and extraction points inside Pink Paw Heist with a minimum-value filter; stays visible even when the main menu is closed.

- **Live WebSocket feed**: enabled by default on `ws://127.0.0.1:14514` (port editable in the panel); while a web map client is connected, broadcasts live position and camera heading up to 20 Hz (including outside Pink Paw Heist in the city), while loot snapshots and deltas remain scoped to Pink Paw Heist.
- **Bank loop (developer mode)**: automates entering the bank, collecting loot above your value threshold (plus optional access cards), extracting, and waiting 8 seconds before the next round, with configurable round count (`0` = unlimited) and **Skip bank cutscenes** on by default. Click **Stop bank loop** anytime.

### Quick Ultimate

`shikari.quick-ultimate`

While the game window is focused, hold `Alt + 1/2/3/4` to switch to that character slot and continuously send `Q` until you release the number key or `Alt`. Keep the game's default slot (`1`–`4`) and ultimate (`Q`) bindings.

### Summon Lab

`anomaly.summon-lab`

Full-featured monster and character-clone sandbox split across **Blueprints / Characters / Presets / Attributes / Editor / Summon / Manage** tabs, with its catalog synced automatically from game assets and cached in `catalog-cache.json`.

- **Blueprints & playable clones**: spawn any monster blueprint or playable character clone (with native auto-skills), customize HP/ATK/DEF, **Model Scale**, and grid batch spawning (no plugin count cap), plus per-batch toggles for **Hide effects**, **Disable Boss music**, **Disable Boss dialogue**, and **Disable cutscenes**.
- **Presets & editor**: save, search, and import/export JSON presets; in blueprint mode, **Editor** lets you override numeric/boolean blueprint fields, strip specific abilities, or continuously clear effects like HP locks.
- **Group battles**: in **Manage**, uncheck **As pet**, check **Do not target the player**, and assign opposing blueprint groups to stage battles (e.g., 100 vs 100), with optional **Advanced aggro** targeting and chase-distance rules.

> [!TIP]
> Stop active battles and click **Remove all** before reloading the plugin; pair with **Health Display** for overhead HP bars on character clones.

### NPC Summon

`ouo.npc-summon`

Lists live NPC, vehicle, and other spawnable classes currently present in the world, with keyword filtering and one-click spawning in front of you.

- **Clear** only removes actors spawned by this plugin, leaving native world NPCs untouched.
- Whitelists and spawn records are saved under `Anomaly\`.

### Training Dummy

`anomaly.training-dummy`

Spawns and controls test dummies from a dedicated panel — cleaner and more reliable than injecting options into the in-game wheel.

### GodMode

`nekoniko.godmode`

No separate window — enabling the plugin activates it immediately, and disabling or reloading restores the original values. Keeps your local character at full HP, blocks incoming damage and hit-stun, and prevents fall damage.

### Infinite Stamina

`anomaly.infinite-stamina`

No separate window — continuously refills your character's movement stamina while enabled and stops as soon as you disable it.

---

## Vehicles & scenes

### Vehicle Control

`anomaly.nte-vehicle`

Enable the plugin and press **`K`** to open the vehicle menu (no developer mode needed).

- Browse the vehicle catalog for plain summons, or pick modules and skins for **Summon customized vehicle**.
- Tune speed (**0.05×–100×**), torque, and tire grip, keep land vehicles at full durability, and batch-tune nearby non-player vehicles.
- Active only in verified local worlds — silently pauses in online PVP or multiplayer racing rooms and resumes automatically when you return. Click **Restore defaults** before disabling if you want your current car's handling reverted immediately.

### AutoDrive

`anomaly.auto-drive`

In a local solo world, sit in the driver's seat, face along the route and turn off Vehicle Flight. AutoDrive steers, accelerates and brakes using the current car's controls. Routes are temporary and must be set again after reloading or changing worlds.

- Call `anomaly.auto-drive.set_route` with `points` (an array of world-space `[x,y,z]` positions in centimeters), `speed_kmh` (10–260) and `loop`. For a high-performance car, `push: true` allows faster cornering and later braking. Actual speed depends on the car and the route.
- Check `local_world`, `vehicle` and `on_route` in `anomaly.auto-drive.status`, then call `anomaly.auto-drive.start` with an optional `timeout_seconds` (1–600). Monitor distance along the route in `progress_cm` and lateral error in `error_cm`.
- Use `anomaly.auto-drive.stop` to brake to a halt or pass `release: true` for immediate handover. W, A, S, D, Space or Esc also return control. Route following does not avoid obstacles.
- Read position, yaw, speed and time with `anomaly.auto-drive.telemetry`. Interpret `rows` using `columns`, then pass `next_offset` as `offset` until it is null. Pages hold up to 256 rows. The first 60,000 position changes are retained until a new start, route or world. For lap timing, use the difference in `realtime_ms` between two crossings in the same direction with video export off. Frame-by-frame export increases elapsed wall time.
- To film independently of the player view, enable `follow_vehicle` in [CameraDirector](../../../plugins/CameraDirector/assets/mcp-guide.md) and use vehicle-relative camera keyframes.

### CreativeMode

`anomaly.creative-mode`

Place furniture, roads, geometric shapes, lights, and parked display vehicles across the world using an offscreen GPU-rendered **Asset browser** (catalog cached in `asset-catalog-v1-*.json`).

- **Place & edit**: drag asset cards straight out of the window onto any world surface, or use **Place** for a camera-following preview. Click placed objects to manipulate translate/rotate/scale gizmos (`W` / `E` / `R` toggle each handle set, `Shift` for fine control, `Ctrl` to snap, right-click or `Esc` to cancel); default limit is 100,000 objects.
- Choose **Terrain brush** in **Controls**, set the radius and strength, and drag with the left mouse button over a [heightfield tile](../../../plugins/CreativeMode/assets/mcp-guide.md#heightfield-terrain). Raise, lower, smooth, or flatten to the starting height. A cyan ring shows the footprint. A red point means no editable tile was hit. Use `Ctrl+Z` to undo a stroke, `Ctrl+Y` to redo, and `Esc` to exit.
- **Interactive furniture & lights**: recognized furniture automatically binds native interactions (seating, piano, etc.), and objects with built-in lighting can be toggled in the panel. **Never scale interactive furniture or groups containing it**, or animations and interaction points will misalign.
- **Layouts & blueprints**: save your layout before disabling or reloading, or export selections/full builds as shareable `.anobp` blueprints (import back to original world coordinates or right in front of you).

### Scene Loader

`b1ank.scene-loader`

Lists game scenes tagged as **Verified**, **Unusable**, or **Unverified** (showing verified scenes by default), switches scenes or entrances within a scene, offers **Force return to big world**, and toggles the current scene's data layers live.

- **Moonlight Pawnshop**: holds back the scene's automatic ~8-second return-to-world timer so you can explore freely; use **Force return to big world** when ready to leave.
- Data layer toggles are client-side only; dungeon instances still require the game's normal entry flow.

### Deserted

`wawmew.deserted`

A single checkbox that stops crowds and traffic from spawning (leaving stationary NPCs alone), and restores the original density when unchecked, disabled, or reloaded. Automatically re-discovers spawners on map change, with a manual **Rescan** button and no hotkeys.

### HiFi Vehicle Music

`anomaly.hifi-vehicle-music`

Replaces in-vehicle radio BGM with your local lossless music library or NetEase Cloud playlists, routed directly to your audio device without affecting game sound effects.

- **Lossless library**: supports `.flac`, `.wav`, `.mp3`, `.ape`, `.dsf`, and `.dff` (DST-compressed DFF is not supported); creates albums named after folders and picks up `cover` / `folder` / `front` / `album` artwork.
- **Audiophile output**: supports **WASAPI Exclusive / Shared**, **DirectSound**, and **ASIO**, with Native DSD / DoP / PCM modes (volume `1.0` = bit-perfect output).
- **Online streaming**: built-in Meting NetEase Cloud search and playlist import, streamed purely in memory.

> [!NOTE]
> If your local library has fewer than 7 tracks, double-click a track inside the album detail view to start playback.

### Better TV

`shikari.better-tv`

Replaces residential TV video with local MP4 files or free public Bilibili links (BV/av/`b23.tv`) purely in memory — no game files modified, and no yt-dlp or FFmpeg required.

- **Supported streams**: Bilibili playback supports free, no-login H.264 + AAC ≤720p single-stream videos only (no DASH, paid content, livestreams, or bangumi).
- **Spatial audio & controls**: manual TV selection, seek bar, and distance-based 3D audio (default: full volume ≤4 m, falloff 4–16 m, muted ≥16 m; adjustable). Cache lives in `%LOCALAPPDATA%\Anomaly\BetterTV\media-cache`.

> [!TIP]
> Turn off TV replacement in the panel before disabling or reloading the plugin.

---

## Equipment & utilities

### Equipment Manager

`anomaly.equipment-manager`

Opens a local web interface synced to your live in-game equipment inventory.

- Equip and transfer gear, run single- or multi-character loadout optimization, appraise items, rewind changes, and plan upgrades right from your browser.
- Supports separate per-account profiles and ZIP archive export/import.

### Remote Shop

`b1ank.remote-shop`

Browse, search, and favorite items across NTE merchants and branches from anywhere (sold-out items are hidden; prices and stock are still settled normally by the server).

- Favorites persist in `Anomaly/config/plugins/b1ank.remote-shop/config-favorites.json`.
- A separate **Batch** tab runs sequential purchases and automatically stops on timeout, partial confirmation, or player state change.

---

## Automation & movement

### Resource Auto Pickup

`ccyellowstar.box-auto`

Reads resource point tables and automatically collects EXP books, Magician's Gifts, parcels, furniture, figure boxes, food, prison resources, wallets, shop items, Oracle Stones, and more.

### Combat Resource Points

`ccyellowstar.combat-box`

Visits combat treasure boxes (`Gift of XX` points) and the 6 Anomaly furniture material monsters one by one, fights automatically, and caches completed spots locally.

### Clone Enter

`ccyellowstar.clone-enter`

Picks your dungeon, difficulty, and run count, then automatically enters, clears enemies, claims rewards, exits, and optionally loops. Also serves as the dungeon runner for **Auto Daily**.

### Auto Daily

`yu-1021.daily`

Chains your daily routine in fixed order — **Dungeon → Café income → Daily Activity rewards → Periodic Quests** — with individual stage buttons and a setup wizard.

- **Dungeon integration**: automatically enables/disables **Clone Enter** (requires ≥0.2.16) on demand, skipping the stage if unavailable.
- **Auto-run on every startup**: takes effect on the **next** game launch (not immediately when checked, and not on hot-reload) and automatically clicks through login.
- No global hotkey; stop anytime from the panel.

### WalletCollector

`anomaly.wallet-collector`

Scans wallet spawn points on the current map, plans a route from your position for your **Wallet target** (default `10`, range `1`–`500`), navigates point by point, and confirms each pickup. Retries alternative approaches when stuck, marks unconfirmed spots as skipped, and clears the route immediately when you click **Stop**.

### Night 999

`wawmew.night999`

Automated monster-farming loop built for **Crimson Dragon Castle** in 999 Nights, with **Start** (loop count, `0` = unlimited) and **Settings** tabs.

- **Six-step loop**: teleport to camp → refresh monsters → teleport to combat point 1 → auto combat → teleport to combat point 2 → auto combat (fill coordinates manually or capture your current position with one click).
- **Two refresh modes**: **Memory refresh** handles cooldowns directly without opening any UI; **Button refresh** clicks the campfire UI buttons normally (stand next to a campfire). On unexpected refresh errors, the script reports the reason and stops instead of running empty points.
- Moves on once no enemy is found within the search radius for 3 seconds, after the first-contact timeout (default 15 s), or after a 5-minute safety cap.

### Haunted House

`xuancaiyajiji.haunted-house`

Speed-run and supply helper for the Haunted House event: provides the numbered **18-step main flow**, **One-click complete**, and a **Boss room** shortcut, plus dedicated tabs for flyers, batteries, sanity spray, and gingerbread (click **Scan** to list the live spawns for your current run and teleport to each one).

### Auto Fish

`b1ank.autofish`

Automates casting, hooking, green-bar reeling, and continuous fishing at regular spots. Open the fishing UI, aim at the water (cast once manually after moving to a new spot), then enable **Auto Fish** (does not offer instant bites or reeling skips).

- **Auto-buy bait**: equips existing stock first and buys your chosen bait only when empty (spends in-game currency; pauses if balance is low or a request stalls).
- **Auto sell fish**: triggers one-click selling between catches once your bag hits the configured threshold, respecting locked fish.

### AutoTaxi

`b1ank.autotaxi`

Get in a taxi, click **Start taking orders** in game, then turn on **Auto-complete taxi** in the plugin panel to pick up, drop off, and chain orders automatically (special passenger dialogues may still need a manual click).

- **Multi-character encounter queue**: click **Refresh**, search/paginate, and check multiple characters to farm encounter orders in sequence (saved in `encounter-queue.cfg`; characters unavailable for the day are skipped automatically). After re-logging or switching taxis, re-enter the taxi and click **Refresh**.
- Defaults to off after startup or reload; remove any leftover `Taxi` folder when upgrading from older versions.

### AutoClaw

`b1ank.autoclaw`

Enable **Claw machine detection**, open a claw machine, wait for the doll list to populate, pick your target, and insert a coin manually — the plugin automatically grabs once the round is confirmed (one request per round). Resets to off after scene changes or reloads.

### Volleyball Win

`anomaly.volleyball-win`

During a volleyball match, click **Finish with full stars** or press **`X`** (rebindable; `Esc` cancels) to complete full-star objectives and finish the current match at 7 points with at least a 3-point lead. Requires your score to be 0–6 and the opponent's 0–4; otherwise it leaves the match untouched.

### Free Flight

`mou-mou-sama.nte-free-fly`

Toggle flight with **`F7`** (rebindable in the panel): `WASD` moves relative to the camera, `Space` rises, `Ctrl` descends and `Shift` triples the speed. Release movement keys to hover. Speed defaults to 12 m/s and ranges from 1 to 1000 m/s; noclip and camera pitch following are separate saved options.

Flight suppresses native jump, sprint and root motion, then restores the captured character state when disabled. Keyboard capture or loss of game focus stops directional input; switching characters in the same world resumes flight once the new character is ready; world changes end flight. When stopping or reloading the plugin, the host restores character state on the Game thread before releasing input interception.

Includes the standalone 0.2.10 fixes: moving starts from the engine's current accepted position to avoid startup snapback, and character handover restores the old character while disabling its retired capsule so it cannot keep pushing the current character after flight is disabled.

This version uses b1ank's character flight implementation and retains the existing plugin ID and package directory. It stores the new settings under the separate `flight` key, starting with the defaults above, and preserves the old `settings` document.

> [!WARNING]
> Turning flight off high in the air drops your character into free-fall and can cause fall damage — descend close to the ground first.

---

## Developer-mode plugins

These **6** plugins ship with the standard runtime package but stay hidden until you enable **Developer mode** under **Platform Settings → Advanced**.

### Teleport

`anomaly.nte-teleport`

Teleport to typed or captured coordinates, jump forward along your crosshair or facing direction via customizable hotkeys, and import categorized JSON point lists (relative paths resolve against the plugin's private state folder).

### Vehicle Flight

`b1ank.vehicle-flight`

Sit in a vehicle's driver seat and toggle flight to fly freely across the map.

- **Unified controls**: `WASD` along camera direction, `Space` up, `Ctrl` down, hold `Shift` for a **3× boost** (up to 1000 m/s), and instant hover on release; supports a custom toggle hotkey and optional no-collision mode.
- **Auto-pause**: pauses automatically when you exit the vehicle and resumes when you re-enter in the same scene; turning off developer mode also exits flight.

> [!CAUTION]
> **Always turn off Vehicle Flight in the panel and wait for the toggle to stay off *before* disabling or reloading the plugin**, otherwise the host may quarantine it.

### Time Accel

`wawmew.time-accel`

Scales local world time dilation to speed up animations, physics, movement, and cutscenes. Supports **Boost for N seconds** and **Continuous boost**, returning to 1× when stopped; three optional hotkeys are unbound by default. Local only — server-authoritative damage and skill cooldowns are not accelerated.

### DLL Loader

`anomaly.dll-loader`

Loads a configured native DLL on enable/reload (defaults to `dumper-7.dll` in `Anomaly\plugins\DllLoader\`, or any custom relative/absolute path) and releases it on disable/reload. Reload the plugin from the **Plugins** page after changing the path; clear the path and reload to pause loading.

### Memory Dump

`anomaly.memory-dump`

One-click dump of the live game module image, writing the raw memory image, a disassembly-ready copy with remapped section pointers, and a metadata record.

### Object Inspector

`anomaly.object-inspector`

In-game object and property inspector with search, 3D world and UI mouse picking, live property editing, method invocation, and event monitoring, with optional **CreativeMode** selection integration.

> [!NOTE]
> Six additional developer test packages (`Nearby Pickup`, `Movement Hold Probe`, `Navigation`, `Map Spawn Exporter`, `Mod Name Export`, and `Teleport Landmarks Probe`) are omitted from standard releases and are only built when running `build.cmd testplugins` (see [Building from source](../developer-guide/building.md)).

---

## Archived plugins

- **NTE Damage Dashboard** (`haaland-a.damage-dashboard`): no longer built or shipped, and replaced by [NTE Combat Tracker](#nte-combat-tracker). See [`plugins/DamageDashboard/ARCHIVED.md`](../../../plugins/DamageDashboard/ARCHIVED.md) for archival notes.

---

## Managing plugins

Press `Insert` in game and open the **Plugins** page to:

- Search, filter, or sort installed plugins.
- Enable, disable, or reload individual plugins, or click **Reload all**.
- Show or hide plugin windows via **Open / Hide** and inspect status, errors, or callback timings.

To install community plugins, see [Third-party plugins](third-party-plugins.md); to build your own, see [Plugin development](../developer-guide/plugin-development.md).
