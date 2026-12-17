# Built-in plugins

The runtime package ships with user-facing built-in plugins. Like third-party plugins, each one is a separate directory package (`manifest.json` + `plugin.dll`), and you can enable, disable, reload and inspect it on the **Plugins** page.

> [!NOTE]
> Features such as coordinates, Entity ESP and WalletCollector depend on a [Profile](nte-profiles.md). When the active Profile is missing a signature or offset, or validation does not pass, the plugin still loads but its features show as unavailable.

> [!NOTE]
> `Nearby Pickup`, `Movement Hold Probe`, `Map Spawn Exporter`, `ModNameExport`, `Teleport Landmarks Probe` and Navmesh Demo are developer test packages. Only a runtime package built with `build.cmd testplugins` includes them (see [Building from source](../developer-guide/building.md)). The other plugins ship with the release runtime package.

## Better Pose

| | |
| --- | --- |
| **ID** | `anomaly.better-pose` |
| **Purpose** | Pose, expression, keyframe and MMD-motion editing for the local player and Character Studio models. |
| **Required services** | `anomaly.core`, `anomaly.config`, `anomaly.storage`, `anomaly.profile`, `anomaly.ui`, `anomaly.localization`; `anomaly.ue5.ahud`, `anomaly.input` (optional) |
| **Requires Profile** | Yes (skeletal-mesh, render and reflection symbols) |

The plugin writes bone poses directly instead of going through the game's animation playback. Its six
pages are **Targets** (pick the model and show its skeleton), **Joints** (per-bone pitch/yaw/roll and a
body offset, with mirror, reset and drag-on-overlay), **Expression** (morph targets), **Keyframes** (an
on-screen timeline for recording, dragging and playing back), **MMD motion** (load a VMD file, map bones,
tune the dynamic parameters) and **Library** (save and load poses).

Every selected model keeps its own track and base pose, so switching targets never applies one model's
pose to another. Manual posing is an offset from the base, which is whatever pose the model was in when
editing started; the **A-pose base** button on the toolbar takes the base from the mesh's reference pose
instead, so dragging a joint afterwards is relative to that A-pose. A keyframe is refused while the bones
or the base are not ready, so a recording never silently misses data.

Library poses can be used as keyframe material: load pose A, adjust it and record a keyframe, then load
pose B and record another. A recorded keyframe stores the complete local rotation, translation and scale
of every bone at that moment plus the body offset separately, so deleting or editing a library entry
never changes keyframes already recorded. Rotation interpolates along the shortest path; translation and
scale interpolate linearly. The `betterpose-keyframes` format keeps reading the older version 1 angle
frames, and new files use version 2 with the local transforms embedded per bone name in
`pose.localPose`; when both kinds are mixed, angle frames resolve against the current model's base pose.

[Blender bridge](better-pose-blender.md) uses a separate `.bpmotion` channel and is not the same format as
the keyframe motion files above.

## Skin Swapper Lite

`Skin Swapper Lite` (`b1ank.skin-changer`) provides character accessories, glider and awakening appearance previews, and custom license plates. After you turn on **Apply plate** on the license plate page, the text follows the supported vehicles you drive afterwards; turning the switch off restores the original plate. **Animated plate** scrolls the text in a loop, and you can adjust the scroll interval. The panel shows the usable characters and the plate width. These changes only affect the local appearance, and awakening previews grant no combat bonuses.

Turn on **Use Elyms's Y2K HUD** in the **HUD** tab to keep the theme active when changing scenes. Turn it off to restore the game’s HUD for the current outfit and scene. The plugin saves the setting.

## Coordinate Display

| | |
| --- | --- |
| **ID** | `anomaly.nte-position` |
| **Purpose** | Read-only display of the current player coordinates, session (World) state and snapshot sampling metrics. |
| **Required services** | `anomaly.ui`; `anomaly.nte.session`, `anomaly.nte.player`, `anomaly.nte.metrics` (all V1, optional) |
| **Requires Profile** | Yes (player / session data depends on validated symbols) |

The plugin only reads data and does not modify game state. Use it to quickly confirm that coordinates and session data are working.

## Teleport

| | |
| --- | --- |
| **ID** | `anomaly.nte-teleport` |
| **Purpose** | Teleport the player to manually entered or read-out coordinates; supports crosshair-direction teleport, fixed-distance travel along the facing direction, and imported JSON points with category management. |
| **Required services** | `anomaly.ui`, `anomaly.config`, `anomaly.scheduler`; `anomaly.input`, `anomaly.json`, `anomaly.plugin-state`, `anomaly.nte.session/player/player-teleport` (all V1, optional) |
| **Requires Profile** | Yes (player, session and the teleport bridge depend on validated symbols) |

Crosshair teleport advances a preset distance along the current camera direction and clamps the target Z axis above the camera height plus a safety lift, so you do not land underground; forward teleport moves a preset distance along the horizontal facing. You can re-capture both hotkeys in the plugin window; captures and option edits are coalesced and written to `anomaly.config` on the scheduler's Worker (the host owns validation and the atomic replace) instead of waiting for the plugin to be disabled, and `on_stop` synchronously flushes any pending changes. Clicking **Import points** reads a point array from a JSON file path (relative paths resolve against the plugin's private state directory) and supports `color`, `name`, `x/y/z` and an optional `category`; when `category` is missing, the plugin derives the category from prefixes such as `1. Name`. The import result persists with the settings when the plugin is disabled.

## 999 Nights Script

| | |
| --- | --- |
| **ID** | `wawmew.night999` |
| **Purpose** | Fully automated monster farming loop for the 999 Nights instance. |
| **Required services** | `anomaly.ui`; `anomaly.core`, `anomaly.nte.session/player/player-teleport/navigation/combat/skills/skill-invocation/actors/entities/pickup/ui-buttons`, `anomaly.ue5.names/objects/world/framework`, `anomaly.interop.signature` (all V1, optional) |
| **Requires Profile** | Yes (session and player snapshots, the teleport bridge, reflection lookup and auto combat all depend on validated symbols) |

**This script is for the Red Dragon Castle map in 999 Nights**. The window has two tabs, **Start** and **Settings**.

**Start** page: the **Loop count** input box (**0 = infinite loop**), the **Start script / Stop script** buttons, and the live status line below them (`Round N/M · current step`).

