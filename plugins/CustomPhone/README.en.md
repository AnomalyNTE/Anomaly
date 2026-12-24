# Custom Phone

Custom Phone replaces the phone mesh held by the controlled NTE character while the character is using the phone. It is an in-tree Anomaly plugin and uses the public C ABI services exposed by the host.

## Features

- Five selectable phone meshes: iPhone 17 Pro Max, OPPO, Redmi 4X, Nokia 6230, and Samsung S22 Ultra
- Automatic discovery limited to the local controlled character's attachment tree
- Position, pitch, yaw, roll, scale, and brightness controls
- Linear-light vertex-color conversion to reduce over-bright materials in the game renderer
- Named presets for the selected model, replacement toggle, brightness, and grip transform
- Preset upsert, load, delete, and persistence through `anomaly.config`
- Restoration of the original phone on disable, stop, or failed replacement
- Profile-backed UE5/NTE layout validation and strict PHONEM1 mesh parsing

## Runtime behavior

The plugin does not replace phones on NPCs or remote actors. It waits until the controlled character has a discoverable phone component, creates a procedural mesh section from the selected asset, and keeps the original component state for restoration. If the runtime profile, reflected function contract, mesh data, or local character discovery is invalid, the replacement is rejected and the original component is retained.

The brightness slider scales RGB in linear light and re-encodes to sRGB before uploading vertex colors. The default is 42 percent. The game-owned phone screen UI is outside the mesh color path and is not altered by this slider.

## User settings

Settings are registered under `custom-phone-settings` and saved with `anomaly.config`. A preset name accepts ASCII letters, digits, spaces, `_`, and `-`, up to 32 characters. Sixteen presets are supported. Presets created by older versions without an `enabled` field remain valid and keep the current replacement toggle when loaded.

## Assets and licensing

The five `.phone` files use the checked-in PHONEM1 format. Each file is validated for its header, byte count, finite coordinates, coordinate bounds, triangle count, and index range before use. Model attribution and independent model licenses are documented in [MODEL-CREDITS.md](MODEL-CREDITS.md). The Redmi 4X asset is CC BY-NC-SA 4.0 and is restricted to non-commercial use under that license.

## Validation

The implementation is covered by offline model, runtime ABI, brightness, preset, localization, manifest, and profile checks. The plugin must be built through the repository's standard CMake presets so `locales/`, `assets/`, and `profile/` are mirrored into the installed package.
