# Better Photography MCP guide

Enable Better Photography, wait for a playable world and check
`anomaly.better-photography.status`. This plugin runs on its own and
does not take control of the player camera. The command names below use
the `anomaly.better-photography.` prefix.

## Stitched PNG photos

`camera.photo_export` takes one photo with a temporary camera. Select a
new local output path and a size from 64 to 65536 pixels per side. For a
perspective photo, frame the view and submit e.g.
`{"photo":{"path":"C:/Pictures/view.png","width":8192,"height":4608}}`.
Every tile uses the original camera and an off-axis projection.

To match the current composition exactly at a higher pixel count, use
`{"photo":{"path":"C:/Pictures/close-ups.png","view_scale":3}}`.
`view_scale` of 2, 3 or 4 multiplies each viewport dimension at capture
time. A 1920 × 1080 view at 3× produces 5760 × 3240 pixels from at least
nine exposures. The camera stays at the same position to keep foreground
and background aligned. Each exposure renders a narrower part of the
frame and requests a closer level of mesh detail. The engine can only
use detail available in the loaded scene.

Use this option with the current perspective camera only. Omit `position`,
`manual` and `top_down`. Custom `width` and `height` are ignored until
`view_scale` is omitted or zero. The 65536-pixel limit still applies to
each side. Read the resolved dimensions in `status.photo`.

For a map, position the camera above the highest point of the visible terrain.
The centre is in world centimetres. `span_m` is the width of the entire image
in metres. Orthographic tiles share a constant scale and look straight down.
Yaw −90° puts +X to the right and −Y at the top.

To reuse a rectangle drawn in the plugin, open the main world map, choose
**Orthographic overhead** and **Select on world map**, then drag across
the target area. Release to apply or right-click to cancel. Close the map.
Read `status.photo_settings`, check the camera height and submit those
settings as `photo` with a fresh output path.

```json
{
  "photo": {
    "path": "C:/Pictures/overhead.png", "width": 8192, "height": 8192,
    "top_down": true, "span_m": 1000, "manual": true,
    "position": [100000, 30000, 65000], "rotation": [-90, -90, 0],
    "tile_size": 4096, "settle_frames": 2, "freeze_time": true
  }
}
```

`manual` defaults to true when a position is supplied. Otherwise capture
uses the current player view, or the player's camera position and yaw −90°
in overhead mode. Only loaded geometry is visible. `tile_size` (512–4096)
limits the GPU target, including a 64-pixel guard on each edge. Host limits
and strip memory may reduce it. `settle_frames` accepts 1–8 renders per tile.
The independent camera suppresses vignetting. Adjacent tiles overlap.

Game simulation time is held at zero dilation by default and checked during
capture. Real-time shaders and network events may still change. Set
`freeze_time` to false to let simulation run. Poll `status.photo` for
`tiles`, `total`, `state`, `game_seconds`, `error` and `time_restored`.
`camera.photo_cancel` cancels the shot. Wait for `busy` to clear before
starting a new export. A completed capture publishes one 8-bit RGB PNG.

Overhead captures suppress camera-local fog and atmosphere to keep the
sky effects from repeating around each tile centre. Perspective captures
retain the atmosphere. Neither mode changes the main camera. A synchronized
video and a frozen photo cannot both own game time. Finish or cancel the
running capture before starting the next one.
