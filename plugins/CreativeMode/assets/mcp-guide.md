# CreativeMode MCP scene editing guide

Read before modifying scenes.

## Connect and discover

1. Call `anomaly.targets` to discover running hosts
2. Call `anomaly.tools` with the chosen `pid` to read the current schemas
3. Call `anomaly.creative-mode.guide` through `anomaly.call` to read this guide
4. Read `anomaly.creative-mode.status` and `scene.list` before editing

Plugin tools use the prefix `anomaly.creative-mode.`. The examples below omit
that prefix for readability. A generic call has this form:

```json
{"name":"anomaly.creative-mode.scene.list","arguments":{"offset":0,"limit":64},"pid":12345}
```

Use discovered schemas. Scene tools edit CreativeMode-owned objects; `native.*`
tools edit world static meshes, ISM foliage and FastGeo props without destroying actors.

## Heightfield terrain

Use `objects.spawn` with a static mesh as the material source. One item creates
one procedural mesh tile with a stable ID. For example, a 20 m square with its
centre raised 1 m can be placed with these arguments.

```json
{"items":[{"asset":"/Game/Environment/Building/Road/Lane/Component/SM_Grass4m_01.SM_Grass4m_01","placement":"raw","pose":{"position":[1000,2000,3000]},"collision":true,"terrain":{"columns":3,"rows":3,"spacing":1000,"heights":[0,0,0,0,100,0,0,0,0]}}]}
```

- Use 2–129 vertices per side. Heights are local Z in centimetres from the
  raw pose, listed along +X then +Y. The first vertex is at local XY (0,0).
  Optional `material_slot` defaults to 0 and `uv_scale` to 400 cm per repeat.
- Adjacent tiles share an edge. Offset the next origin by (columns − 1) ×
  spacing on X or (rows − 1) × spacing on Y. Use `border:1` to supply a ring
  of neighbouring heights for smooth normals. Supply (columns + 2) × (rows + 2)
  samples, starting one step before the origin on both axes. The extra ring
  does not create triangles. Keep requests below 1 MiB.
- Poll the spawn job. Read `scene.list` with `limit:1` for full heights, or
  larger pages for metadata. Check actual geometry and collision with
  `scene.capture` and downward `scene.trace` using `ignore_placed:false`.
- Apply `terrain.brush` with e.g. `{"ids":[42],"center":[2000,3000],"radius":1200,"delta":-25}`
  to lower the centre by 25 cm with a smooth falloff. Supply all affected tile
  IDs including their border samples, up to 16 per call. Use unrotated tiles
  at unit scale. Retry the same call when `loading:true`. A stroke is one undo step.
- To sculpt by hand, choose **Terrain brush** in CreativeMode's object controls.
  Set the radius in metres and strength in percent. Point at a visible, unlocked,
  collision-enabled tile and drag the left mouse button. The cyan ring marks the
  brush footprint and turns yellow while painting. A red point indicates no
  eligible hit. Raise and Lower move the ground, Smooth blends neighbouring
  heights, and Flatten uses the height at the start of the stroke. Connected
  grids with the same spacing update together. Ctrl+Z undoes a stroke, Ctrl+Y
  redoes it and Esc exits. Save the layout to retain edits across reloads.
- Terrain is stored in layouts and v5 blueprints. Files without terrain use
  v4 as before. Prior versions of CreativeMode cannot import v5 terrain.

## Continuous surfaces

Use `terrain.fit` to replace existing panels in place. Each of up to 16
items supplies `ids` (1–256 unique, unlocked, visible members of the same
group with matching collision), a new `pose`, `terrain`, and optionally a
material source `asset`. The first ID survives and the others are merged.
Retry when `loading` is true. The replacement is undoable. Example:

```json
{"items":[{"ids":[42,43],"pose":{"position":[0,0,0]},"terrain":{"columns":5,"strip":[[0,-200,0,0,200,0],[400,-200,0,400,200,10],[820,-180,5,780,220,15]]}}]}
```

