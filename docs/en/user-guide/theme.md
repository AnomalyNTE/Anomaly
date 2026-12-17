# Themes and backgrounds

> [简体中文](../../user-guide/theme.md) · **English**

Anomaly's look has two parts: **palettes** control colors, and **layouts** control wallpapers, stickers, and panel opacity. The **in-game main window** (`Anomaly.Core.dll`) and **Anomaly Launcher** each pick their own palette, while sharing layout files in `Anomaly\config\themes\`:

| Part | Controls | Saved in |
| --- | --- | --- |
| **Palette** | Window base color, accent color, text and border colors | In-game: `Anomaly\config\platform-settings.json`<br>Launcher: `<launcher>\AnomalyLauncher.json` (`theme` field) |
| **Layout** | Background image, stickers, panel opacity | `Anomaly\config\themes\` |

Only the **Naiwa (Milk Frog)** preset (`naiwa.json`, `naiwa.launcher.json`, and its stickers) ships out of the box. Other layout files are created only the **first time you customize a background or sticker**, so updates and redeployments never overwrite your setup.

## Built-in palettes

Pick a palette in-game under **Settings > Interface > Color palette**, or on the launcher's **Settings** page. Changes take effect immediately:

| Palette | Style | Notes |
| --- | --- | --- |
| **Naiwa / Milk Frog** | Light (`#ffeeba` base + `#fcce44` warm yellow accent) | **Default palette** (for both in-game UI and launcher); pairs well with light wallpapers |
| Paper | Light | Clean paper-light theme with dark ink |
| Anomaly Hub | Dark + cyan | Classic dark theme |
| Moss, Aurora, Ember | Dark | Additional dark themes with light ink |
| Custom (in-game) | Any | Pick each color individually with live preview |

- The launcher stores its choice in the `theme` field of `<launcher>\AnomalyLauncher.json`. Missing or unknown values fall back to **Naiwa**.
- **Mod cover placeholders follow the palette**: cards without an `icon.png` show Naiwa's artwork under the Naiwa palette, and a clean muted picture icon (about 1.25× body text size in the current secondary ink color) under every other palette, including Custom.

## How layout files are resolved

Because the in-game window (`1180×700`) and the launcher (`1100×860`) have different aspect ratios, each surface resolves files in `Anomaly\config\themes\` in its own priority order:

| Surface | Lookup order (first match wins) | Notes |
| --- | --- | --- |
| **In-game main window** | `<palette>.json` → `layout.json` | Lets each palette carry its own stickers and bundled wallpaper |
| **Anomaly Launcher** | `<palette>.launcher.json` → `<palette>.json` → `layout.json` | Keeps launcher stickers aligned to its own proportions |

**How global overrides (`layout.json`) work**:
- When you pick a background image or move the **Background visibility (`surfaceOpacity`)** slider in Settings, it is saved to the shared `layout.json` and applies to **every palette** — overriding any theme-bundled wallpaper or opacity.
- Unchecking the background image removes it from `layout.json`, automatically bringing back each theme's own wallpaper.

## Launcher settings (language and frame rate)

On the launcher's own **Settings** page you can also configure:

- **Language**: Automatic / Simplified Chinese / English, saved to the `language` field in `<launcher>\AnomalyLauncher.json`. Takes effect immediately with no restart, independently of the in-game language.
- **Frame rate limit**: Under **Settings → Performance**, pick `15`, `30`, `60`, `120` (default), or `240` FPS. Saved in `view.frameRateLimit`. Any value saved by the older slider snaps to the closest preset (ties go lower). The limit applies during interaction; unchanged frames are reused, idle polling drops to 8 Hz after 0.5 s without input, and drawing pauses when minimized.

## Background image and panel opacity

### Background fill modes

`background.mode` in a layout file controls how the wallpaper fits the window:

| Mode | Behavior | Best for |
| --- | --- | --- |
| `crop` | **Crop**: scales proportionally to fill the window and crops overflow from the center | Standard wallpaper look |
| `center` | **Center**: scales proportionally so the entire image stays visible, with edge padding | Keeping the full image uncropped |
| `stretch` | **Stretch**: stretches to the exact window size without keeping aspect ratio | Gradients or distortion-tolerant art |
| `disabled` | Draws no background image | Solid-color UI |

Supported formats: PNG, JPEG, BMP, and GIF (first frame). **PNG alpha channels are preserved in full**; images without alpha are treated as opaque.

### Panel opacity (`surfaceOpacity`) and layer order

`surfaceOpacity` ranges from `0` to `1.0` (matching the `0%`–`100%` slider in Settings) and controls the tinted veil drawn over the background image:

- `1.0`: solid base color, background hidden.
- Around `0.6`: background shows through clearly while keeping text easy to read.
- `0`: no dimming at all, background at full strength.

The interface always draws from bottom to top in this order:

```
Window base color  →  Background image  →  Veil (surfaceOpacity)  →  Stickers  →  Panels / buttons / text
```

Text, borders, and accents always stay opaque, and stickers sit above the veil so lowering `surfaceOpacity` never fades them.

## Stickers (`stickers`)

Each entry in the `stickers` array places one image on the UI. Limits: **up to 64 stickers**, total layout file **under 256 KB** (duplicate image paths are loaded only once):

| Field | Type | Description |
| --- | --- | --- |
| `path` | string | Image path relative to `Anomaly\` (cannot escape the root directory) |
| `x` / `y` | number (`0`–`1` typical) | Normalized anchor position (`0.5` is dead center). Accepts `-4`–`5` so stickers can **spill outside the window** for a "pop-out 3D" effect |
| `width` / `height` | `0`–`1` | Normalized size; provide only one to preserve aspect ratio, or set both to `0` for native pixel size |
| `anchor` | enum | `center` / `top_left` / `top_right` / `bottom_left` / `bottom_right` — which point of the sticker aligns to `x`/`y` |
| `rotation` | degrees | Clockwise positive, around the sticker's center |
| `opacity` | `0`–`1` | Overall sticker opacity |
| `tint` | `#RRGGBB` | Color modulation (`#ffffff` = original colors) |
| `layer` | enum | `behind` (default, recommended) draws above the veil and below controls; `front` draws **above everything**, covering text and buttons |
| `flipX` / `flipY` | boolean | Horizontal / vertical mirror |

