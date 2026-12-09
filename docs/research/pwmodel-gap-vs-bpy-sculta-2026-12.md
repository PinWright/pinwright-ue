---
type: research
summary: "Dated gap analysis: what .pwmodel lacks against Blender bpy builders and Sculta 0.4.6 for a real-world skatepark copy (concrete bowls, street features, site furniture). Each 'missing' row checked against the parser/compiler source. Lists what was implemented (multi-line lists, extrude_polygon, longer authored sweep paths, box-UV scale wording; then contact graph, clearance, sections, compile-to-compile part diff and image.contact_sheet) and what was deferred and why."
date: 2026-12-09
tags: [pwmodel, research, gap-analysis, sculta, blender]
---

# pwmodel gap analysis against bpy and Sculta (2026-12)

Research note, not policy. The normative format is [pwmodel-format.md](../pwmodel-format.md).

**The driver.** The host project is building a close copy of a real public skatepark. Its current
pipeline is Blender: an implicit-SDF concrete surface meshed by marching cubes (about 1.2 M
triangles for the whole site, in 10 m tiles), plus a `bpy` feature builder with these types:
shell (spherical cradle hood), sweep (quarter pipes, curbs, coping pipe along bowl rims with
per-pocket skip boxes), box, ledge (box plus steel angle), stairs, rail (tube along a polyline plus
posts), wedge, fence (posts, pickets, rails), wall (polyline of slabs), extrude (2D outline plus
height; 125 in one area file), shade (tilted slab), sail, pole, cyl, tree, building, and GLB import.
Materials are Blender node graphs with world-metre box-projected textures. Sculta 0.4.6 was trialled
for one stair-and-hubba feature.

The question was which of those capabilities `.pwmodel` cannot express, and which of the gaps that
blocks.

## Method

Every "missing" verdict below was checked against `BuildOpTable()` in
`Source/PinWrightGeometry/Private/Model/PwModelParser.cpp`, the dispatch in `PwModelCompiler.cpp`
and the GeometryScript call behind it. A scraped op list was not trusted; it had dropped
parameters and split enum names into fake ops.

## Table

"Needed" means a skatepark feature cannot be authored without it, or only through an emitter
work-around that defeats the format (see the notes).