**Settings** page: at the top, the **Refresh method** choice between **Memory refresh** and **Button refresh**; below that, three teleport points (camp, combat point 1, combat point 2), each with three coordinate rows (X / Y / Z) that you can edit directly, or you can click **Read current position as camp** / **Read current position as combat point 1** / **Read current position as combat point 2** to fill in the player's current coordinates (visible in the same frame); below that come the preload delay, and the auto combat switches and parameters.

A loop always runs six steps: teleport to camp → refresh monsters → teleport to combat point 1 → auto combat → teleport to combat point 2 → auto combat, then back to camp for the next round (repeats the configured number of times, **0 = unlimited**; every teleport waits 2 seconds to settle after landing).

**Memory refresh** calls the game's own refresh function `FinalTowerCampResetMonsterSpawners` and needs no UI open. It checks the cooldown first: at 0 seconds it sends the request right away; between 1 and 10 seconds it waits "cooldown + 1 second" and then sends; above 10 seconds it assumes the spawn was just refreshed (usually a manual click) and **skips the refresh**, going straight to combat point 1. After sending it also confirms the cooldown was actually written: if the cooldown is still 0 within 4 seconds it sends again, up to 3 rounds. When the cooldown reading is unavailable in a given environment the refresh is not blocked; the attempt is treated as sent.

**Button refresh** does not touch memory: it presses the game's own buttons — `InteractButton` (every one that exists, which opens the campfire panel), then `BtnResetMonsterSpawners`, then `BtnSure` when that step opens a confirmation dialog (skipped when the dialog never shows), then `BtnReset`. Scans and clicks are at least 200 milliseconds apart; a click counts as successful once the button disappears, hides or becomes unclickable, otherwise it retries up to 2 more times. Scanning stops as soon as `BtnReset` was pressed. When the panel opens with a disabled (unclickable) `BtnResetMonsterSpawners`, or the button has not shown up after 5 scans, the plugin presses `BtnClose`, waits 10 seconds and presses `InteractButton` again, up to 6 retries; after 6 failed retries it reports the error and stops the script. Button refresh requires the player to stand next to a campfire.

When a refresh failure is not a cooldown matter (the `FinalTowerCampResetMonsterSpawners` function cannot be found, the local player state is missing, `ProcessEvent` rejects the call, no campfire id is readable, the cooldown is still 0 after 3 rounds, or — for button refresh — no clickable `InteractButton` / `BtnResetMonsterSpawners` / `BtnReset` shows up or the button stays clickable after the retries), the **Start** page shows a `Refresh error: <reason>` line and the script stops instead of heading to the combat points with an empty camp.

The auto combat end conditions (hitting any one of them ends it and moves on to the next round):

- **First-contact timeout** (default 15 seconds, adjustable): no monster was ever encountered after combat started, so the point is judged empty;
- No monster found for 5 consecutive seconds within the **search radius** (provided by the shared module; the timer only starts after a monster has been seen) — the radius is the "cleared" definition for this point, so it has to cover the whole combat point;
- The basic attack or skill invocation failed (the target does not take damage).

The check does not use damage readings: when the damage stream is unreadable (stale offsets or mismatched participant handles), "how long since the last damage" becomes true while the monsters are still alive, and the script teleports away from a point that is not finished. Damage is only used inside the module to switch targets; it does not take part in deciding whether this point is complete.

## NTE Damage Dashboard

> [!WARNING]
> Archived: it is no longer built or shipped, and it does not appear in the plugin list. The source stays in
> `plugins/DamageDashboard/` (see `ARCHIVED.md`); what follows documents it as it was, for reference only.

| | |
| --- | --- |
| **ID** | `haaland-a.damage-dashboard` |
| **Purpose** | Show the combat damage, hits and skill distribution dealt by the player character in real time. |
| **Required services** | `anomaly.ui`; `anomaly.core`, `anomaly.diagnostics`, `anomaly.notifications`, `anomaly.nte.combat`, `anomaly.nte.session`, `anomaly.json`, `anomaly.config` (all V1, optional) |
| **Requires Profile** | Yes (combat snapshots and damage events depend on the validated NTE Combat service) |

The dashboard shows total damage for the run, hit count, highest single hit and critical rate, and also provides health / shield, party damage distribution, skill damage grouped by character, damage-taken sources, timed and permanent buffs, and recent hit records. Skills with the same name are merged, and switching between the four characters does not interrupt the accumulated data.

The plugin only counts damage dealt by the character the player currently controls. The window width is draggable and the height fits the content automatically; combat statistics come from the read-only `anomaly.nte.combat` service and do not modify character attributes or game state.

## Quick Ultimate

| | |
| --- | --- |
| **ID** | `shikari.quick-ultimate` |
| **Purpose** | While you hold `Alt` plus a number key `1`, `2`, `3` or `4`, switch to the matching character slot automatically and keep sending `Q`; releasing the number key or `Alt` stops it. |
| **Required services** | `anomaly.input`, `anomaly.ui`, `anomaly.localization` (all V1) |
| **Requires Profile** | No |

The plugin sends keys only while the current game's `UnrealWindow` is in the foreground, and it simulates a plain number-key press and release so the switch does not carry the `Alt` modifier state. It starts sending `Q` as soon as the number key is released: each press lasts `20ms`, then it waits `80ms` after the release and keeps looping while the keys are held. After you release the current number key or `Alt`, the plugin waits for the current `Q` release before cleaning up the key state. When several number keys are held at once, the last pressed number wins.

The plugin only confirms that keys were sent; it does not confirm whether the game accepted the switch or the ultimate skill. Keep the game's default character slot keys and ultimate skill key as `1-4` and `Q`.

## Nearby Pickup

| | |
| --- | --- |
| **ID** | `anomaly.nte-pickup-demo` |
| **Purpose** | Pick up `PropBox_`, `InteractBox_` and random item Actors within the pickup radius with one click, and show the host's confirmation state. |
| **Required services** | `anomaly.ui`, `anomaly.localization`, `anomaly.nte.pickup` (V1) |
| **Requires Profile** | Yes; the pickup reflection ABI and the object/name/player/entity layouts have to pass `nte-pickup-layout-v1`. |