`objects.spawn` also accepts this terrain shape. Each strip row is a left
and right XYZ pair in local cm, ordered along the surface. The two rails
must form upward-facing, convex cells. `columns` specifies samples across
the width. Repeat a boundary row on adjacent meshes; `border:1` adds one
extra row at each end for smooth normals (2–129 visible rows). UVs use the
same XY projection as terrain unless `strip_uv` supplies [U start, V start,
U across, V per cm]. Use `terrain.fit` to reshape strips; the height brush
only edits grids. Layouts and blueprints containing strips require v6.

## Coordinates, identity and assets

- Positions and distances are world centimeters
- Rotations are `[pitch, yaw, roll]` in degrees
- Scale is `[x, y, z]` in multipliers; `1` means 100 percent
- Use uniform scale for groups without interactive furniture. Never scale a group containing interactive furniture.
- Object bounds have a world-space center and axis-aligned half extents
- Scene items include compensated `anchor`, `locked`, `hidden`, optional `mirrorAxes` (X=1/Y=2/Z=4) and `customData` style floats
- Spawn `placement`: `raw` sets mesh pose, `anchor` compensates its pivot, `surface` traces downward onto collision; optional `align_surface` follows slopes and `ignore_placed` skips placed objects. `variant` or `custom_data` sets style
- `objects.set_variant` updates `variant` or `custom_data` on existing placed objects (`0` or `[]` resets to default); changes persist in layouts and v4 blueprints and support undo
- See **Native furniture interactions** below for mesh-to-class mappings, automatic binding and approach checks.
- `light` adds a custom point light: lumens `intensity`, centimeter `radius`, linear RGB `color`, local `offset`, `enabled` and `shadows`; `null` removes it. `source_lights` restores original Point/Spot/Rect components with exact physical settings, local pose and visibility. Both follow objects, persist in blueprints and support undo
- Discover native props with `native.pick_ray` or `native.scan_area`; use `native.list`, transform, hide, group and restore to edit non-destructively with undo
- `selection.set` and `selection.transform` accept `expand_group: false` to select or transform individual members inside a group without ungrouping; `selection.transform` also accepts `anchor: true` to pivot a single off-center object around its `anchor`
- A blueprint pose positions its combined root, not its first object
- Native records include `scale_signs`, `mirror_axes`, `can_transform`, `can_color` and observed `color_slots` (null if unknown); writable static meshes support up to 32 color slots
- Stable object IDs belong to the current loaded editing session
- After a world change, plugin reload or blueprint reimport, list objects again
- Search the catalog for real asset paths; never invent paths from display names
- Catalog membership does not mean the mesh is already loaded; placement loads
  needed meshes asynchronously
- A mesh can have no usable collision data even when it renders correctly

Do not infer ground height from the player's camera height. Use the scene image
and `scene.trace` to identify the intended floor, roof, terrain or other surface.

## Native furniture interactions

**Never scale interactive furniture.** Keep its final world scale at
`[1, 1, 1]` on all three axes, including seats, sofas, beds, pianos, TVs
and switchable lights. This applies to direct placement, replacement,
group transforms, paste and blueprint import. A scaled parent can change
the final size even when the local scale is one. Native seating animations,
interaction points and cameras can become misaligned.

When converting an existing scaled prop, restore its native dimensions,
align its base to the supporting surface and recheck the approach. Fit a
room by changing spacing, choosing another model or adding individual
modules. Verify the saved world scale via `scene.list` and check the
actual seated pose or camera in play before accepting the result.

### Bind the matching class

Use `catalog.search` for the exact primary mesh path. A mesh alone gives
appearance and collision. A matching furniture Blueprint supplies the native
actor, child components and interaction entries. The anchor for bound furniture
is the visible mesh bounds center.