| # | Capability | bpy | Sculta 0.4.6 | pwmodel before this change | Needed (feature) | Outcome |
|---|---|---|---|---|---|---|
| 1 | Variables, loops, macros | Python | `x = …`, `def`, comprehensions | None, deliberately ([design](../pwmodel-design.md#data-not-code)) | No: the emitter is Python | Kept out |
| 2 | Multi-line lists | n/a | multi-line `\|` pipelines | **Refused**: `PwParseCursor.cpp` errors "a list may not span lines" | Yes: coping paths up to 1456 frames, rail paths, profiles, `append_buffers` | **Implemented** (lists only; tuples stay single-line, as [emitter plan §3](../pwmodel-emitter-and-migration.md) designed) |
| 3 | 2D polygon extrude (outline plus height) | `bmesh` / own `prism()` | `extrude2d(poly, z0, z1, holes=)` | **Missing.** `extrude` is a face op; `ramp` is the only caller of `AppendSimpleExtrudePolygon` and fixes a triangle | Yes: extrude (125), building, shade, wall, planters, curbs, letters | **Implemented** as `extrude_polygon` (no holes) |
| 4 | Holes in an extruded outline | yes | `holes=` | Missing | No: no feature in the layouts has a hole; `subtract { extrude_polygon … }` covers one | Deferred |
| 5 | Sweep a profile along a long path | own `sweep()` | `sweep`, `tube` | `sweep` / `extrude_along_spline` with explicit frames, **capped at 257 frames** (borrowed from the 256-step spline sampler, which this front-end never calls) | Yes: bowl coping rims run 164-1456 points; a closed rim cannot be split without losing the loop | **Implemented**: authored paths now accept up to 4096 frames |
| 6 | Sweep with an upright section (profile stays vertical on a sloped path) | own `sweep()` (`v` is world up) | no (`sweep` is parallel transport) | Expressible: frames `(x, y, z, 0, 0, yaw)` keep the section in a vertical plane | Yes: quarter pipes, curbs, coping | No change: emitter writes `yaw = atan2(dy, dx)`, `pitch = 0` |
| 7 | Tube along a polyline with automatic frames | own frames | `tube(pts, r)` | Not as such; frames are authored. `AppendSimpleSweptPolygon` (auto-framed) is unused | Rails only, and a rail's frames are two `atan2` calls in the emitter | Deferred: emitter arithmetic is trivial and explicit frames stay re-editable |
| 8 | Per-run open/closed coping (skip boxes) | numpy masks | no | One `sweep` / `extrude_along_spline` per run; `extrude_along_spline` loops when the last frame repeats the first | Yes | No change: the emitter splits runs |
| 9 | Box/triplanar UVs in world units | node graph, world metres | `unwrap()` (LSCM) only | **Present but undocumented**: `uv mode=box scale=(s, s)` is the projection box *size* in uu, UV = position / s, framed at the part-local origin | Yes: concrete, brick, corrugated metal at real texel size | **Documented** (parameter description and format doc); `scale=(100, 100)` is one UV per metre |
| 10 | Procedural material detail (saw-cut joints, mottling, grime) | shader nodes | PBR factors only | Out of scope: materials are bound, not defined (MGIR owns graphs) | Yes, but in the material | Not a pwmodel gap: author as a world-aligned material |
| 11 | Booleans | modifiers | `add`, `cut`, `intersect` | Present: `union`, `subtract`, `intersection`, `trim`, `self_union` | Yes (hubba, cut-outs) | No change |
| 12 | Linear / radial / path arrays | loops | `array`, `radial` | Present: `array_linear`, `array_radial`, `array_along_path` (each copies the whole part so far) | Fence pickets, posts | No change: one part per arrayed element |
| 13 | Stairs with landing | own boxes | own boxes | `stairs` plus a landing `box`; axis transposition documented | Yes | No change |
| 14 | Wedge / kicker | own | `extrude2d` | `ramp` (permuted `size`, documented) or `extrude_polygon` rotated | Yes | No change: `extrude_polygon` with a triangle outline and `rotate=(90, 0, yaw)` is the clearer spelling |
| 15 | Spherical shell segment (cradle hood) | own grid | `sphere` + `cut` | `revolve` of a closed annular arc section with `angle=` | Yes (one feature) | No change |
| 16 | Smooth shading by angle | `set_sharp_from_angle` | `smooth(35)` | `split_normals split_angle=` | Yes | No change |
| 17 | Dense mesh ingest (marching-cubes concrete, 1.2 M tris) | `from_pydata` | `load()` glb/obj/stl, 200 k face cap | `append_buffers` literal only; no file reference. Booleans and asset-to-mesh loads stop at `GEOM_MAX_TRIANGLES_PER_DYNAMIC_MESH` (500 k) | Yes for the concrete | Not added here. Per [design](../pwmodel-design.md#why-this-is-not-an-ir) a dense surface is an external blob; `asset.import` of per-tile OBJ/GLB already covers it. A separate host task is adding a native concrete op, which owns any external-file syntax |
| 18 | Units declaration (metres) | scene units | `units("m")` | None; uu (cm). Part `scale=(100, -100, 100)` converts metre, right-handed data, and the compiler reverses winding for a negative determinant | No | No change |
| 19 | Offline (no editor) validate | n/a | CLI `sculta eval --strict` | None: the parser is C++ in an editor module. `editor_start mode=headless` plus `model.validate` is the no-UI path | No | **Not needed (owner 2026-12-09)**: pwmodel does not have to work without Unreal; analysis and capture live in editor verbs |
| 20 | GLB export of the result | `export_scene.gltf` | `.glb` | n/a (output is a `UStaticMesh`) | No | n/a |
| 21 | Watertight / health report | manual | `WT/NM/B` invariants | Present: compile `health` block | Yes | No change |

## Analysis and capture

The owner asked whether pwmodel has Sculta's analysis and capture tooling. Owner decision
2026-12-09: these features live in editor verbs (`model.compile` / `model.validate` options,
`model.*` / `geometry.*` / `image.*` queries); nothing has to run without Unreal.

Existing PinWright verbs, each checked against its registration (`REGISTER_RPC_HANDLER`) and
response code: `model.compile` / `model.validate` (`health`: isClosed, signedVolume,
selfIntersections, componentCount and more; `floatingGeometry`; `PWMODEL_UNUNIONED_OVERLAP_PARTS`;
per-part `bounds`, `signedVolume`, `isClosed`), `static_mesh.describe`, `geometry.measure` and
`geometry.check_health` (a placed `DynamicMeshActor`, not a model part), `spatial.measure_distance`
(actor AABB gap, a lower bound on clearance), `render.capture_mesh`,
`render.capture_asset_preview` (`views:"sides"`, `count`), `render.capture_annotated`,
`camera.orbit_shots` (3/4 perspective plus top/front/side ortho by default), and
`render.capture_ortho_tiles`, `render.detect_z_fighting`, `geometry.export_obj` / `export_stl`.

| # | Sculta 0.4.6 | PinWright before | Needed | Outcome |
|---|---|---|---|---|
| A1 | `eval` returns a delta against the previous state (WT/NM/vol/bbox/size per part, unchanged parts collapsed) | Every run reports absolute per-part numbers; comparing two runs was the caller's job | Yes: the authoring loop is "edit one line, what moved?" | **Implemented**: `changes` on `model.validate` / `model.compile` for file sources: `unchanged` count, `added`, `removed`, and per changed part only the fields that moved as `[before, after]` (triangles, isClosed, signedVolume, min/max/size) |
| A2 | `section(part, z)`: loop count and area at a plane | None. No plane query anywhere | Yes: bowl and transition profiles are judged by their cross-section | **Implemented**: `sections: [z, {z, part}]` gives loops, openChains, area (holes subtracted), perimeter, bounds |
| A3 | `clearance(a, b)`: minimum part-to-part distance | `spatial.measure_distance` measures placed actors by AABB only; no part-level distance | Yes: rail-to-ledge gaps, coping set into concrete | **Implemented**: `clearance: [["a","b"]]` gives distance, intersects and the nearest point on each part |
| A4 | `lint --json`: craftsmanship lint plus pairwise contact graph | Health block, floating components and bounding-box overlap warnings; no graph of which parts touch | Yes: "every feature sits on the slab" is the check | **Implemented**: `contacts: true` lists every part pair within the floating tolerance with distance and intersects. The lint half is the existing health and overlap diagnostics |
| A5 | One call: build, 4-view (quad/front/top/iso) studio PNG and export | Compile, then `render.capture_asset_preview views:"sides"` or `camera.orbit_shots`: one PNG per view. No verb joined them | Partly: one image per model is what a reviewer reads | **Implemented as a separate verb**: `image.contact_sheet` joins the per-view PNGs into one labelled grid. Not chained into `model.compile`: capture is an asynchronous asset-editor flow at a safe point in another module, and compile already returns before it could finish. Two calls (capture, sheet) after the compile |
| A6 | `.svg` dimensioned blueprints | None | No: the measured numbers above and `render.capture_annotated` cover dimensions | Skipped (not trivial: projection, hidden lines and dimension placement) |

## Notes on the implemented rows
## Notes on the implemented rows

**Multi-line lists (row 2).** A newline inside `[ … ]` is skipped before an element, after a comma
and before `]`. Tuples stay atomic, so the one-statement-per-line recovery model holds. A missing `]`
no longer runs on silently: when the next line starts something that is not a list element, the
parser reports `PWSRC_UNCLOSED_BRACKET` at the `[`, then resumes at that line, so the following
statement still parses. A missing comma between two element lines is still
`PWSRC_UNEXPECTED_TOKEN`.

**`extrude_polygon` (row 3).** `extrude_polygon polygon=[(x, y), …] height=H` builds a capped prism
with the outline in local X-Y from z 0 to `height`, the layout of `revolve` and `stairs` (no origin
parameter). It accepts either winding and orients it. It refuses a non-simple outline (crossing
edges, coincident points, zero area) for the reason `ramp` does: the engine's ear clipper caps a
bad outline with overlapping triangles and reports success. It is a format-only op with no
`geometry.*` verb, like `array_along_path`.

**Authored path length (row 5).** `MaxAuthoredPathFrames` read its ceiling from
`GeometryOps::SplinePathStepCount`, the RPC verbs' sampler. This front-end writes frames literally
and never samples, so the borrowed 257 blocked a closed rim of a few hundred points for no
geometric reason. The ceiling is now its own constant (4096). The RPC sampler is unchanged.

## Feature mapping for an emitter

| Builder feature | pwmodel spelling |
|---|---|
| box, cyl, pole | `box`, `cylinder` (centre-placed: `at` z is base + h/2) |
| extrude, building walls, planter, curb, letters | `extrude_polygon` |
| shade (tilted slab) | `extrude_polygon height=t` then `transform rotate=` about the outline origin |
| wall (polyline) | one `box` per segment, or one `extrude_polygon` per segment |
| sweep (qp, curb, band) | `procedural_mesh` then `sweep profile=… path=…` with yaw-only frames |
| coping | as sweep, `extrude_along_spline` for a closed rim, one op per kept run |
| rail | `sweep` (circle profile) plus `cylinder` posts |
| stairs | `stairs` plus landing `box` |
| ledge angle | two thin `box`es |
| fence | parts with `box` plus `array_linear` per segment |
| sail | `append_buffers` (3-4 vertices) |
| concrete surface | `asset.import` per tile (row 17) |
