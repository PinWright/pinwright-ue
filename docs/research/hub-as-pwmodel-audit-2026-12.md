---
type: research
summary: "Dated read-only feasibility audit: can the RC Cars main-menu hub (a backyard playground built in Blender from Python) be re-authored as .pwmodel assets? Per-object inventory of every hub geometry builder with its UE contract, triangle count and an A/B/C/D classification; ranked missing pwmodel features with syntax sketches; an emitter-based migration sketch with a per-object equality gate; answers to the owner's three questions."
date: 2026-12-09
tags: [pwmodel, research, hub, rc-cars, blender, migration, feasibility]
---

# Hub as pwmodel: feasibility audit (2026-12)

Research note, not policy. The normative format is [pwmodel-format.md](../pwmodel-format.md); scope rules are in
[pwmodel-design.md](../pwmodel-design.md). The earlier skatepark study is
[pwmodel-gap-vs-bpy-sculta-2026-12.md](pwmodel-gap-vs-bpy-sculta-2026-12.md).

Read only: nothing was built, compiled or rendered. Op names were checked against `BuildOpTable()` in
`Source/PinWrightGeometry/Private/Model/PwModelParser.cpp` and the uncommitted `PwModelSdf.{h,cpp}`, not against the
scraped `SourceArt/Skatepark/build/pwmodel_ops.json`. Host paths below are relative to the RC Cars repository root.

## Answers to the owner

**Can we redo the hub as pwmodel?** Partly, and only the hard-surface props. 36 of the 58 exported hub objects can be
written with today's ops: house, fence, patio slab, sandpit frame and castle, slide, puzzle mat, block bridge, play
tube, swings, ford water and kerb, toys, pots and most of the trampoline. That is about 59k triangles, 26% of the yard. The
trampoline pad, the ford end slabs and the soccer ball (11k, 5%) need new ops or a literal `append_buffers`
fallback. The ford bed (3k, 1%) waits for the in-progress `sdf` block. Two thirds of the yard should not become pwmodel at all.
That covers vegetation cards, scattered scanned stones, the lawn, sand and mud Terrain, the puddle water, the chalk decal
and the skyline backdrop (152k yard triangles plus 42k backdrop). These go to UE foliage, instances, Terrain and decals,
which is what the format's own scope rules say (terrain and placement are out). The Blender look-dev renders and the
texture bake stay.

**Do we have Blender/Python sources for it?** Yes, all of it is code. `SourceArt/Hub/build_hub.py` (3,937 lines:
layout, materials, every structural builder, ground, roads, spawns, asserts), `hub_lib.py` (mesh accumulator `MB` and
primitives), `hub_props.py` (swings, trampoline), `hub_veg.py` (trees, beds, hedges, pots, backdrop, card bakes),
`hub_render.py` (cameras, hidden-face cull), `hub_bake.py` (atlas bake), `layout.json` and `match/*.json` (solved
layout, `adjust.json`). The export, collision fit and package generation are in `tools/hub/`. `hub.blend` is a build
product and is never edited. The external inputs are the Megascans stone pack FBX (`STONE_TEMPLATES`), CC0
textures and the concept images.

**Missing features for this case:** in rank order:

1. `loft`, sections per station (trampoline pad, ropes)
2. per-op `bevel=` on generators
3. a `hexahedron` generator from 8 corners
4. a reference-distance check for the equality gate
5. cross-file intersection and clearance queries
6. collision limit diagnostics (decision 215 parity)
7. selection-scoped material and vertex colour
8. selection-scoped face deletion (hidden-face cull)

