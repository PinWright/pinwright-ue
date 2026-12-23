# Changelog

## 1.3.0

- Fixed: the plugin compiles on UE 5.5, 5.6 and 5.7 again. 1.2.0 used engine APIs that only UE 5.8
  and later have, so on 5.5-5.7 use 1.3.0, or v1.0.0 as the last earlier release that builds there.
- Fixed: `animation.retarget_animations` could freeze the editor on UE 5.5-5.7 while the new
  animations were still compressing.
- Fixed: `landscape.create` could lose imported layer weights on UE 5.5 and 5.6.
- Added: `effect.capture_sheet`: N instants of a placed or transiently spawned Niagara system
  from one camera, each through the `effect.step_and_capture` path, composed into a labelled
  contact-sheet PNG; returns the per-tile files and effect blocks. Visual-debug options: `grid`
  N x N over `timeRange` on a 1920x1080 (or `sheetWidth` x `sheetHeight`) sheet, `timeline`
  single (one run, deterministic across tiles) or reset, discarded `warmup` capture, `orbit`
  camera (distance / yaw / pitch / target offset, or `fitBounds` from measured particle bounds)
  that follows a moving emitter (`velocity`), `effectsQuality` (pins the system's own platform
  sets to that Niagara quality level; global scalability untouched), user `parameters`, a
  `reference` design-image tile written at tile size for `image.compare`, and `drawBounds`.
  `orbit.fitBounds` (`union` or per-`tile`) fits the projected particle bounds to `fill` of the
  frame; tiles report `boundsOnScreen`; `allowPieWorld` reviews an effect in an ejected PIE world
  (runtime-loaded content, game lighting); GPU emitters contribute their emitter bounds.
- Added: `effect.step_and_capture` reports `effect.particles` (age, per-emitter counts, component
  and CPU-particle bounds) and takes `velocity` to simulate a moving emitter step by step.
- Added: `effect.set_niagara_parameter` accepts `Int` and `Vector2`, and `allowPieWorld`.
- Fixed: `editor.quit` (and so `editor_instance_stop`) destroys the windows of the asset
  editors it closes at once; a Niagara system editor's Baker viewport painted its cleaned-up
  preview world in the same frame and crashed the exit (`Pure virtual not implemented`).
- Fixed: `effect.step_and_capture` / `capture_sheet` no longer fail with "exposure did not
  settle" when exposure is pinned; a bright animating effect in frame kept the warm-up moving.
- Fixed: a PinWright reset (`step_and_capture`, `capture_sheet`, `activate_niagara` `reset`) is a
  full `ReinitializeSystem`; `Activate(true)` kept live particles, so re-fired bursts doubled.
- Added: `effect.diagnose`: one-call "why is my Niagara effect not visible" report for a placed
  or transiently spawned system: component, scalability, per-emitter particle counts, renderer
  materials (usage flag, compile errors), bounds against the level-viewport camera, and findings.
- Added: `texture.assemble_flipbook`: frame images to a SubUV atlas PNG (grid, edge-repeat
  padding, target size), optional import with SubUV settings (Effects group, clamp, no mips,
  BC7 / BC4), optional block-matching optical-flow motion-vector atlas.
- Added: `niagara.create_emitter` `template` copies an engine emitter template (Fountain,
  Minimal, DirectionalBurst, ...) or any emitter asset instead of starting empty.
- Added: `niagara.create_effect_type` (per-quality distance / instance / visibility culling,
  spawn-count scale, cull reaction, update frequency, significance) and
  `niagara.set_effect_type`.
- Added: `upright=true` on `array_along_path` and `sweep`: frames keep world up and only yaw to the path's plan
  direction, so posts and pickets stay plumb and a swept wall keeps vertical faces on a climbing path.

## 1.2.0

- Added: UE 5.9 support, built and tested on UE 5.9.0 (the final release).
- Removed: UE 5.3 and 5.4 support; the supported range is now UE 5.5-5.9. Both engines are over
  two years old and see little current use. v1.0.0 remains the last release that supports UE 5.3
  and 5.4.