> [!TIP]
> **Overflowing stickers**: In in-game overlay mode the overlay covers the full game window, so overflowing stickers show completely. In standalone window mode, visibility depends on the margin around the window.

## Building a layout with the offline web editor

You do not have to write JSON by hand. Open the single-file, **fully offline** editor in any browser (nothing to install, no internet needed):

- **Tools package path**: `theme-editor/index.html`
- **Source repo path**: `tools/theme_layout_editor/index.html`

Steps:

1. **Pick the design target**: Choose **Launcher** (`1100×860`) or **In-game main window** (`1180×700`) in the top bar. Each target keeps its own document. You do not even need to import a background — the canvas shows a true-to-scale reference skeleton (title band / mode band / body card for the launcher; title bar / side nav / content area / status bar for the in-game window) so you can place stickers around controls.
2. **Place and tweak stickers**: Drag to move, pull corners to scale, use the rotation handle to turn, or type exact values (`x`/`y`, size, rotation, opacity, `tint`, `anchor`, `layer`, flip) in the right panel. The canvas includes an outside-the-window preview ring, and the launcher canvas marks the real visible widths of its transparent side bands (`108` / `76 px`) with orange dashed lines.
3. **Preview background & veil**: Switch `center` / `crop` / `stretch` and drag `surfaceOpacity` live.
4. **Export and drop in**: Click **Export JSON** (exports `anomaly-theme-layout.launcher.json` or `anomaly-theme-layout.json`), rename it to `<palette>.launcher.json` or `<palette>.json` as prompted, and place it in `Anomaly\config\themes\`. The in-game UI **reloads automatically on save** without a restart, and the Settings page shows the active mode, sticker count, opacity, and any rejection reason. Developers can also click **Export ImGui** for equivalent `AddImage` / `AddImageQuad` code.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| Stickers or background do not appear | Confirm the file is in `Anomaly\config\themes\`, the filename (`layout.json` / `<palette>.json` / `<palette>.launcher.json`) is right, and image paths under `assets/images/` match |
| Settings shows "Layout rejected: …" | Invalid JSON syntax, `schemaVersion` is not `1`, over 64 stickers, file over 256 KB, or a path escaping `Anomaly\` |
| Background image does not show | `background.mode` is `disabled`, or `path` points to a missing file |
| A sticker does not show | Wrong `path`; both `width` and `height` are `0` and the image failed to load; or another sticker (such as a `front` sticker) covers it completely |
| Overflowing part of a sticker is cut off | In standalone window mode the window margin is too small; in-game overlay mode has no such limit |
| Background image looks stretched | `background.mode` is `stretch`; switch to `crop` or `center` |
| Text is hard to read | `surfaceOpacity` is too low or the wallpaper is too busy; raise `surfaceOpacity` or pick a higher-contrast palette |