Details, syntax and sizes are in [Missing features](#missing-features-ranked).
Before any of that, the three recently added and untested features are on the hub's critical path:
`extrude_polygon`, multi-line lists and sweep paths up to 4096 frames.

## How hub geometry reaches UE today

- `build_hub.py` runs headless in Blender. Builders append raw vertex/face lists to an `MB` accumulator through the
  `hub_lib` primitives (`box`, `boxc`, `beam`, `tube`, `cyl`, `lathe`, `bevelled`, `blob`, `ico`, `catmull`, `Path`).
  `hub_lib.build()` then makes one Blender object, recalculates normals outward, sets UV0 by per-face
  dominant-axis world projection (`tile` metres, or `uv_top` planar), optional `wet` vertex colour, optional face
  attribute and smooth-by-angle. The geometry maths is plain Python. `bmesh` is used only for `bevelled`, the icosphere,
  normal recalculation and the puzzle-mat inset. `mathutils.noise` drives every organic shape.
- Every build asserts (README "Every build asserts", `build_hub.py` 3716, 3872, 3875):
  - export triangles under budget
  - `SurfaceProfile` set on every `Surf_` mesh
  - `Spawn_0..7` present
  - road and mud-lane clearance of at least 15 cm, and no blocked lane under 29 cm
  - bridge arch at least 2 x the widest stock body and at least 0.25 m high
  - the SW bed border meets both fences
  - no foliage/solid overlap and no prop/prop triangle intersections (except `PROP_TOUCH_OK`)
- `hub_render.cull_hidden` deletes faces of `Fence`, `House_Walls` and `House_Roof` that no eye on a 5 x 4 x 3 yard grid
  or review camera sees.
- `hub_bake.py` bakes the procedural Cycles materials of props and hard surfaces into one 2048 atlas per group
  (`RULES`: Mat, Bridge, Tube, Slide, SwingsTramp, Ford, Patio, Sandpit, House, Props). The bake UVs are smart-project
  plus pack at a fixed texel density, and they become UV0. Large tiling materials (fence, roof, interior floor) become
  one 1024 tile on the source UVs.
- `tools/hub/export_blender.py` merges triangles into glTF batches by (collection, profile, collision, material, 5 m
  cell): 465 meshes, 276.5k visual triangles including 42.1k backdrop and 9.2k sky dome. Objects tagged
  `SoilTerrain` or named `Ground_*` are not exported as meshes. They are the Terrain heightfield written by
  `write_terrain` (10 cm, 201 x 181).
- Collision (decision 215, `docs/product-decisions.md`): `tools/hub/collision.py` fits each loose part with a box,
  sphere, capsule or a hull of at most 64 vertices. The tolerance is 1 cm on drive surfaces and 5 cm on props. Parts
  that fit no shape become a closed trimesh or are cut. Every piece is at least 2 cm thick. `omi.py` writes the
  shapes as `OMI_physics_shape` into hidden `Col_*` GLBs, one per profile, 5 m cell and kind, at most 256 pieces. Visual batches never
  collide. The collider profile is the `Surf_` collection, else `PROP_PROFILE`, else plastic. One body has one
  surface.
- `tools/hub/gen.py` writes `Content/RCWorlds/hub`. Each mesh becomes a `MeshPart` row with `MeshId` set to the cooked
  `/Game/Art/Hub/Meshes/SM_Hub_*`, identity CFrame at the hub origin, `Size` from the bounds and attributes
  `SurfaceProfile`, `CastShadow` and `MaxDrawDistance`. `Col_*` rows have `Transparency=1`. Toys are unanchored with a
  density from the hull volume. `SpawnLocation` rows and a `Terrain` row complete the package. Mapping: Blender
  (x, y, z) m to UE (-y, -x, z) x 100 cm.

A cooked `MeshPart` takes its collision from the `UStaticMesh` BodySetup (`RCPartActor.cpp`, the `CookedMesh` path).
Only GLB meshes go through `RCCollisionBuild` at runtime. Hub collision is validated once, when `Col_*` GLBs are imported.

## Classes

| Class | Meaning |
|---|---|
| **A** | Expressible with today's ops. A small literal `append_buffers` counts here only where the literal *is* the design (a 6-vertex hip roof with slope-aligned UVs). |
| **B** | Expressible once the in-progress `sdf` block lands (heightfield / prism / carve / mound / box / sphere / capsule SDFs, `union` / `subtract` / `intersection` with `blend=`, `region`, `voxel`, `reduce`, `*_grid` files). |
| **C** | Needs a new pwmodel feature (named). The fallback today is a literal `append_buffers` of the Python triangles. That is exact but machine-tier and not re-editable. |
| **D** | Should not be pwmodel; the right UE route is named. |

"Look-equal" marks ops whose result matches in form but not vertex for vertex. `noise_deform` is Perlin in UE, not
`mathutils.noise`, and `sphere` is a box-sphere, not an icosphere.

## 1. Inventory

Triangle counts are from `SourceArt/Hub/export/manifest.json` (current delivery set). **x** = exact
(`collision_report.source_triangles`, which is the object's own triangles after the hidden-face cull). The other counts
are estimates: batches shared by several objects are split evenly among the objects with no exact count. Contract
abbreviations: profile / collision pieces / bake atlas.

### House and patio (`build_hub.py`)

| Object | Source | Makes | UE contract | Tris | Class, ops |
|---|---|---|---|---|---|
| `House_Walls` | 2440-2463 | Façade quads round 3 door openings with 14 cm reveals, open side and back walls, white plinth | concrete / 23 box + 14 hull / `MB_House` | 58 x (after cull) | **A**: `box` walls, `subtract { box }` per door (the reveals are the cut walls), `uv mode=box scale=(200, 200)`. Cull: feature 8 |
| `House_DoorFrames` | 2465-2486 | Frames, mullions, glazing bars, handles (~35 boxes) | plastic / 87 box / `MB_House` | 612 x | **A**: `box` |
| `House_DoorGlass` | 2482-2487 | Door glass and curtain planes | glass / 9 box / `MB_House`, `M_Glass` | 18 x | **A**: `plane rotate=` |
| `House_Interior` | 2490-2505 | Floor, back wall, ceiling, tables, stools | none / `MB_House` 24 px/m | ~385 | **A**: `plane`, `box` |
| `House_Roof` | 2507-2535 | Hip roof (2 trapezoids, 2 triangles, slope-aligned UVs), fascia, soffit, gutter, swan-neck downpipe, clips, ridge | concrete / 16 box + 20 hull / `MB_Tile_RoofTiles` | 164 x (after cull) | **A**: hip planes as one 6-vertex `append_buffers uvs=`, `cylinder from= to=`, `box` |
| `House_WallLamps` | 2537-2542 | Bracket, lathed shade, glass | none / `MB_House` | ~570 | **A**: `box`, `revolve`, `cylinder` |
| `House_Trellis` | 2544-2552 | Slats | none / `MB_House` | ~330 | **A**: `box` |
| `Patio_StorageAndHose` | 2554-2582 | Storage box and lid, hose reel (6 coil turns, flanges, splayed legs, handle, loose hose) | wood / 14 box + 8 hull / `MB_Props` | 680 x | **A**: `box`, `cylinder from= to=` |
| `Patio_Slab` | 2585-2592 | 5 cm slab, 1 cm chamfered top, open bottom | concrete `Surf` / 1 box / `MB_Patio` | 14 x | **A**: `box` + `bevel filter_box_min/max` round the top edges |
| `Patio_ChalkTrack` | 2651-2719 | Chalk loop strips (core and feather), dashes, chequer; loop fitted to free patio by `lane_blocked` | none, `Decal`, masked / `M_Chalk*` | ~1.9k | **D**: deferred decal or a mask on the patio MI. A flat `sweep` would draw it, but the fit is a cross-object clearance search |

### Sandpit and slide (`build_hub.py`)

| Object | Source | Makes | UE contract | Tris | Class, ops |
|---|---|---|---|---|---|
| `Sandpit_Sand` | 2846-2864 | 152 x 192 relief grid (3.3 cm): mounds, heaps, scoops, ruts; `damp` / `contact` masks | `SoilTerrain=sand`, not exported | 58,368 | **D**: Terrain heightfield + sand layer (`write_terrain`, `gen.py seat_sandpit`) |
| `Sandpit_SandClods` | 2865-2878 | ~260 decimated scanned-stone clods | none / `MB_Sandpit` | ~12.0k | **D**: instances of the 5-7 stone templates (HISM or package instance rows) |
| `Sandpit_Frame` | 2879-2893 | 12 cm boards (`beam`), metal bands, posts, caps | wood `Surf` / 15 box + 1 trimesh / `MB_Sandpit` | 240 x | **A**: `box rotate=(0, 0, yaw)` (a `beam` is a rotated box) |
| `Toy_BucketBlue`, `Toy_BucketRed` | 2895-2905 | Lathed bucket, 12-segment handle arc | plastic / 1 box + 1 hull / `MB_Props` | 312 x each | **A**: `revolve`; handle `sweep` on 13 frames or 12 `cylinder from= to=` |
| `Toy_SpadeA`, `Toy_SpadeB` | 2906-2914 | 3 boxes, tilted 0.3 rad | plastic / 3 box / `MB_Props` | 36 x each | **A**: `box`, part `rotate=` |
| `Sandpit_Castle` | 2915-2928 | Drum, 4 towers, crenels, keep, cone roof | sand `Surf` (no collision: terrain-like) / `MB_Sandpit` | ~430 | **A**: `cylinder`, `box`, `cone` |
| `Slide_Chute` | 2931-2974 | 32-point moulded section swept along Hermite z(u) plus a buried lip; 5 bevelled ribs; 8 cm deck bevelled 12 mm; entry lip tube | plastic `Surf` / 1 box + 6 hull + 1 trimesh / `MB_Slide` | 2,544 x | **A**: `procedural_mesh` + `extrude_along_spline profile=[32 pts] path=[34 frames (x, y, z, 0, 0, yaw)] cap=true` (section stays vertical like the hub's); ribs `extrude_polygon` + `transform rotate=` + `bevel distance=0.4 segments=1`; deck `box` + `bevel distance=1.2 segments=2`; lip `cylinder from= to=`. One part per bevel width |
| `Slide_Frame` | 2977-3003 | Box-section stiles (bevelled), two 12-segment hoops, legs, 4 flat rungs (bevelled), support post | metal / 9 box + 4 hull / `MB_Slide` | 1,236 x | **A**: `box from= to= up=` + `bevel`; hoops `sweep` on 13 frames; `cylinder` |
| `Slide_AccessRamp` | 3004-3021 | 56 cm plank wedge at 24 degrees, two posts | wood `Surf` / 2 box + 1 hull / `MB_Slide` | 36 x | **A**: `extrude_polygon` side profile + `transform rotate=`, `box` |

### Mat, bridge, tube, ford (`build_hub.py`)

| Object | Source | Makes | UE contract | Tris | Class, ops |
|---|---|---|---|---|---|
| `PuzzleMat` | 3024-3077 | 20 jigsaw tiles (6 dovetails per edge), 3 colours, skirt; tile rim chamfered 8 mm in / 7 mm down (grooves) | plastic `Surf`, `FLAT_TOP` / 1 hull / `MB_Mat` | 5,960 x | **A**: per tile `extrude_polygon polygon=[~100 pts] height=1.5 material=…` + `bevel distance=0.8 segments=1` with a filter box round the top rim; collision one `box` |
| `BlockBridge_Deck` | 3099-3137 | Deck bricks bevelled 12 mm; 2 x 4 sloped ramp bricks bevelled 5 mm at 28 degrees | plastic `Surf` / 2 box + 8 hull / `MB_Bridge` | 1,074 x | **A**: `box rotate=` + `bevel`; sloped bricks `extrude_polygon` (side trapezoid) + `transform rotate=` + `bevel` |
| `BlockBridge_Pillars` | 3138-3147 | 2 x (3 + 1) bevelled pillar bricks, studs on the outer columns | plastic `Surf` / 8 box + 8 hull / `MB_Bridge` | 1,232 x | **A**: `box` + `bevel`, then the stud `cylinder`s after the bevel |
| `PlayTube_Tunnel` | 3184-3234 | Ribbed tube, outer and bore radius `base + 1.8 cm (0.5 + 0.5 cos 2 pi u / 0.12)` sampled 97 x 32; red end rings; 20 bolt heads | plastic `Surf` / 20 sphere + 4 trimesh / `MB_Tube` | 13,616 x | **A**: two `revolve steps=32` whose profile is the rib wave (outer, and the bore with `material="TubeInner"`), `transform` onto the tube axis; rings `pipe`; bolts `cylinder`. Same sampling as the hub |
| `Ford_Bed` | 2318-2393 (`gravel` cells), `ford_h` 1816 | Dished bed on the adaptive 0.5 m ground grid | gravel `Surf` / 1 trimesh / `MB_Ford` | 3,222 x | **B**: `sdf voxel=1 region=(…)` with `prism outline=[ford outline] top_grid="ford_bed.csv"`. That gives a closed solid and a clean trimesh |
| `Ford_Water` | 3269-3298 | Closed water volume: path outline + caps, top at `WATER_Z`, floor -8 cm | puddle `Surf`, `CanCollide=false`, `Water` / `M_Water` | ~570 | **A**: `extrude_polygon polygon=[~136 pts] height=7.2` (multi-line list) |
| `Ford_Stones` | 3299-3353 | ~500 scanned pebbles in the bed and two lining rows | none / `MB_Ford` | ~8.2k | **D**: instances of the stone templates |
| `Ford_EdgeSlabs` | 3359-3450 | ~60 slabs, 4.5 cm, bevelled 6 mm; four top corners follow `ford_h` (non-planar, non-rectangular); per-slab `tone`; `wet` band by height | smooth_stone `Surf` / 2 box + 25 hull / `MB_Ford` | 1,188 x | **C**: `hexahedron` (feature 3) + per-op `bevel` + `color=` per slab + height ramp (feature 7). Today a tilted `extrude_polygon` per slab is a few mm off |
| `Ford_Kerb` | 3427-3451 | Kerb stones along the slabs and cap corners, bevelled 8 mm | smooth_stone (drive prop, 1 cm) / 20 box / `MB_Ford` | 880 x | **A**: `box rotate=` + `bevel` |
| `Ford_JointGrass` | 3364-3453 | 3-6 closed blades per tuft in the slab joints | none, `Foliage` / `MB_Ford` | ~8.2k | **D**: foliage (tuft ISM or the grass view) |

### Swings, trampoline, fence, toys

| Object | Source | Makes | UE contract | Tris | Class, ops |
|---|---|---|---|---|---|
| `Swings_Frame` | `build_hub.py` 3458; `hub_props.py` 58-82 | 4 legs, collars, braces, beam (r 6 cm, n 16), rounded joint cubes | metal / 11 box + 6 hull / `MB_SwingsTramp` | 1,348 x | **A**: `cylinder from= to=`; cubes `box` + `bevel segments=4` |
| `Swings_Seats` | `hub_props.py` 83-115, `_rope` 11, `_link` 45 | Flat-U seats; eye bolts; three-strand twisted rope at 1 cm stations with thickness drift and sway; knots (`blob`); tails (`catmull`); 5-link chains; hooks | plastic / 40 box + 4 hull / `MB_SwingsTramp` | 14,432 x | **A**: seat `sweep` of a 4-point section on 13 frames; rope `sweep profile=[3-lobed, 12 pts] path=[~190 frames] twist=… scales=[…]`; knots `sphere` + `noise_deform` (look-equal); links `torus scale=`; `cylinder`. Rope UV (u = strand, v = length / 4 cm) to be verified |
| `Trampoline`, pad | `hub_props.py` 151-195 | Quilted pad: 21-point profile at 240 non-uniform azimuth stations (crowded at 24 seams); gaussian seam pinch, panel puff, 1-2 random creases per panel on the skirt | plastic (drive prop, 1 cm) / share of 98 box + 48 hull + 1 trimesh / `MB_SwingsTramp` | ~9.6k of 12,184 x | **C**: `loft` with a section per station (feature 1). `revolve` is uniform in azimuth and `harmonic_deform` cannot hold a 7 mm gaussian seam under the 256-step ceiling |
| `Trampoline`, rest | `hub_props.py` 196-214 | Woven bed and webbing band (lathe 56), frame ring (40 tubes), 36 springs, 8 legs, sockets, rubber feet | same | ~2.6k | **A**: `revolve`, `torus major_segments=40 minor_segments=6`, `cylinder from= to=` |
| `Fence` | 3474-3500 | Posts every ~1.9 m with pyramid caps, 2 rails, 13.5 cm boards with a +-2 cm top wave, 6 runs | wood / 445 box / `MB_Tile_FenceBoards` (1.4 m tile) | 4,505 x (after cull) | **A**: `box rotate=`, caps `cone segments=4 top_radius=0`, `uv mode=box scale=(140, 140)`. One file per run (it was 5 m cells). Cull: feature 8 |
| `CornerBed_Border` | 3505-3533 | Low border posts and boards | wood / 78 box / `MB_Tile_FenceBoards` | 936 x | **A**: `box` |
| `Toy_Brick_*` (4) | 3536-3545, `brick` 3088 | 34 x 34 x 25 cm brick bevelled 12 mm, 4 studs | plastic, unanchored, 8-corner box collider / `MB_Props` | 292 each | **A**: `box` + `bevel distance=1.2 segments=2`, then `cylinder` studs; `collision { box }` |
| `Toy_BeachBall` | 3547-3563 | Icosphere sub 3; 6 gores and 2 caps by face centre | unanchored, 30-face hull / `MB_Props` | 320 | **A**: 6 `revolve angle=60` gores, one material each, + 2 cap revolves; `collision { convex points=[…] }` from `ballhull.py`. Different tessellation |
| `Toy_RedBall` | same | Icosphere | unanchored | 320 | **A**: `sphere` |
| `Toy_SoccerBall` | same | Icosphere, black patches by `noise.cell` per face | unanchored | 320 | **C**: per-face material by selection (feature 7). The better route is **D**: a textured ball |

### Vegetation, scatter, ground, backdrop

| Object | Source | Makes | UE contract | Tris | Class, route |
|---|---|---|---|---|---|
| `Patio_Pots` | `hub_veg.py` ~866-892 | 4 lathed pots, soil discs, root flares | concrete / 62 box + 16 hull / `MB_Props` | 2,068 x | **A**: `revolve`, `cylinder` |
| `Tree_Wood` | `hub_veg.py` 620-730 | Trunks and branches as tubes (n 10 / 7 / 5) | wood / 317 box + 45 hull / `MB_Props` 24 px/m | 7,056 x | **D**: one UE tree asset with its crown (foliage/ISM, LOD, impostor, far shadow). A is possible (`cylinder from= to=`) but would split a tree across two pipelines |
| `Tree_Leaves` | `hub_veg.py` 731 | ~10k leaf cards | none, `Foliage`, masked | ~34.5k | **D**: foliage cards |
| `Plants_BedsHedges` | `hub_veg.py` 740-863 | Hedge, shrub and flower cards; modelled 8-triangle leaves; ferns; climbers | none, `Foliage`, masked + `CarBend` | ~59.1k | **D**: UE foliage (plant-cluster ISM; the bend WPO is already in `M_RCHub_Masked`) |
| `Plants_FlowerCores` | `hub_veg.py` 504-546, 864 | Noise blobs under flower heads and shrubs | none, `PropsBend` batch | ~11.3k | **D**: ship inside the plant clusters (they bend with them) |
| `Patio_PotPlants`, `Patio_PotFlowerCores` | `hub_veg.py` 893-894 | Pot plant cards and cores | none | ~2.1k, ~1.1k | **D**: foliage |
| `Ground_Lawn`, `Ground_MudTrail` | `build_hub.py` 2318-2400 | Adaptive 0.5 m lawn/trail grid with mask attributes | grass / mud, Terrain | not exported | **D**: Terrain heightfield + layer paint (`write_terrain` 3877) |
| `Mud_Puddles` | 2378-2404 | Water sheet at the puddle level over low mud cells; `depth` attribute | none, `Decal`, water / `M_MudPuddle` | ~720 | **D**: a flat translucent water plane (an ellipse `disc` would do) with depth fade against the Terrain; `depth` is a terrain query |
| `Mud_PuddlesRim` | 2405-2418 | Scanned pebbles in the puddle bank | none / `MB_Props` | ~2.6k | **D**: instances |
| `Gravel_Mounds` | 1950-1964, `pebble` 3237 | 220 noise pebbles on 5 mounds | none / `MB_Props` | ~3.2k | **D**: instances of a few pebble variants, or the Terrain gravel layer |
| `Backdrop_TreeLine_*`, `Backdrop_EastTrees_*`, `Backdrop_GroundNear`, `Backdrop_GroundDisc` | `hub_veg.py` 727-733; `build_hub.py` 2424; `export_blender.py` 127 | Skyline trees and ground outside the fence | `Backdrop` batches, no collision, own 50k budget | ~42.1k | **D**: impostors, sky cards, far foliage |
| `Spawn_0..7` | 3600 | Empties on the patio | `SpawnLocation` rows | n/a | **D**: package rows (`gen.py`) |
| `SkyDome` | `export_blender.py` 109 | Inward sphere with the panorama | `Sky` | 9.2k | **D**: export-generated sky; not a hub builder |

Preview-only and not exported: `PreviewCar` (3566), `PreviewOnly_JumpLine` (3170), `Backdrop_ShadowCanopy`, the
preview lawn.

### Totals

Exported visual triangles without the sky: 267k (yard 225k + backdrop 42k). The trampoline appears in A and C.

| Class | Objects | Triangles | Share of all | Share of yard |
|---|---|---|---|---|
| A | 36 (35 whole + trampoline frame) | ~59.0k | 22.1% | 26.2% |
| B | 1 (`Ford_Bed`) | ~3.2k | 1.2% | 1.4% |
| C | 3 (trampoline pad, `Ford_EdgeSlabs`, `Toy_SoccerBall`) | ~11.1k | 4.2% | 4.9% |
| D | 19 exported + 3 Terrain objects + spawns, sky | ~193.9k | 72.6% | 67.4% |

The A/B/C set is 28 of the 30 colliding objects. The other two (`Tree_Wood` and the trampoline) are D or partly C.
Every drive surface except the Terrain is in A/B/C.

## 2. Missing features, ranked

"Hard" = triangles that cannot be written today except as a literal. "Eased" = triangles that can be written today but
only awkwardly (one part per bevel width, rotated prisms, frame arithmetic). Verification features are ranked by what
they gate.

| # | Feature | Hard | Eased / gated | Size |
|---|---|---|---|---|
| 1 | `loft`: one section per station | 9.6k (trampoline pad) | ~14k (ropes, chute lip, seats) | L |
| 2 | Per-op `bevel=` on generators | 0 | ~9k across 10 `bevelled()` call sites | S |
| 3 | `hexahedron` generator from 8 corners | 1.2k (ford slabs) | ~5k (ramp bricks, plank, stiles, rungs, ribs) | S |
| 4 | Reference-distance check in `model.validate` | 0 | gates the migration of all 73k A/B/C triangles | M |
| 5 | Cross-file intersection and clearance queries | 0 | gates retiring the Blender mirror (prop/prop, foliage/solid, lane asserts) | M |
| 6 | Collision limit diagnostics | 0 | 28 colliding objects, ~45k triangles | S |
| 7 | Selection-scoped material and vertex colour | 0.3k (soccer ball) | slab `wet` band, `tone`, bake masks | S |
| 8 | Selection-scoped face deletion | 0 | hidden-face cull on `Fence` / `House_*` | S |

### 1. `loft`

The trampoline pad is a revolve whose 240 azimuth stations are not evenly spaced (crowded at the 24 seams) and whose
profile differs at each station (seam pinch, puff, random skirt creases). `revolve` spaces steps evenly and allows at
most 256. A 7 mm gaussian seam needs harmonic orders in the hundreds, so `harmonic_deform` cannot hold it. A loft states
it directly:

```
loft path=[(x, y, z, roll, pitch, yaw), …] sections=[
    [(u, v), (u, v), …],      # station 0, in the frame's Y-Z plane like sweep
    [(u, v), …],              # station 1, same point count
] closed_path=true capped=false material="Pad"
```

This needs the nested-list value kind that [pwmodel-format.md](../pwmodel-format.md#loft-is-not-in-the-op-table)
defers past `pwmodel 0`. It is also the honest spelling of the ropes (a twisted three-lobed section with thickness drift),
which `sweep` + `twist` + `scales` can only approximate. A smaller interim step is `revolve stations=[a0, a1, …]`
(explicit azimuths). It covers the seam crowding but not the per-station profile.

### 2. Per-op bevel

The hub bevels **every edge of each closed primitive separately** before merging it (`hub_lib.bevelled`:
`bmesh.ops.bevel` on all edges, `clamp_overlap`, profile 0.5). It never selects individual edges. Widths are 12 mm
(deck, toy bricks, platform), 8 mm (stiles, rungs, kerbs), 6 mm (slabs), 5 mm (ramp bricks) and 4 mm (chute ribs), with
1, 2 or 4 segments. pwmodel `bevel` bevels the polygroup edges of the **whole accumulated part** at that point, with an
optional filter box. A `box` has one group per face, so a single box bevels like the hub's. The problem is a part that
mixes widths or later adds unbevelled studs. A second `bevel` re-bevels the first one's chamfer faces, so today the
answer is op ordering, one part per width, or a tight `filter_box` per primitive. Adjacent bridge bricks have 6 mm seams,
so per-primitive filter boxes are fragile there. The proposal applies the bevel to the op's own transient mesh before
it is appended:

```
box size=(34, 34, 25) at=(…) bevel=1.2 bevel_segments=2
extrude_polygon polygon=[…] height=4.5 bevel=0.6 bevel_segments=1
```

Per-edge selection is not needed. The two top-only chamfers (`Patio_Slab`, the `PuzzleMat` groove) are covered by
`filter_box`.

### 3. `hexahedron`

Several hub solids are 8-corner hexahedra rather than boxes or prisms. The ford slabs follow the bed with four free top
heights. Ramp bricks have a flat base and a sloped top. The slide plank, stiles, rungs and chute ribs are slabs on a slope.
Most can be spelled as an `extrude_polygon` rotated into a vertical plane. The slabs cannot. Proposal:

```
hexahedron corners=[(x, y, z), … 8 points] material="Paver" bevel=0.6
```

The first four corners are the bottom ring and the last four the top ring, in either winding. It makes one polygroup
per face, so `bevel` works. It refuses faces that are self-intersecting or fold over. A convex `hull_solid points=[…]`
would cover the same cases and the hip roof as well; that is a larger op.

### 4. Reference-distance check

`model.validate` already returns per-part `bounds`, `signedVolume`, `isClosed` and triangle counts without
creating an asset. That covers most of the equality gate (see [the migration sketch](#3-migration-sketch)). What it
cannot show is a part whose bounds and volume match while its surface has moved, for example a rotated cylinder phase
or a flipped sweep frame. Proposal:

```js
call("model.validate", { filePath, reference: { part: "chute", points: [[x, y, z], …], tolerance: 0.3 } })
// → parts[].reference: { maxDistance, meanDistance, outside, worst: [x, y, z] }
```

The emitter samples points on the Blender object and passes them in. The tolerance is 1 cm on drive surfaces (the
collision tolerance) and tighter for anything a frozen camera sees.

### 5. Cross-file intersection and clearance

Every hub pwmodel would share the hub origin, because the hub places nothing (identity CFrame). So comparing files
needs no world placement, which the design leaves out:

```js
call("model.intersect", { files: [".../Hub_Slide.pwmodel", ".../Hub_Fence_3.pwmodel", …],
                          exempt: [["House_Roof", "House_Walls"], …] })      // part or file names
call("model.clearance", { files: [...], lanes: [{ points: [[x, y, z], …], halfWidth: 23, free: 29, ride: ["PuzzleMat", …] }] })
```

These map `prop_prop_overlaps`, `foliage_solid_overlaps`, `lane_blocked` and the trail clearance. Inside one document,
`PWMODEL_UNUNIONED_OVERLAP_PARTS` compares only bounding boxes and `selfIntersections` counts only within one shell.
Neither answers "does the downpipe pass through the fence". The feature is only needed once the Blender mirror stops
being the place these asserts run.

### 6. Collision limit diagnostics

Decision 215 sets one builder and fixed limits: pieces at least 2 cm thick, hulls of at most 64 vertices, at most 256
pieces per body, trimesh closed, one surface per body. A cooked `MeshPart` uses the `UStaticMesh` BodySetup without
running `RCCollisionBuild`, so a pwmodel `collision` block would bypass that validation. Proposal:

```
collision {
    complexity = simple_as_complex
    limits min_thickness=2 max_hull_vertices=64 max_elements=256      # errors, anchored to the element
    box size=(…) at=(…) rotate=(…)
    hull { cylinder from=(…) to=(…) radius=6 segments=16 }
}
```

The emitter knows each primitive, so it writes analytic elements: a `box` for each box and beam, and a 16-gon
`hull` for each tube (32 vertices, which does not need `collision.py`'s fitting). The RC-side
alternative is an import step that feeds the compiled AggGeom to `RCCollisionBuild::Build` as `Authored`. The hub's
drive trimeshes (tube bore, chute, ford bed, sandpit frame, trampoline mat) need either a closed render solid with an
RC trimesh fidelity flag on the package row, or that same import step. `FKAggregateGeom` has no trimesh element.

### 7. Selection-scoped material and vertex colour

`set_vertex_color` takes one index or `set_all`. Bevel, boolean and sweep materials follow fixed rules. The hub needs
materials and colours set by region:

```
set_material material="Black" where_box_min=(…) where_box_max=(…)       # or where_normal=(0, 0, 1) tolerance=30
vertex_color_ramp axis=z from=(-0.4, (1, 1, 1, 1)) to=(3.0, (0, 0, 0, 1)) channels=r noise=(9, 1.2)
```

It serves the soccer ball patches, the slab `wet` band and any mask the bake reads. Per-face float attributes such as
the slab `tone` become `color=` on one part per slab.

### 8. Selection-scoped face deletion

`cull_hidden` ray-casts against the whole scene from an eye grid. That is cross-asset, so it stays out of a one-asset
format. The emitter can run the visibility test on its own geometry and write the result as regions:

```
delete_faces face_direction=(0, 1, 0) face_angle_tolerance=10 filter_box_min=(…) filter_box_max=(…)
```

`delete_triangle` by id is not usable here, because ids are not stable across engine versions. The yard sits at an
estimated 225k against a 250k budget, so dropping the cull would also be tolerable.

### Smaller items, not ranked

- An `expect` block for asserts that are pure data, for example `expect triangles <= 60000` and
  `expect part deck bounds.min.z >= 15.5`. It maps the per-asset triangle budget and the bridge arch check.
- `meta { SurfaceProfile = "wood" }` written to asset user data, so `gen.py` reads the profile from the asset instead of
  a side table.
- `sweep` UV control (u along the profile, v per unit path length) for the rope strand shading.

### What pwmodel already covers

- Rotated boxes and beams (`box rotate=`, `from=` / `to=` / `up=`).
- Tubes between points (`cylinder from= to=`).
- Lathes (`revolve`, including partial `angle=`).
- Pyramid caps (`cone segments=4`).
- Rings (`pipe`, `torus`).
- Prisms (`extrude_polygon`).
- Constant-section sweeps with an upright section (`extrude_along_spline` / `sweep`, yaw-only frames) and scale laws.
- Door cuts (`subtract`).
- `weld_vertices` and smoothing by angle (`split_normals split_angle=`).
- World-unit box UVs: `uv mode=box scale=(tile x 100, …)` with the part origin at the hub origin. `uv_top` is
  `uv mode=planar`.
- Explicit UVs (`append_buffers uvs=`, `set_uvs`).
- Per-part `color=`.
- Simple collision elements, including `convex points=` for the 30-face ball hull.
- Mesh health and bounds per part.
- `bake_ao` into vertex colour, which could stand in for the baked AO.

`blob` and `pebble` are `sphere` + `noise_deform` + `scale` / `taper` / `bend` and are look-equal, not identical. Catmull
paths become emitter-computed frames.

## 3. Migration sketch

### Emitter

Add `SourceArt/Hub/hub_pwemit.py` and run it from the end of `build_hub.py` (`--emit-pwmodel`) in the same way as
`hub_veg.build(globals())` and `hub_render.run(globals())`. `build_hub.py` runs its build when imported, as
`build_park.py` does, so an emitter cannot import it. A `run(G)` hook reuses every solved global
(`SLIDE`, `BRIDGE`, `FENCE`, `FORD`, `PATIO`, `TUN0/1`, `ADJ`, …) and the ground functions. Pattern: `SourceArt/Skatepark/tools/pwemit.py`.
That covers coordinates written in UE cm (`(-y, -x, z) x 100` for the hub), the winding note, `prism_ops` as the single
prism writer, and a `pwemit_check.py` recomputing the signed volume.

1. **Record, then translate.** Make the `hub_lib` primitives return a tuple subclass that carries
   `(op, params, matrix, bevel)`, and let `MB.add` keep an op log beside the vertices. `xf` composes the matrix and
   `bevelled` sets the bevel. The emitter translates a log entry to pwmodel ops and falls back to a literal
   `append_buffers` of that entry's triangles when it has no mapping. Several builders write vertices by hand: chute
   section, tunnel, trampoline pad, mat tiles, slabs, and the spades (`b.v = …` after the add). They get explicit
   emitter functions, as in pwemit's `e_*` functions. Call sites to map are listed below.

   | Helper | Call sites |
   |---|---|
   | `tube` | 36 |
   | `box` | 22 |
   | `boxc` | 16 |
   | `lathe` | 10 |
   | `bevelled` | 8 |
   | `beam` | 7 |
   | `cyl` | 7 |
   | `brick` | 4 |
   | `studs` | 2 |
   | `_rope` | 2 |
   | `blob` | 2 |
   | `_link` | 1 |
2. **Phase 0: probe the untested features** with hub-shaped documents: a 136-point `extrude_polygon` (ford water), a
   ~100-point tile outline with a top `bevel`, a 34-frame chute and a 190-frame rope `sweep`, and multi-line lists.
3. **Phase 1: literal.** Emit every A/B/C object as `append_buffers` of its exact Python triangles (UV0 plus materials),
   compile, and wire it through the package and the bake. That proves the pipeline with byte-equal geometry.
4. **Phase 2: semantic.** Replace the literals builder by builder with ops, each behind the equality gate. C objects
   stay literal until their feature lands. `Ford_Bed` moves when `sdf` lands.

**Files.** Use one `.pwmodel` per exported object, with render geometry and simple collision together. The fence is
split per run, because it used 5 m cells for culling. That fits decision 215 (one body, one surface: the object's
profile) and one-file-one-asset. Place the sources beside their assets outside the generator-owned `/Game/Art/Hub`
stale-delete, for example `Content/Art/HubPw/…`. The current visual/collision split was a glTF constraint, and a cooked
static mesh carries both.

### What stays in Blender

- The Cycles look-dev renders at the frozen cameras (`hub_pass.py`), built from the same Python. Blender never reads
  pwmodel, which keeps the owner's "pwmodel only inside Unreal" decision.
- The procedural materials and **the bake**. The atlas must be baked onto the UVs UE ships. So the bake target becomes
  the compiled UE mesh: UV0 from `uv mode=patch_builder auto_pack=false` + `uv_layout channel=0`, exported back,
  baked by `hub_bake.py` at the group's texel density (`RULES`), with textures bound in the `materials {}` block. Per-object
  atlases replace the per-group atlas. Total texel area stays about the same; texture and MI counts rise. The longer-term
  alternative is to drop bakes for tiling UE materials (MGIR) plus `bake_ao`. That is a visual change against the frozen look.
- The card and floret bakes (`hub_veg.bake_cards`), the vegetation, scatter and backdrop generation, the Terrain write and
  the sky panorama prep (all D).
- The layout solve (`match/solve.py`, `hub_align.py`) and every layout assert. The arch, bed border, hose reel and road
  routing asserts are arithmetic on the layout.

### Changes in `tools/hub` and the UE contract

- `export_blender.py`: skip objects listed in the emitter manifest. Keep the glTF route for D objects until they move to
  UE foliage, instances or decals.
- `collision.py`, `omi.py`: no longer fit pwmodel objects, because the emitter writes analytic elements. They stay for
  the remaining glTF props.
- `rc_hub_import.py`, `reimport.ps1`: compile the `.pwmodel` set after the editor build, then run the collision
  validation (feature 6 or `RCCollisionBuild` on the AggGeom). `-Check` adds the `.pwmodel` hashes and the provenance
  stamps (source path and hash).
- `gen.py`: emit `MeshPart` rows from a pwmodel manifest (asset path, bounds, triangles, profile, collides). CFrame stays
  identity at the hub origin, `SurfaceProfile` stays a row attribute and the drive-prop tolerances stay as they are.
  Toys keep their centred meshes and density rows.
- The budget asserts sum `assetTriangleCount` over the compiled set plus the remaining glTF.
- Docs: `docs/asset-pipeline.md` Hub section and `SourceArt/Hub/README.md` ("Collections", "Unreal delivery").
  `docs/hub-group-contract.md` is unaffected.

### Equality gate

The look is owner-accepted at frozen cameras (`match/landmarks.json`, `concept_boxes.json`, `ue_tone_regions.json`), so
emitted geometry must match the Blender object it replaces. For each object, the emitter writes `expected.json` from the
Blender object after the build (world space, UE cm). It records:

- the AABB
- signed volume when closed, else area
- triangle count
- 2k surface samples

A UE-side check runs `model.validate` on each file and compares:

| Kind | AABB | Volume / area | Triangles | Surface samples (feature 4) |
|---|---|---|---|---|
| Exact ops (box, cylinder, revolve, sweep, extrude) | within 1 mm | within 0.5% | within 2% | max 2 mm |
| Bevelled parts | within 2 mm | within 2% | report only | max 3 mm |
| Look-equal (noise) | within 10% of size | within 10% | report only | excluded |
| Drive surfaces (any kind) | as above | as above | as above | max 1 cm, the collision tolerance |

A phase-1 literal must match exactly. A phase-2 swap that fails reverts to the literal. A clean gate is followed by one
`hub_pass.py` and the UE capture against `ue_tone_regions.json`.

### Risks

- **Conventions.** Cylinder and revolve start angle (a 16-gon phase moves bounds by about 2% of the radius), UV axis
  orientation of box projection (fence grain could turn horizontal; fix with `transform_uvs`), revolve profile winding
  (`PWMODEL_REVOLVE_PROFILE_REVERSED`), and the reflection in the Blender to UE mapping (pwemit's winding note).
- **Algorithm differences.** UE bevel against `bmesh` bevel with `clamp_overlap`. N-gon cap triangulation (mat tiles,
  water outline) changes shading and bake. Perlin against `mathutils.noise`. Icosphere against box-sphere.
- **Untested features on the critical path.** `extrude_polygon`, multi-line lists and 4096-frame paths carry the mat,
  ford water, ramps and ropes, more than 20k triangles.
- **Bake round trip.** Per-object atlases, UV0 from the UE packer, and face attributes (`tone`, `wet`) surviving as
  vertex colour. Batching changes from 465 cell batches to about 40 assets. Draw calls and Deck performance are
  unmeasured either way.
- **Collision parity** with decision 215 until feature 6 or the RC import validation exists.
- **Assert coverage.** Prop/prop, foliage/solid and lane checks keep running in Blender on the mirror, which is valid only
  while the equality gate holds.
- **Moving target.** PinWright is under concurrent change (`sdf`, `extrude_polygon`). Pin the submodule for a migration
  pass.
- **Ownership.** `/Game/Art/Hub` is generator-owned and stale-deleted, so pwmodel assets must live outside it or be
  excluded from that sweep.