- New catalog placements and `objects.spawn` auto-bind the furniture below by
  full asset path. Omit `furniture_class` for this behavior. An unmatched asset
  stays a mesh. If an automatic class fails to load or its furniture contract
  fails, placement keeps the mesh and logs a warning. Verify `furnitureClass`
  in `scene.list` when interaction matters. A failed explicit class raises an
  error. Pass `""` for a static prop.
- For existing objects, check `scene.list` for `furnitureClass`. Import, restore
  and undo preserve saved bindings. `objects.capabilities` reports `collision`
  and a `suggested_furniture_class` for recognized unbound meshes.
- To fill missing bindings, call `objects.set_furniture` with live `ids` and
  omit `furniture_class`, `asset` and `collision`. A mixed list is fine. Auto mode
  skips unknown meshes and existing bindings. It defaults to individual IDs.
  `fallback_ids` lists objects kept as meshes after an automatic binding failure.
  A class load failure stops preflight with no edits. During replacement, a
  failed furniture contract leaves that object unchanged and the batch continues.
- For a specific replacement, pass the full `furniture_class` and set
  `expand_group: false` to target individual IDs. Supply `asset` only when
  changing the mesh too. An empty class unbinds. Collision is preserved
  unless overridden. For example, use `"collision":true` when converting a
  non-colliding screen into a TV that needs proximity detection.
- Repeat the same request while `loading` is true. Check `updated`, then
  read the class, collision and pose back.
- Use the furniture class that owns the primary mesh. Child seat actors,
  Smart Object definitions and mesh names are invalid as `furniture_class`.

Replace both occurrences of `<suffix>` in the following class path.
`/Game/Blueprints/Level/World/Common/Room/BP_FurnitureActorBase_<suffix>.BP_FurnitureActorBase_<suffix>_C`.
The short mesh names below are catalog search terms. Verify the full path
before binding. Similar names can refer to different assets.

| Seat mesh | Auto-bound class suffix |
| --- | --- |
| `SM_LargeLevelingApartment_Sofa02` | `yizi1` |
| `SM_PerfumerHouser_Sofa_01` | `yizi5` |
| `SM_Apartment_chair02` | `yizi6` |
| `SM_Apartment_chair04` | `yizi10` |
| `SM_LargeLevelingApartment_Sofa03` | `yizi12` |
| `SM_Apartment_chair06` | `yizi14` |
| `SM_PianoStoolA_01` | `yizi16` |
| `SM_Apartment_chair01` | `yizi17` |
| `SM_LoftApartment_Chair_02` | `yizi18` |
| `SM_LoftApartment_Chair_01` | `yizi19` |
| `SM_LoftApartment_Sofa_01` | `yizi20` |
| `SM_PerfumerHouser_Sofa_03` | `yizi21` |
| `SM_PerfumerHouser_Sofa_02` | `yizi22` |
| `SM_HilltopVillas_Sofa_01` | `yizi23` |
| `SM_Parasol_Chair_02` | `yizi28` |
| `SM_HilltopVillas_Chair_03` | `yizi29` |
| `furniture_Armchair_002_v1_0` | `yizi30` |
| `SM_Office_Chair_01` | `yizi31` |
| `SM_LargeLevelingApartment_Chair01` | `yizi32` |
| `SM_Sofa_01` | `yizi33` |
| `SM_Lazysofa_01` | `yizi34` |
| `SM_LargeLevelingApartment_Chair02` | `yizi35` |
| `SM_Sofa` | `yizi38` |
| `SM_LargeLevelingApartment_Sofa01` | `yizi39` |

The following meshes also bind automatically.

| Primary mesh | Class suffix | Native action to check |
| --- | --- | --- |
| `SM_Apartment_Bed_01` | `bed1` | `rest` |
| `SM_PianoA_01` | `piano1` | `play_piano` |
| `SM_Apartment_TV_ON` | `TV` | `interact` (power switch) |
| `SM_Apartment_light06` | `deng` | `interact` (light switch) |