The `nearby`, `triggered`, `confirmed`, `checking`, `unconfirmed` and `skipped` values in the interface all come from the framework ABI. `triggered` only means the interaction call finished; the confirmation window lasts at most 2 seconds, and after it expires the plugin keeps `OK` and shows `unconfirmed` separately instead of marking the whole request as failed. The button stays disabled during confirmation; the framework confirms quickly through later entity caches or `bInteractFinish` changes, and only performs one final interactability check at the deadline.

## Entity ESP

| | |
| --- | --- |
| **ID** | `anomaly.entity-esp` |
| **Purpose** | Draw world-space bounding boxes and labels for entities with the UE native AHUD. |
| **Required services** | `anomaly.config`, `anomaly.ui`, `anomaly.ue5.ahud`; `anomaly.core`, `anomaly.nte.entities`, `anomaly.ue5.names` (all optional) |
| **Requires Profile** | Yes (entity snapshots, name resolution and AHUD drawing depend on validated symbols) |

The plugin window and settings menu keep using ImGui; entity bounding boxes and labels are drawn by the AHUD on the Game thread and stay visible even when the management menu is collapsed. Settings persist through `anomaly.config`.

## Pink Paw Heist ESP

| | |
| --- | --- |
| **ID** | `anomaly.pink-paw-heist-esp` |
| **Purpose** | Show the loot and extraction points in Pink Paw Heist, with loot filterable by minimum value. |
| **Required services** | `anomaly.ui`, `anomaly.config`, `anomaly.interop.signature`, `anomaly.ue5.framework`, `anomaly.ue5.ahud`, `anomaly.ue5.names`; `anomaly.websocket`, `anomaly.nte.session/player/player-teleport/entities/actors`, `anomaly.font`, `anomaly.texture` (all V1, optional) |
| **Requires Profile** | Yes; drawing loot and extraction points requires a validated `ue5.ahud`, and the generic session, player, entity and Actor services are also gated by the Profile; the Pink Paw specific pickup signatures and layouts ship with the plugin |

The plugin window and settings menu keep using ImGui; item borders, labels and extraction points are now drawn by the UE native AHUD and stay visible even when the management menu is collapsed. The window still lists item names, values, coordinates and extraction point states. The RobBank pickable check and the native pickup call exist only inside the plugin; the host provides signature scanning, Game callbacks, AHUD drawing, name resolution, raw memory reads and the generic NTE services listed above.

In developer mode you can click "Start bank loop" to enter the bank from the open world, or to take over the current bank instance, and pick loot up according to the current minimum-value filter; with "Show access cards" enabled, the loop also tries to pick up each access card once per round. Access cards are secondary targets, and their zero-value objects stay on the map without blocking extraction; loot that reaches the value threshold still has to be confirmed as no longer pickable. Each round first waits for loot to actually be discovered, so an empty list that only contains extraction points right after loading is not treated as complete. Item prices are parsed per unit, and an item with an unrecognized price does not block other targets that are already ready; the panel shows the discovered, ready and filter-matching counts. After a refresh confirms that no targets remain, the plugin walks to an enabled extraction point and sends the game's normal extraction request, and once leaving the instance is confirmed it waits 8 seconds before starting the next round. The panel shows the current phase and the number of completed rounds.

Setting "Bank rounds (0 = unlimited)" to 0 means no limit; with a positive number, the loop stops automatically after confirming that the last round extracted back to the outside map. The round count and the "Skip bank cutscenes" option are saved, and the settings used by a run are fixed once the loop starts. Skipping is on by default; while the loop runs, after confirming that the controller is playing a recognized bank entry sequence, it waits about 2 seconds for the opening, and when the skip button and its parent control are visible, the dialog window is active, and the button is enabled and interactable, it calls the game dialog window's skip flow and lets the game handle the rest of the sequence and the window, requesting it only once per playback. The check still happens when the entry animation comes after the loot is ready; the panel shows the number of skip requests. Other cutscenes still play normally, and the panel reports when the interface is unavailable.

"Stop bank loop" stops all further actions. The loop does not resume automatically after a hot reload or a restart. Unmet entry conditions, unconfirmed pickups, no available extraction point or a wait timeout all stop the loop and show the reason for the specific phase, and failed operations are never counted as complete. When a map change invalidates the pickup context, the plugin re-prepares the loot data even if the previous list had already settled.

On the Pink Paw map the plugin also broadcasts compatible coordinate messages, full loot snapshots and loot deltas through the runtime's local `anomaly.websocket` service, and sends a clear event when leaving the Pink Paw map. WebSocket live positioning in the plugin settings is on by default, listens on `ws://127.0.0.1:14514` by default, and the port is editable in the window. Loot filtering is done by the map front end and is not affected by the value or pickable filters of the ESP menu.

## Custom UID

| | |
| --- | --- |
| **ID** | `anomaly.fake-uid` |
| **Purpose** | Change the UID shown in the interface through signature lookup and the object / name services. |
| **Required services** | `anomaly.config`, `anomaly.interop.signature`, `anomaly.scheduler`, `anomaly.ue5.names`, `anomaly.ue5.objects`; `anomaly.ui`, `anomaly.window` (optional) |
| **Requires Profile** | Required for the generic object and name services; the FakeUID specific signatures and layouts ship with the plugin |

> [!NOTE]
> The Custom UID manifest currently declares `builds: ["nte-*"]`, but the signatures and layouts built into the plugin have only been validated on known game versions. The host only provides generic signature scanning, scheduling, object snapshots and name resolution; the plugin checks its own signatures, object layouts and vtables at runtime, shows as unavailable when a check fails, and never writes anyway.

## Light Draw Distance

Enable `anomaly.light-distance` under **Plugins > Installed**. Use the slider to adjust the draw distance of loaded lights in homes, CreativeMode, and city streets from 1× to 10× in 0.1 steps. The presets are 1× (original), 2×, 3× (default), and 5×. The plugin saves your selection automatically. **Applied** means the game confirmed both rendering settings.

At 3×, a light with an 80 m draw limit can render up to 240 m away. Occlusion, fading, and scene loading still affect visibility. The plugin leaves brightness, color, and illumination radius unchanged. Longer distances can increase GPU load.

Disabling the plugin restores the previous values where possible and preserves subsequent changes made by other tools. If the world is unavailable during a map change, restoration may fail. The plugin logs restoration and save failures and continues unloading. An invalid saved multiplier falls back to 3×.

## Camera Tools