- Added: `sdf` floor and wall vocabulary, enough to express a skatepark generator's concrete as
  data. Inside a `carve` or `prism` block: `flat ... radius_top=` (S-curve steps), `raise` (banked
  mesas and spines, filleted banks, rollers; `foot=floor` stands them on the floor after the flats)
  and `cradle` (a spherical cradle with its revolved mound, `phi=` for a wedge-shaped back); inside a
  `carve` only, `wall select= bank= [radius=]` banks a run of the rim and `wall select= radius=` gives
  it its own transition radius. On `carve`: `foot=` / `foot_blur=` / `foot_smooth=` (`none` skips the
  blur) read each wall's depth at its foot, `rim_smooth=` takes the rim from the deck outside, smoothed
  along the outline (`rim_smooth_along=false` keeps deck steps), `rim_blend=` fills the deck up to meet a rim above it, `floor_above_rim=` adds a floor that
  rises above the rim, and `cap=` clears a blade a grown level leaves at the rim. `prism grow=`
  stands a level's walls proud of its outline, and a prism block shapes its top like a carve floor.
  `edge=` now rounds against the rim level only, so a level whose side runs close to the wall no
  longer prints flutes down it.
  Also: `toe` runs after a `flat` (own radius, `z_top` S-step or `flat=true` up to `w_max`) and
  `flat z_top=`; `cone` (elliptic cone with toe fillet and crest arc, or `s_profile=true` hump);
  `cradle lip_off= foot=surface mound_cap= mound_all= end_deg= inner=shell bowl_flat= mouth_*=`; `wall toe= depth=`
  on radius runs and `wall end_cut=` on banks; `carve trans_h= run_feet= rim_depth= rim_depth_ref…` (the depth eases between control points by smoothstep); `toe` takes the nearer run for a toe point in a sliver within 2 units of two select polygons, and a `flat=true` toe's `end=` hands it over to the neighbouring rise; `fillet=r` on `raise`, `cone` and `cradle` (a rolling-ball fillet of radius r into the floor so far: a closing restricted to the pair, so crests get no spike and a cradle's fillet sweeps into its shell); `wall rim… knee…`; raise `foot=below`; `lift z… { … }` in a carve (raises the walls' rim, not the deck); `level z… with=max|min
  { … }` joins a second shaped surface to a floor or top (nested for max/min trees). Cone `foot_d=` / `foot_d_by_height=` (an S hump whose foot lands on a given toe circle at any floor depth) raise `z_along=` (crest height by distance along the path), raise `late=true` (a roller applied after a cradle's mound, before its bowl and mouth carves) and raise `mask=` (no effect outside an outline).
- Fixed: `sdf reduce=` no longer leaves a fold (two neighbouring triangles turned back onto each other in
  one plane). Its crossing check skipped the pair as neighbours, and a later `filter_outline` cut then
  separated them into a self-intersection.
- Added: `set_material` and `delete_faces` take `filter_outline=[(x, y), ...]`: the mesh is cut
  along the polygon first, so the selection border is the outline itself on any mesh, decimated
  terrain included, and the surface stays watertight.
- Changed: `sdf reduce=` is about ten times faster at the same 0.1-voxel bound. A 10 m tile at
  5 cm voxels (about 400,000 sampled triangles to 20,000) takes about 2 s; it took 15-57 s. The
  bound is now checked against the sampled triangles of the lattice cubes in reach, not a tree, and
  40 x 40-column blocks are simplified in parallel first (`pinwright.SdfSimplifyBlock`). Flat
  ground no longer decimates into long sliver fans: collapses lean towards edge midpoints, and an
  edge-flip pass follows. A tilted plane, which took minutes, takes about a second.
- Fixed: `sdf reduce=` no longer leaves a self-intersection, a fin standing on edge, a bowtie vertex
  or a near-zero-area triangle. A collapse may no longer turn a neighbouring triangle by more than
  about 78°, samples within a hundredth of a voxel of the surface are put on it, and where the
  result still crosses itself the sampled vertices around the crossing are pinned and the
  simplification is redone (the region is left unsimplified, with a warning, if four rounds do not
  clear it).
- Changed: `insights.export_trace` is editor-only on every engine; game and packaged processes no
  longer offer it, because launcher UE 5.5/5.6 lack precompiled TraceAnalysis for game targets.

- Fixed: MGIR compiles struct-array expression properties, so a Custom node with
  `AdditionalOutputs` or `AdditionalDefines` survives its own decompile and can be written by
  hand: `AdditionalOutputs: [(OutputName="Out1"),(OutputName="Out2",OutputType=CMOT_Float2)]`.
  Array literals used to be split at every comma and struct elements were accepted only as JSON
  objects, so the recompile failed with `PROPERTY_TYPE_MISMATCH`. Array elements now split at
  top-level commas, a struct element given as text is imported with the engine's text import, and a
  created Custom node rebuilds its output pins, so `%c[n]` names a pin the editor draws.
- Fixed: `model.validate` / `model.compile` on a multi-part model with thousands of components
  no longer runs the editor out of memory. The cross-part UV overlap check stored every
  overlapping UV triangle pair before keeping only the cross-part ones. Boxes all share one UV
  layout, so that was O(T²): 2,649 boxes in five parts reached 78 GB. It now tests each part pair
  with an early exit. The floating check builds only the component pairs within link tolerance,
  not all N² of them. Diagnostics and floating fields are unchanged.
- Fixed: an MGIR `entry function` block sets each `output` line's `SortPriority` to its declaration
  ordinal and decompiles outputs in that order, so `%call[n]` is the n-th `output` line. All outputs
  used to share priority 0 and the engine's unstable sort could swap them in callers.
- Added: MGIR carries `bTangentSpaceNormal` as a material-level `property` (decompile emits it,
  compile applies it), so a master that outputs a world-space normal (triplanar, derivative bump)
  survives a round trip and can be authored in text; it used to need a follow-up property write.
- Fixed: the automation suite no longer dies with `Invalid object in GC` after
  `PinWright.bpir.handler.DelegateSignatureCompileBpirHandler`. Test teardown garbage-marked a
  discarded Blueprint's generated classes and CDOs while the undo buffer, which a
  `blueprint.compile_bpir` transaction filled, still held them; the next GC cleared the class's
  CDO pointer and the one after crashed on the CDO. Teardown now resets the undo buffer whenever it
  discards a Blueprint, as engine asset deletion does.
- Fixed: `PinWright.drive.click_after_gamepad_key.ReturnsCommonInputToMouse` and
  `PinWright.drive.click_occlusion.OsInputOwnWindowIsRefused` no longer fail on a Linux host where
  another X client (a remote-desktop server) holds a standing pointer grab. Like the other drive
  grab tests, they skip with `x-grab-already-held`: the first when the grab probe finds the
  pointer grabbed before PIE starts, the second when os_input refuses with `POINTER_GRABBED` for a
  grab this editor does not hold.
- Fixed: a failed `material.compile_mgir` leaves its target untouched. The compiler created the
  target or emptied it (`Append`) before running the document, so a document that failed half-way
  (an unresolved `%symbol`, say) left an empty material registered at a new path, or an existing
  one emptied in memory for the next save to write. Each block now compiles against a transient
  copy of its target first, and the target is written only after that succeeds.
- Fixed: `editor.quit` (CLI `stop`, `editor_instance_stop`, `editor_restart`) no longer refuses
  with `UNSAVED_CHANGES` over packages the editor dirties by itself: engine content (`/Engine/...`,
  such as the `/Engine/Maps/Entry` startup map an offscreen Linux editor dirtied). Their dirty flags are cleared on exit, so `save: true` never writes engine content,
  and they are listed as `ignoredDirtyPackages`. Project and plugin packages and untitled `/Temp/` maps still refuse.
- Added: `performance.run_benchmark` reports more than frame time. `metrics` selects GPU, game-,
  render- and RHI-thread time, draw calls, primitives and process memory (default all), each a
  `{min, p50, p95, p99, max, mean}` block; `p99` is added to `frameTimeMs` too. A metric that read 0
  on every frame (no GPU timestamps, no separate RHI thread) is listed in `unavailableMetrics` with
  the reason instead of being published as zeros. So are render- and RHI-thread time while more than
  one Slate window is visible: the engine sets them per window present, so they read a few
  microseconds there. New `warmupSeconds`, `csvPath` (one row per
  frame) and `budget` (`{"frameTimeMs": {"p95": 33.3}}`), which returns `budgetPassed` and
  `budgetFailures`; an unmeasured metric fails its budget. Works in the editor, PIE and `-game`.
- Changed: `performance.set_scalability` no longer writes the levels to an ini by default, so a
  low-quality perf run no longer leaves a shared editor at that level after a restart. `persist:
  true` saves them where the engine loads them at startup (the editor's `EditorSettings` ini, or
  `GameUserSettings` in a game; it used to write `Editor.ini`, which the editor never reads them
  from). The response adds `persisted`, `persistedTo` and `previousLevel` for restoring.
- Added: `environment.control.set_sun_position` aims a directional light from a compass azimuth
  and elevation, from the light's own yaw, or from a UTC date-time with latitude and longitude
  (NOAA solar position). `northYawDeg` sets which world yaw is north (default +X). `actorName`
  targets a `DirectionalLight` or the `DirectionalLightComponent` of any actor.
- Added: `actor.set_blueprint_variables` reruns the construction script once after the writes on
  an editor-world actor (`rerunConstruction`, default true there; refused in PIE and game worlds),
  so a Blueprint that builds its look in its construction script, such as a sky actor, refreshes.
  The response reports `constructionRerun`.
- Added: `editor_run_tests` and `editor_instance_start` (CLI `start --display`) take `display`
  (`xvfb` or `xephyr`, mode `visible`, Linux), running the editor on a private X server like
  `editor_start`, so input tests own the pointer while another client holds a grab on the desktop.
- Added: `editor.screenshot` takes a lens on the game/PIE viewport. `fov` and `fovAxis`
  (`horizontal`, `vertical` or `major`) set the field of view. `principalPoint {cx, cy}` moves the
  optical axis off centre with an off-axis projection, with no crop or resample. The lens is
  written into the drawn view's projection, so the camera's aspect-axis constraint cannot change
  it, and the response's `lens` block reports the measured `hfovDeg`, `vfovDeg` and principal
  point. A miss fails with `CAPTURE_CAMERA_NOT_APPLIED`. `ui: false` leaves the game UI and HUD
  out of the shot and restores them after it (`captureMode: "sceneOnlyUiHidden"`).
- Added: `shots[]` on `editor.screenshot` (game/PIE) and `render.capture_open_level`. Each shot
  is one ordinary capture. Its pose is given as `location`/`rotation`, `eye` + `target`, or
  `matrixWorld` + `convention` (`blender` or `ue`). `outputFolder` puts the set in its own folder,
  and `maxShots` uses the shared shot budget. Every shot is attempted, and the response reports
  `shots[]` and `failedCount`.
- Added: `image.contact_sheet` takes `maxCellEdge`, which downscales inputs, and `title`, which
  draws a heading band. A sheet past 8192x8192 pixels is now shrunk to fit instead of refused
  (`fitToCeiling`, per-cell `scale`). `image.compare` takes `resizeBToA`, which resamples B to A's
  size instead of refusing with `IMAGE_SIZE_MISMATCH`, and `overlay {alpha}`, which also writes a
  blend of B over A.
- Added: `landscape.create` imports a heightmap through the Landscape Editor's importer. It takes
  `heightmapPath` (16-bit PNG or `.r16`), `scale`, `rotation`, `layers[{name, maskPath,
  layerInfoPath}]` weight masks bound to existing layer infos, and `alphamapType`. The image picks
  the component layout by exact fit only. A size no layout covers is refused with
  `LANDSCAPE_IMPORT_UNFITTABLE` (with `nearestSizes`). A size that conflicts with the caller's fixed
  fields is refused with `LANDSCAPE_IMPORT_SIZE_MISMATCH` (with `validLayouts`). Heights and layer
  weights are read back in the response.
- Fixed: `landscape.edit` `operation: "set"` with the wrong number of `heightData` samples filled
  the region with `heightData[0]` and reported success. It now refuses with
  `HEIGHT_DATA_SIZE_MISMATCH` and writes nothing. Non-integer or out-of-range samples are refused
  instead of being dropped. Added `heightmapPath` for writing an image into a region.
- Added: `foliage.add_instances` `replace` clears the type's instances in the same transaction, so
  a re-run scatter does not stack. `foliage.add_type` takes `cullDistance`, `collisionProfile` and
  `castShadow`, and reads them back.
- Added: `actor.spawn_batch` takes a per-entry `meshPath` and `tags`, and `replaceFolder`, which
  replaces a folder's contents only after validation passes. The per-call cap rises from 512 to
  5000.
- Added: `asset.check_closure` walks the cooked hard-reference closure of a set of assets. It
  reports `denied`, `outside` and `missing` packages against caller-given roots, and whether each
  input has a cook rule (`cookRuleCovered`).
- Fixed: MGIR decompiled `LandscapeLayerBlend.Layers` with each layer's pin as a reference into the
  source material. The pins are now written only as named pins (`Layer <name>`, `Height <name>`).
  Pin names that contain grammar characters are written quoted, and the parser accepts quoted or
  backtick pin names.
- Added: pwmodel `sweep uv_world=true` writes world-scaled UVs: V is metres of arc length from the
  first path frame and U is metres around the profile. The default keeps the normalised UVs.
- Fixed: `material.compile_mgir` retries a save that was attempted and did not land (up to 3 tries,
  short backoff) before `MGIR_SAVE_FAILED`, and reports `saveAttempts`.
- Added: `sdf` `wall ext=` (a vertical face above a straight bank) and `wall carve=false` (a run with no wall of its
  own; the neighbouring runs' walls meet across it).
- Added: pwmodel `sweep closed=true` sweeps the path as a loop with a welded seam (one watertight
  component, no caps), and works with `uv_world` (V reaches the circumference in metres).
- Fixed: `asset.save` reported `saveState:"failed"` ("NOT durable", `sizeAfter=-1`) for a level
  it had just written, such as a never-saved in-memory duplicate of a map: the presence probe
  stat'ed `.uasset`. It now stats `.umap` for a package that holds a `UWorld`, as an absolute path.
- Fixed: `asset.delete` (and `level.delete`, `animation.cleanup`) left an unloaded level's `.umap`
  on disk with `memoryDiskDivergence` and no holder named, on every retry. When the engine reports
  the delete but keeps the file and the package has left memory, the verb now removes the file
  (`orphanFileRemoved`); it keeps it when the package is loaded, was dirty or source control is on,
  and says why in `orphanFileKeptReason`.
- Fixed: `asset.delete {force: true}` on the current editor world swapped to a new map and dropped
  that world's unsaved changes. A loaded level whose level set is dirty is now refused with
  `UNSAVED_CHANGES` and `dirtyPackages` (also by `level.delete`); `discard: true` deletes anyway.
- Added: `geometry.audit_ride_surface` audits placed static-mesh actors (selected by actors, Outliner
  folder, tag or bounds) as one drivable surface. It reports seams between meshes (step, gap and
  normal kink in cm and degrees, compared in plan at the same point either side where both sides
  are smooth, with a witness point on each mesh; a kink counts only as an isolated kink),
  isolated kinks inside a mesh and bumps or kinks along vertical sections. Rolled edges,
  fillets, bank toes and other designed features (a net turn of `featureTurnDeg` over a short
  stencil) and crease lines are counted, not reported, and a tangent change of radius never fires.
  Findings are ranked by score and clustered. `rideArea` polygons, traced `blocker*` features
  (walls, coping, boxes) and `excludePolylines` (with an optional radius per line) mask what is
  reported. `crispEdges: "report"` turns every crisp edge not on an exclude line into a finding.
  Findings can be drawn on a top-down heat map PNG.
- Added: `geometry.compare_section` cuts the same kind of selection with the vertical plane(s)
  through a plan line and compares the cut with a reference `(s, z)` profile. It returns the cut
  polylines, vertical and normal deviation stats, coverage, holes and an optional plot PNG.
- Changed: the `.pwmodel` horizontal `sections` now use a plane cut and chaining code shared with
  the vertical ride-surface sections (`PwModelAnalysis::CutWithPlane` / `ChainCutSegments`). The
  results do not change.
- Added: pwmodel `curve=[(x, y, z, radius), ...]` on `sweep`, `extrude_along_spline` and
  `array_along_path`: corner points joined by straight runs, each corner rounded by a tangent arc,
  sampled to `chord=` (default 0.5 uu) and `max_angle=` (default 15 degrees) with frames on the
  tangent. `path=` documents compile unchanged.
- Added: pwmodel `array_along_path spacing=` places one copy every N uu of arc length along
  `curve=` or `path=`, with `spacing_mode=start|center|fit`, `ends=false` and `closed=true`, up to
  4096 copies (an explicit frame list stays 1-100).
- Added: the `pinwright` editor Python module. `import pinwright` exposes every registered method
  as `pinwright.<namespace>.<method>(**params)`, built from the live registry, run in-process through
  the dispatcher (`unreal.PinWrightRpcLibrary.call` / `list_methods`). A call made inside
  `python.execute` runs at once instead of queueing behind it; a method that answers later returns a
  `pinwright.Pending` with a `system.job_status` ticket (`poll()`, or `await` on an asyncio loop).
- Added: `toolset.list`, `toolset.describe` and `toolset.call` reach Epic's Unreal MCP toolsets
  (the experimental ToolsetRegistry plugin) through PinWright's own transport, and
  `pinwright_cli.py unreal tools [<name>...]` / `unreal call <tool> '<json>'` wrap them. The registry
  is found by reflection, so PinWright enables none of Epic's plugins and still loads without them;
  without it the verbs fail with `PLUGIN_DISABLED` naming what to enable. With it, each toolset's
  schema is written to `Saved/PinWright/wiki/unreal/<toolset>.md`, and PinWright registers itself in
  the registry as `pinwright.PinWright` (`query` for methods marked read-only, `call`, `methods`).
  The read-only mark is an allowlist in `HandlerRegistration.cpp`, shown as `readOnly` by
  `list_methods`, `Read-only:` on method pages and `readOnlyMethods` in `registry.json`; `query`
  refuses any other method, each new one included, with `NOT_READ_ONLY`. Its calls reach
  `editor.quit`'s in-use guard as client `unreal-mcp`, and other `pinwright` module calls as
  `pinwright-python` (`unreal.PinWrightRpcLibrary.call` takes the id as `client_id`).
- Fixed: a project whose `EngineAssociation` is written `UE_<version>` (the spelling of the
  Install.ini key and the launcher AppName) no longer fails `editor_start`, `editor_build` and
  `editor_run_tests` with `EDITOR_ENGINE_NOT_FOUND`: it resolves to the engine registered as
  `<version>`.

## 1.1.0

- Changed: no namespace is experimental any more; every public namespace is `core` (`pipeline`
  stays `internal`). The wiki's tier legend and Stability lines drop the experimental wording, and
  a stale `experimental` entry in `maturity.json` renders as unclassified.
- Added: `AGENT_INSTALL.md`, one page an AI assistant follows to install PinWright (release tag
  clone or release zip) and connect itself through the bundled stdio proxy; the README's quick
  start leads with a one-line prompt pointing at it.
- Changed: `scripts/gen_product_facts.py` (stdlib Python, runs on Linux and Windows) replaces
  `scripts/gen-product-facts.ps1`, with the same inputs, outputs and flags.
- Fixed: `render.capture_actor_preview` waits for async asset compiles and texture streaming
  before drawing, like the level captures, and reports the `viewport.textureStreaming` block
  (#393).
- Fixed: level captures drain a queued sky light recapture after the compile wait, so the
  renderer's "Sky Light waiting on ... for final capture." text no longer lands in the frame;
  `textureStreaming.skyCapturePending` / `skyCaptureWarning` report one still queued (#499).
- Added: `cleanRender` on the level-viewport capture verbs (`camera.orbit_shots`,
  `camera.frame_actor`, `camera.animation_shots`, `render.capture_open_level`,
  `render.capture_annotated`, the effect capture): draws with the Game show flag and without the
  editor overlays (arrow and trigger components hidden in game, splines, grid, gizmo, selection),
  and restores the viewport's flag set by value (#490).
- Added: `camera.orbit_shots` `outputFolder` writes the set into
  `Saved/Screenshots/CameraOrbit/<outputFolder>/` (#491).
- Fixed: `editor.simulate_input` `key_press` / `key_down` with `target: game` reports a press the
  game processed as delivered when a binding flushed input in the same tick (an input-mode
  switch); `releasedBeforeObservation` says so. It answered `INPUT_FAILED` /
  `player_input_not_processed` (#489).
- Changed: `python.execute` reports a synchronous collect inside a guarded script as one short
  `Info` line instead of a long `Warning` on every asset-loading script (#492).
- Fixed: `EDITOR_EXITED_BEFORE_READY` names the log the launch wrote (found by its open time
  when there is no `-Abslog`, e.g. `<Project>_2.log`) and the crash or last error line in it
  (#314).
- Fixed: `editor_instance_stop` accepts `instance: {}` for the primary editor, as documented; it
  was refused as missing (#500).
- Fixed: an instance started by `editor_instance_start` / CLI `start` with `-UserDir=<dir>` is
  found by `list`, `call` and `stop`: its instance file under `<dir>/Saved/` is read through the
  name record (#486).
- Fixed: `drive.click`, `drive.drag` and `editor.simulate_input` `mouse_click` send a release that
  reports the button up (and a press that reports it down), as a real click does. The release still
  listed the button as held, so a PIE game viewport kept the mouse capture and the next click on a
  widget over it went to the scene (#488).
- Fixed: level-viewport captures (`camera.orbit_shots`, `camera.frame_actor`,
  `render.capture_*`) wait up to 30 s for async asset compiles (a mesh spawned a call earlier was
  missing from the frame) and then register the capture pose with the texture streamer and wait up
  to 10 s for its requests, as the engine's automation screenshots do; they drew low mips in an
  offscreen editor. New `viewport.textureStreaming` block (`assetsCompiling`, `pendingRequests`,
  `compileWaitMs`, `waitMs`, `streamingWarning`) (#393).
- Added: `hideEditorSprites` also clears the "Preview" text that unbuilt stationary/static lights
  stamp into shadows; `viewport.editorSprites` reports `previewShadowsIndicator`,
  `unbuiltLightingObjects` and a `previewShadowsWarning` naming the remedies.
- Docs: `safe-mutation-save` says throwaway actors go in a `/Temp` scratch level, not the startup
  map.
- Fixed: `anim.compile_agir` wires a pose input from a node whose pose output is not named `Pose`,
  such as `LocalToComponentSpace`'s `ComponentPose`; `ComponentPose: %cs` failed with
  `AGIR_INVALID_PIN_REFERENCE` and the link had to be made by hand (#494).
- Fixed: a successful `blueprint.compile` marks the package dirty, so a plain `asset.save` writes
  it. The engine restores the pre-compile dirty flag, so a class change the compile absorbed (a
  parent's new UPROPERTY) was reported `alreadyCurrent` and stayed unsaved until `force: true`
  (#495).
- Fixed: a streamed `call` whose editor exits or crashes mid-call now returns `EDITOR_NOT_RUNNING`
  with the crash evidence (reason, frame, log) instead of "stream ended early ... may still be
  running, poll system.job_status"; an editor stuck in its crash handler is recognised by the crash
  block in its log (#452, #322).
- Changed: `slot_wait` on `editor_start` / `editor_run_tests`, now also accepted by
  `editor_instance_start`, waits out `LAUNCH_MEMORY_LOW` and `EDITOR_LIMIT_REACHED` as well,
  re-checking every 10 s within the same budget (#487).
- Fixed: `property.set` / `widget.set` store `INVTEXT("x")` as culture-invariant text that replaces
  any existing namespace/key and reads back as `INVTEXT("x")`; it was refused on text with no
  identity and silently re-keyed otherwise. The BPIR decompiler emits `INVTEXT` for an invariant pin
  default (#484).
- Fixed: Windows `os_input` key events mark arrows, Home, End, PageUp, PageDown, Insert and Delete
  `KEYEVENTF_EXTENDEDKEY`; they were sent as their numpad twins (#485).
- Changed: `asset.dependencies` no longer emits the legacy `dependencies` / `dependencyCount` keys.
  **Breaking change:** they repeated the inbound referencers under the name every other verb uses
  for the outbound direction, so callers read "who references this" as "what this references"
  (#381). Read `referencers` / `referencerCount`; for outbound dependencies use
  `asset.get_dependencies`, or `asset.references` for both directions.
- Fixed: `blueprint.graph.find_orphaned_nodes`, `delete_orphaned_nodes` and `blueprint.compile`'s
  `orphanedNodes` now include unconsumed pure K2 nodes (e.g. an unwired `integer > integer`);
  documentation nodes, anim states and other non-K2 nodes are never swept. BPIR still emits them as
  statements without a warning, and edit-time `cleanupNewOrphans` still keeps them. (#443)
- Fixed: `blueprint.graph.find_nodes` matches node titles with their whitespace removed too, so
  `PrintString` finds "Print String" (#449). New `matchMode:"phrase"` matches the whole query,
  whitespace-insensitive, inside one field instead of as separate terms across fields; the wiki now
  documents how the query is split into terms (#121).
- Added: `spatial.ground_actors` / `spatial.ground_instances` / `spatial.verify_grounding` emit a
  batch-level `provenanceSummary` (`totalSupportedColumns`, `triangleColumns`,
  `instancedScatterColumns`, `byComponentClass[]`) at every `detail` level: in `seat` for the two
  seat verbs, top-level for verify_grounding. A clean batch now says which surface answered without
  needing `detail: "all"` rows (#128).
- Fixed: `niagara.graph.create_node`: `payload.inputType` on a `NiagaraNodeInput` is now applied. It
  types the input variable and its `Input` pin, which reads back as `niagaraType` in the response
  and as the pin's `type.subCategoryObject` in `niagara.graph.get`. An unrecognized spelling is
  refused with `INVALID_PARAMETER_TYPE` and the accepted spellings. Previously the field was
  accepted and ignored, leaving the input untyped (#145).
- Added: `system.console.search` rows for variables carry `setBy`, the engine priority the current
  value is held at (`Constructor`/`Scalability`/`Console`/…), projectable via `fields`/`namesOnly`
  (#241). New `names: [string]` param does an exact, case-insensitive batch read, one row per name
  in order with `found: false` for misses; `query` is now optional and exactly one of
  `query`/`names` is required (#240).
- Fixed: `actor.spawn` / `actor.spawn_from_blueprint`: a class with no root component (bare `Actor`,
  `Info` subclasses, rootless Blueprints) used to drop `location`/`rotation`/`scale` silently and
  land at the origin. Passing any of them for such a class now refuses with `ROOT_MISSING` and the
  just-spawned actor is destroyed; without them it spawns as before. Both verbs now echo the
  achieved `transform: {location, rotation, scale}` (the `actor.get_transform` array shape). (#288)
- Fixed: `material.authoring.add_landscape_layer` no longer creates a non-blended layer when
  `noWeightBlend` is omitted; the default is now `FinalWeightBlending`, matching the paint verb's
  auto-created layers. New `blendMethod` param (`FinalWeightBlending` | `PremultipliedAlphaBlending`
  (UE 5.7+) | `None`) with `noWeightBlend` kept as its legacy alias (conflicting values →
  `INVALID_ARGUMENT`). The response echoes `blendMethod` read back from the asset (#289).
- Fixed: `misc.set_camera_fov` and `misc.create_camera` on a CineCamera now set the focal length
  (converted from the FOV through the filmback) instead of the derived `FieldOfView`, which
  `RecalcDerivedData` overwrote on load. An FOV outside the lens's focal range is refused with
  `DERIVED_PROPERTY` naming the range; a refused `create_camera` spawns nothing, and `create_camera`
  with `cine` and no `fov` reports the lens's FOV. The response `fov` (plus `focalLength` on cine)
  is read back from the component (#305).
- Tests: `PinWright.AGIR.PinBindings.PropertyBindingRoundTrip` builds its own skeleton instead of
  borrowing a host Mannequin AnimBP, so the property-bound refusal of #364 runs on every host; the
  linked-pin refusal test also asserts the error names the pin (#364).
- Docs: `blueprint.scs.get` documents that per-node properties are diff-only against the parent
  template or component CDO and routes confirmation to `property.get` `includeDefault` (#184). The
  spline and geometry array pages cross-link `geometry.duplicate_along_spline` for separate actors
  along a spline, and its page states the DynamicMeshActor source requirement (#117).
- Added: `system.run_tests` in-process results include `logPath` (the editor log), and each failed
  test in `testResults[]` lists its first 3 error messages in `errors[]` with `errorsTruncated`.
  Only the first 20 failed tests list errors; `failedErrorsTruncated` is set when more failed
  (#375).
- Fixed: `render.capture_actor_preview` frames (and reports bounds for) only the primitives it
  draws: visible, not hidden in game, not excluded from editor focus. Hidden helper components such
  as camera frustums, billboards and arrows no longer shrink the subject to a speck (#391).
- Docs: `python.execute`: `print()` output arrives in `log` as `Info` entries (with
  `unreal.log_warning`/`log_error` as `Warning`/`Error`), in every mode and with or without PIE, not
  in `result` (#462).
- Fixed: captures through a Level Editor viewport (`render.capture_open_level`,
  `render.capture_annotated`, …) now refuse with `PIE_ACTIVE` while PIE plays inside that viewport
  without an eject, instead of returning the game camera's frame as the requested pose (#414).
- Fixed: stdio proxy: a proxy-local tool call (`editor_start`, `editor_restart`, `editor_run_tests`,
  ...) that carries `params._meta.progressToken` now gets a `notifications/progress` heartbeat every
  15 s while it runs, so a long `slot_wait`, `wait: ready` or `wait: exit` no longer trips the MCP
  client's idle timeout (#395). Calls without a token, and the CLI, are unchanged.
- Added: `widget.export_xml` takes `filePath` (plus `overwrite`) to write the markup to a
  project-relative file instead of returning it inline. `widget.import_xml` takes `filePath` as an
  alternative to `xml`: exactly one of the two, both or neither is `INVALID_ARGUMENT`, and a path
  outside the project is `SECURITY_VIOLATION`. Together they copy a widget subtree between Widget
  Blueprints without passing the markup through the call (#454).
- Fixed: `widget.remove_animation_binding` with `widgetName` now removes every binding of that
  widget: each `AnimationBindings` entry, stale ones included, plus each possessable named after it.
  It also drops the removed GUIDs from MovieScene folders, nested ones included, so loading no
  longer warns and no re-save is needed. The removal is one undoable transaction.
  `remainingBindings` now counts what `widget.get_animation_info` lists; new fields are
  `removedBindingGuids`, `removedFolderReferences` and `remainingForWidget`. An unknown
  `bindingGuid` returns `BINDING_NOT_FOUND`. `widget.remove_widget` also removes the animation
  bindings of the removed widget and its descendants, reported as `cascadedAnimationBindingsRemoved`
  `widget.import_xml` in `replace` mode does the same for every replaced widget the markup drops or
  renames (a widget re-created under the same name keeps its bindings) and reports
  `cascadedAnimationBindingsRemoved`. Replaced widgets the markup drops are moved out of the widget
  tree, so the structural recompile after a replace no longer raises "Widget [X] was added but did
  not get a GUID" (#468).
- Fixed: `asset.list` returns its empty-result `diagnostics` whenever a `filter.class` or
  `filter.tag` matched nothing, even next to a non-empty `folders` array; it used to explain only a
  page with no subfolders either. With a class filter the diagnostics also carry `classResolved`
  and, when resolved, `resolvedClassPath` (the registry spelling the rows were compared against)
  (#95).
- Added: `pinwright_cli.py` and the MCP proxy have full parity on one implementation in
  `mcp_proxy.py`. `pinwright_cli.py tools` lists every proxy tool with its schema, and
  `pinwright_cli.py tool <name> '<json>'` runs any of them (`editor_start`, `editor_restart`,
  `editor_build`, `editor_build_status`, `editor_run_tests`, `editor_test_status`, `editor_list`,
  ...) through the same `Proxy.handle` path, guards and error codes as MCP; exit 0 ok, 1 refused, 2
  usage. CLI `call` without a selector takes the same gateway path as MCP `call` (including
  `lastSession` crash evidence); behaviour change: with no editor running it now exits 1 with
  `EDITOR_NOT_RUNNING`, as MCP does.
- Added: MCP reaches extra instances. `call` takes an optional `instance` (`{pid}` | `{name}` |
  `{port}`) to drive a second editor or a `-game` process with its own token, and new proxy tools
  `editor_instance_list`, `editor_instance_start` (an extra editor or `game: true` on its own port,
  named; `INSTANCE_IN_USE`) and `editor_instance_stop` (`editor.quit` with save/discard/force, never
  kills) replace CLI-only logic. The CLI's `list` / `call --name` / `start` / `stop` are front ends
  for these.
- Added: `editor.close_window` closes one top-level editor window (Message Log, a dialog, a floating
  tab) by the shared window selector, which is required here. It refuses the main editor frame and
  game/PIE viewport windows (`WINDOW_CLOSE_REFUSED`) and checks that the window is gone
  (`WINDOW_NOT_CLOSED` otherwise). `drive.click`'s `TARGET_OCCLUDED` recovery now names the exact
  `editor.close_window` call instead of "close it", and the `editor.set_window_state` decline
  warning also covers displays with no window manager (#466).
- Added: `drive.type` and `drive.key` take `os_input: true`: real key events (XTEST on Linux/X11,
  SendInput on Windows) under the os_input display lock. Before every key press the call checks that
  this editor holds the keyboard focus (X input focus on a window with this editor's `_NET_WM_PID`
  and no foreign keyboard grab; Windows: the foreground window), and otherwise refuses with
  `TARGET_NOT_FOCUSED` (`focus_window_id` / `focus_pid` / `typed` / `not_typed` / `recovery`).
  Pressed keys are always released. Keyboard calls skip the pointer-grab check and never move the
  pointer. On X11 each character or key is pressed in whichever XKB group carries it; the group is
  locked for the key and the user's group and Caps Lock are restored, without changing the keymap,
  so Cyrillic types under a Latin layout and ctrl+A selects all under a Cyrillic one; text with a
  character on no group is refused `INVALID_ARGUMENT` (`untypable`). Windows types text as
  `KEYEVENTF_UNICODE` and keys as virtual keys. Web `drive.type` / `drive.key` refuse `os_input`
  like the other web action verbs (#460).
- Fixed: `render.capture_actor_preview` / `render.capture_mesh` exposure pins did nothing: the scene
  capture had no view state, so the renderer skipped eye adaptation and tonemapped at a constant
  gain of 1.0, and pinned EV -1 and EV 6 frames were byte-identical while reporting `pinned: true`.
  A pinned shot now renders with a fresh view state, so repeats stay bit-exact. `pinned` is checked
  after the render and reports `false` with `pinWarning` when there is no view state, the
  EyeAdaptation flag is off, or `r.EyeAdaptation.MethodOverride` replaces Manual;
  `render.capture_ortho_tiles` applies the same renderer check, and `pinWarning` names each cause's
  own remedy instead of always advising view mode 'Lit' (#424).
- Fixed: `blueprint.graph.delete_node` with `cleanupNewOrphans` (and the same cleanup in
  `replace_node`, `blueprint.remove_event`, `widget.remove_widget`) deleted a whole downstream exec
  chain and feeders still wired to kept nodes. Nodes with exec pins are never deleted now, only
  reported in `newOrphanedNodes`, and a pure node is deleted only when every node it feeds is
  deleted too (#420, #442).
- Fixed: `blueprint.scs.set_transform` and `blueprint.scs.set_property` (local and
  inherited-override) left placed instances on the old default, which reinstancing then kept as if
  it were an authored override. They now propagate the new template default before compiling with
  the editor's rule (an instance still at the old default takes the new value, an overridden one
  keeps its own) and report `instancesUpdated` (#423).
- Fixed: a BPIR replace-mode compile naming both `key_pressed` and `key_released` for an InputKey
  node with both pins wired left the bare old node, which still bound the key and consumed input
  while not appearing in the decompiled BPIR. It is now removed (#13).
- Fixed: `drive.observe` (and the editor-chrome walk) omitted icon-only, non-focusable CommonUI
  buttons; `SCommonButton` is now interactable (#455).
- Fixed: a drive condition with an unrecognized `count_op` (`drive.wait_for`, `drive.expect`, web
  variants, an action verb's `wait_for`) silently compared with `eq`; it is now refused with
  `CONDITION_INVALID` listing the accepted ops (#24).
- Changed: `editor.screenshot` and `ui.screenshot` take the `world` selector of
  `editor.console_command` / `ui.*` (`server`, `client`, `client:N`, `pie:N`) and capture that PIE
  instance's own game viewport instead of whichever instance ticked or was clicked last. Behaviour
  change: with several PIE worlds and no `world`, both refuse with `TARGET_AMBIGUOUS`; with no PIE
  or one PIE world, omitting `world` behaves as before. `world: "editor"` or a malformed selector is
  `INVALID_ARGUMENT`, an unmatched one `WORLD_NOT_FOUND`, a named instance with no game viewport
  `NO_VIEWPORT`; successes echo `pieInstance` and `kind`, and `world` names the world captured. On
  these verbs and every `ui.*` verb, `expectWorld` is checked against the world `world` selects
  (#385).
- Fixed: the runtime `audio.*` play, mix and fade verbs always acted on the editor world, so during
  PIE they reported success for a sound nobody heard. They take an optional `world` (`auto` by
  default: PIE while it runs, else the editor world; or `editor` / `pie`) and echo `world` and
  `worldPath`; an unknown value is `INVALID_ARGUMENT` and a missing world `NO_WORLD`. The
  `play_sound_at_location` description no longer claims it spawns an AudioComponent (#7).
- Fixed: `audio.list_active_sounds` reported `startWorldTimeSeconds` as the current time on every
  call while the engine was not advancing playback (editor world without realtime audio, paused
  PIE). Those rows now omit it, and a top-level `playbackTimeAdvancing` says when
  `playbackTimeSeconds` is frozen (#47).
- Fixed: a streamed job that failed ended with "[JOB_FAILED] failed" and nothing else. Behaviour
  change for every streamed job: a failure now ends with the job's own registered code (e.g.
  "[TESTS_FAILED] ..."), or `JOB_FAILED` with the job's error text in the message when it is not a
  registered job code, and carries the job's result as the error payload; every streamed terminal
  reply carries `ticket_id`. Newly registered codes: `CANCELLED`, `FRAME_TIME_NOT_MEASURED`,
  `JOB_CANCELLED`, `JOB_FAILED`, `LEVEL_GONE`, `NAV_SYSTEM_GONE`, `NO_NAV_SYSTEM` (#459).
- Fixed: `system.run_tests` with a filter (or no selector) returned only `{has_errors}`, so "0
  matched" read like "all passed". The filter now resolves to test names through the engine's own
  matcher with the `Automation RunTests` grammar (`+`, `^`/`$`, `StartsWith:`, `Group:`), and every
  in-process run returns `resolvedTests`, `missingTests`, `succeeded`/`failed`/`skipped`/`notRun`
  and `testResults[] {name, state}`; no match fails with `NO_TESTS_MATCHED`. Behaviour change: a
  filter of only `+`/spaces, or a `Group:` naming no configured group, is refused with
  `INVALID_PARAMS`, and the started payload no longer has a `command` field (#459).
- Fixed: a fresh `eqs.create` reported `saved: true` for an asset that was only marked dirty, and
  `eqs.add_generator`, `add_test`, `set_test_filter` and `set_test_scoring` echoed `save` as
  `saved`. Create now returns the measured mark-dirty report (`saveRequested`, `markedForSave`,
  `saved`, `pendingFlush`); the edit verbs write the package and report the measured
  `saved`/`saveState`/`saveDetail`, or `SAVE_FAILED` (#32).
- Fixed: `foliage.paint` hardcoded instance scale 1 and Z offset 0. Both now come from the foliage
  type, drawn as engine painting draws them (`GetRandomScale` over ScaleX/Y/Z, ZOffset along the
  instance's up axis after placement and alignment); the response echoes the type's `scale` and
  `zOffset` ranges and `placed[]` the per-instance values (#37).
- Fixed: `sequencer.set_properties` rounded and clamped `frameRate` to 1..960 with success. It now
  uses `sequencer.set_display_rate`'s strict parse (integer, `"30fps"`, `"num/den"`): fractional,
  zero, negative or malformed rates are `INVALID_ARGUMENT` before any write, and NTSC rationals such
  as `"24000/1001"` are stored exactly (#71).
- Fixed: `asset.dump` rewrote a committed CRLF sidecar as LF, so every re-dump on Linux showed
  whole-file diffs. An existing text sidecar whose first line ends in CRLF is now compared and
  written as CRLF; new files stay LF and binary sidecars are never converted (#417).
- Changed: `texture.create_noise_texture` and `texture.create_gradient_texture` create linear
  textures (sRGB off), with or without `hdr`, because noise and gradients are data, not colour. Use
  `texture.set_srgb` for a colour gradient; other creators are unchanged (#208).
- Fixed: `asset.fixup_redirectors` and `asset.bulk_delete` reported `redirectorsDeleted` (and
  `redirectorsFixed`) twice the real count ("Fixed 16 of 8 redirectors"), because the engine's
  delete count includes each redirector's package. The count is now the redirectors actually removed
  (#34).
- Fixed: release packaging failed once PinWrightRecorder became a Runtime module: `package-fab.ps1`
  (and so `package-prebuilt.ps1`) no longer requires it to be an Editor module, checks instead that
  every module the descriptor declares ships its `Source/<Name>/<Name>.Build.cs`, and
  `release-manifest.json` stages `Source/PinWrightRuntime` (#475).
- Added: `editor.simulate_input` `type: "key_press"` (alias `keypress`) taps a key in one call.
  The game route delivers the down edge, then the up edge once the down was observed by the
  selected `UPlayerInput`, so the key is held for one observed tick and a game's held-key repeat
  never starts (separate `key_down` / `key_up` calls hold it for a full round trip). Success needs
  both edges delivered; the response is the down edge's when it failed, else the up edge's. An
  undelivered down is still released. The editor route sends both edges to the focused widget.
- Added: PinWright drives `-game` processes and packaged Development builds, and several
  processes of one project at once. The transport, dispatcher and every method that works
  without the editor moved to the new `PinWrightRuntime` module (`Runtime`, built for Debug,
  DebugGame and Development, never Shipping); editor-only methods stay in `PinWright`. A game
  serves only when launched with `-PinWright` (ephemeral port) or `-PinWrightPort=<N|0>`, on
  `127.0.0.1` only. `-PinWrightPort` also starts a second editor that leaves the primary editor's
  `gateway-port` alone. Every serving process writes `Saved/PinWright/instances/<pid>.json`
  (`pid`, `port`, its own `token`, `kind`, `project`, `startTime`, `reason`, `map`, `engine`;
  user-only permissions; removed on clean shutdown). The bundled CLI
  `Content/Python/pinwright_cli.py` (`list`, `call`, `start`, `stop`) finds and drives every
  instance through those files, including a process launched with `-SaveToUserDir`, whose file
  is under UE's user-dir `Saved/` (`<UserSettingsDir>/<ProjectName>/Saved/`, matched by its
  `project`). Method pages carry `Runtime: true|false` and `registry.json` a `runtime` flag per
  method; in a game an editor-only method returns `UNKNOWN_ACTION`. Behaviour
  change: handler and header locations moved (include paths are unchanged), and code linking
  `PINWRIGHT_API` symbols that moved now links `PINWRIGHTRUNTIME_API` ones. Guide:
  `call("game-mode")`, `call("cli")`.
- Fixed: an `os_input` action (`drive.click`, `hover`, `drag`; Linux/X11) into a window that SDL
  had left in relative mouse mode refused with `POINTER_GRABBED {held_by_this_editor:true}`, even
  when the pointer was free before the call. SDL3 keeps relative mode per window and grabs the
  pointer whenever that window is focused, and the engine can turn its high-precision mouse off
  without telling SDL (`FLinuxApplication::SetHighPrecisionMouseMode(false, nullptr)`), so the
  click's own activation of the target (for example the level editor window during in-viewport
  PIE) made the grab, and Shift+F1 did not release it. When the focused window has SDL relative
  mode while the engine reports no high-precision mouse, the grab check now clears that mode and
  goes on. Behaviour change: such a window stops grabbing the pointer (SDL may warp the pointer
  back to its tracked position as it leaves relative mode). The clear is reported as
  `cleared_stale_relative_mode {title, window_id}`, next to `input_path` on success and in the
  error details when the call is refused afterwards; the field is absent when nothing was cleared.
- Added: `POINTER_GRABBED` held by this editor carries `grab_window` (`title`, `window_id`, `world`
  `pie:N` or null, `sdl_relative_mode`, `engine_high_precision`) and names that window in the
  message and recovery. `drive.input_state` adds `os_grab.grab_window` and `pie_viewports`, the
  capture state of every PIE instance's viewport with its window title and X window id.
- Fixed: on Linux a capped supervisor run (`editor_start`/`editor_restart` offscreen or headless,
  `editor_run_tests`, `editor_build`) now runs at nice 10 for `BelowNormal` (19 for `Idle`) as an
  absolute level. It added that to the caller's nice before, so an MCP client already at nice 5
  ran the editor at 15. A caller niced past the target keeps its own level.
- Fixed: an `os_input` press (`drive.click`, `drag`; Linux/X11) on a target whose window was not
  the active one, or had only just become it, reported success while the button got a press and
  a release but no click. Before a press of a target with an X window the call now:
  1. refuses with `POINTER_GRABBED` at once while another X client holds the pointer;
  2. waits (up to about 1 s, and at least 5 frames) until X has the target on top at the point and
     it is active: SDL holds keyboard focus on it and, when a window manager reports an active
     window, that is the target's window or, for a menu, dropdown or toast (never active
     itself), its parent. Without a window manager (a bare Xvfb / Xephyr) SDL focus alone decides,
     and the press gives that window the X input focus itself (`XSetInputFocus`, as SDL does
     there) when the focus is None, PointerRoot or already this editor's. While this
     editor is the focused application it activates that window itself (pager-style
     `_NET_ACTIVE_WINDOW`); otherwise it fails with `INPUT_FAILED` (`target_window_id`,
     `active_window_id`, `sdl_focus`, `recovery`), nothing pressed;
  3. moves the real pointer onto the target and waits (up to about 1 s more) until the editor
     reports the pointer inside the target's window, then 3 more frames; else `INPUT_FAILED`
     ("did not report it inside"), nothing pressed;
  4. presses. `drive.click` also refuses with `INPUT_FAILED`, unpressed, when the active window
     changed during the motion.
  Behaviour change: a click into another window of this editor moves focus there before the
  press, and a press costs a few frames (about 2 s at worst before a refusal). `drive.hover`
  with `os_input` gets steps 1 and 3 only: hovering needs no focus and activates nothing.
- Changed: a game or editor-chrome pointer action (`drive.click`, `hover`, `scroll`, `drag`,
  `type`/`key` with a handle) whose target is covered by a PIE game-viewport window of this
  editor (multi-instance PIE overlaps its client windows by default; during in-viewport PIE the
  level editor window counts too) now raises the target's own window first and proceeds, instead
  of refusing with `TARGET_OCCLUDED`. Behaviour change: the window stacking changes, and on the
  Slate path the target's window is also activated in Slate, as a user's click into it would: the
  previous PIE client loses focus (audio focus dropped, pressed keys flushed where the input settings ask for it), pointer capture is
  released and open menus close. That native raise does not activate, so where the window manager
  declines raises from an unfocused editor the Slate path still refuses with `TARGET_OCCLUDED`,
  after a 1 s route wait (0.3 s without a raise) and with `raise_attempted: true`. With `os_input:true` (`drive.click`, `hover`, `drag`; Linux/X11)
  the raise is an `XRaiseWindow`, plus a pager-style activation of the target only while this
  editor is already the focused application, and the press waits until X has the target on top
  and active and then 3 more frames (a press into a raised but inactive window, or one pumped
  with the focus change, clicked nothing; `INPUT_FAILED` when it never becomes active). Every press of a target with an X
  window now also needs X to route the target point through that window: a window of this
  editor that X stacks over it is found by X window id even when Slate's order disagrees. A PIE
  one is raised over (the plain raise repeated every 0.25 s, since the editor itself can put the
  level editor window back, and refused at once with `TARGET_OCCLUDED` naming it if another
  process's window comes up there) and the press waits up to about 1 s for X to restack; any other is refused
  by name. When X does not restack in time, the `TARGET_OCCLUDED` refusal carries
  `raise_attempted: true` and `target_window_id`, and says to focus the editor once (click it,
  or `xdotool windowactivate <target_window_id>`; no PinWright verb focuses a window) or move the
  PIE windows apart. Both waits
  now answer `TARGET_CHANGED` when the target widget goes away (a PIE stopped mid-wait). An
  `os_input` click is also refused with `INPUT_FAILED`, unpressed, when the top-level X window at
  the target changed during the motion (a window of this editor mapped or raised over it). Still
  refused as before: other occluders (a Message Log, a toast), and a PIE-window occluder for
  `os_input` where the target has no X window (Windows, Wayland, an offscreen editor) and in
  `drive.os_gesture`.
- Added: an `os_input` `POINTER_GRABBED` refusal (`drive.click`, `hover`, `drag`, `os_gesture`)
  whose grab this editor's SDL does not hold now names the holder: payload `holder_pid` and
  `holder_cmdline` (`null` when unreadable), read from the Xorg log after PinWright presses
  `XF86LogGrabInfo`, and a hint in the message (a `gnome-shell` holder is a system-modal
  keyring/polkit prompt, the overview or a shell menu: dismiss it; a peer `UnrealEditor` is
  released by its owner with Shift+F1 or by stopping PIE), or why it could not be named. A dump
  can add up to 1 s and appends the X server's grab list to its log, so one is taken at most
  every 30 s; refusals inside that window reuse its result, and `holder_dump_age_s` gives its age.
- Changed: a game, editor-chrome or web `drive.*` action (`drive.click`, `type`, `key`, `scroll`,
  `drag`, `hover`) whose UI changed but was still moving when `settle_budget_ms` ran out now
  reports the new outcome `changed_unsettled` (`changed:true`, `settled:false`, with a `hint`)
  instead of `timeout`. It states only that the UI changed after the input: background churn
  counts too, so confirm the expected end state with `drive.wait_for`/`drive.expect` before
  repeating the action. `timeout` now only means a `wait_for` condition was not met within
  `timeout_ms`. A change first seen as the budget runs out also gets `stable_ticks` more ticks to
  hold still, so a frame hitch (a HUD swap in a multi-instance PIE) no longer cuts the settle
  short; that wait gives up at the first frame at or after twice `settle_budget_ms`.
- Fixed: transform sections created by `sequencer.add_transform_track`, `sequence.add_keyframe`,
  `sequencer.add_keyframes`, `sequencer.add_section` and `sequencer.add_camera_rig_rail` /
  `add_camera_rig_crane` no longer keep the engine's constructor channel defaults (location 0,
  rotation 0, scale 1). Those defaults made every unkeyed channel evaluate, so a binding keyed
  on rotation only snapped its object to the world origin at scale 1 on playback. A new section
  now drives only the channels that get keys; the bound object keeps its own value on the rest.
  Sections that already exist are not changed. Behaviour change: a track keyed on some channels
  no longer forces the others to 0 / 1.
- Added: `sequencer.set_transform_mask` sets which channels the transform sections of a binding's
  Transform track drive (`channels`: `Location` / `Rotation` / `Scale` groups or single channels
  such as `Rotation.Z`), in one undo step, returning each section's previous and new mask. Use it
  to author a partial (e.g. rotation-only) track or to unpin unkeyed channels of an existing
  section that still carry defaults.
- Added: every 3D transform section in `sequencer.list_sections`, `sequencer.list_tracks`,
  `sequencer.add_transform_track` and the `level_sequence.json` dump (aspect version 4) carries
  `transformMask`, `channelDefaults` (only channels that hold a default) and `evaluatedChannels`
  (the channels playback drives). `sequencer.get_binding_transform` reports
  `unanimatedChannels`, whose values in the result are placeholders (0), and refuses with
  `NO_TRANSFORM_SECTION` when the track drives no channel.
- Changed: `asset.dump_folder` and level `asset.dump` jobs no longer load a package that is not
  in memory inside one synchronous call. They load it with `LoadPackageAsync`, pump the loader for
  about 50 ms per tick (one load step cannot be split, so a single heavy step can run longer), and
  publish `currentPhase: "loading"` meanwhile, so the editor, progress, `system.job_status` and
  Cancel stay live during a heavy load. New skip code `ASSET_LOAD_TIMEOUT`: a load that has not
  finished after 120 seconds of loading (time spent pumping it, not wall time; or after 1200
  seconds on the wall clock, which still ends a load while async loading is suspended) is skipped, writing
  nothing and keeping any prior dump, and counted in the new `loadTimeoutCount`. New folder-result
  field `slowAssets[]` (`assetPath`, `elapsedSeconds`, `phase` = `loading` | `building` |
  `writing`, `phaseSeconds`) lists every synchronous call that held the editor for 5 seconds or
  more: an asset's longest load pump (`phase: "loading"`) and its dump call are listed separately.
  The property/sidecar build and the write are still one synchronous call per asset.
- Changed: `asset.dump` now refuses a package listed in `<dump root>/dump-stalled.txt` with
  `ASSET_DUMP_STALLED` (delete the line to retry), and a non-level `asset.dump` now journals its
  own call in `.dump-inflight.tmp`, so a freeze inside it is listed for later dumps too.
- Fixed: a completed `asset.dump_folder` sweep no longer leaves the packages it loaded since its
  last release step resident. It finalized in the tick that dumped its last asset, so the `final`
  release step never ran; it now runs before the job completes, which adds that step's compilation
  drain and collect (at most 60 s) to the end of every sweep that loaded anything.
- Fixed: `python.execute`'s synchronous-collection warning no longer claims the engine's pre-GC
  hook skipped its Python gc pass when the script itself called `gc.enable()`. That undoes the
  collector suspension for the rest of the script, so the warning now says the pass may have run
  inside the live script.
- Fixed: `render.capture_mesh` now waits for Nanite pages. Its first-shot redraw ran inside one
  engine frame, and the engine installs streamed Nanite pages only when the render-thread frame
  number changes, so a cold Nanite mesh could draw its coarse root clusters twice and report
  `frameSettled: true`. For a Static Mesh that draws through Nanite, every shot is now redrawn
  across advanced frame numbers until 8 consecutive frames agree (at most 120 per shot). The whole
  call shares one pump budget: 64M extra rendered pixels, at least 16 and at most 240 frames. New
  field: `readiness.naniteResidency` (and `shots[i].naniteResidency`) with `waited`, and either
  `reason` or `pumpedFrames` / `changedAcrossFrames` / `settled` / `budgetExhausted` /
  `changedPixelFraction`. A shot that stops unsettled gets a `frameWarning`, and multi-shot calls
  list such shots in `naniteUnsettledShots` with a top-level `frameWarning`. Shot 0's Nanite and
  in-tick settle warnings are now joined instead of the second replacing the first. Nanite meshes
  now take longer to capture: at least 8 extra draws per shot. Each pumped frame also advances the
  engine frame counter (`GFrameCounter`), so recorder and `drive.*` frame stamps jump by
  `pumpedFrames` across such a call.
- Changed: `spatial.ground_instances` (and `foliage.paint`'s ground projection, which uses the same
  solve) now seats each instance against a plane at the mesh's lowest LOD0 vertex under the
  instance's transform, not the floor of its world AABB. That floor is re-fitted around the rotated
  mesh box, so for a pitched or rolled mesh that does not fill its box's corners it sat below the
  mesh by a different amount on every instance, and `seatPercentile: 0` lifted tilted rocks that
  were already resting on the ground. Behaviour change: each row's `contact.undersideModel` and the
  `seat.undersideModel` echo read `lowest_vertex` (was `bounds_plane`), and proposed and applied
  moves change for every tilted instance. A mesh with no CPU-resident LOD0 positions keeps the AABB
  floor and its row carries `contact.boundsPlaneFallback: true`. Nanite meshes are measured on their
  fallback mesh.
- Fixed: `sequence.add_keyframe` and `sequencer.add_keyframes` no longer write part of a transform
  key and report success. Inside a `Transform` value, an unknown key such as a misspelt `rotaton`
  group or a `w` component used to be dropped while the other groups wrote. A non-number component,
  or an array that is not exactly three numbers, was dropped the same way. The whole call is now
  refused, naming the bad key and the expected shape: `UNSUPPORTED_PROPERTY` for
  `sequence.add_keyframe`, and `INVALID_ARGUMENT` with the key index for `sequencer.add_keyframes`.
  Each `Transform` group now also accepts the flat forms the `Location` / `Rotation` / `Scale`
  properties take: `rotation:{x,y,z}` (x = roll, y = pitch, z = yaw) and `location:[a,b,c]`. A
  refused `sequence.add_keyframe` call no longer leaves an empty Transform track on the binding,
  because the value is now checked before the track is created. Behaviour change: a flat value
  carrying an extra key, or a one- or two-element array, used to key the axes it could read and
  is now refused.
- Added: `minSupportedColumns` on `spatial.ground_actors`, `spatial.verify_grounding` and
  `spatial.ground_instances`, an absolute count of footprint columns that must find ground.
  `minCoverage` is a ratio over the columns the object's geometry answered, so a footprint that
  collapsed to one column read `coverage: 1` and passed a single-point rest. Behaviour change: the
  default is `2` (`1` at `samples: 1`), so such a rest now fails `INSUFFICIENT_GROUND_CONTACT`,
  and the seat verbs refuse it before moving (`status: "partial_ground_coverage"`). Pass `1` for
  the old verdict. `spatial.verify_grounding` echoes it in `criteria`.
- Changed: on the grounding verbs, an actor whose footprint has a landscape height above the probe
  start (buried below the terrain by more than `surface.probeLift`, default 500 cm) now fails
  `GROUND_ABOVE_PROBE_START` instead of `GROUND_NOT_FOUND`; the seat status stays
  `no_ground_found`. Behaviour change for callers that branch on `GROUND_NOT_FOUND`. The message
  gives the landscape height, the probe start and the lift needed.
- Added: the grounding verbs (`spatial.ground_actors`, `spatial.verify_grounding`,
  `spatial.ground_instances`) now name the box they measured. Each row's `contact` carries
  `undersideZCm` and `groundZCm`, the absolute world Z of the two terms `maxGapCm` is the
  difference of, and `footprintCentreCm`, the world-bounds centre the sample grid is centred on
  (not the pivot). `spatial.ground_instances` rows also carry `boundsRotationInflationCm`: how far
  the instance's pitch and roll moved its underside plane down from where the same mesh sits
  upright (`0` for a tilted sphere, positive for a box tipped onto a corner, negative when the tilt
  raised it). `samples: 1` now adds a `warnings[]` entry,
  because at one column coverage, contactPoints and the gap terms are fixed by the parameter.
  Behaviour change: `undersideReliefCm` is omitted under the `bounds_plane` model or its
  `boundsPlaneFallback` (always, on
  `spatial.ground_instances`) and when fewer than two columns found ground, and `groundSpreadCm`
  is omitted below two such columns. Both used to read `0`, which looked like a measured flat
  underside or flat ground.
- Added: `texture.set_srgb` sets a texture's sRGB flag (required `srgb`, any `UTexture`) through the
  engine's edit path and returns the stored `srgb`. Turning sRGB off for masks and noise used to need
  a raw `property.set SRGB`. `srgb: true` on a texture whose compression (`TC_Masks`, `TC_Normalmap`,
  `TC_Alpha`, HDR) or `ColorLookupTable` group keeps sRGB off is refused with `DERIVED_PROPERTY`
  before anything is written, naming every setting that forces it.
- Fixed: `texture.set_compression_settings` and `texture.set_texture_group` now refuse an unknown
  name with `INVALID_ARGUMENT` listing the valid ones. They used to store `TC_Default` /
  `TEXTUREGROUP_World` for any name outside a short table and report the requested name as set, and
  `set_texture_group` matched by substring (`TEXTUREGROUP_CharacterNormalMap` became `Character`).
  Every entry the texture editor offers is now accepted by exact name, in any case, prefix optional, including
  `TC_HalfFloat`, `TC_SingleFloat`, `TC_HDR_F32` and the `ColorLookupTable`, `8BitData`,
  `16BitData` and normal-map groups. `set_texture_group` now writes through the engine's edit path,
  so a group's own settings apply (8BitData / 16BitData set compression and turn sRGB off), and it
  returns the stored `textureGroup`, `compressionSettings` and `srgb`. Behaviour change: a
  misspelled or partial name that used to succeed is refused.
- Fixed: `texture.set_compression_settings` to `TC_Masks`, `TC_Normalmap`, `TC_Alpha` or an HDR mode
  now turns sRGB off, as the texture editor does, and returns the stored `srgb`. It used to store the
  compression raw and leave `srgb: true`, so a material sampling the texture as `SAMPLERTYPE_Masks`
  then failed to compile. Behaviour change: the verb now also notifies the materials that sample the
  texture and waits for any texture build still running, and it runs at a safe point outside the
  world tick.
- Added: `channel` on `spatial.raycast` and `spatial.raycast_screen`, and `surface.channel` on
  `spatial.ground_actors`, `spatial.verify_grounding`, `spatial.ground_instances`,
  `foliage.paint` and `level.audit`, now accept every stock collision channel (`pawn`,
  `physicsbody`, `vehicle`, `destructible` besides the old four) and every custom channel the
  project named in its collision settings, by display name in any case. The names are read from
  the engine's collision profile through one shared parser, replacing four hand-kept copies. So
  a `pawn` trace now shows what a walking character would collide with, which a `visibility`
  probe cannot. The unknown-channel refusal keeps its error code, and its message now lists this
  project's channels instead of the fixed four.
- Fixed: `animation.authoring.set_anim_graph_node_value` and `add_graph_node` `properties` now write a
  runtime `FAnimNode_*` field's visible input pin as well as the node struct (array fields: each
  `<Field>_<Index>` pin). The anim compiler takes an unlinked exposed pin's default over the struct, so
  a write to a pin-shown field such as TwoBoneIK `Alpha` / `EffectorLocation` or LayeredBoneBlend
  `BlendWeights` used to read back on the node and then compile to the old pin value. AGIR
  (`anim.compile_agir`) reflected field writes go through the same path and are fixed too.
- Changed: those same writers (plus AGIR reflected field writes and `bind_player_asset` `options`) now
  refuse a scalar field whose input pin is linked or property-access bound, because the compiled node
  reads the link and ignores a static value. For an array field, the linked or bound element pins
  (`<Field>_<Index>`) are skipped and the unlinked elements are still written. The writers also refuse
  a value the field's pin rejects, and then leave the struct and its pins unchanged. Both cases used to
  report success. `set_anim_graph_node_value` returns `PROPERTY_SET_FAILED` naming the pin,
  `add_graph_node` lists the key in `propertiesFailed`, `bind_player_asset` adds a `warnings[]` entry,
  and AGIR reports an `AGIR_FIELD_WRITE` warning.
- Added: `spatial.ground_instances` takes `maxLift` and `maxSink` (cm, `>= 0`, optional). An
  instance whose solved move lifts it further than `maxLift` or sinks it further than `maxSink` is
  refused, not clamped: it stays where it was, counts in `failed`, and its row reports
  `status: "move_exceeds_bound"`, the new `SEAT_MOVE_EXCEEDS_BOUND` reason code and the
  `proposedDeltaZCm` it declined. The dry run honours both bounds. A negative bound is refused with
  `INVALID_ARGUMENT`. With neither passed, behaviour is unchanged. Each `movedInstances[]` row now
  also carries the signed `deltaZCm` the instance moved by, so a clean batch, which has no
  `results[]` rows at the default detail, still says how far it moved things.
- Changed: `niagara.search_modules` now finds a module from a descriptive multi-word `query`.
  The name is compared with case, spaces and underscores ignored, so `"spawn rate"` is an exact hit
  on `SpawnRate` (it used to return no rows). A row holding every query word in any order now
  matches: 75 when all are in the name (`"force gravity"` finds `GravityForce`), 50 when they
  spread over name, description and keywords. Result sets and
  scores change for multi-word queries. The `niagara.authoring` page gains a *Standard particle
  stack* recipe with the engine module paths a basic emitter needs.
- Fixed: `render.capture_mesh` now refuses a capture whose drawn material slot rendered as the
  engine Default Material, because its shader map failed or the slot is unassigned, with
  `MATERIAL_FALLBACK` (`success:false`), like `render.capture_asset_preview` and
  `asset.generate_thumbnail`. It used to return `success:true` for that image. Every capture
  response now carries `materialReadiness`. Behaviour change: pass the new `allowFallback: true` to
  keep the fallback image; the success then carries a fallback warning.
- Changed: `overlayShowFlags` on `editor.set_game_view` (and its `previous` block) and on every
  capture's `viewport.overlayShowFlags` no longer carries `billboardSprites`, `selectionOutline` or
  `modeWidgets`, and now carries `editor`. The removed three read the same after
  every game-view enable, so `billboardSprites: true` looked like a failed toggle. Editor-only
  sprites and icons are hidden in game view by the `Editor` show flag, which `editor` reports. The
  capture's `overlayWarning` no longer fires on every game-view frame: it used to list
  `billboardSprites` and `modeWidgets` as still drawing even when the game flag set was correct.
- Fixed: both game-view `overlayWarning` texts (`editor.set_game_view` and the capture
  `viewport.overlayShowFlags`) no longer tell the caller to toggle game view off and on for a fresh
  game flag set. That never worked: after the first enable the editor restores the stored game set,
  flag included. They now say to clear the flag on the viewport (Show menu), or force it off for a
  shot with `system.console_command` `"ShowFlag.<Name> 0"` and restore it with `2`. A capture's
  `viewport.overlayShowFlags` now includes forced `ShowFlag.<Name>` cvars, so it matches the frame:
  `ShowFlag.Splines 0` clears `splines` and its warning, and `ShowFlag.Navigation 1` now sets
  `navigation` and raises the warning.
- Added: `static_mesh.describe` and the `asset.dump` `static_mesh.json` sidecar now carry a
  `nanite` object with the mesh's stored Nanite settings (`enabled`, `trianglePercent`,
  `fallbackPercent`, `positionPrecision`, `positionPrecisionAuto`). The namespace page already
  promised Nanite state, but neither surface returned it, so callers had to read
  `NaniteSettings.bEnabled` out of `properties.json`. The `static_mesh.json` aspect version is
  bumped, so cached folder dumps regenerate.
- Added: `actor.add_instances` and `actor.remove_instances` fill and empty an existing ISM/HISM
  component's instances, which before only `python.execute` could do. `add_instances` appends a
  `transforms[]` batch (the shape `spatial.scatter_layout` returns), reads every new instance back,
  and reports `addedIndices[]`. With `replace: true` it validates every row first, then clears and
  refills in one editor transaction, so a bad row leaves the old scatter as it was. `remove_instances`
  removes the listed `indices` (which require `expectedCount`) or, with `all: true`, every instance.
  Both verbs refuse the whole call on any bad input, refuse foliage components with
  `INVALID_TARGET_KIND`, and echo each removed instance's transform in `removedInstances[]`. That
  array can be passed straight back to `add_instances`, and `editor.undo` reverts either call when
  the response reports `undoable: true`. Both report the level as marked dirty, not saved.
- Fixed: the Set-of-Mark `screenshot` from `drive.observe`, and from the drive action and wait
  verbs called with `observe: "list+screenshot"`, on the game, web and editor-chrome surfaces
  (inline base64 or the `Saved/Screenshots/Drive` file) is now a real lossless PNG. It used to be JPEG bytes reported as
  `image/png`, because it was encoded through the engine thumbnail compressor, which emits JPEG for
  any image of 8x8 or larger. Callers that sniffed the bytes now get PNG, and the payload is larger.
- Fixed: texture verbs that write a new asset (`create_noise_texture`, `create_gradient_texture`,
  `create_pattern_texture`, `create_normal_from_height`, `resize_texture`, `channel_pack`,
  `combine_textures`, and `invert` / `desaturate` / `adjust_curves` with `inPlace: false`) now
  refuse an output `<path>/<name>` that already holds an asset with `ASSET_ALREADY_EXISTS`, before
  anything is created. The shared helper used to re-create such a texture in place: an output naming
  an input wiped that input before it was read, another texture was silently replaced (and saved
  over on disk), and a loaded asset of another class at that name crashed the editor. Each of these
  verbs now checks its inputs before it creates the output, so a refused input leaves no empty asset
  behind to block a retry under the same name. Behaviour change: re-running one of these verbs with
  the same output name, including a defaulted name such as `Combined` or `<source>_Inverted`, is now
  refused instead of overwriting. A refused output path on these verbs now quotes the engine's
  reason on the wire (`TEXTURE_ERROR`) instead of a bare `Failed to create texture`.
- Fixed: before the first draw, `render.capture_mesh` now waits for the mesh's slot materials'
  shader maps and the mips of the textures they sample (forced resident), not only the mesh build,
  and publishes that as `readiness`. It flags a first frame that changes on an identical redraw
  (`frameSettled:false` + `frameWarning`): the first shot is drawn again until two consecutive
  frames agree, with at most one redraw past the comparison draw. The redraw catches only state the
  renderer advances itself (such as Nanite pages); shader maps and mips are covered by the wait. `redrawRetries` now counts those redraws instead of being a constant 0, and
  `frameSettled`, `settleChangedPixelFraction` and, when the frame never settled, `frameWarning`
  report the measurement. `asset.generate_thumbnail` on a mesh now waits on the same slot
  materials, and every thumbnail forces its textures' mips resident before waiting on them.
- Fixed: the owned-HISM recipe on `level-building.instancing-and-scatter` no longer makes the HISM
  the holder's root with `set_editor_property('root_component', comp)`. That write moved the whole
  layer to the world origin, because the spawn location lives on the root it replaced. The recipe
  now adds the HISM with `actor.add_component`, which attaches it under the existing root, fills
  it with `actor.add_instances` in `space: "local"`, and reads the holder back with
  `actor.get_transform`. `actor.add_component`'s `meshPath` description now
  says it also reaches ISM/HISM components. No behaviour change.
- Changed: a BPIR `%ref.Pin` that does not resolve now lists the node's data outputs in a spelling
  that compiles, plus what the bare `%ref` resolves to:
  `Could not resolve value '%c.AsBPI_RecoilReceiver_C' for pin 'Target' (outputs of %c: AsBPIRecoilReceiver; the bare %c resolves to AsBPIRecoilReceiver)`.
  A refused data wire from a `%ref` names its source pin with spaces removed (`'AsBPIRecoilReceiver'`,
  not `'AsBPI Recoil Receiver'`). `bpir.instructions` §2.3 documents the cast-result accessor
  spelling for multi-word class names.
- Fixed: the BPIR `.Item` / `.Result` / `.Value` accessor aliases ignore hidden output pins, so
  `%c.Result` on a statement-form `cast<T>(...)` resolves to the cast result. The cast's hidden
  `bSuccess` pin used to count as a second output and the alias failed to resolve.
- Fixed: the `property.set` wiki no longer claims the verb skips the construction-script rerun
  for every target. Skipping `PreEditChange` avoids it only for a component target. An actor-target
  write reruns that actor's construction script through `AActor::PostEditChangeProperty`, which
  destroys and rebuilds its construction-built components. No behaviour change.
- Changed: `python.execute` runs every script with Python's cyclic collector disabled and
  restores the previous `gc.isenabled()` state afterwards. This mitigates, but does not fix, the
  editor crash in the engine's pre-GC hook: a UFUNCTION that collects garbage synchronously
  (`recompile_material`, `obj gc`) no longer makes that hook run `gc.collect` inside the live
  script. The pass moves to the first collect after the script, and the same pass has also
  faulted with no script running. Scripts that read `gc.isenabled()` now see `False`, and objects
  held only by Python cycles survive collects inside the script. The response's `log` carries a
  `Warning` when a synchronous collect ran during the script, or when the collector could not be
  re-enabled afterwards.
- Fixed: `property.get` / `list` / `set` / `reset` (and the `container.*` verbs sharing their
  resolver) resolve a class path, a Blueprint's generated class (`/Game/.../BP_Foo.BP_Foo_C`) or a
  native class (`/Script/Engine.Actor`), to its class default object, the same object the bare
  asset path and `BP_Foo.Default__BP_Foo_C` reach. It used to land on the `UClass` and answer
  `PROPERTY_NOT_FOUND` for every member property. **Behaviour change:** `property.list` on a class
  path now lists the CDO's properties instead of the class object's, so no `property.*` path
  reaches the class object's own properties any more; use `blueprint.inspect` for the
  construction script and component templates.
- Changed: `asset.dump_folder` no longer re-freezes the editor on an asset whose dump never
  returned. The sweep journals the asset it enters in `<dump root>/.dump-inflight.tmp`; a marker
  left behind because the editor stopped inside that dump (froze, crashed or was killed, including
  an out-of-memory kill) moves to `<dump root>/dump-stalled.txt` at the next async dump, and every
  folder sweep then skips the packages listed there as `ASSET_DUMP_STALLED`, keeping any prior dump.
  The list is local state: newly seeded dump roots gitignore it. **Behaviour change:** remove a
  package's line from `dump-stalled.txt` to retry it; `force` does not override the list. One asset
  still cannot be preempted while it runs.
- Changed: the missing/stale asset-dump `hint` on `property.get`, `property.list`,
  `blueprint.inspect`, `widget.export_xml` and level reads now leads with
  `asset.dump {"assetPath":"<the inspected asset>"}` and offers `asset.dump_folder` only for that
  asset's own folder, noting it dumps every non-level asset under the path; for an asset directly
  under a mount root it offers `asset.dump` alone. It no longer suggests a `/Game` or
  plugin-mount-root sweep, which occupied a shared editor for every agent on it.
- Fixed: `material.authoring.set_scalar_parameter_value`, `set_vector_parameter_value` and
  `set_texture_parameter_value` answer `UNSUPPORTED_ASSET_CLASS` naming the class found when handed
  a base `UMaterial`, instead of `ASSET_NOT_FOUND` for an asset that loaded fine. For a base
  `UMaterial` the material-instance verbs' message now also names the route:
  `material.authoring.create_material_instance`, or `get_material_info` to read it;
  `set_material_instance_base_property_overrides` names `set_blend_mode` / `set_shading_model` /
  `set_two_sided` on the base instead.
- Fixed: `niagara.validate`, `niagara.inspect` and `niagara.compile_status` no longer stay at
  `scriptCompileCheck: "unverified"` with `COMPILE_STATE_UNINITIALIZED` after a completed compile.
  Emitter spawn/update scripts compile into the system scripts and never get a status of their own;
  their `compile.scripts[]` entries now carry `compiledIntoSystemScripts: true` and are left out of
  the verdict, the issue and the null `readyToRun`, so `passed` / `completed` is reachable for a
  system with emitters. **Behaviour change:** a loaded asset whose saved bytecode is in sync now
  reads `passed` without `niagara.compile`; an out-of-sync one still shows `pendingCompile: true`.
  The `COMPILE_STATE_UNINITIALIZED` message now names `niagara.compile` as the remedy.
- Fixed: `blueprint.get` no longer reports a function the Blueprint does not have. It appended
  every function `blueprint.add_function` had recorded in the in-memory registry, so a function
  later removed (by `blueprint.remove_function`, an editor edit, or another verb) still read back
  in `functions[]`. `functions[]` is now only the live enumeration of the function graphs, as
  `events[]` already was.
- Fixed: every capture verb's output path is absolute. `editor.screenshot` `path`, `ui.screenshot`
  `screenshotPath` and the render / annotated / z-fighting / window / designer / set-of-mark captures
  returned `../../../../...` relative to `Engine/Binaries/<Platform>` when the project shares a root
  with the engine, which a client could not open from its own working directory.
- Changed: `actor.set_collision` refuses `NO_COMPONENT` (with `rootComponentClass` and
  `primitiveComponents`) when the actor has no root or a non-primitive root such as a
  `DefaultSceneRoot` holder, instead of answering success with nothing written. On success it names
  `componentName`, reads `collisionEnabled` back off that component rather than echoing the
  request, reports `actorEnableCollision`, and adds a `warnings` entry when the read-back differs
  from the request. **Behaviour change** for callers that pointed it at holder actors: use
  `actor.set_component_properties {actorName, componentName, properties:{BodyInstance:{CollisionEnabled:"NoCollision"}}}`.
- Changed: a drive action (`drive.click`, `drive.type`, ...) that returns `no_change_within_budget`
  now carries a `hint`: the quiet budget only proves the UI did not change while it ran, so a
  click whose screen transition starts later reads the same as an ignored one. The hint points to
  `drive.wait_for` on the expected result, the action's `wait_for`, or a larger `quiet_budget_ms`.
- Changed: the PinWright Setup screen no longer opens at launch in an `-unattended` editor (the
  automation suite, offscreen/headless `editor_start`), even with `bShowSetupScreenOnLaunch` or a
  port-conflict alert; the conflict is still logged. On a real display its window covered the
  level-viewport PIE that drive input is aimed at.
- Added: `texture.create_text_texture` renders text with a real font (any runtime `UFont` or
  `UFontFace`, Roboto by default) via FreeType at a pixel `size`, with `typeface`, `align`,
  `color` and a `backgroundColor` that defaults to fully transparent (coverage as alpha), and
  reports measured `inkBounds`, `clipped` and `missingCharacters`. `texture.create_from_pixels`
  creates a texture from base64 raw `RGBA8` / `Gray8` bytes whose length must match exactly. Both
  refuse an existing asset with `ASSET_ALREADY_EXISTS`. `text` is capped at 4096 characters, and an
  auto-sized canvas fits each line's ink as well as its advance. The main module now links FreeType2.
- Added: `blueprint.record_dispatcher` observes a Blueprint Event Dispatcher (or any dynamic
  multicast delegate) firing on a live object, which Python cannot do. It runs as a job: it binds
  a recorder, records up to `count` broadcasts with their parameters and timestamps, and removes
  the binding on every exit (count reached, timeout, target destroyed, cancel). The result
  reports `bindingRemoved` as read back from the invocation list. `pauseOnFire` pauses PIE inside
  the broadcast that completes the count, so a capture can show a short-lived effect. New error
  code `DISPATCHER_NOT_FOUND`, whose `available[]` lists the dispatchers the object has.
- Added: `physics.get_project_settings`, `physics.set_project_settings` and
  `physics.set_surface_types`, the typed surface for `UPhysicsSettings` (DefaultEngine.ini
  `[/Script/Engine.PhysicsSettings]`). `set_surface_types` names `EPhysicalSurface` entries
  (index 1..62, unique names, upsert or `replace`), refuses `SURFACE_TYPE_IN_USE` when a removal
  would orphan a `UPhysicalMaterial`, refreshes the enum's display metadata (`enumRefreshed`) and
  returns `previous`. Every writer reports `configFile` / `configSection` and claims `savedTo` only
  after each written property reloads from config with the requested value; otherwise
  `SAVE_FAILED`. `physics.set_project_settings` rejects `PhysicalSurfaces` in favour of the typed
  verb.
- Added: `editor.standalone_status` observes a process started by `editor.launch_standalone`:
  OS-measured `running`, the real `exitCode` once it exits, the tail of its log, and with
  `capture: true` a PNG of its largest window (Linux/X11 only, via `XGetImage`; reports
  `compositorActive`). `editor.launch_standalone` now gives each process its own
  `-abslog=Saved/PinWright/standalone/<timestamp>-<slot>.log` (a log argument in `extraArgs`,
  `-log=`/`-LogFileName=`/`-abslog=`, is honoured), returns it as `logPath`, and keeps the process
  handle instead of closing it. **Behaviour change:** the spawned game no longer writes or rotates
  `Saved/Logs/<Project>.log`, and a log argument in `extraArgs` is refused `INVALID_ARGUMENT` with
  `numClients > 1` or when it resolves to the editor's own log (the engine locks its log, so the
  process would write `<name>_2.log` and `logPath` would name another process's log). Input into a
  `-game` process and DOM/widget inspection remain unavailable.
- Added (contributors): `REGISTER_RPC_HANDLER_TICK_UNSAFE` (`Handlers/HandlerRegistration.h`)
  declares a verb tick-unsafe on its own registration, so the dispatcher defers it out of
  `UWorld::Tick` without an entry in `Dispatch/SafePoint.cpp`'s name table (now the legacy site,
  still honoured; do not add to it). Such a verb also counts as mutating. The new contract test
  `PinWright.infra.tick_safety.HazardReachingVerbsAreGated` fails any registered verb whose body,
  or a helper it calls, reaches a known tick hazard (`CollectGarbage`, `FlushRenderingCommands`,
  `Viewport->Draw`, Blueprint compile, ...) without being gated.
- Fixed: `editor.jump_to_bookmark` no longer draws the viewport synchronously inside the world
  tick. **Behaviour change:** it now runs at the next safe point instead of inline, its schema
  gains the optional `expectWorld` precondition (refused with `WORLD_MISMATCH` on mismatch), and a
  successful response carries `world` (the current world object path) besides `success`.
- Fixed: `foliage.paint` accepts `location` as a single `{x,y,z}` object. The handler always read
  that shape (as `position`), but `location` was declared an untyped alias of the `array` param
  `locations`, so the type gate refused the object with `PARAM_TYPE_MISMATCH` before the handler
  ran. `location` is now a typed alias declared `array|object`.
- Fixed: `sequencer.set_display_rate` parses `frameRate` strictly and refuses a malformed, zero,
  negative or fractional rate with `INVALID_ARGUMENT` before writing (it used to store `0/1` for
  `"oopsfps"` and an invalid `24/0` for `"24/not-a-number"` and report success). The slot is now
  typed `string`, so the documented `'30fps'` and `'24000/1001'` forms reach the handler instead
  of being refused by the param gate. **Behaviour change:** a fractional number such as `29.97`
  is refused instead of rounded to 30 (pass `"30000/1001"`); `displayRate` echoes the rate read
  back off the movie scene.
- Fixed: after a `drive.key` gamepad key switched a CommonUI host's player to the `Gamepad`
  input type, Slate-path mouse injection (`drive.click`, `drive.hover`, `drive.drag`,
  `drive.scroll`, `editor.simulate_input` mouse events) left it there, because CommonInput's
  preprocessor ignores a synthetic pointer event whose player viewport is outside the focus path.
  Mouse injection now switches the player whose viewport is under the pointer from `Gamepad`
  back to `MouseAndKeyboard`, as a real mouse does. **Behaviour change:** a Slate mouse injection
  over a player's viewport resets its `Gamepad` input type.
- Fixed: `drive.type` types only into a target that holds keyboard focus. A target already
  focused is no longer clicked first, so a `drive.key` ctrl+A selection survives and the text
  replaces it instead of being appended at the click point. **Behaviour change:** when the
  focusing click leaves focus on another widget, the call is refused `TARGET_NOT_FOCUSED`
  (`focused_widget` names it) and nothing is typed; it used to type into that widget and report a
  settle outcome.
- Added: `widget.get_animation_section_ranges` reads each widget-animation section's range (open
  sides as `endBounded: false`), whether every key lies inside it, and whether the compiled
  class's copy carries the same range. `widget.set_animation_section_range` sets `start` / `end`
  (a value in ticks, display frames or seconds, or `"unbounded"`) on the matched sections in one
  undoable transaction with per-section read-back; it reports `compileRequired` instead of
  compiling.
- Added: `eqs.set_test_purpose` changes an existing EQS test's purpose (`filter` | `score` |
  `filter_and_score`) and `eqs.remove_test` removes a test (later indices shift down; the EQS
  editor graph node is removed too, so the editor cannot restore it). `eqs.create` takes
  `overwrite` (default false), which clears an existing query's generators and tests in place,
  keeping the asset object so referencers stay valid; it reports `closedEditorCount` and
  `editorGraphDropped`, and its save is measured (`SAVE_FAILED` when the write does not land).
- Fixed: `drive.hover` (Slate path) keeps the hover it enters. Slate's per-frame synthetic cursor
  move re-hit-tested without the inactive-input flag the injection held, so while the editor was
  not the active application and another application's window covered the point, it sent
  `OnMouseLeave` one frame after the enter and a hover-driven UMG animation or dropdown never
  showed. The flag is now held until the pointer leaves the hovered point, the point stops
  routing to the hovered window, PIE starts or ends, or an `os_input` action runs, then restored.
- Fixed: the `{Key=Value,...}` text `widget.export_xml` emits is accepted back unedited.
  `widget.set` (and every other `ApplyJsonValueToProperty` caller: `property.set`,
  `blueprint.set_default`) now reads a brace-form struct string (`Brush`, `ColorAndOpacity`, `Font`)
  as its ExportText literal, as `widget.import_xml` already did. An Instanced subobject property
  (`UWidget::Navigation`) exported as `{Down={...},_kind=<class>}` is rebuilt as a fresh subobject
  of that class; its empty weak references and unbound-delegate markers are skipped, and a
  component (`UActorComponent`) property is refused. It was refused `CONSTRUCTION_FAILED`
  (`ImportText left trailing input`). `widget.import_xml` and BPIR `node_props` errors now carry
  both the apply error and the ImportText fallback error (the fallback used to overwrite it).
- Fixed: a `drive.wait_for` / `drive.expect` `condition` (and an action verb's `wait_for`) is a
  closed key set: `type`, `target`, `expected_text`, `expected_count`, `count_op`,
  `expected_bounds`, `severity`. **Behaviour change:** any other key, e.g. `handle` for `target`,
  was ignored and the wait polled to `outcome:timeout`; it is now refused `CONDITION_INVALID`
  before polling, and the message names the key (and every `CONDITION_INVALID` parse refusal now
  says which rule failed).
- Added: `drive.observe` takes `label_contains` (alias `filter`) and `handle_contains`, which keep
  only elements whose label / handle contains the text, case-insensitively (Unicode lower-casing,
  so Cyrillic labels match in either case), before `max_elements` / `max_bytes`. Finding one
  control by its label no longer needs a full observe plus a grep of the spilled element list.
- Added: `drive.observe` takes `visible_only` (default false), which drops every `visible:false`
  element (collapsed/hidden, or wholly clipped) before `max_elements` / `max_bytes`. Inactive
  CommonUI screens kept in the widget tree no longer crowd the on-screen controls out of a
  capped list. `interactables_only` is unchanged and still lists hidden controls.
- Fixed: `widget.set_image_brush` accepts any brush resource Slate can draw — a `UMaterialInterface`
  or any `UTexture`, not only `UTexture2D` — through `resourcePath` (`texturePath` kept as an alias).
  An undrawable class is refused with `INVALID_ASSET_TYPE` (was `ASSET_NOT_FOUND`). A material has no
  intrinsic size: without `imageSize` the brush keeps the 32x32 default and the response carries a
  `warnings` entry. The response adds `resourceClass` and `imageSize`.
- Fixed: `widget.create_widget_blueprint` and `editor.create_utility_widget` accept an
  `Abstract` C++ parent (the standard `UCLASS(Abstract, Blueprintable)` layout-only `BindWidget`
  parent); they now apply the editor factories' rule, `FKismetEditorUtilities::CanCreateBlueprintOfClass`.
  **Behaviour change:** a `NotBlueprintable` widget parent, previously accepted, is now refused
  `CLASS_NOT_INSTANTIABLE`, as the editor refuses it.
- Fixed: every `surface=web` drive verb (`drive.observe`, `drive.expect`, `drive.wait_for`,
  `drive.click`, `drive.hover`, `drive.scroll`, `drive.type`, `drive.key`, `drive.drag`) now
  declares `browser_index` (integer, default 0). It was documented and read by the web handlers
  but refused `UNKNOWN_PARAMS` at the dispatcher, so only browser 0 was reachable.
- Added: `level.describe_offline` lists a map's actors (label, name, class, path, folder, tags,
  guid, world transform) by parsing the `.umap` on disk, in the `pinwright.actor-describe.v1`
  shape `asset.dump` writes. It never loads the map, never creates its package and never touches
  the active editor world, so it is usable while another caller holds the world. External
  (One File Per Actor) actors are listed from the asset registry, not resolved;
  `transformExact:false` + `transformCaveats` mark transforms that depend on data the file does
  not hold, and `tagsExact:false` marks unsaved tags of an actor whose class is a Blueprint or is
  not loaded in this editor. Malformed or crafted name / import / export tables and property data
  are refused with `PARSE_FAILED` rather than reaching an engine assert (the package summary is
  still read by the engine's own serializer).
- Fixed: `effect.draw_debug_shape` applies `scale` (per-axis for box/plane extents, one uniform
  factor for other shapes), parses plane `boxSize`, and maps `autoDestroy` to real line lifetime
  (`false` = persistent until `effect.clear_debug_shapes`). Box now honours `rotation`. All three
  used to be parsed and dropped while the verb reported success. **Behaviour change:** a control
  the selected shape does not draw with (e.g. `boxSize` on a sphere, `color` on coordinate,
  `scale` on line, a non-uniform scale on a sphere), `size` with `boxSize`, `duration` with
  `autoDestroy: false`, a malformed `scale` / `boxSize`, or a negative or non-finite `duration` /
  `size` / `thickness` / `length` / `angle` / `halfHeight` is now refused
  with `INVALID_ARGUMENT`; the documented `autoDestroy` default is now `true`, matching what the
  verb always did. The response adds `scale`, `geometry`, `autoDestroy` and `persistent`, and
  omits `duration` for a persistent shape.
- Added: time-driven pose sets (`render.capture_asset_preview` with `times`,
  `render.capture_animation_preview`, `camera.animation_shots`) now measure
  `poseSet.poseRepeatability` through a subject state checkpoint: the subject is rewound to its
  pose-0 state for the control frame (the time setter is never replayed) and put back where the
  set left it afterwards. New `poseRepeatability.subjectCheckpoint {available, unavailableReason,
  rewoundForControl, restoredAfterControl, restoreWarning}`. Scrubbed animations and Level
  Sequence playheads are checkpointable (the playhead rewind and put-back always jump, even under
  `updateMethod:'play'`, so they never fire event tracks); Niagara is not and still reports `measured:false`, now
  with a `notMeasuredReason` that names why. Behaviour change: these sets take one extra
  discarded control frame.
- Fixed: CRIR `comment` attributes are a closed schema. An unknown key (`colour=`), a bare flag,
  a duplicate, or a `size=` / `color=` that is not an exact tuple of 2 / 4 finite numbers now
  fails the parse with `CRIR_BAD_COMMENT_ATTR` on that line; it used to be dropped and replaced
  by the 400x300 / black defaults while `controlrig.compile_crir` reported success.
  Note for CRIR: a comment node whose size or color is non-finite decompiles to `inf`/`nan`,
  which the closed comment schema now refuses on recompile.
- Fixed: `animation.create_animation_asset` refuses an unknown `assetType` with
  `INVALID_ASSET_TYPE`, and `animation.authoring.add_blend_node` refuses an unknown `blendType`
  with `UNKNOWN_NODE_TYPE`, both before anything is loaded or created. Each used to fall through
  to its default branch (AnimSequence / TwoWayBlend) and report success.
- Added: `animation.authoring.add_two_bone_ik` takes `effectorLocation` / `jointTargetLocation`
  (`{x,y,z}`, closed nested schema, all three numbers required) and echoes both in the response.
  `effectorBone` / `jointTargetBone` are now optional (omitted = empty target); they remain
  required when their location space is `BCS_BoneSpace` / `BCS_ParentBoneSpace`, where an empty
  target makes the engine skip the node.
- Fixed: `animation.authoring.add_two_bone_ik` (`effectorLocation`, `jointTargetLocation`,
  `alpha`) and `add_modify_bone` (`translation`, `rotation`, `scale`, `alpha`) write the value to
  the node's exposed input pin, not only the node struct. These fields are `PinShownByDefault`:
  `ReconstructNode` kept the pin's autogenerated default and the anim compiler copied it over the
  struct, so the compiled node ran with `(0,0,0)` / `1.0` while the response echoed the request.

- Added: `blueprint.add_enum_entries` appends enumerators to an existing user-defined enum
  through the enum editor's own path (`FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum`),
  so existing internal names keep their index and loaded Select / Switch-on-enum nodes gain the
  new pins. Reports `added[]`, `entries` and measured `dependents` (only Select / Switch-on-enum
  nodes are pin-checked). `blueprint.set_enum_entries` now refuses a name the enum already has
  with a message naming the new verb (it was refused before too, as "not a valid user-defined
  enum enumerator name").

- Added: asset-dump `meta.json` carries `source: {fileMd5, unsavedChanges}` (MD5 of the package
  file the dump was taken from, `null` when it has no file; `true` when the package was dirty),
  and each external-reference entry in a level's `actors/manifest.json` carries the same stamp
  for its actor package, so a committed mirror can be checked against the asset without
  `.dumpcache.json`. The level stale-dump `hint` now compares the map file against that stamp
  instead of treating any existing mirror as current. `meta.json` aspect version 7,
  `actors/manifest.json` 2.
- Fixed: asset-dump text sidecars are written with LF line ends on every platform (a Windows
  sweep wrote CRLF, so the mirror's bytes depended on the OS and every `git add` warned per
  file). The seeded dump-root `.gitattributes` is now `* text=auto eol=lf` (was `* -text`), and the
  seeded `CLAUDE.md`/`AGENTS.md` name the `source.fileMd5` check; all are create-if-missing, so an
  existing dump root keeps its old files until they are deleted. Dump core version 4: every cached aspect regenerates once.

- Fixed: `geometry.audit_static_meshes` `z_fighting` no longer goes `unrunnable` on small or
  blocky meshes. Its three local 256 caps (triangles per fine cell, coarse references and
  candidates per large triangle) are replaced by one whole-mesh broad-phase budget,
  `1024 * validTriangles` clamped to `[2^20, 2^28]`, checked before scanning, so one wall-sized quad or one
  dense cell no longer refuses the whole mesh. A region following a duplicated surface around a
  bend is unioned per plane instead of refusing. Measurements add `broadPhaseWork`,
  `broadPhaseWorkBudget`, `densestFineCellTriangleCount` and, on a refusal, `unrunnableBound`.
  Behaviour change: meshes that were `unrunnable` now get a verdict, which may be `flagged`.
- Fixed: `geometry.audit_static_meshes` `includeClean: true` always returns `cleanAssets`, as an
  empty array when no asset is clean, instead of dropping the key. Added `cleanChecks`: one row
  `{assetPath, assetName, check, measurements}` per check that came back clean (capped at
  `maxFindings` rows, `cleanChecksTruncated` when clipped), so healthy assets can be measured.

- Added: `static_mesh.describe` and the `static_mesh.json` / `static_mesh.txt` dump sidecars carry
  a mesh-local `boundingBox` (`{min, max, size, center}`, `null` when the row has no triangles) on
  every `sections[]` and `slotUsage[]` row, so a per-slot reach change is visible even when the
  whole-mesh `bounds` does not move. `static_mesh.describe` takes opt-in `includeIslands` for
  `islands[]` / `islandCount`: LOD0 connected components welded by exact vertex position, each
  with `triangleCount`, `boundingBox` and `materialSlots[]`; rows are capped by `maxIslands`
  (default 200, clamped 0..5000) with `islandsTruncated`, while `islandCount` stays exact. The static_mesh sidecar cache
  version is bumped to 3, so cached dumps regenerate.
- Fixed: `niagara.set_module_input` on an enum-typed input (e.g. `ENiagaraCoordinateSpace`)
  accepts the entry name, display name or integral index and writes an enum-typed override pin
  holding the entry name; it used to refuse names with `UNSUPPORTED_INPUT_VALUE` and write any
  number, unchecked, onto a float pin as `"2.0"`. Off-table, fractional and non-scalar values are
  refused with `INVALID_VALUE` carrying `enumPath` + `enumOptions[]`; success adds `enumIndex`,
  `displayName`, `enumPath`, `enumOptions[]`. Changed (shape): `moduleInputs[].enumOptions` in
  `niagara.inspect` / `niagara_stack.json` is now `{index, name, displayName}` objects instead of
  bare name strings, and it drops `Hidden` / `Spacer` entries (as `staticSwitchInputs` already
  did).
- Fixed: `niagara.set_static_switch` refuses a fractional, non-integer-string, null, array or
  object value for an Integer switch (and a fractional index for an enum switch) with
  `INVALID_VALUE` instead of truncating it or reading it as branch 0.
- Changed: `spatial.measure_distance`, `spatial.measure_overlap` and `spatial.verify_placement`
  echo `geometry: "actorAABB"` and add a `warnings[]` entry naming any operand (or
  `noOverlapWith` / `within` actor) that owns ISM/HISM instances, because its one AABB spans the
  whole scatter. The wiki now states `edgeGap` is a lower bound on the true gap (false contact,
  never false clear) and that `centerDistance` / `pivotDistance` are not clearance.
- Added: `audio.synth` recipes take `master.loopCrossfadeMs` (default 0, one-shot). Above 0 the
  render runs that far past `durationMs` and crossfades the overhang onto the head, using a
  correlation-adaptive law, so the result loops seamlessly with no fade. It is refused with nonzero
  `fadeInMs`/`fadeOutMs` or above `durationMs / 2`. `analysis.technical` gains `loopSeamRatio`, the
  wrap step divided by the RMS adjacent-sample step, below about 3 when seamless. The canonical
  recipe now always carries `master.loopCrossfadeMs`, so recipe digests of existing candidates
  change. `audio.synth.cookbook` gains an "Ambience and loops" family. `audio.analysis` documents
  `startDiscontinuity`/`endDiscontinuity`.
- Added: `mrq.create_preset` and `mrq.set_preset_settings` author `UMoviePipelinePrimaryConfig`
  presets: setting classes plus `output` / `encoder` / `sampling` blocks in the readback's own
  vocabulary, validated before any change (out-of-range counts refused, never clamped), saved, and
  answered with the `preflight` block `mrq.create_job` uses. An edit block whose setting the preset
  lacks is `MRQ_SETTING_NOT_PRESENT` unless the class is in `addSettings`.
- Added: the `mrq` `preflight` block (create_job, list_jobs) and the `mrq.run_jobs` job report carry
  `sampling` (anti-aliasing sample and warm-up counts; absent when the config has no such setting)
  and `settings[]` (every enabled setting class); `encoderRequested` adds `includeAudio`.
- Added: `mrq.run_jobs` reads each `.mp4`/`.mov`/`.m4v`/`.m4a` output's track boxes into
  `outputFiles[].streams[]` (codec type/tag/name, dimensions or channels, demuxed duration, bytes,
  bitrate), with `videoStreamCount`, `audioStreamCount` and `videoBitrateBps` per job and a warning
  for an audio stream on a sequence with no audio. Changed: `bitsPerPixel` now uses the video
  stream's bitrate when the container was read, so an audio track no longer inflates it;
  `overallBitrateBps` stays the whole-file figure.
- Added: `audio.list_active_sounds`, a read-only snapshot of the audio device's active sounds (one
  row per `FActiveSound`: `soundPath`, `location`, `playbackTimeSeconds`, `startWorldTimeSeconds`,
  `virtualized`, `playingAudio`, owning `audioComponentPath`). It sees fire-and-forget sounds
  (`PlaySoundAtLocation` / `PlaySound2D`) that have no `UAudioComponent`, and looping sounds the
  device has virtualized. With no audio device (for example `-nosound`) it returns the new
  `AUDIO_DEVICE_UNAVAILABLE` error, not an empty list.
- Fixed: a BPIR literal on a by-reference parameter (`const T&` without `AutoCreateRefTerm`, e.g.
  `UBlackboardComponent` `KeyName`) was written as a pin default the Blueprint compiler then
  rejected ("by ref" params expect a valid input). Bool, int, int64, real, name, string, text and
  plain byte literals are now fed through a `MakeLiteral*` node. **Behaviour change:** a literal of
  any other type on such a pin (struct, object, class, enum) fails `compile_bpir` at the BPIR layer
  with `Pin '<name>' is a by-reference parameter …` instead of `BLUEPRINT_COMPILE_FAILED`, and any
  literal on a non-const `UPARAM(ref)` in/out parameter fails with `… is a by-reference in/out parameter`.
- Changed: a failed BPIR data wire from an object into an interface pin now says the object must
  implement the interface and names `cast<InterfaceClass>(...)` as the route.

- Fixed: BPIR decompilation of an InputKey node with both `Pressed` and `Released` wired emitted
  only a `key_released` entry and dropped the Pressed body without a warning. It now emits a
  `key_pressed` and a `key_released` entry, each with its own body (`bpir.txt` aspect 12).
- Fixed: BPIR decompilation swapped entries that share a graph and `NodePosY` (an unstable sort),
  so such entries changed order on every round trip. Ties now keep the graph's node order.
- Changed: a decompiled pure binding read from more than one block is printed at the top of the
  entry body instead of inside its first consumer's branch block, so a `@merge:` read never
  points into one branch. Pure values fed by an impure node's output keep their old placement.
- Fixed: `bpir.txt` printed the first `# BPIR_WARN:` / `# BPIR_ERROR:` marker after a graph body
  on the same line as its closing brace (`}# BPIR_WARN: ...`); every marker now starts a line.
- Fixed: `remove_degenerates` (`.pwmodel` op and `geometry.remove_degenerates`) now repairs
  degenerate triangles in place instead of deleting them: a needle (two corners in one place, e.g.
  the `cone top_radius=0` apex ring) is collapsed and a cap (a corner on the opposite edge, the
  boolean/bevel sliver) is split into its neighbour, so a closed mesh stays closed. `repair_or_skip`
  now repairs too; only what neither repair reaches is deleted under `repair_or_delete`, which then
  adds a warning naming the boundary edges it opened. **Behaviour change:** the `min_triangle_area`
  (`minTriangleArea`) default drops from the engine's 0.001 to 0.000001, the threshold
  `degenerateTriangles` / `PWMODEL_DEGENERATE_GEOMETRY` count against; at 0.001 the op deleted
  thousands of real centimetre-scale triangles. A caller relying on the old default passes 0.001.
- Changed: `EDITOR_NOT_RUNNING` tells a never-started editor from one that served this project and
  died. `structuredContent.lastSession` carries `state` (`never_started` | `crashed` |
  `killed_externally` | `exited` | `stopped`), the last port, the last `jobs.jsonl` job, the editor
  log path and, for a crash, the reason and top frame from its last `=== Critical error: ===`
  block. **Behaviour change:** the text now prescribes `editor_start` only when no gateway-port
  breadcrumb exists; otherwise it starts `EDITOR_NOT_RUNNING (<state>): ...` and tells a caller
  sharing the editor to report rather than start or restart it.
- Fixed: a `mode: "visible"` `editor_start` / `editor_restart` no longer runs UnrealBuildTool at
  startup. A project that sets `bForceCompilationAtStartup` (EditorLoadingSavingSettings) made the
  engine rebuild the editor target on every visible start, before PinWright loaded and without the
  result saying so, compiling whatever C++ other agents had half-edited in a shared checkout (and on
  a source engine with an invalidated makefile, failing `FailedDueToEngineChange` and exiting).
  Visible launches now pass `-SKIPCOMPILE`; `allow_build: true` (visible only; refused with
  `INVALID_ARGUMENTS` on offscreen / headless, which never compile at startup) restores the engine's
  choice, and the result's `startupCompile` reads `skipped` or `allowed`. **Behaviour change:** edit
  C++ then `editor_start` no longer builds it; run `editor_build` first.
- Added: `self_intersection` check id on `geometry.audit_static_meshes` (opt-in, error): the third
  gate term `selfIntersections === 0`, measured on a saved StaticMesh without spawning an actor,
  with the same measurement as `geometry.check_health`'s `checkSelfIntersection`. Above the
  200k-triangle budget the row is `unrunnable` (`MESH_AUDIT_SELF_INTERSECTION_UNRUNNABLE`). The
  default check set is unchanged; `checks[]` in every response gains one row.
- Fixed: a game-thread stall on a crashed GPU (`GIsGPUCrashed`, set on device removal/loss) is
  reported as terminal: `ping` adds `gpuCrashed: true` and `retryable: false`, the message names the
  GPU crash and says to restart instead of listing benign causes and advising a wait, and
  `tools/call` is refused immediately. The stdio proxy reports it as `EDITOR_UNRESPONSIVE`.
  **Behaviour change:** such a stall used to be retryable and to queue `tools/call`; the plain-stall
  message no longer says the condition "clears by itself" and explains that a rising
  `stalledSeconds` means no tick completed in between.
- Added: `maxShots` (integer, default 24, at most 360) on `camera.orbit_shots`,
  `render.capture_asset_preview`, `camera.animation_shots` and `render.capture_animation_preview`:
  the shot budget a plan is refused against with `TOO_MANY_SHOTS`. Every `poseSet` now publishes
  `elapsedMs` and `msPerShot`. Shot indices in generated filenames are zero-padded to the set's
  length, so a set over 100 shots sorts in shot order; sets of up to 100 keep their names. A
  turntable is `count: N, distribution: "ring", maxShots: N` in one call. **Behaviour change:** all
  four verbs also refuse with `TOO_MANY_SHOTS`, naming the predicted seconds, a set predicted to take
  over 90 s (draws x (0.2 s + 0.112 s/MP); one draw per shot, two with subject coverage, plus one warm-up), so a
  large size or coverage now shortens the longest accepted set (24 shots at 4096 px with coverage is ~96 s and refused).
- Added: `camera.orbit_shots` takes `measureCoverage` (default true, as on
  `render.capture_asset_preview`) and publishes `subjectCoverage` per shot for an asset `subject`.
  **Behaviour change:** an asset-subject orbit now draws each shot twice by default, roughly doubling
  its time; pass `measureCoverage: false` for the old cost. Level targets are unaffected.
- Added: `render.capture_open_level` (success and `BLANK_CAPTURE` details) and `level.get_info`
  report `lighting` (directional, sky, local and total light components with `bAffectsWorld`) and a
  `lightingWarning` naming the level when no visible level of its world has a light;
  `level.get_info` adds `lighting.worldLightComponents`.
- Added: `editor_start` and `editor_restart` take `timeout` (seconds, above 0, at most 3600), the
  `wait: "ready"` ceiling for that call; default stays the proxy's `--start-timeout` (180).
  `EDITOR_START_TIMEOUT` now carries `timeoutSeconds` and `probeState` (`not_ready`, `unresponsive`
  or `not_running`), and its text names the override. `timeout` with `wait: "exit"` is refused
  `INVALID_ARGUMENTS`.
- Fixed: every `material.graph` write verb (`add_node`, `add_expression`, `add_texture_sample`,
  `create_nodes`, `connect_nodes`, `break_connections`, `remove_node`) records one editor transaction
  titled `PinWright: <method>`, so one `editor.undo` reverses the whole call, a `create_nodes` batch
  and a deleted node with its configured properties and cleared wires included. They opened none.
  The first graph edit sets `RF_Transactional` on an asset created without it (`create_material`,
  MGIR), as the Material Editor does.
- Fixed: `material.graph.list_expression_types` refuses an unknown non-empty `domainFilter` with
  `INVALID_ARGUMENT` listing the valid domains and echoes `appliedDomainFilter` when it filters.
  **Behaviour change:** a misspelled domain used to return the unfiltered catalog as a success; on
  UE 5.3-5.5, where the filter cannot be measured, `domainFilter` is now refused with
  `UNSUPPORTED_ENGINE_VERSION` instead of being silently ignored.
- Added: `material.authoring.get_material_instance_info` and `asset.dump`'s `material_instance.json`
  carry `orphanedOverrides` (per type, the overrides whose parameter the instance's declared set no
  longer holds) and `orphanedOverrideCount`. `material_instance.json` aspect version 2 -> 3.
- Added: `audio.authoring.set_sound_wave_gain {assetPath, mode: "peak"|"lufs", target}` rescales an
  existing USoundWave's PCM in place with one gain for every channel, so a loudness fix no longer has
  to go through an `audio.synth` `sample` layer, which collapses a stereo wave to mono. Verified by
  decode-back: level on target, equal per-channel gain, channel count, cue points, timecode and every
  non-payload property unchanged. A target that would clip is refused with `maxTarget` in the error
  payload.
- Added: `audio.synth.export` takes `channels: 1` to write a mono wave (mean of the two sides, exact
  for a pan-0 recipe; `downmix.sourceChannelsIdentical` says which).
- Fixed: `audio.authoring.create_sound_wave_from_pcm` honours `channels: 1`. **Behaviour change:** a
  mono input now creates a 1-channel wave (`channels: 1`); it used to be duplicated into a 2-channel
  payload.
- Fixed: `audio.synth.render_metasound`'s asset write publishes `asset.routing` and, on an in-place
  rewrite, `asset.verification.propertiesPreserved` / `changedProperties`. **Behaviour change:** a
  write that does not verify now fails the call with `VERIFICATION_FAILED` (the decoder's own code
  when the wave cannot be decoded back), carrying the result and the resident `candidateId`; it used
  to succeed beside `verification.pass: false`. `audio.music.export_stems` reports
  `routing.withoutSoundClass` / `routing.withoutAttenuation` counts.
- Added: `audio.synth.get_recipe {candidateId}` returns a resident candidate's canonical recipe (the
  document `audio.synth.patch` pointers address) plus its `recipeDigest`; recipe-less candidates
  (`render_metasound`, `audio.music`) are refused with `UNSUPPORTED_OPERATION`. Patch's
  `VERIFICATION_FAILED` remedy now names it. **Behaviour change:** `audio.synth.list_candidates`
  rejects an unknown `fields` entry (e.g. `"recipe"`) with `INVALID_PARAMS` instead of dropping it.