The piano Blueprint includes its own bench and performance seat. Keep the
keyboard side accessible. A separate `yizi16` stool only offers seating and
can overlap that bench. Use native scale `[1, 1, 1]` for the playable piano.
The performance camera has a fixed arm length. Enlarging the instrument
can put the camera inside the case. If the view is obstructed, restore the
piano's scale, align its feet to the floor and check the player's view in
solo play. A `play_piano` action alone cannot verify the camera framing.

For TV and light switches, confirm the visible change in addition to reading
the action. A separate custom point light has its own enabled state.

For example, substitute the current ID of an existing `SM_LoftApartment_Chair_02`
for 42 in this explicit `objects.set_furniture` request.

```json
{"ids":[42],"expand_group":false,"furniture_class":"/Game/Blueprints/Level/World/Common/Room/BP_FurnitureActorBase_yizi18.BP_FurnitureActorBase_yizi18_C"}
```

### Verify without moving the player

1. Read `objects.capabilities` with `kind: "all"` and the target IDs to find
   unbound items too. Follow `next_offset` until null. The `interactive` filter
   selects stored bindings, including those with no available action.
2. Inspect `interaction.status` and `interaction.actions[]`. Look for `sit`,
   `stand_up`, `rest`, `play_piano` or a generic `interact`. Check the reported
   `index` when present. A generic entry alone does not establish seating.
   `blocked` may mean hidden or occupied. `unknown` means inspection could
   not verify the route. `conditional` leaves distance, angle, movement and
   player state to the game.
3. For seats, inspect `objects.furniture_info` for the class, enabled entries,
   `interaction_state.bCanShowInteract`, `smart_objects[].has_free_slot_for_player`
   and `slots[].can_use`. Check slot world positions and rotations against the
   mesh, nearby furniture and the player's approach.
4. Keep dining chairs and stools square to the counter unless the design
   calls for a different angle. If the prompt is missing, check space in
   front first. A slot can extend beyond the cushion and under the tabletop.
   Trace down from above the tabletop with `ignore_placed: false` at the slot
   and approach. Check standing clearance with `scene.check_collision` and
   placed-object bounds. Pull the row back evenly if obstructed. Recheck
   after scaling or replacing a mesh.
5. A free slot does not prove the native F prompt appears. `scene.capture`
   excludes the HUD. Confirm the prompt in play and verify sitting and
   standing separately via `seats[].is_sitting` and slot occupancy. For
   beds and pianos inspect `objects.game_ui` for the active interface.

When the user is testing, keep interaction checks read-only. `objects.interact`,
`objects.piano_key`, `objects.close_ui` and `player.teleport` change game state.
For an authorized interaction, use the current ID and reported action index
when applicable. Interacting with an occupied seat can stand the player up.
Verify the resulting state instead of relying on request success.

## General editing workflow

### Understand the place and the intended result

Read existing objects and groups first. Preserve unrelated user work. Capture a
wide view to understand the location, then inspect a second angle to understand
heights, walls, overhangs and access routes. A plan that fits a rectangle in XY
can still run through a building, a lower floor or a bridge.

Choose an approach that fits the task. Interior furnishing needs usable doors,
seating and circulation. Structural assemblies need sensible joints and support.
Road layouts need connected surfaces and clearance. Decorative compositions may
have different physical constraints. Do not apply movement-course rules to every
scene.

### Place objects at their intended transforms

Use small representative batches before repeating a construction pattern. Check
the real model's bounds, orientation and collision availability. Asset pivots,
visible dimensions and collision shapes can differ substantially.

When importing into a new arrangement, pass the intended root `pose` to
`blueprint.import`. The pose is applied during preparation, before visible
objects are placed. Avoid first placing a whole blueprint in a known invalid
location and only later moving it away.

Poll accepted jobs until the matching job ID reaches a terminal state. Count the
created IDs and inspect errors or partial placement. A queued request is not a
completed edit.

### Inspect intersections in context