| | |
| --- | --- |
| **ID** | `anomaly.camera-tools` |
| **Purpose** | Increase draw distance and adjust the view FOV while keeping the character follow camera, or switch to a movable free camera; optionally make the scene stream in around the camera. |
| **Required services** | `anomaly.core`, `anomaly.config`, `anomaly.input`, `anomaly.ui`, `anomaly.localization`, `anomaly.interop.signature`, `anomaly.interop.hook`; `anomaly.nte.session`, `anomaly.nte.player`, `anomaly.nte.player-teleport` |
| **Requires Profile** | No (the camera signatures and layouts ship with the plugin and are validated at load time) |

The extra draw distance defaults to `0`, which means the game default draw distance is used entirely; the plugin imposes no artificial upper bound. The view FOV defaults to `0`, which means **the camera is left completely alone**: the input box then shows the game's current view FOV as read by the plugin (measured at `80` in this game; it stays `0` until a value has been read), and the step buttons start from that number instead of jumping from `0` to the minimum. Entering `0` or clicking **Restore game default** returns to that state and writes the read game FOV back; any other value is clamped to between `15` and `170` degrees and written back to the camera continuously while the plugin runs. The free camera and "stream the scene around the camera" are off by default, and the activation key is `F6`. With that option enabled, the plugin only makes the scene stream in at the local PlayerController's free camera position and rotation while the free camera is active; when it is off, the game's original streaming position is fully preserved.

## Teleport Camera

Enable **Teleport Camera** (`anomaly.teleport-camera`) under **Plugins > Installed** and choose a distant
destination that opens the transfer screen. The transition is inspired by the way GTA switches
between characters. The camera rises to 30, 150 and 600 metres above the player,
glides to the destination and descends in three stages. After a jump of more than 30 metres, the plugin
waits up to one second for the transfer screen to activate. Moving more than 3 metres from the landing
point cancels that wait. A new long jump updates the departure point. Vertical transfers also adjust
the camera to the destination's elevation. The camera may pass through a roof when landing indoors.

During longer loads, the plugin holds an aerial frame in video memory without reading the pixels back
to the CPU or writing them to disk. Two drifting cloud layers change colour with the in-game day and
night cycle. The plugin skips these layers in rain, heavy cloud or when weather data is unavailable.
If capture or HUD drawing is unavailable, the live camera keeps hovering. The camera descends when
the transfer screen closes. If the screen never signals that it has closed, the plugin stops waiting
about 35 seconds after the flight begins.

Disable the original `NTETeleportCamera` mod first. Restart the game once if its HUD blueprint is already
loaded. The plugin supports hot reload. Disabling or reloading it mid-flight restores the view and interface.
If the game had already paused world rendering and the same loading screen is still active, the plugin
restores that pause once the interface is visible again. The next qualifying transfer starts a new sequence.

## Auto Daily

Enable `yu-1021.daily` under **Plugins > Installed**. Turn on the main switch and select the stages you want to run. You can run dungeons, collect café income, and claim daily and periodic rewards. The dungeon stage uses Clone Enter and lets you select the dungeon, difficulty, and number of runs.

Enable automatic startup to run the selected stages in order after the world loads. You can stop the routine from the panel at any time.

## WalletCollector

| | |
| --- | --- |
| **ID** | `anomaly.wallet-collector` |
| **Purpose** | Scan the wallet spawn points on the current map, plan a route for the target count, move to each point automatically and confirm through the pickup service that the wallet has been collected. |
| **Required services** | `anomaly.core`, `anomaly.ui`, `anomaly.localization`, `anomaly.nte.player`, `anomaly.nte.pickup`, `anomaly.interop.signature`, `anomaly.ue5.names`, `anomaly.ue5.objects`; `anomaly.nte.session`, `anomaly.nte.navigation`, `anomaly.nte.map-landmarks`, `anomaly.ue5.framework` (all V1, optional) |
| **Requires Profile** | Yes; the player, pickup, pathing and map landmark services come from the active Profile's feature gate, and the wallet point signatures plus the UE5 object / DataTable layouts are also validated while the plugin runs. |

**Wallet target** in the window defaults to `10` and is adjustable between `1` and `500`. After you click **Start Auto Pickup**, the plugin waits for the scan to finish, plans a route starting from the player's current position, moves point by point, waits for the interaction and verifies the pickup result; when pathing stalls it tries other approach directions, when a pickup is unconfirmed it retries automatically, and points that still stay unconfirmed count as "skipped". **Stop** stops the current movement and clears the unfinished route.

**Navigation pickup** is used by default. When the map landmark service is available, the plugin uses it to optimize cross-region routes; when the service is unavailable, it carries on with regular pathing.

## Free Fly

| | |
| --- | --- |
| **ID** | `mou-mou-sama.nte-free-fly` |
| **Purpose** | Let the character move freely through the air and through walls: hold WASD to fly horizontally, Space to rise and Ctrl to descend; the toggle hotkey and both speeds are edited in the panel and kept across sessions by `anomaly.config`. |
| **Required services** | `anomaly.ui`, `anomaly.localization`, `anomaly.input`; `anomaly.config`, `anomaly.json`, `anomaly.nte.session`, `anomaly.nte.player`, `anomaly.nte.player-teleport`, `anomaly.nte.player-hold` (all V1, optional) |
| **Requires Profile** | Yes (player, session and the teleport bridge depend on validated symbols) |

While flying, the plugin has exclusive control of the character: regular movement that is suppressed by the freeze is instead driven by the plugin with the same key set. Movement is placed through `anomaly.nte.player-teleport`, which the host executes with `bSweep=false` and without collision checks, so you can pass straight through walls; gravity freeze prefers the hold entry at the end of the `player` service table, with the standalone service as a fallback. When the camera direction is unavailable, `WASD` degrades to movement along the world axes. The toggle hotkey defaults to F6 and can be re-captured and persisted in the plugin window.

The three panel settings (toggle hotkey, horizontal speed, vertical speed) share one `anomaly.config` document: the host owns the storage location, JSON Schema validation, the atomic replace and version migration, and the plugin only registers the schema and reads or writes the document. A slider drag produces no disk write while it lasts and writes once after it settles (about 0.4 s); a hotkey capture is a single action and writes immediately. The older schema v1 stored the hotkey alone; upgrading fills in both speeds through the host's migration channel and keeps the existing hotkey. When `anomaly.config` is unavailable the panel degrades to session-only settings and says so in place.