- Fixed: the canonical synth recipe always carries an `fx` array on every layer and on the master
  (`[]` when empty), so `add /layers/N/fx/-` works on a layer authored without effects. Canonical
  JSON - and so `recipeDigest` - changes for every recipe with an empty chain.
- Fixed: `audio.synth.describe_schema` no longer advertises unrenderable values: `ringmod.rateHz`
  is published as 10..10000 Hz (the engine carrier window; **behaviour change:** rates outside it
  now fail at parse time with a field path), and `filter`, `eq`, `modal`, `noise`, `formant`, `granular`
  and `pitchshift` publish their render-time cross-field rules as `constraint`.
- Fixed: `audio.synth.generate` / `patch` report `render.normalize.outputDb` (final peak, peak
  mode) and a `warning` when a master fade, which runs after normalize, leaves the render below
  its peak target.
- Changed: `audio.synth.describe_schema` packs its `generators` / `effects` pages with the spill
  gate's own measurement (new `HttpResponseSpill::MeasureInlineCharacters`, one condensed copy)
  instead of a pretty print, so **pages can hold more kinds and `pageCount` may drop**. Handlers
  that budget their own response should measure with that helper.
- Added: `render.capture_actor_preview` renders ONE actor framed to its bounds as an exact-size PNG
  without placing anything in the level: `classPath` spawns a transient instance into a private
  preview world (destroyed on every exit, `transientDestroyed` measured), `actorPath` draws an
  existing editor or PIE actor in its own world, untouched. Only the subject's primitives (and its
  Child Actor Components' actors) are drawn; `subjectCoverage` is measured against a no-primitive
  reference frame. The response carries `render.capture_mesh`'s `viewport` block, so a `viewMode`
  that did not apply is reported, and `skyCaptureIncomplete` when the sky light was not recaptured.
  `previewScene` is declared and refused with `INVALID_ARGUMENT`.