`scene.check_collision` reports native box sweeps for object bounds against the
game's collision geometry, ignoring the placed editor objects themselves. Work
is split across game frames. For large scenes, query batches of around 32 to 64
IDs. The result contains overlap observations, including initial overlap and
penetration depth; it does not move, reject or delete anything.

An intersection is not automatically a defect. Examples of valid construction:

- A wall-mounted column or bracket partially inserted into its supporting wall
- A lamp or shelf backplate intentionally embedded into the wall surface
- A structural pillar meeting a foundation or ceiling with a deliberate joint
- Road or terrain sections overlapping slightly to close a seam
- Decorative objects intersecting as part of a deliberate composition

Judge whether the intersecting portion is intentional, whether the visible joint
looks correct, and whether the usable part of the object remains usable. Preserve
intent through meaningful group names when it matters for later editing. Do not
automatically lift every intersecting object or disable its collision to hide a
problem.

Before placement, supply `boxes` containing planned world-space `center` and
`extent` values instead of `ids`. This queries space without spawning temporary
objects. A returned `index` identifies the input box; `id` is null for a planned
box. Do not specify `boxes` and `ids` together.

Treat these as unintended failures unless the user's design says otherwise:

- A usable surface buried inside another floor, wall or building
- A door, seat, path or interaction point blocked by the arrangement
- An accessible route with insufficient body or head clearance
- A prop floating unintentionally, a visible gap at a required joint, or severe
  flickering from coincident visible surfaces

The query uses conservative axis-aligned boxes and the game's trace collision
responses. It can report empty corners of an irregular mesh and can miss visual
geometry without a matching collider. A clear collision report is not visual
acceptance. A reported overlap is not proof that an intentional attachment is
wrong.

### Perform visual acceptance

Use `scene.capture` after material edits and after the final arrangement. It
renders an independent camera with game HUD, host windows, editor overlays and
world widgets excluded; it does not reposition the player's camera.

Specify world-space `position` and `look_at`, plus optional `fov`, `width` and
`height`. Default output is 960 by 540; larger views are bounded by the schema.
The photo camera overrides vignette intensity to zero so adjacent frames do
not repeat a dark border. Scene lighting and exposure remain active. Pass
`inherit_vignette: true` to retain the world's vignette for an individual shot.
The result includes inline PNG content and camera metadata. Inspect the returned
image itself, not only its success flag or metadata.

For a furnishing or display, inspect an overall view and human-height views of
important interfaces. For a structure or road, inspect connections and profiles.
For a large arrangement, combine a top view, oblique views and closeups of
critical joints or access points. Look for obstruction, clipping, floating parts,
readability and consistency with the intended design.

Only the currently streamed world can be rendered. A remote empty view does not
prove the destination has no geometry. Do not build into apparently missing
terrain until the relevant area is actually available.

If a design is intended to be traversed, visual checks and collision queries do
not establish jump reach, walking behavior or interaction success. State clearly
when actual character traversal or interaction has not been tested. Do not claim
that a coordinate check or a screenshot proves playability.

### Organize, save and report

Use meaningful groups for coherent assemblies. Nested grouping retains earlier
groups; ungrouping removes one outer level. Keep unrelated assemblies separate.
Export a `.anobp` file after the accepted arrangement, preserving world positions,
group names and hierarchy. Use an explicit absolute file path for interchange.

Finish with what was built or changed, its location, saved artifact, and the
checks actually performed. Mention unresolved visual or interaction issues. Do
not call a scene accepted while the latest images still show a known defect.

## Tool reference

