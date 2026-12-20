# 镜头导演 MCP

Discover live schemas with `anomaly.tools`. Tools use the prefix
`anomaly.camera-director.`. Read `status` for the current camera pose, world,
saved route document, CreativeMode IPC state and asynchronous export progress.

`camera.set_path` accepts exactly one of `path` or `route`. Use `path` for a
world-space route: `keyframes` contain centimeter `position`, degree
`[pitch,yaw,roll]` `rotation`, horizontal `fov` and route-second `time`.
The first time is zero and later times increase strictly. At most 128 keys and
86,400 seconds are supported. Two keys are required for playback and video.
An empty absolute `world` binds to the current world. `smooth` uses continuous,
bounded cubic tangents; `loop` affects preview only. `playback_rate` scales the
route timeline. `timelapse` and `sample_interval` set the real acquisition
interval, independently of the output FPS.

Use `route` to supply a portable route stored as a `.json` file:

```json
{
  "version": 1,
  "coordinates": "relative",
  "origin": {"position": [1000, 2000, 300], "yaw": 90, "world": "current world path"},
  "path": {
    "world": "",
    "keyframes": [
      {"time": 0, "position": [0, -500, 100], "rotation": [-10, 90, 0], "fov": 60},
      {"time": 8, "position": [500, -500, 200], "rotation": [-15, 130, 0], "fov": 55}
    ]
  }
}
```

Relative XY positions rotate around world Z by `origin.yaw`, then translate by
`origin.position`. Relative yaw adds `origin.yaw`; pitch and roll retain UE
angles. Absolute mode stores world poses directly and uses `path.world`.
`coordinates` converts the saved route without changing its resolved world
poses. Supply `origin` when selecting relative mode, or omit it to use the
current camera. `creative.origin` reanchors a relative route to the selected
CreativeMode bounds center and selection yaw through IPC.

`route.export {path,overwrite?}` saves the document. `route.import {path,origin?}` imports
one; an optional origin relocates relative files. The file operation runs on
Worker and completes the MCP request when done. `status.file_busy` also exposes
its state. Import validates the document before replacing the current route.
Files are limited to 1 MiB and local `.json` paths; UNC shares, device paths and
alternate data streams are rejected. Long local paths are supported. Export
creates a new file by default. Use `overwrite: true` to atomically replace an
existing valid camera route; unrelated JSON files are preserved. The native
save dialog provides explicit overwrite confirmation for UI exports.

`camera.control {action,time?}` supports `play`, `pause`, `stop`, `seek`. Seek
pauses at the requested route time. Stop restores the previous view target.
Route edits and imports require playback/export to stop first.

`camera.video_export` accepts optional `video` and `construction` objects
and three mutually exclusive booleans, `follow_player_camera`, `follow_vehicle`
and `track_vehicle`. Stop preview and disable construction for any follow shot.

```json
{
  "video": {"path": "C:/Videos/house.mp4", "width": 1920, "height": 1080, "fps": 60, "bitrate": 20000000, "capture_fps": 5, "render_scale": 2, "settle_frames": 4, "sync_game_time": true},
  "construction": {"enabled": true, "order": "height", "selected_only": false}
}
```

Set `follow_player_camera: true` at the top level for a HUD-free driving shot.
Stop any route preview and pass `"construction": {"enabled": false}` if building
was previously enabled. Two keyframes in the current world still define the
timing. The offscreen camera uses the player's live position, rotation and
horizontal FOV for each frame. Capture fails if the camera becomes unavailable.
This option defaults to false on every export and leaves the player view unchanged.

Set `follow_vehicle: true` for an independent chase camera. Stop route preview
and disable construction first. The vehicle replaces any saved route anchor.
Keyframe positions are centimeters relative to the driven vehicle's origin,
in forward, right and up order. Yaw is relative to the vehicle's heading.
Pitch and roll stay relative to the horizon, and FOV follows the route.
For example, two keys at 0 and 4 seconds with `position: [-750, 0, 215]`,
`rotation: [-8, 0, 0]` and `fov: 70` follow the car from behind without
turning the player's camera. Leaving the vehicle fails the capture.
The next export defaults to ordinary route playback.

Set `track_vehicle: true` for a trackside pan or crane shot. Use identical
world positions at both ends for a stationary camera, or move it along the
route. Each frame aims 60 cm above the driven vehicle's origin and then adds
the sampled pitch and yaw offsets in degrees. Zero offsets centre the car.
Roll and horizontal FOV come directly from the keyframes. This mode only
applies to the requested export and fails if the player leaves the vehicle.

`fps` is the output playback rate. `capture_fps` (1–60) limits real-time
acquisition independently: a 10-second, 60 FPS route still requires 600 unique
captures, so 5 FPS acquisition takes at least 120 seconds. `render_scale` 2
renders at twice the output width and height, then downsamples in linear light
on the encoder thread. `settle_frames` (1–8) renders each camera pose that many
times before readback; each render waits for Present acknowledgement. The
high-quality UI preset uses capture_fps 5, render_scale up to 2 and settle_frames 4.
`status.capture_limits` reports the running host's maximum readback dimensions;
the original V1 host supports 2048 per side, the updated host supports 4096.
The preset uses the largest supported scale. Restart to load an updated core
for 3840x2160 acquisition.
`sync_game_time` defaults to true: each output sample advances the game world
by exactly `1/fps` seconds. Native world dilation holds simulation at zero
while that sample settles, is read back and is encoded; reflected world frame
limits make the next step independent of capture throughput. The actual game
clock is checked after each step. Original world dilation and frame limits are
restored on completion, cancellation and plugin stop. `status.video` reports
`game_seconds`, `game_step_frames` and `time_restored` for verification.
Native Game-thread event observation closes each step before the optional
plugin Update admission gate, so a skipped UI/plugin update cannot add a tick.
Set `sync_game_time: false` for real-time timelapse, where characters, vehicles
and weather continue running between captures and appear accelerated.
Timelapse sample_interval and capture_fps both bound acquisition speed; the
longer interval wins. No repeated padding or motion-interpolated frames are
introduced, and both route endpoints are retained.

Use `order: "groups"` for ascending CreativeMode group IDs, then bottom-to-top
within each group. `height` sorts by world bounds bottom. Only originally
visible objects participate. Capture starts empty, reveals objects across the
middle 84% of output frames and holds the finished building at the end.
Construction temporarily changes the live scene through the
`anomaly.creative-mode.camera` IPC endpoint; it never calls CreativeMode private
C++ code or its MCP handlers. Editing is blocked during that capture.
Completion and cancellation restore original visibility. The provider's
five-second renewable ownership lease also restores visibility if the camera
plugin unloads unexpectedly. Read CreativeMode's scene guide before planning or
editing a building.

Poll `status.video`: preparing, recording, finalizing, completed/failed/cancelled.
Every output frame receives its own route sample. Slow acquisition lengthens
export time, preserving all camera positions. Render-affinity IPC dispatch keeps
acquisition running when plugin windows or all plugin UI are hidden; no UI Draw
callback drives capture. Output is a silent H.264 MP4; width and height must be
even, at most 1920×1080, FPS 1–60. The file must not
already exist. `camera.video_cancel` discards incomplete output and restores the
construction scene. Normal camera operation has no CreativeMode dependency.