- Added: `editor.screenshot` takes `location` / `rotation`. On the game/PIE viewport they override
  the local player's view point for the capture draw only (nothing persistent moves) and the
  response carries a measured `aim` block; a view not drawn from the pose fails
  `CAPTURE_CAMERA_NOT_APPLIED`. Combined with `exposure`, one call now gives an exposed, aimed PIE
  frame. On the Level Editor fallback they set the capture camera, which is restored afterwards.
- Fixed: `editor.screenshot {exposure:{mode:"auto"}}` on the game/PIE viewport reports
  `viewCount >= 1` and `adaptedMeasured` / `adapted` / `ev100Equivalent` / `adaptedSource` from the
  drawn view (it returned `viewCount:0` and no measurement). **Behaviour change:** the game-branch
  `exposure.ev100` is now the fixed EV100 read off the view family, not an echo of the request;
  the request is `ev100Requested`, and `fixed` is new. An explicit auto request now draws one frame.
- Added: `render.capture_open_level` emits `pieWorldWarning` when a PIE world is live and the
  capture was of the editor world.
- Fixed: `asset.references` reports who references the asset. It now returns **both directions under
  explicit keys**: `dependencies` / `dependencyCount` (outbound, unchanged) and new `referencers` /
  `referencerCount` (inbound). **Behaviour change: the legacy `references` / `referenceCount` keys now
  carry the referencers**; they used to repeat the outbound `dependencies` list byte-for-byte, so a
  pre-delete "is anything still using this?" check read the asset's own dependencies and missed the
  level or emitter that actually references it. A caller that read `references` as outbound must
  switch to `dependencies`. `asset.dependencies` is unchanged. This repurpose is a recorded,
  deliberate exception to the no-repurpose rule in `docs/rpc-design.md`.