| Tool | Purpose and main arguments |
| --- | --- |
| `guide` | This general workflow and the actual tool contracts |
| `status` | World readiness, camera, count, `locked_count`, `hidden_count`, `native_edit_count`, `puddles_disabled`, limit, current job, selection (`selected_ids`, `selected_native_ids`) and history |
| `scene.set_puddles` | `disabled:true` suppresses puddle coverage worldwide, including native surfaces. This persists in CreativeMode settings, independently of blueprints. It does not change rainfall, wetness or material assets. Poll `status.puddles_disabled` after acceptance. Set `disabled:false` to return control to the weather system. |
| `catalog.search` | Search by `query`, optional `category`, `offset` and `limit` |
| `assets.inspect` | Load top-level `asset` without placing it, then inspect up to eight exact `objects` from its package using runtime reflection. Repeat while `loading: true`. Static meshes report `StaticMaterials` with slot material paths and scalar overrides from the instance chain. |
| `scene.list` | Page owned objects and groups with `offset` and `limit` (includes `anchor`, `locked`, `hidden`, `customData`) |
| `scene.capture` | Inline PNG from independent `position` and `look_at`; optional `fov`, `width`, `height` |
| `scene.trace` | Trace from `start` to `end` in cm. Set `ignore_placed:false` for editor objects. Rays default to `trace_complex:true`. With `pawn_capsule:{"radius":34,"half_height":88}` the endpoints describe the capsule center and the Pawn profile defaults to simple collision. Half height includes the hemispheres and must be at least the radius. Check `initial_overlap` before interpreting the contact `position`, final `center` or travel `distance`. |
| `scene.trace` (character floor) | Use `character_floor:true, ignore_placed:false` without `pawn_capsule` or `trace_complex`. Start above the surface at a hypothetical capsule center and end vertically below it (maximum distance 100,000 cm). The current character's movement component reports `hit`, `walkable`, `initial_overlap` and capsule dimensions without moving the player. Check the impact `position` and `component` against the intended surface. |
| `scene.check_collision` | Native intersection report for planned `boxes` or owned `ids`; omitted arguments check all owned objects |
| `selection.set` | Set `ids`; `mode` is `replace`, `add` or `toggle`; `expand_group: false` selects individual members inside groups; an empty list clears selection |
| `objects.spawn` | Place `items` containing `asset`, world `pose`, optional `furniture_class`, `collision`, `hidden`, `variant` (`0`-`32`), `custom_data`, `placement` (`raw`/`anchor`/`surface`), `align_surface` and `ignore_placed`. On meshes and terrain, `dry_surface:true` sets the material's `PuddleAmount` to zero where supported. It persists as `drySurface` on scene items and as optional blueprint section 14. It does not change weather or source assets. |
| `terrain.brush` | Sculpt terrain grid items using `ids`, XY `center`, `radius` and signed vertical `delta` in centimetres |
| `objects.set_variant` | Set `variant` (`0`-`32`) or `custom_data` on `ids` (or current selection); `0` or `[]` resets default; optional `expand_group` |
| `objects.set_light` | Set a complete `light` record or `null` on `ids` (or current selection); optional `expand_group` |
| `objects.set_source_lights` | Set `source_lights` with asset/object/local pose/enabled; optional `mesh_source` restores mesh lighting flags from asset/object, `null` clears; poll `loading` |
| `objects.set_furniture` | Bind missing classes on `ids` or selection. Optional `furniture_class` overrides or clears (`""`), both `asset` and `collision` require an explicit class, `expand_group` controls scope. Poll `loading` |
| `objects.furniture_info` | Inspect furniture `id`, interaction entries and seat/slot states |
| `objects.lighting_info` | Inspect mesh lighting flags and actual light components for owned `id` |
| `objects.capabilities` | Read interaction routes and light configuration; `kind`: `all`/`interactive`/`lights`, optional `ids`, `offset`, `limit` (max 32). Filters use stored bindings; rendered effects use `scene.capture` |
| `objects.game_ui` | Read the sleep or piano interface for furniture `id` |
| `objects.interact` | Request native interaction for `id` with optional `index` and verify the resulting state |
| `objects.piano_key` | Press or release a key on an active piano using `id`, `slot`, `scale` and boolean `pressed` |
| `objects.close_ui` | Close the active interface for `id` and `kind` (`sleep` or `piano`) |
| `player.teleport` | Teleport the local player to world `position` in centimeters; poll `status.player` to observe the resulting position |
| `selection.transform` | Set a selection root `pose`; optional `ids`, `expand_group`, `anchor` (single-object visual pivot), `delta` |
| `objects.lock` | Lock or unlock `ids` (or current selection) via `locked: true/false`; optional `expand_group` |
| `objects.hide` | Hide or show `ids`, current selection, or all objects (`all: true`) via `hidden: true/false`; optional `expand_group`; persists in layouts and blueprints |
| `objects.delete` | Delete selected objects or `ids`; complete selected outer groups are affected |
| `selection.copy` | Copy the current selection with group structure and names |
| `selection.paste` | Paste clipboard contents; optional root `pose` is applied before placement |
| `selection.duplicate` | Duplicate selection along world X by `distance` in centimeters |
| `groups.combine` | Combine `ids` or selection into an outer group; optional `name` |
| `groups.ungroup` | Remove only the outer grouping of `ids` or selection |
| `groups.rename` | Rename `group_id` to `name`, including a nested group |
| `native.list` | Page tracked native world edits (StaticMesh, ISM foliage, FastGeo) with `offset` and `limit` |
| `native.pick_ray` | Pick native world objects along `start` to `end`, track `candidate_index` (default `0`), optional `select` |
| `native.scan_area` | Scan native world objects within a sphere (`center` defaults to player/camera, `radius` 10-20000 cm, optional `query`, `limit`, `track`, `select`) |
| `native.transform` | Transform or `snap_ground` tracked native objects (`ids` or selection); optional `pose`, `delta`, `expand_group`, `align_surface` |
| `native.hide` | Hide or show tracked native objects (`ids`, selection, or `all: true`) via `hidden: true/false`; optional `expand_group` |
| `native.group` | Group two or more tracked native objects (`ids` or selection) for rigid transforms |
| `native.ungroup` | Remove native group membership from `ids` or selection |
| `native.set_variant` | Set `variant` (`0`-`32`) or `custom_data` in place on tracked native objects (`ids` or selection); data exceeding writable capacity is counted as `unsupported` without changing the object; supports undo and restore |
| `native.clone_to_placed` | Clone tracked native objects into CreativeMode-owned placed objects preserving pose, mirror axes, variant and each fully selected group; optional `offset` in cm |
| `native.restore` | Restore supplied `ids`, selection, or all (`all: true`) tracked native objects to their original transforms, visibility and colors. Returns `restored` and `skipped` counts. Unavailable objects are untracked and excluded from undo |
| `history.undo` | Undo the previous completed edit |
| `history.redo` | Redo an undone edit |
| `layout.save` | Persist the current world's editing layout |
| `layout.restore` | Restore a saved layout into an empty editing list in the same world |
| `blueprint.import` | Load `path`; `placement` is `original` or `front`; optional root `pose` |
| `blueprint.export` | Export `path`, optionally restricted to `ids` |

## Operational constraints

- The owned item limit is configurable in Layout and settings, defaulting to 100,000
- Read the current `status.limit` before adding objects; lowering it preserves existing objects
- Spawn requests are limited to 1,024 items per batch
- Blueprints use the current section-based ANOBP format with 32-bit counts and IDs; older formats are unsupported
- Scene capacity, per-call spawn batches and UI pages have separate budgets
- Scene lists and catalog searches are paginated; read the schema limits
- Async job terminal states include `completed`, `partial`, `failed`, `cancelled`
- Check job ID and operation; an old completed job does not validate a new action
- An editing plugin reload or stop can retire its generated actors; export before
  deliberately reloading it
- Read fresh IDs after restoring a saved scene
- Queries report observations; they do not authorize replacing the user's design
- Scene edits, grouping and history should use the MCP tools, without keyboard
  simulation or desktop automation