Placement is triggered on demand (when there is input, or when the character deviates from the target by more than 15 centimeters), not every frame: host teleports go through ProcessEvent, and calling it every frame visibly drops frames. Disabling, `on_stop` and `on_unload` all `release` the hold, hand gravity back and turn control off, so no persistent change is left behind.

> [!WARNING]
> Turning flight off at a high position above the ground makes the character free-fall in place and can cause fall damage; descend close to the ground before turning it off.

## Jelly

| | |
| --- | --- |
| **ID** | `shikari.jelly` |
| **Purpose** | Make the characters, vehicles and other dynamic models in view keep squashing and stretching (approximately preserving volume), and restore every modified component when it stops. |
| **Required services** | `anomaly.core`, `anomaly.interop.signature`, `anomaly.ue5.names`, `anomaly.ue5.objects`, `anomaly.ue5.framework`, `anomaly.nte.actors`, `anomaly.nte.player`, `anomaly.nte.session`, `anomaly.ui`; `anomaly.localization`, `anomaly.config` (all V1, optional) |
| **Requires Profile** | Yes; the call entry and object registry are validated at load time, and reflection properties are compared by name against the active reflection |

**Amplitude** and **Frequency** set how strong and how fast the squash is, **Max models** limits how many models are affected at once, and **Pause between bounces** keeps a still interval between bounces in which the model returns to its original shape. With **Spin models (up axis)** enabled, models rotate around the vertical axis, and the speed is set by **Spin speed** (the pause only affects deformation, spinning continues as usual). **Include physics-driven vehicles** decides whether whole vehicles (cars being driven) are scaled together with their physics bodies; when it is off, these vehicles do not deform at all, and their attachments are restored along with them.

Hidden, static, instanced and multi-part models are skipped: **Last skip** in the window and the lines starting with `jelly:` in `Anomaly\logs\anomaly-runtime.log` explain why each class was rejected.

## UI Buttons

| | |
| --- | --- |
| **ID** | `anomaly.ui-buttons` |
| **Purpose** | List every UI button in the game, classified as clickable / not clickable / hidden with the reason given; identify a button by hovering over it and pressing the hotkey; invoke the button's click event directly instead of simulating the mouse. |
| **Required services** | `anomaly.core`, `anomaly.ui`; `anomaly.input`, `anomaly.nte.ui-buttons` (all V1, optional) |
| **Requires Profile** | Yes; button scanning, occlusion checks and clicking are all provided by `anomaly.nte.ui-buttons`, and the active Profile has to pass `nte-ui-buttons-layout-v1`. |

The plugin is only a debug panel for the button service: it does not scan objects itself and does not call game functions. Clicking **Scan buttons** builds the button catalog, and **Click** runs after the host re-confirms that the button is still clickable. Buttons that are occluded by other interfaces, disabled or locked are not clickable by default; **Force click** skips that check and can put the game into an abnormal state, so use it for debugging only.

Besides ordinary buttons, the catalog also lists tabs / radio buttons (type shown as **Radio**) and list entries (**List entry**), for example the tabs on the left of the adventure handbook and the character list. Selected tabs still show as clickable; locked tabs and locked entries count as not clickable.

**Button pickup**: hover over a button in the game and press F8 (rebindable in the panel), and the top of the panel shows the buttons under the cursor, with the innermost one first when they are nested. **Pick after 3 seconds** covers situations where pressing a hotkey is inconvenient. With **Show UI layers** checked you can see which interfaces each UI layer currently shows, and which interfaces are judged to occlude the layers beneath them.

## CreativeMode

| | |
| --- | --- |
| **ID** | `anomaly.creative-mode` |
| **Purpose** | Browses rendered model thumbnails, places furniture, roads, shapes and parked vehicles in the current world, and edits/saves placements with world-space handles. |
| **Required services** | `anomaly.ui/window/input/texture/texture.gpu/localization/core/config/storage/scheduler/profile/json/mcp/game-lifecycle`, `anomaly.interop.signature`, `anomaly.ue5.build/ahud/objects/framework`, and `anomaly.nte.session/player` (V1), plus `anomaly.ue5.names` (V2) |
| **Requires Profile** | Yes; the packaged `profile/compatibility.profile.json` and reflected native function contracts must validate. |

CreativeMode ships with the standard runtime. Enable it under **Plugins > Installed** to open the asset browser and editing toolbar.

The **Asset browser** has categories and folders on the left, thumbnail cards in the center, and a model viewer on the right. The engine renders models offscreen and shares their GPU textures directly, without CPU readback. It generates 256×256 images one at a time for the current page and selected model, caching up to 64 images. A single material-preview pipeline retains base color and emissive materials with fixed exposure, a plain dark background and no vignette or world color grading. Right-drag to orbit and use the wheel to zoom. Dragging prioritizes the viewer, reuses its model, render target and imported GPU texture, and coalesces requests every 33 ms. Hiding the browser stops capture. UI, categories and common object names support Chinese; resource paths retain their original identifiers. The catalog comes from the engine asset registry, including unloaded StaticMesh and SkeletalMesh assets. A Worker builds the catalog and caches it by game build under the plugin state directory's `asset-catalog-v1-*.json`. The same version reads this cache directly; a changed game build or manual refresh queries the registry again. Cache shards stay below the Host's 4 MiB entry limit, commit their index last, and rebuild when damaged. Enter a complete mesh path under **Fine adjustment** if needed. Selecting or dropping an unloaded model starts asynchronous loading and completes its preview or placement afterward, without visiting its original area. Time waiting in the queue does not count as a generation timeout.

With the host menu open and the cursor released, drag an asset card out of the window and release over a world surface to place the model there. Cards can also be selected and placed while their thumbnail is loading or unavailable. Alternatively, **Place** starts a collision-free preview with a yellow outline that follows the view, and **Place here** fixes it. Dragging a preview handle stops it following the camera; start the preview again to resume following.

Click a placed object in the world or select it in **Edit placements**. The selected object has a blue outline. Drag the arrows, rings, or squares to move, rotate, or scale it. The toolbar and W / E / R independently toggle each handle group's visibility. Hold Shift for fine adjustment or Ctrl to snap, and right-click or press Esc to cancel the current drag. Numeric fields are collapsed under **Details and fine adjustment**. The object limit defaults to 100,000 and can be adjusted in **Layout and settings**. Vehicles are fixed models without driving or vehicle interactions. Collision requires the mesh's original collision body or physics asset.