- Fixed: `bevel` (`geometry.bevel` and `.pwmodel`) measures its one-group-per-quad warning over
  the polygroups its selected edges border instead of the whole mesh, so a `filter_box_min` /
  `filter_box_max` bevel no longer warns about dense geometry outside the box. **The message text
  changed** ("Bevel's selected edges border N polygroups over M triangles ..."); the code did not.
- Changed: the `LEVEL_NOT_LOADED` error from `level.get_info` / `get_actors` / `get_bounds` names
  the non-mutating readers first: `level.describe_offline({"levelPath":...})` and
  `asset.dump({"assetPath":...})` both read the unopened map without touching the active world.
  `level.load` follows, marked as replacing the active world, and the message ends with the
  dump-mirror hint when no mirror exists yet. **The message text changed**; the code did not.
- Changed: a successful `blueprint.compile_bpir` now carries the persistence block
  `blueprint.set_default` emits — `saveRequested`, `markedForSave`, `saved` (measured) and
  `pendingFlush:true` while unsaved. The verb still does not save; call `asset.save` after it.
- Fixed: `blueprint.decompile` prints a Blueprint-interface `message` as `BPI_X_C::Fn`, not
  `SKEL_BPI_X_C::Fn`. BPIR compile errors raised while setting up an entry (override resolution
  and signature mismatches, input-action loads) report the `entry` line instead of `-1`.

