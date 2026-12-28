# Better Photography MCP guide

Enable Better Photography, wait for a playable world and check
`anomaly.better-photography.status`. The plugin uses an independent camera
unless you enable tile streaming. The command names below use
the `anomaly.better-photography.` prefix.

## Stitched PNG photos

`camera.photo_export` takes one photo with a temporary camera. Select a
new local output path. Each side must be at least 64 pixels, up to 65536
in perspective or 131072 in overhead mode. For a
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
For 10 cm per pixel, set `span_m` to `width / 10`.

For distant areas, set `stream_tiles` to `true` in overhead mode. The
plugin temporarily moves the game view to load textures near each tile
without moving the character. It waits for world partition cells and
requests LOD 0 for foliage and meshes. This affects the live view and
can increase GPU memory use; stitching without `save_tiles` also allocates
up to ~1 GiB of RAM for the working RGB strip on wide maps. Not all scenery
has high detail assets.
The original view and detail settings are restored when capture stops.
Keep the game rendering throughout. `status.photo.streamed_tiles` counts
tiles that passed the loading check; `tiles` counts tiles already stitched
or saved separately.

For mountains, bridges and tall buildings, set `stream_tiles: true`, a
manual `position` with Z above the highest feature, and `clearance_m` (for
example, 200). After loading each tile the camera sweeps its full footprint
from that Z down to sea level. It adds the clearance to the highest visible
collision surface, or to Z = 0 over open water. Allow room for scenery
without collision. `status.photo.tile_z_cm` reports the resulting camera Z
for the latest loaded tile. The pixel scale does not change. Zero or omitted
clearance keeps the original fixed altitude.

To keep progress on a large overhead survey set `save_tiles: true`. The
path is then a naming prefix: `map.png` writes `map_0_0.png`, `map_1_0.png`,
etc., with zero-based column and row indices. Start with a fresh prefix.
Each finished PNG survives cancellation or failure. This mode does not
also write a combined image. `status.photo.tiles` counts saved files.
Their size is `render_width` × `render_height`. Remove `guard_px` from
each edge for the grid stride; the overlapping pixels allow blending over
`blend_px` on each side of a seam. Crop the last row and column to the
requested image bounds.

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
starting a new export. By default a completed capture publishes one 8-bit RGB PNG.

With `stream_tiles: true`, the plugin temporarily disables cascaded shadow
maps in the game to prevent a dark rectangle from following the camera.
Other shadow passes remain enabled. Some fine shadows may be missing.
The previous cascade setting is restored with the other detail settings.
Without streaming, only the overhead capture camera disables dynamic shadows.
Both overhead modes suppress fog and atmosphere on the capture camera to
avoid repeating sky effects around tile centres. A synchronized
video and a frozen photo cannot both own game time. Finish or cancel the
running capture before starting the next one.