**Furniture and lights.** CreativeMode automatically binds native interactions for recognized furniture. If binding fails, it displays a warning and keeps the static model. Leave space to approach seats. **Never scale interactive furniture or a group containing it.** Scaling can misalign seated animations, interaction points, and piano cameras. For objects with original lighting, you can toggle their lights in the panel.

**Layouts and blueprints.** Save your layout or export a blueprint before disabling or reloading the plugin. **Save current layout** replaces the previous save and excludes previews. To restore it, return to the same world and clear the placement list. In the blueprint tab, export the selection or all placed objects to an `.anobp` file. On import, restore the original positions in the same world or place the blueprint in front of the player.

**Native objects.** You can move, hide, and restore supported world objects. On shutdown, the plugin attempts to restore tracked native objects. The engine removes spawned objects as game time advances. Larger scenes can take longer.

## Camera Director

| | |
| --- | --- |
| **ID** | `anomaly.camera-director` |
| **Purpose** | Edits and previews camera routes and exports complete H.264 MP4 videos |
| **Requires Profile** | Yes; `profile/compatibility.profile.json` ships with the plugin |

Enable CameraDirector under **Plugins > Installed**. Add the current camera pose as a keyframe, then edit its time, position, rotation, and field of view. Routes support regular motion and time-lapse capture, JSON import/export, and absolute or relative coordinates. Relative routes can be moved and rotated together using an anchor.

Video export defaults to 1920×1080 at 60 FPS. Capture speed is independent of output frame rate: high-quality mode captures at up to 5 FPS, renders at twice the output resolution, and waits for four settling frames. A 10-second video still contains 600 frames. Game time synchronization is enabled by default, advancing simulation by 1/60 second per output frame at 60 FPS so slower capture preserves normal game speed. Exported videos contain no audio or game/editor UI.

With CreativeMode enabled, progressive construction capture reveals objects by height or group order through IPC. Completion, cancellation, or plugin shutdown restores their original visibility. Ordinary shots and route editing work independently of CreativeMode.

AI tools use the `anomaly.camera-director.*` prefix. See the [MCP and route format guide](../../../plugins/CameraDirector/assets/mcp-guide.md) for schemas, route examples, and export controls.

## Scene Loader

| | |
| --- | --- |
| **ID** | `b1ank.scene-loader` |
| **Purpose** | Lists the game's scenes and switches between them through the game's own entrances; switches entrances inside a scene, forces a return to the big world, and toggles the current scene's data layers. |
| **Required services** | `anomaly.core`, `anomaly.ui`, `anomaly.ue5.names` (V2), `anomaly.ue5.objects`, `anomaly.ue5.framework`, `anomaly.ue5.world`, `anomaly.interop.signature`; `anomaly.localization`, `anomaly.window`, `anomaly.ue5.process-event` (optional) |
| **Requires Profile** | No (locates the object table and the current world by its own AOB patterns and depends on the `memory-read`/`memory-write` capability) |

The scene list comes from the game's level, transfer and clone tables. Each scene carries one of three
states: **Verified** (entering worked in live tests), **Unusable** (it failed; selecting it shows the reason
and the switch button is disabled) and **Unverified** (not tried). By default only switchable, verified
scenes are listed.

- **Entrance**: another entrance of the current scene can be chosen too, which teleports inside the scene without leaving it.
- **Force return to big world**: teleports to the big-world entrance closest to the last big-world position; single-player scenes go through the game's exit flow.
- **Scene data layers**: reads every data layer of the current world, and each checkbox shows the real state (checked means activated). Ticking opens a layer and unticking closes it; the list is re-read about a second later, so a change the game did not apply springs back. **Open all** and **Close all** handle every layer at once. In the big world only single layers can be toggled and the bulk buttons are off, because the big world mixes in layers that must stay closed and layers that follow quest stages.
- **Moonlight Pawnshop**: about 8 seconds after arrival this scene's own logic sends the player back to the big world. While heading there or staying, the plugin holds that exit request back, and releases it on leaving, on a force return and when the plugin stops; use **Force return to big world** to leave.

Layer toggles and the held request only change the local client: the server does not know about them,
some interactions may not work, and the server sends the layer states again after you leave the area or
re-enter the scene. Instance scenes need the game's own instance entry flow and cannot be teleported into.

## Deserted

| | |
| --- | --- |
| **ID** | `wawmew.deserted` |
| **Purpose** | A single checkbox: when checked, neither crowds nor traffic spawn any more (the streets are empty), and unchecking restores the values from before it was checked. Stationary NPCs are unaffected. |
| **Required services** | `anomaly.ui`; `anomaly.core`, `anomaly.interop.signature`, `anomaly.ue5.names`, `anomaly.ue5.objects`, `anomaly.input` (all V1, optional) |
| **Requires Profile** | No (locates the crowd/vehicle spawners by its own AOB patterns and depends on the `memory-read`/`memory-write` capability) |

The plugin adjusts two existing sets of knobs directly and does not add or replace the game's spawn logic:

- Crowds: the `HTMassCrowdSpawner` default density tier and its **day/night/clear/rain/snow environment multipliers** on each Density Profile;
- Vehicles: the `MassSpawner` spawn count multiplier and spawn cap, plus the guaranteed online vehicle count of `HTMassVehicleSpawner`.

When checked, it first reads the **current values** of these fields as the initial values and writes them to disk, then pushes them to the minimum; it only writes once when checking and once when unchecking, with no periodic polling or write-back. Disabling or reloading the plugin also restores the initial values, so the world is not left with empty streets. The window hotkey is fixed at F8, the toggle hotkey is changeable and unbound by default; the checked state and the initial values persist in the plugin storage directory.

## Summon Lab

| | |
| --- | --- |
| **ID** | `anomaly.summon-lab` |
| **Purpose** | Summon and manage blueprints and playable character clones, including attributes, model scale and battle relationships. |
| **Required services** | `anomaly.ui`, `anomaly.localization`, `anomaly.config`, `anomaly.profile`, `anomaly.json`, `anomaly.core`, `anomaly.ue5.objects`, `anomaly.ue5.names`, `anomaly.ue5.process-event`, `anomaly.nte.session`, `anomaly.nte.player`, `anomaly.interop.signature`, `anomaly.interop.hook`, `anomaly.scheduler`, `anomaly.storage` |
| **Requires Profile** | Yes; the host loads and validates the package profile before the plugin uses its compatible layouts and symbols. |

