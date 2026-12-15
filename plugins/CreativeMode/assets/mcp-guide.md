# CreativeMode MCP scene editing guide

Read this guide before modifying a scene. It applies to interior furnishing,
architectural assemblies, roads, scenery, displays, decoration, obstacle courses
and other arrangements in the current game world.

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

Use discovered names and schemas rather than assuming every host has the same
version. Standard scene tools edit CreativeMode-owned objects; `native.*` tools
allow non-destructive moving, rotating, scaling, grouping, hiding and restoring
of existing world static meshes, ISM foliage instances and FastGeo props without
destroying game actors.

## Coordinates, identity and assets

- Positions and distances are world centimeters
- Rotations are `[pitch, yaw, roll]` in degrees
- Scale is `[x, y, z]` in multipliers; `1` means 100 percent
- Group transforms should use uniform scale to preserve the arrangement
- Object bounds have a world-space center and axis-aligned half extents
- Each `scene.list` item also reports `anchor` (its compensated visual/surface pivot for off-center meshes such as road segments), `locked`, `hidden`, optional `mirrorAxes` (X=1, Y=2, Z=4, combined as a bit mask), and optional `customData` (CustomPrimitiveData color/style variant floats)
- `objects.spawn` items accept optional `placement`: `"raw"` (default actor pose), `"anchor"` (place `anchor` at `pose.position`), or `"surface"` (raycast downward and rest flush on terrain or placed collision surfaces, with optional `align_surface: true` to tilt onto slopes and `ignore_placed: true` to ignore existing placed objects), plus optional `variant` (`0`-`32`) or `custom_data` float array for color/style variants
- `objects.set_variant` updates `variant` or `custom_data` on existing placed objects (`0` or `[]` resets to default); changes persist in layouts and v4 blueprints and support undo
- `native.pick_ray` discovers and tracks editable native world props, foliage instances or FastGeo geometry along a world ray (`start` to `end`), and `native.scan_area` scans a sphere (`center` defaults to player/camera, `radius` up to 20000 cm, optional `query` filter and `track: true` / `select: true`) to discover or batch-track native objects; use `native.list`, `native.transform`, `native.hide`, `native.group`, `native.ungroup` and `native.restore` to edit or restore them non-destructively (all undoable)
- `selection.set` and `selection.transform` accept `expand_group: false` to select or transform individual members inside a group without ungrouping; `selection.transform` also accepts `anchor: true` to pivot a single off-center object around its `anchor`
- A blueprint pose positions its combined root, not its first object
- Native records from `native.list`, `native.scan_area` and `native.pick_ray` include `scale_signs` (multiply each positive pose scale by its sign), `mirror_axes` (X=1, Y=2, Z=4), `can_transform` and `can_color`. `color_slots` is the observed slot count, including trailing zeros, or null if unknown. Ordinary static meshes can grow their array up to 32 slots when writable.
- Stable object IDs belong to the current loaded editing session
- After a world change, plugin reload or blueprint reimport, list objects again
- Search the catalog for real asset paths; never invent paths from display names
- Catalog membership does not mean the mesh is already loaded; placement loads
  needed meshes asynchronously
- A mesh can have no usable collision data even when it renders correctly

Do not infer ground height from the player's camera height. Use the scene image
and `scene.trace` to identify the intended floor, roof, terrain or other surface.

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
| `status` | World readiness, camera, count, `locked_count`, `hidden_count`, `native_edit_count`, limit, current job, selection (`selected_ids`, `selected_native_ids`) and history |
| `catalog.search` | Search by `query`, optional `category`, `offset` and `limit` |
| `scene.list` | Page owned objects and groups with `offset` and `limit` (includes `anchor`, `locked`, `hidden`, `customData`) |
| `scene.capture` | Inline PNG from independent `position` and `look_at`; optional `fov`, `width`, `height` |
| `scene.trace` | One collision ray from `start` to `end`; `ignore_placed` defaults to true |
| `scene.check_collision` | Native intersection report for planned `boxes` or owned `ids`; omitted arguments check all owned objects |
| `selection.set` | Set `ids`; `mode` is `replace`, `add` or `toggle`; `expand_group: false` selects individual members inside groups; an empty list clears selection |
| `objects.spawn` | Place `items` containing `asset`, world `pose`, optional `collision`, `hidden`, `variant` (`0`-`32`), `custom_data`, `placement` (`raw`/`anchor`/`surface`), `align_surface` and `ignore_placed` |
| `objects.set_variant` | Set `variant` (`0`-`32`) or `custom_data` on `ids` (or current selection); `0` or `[]` resets default; optional `expand_group` |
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