- Fixed: `blueprint.set_default` can set container defaults. **`value` is now declared `any`**
  (it was `string`, so the dispatcher refused every JSON array/object): pass a JSON array for an
  array or set, a JSON object keyed by the map key for a map (`{"SurfaceType1": 14.0}`), or the
  same as JSON text. The shared JSON-to-property importer gained `TSet` / `TMap` support, so
  `property.set` takes them too (staged, so a failed one leaves the object undirtied); a set or map
  write is all-or-nothing, and a duplicate element or key is refused. A value that does not convert is refused with `CONVERSION_FAILED` **before**
  the Blueprint is modified, and the message says the property was not modified (except Instanced
  brace text such as `Navigation`, which is validated in place: the property is all-or-nothing,
  but the Blueprint is marked modified); an unsupported type names the supported set.
- Fixed: `misc.set_replication` **refuses a non-Actor Blueprint with `INVALID_BLUEPRINT_CLASS`**
  and leaves it unmodified (it used to dirty the Blueprint, change nothing and echo the request as
  success). On an Actor Blueprint the returned `replicates` / `replicateMovement` are read back
  from the CDO.

- Fixed: `animation.authoring.list_curves`, the `curves` arrays other `animation.authoring.*`
  responses attach, `animation.describe_sequence` and `asset.dump`'s `anim_sequence.json` read
  curves from the sequence's data model instead of the runtime `RawCurveData` copy, which lags
  the model inside a controller bracket and drops redundant keys on load. **`keyCount` can differ
  from before** for a loaded clip; `anim_sequence.json` aspect version 3 -> 4.