The window pages are **Blueprints / Characters / Presets / Attributes / Editor / Summon / Manage**. The **Editor** tab remains visible in character mode, but is greyed out and cannot be clicked because its blueprint-only field, ability and effect rules do not apply to playable character clones. It becomes available again when blueprint mode is selected.

**Characters** lists public playable character entries and excludes NPC and non-public entries. Select a character, configure the next batch's health, attack, defense and other supported attributes on **Attributes**, then set the name, quantity and spacing on **Summon**. Character clones use the game's native mirrored-character construction, combat effects and automatic skill flow, with the player's level. Failed initialization or attribute verification removes the affected clone and stops the remaining batch.

The **Manage** page contains clones and ordinary summoned entities together. It provides opponent selection, battle groups, target priorities, chase distance and stop controls. Clones can fight other clones and ordinary summons, subject to the game's native camp relationships. The **Do not target the player** option can be selected before summoning; without an assigned opponent, the clone stays idle.

Blueprint mode provides the asset catalog, optional source combat configuration, per-blueprint editor rules and batch summon controls. The blueprint catalog is refreshed from the game's Asset Registry and cached through the host storage service. The editor can override supported boolean, 32-bit integer and floating-point blueprint fields, remove selected GameplayAbility classes, and continuously clear selected GameplayEffect classes for future summons. These rules apply only to plugin-managed instances and may not undo logic that already ran during construction.

Blueprints and character clones share **Model Scale**. Set the next batch's scale on **Summon**, or adjust an individual entity or group on **Manage**; **Restore Original Size** returns the first recorded scale. Attached effects that inherit model scale follow the model, while independently spawned or absolute/world-space effects are not guaranteed to scale with it. Scale settings and presets are persisted through `anomaly.config`.

Summon batches use the selected blueprint or character, name, level and attributes captured when the summon button is clicked. The grid starts from the player's position and facing, avoids managed entities and blocked cells, and can be cancelled while pending. Boss music, boss dialogue and cutscene suppression are independent per-batch options.

The plugin stores the current selection, filters, summon settings and presets through the host configuration service, so they survive plugin reloads and game restarts. Profile compatibility data stays in the package profile and is never written back by user settings.

## NTE Vehicle

| | |
| --- | --- |
| **ID** | `anomaly.nte-vehicle` |
| **Purpose** | Vehicle catalog, plain and customized summons, current driving state, 0.05–100x speed, torque, wheel friction, land-vehicle durability protection, and batch tuning of loaded non-player vehicles. Identification, reflection validation, summoning and parameter access all run in the plugin. |
| **Required services** | Generic memory, Profile/JSON, UE5 names/objects/ProcessEvent/Game-thread services, plus player snapshots, UI, input, windows, localization and plugin state. |
| **Requires Profile** | Yes; the host loads the package's `profile/compatibility.profile.json`. Vehicle fields are validated by reflected name, type and size; unavailable or incompatible bindings disable the affected operation. |

Enable the plugin on the **Plugins** page, then press **K** to open the vehicle menu. Developer mode is not required. Select a model for a plain summon, or choose modules and a skin before using **Summon customized vehicle**; models without available skins use the game's default materials. The menu displays summon results and failure reasons.

The plugin performs vehicle operations only in a verified local world. In online PVP, multiplayer racing rooms, travel and unknown world states, the menu remains visible while background vehicle operations are silently ignored and queued requests are discarded. No restriction or recovery message is shown. Durability hooks apply only to vehicles in the approved world and also check the racing mode when the event occurs. Operations become available again after returning to a local world; saved preferences are preserved.

Disabling the plugin stops ongoing speed and durability maintenance. To restore the current vehicle's parameters, use **Restore defaults** before disabling it. Vehicle functionality is owned and called entirely within the plugin.

## Developer-mode debugging plugins

After you enable session developer mode, the plugin catalog also shows `Teleport Landmarks Probe` (`anomaly.teleport-landmarks-probe`). It enumerates every teleportable landmark the framework provides, showing `TeleportID`, owning world, world coordinates, floor, type and override destination coordinates for each entry, and it lets you submit a `Normal` or `SellingIndulgences` teleport from the options. The plugin only consumes `anomaly.nte.map-landmarks`: it stores no signatures or offsets and does not scan objects, parse DataTables or call UE `ProcessEvent` itself; after developer mode is turned off it no longer appears in the installed plugin view and does not execute teleport requests.

### Movement Hold Probe

| | |
| --- | --- |
| **ID** | `anomaly.nte-movement-hold` |
| **Purpose** | Toggle the host's character hold (`anomaly.nte.player-hold`) with one button and show the gravity scale, velocity and movement mode live, so the hold behaviour of the teleport arrival window can be verified on a real client. |
| **Required services** | `anomaly.core`, `anomaly.nte.player-hold` (optional), `anomaly.nte.player` (optional) |
| **Requires Profile** | Yes; `anomaly.nte.player` and `anomaly.nte.player-hold` are provided by the active Profile, and when the service is not published the panel still shows and reports that it is not available yet. |

The panel shows `held` / `refused`, the live gravity scale and velocity, and `mode` (an `EMovementMode` value, `3` being `MOVE_Falling`). **mode=3 is normal** while frozen: the host only holds gravity and velocity and does not change the state the character is in (the game writes its own mode back every frame, so changing it accomplishes nothing). What really decides whether a teleport kills you with fall damage is **where the character is standing at that moment** — the host now teleports first and freezes at the destination, so the fall anchor is at the destination. `refused` means the host rejected the freeze (the reason is written to the host log), and the character then lands as if it had not been frozen.

### Map Spawn Exporter

In developer mode you can also use `Map Spawn Exporter` (`anomaly.map-spawn-exporter`). After you click **Scan static map**, it enumerates the static DataTables in the UE object registry on the plugin side and parses `TeleportPoint` and Monster spawn rows with reflected coordinate fields, as well as OracleStone and RandomItem rows; it does not walk the UWorld Actor/Entity snapshots. Clicking **Export JSON** atomically writes `map-spawns.json` into the plugin storage directory through host storage, and the file contains the point type, row ID, map name, source table and 3D coordinates. When the candidate DataTable is not loaded or the current Profile does not support it, that category shows as unavailable, and loaded objects are never used to infer points.

### DLL Loader

| | |
| --- | --- |
| **ID** | `anomaly.dll-loader` |
| **Purpose** | Load the configured native DLL when the plugin is enabled or reloaded, and release the DLL's load reference when the plugin is disabled or reloaded. |
| **Required services** | `anomaly.config`, `anomaly.ui` |
| **Requires Profile** | No |

The default target is `dumper-7.dll`. Put the target DLL into `Anomaly\plugins\DllLoader\` and enable the plugin to load it; you can also enter a package-relative or absolute path in the plugin window. A path change is only kept in memory during the render callback, so reload the plugin from the **Plugins** page afterwards, and the lifecycle saves the settings, releases the old DLL and then loads the new path. Clearing the path and reloading disables DLL loading.

### Time Accel

| | |
| --- | --- |
| **ID** | `wawmew.time-accel` |
| **Purpose** | Set a time dilation multiplier on the local world to speed up the overall game pace (animations, physics, local movement, cinematics, including the player character); supports "boost for N seconds" and "continuous boost", restoring 1x when the time is up or it is stopped. |
| **Required services** | `anomaly.ui`, `anomaly.core` (optional), `anomaly.ue5.names/objects/process-event` (optional), `anomaly.nte.player` (optional), `anomaly.input` (optional), `anomaly.storage` (optional), `anomaly.scheduler` (optional) |
| **Requires Profile** | No (writes world settings through `anomaly.core::write_memory`; depends on the `memory-read`/`memory-write` capability) |

The plugin is only available in **developer mode** (`audience` is `developer`, and it also checks the developer mode switch at runtime). The multiplier, duration and the three function keys (boost once / continuous boost / restore now) are all adjustable in the window and persist as soon as they change; the three function keys are unbound by default. Time dilation is a local world setting, so server-authoritative results (damage, skill cooldowns and so on) do not get faster.

## Volleyball Win

Enable **Volleyball Win** (`anomaly.volleyball-win`) under **Plugins > Installed**. During a volleyball
match, click **Finish with full stars** or press the default hotkey `X`. Each press applies only to the current match.

Your team must have 0–6 points and the opposing team 0–4. Outside that range, the plugin displays
the limits and leaves the match unchanged. Otherwise, it updates your character’s match record for
the full-star objectives, picks a random final score between the opponent’s current score and 4,
then brings your team to 7 points for a lead of at least 3. Check the game’s results screen for the
final star rating and rewards.

Click **Hotkey** and press a new key to save it, or press `Esc` to cancel. If the key is already in use,
choose another key or use **Finish with full stars**.

## Time of Day

`Time of Day` (`tpwalk1145.time-of-day`) jumps the local world time to a chosen hour and can lock it there.

Once in the world the window shows the current game time. Pick the target with the **Hour** and **Minute** fields and click **Apply** to jump; **Sync now** fills the fields with the current time, and the **Dawn 06:00 / Noon 12:00 / Dusk 18:00 / Midnight 00:00** presets jump immediately. **Lock time** keeps re-applying the locked moment; the button turns into **Unlock time**, and clicking it again lets time flow again.

The bottom of the window also controls the weather: it shows the current weather index, the **Default / Sunny / Rain / Snow** buttons call the game's own weather switch, and **Lock weather** keeps re-applying the selected value until you unlock it.

Both time and weather writes go through the game's world sky object (`UltraDynamicSkyBase`, live instance `Ultra_Dynamic_Sky_HT_C`). The plugin validates the reflected function signatures before binding and degrades the affected feature with a reason when one does not match; the `ParmsSize` values and call counters at the bottom of the window are there for diagnosis. These features only change local visuals and never touch server state; time and weather are replicated by the server, so an online session may correct them. Disabling or reloading the plugin releases the locks.

## autofish

`autofish` (`b1ank.autofish`) supports automatic casting at ordinary fishing spots, reeling in after a bite, following the green bar while reeling, and continuous fishing. Open the fishing interface and aim at the water first; after changing fishing spots, cast once manually, then turn on **Enable autofish**.

**Auto-buy bait when empty** lets you pick the bait type and the amount per purchase, and shows the unit price, total cost and stock. When the currently equipped bait runs out, it equips existing stock of the selected bait first and only buys when there is no stock, waiting for the purchase to arrive before continuing. This feature spends in-game currency, and it pauses when the balance is insufficient or a request does not complete, to avoid duplicate purchases.

**Auto sell fish** shows the storage count and the locked count, and once the adjustable threshold is reached it calls the game's one-click fish selling flow and follows its retention rules. Selling only happens between fishing sessions, and fishing continues after the stock decreases. The configuration and the cast point are saved by a background task. The fish-catch display is sped up; the plugin does not offer experimental features such as instant bites or skipping the reeling minigame.

## GodMode

`GodMode` (`nekoniko.godmode`) takes effect as soon as it is enabled and restores the game's original values when it is disabled. The plugin has no window and no separate toggle: enabling the plugin is the switch.

While enabled it keeps the local character's health at its maximum every frame, opens the game's own damage-limit switches (`LimitCanbeDamage`, `LimitReduceHP`, `LimitHitBack`, `LimitBeLinked`, `LimitSuppress`, `LimitFloating_HitDown`, `LimitFloating_Floating`, `LimitTraction`, `LimitHitPause`), closes `IgnoreLimitCanbeDamage`, and clears local fall damage with a raised fall-damage threshold.

Every field it changes is recorded before the first write and restored on the game thread when the plugin is stopped or reloaded. The damage limits, fall-damage floats, and health fields are all resolved by reflected property names and verified by field type before use, while the engine globals and base layout come from the Profile; if any field fails verification, that part is skipped while the rest keeps working.

## Managing plugins

On the **Plugins** page you can:

- Search / filter / sort installed plugins.
- Enable, disable or reload a single plugin.
- Inspect plugin state, failure reasons and callback timings.
- Control plugin windows with **Open / Hide**; **Reload all** explicitly triggers a full reload.

To download and install third-party plugins see [Third-party plugins](third-party-plugins.md); to write your own plugin see [Plugin development](../developer-guide/plugin-development.md).