- Changed: `skeleton.get_bone_transform` no longer declares `lodIndex`, which it never read
  (`lodIndex: 999` used to succeed). **Sending it is now refused `UNKNOWN_PARAMS`**; the read is
  the asset-wide reference pose.
- Added: `geometry.delete_triangles_by_bone_influence` deletes a skinned dynamic mesh's
  triangles by skin weight on named bones (and their descendants), keeping or deleting that
  region, so part of a skeletal mesh can be cut out between `create_from_skeletal_mesh` and
  `convert_to_skeletal_mesh` without a boolean. New error code `BONE_REGION_EMPTY`.

- Fixed: a `niagara.*` edit with `compile: true, save: true` on a standalone Niagara Emitter asset
  that no loaded system uses now saves (it was refused every time, since no compile can be
  requested for such an emitter), and reports `compileSkipped: "noLoadedSystemUsesEmitter"` beside
  `compiled: false`. `niagara.compile` / `niagara.compile_status` no longer log a spurious
  `Failed to find object 'NiagaraSystem ...'` on an emitter path.
- Added: the `niagara.inspect` stack readback (and `niagara_stack.json`) carries
  `dynamicInputEntryId` on a `dynamicInput` input, the `entryId` that addresses a dynamic input's
  own curve in `niagara.get_curve_keys` / `set_curve_keys`, and a `curve` summary (per-channel
  `keyCount`, `timeRange`, `valueRange`) on a curve-valued `data` input.

- Fixed: `blueprint.compile_bpir` — **`break<T>` on a struct with a native break function
  (`Rotator`, `Vector`, `HitResult`, `Transform`, ...) now emits that function** (`BreakRotator`,
  `BreakHitResult`, ...) instead of a generic Break Struct node the Blueprint compiler warned on
  (and which had no member pins for `HitResult`); members are the function's output pins and a
  decompile prints `call Break...`. `break<FVector>` (F-prefixed) keeps the Break Struct node, and
  the decompiler now prints an existing generic Break Struct node on a native-break struct in that
  F form so it round-trips unchanged. **Breaking for hand-written `break<Transform>`:** it now
  yields `BreakTransform`, whose members are `Location` / `Rotation` / `Scale` (was `Translation`
  / `Rotation` / `Scale3D`), and `.Rotation` is a Rotator instead of a Quat — write
  `break<FTransform>` to keep the old node and members. A
  `select` whose options are only literals (or chain into other such selects) gets its type
  inferred instead of failing the Blueprint compile with "type of Option 0 is undetermined"
  (not inside a macro body, where such a select stays wildcard). A
  refused data wire now names both pin types and the schema's reason.

- Fixed: the shared editor window selector (`editor.screenshot_window`, the other `editor.*`
  window verbs and the editor-chrome `drive.*` verbs) resolves `window_title` before its `title`
  alias. **A call carrying both with different values now selects by `window_title`** (the alias
  used to win silently); an empty `window_title` still falls through to `title`.

- Fixed: `blueprint.compile_bpir` — a call to a function declared in the same code keeps the
  callee's parameter pins (it used to get only `self`); `%r = get $obj.Prop` binds `%r` (the next
  line used to fail `Could not resolve value '%r'`); `Target: %ref.Prop` resolves the member
  function on the property's class, which also wins over a same-named function on the caller;
  an alias register (`%r = $Var`, `%r = get $obj.Prop`) works as `Target:` the same way; a value
  parameter named `Target` fed a non-object value no longer logs a `ResolveTargetClass` error.
  `%r = $obj.Prop` (no `get`) is still rejected, now with `Property access cannot be assigned
  directly ... Use '%r = get $obj.Prop'` instead of `Unknown instruction keyword after '='`.
- Fixed: `blueprint.get` returns `parentClass` (full class path; `null` when the parent is
  missing), which its description always promised. The field comes from the shared Blueprint
  snapshot, so the other verbs returning that snapshot carry it too.
- Fixed: `blueprint.scs.get` rows carry the hierarchy from every producer: `inherited-override`
  rows get the `parent` of the ancestor node they override, `native` rows the CDO attach parent,
  and every row a new `children[]`. **`child_count` now equals `children.Num()`**, counted from the
  emitted parent links across all producers (it used to be the local `GetChildNodes()` count, which
  missed inherited and native children), so `scs.txt` nests those components instead of flattening them.
  Aspect versions `scs.json` 5 -> 6 and `scs.txt` 1 -> 2.
- Added: `blueprint.compile` reports `orphanedCount` (always) and `orphanedNodes` (when non-empty),
  the same orphan model as `blueprint.graph.find_orphaned_nodes`; UE compiles orphans cleanly, so
  they are not errors or warnings.
- Fixed: `blueprint.graph.create_node` honours `target` for VariableGet / VariableSet (bare or
  `Class::Var`, which creates an external-member node), Event, CustomEvent and Cast, as documented;
  `target` wins over the legacy alias. `memberClass` now also qualifies variable and event nodes
  when `target` is unqualified. A variable node with no name is `INVALID_ARGUMENT` naming `target`
  instead of `VARIABLE_NOT_FOUND: Variable ''`. A self-member variable added but not yet compiled
  still resolves when `memberClass` names the Blueprint's own class, and variable-node refusals no
  longer open a transaction.

- Fixed: `niagara.search_modules` applies `inputType` (usage `DynamicInput` only; it loads each
  candidate and fills `outputs[{name, type}]`) instead of accepting and ignoring it; other usages
  are refused `INVALID_ARGUMENT`, unknown types `INVALID_PARAMETER_TYPE`.
- Fixed: `niagara.graph.create_node` refuses an unknown Input `usage` or `staticSwitchType`
  (`INVALID_ARGUMENT`), an Enum switch without a loadable `enumPath` (`INVALID_ARGUMENT` /
  `ENUM_NOT_FOUND`), and a non-`graph` `target.kind` (`INVALID_TARGET_KIND`) instead of keeping
  defaults and reporting success.
- Fixed: `niagara.graph.remove_node` runs in an editor transaction, so `editor.undo` restores the
  node and its links.

- Added: graph layout keeps comment boxes. Every PinWright layout (BPIR / MGIR / AGIR compiles,
  `material.authoring.auto_layout`) records each comment's members from the rects before it runs;
  a comment around unmoved nodes is an obstacle the moved nodes stay out of, and a comment with
  moved members is re-fitted around them (title bar included, nested comments inner first), undoable
  with the moves. `material.authoring.auto_layout` reports `commentsRefit[{nodeId, from, to}]` and
  `sizeSource {measured, estimated}`. BPIR's unused comment-box emitter was deleted.
- Added: Blueprint, anim and state-machine layouts measure node sizes and pin rows from the nodes'
  editor widgets (offscreen Slate prepass, no window) whenever Slate runs, falling back to the
  estimator in commandlets; `UBpirLayoutSettings::bMeasureNodeSizes` turns it off.
- Added: `GraphLayoutMetrics` counts backward edges and, for edges carrying pin anchors, scores
  straightness and crossings on pin-to-pin segments with a per-edge row delta and the basis used.

- Added: `editor_start`, `editor_restart`, `editor_run_tests` and `editor_build` refuse before
  spawning when the machine is short of memory (`LAUNCH_MEMORY_LOW`: available physical memory, or
  Windows available commit, below the launch's expected peak plus `$PINWRIGHT_LAUNCH_RESERVE_GB`,
  default 3, negative disables) or already runs `$PINWRIGHT_MAX_EDITORS` PinWright-launched editors
  (`EDITOR_LIMIT_REACHED`, unset = no cap); both name the running editors. A run killed from outside
  (Linux SIGKILL; Windows a non-zero exit with no crash banner and no exit request in its log) gets
  the supervisor verdict `EDITOR_KILLED_EXTERNALLY` / `COMMAND_KILLED_EXTERNALLY`, and
  `editor_test_status` / `editor_build_status` report `killedExternally` and `logStoppedAt`.
- Added: `EDITOR_ALREADY_RUNNING` names the editor holding the checkout's MCP port (`owner`: pid,
  `launchedBy`, reason, mode, start time, log, command line), and `editor_start` /
  `editor_run_tests` take `slot_wait` (seconds) to wait for that editor to exit instead of polling.
- Fixed: Linux capped runs. A drained suite's forced `-TestExit` exit (`_exit(1)` on Unix) is no
  longer `EDITOR_EXIT_NONZERO`; `capSeenByEditor` reads `n/a` (UE does not read cgroup limits)
  instead of a misleading `False`; an OOM kill is still counted when systemd removed the scope
  before the final read; and the supervisor stops transient scopes the systemd user manager left
  `active` with no processes.

- Added: `drive.os_gesture`, a real-pointer (XTEST) click or drag at a PIE game-viewport pixel
  or a world actor (`{actor, component?}`, projected through the player's view). It takes
  `button`, `hold_ms` and pressed `waypoints`, and runs its steps across engine frames, so per-frame
  mouse polling (gizmo drags, box select) sees the button held. The `os_input` gates apply.
  `drive.drag` now accepts `os_input`.
- Added: `pose_search.create_schema` accepts any concrete `UPoseSearchFeatureChannel` kind
  (`Trajectory`, `Velocity`, `Heading`, `Pose`, `Phase`, ... as well as `Position`); every other
  key of a channel spec sets that channel's editable property of the same name by reflection, and
  the response echoes each created channel as `channels[]` `{kind, className, settings}`. An unknown
  setting is now refused with `INVALID_ARGUMENT` instead of silently ignored, a `kind`-only spec is
  honoured, and channel specs are validated before the schema asset is created.
- Fixed: `pose_search.*` no longer compiles out to `PLUGIN_DISABLED` on UE 5.3-5.5. The handler
  gated on `PoseSearchFeatureChannel_Position.h`, which is a Private header before 5.6; it now gates
  on the schema/database headers and reaches channel classes by reflection (unverified on 5.3-5.5).
- Added: `ui.create_hud`, `ui.set_widget_*`, `ui.remove_widget_from_viewport`, `ui.activatable_*`,
  `ui.list_stack_widgets` and `ui.get_active_widget` take `world` (`server` / `client:N` / `pie:N`,
  as `editor.console_command`) to act in one instance of a multi-client PIE, and echo `pieInstance`.
  An omitted `world` with several PIE worlds running returns `TARGET_AMBIGUOUS` instead of acting in
  whichever instance came first.
- Added: `niagara.create_module_script` creates a standalone module from HLSL, wired
  Input -> MapGet(`Module.<in>`) -> CustomHlsl -> MapSet(`<namespace>.<out>`) -> Output. It sets the
  usage bitmask from the required `usages`, compiles, and reports the measured `compile.status` and
  errors. Refuses an existing asset. UE 5.5+.
- Added: `niagara.graph.create_node` / `connect_pins` / `remove_node` and `niagara.set_pin_default`
  accept standalone Niagara Script assets, refusing `EDITOR_OPEN` while the script editor holds one.
  A CustomHlsl node created with `payload.inputs` / `payload.outputs` gets those typed pins; returned
  pins carry `niagaraType`.
- Added: `niagara.get_compiled_script` reads per-script compile output: stats, compile events, GPU
  permutations, and on request the generated HLSL / VM assembly. Supports `maxChars` truncation and
  reports text the engine did not retain as `<field>Missing`. `forceCompile` restores the package
  dirty flag.
- Added: `sequencer.set_control_keys` / `sequencer.get_control_values` key and read many Control
  Rig controls x frames per call, in `local` (channel values) or `world` space (computed headless,
  no open Sequencer). Every key is read back; a mismatch undoes the whole call
  (`CONTROL_KEY_READBACK_MISMATCH`). `sequencer.pin_controls` holds controls at a world transform
  over a frame range with smoothstep blends, undone on `CONTACT_TOLERANCE_EXCEEDED`. Wiki topic
  `sequencer.controlrig-clip-edit` documents the AnimSequence -> Control Rig -> new clip chain.
- Added: `material.audit` validates material graphs (`assets` or `folder`): `island`, `null_texture`,
  `null_function`, `unused_param`, `duplicate_param`, `blend_output_mismatch`, `uv_width`,
  `expression_budget`, plus opt-in `shader_compile` (`includeShaderCompile`). Findings carry the
  `nodeId` material.graph verbs accept; read-only, no fix mode; `pass` follows the shared audit rule.
- Added (untested): `drive.click` / `drive.hover` `os_input` on Windows through `SendInput`
  (`input_path: "os_win32"`): virtual-desktop absolute moves with the X11 path's pacing, a
  session-wide named-mutex lock, `WindowFromPoint` ownership gate, a foreground step before the
  press (`FOREGROUND_LOCKED` when Windows refuses), and a typed refusal in offscreen / nullrhi /
  commandlet editors. Written on Linux; not yet compiled or run on Windows.
- Added: `blueprint.compile_batch` compiles an `assets` list or a `folder` in one job and returns
  one row per Blueprint (`statusBefore`, `outcome` compiled | failed | refused | unloadable, errors,
  warnings, `reinstanced`) with totals that sum. A live-instance refusal is a row, not a call
  error; `onlyStatus: "error"` recompiles the loaded Blueprints in the Error state. Progress per
  Blueprint, nothing saved, one deferred GC. `blueprint.compile` errors gain `nodeGuid` / `graph`
  for node-level messages, and both verbs take `warningsAsErrors`.

- Fixed: `widget.screenshot_designer` `target:"preview"` (and `asset.dump`'s `preview.png`) waits,
  up to 20 s, for the textures and materials the preview references before drawing, so a cold
  widget no longer comes back missing images or font-material text; the response adds
  `previewComplete` and `readiness` (`notReady` names anything still compiling). The Designer's
  dashed outlines are no longer drawn into the preview (`designerOutlinesHidden`).
- Added: `blueprint.preview_construction` runs an Actor Blueprint's construction scripts on a
  throwaway transient instance (`world: preview` by default, or `editor`), with optional
  `variables` applied first, and reports every component built (`creationMethod`, attach parent,
  relative and world transform, sparse property diff), child actors and bounds. Nothing is placed
  or dirtied. A Blueprint in compile error is refused with `BLUEPRINT_COMPILE_FAILED`.
- Changed: game-surface `drive.*` with no `instance_name` / `root_index` walks every live UMG root
  on the viewport (z-order, bottom-most first) instead of failing `AMBIGUOUS_LIVE_ROOT`; each
  element carries `root`, handles are unique across roots, and `root_name` lists the walked roots.
- Added: `world` on game-surface `drive.observe` / `expect` / `wait_for` / action verbs, in
  `editor.console_command`'s grammar, picks the PIE instance (the listen-server host is now
  reachable). Omitted, it is the only PIE instance with a game viewport, and `TARGET_AMBIGUOUS`
  when several have one, instead of the ambient `GEngine->GameViewport`, which flipped between
  instances. `drive.observe` reports `world` / `world_kind` and screenshots that instance.
- Fixed: `drive.observe` on `editor_chrome` fails with `BLANK_CAPTURE` for a window that read back
  entirely empty, instead of returning its marks over a black frame as a successful observation.
- Fixed: class lookups by bare short name (`Object`, `Actor`, `PointLight`) no longer log
  `Failed to find object 'Class <Name>'` warnings before succeeding; the class resolvers no longer
  attempt a load for a bare name or a `/Script/` class.
- Changed: `python.execute` adds a `Warning` to `log` when the script calls `is_bound(`: the
  engine's Python wrapper for a Blueprint event dispatcher has reported unbound while bound (and
  `dir()` on it crashed the editor). `property.get` is the reliable read; its delegate value
  (`bindingStatus`, `bindings[]` of `{object, function}`) is now documented on the `property` page.
- Added: `editor.dismiss_notifications` closes the editor's notification toasts (which
  `editor.resize_window` cannot clear) and reports each one's window closed as measured.
  `drive.click {os_input:true}` (and `drive.hover`) now refuses with `TARGET_OCCLUDED` when
  another window of this editor is on top at the target by Slate's window order, before any X
  event is sent. `TARGET_OCCLUDED` adds `occluding_window_type` and `recovery`, and
  `editor.resize_window` warns when the measured client size differs from the request.
- Fixed: `drive.observe` / `drive.expect` / action targeting report `visible:false` (geometry
  `stale`) for an element lying wholly outside a clipping (`ClipToBounds`) ancestor, such as a
  closed dropdown translated out of its panel; `drive.click` / `drive.hover` refuse it with
  `TARGET_CHANGED` instead of settling with `no_change_within_budget`.
- Fixed: `widget.add`, `widget.duplicate`, `widget.replace_class` and `widget.import_xml` no longer
  save a placed Blueprint UserWidget's own widget-variable references (its inner widgets) into the
  parent asset; the placed template carries them null, as a loaded one does.
- Changed: the six `system.inspect.get_*` game-framework singleton readers (`get_game_state`,
  `get_player_states`, ...) take `editor.console_command`'s `world` selector and, omitted, answer
  from the PIE authority (listen/dedicated server) instead of the newest PIE world, which was a
  client in a listen-server session. Responses add `world`, `worldDefaulted`, `pieInstance`,
  `worldPath`, `netMode` and `kind`.
- Fixed: `system.inspect.inspect_object` reports Transient UPROPERTYs (flagged `Transient`)
  instead of dropping them, and names every property it still leaves out in `omittedProperties`.
- Changed: `material.authoring.auto_layout` reports what it actually moved (`movedCount`,
  `unchangedCount`, `moved[{nodeId, from, to}]`, read back after the write) instead of
  `expressionsLaidOut`, the total expression count; the moves are one undoable transaction, and
  none is recorded when nothing moved.
- Fixed: `blueprint.graph.get_node_details` / `get_node_details_batch` (and `get_graph_details`
  with `includeNodeDetails`) carry `linkedTo` on connected pins, so a wired input no longer
  reads as its unused default.
- Fixed: `blueprint.graph.replace_node` moves a wired `self` pin (an external-owner accessor's
  target) to the replacement, and lists it in `connectionsDropped` when it cannot move.
- Fixed: `geometry.sweep` and `geometry.extrude_along_spline` convert the spline frames into the
  target's local space, so the tube follows the spline when the target actor is not at the
  identity transform instead of landing offset by the target's own transform.
- Fixed: BPIR `call_dispatcher` / `bind_dispatcher` / `unbind_dispatcher` / `clear_dispatcher`
  accept a `K2Node_ConvertAsset` (Resolve Soft Reference) output as `Target:`, the shape the
  decompiler prints, instead of failing with "Failed to create delegate node for dispatcher".
- Fixed: `blueprint.decompile` no longer prints a self-bound dispatcher delegate twice (as
  `event: @Fn` and as an extra `%n = call Create_Event(...)` line the compiler rejects), so a
  decompiled `bind_dispatcher` / `unbind_dispatcher` body recompiles.

## 1.0.0

- Changed: graph auto-layout is PinWright's own layered formatter (`PwGraphLayout`) for BPIR
  compile/insert, `material.compile_mgir` / `material.authoring.auto_layout`, AGIR and CRIR
  compiles. It sizes every node (estimated from its title and pins), so laid-out nodes never
  overlap; every created entry in a graph is laid out, not only the first; data nodes sit in
  columns left of their consumer with pin-aligned wires; material and anim graphs grow leftwards
  from their output node. The BPIR Layout settings `NodePadX` / `NodePadY` / `PinPadX` /
  `InternalGridPx` are now `ColumnGapPx` / `RowGapPx` / `DataColumnGapPx` / `GridSnapPx`
  (`IntraParameterPadY`, `CollisionIterationCap` and `TraversalIterationCap` are gone); re-apply
  any customised values. Node sizes and pin rows now follow the editor's drawing (subtitle
  headers, value boxes, compact nodes, material previews, RigVM value editors); the K2 defaults
  are `HeaderHeightPx` 24 and `PinRowHeightPx` 32.
- Changed: `drive.click`, `drive.hover`, `drive.scroll`, `drive.drag` and `drive.key` on
  `surface=web` deliver real input through Slate into CEF (trusted events, CSS `:hover`, key
  default actions) instead of dispatching synthetic DOM events, refuse a covered target with
  `TARGET_OCCLUDED` (`occluding_element`), and settle and respond like the game surface
  (`{ outcome, changed, settled, condition_met, elapsed_ms, ticks, input_path, diff }`, no more
  `ok`/`code`). Web `drive.scroll` `delta` now means wheel notches with positive scrolling up, web
  `drive.key` refuses unknown key names with `INVALID_KEY`, and `os_input` is refused on web.
- Removed `system.run_ubt`. Build the editor target from a shell with the editor closed
  (`Build.bat`/`Build.sh ... -TargetType=Editor`), or use `system.live_coding_compile` to
  hot-patch a running editor.
- Added: Blueprint timeline tracks round-trip through BPIR decompile/compile.
- Added: `editor.undo_history`, and `steps` on `editor.undo` / `editor.redo`.
- Added: `blueprint.graph.connect_pins_batch`.
- Added: `niagara.list_stack_issues` and `niagara.apply_issue_fix` — list the Niagara editor stack's
  issues with the engine's one-click fixes, and apply one by id with a bounded recompile and a
  before/after issue set.
- Added: `actors[]` batches on `actor.set_transform` / `actor.nudge`, and `lookAt` / `roll` on
  `actor.set_transform`.
- Added: `gameplay_tags.find_referencers`.
- Added: `animation.retarget_animations`, an IK Retargeter batch export of AnimSequences that
  verifies every output and deletes them all on a partial result.
- Added: `animation.authoring.get_curve_keys`, `set_curve_keys`, `remove_curve_key`,
  `remove_curve` and `rename_curve`.
- Added: `log_file` in `system.identity`.
- Added: the `call` tool accepts `args` as a JSON string.
- Added: editor background CPU throttling is disabled while an agent is active (project setting
  `bDisableBackgroundThrottleWhileAgentActive`, default on); `performance.run_benchmark` reports
  the throttle state it measured under (`backgroundThrottle`).
- Added: console verbs refuse lines that bypass a typed verb; `force: true` overrides.
- Changed: `niagara.add_module` refuses a module whose usage bitmask does not allow the target
  stack with `INCOMPATIBLE_STACK_GROUP` (it used to add it anywhere); with `scriptUsage` omitted it
  picks the only allowed stack when there is exactly one.
- Added: `niagara.simulate` runs a Niagara system in a private preview world for a bounded number
  of fixed steps and reports each emitter's live particle count, so `emitted` is measured rather
  than inferred from the graph (CPU and GPU emitters; an unreadable GPU count is explained, never
  reported as 0).
- Changed: `asset.get_material_stats` compiles the material (bounded) and returns the measured
  `stats.vertexInstructions` / `pixelInstructions` / `samplers` and the other engine shader
  statistics, plus `statsPlatform`, `measuredSubject` and `textureSampleNodeCount`; `stats` is
  `null` with `statsUnavailableReason` under PIE, without a renderer, or when the compile did not
  complete. The never-populated `stats.instructionCount` is removed.
- Changed: `editor.undo` / `editor.redo` with nothing to do return `NOTHING_TO_UNDO` /
  `NOTHING_TO_REDO` errors instead of success with `success: false`.
- Changed: `gameplay_tags.remove` returns `TAG_IN_USE` for a referenced tag and `REMOVE_FAILED`
  when the engine refuses, instead of success with `removed: false`.
- Changed: `actor.set_transform` / `actor.nudge` with no actor return `INVALID_ARGUMENT` instead of
  `MISSING_REQUIRED_PARAM`.
- Changed: `blueprint.graph.connect_pins` `PIN_NOT_FOUND` carries `sourcePinLookup` /
  `targetPinLookup` in its error data.
- Changed: the `bpir.txt` asset-dump format version is 10 (was 9), so cached BPIR dumps regenerate.
- Added: proxy tool `editor_list`: every Unreal editor process on the machine (any checkout,
  engine, commandlet or `-game` run) with its project, mode, log, gateway port and launch reason.
- Added: proxy tools `editor_run_tests` (launches the suite detached and capped, returns once the
  first test starts) and `editor_test_status` (non-blocking progress and `check_suite_log` verdict
  by log path).
- Added: proxy tools `editor_build` (builds this project's `<Project>Editor` Development target
  detached and capped; refuses while an editor of this checkout runs) and `editor_build_status`
  (non-blocking state, UBT result and compiler/linker error lines from the log).
- Added: offscreen and headless editors, test runs and builds run under an internal capped,
  detached supervisor (`Content/Python/pinwright_supervisor.py`, no command line of its own);
  Linux caps through `systemd-run --user --scope` when available.
- Added: `launch_reason` and `launched_by` in `system.identity`.
- Changed: `editor_start` / `editor_restart` / `editor_run_tests` require `mode` (`visible`,
  `offscreen` or `headless`; no default) and `reason`; the optional `visible` boolean is removed.
  `headless` is new: `-NullRHI`, no window, no display needed. Every PinWright launch passes
  `-PinWrightLaunchReason` / `-PinWrightLaunchedBy` to the editor.
- Changed: `editor_start` always spawns the resolved editor directly and detached (the OS
  `.uproject` association launch is gone); `offscreen` and `headless` editors run under the capped
  supervisor.
- Removed: proxy tool `editor_prepare_tests` (use `editor_run_tests`), and
  `scripts/Run-Capped.ps1`, `scripts/Run-SuiteCapped.ps1`, `scripts/CappedJob.ps1` (use
  `editor_build`, `editor_run_tests` and `editor_start`).
- Fixed: `skeleton.remove_bone` and `skeleton.set_bone_parent` keep each bone's translation
  retargeting mode on that bone (they used to leave the modes on the old indices) and refresh the
  engine's dependent caches; both report `boundMeshes` with whether each bound mesh still matches.
- Fixed: `check_suite_log` (and `editor_test_status`) no longer classifies a run `CRASHED` on
  another editor's crash report: a report counts only between the log's open time and its last
  write, only when the `-Abslog` its command line records (if any) is this log, and only when its
  process id matches the run's editor (`--pid`, or the capped supervisor's
  `<log>.supervisor.log`), when both are known.
- Fixed: on Windows the capped supervisor starts through WMI `Win32_Process.Create`, outside the
  MCP client's process tree and job, so a test run, build or editor (visible ones included,
  uncapped) survives the MCP client exiting. Results carry `detached`, `launchMechanism` and `detachNote`; a launch that
  could not detach says `NOT DETACHED` in its text.
- Added: an MCP server started before the plugin's Python changed now fails a supervised launch
  with `SUPERVISOR_VERSION_MISMATCH` (restart the MCP server) instead of an unexplained
  `exited without a handoff`.
- Fixed: `object.call_function` on a PIE object no longer runs every RPC locally: a client's
  `Server` RPC is sent to the server instead of running its `_Implementation` on the client (which
  recursed into a stack-overflow crash for RPCs that re-send themselves). `python.execute` under PIE
  warns that the Python plugin still runs RPCs locally.

## 0.8.0

- First open-source release, under the MIT License.
- Linux editor support alongside Windows (UE 5.3-5.8).
- Demo edition removed, together with its daily request cap.
- GitHub Actions removed in favour of local verification (`scripts/Run-SuiteCapped.ps1` plus
  `Content/Python/check_suite_log.py`).
