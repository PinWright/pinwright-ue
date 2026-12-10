---
type: research
summary: "Dated gap audit: which PinWright verbs cover the remaining Unreal-side steps of a 1:1 outdoor skatepark world in the RC Cars host (sdf concrete tile import, backdrop landscape from heightmap and masks, props and trees from JSON, lighting, world package, photo-matched review captures, low-end performance check), checked in source, wiki and read-only CLI calls on Linux; ranked gap table with evidence and fix proposals, plus the status of this week's open annoyances."
date: 2026-12-10
tags: [research, audit, rc-cars, skatepark, pwmodel, landscape, foliage, capture, performance, linux, cli]
---

# Skatepark UE pipeline: PinWright gap audit (2026-12)

Research note, not policy. Read only: no source edited, nothing built, no asset written. Host paths are relative
to the RC Cars repository root; plugin paths are relative to `Plugins/PinWright/`.

## Method

- Verbs found in the generated wiki (`Saved/PinWright/wiki/`), `docs/wiki-src/` and the handler sources, then checked
  against the `REGISTER_RPC_HANDLER` / `RPC_PARAM` declarations. File:line citations are to the working tree on
  2026-12-10, which carries uncommitted work by other agents (sdf speed, MGIR rehearsal, editor quit policy).
- Live checks through the bundled CLI on the engine Python (`Content/Python/pinwright_cli.py` on
  `Engine/Binaries/ThirdParty/Python3/Linux/bin/python3`), read-only calls only: `list`, `model.validate` (creates
  nothing) on four concrete tiles, `static_mesh.describe` on a tree mesh. The shared editor (pid 2938689, port 22928)
  came up during the audit; nothing was started, stopped or built.
- Inputs read: `SourceArt/Skatepark/pwmodel/concrete/` (168 tiles + `tiles.json`), `terrain/landscape.json`,
  `pwmodel/trees/instances.json`, `review/cams_full.json` (63 cameras: 5 solved, 58 eye/target/lens, 1 portrait) and
  one solved camera (`build/a_flow_city_cam.json`: Blender `matrix_world`, W/H, `fx`, centred `cx`/`cy`, horizontal
  `fov_deg`).

## Host facts that change the ranking

These come from the host docs, not the plugin, and decide which PinWright gaps actually sit on the critical path.

- **The runtime world is a package, not a level.** Runtime worlds are package parts hosted on `/Engine/Maps/Entry`
  (`docs/asset-pipeline.md:50`). An artist world's `/Game/Authoring/Worlds/<id>/<id>.umap` holds one Landscape that
  auto-exports to `terrain/*` on save or Play; props and kit in that level are reference only and are not exported
  (`docs/asset-pipeline.md:55-57`, `docs/world-package.md:87`). Concrete tiles, props and trees reach the game as
  Workspace MeshPart rows in the package (with `KeepMeshMaterials: true`, decision 235,
  `docs/world-package.md:85`), written by host tooling.
- So PinWright's placement verbs (`actor.spawn_batch`, `foliage.*`, `actor.add_instances`) only serve the authoring
  or reference level. The review gate and the performance check must look at the package played in PIE or `-game`,
  which renders on the Entry map.
- **Runtime terrain is not a UE Landscape.** Runtime uses Workspace.Terrain, never Landscape
  (`docs/world-package.md:83`): 10 cm cells, 16 m regions, at most 32x32 regions (`docs/surfaces-contract.md:104`).
  The 441 m backdrop fits (28x28 regions). Landscape Nanite and landscape collision settings are therefore
  irrelevant here, but the authoring level still needs a real Landscape with the four paint layers.
- **Sun direction is package data.** Lighting attributes `SunElevation` / `SunAzimuth` drive the UDS manual sun
  (`docs/world-package.md:38`), so PinWright lighting verbs matter only for the authoring level and editor-world
  look checks.
- **Surface grip is per part, not per physical material.** Decision 235 changes the look only; SurfaceProfile, grip
  and contacts resolve as before. A tile mesh that mixes concrete, mulch and asphalt regions gets one profile per
  part. That is a host concern (split tiles by surface in `pwconcrete.py` or resolve per slot), not a PinWright gap.

## Measured

| Call | Result |
|---|---|
| `pinwright_cli.py list` | Works on Linux; one editor instance, `state: alive`. |
| `model.validate` on `concrete_x05_y05` | `success`, 16,378 triangles, 1 component, open mesh (1,614 boundary edges, expected for a ground tile), 4 material slots (`mulch`, `concrete`, `concrete_tan`, `Default`), all unbound (`PWMODEL_UNBOUND_MATERIAL`), 0 collision elements; 1.37 s wall. |
| `model.validate` on the three largest tiles (`x03_y03`, `x03_y02`, `x02_y03`) | 19.6k-20.4k triangles each, 1.76-2.12 s wall each. 168 tiles serial is about 5-6 minutes, with the game thread busy for each call. |
| `static_mesh.describe /Game/Skatepark/Trees/tree_oak_lg` | 1 LOD, 1,656 triangles, two bound slots; no Nanite/LOD set up on the existing tree meshes. |
| MCP server `pinwright` in this session | Failed to start: `ENOENT` for `C:/UE_5.8/.../Win64/python.exe`. The host `.mcp.json` hard-codes Windows paths. |

## Ranked gaps

Ranked by impact on the remaining steps. Severity is the task's scale: **blocking** (no supported route at this
scale) or **annoying** (a route exists but costs calls, client code, or carries a silent-wrong-data risk).

| # | Gap | Severity | Step | Evidence | Proposed fix | Size |
|---|---|---|---|---|---|---|
| 1 | The only capture of a package world (PIE / `-game` game viewport) cannot set the field of view and always composites the game UI into the image. `render.capture_open_level` has `fov` but captures only the Level Editor viewport and refuses a PIE world of another map, and the package plays on `/Engine/Maps/Entry`. | blocking | 6 | `Source/PinWrightRuntime/Private/Handlers/Editor/ViewportHandler.cpp:40-47` (params: filename, width, height, exposure, location, rotation, world; no fov, no UI switch); wiki `render.capture_open_level.md:21,68` (`VIEWPORT_WORLD_MISMATCH` for another-map PIE); `editor.screenshot.md` notes (game layer Slate/UMG composited) | Extend `editor.screenshot`: `fov` (degrees), `fovAxis: "horizontal" \| "vertical" \| "major"` (default `major`, today's engine behaviour), `ui: false` to skip the game-layer composite. Apply fov in the same draw-scoped `SetupViewPoint` override that already applies location/rotation; echo `hfovDeg`/`vfovDeg` measured on the drawn view and fail with `CAPTURE_CAMERA_NOT_APPLIED` if they differ. | S-M |
| 2 | (Host note 2026-12-10: the host does not use Nanite — owner rule, see host `docs/asset-pipeline.md` "no Nanite/lightmaps". The need here is LODs only; Nanite stays off.) Nanite and LODs cannot be stated in a `.pwmodel`, and the recompile guard treats them as unmanaged state: a recompile after `asset.nanite_rebuild_mesh` / `asset.generate_lods` is refused, and `overwrite:true` silently resets the mesh to Nanite off and one LOD. Every concrete iteration would have to redo Nanite/LOD on 168 meshes. | blocking | 1, 7 | `Source/PinWrightGeometry/Private/Handlers/Geometry/GeometryAssetCreate.cpp:406` (`bGenerateNaniteEnabledMesh = false`); desired state `:88-119` has materials, lightmap, collision only; current state adds `lod_count` `:146` and `nanite` `:154`; `ModelCompileHandler.cpp:1477` (`PWSRC_RECOMPILE_UNMANAGED_STATE`) | Model-level statements, applied before the first build and added to the desired state: `nanite enabled=true fallback_percent=.. keep_percent=.. position_precision=..` and `lods { lod 1 percent=50 screen=0.3 ... }` (plus `lod_group=`). Compile params `nanite` / `lods[]` as an alternative for files a generator cannot change. | M |
| 3 | `performance.run_benchmark` returns total frame time only (min/p50/p95/max/mean). No GPU, render-thread, game-thread or RHI time, no draw calls, primitives or memory, no p99, no warmup, no per-frame CSV and no budget verdict. The Deck Low 30 fps check needs to know whether 8 cars plus 4M concrete triangles are GPU- or CPU-bound. `enable_gpu_timing` only turns the overlay on. | blocking | 7 | `Source/PinWrightRuntime/Private/Handlers/Debug/PerformanceHandler.cpp:716-718` (only `duration`), percentiles `:669-701`, `enable_gpu_timing` `:859`; no reads of `RHIGetGPUFrameCycles` / `GNumDrawCallsRHI` / `GNumPrimitivesDrawnRHI` in `Source` | Extend `run_benchmark`: `metrics: ["frame","gpu","gt","rt","rhi","drawcalls","prims","mem"]`, `warmupSeconds`, `csvPath` (one row per frame), `budget: {frameTimeMs: {p95: 33.3}, ...}` returning `budgetPassed` and the failing metrics, and p99 everywhere. It is a runtime verb, so it works in a `-game` process. | M |
| 4 | No landscape from files. `landscape.create` always imports flat heights, has no `scale` param, and nothing imports weight layers from mask images or binds existing `/Game` layer infos (`L_grass` and so on) to a landscape. Painting is uniform strength per rectangle. | blocking (authoring-level route) | 2 | `Source/PinWright/Private/Handlers/Environment/LandscapeHandler.cpp:382` (params), `:667-676` (`HeightArray.Init(32768, ...)`); `material.authoring.add_landscape_layer` (`Handlers/Material/MaterialAuthoringHandler.cpp:3219`) creates infos but has no binding; `landscape.create_procedural_terrain` paints uniform strength (`LandscapeHandler.cpp:2740`) | Extend `landscape.create`: `heightmapPath` (16-bit PNG/RAW, decoded as G16; validate `width == componentsX * sections * quads + 1`), `scale {x,y,z}`, `rotation`, `layers: [{name, maskPath, layerInfoPath}]` fed to the existing `ImportLayerInfos` with `ELandscapeImportAlphamapType::Layered`. The 883 x 883 input with 7x7 components, 2x2 sections and 63 quads is a valid layout. The host's in-game 16-bit import is an alternative only for worlds without an authoring level. | M |
| 5 | Material binding needs the same `materials { ... }` block in all 168 generated files. Binding after compile with `static_mesh.set_material` changes `material:N`, which the recompile guard tracks, so the next recompile refuses. Slot sets differ per tile, so index-based binding is unreliable anyway. | annoying | 1 | measured: 4 unbound slots on `concrete_x05_y05`; `GeometryAssetCreate.cpp:95` (`material:%d` in the desired state); `docs/pwmodel-format.md:186` (the only binding is the per-file block) | `materials: {slot: "/Game/..."}` param on `model.compile` and `model.validate` that fills slots the file leaves unbound, matched by name, recorded in the stamp and the desired state. Alternative: a shared `use materials from "<file>"` include. | S |
| 6 | One file per `model.compile` call, synchronous on the game thread, no tracked job and no skip-unchanged. `SourceHash` is stamped but never read, and it hashes only the `.pwmodel` text, so a changed `z_grid=` `.npy` would not count. | annoying | 1 | `ModelCompileHandler.cpp:1463` (one `filePath`); stamp write `GeometryAssetCreate.cpp:505`, `PwModelCompiler.cpp:5839`; measured 1.4-2.1 s per tile | `filePaths[]` (or `dir` + `glob`) on `model.compile`, run as a `system.job_*` tracked job with per-file results, `partial`, and `skipUnchanged` that compares a hash over the text plus every referenced file. | M |
| 7 | No batch of camera poses and no look-at or matrix input. 63 review cameras mean 63 calls plus client-side conversion of a Blender `matrix_world` (camera down -Z, metres, Y north) into UE pitch/yaw/roll. Output lands only in `Saved/Screenshots/`. | annoying | 6 | `ViewportHandler.cpp:40-47`; `camera.orbit_shots` takes only azimuth/elevation around one point (`CameraFrameHandler.cpp:687`) | `shots: [{name, location+rotation \| eye+target(+up) \| matrixWorld+convention, fov, fovAxis, width, height}]` and `outputFolder` on `editor.screenshot` and `render.capture_open_level`, reusing the `maxShots` budget of `camera.orbit_shots`; echo the applied pose per shot. | M |
| 8 | `landscape.edit` `set` writes `heightData[0]` over the whole region when the array length does not match the region, and drops non-number entries silently. 780k samples also exceed the 1 MiB request cap, so the fallback route needs at least 6 strip calls. | annoying (silent wrong data) | 2 | `LandscapeHandler.cpp:1950-1957`; `Source/PinWrightRuntime/Private/PinWrightSettings.cpp:23` (`HttpMaxRequestBodyBytes = 1 MiB`) | Refuse a length mismatch (`HEIGHT_DATA_SIZE_MISMATCH`, expected vs got) and non-numeric entries; accept `heightmapPath` (the same decoder as gap 4). | S |
| 9 | Review sheets do not scale. `image.contact_sheet` cells are unscaled at the largest input's size, capped at 64 images and 8192² pixels, so 63 side-by-side pairs of 3600 x 1350 need about six sheets. `image.compare` refuses different sizes and writes no overlay. | annoying | 6 | `Source/PinWrightRuntime/Private/Handlers/Image/ImageContactSheetHandler.cpp:25-26`, `:97`; `ImageCompareHandler.cpp:122` (`IMAGE_SIZE_MISMATCH`) | `maxCellEdge` (or `cellWidth`/`cellHeight`, aspect kept) and `title` on `contact_sheet`; `resizeBToA` and `overlay: {alpha}` (plus optional `edges`) on `compare`. | S |
| 10 | `performance.set_scalability` saves the level to the ini, so a Deck Low run leaves the shared editor (or the game's user settings) on Low. | annoying | 7 | `PerformanceHandler.cpp:409` (`Scalability::SaveState(...)`) | `persist` param, default `false`: skip `SaveState`, call `CallAllConsoleVariableSinks` (lessons.md:128), report `persisted`. | S |
| 11 | No physical-material assignment anywhere for meshes or materials: not on the BodySetup, not per material slot. Low impact here because the host resolves grip per part through SurfaceProfile. | annoying | 1 | grep: the only `PhysicalMaterial` writes are landscape layer infos (`MaterialAuthoringHandler.cpp:3330-3337`) | `physical_material="/Game/..."` in the pwmodel `collision { }` block (written to `BodySetup->PhysMaterial`, in the desired state); `physicalMaterial` on the material-instance override verb. | S-M |
| 12 | No sun from azimuth/elevation or solar position. `environment.control.set_time_of_day` sets only the first directional light's pitch from the hour and never its yaw. Low impact here: the package's `SunElevation` / `SunAzimuth` carry the result. | annoying | 4 | `Source/PinWrightRuntime/Private/Handlers/Environment/EnvironmentHandler.cpp:46`; grep for solar/azimuth/latitude finds only mesh code | Extend `set_time_of_day`: `azimuthDeg`/`elevationDeg`, or `dateTimeUtc` + `latitude`/`longitude` (NOAA solar position), `actorName`, `northYawDeg`; echo the computed angles and the applied rotation. | S-M |
| 13 | `actor.set_blueprint_variables` does not rerun the construction script, so UltraDynamicSky variables set this way do not refresh the sky in the editor level. `RerunConstructionScripts` is not a UFUNCTION, so `object.call_function` cannot do it. | annoying | 4 | `Source/PinWrightRuntime/Private/Handlers/Actor/ActorPropertyHandler.cpp:395-416` (`Modify`, set, `MarkComponentsRenderStateDirty`, no `PostEditChange`) | `rerunConstruction` (default `true` in the editor): one `PostEditChangeProperty` pass or one `RerunConstructionScripts()`, reported as `constructionRerun`. `property.set` reruns it but sets one property per call. | S |
| 14 | Placement from JSON. `foliage.add_instances` has no `replace`, so a re-run duplicates. `actor.spawn_batch` takes one mesh per call, has no tags or replace option, and is capped at 512. No verb reads a transforms file. `foliage.add_type` has no cull distance, collision or shadow params. Low impact here because authoring-level props are not exported. | annoying | 3 | `Source/PinWright/Private/Handlers/Environment/FoliageHandler.cpp:1683,1890`; `Source/PinWrightRuntime/Private/Handlers/Actor/SpawnBatchHandler.cpp:40-59`; `actor.add_instances` already has `replace`/`expectedCount` (`InstancedMeshHandler.cpp:895`, `:944-955`) | `replace: true` on `foliage.add_instances` (clear that type in the same transaction); a per-entry `meshPath`, plus `tags[]` and `replaceFolder` on `spawn_batch`; `cullDistance`, `collisionProfile`, `castShadow` on `foliage.add_type`. Skip a from-file param: the CLI's `@file` already covers 112 rows. | S each |
| 15 | No off-centre principal point (`cx`, `cy`) or sensor shift in any capture path. Not needed today because all 5 solved cameras are centred. | annoying | 6 | grep for OffCenter / principal / LensShift in the capture code: not found | `principalPoint: {cx, cy}` on the capture verbs: render an overscanned frame and crop. | M |
| 16 | No staging closure check: nothing answers "do all `/Game` paths this package names, plus their dependencies, sit under cooked roots, and none under Maps/Authoring/Tools?" The world package itself is host tooling; PinWright has no role in building it. | annoying | 5 | `asset.get_dependencies_classified` (`Source/PinWright/Private/Handlers/Asset/AssetMetadataHandler.cpp:327`) takes one path and no root rules; `docs/world-package.md:50` (closure is a string-reference estimate) | `assetPaths[]`, `allowedRoots[]`, `denyRoots[]` on `get_dependencies_classified`; return `outside[]`, `editorOnly[]`, `missing[]`, total disk size, and `cookRuleCovered` per root (AssetManager rules, `DirectoriesToAlwaysCook`). | S-M |
| 17 | MGIR has no proof that the landscape layer nodes (`LandscapeLayerBlend` with `Layers=[...]`, `LandscapeLayerSample`, `LandscapeLayerCoords`) round-trip, or that dynamic pin names such as `Layer grass` resolve. Workaround: `material.authoring.configure_layer_blend`. | annoying | 2 | `docs/wiki-src/material.mgir.md` (bare-token pin args); `Source/PinWright/Private/MGIR/MGIRDynamicInputs.cpp:10` (Custom only) | Add a round-trip test for a four-layer blend; allow quoted pin names if it fails. | S |
| 18 | No distance-field resolution scale and no LOD screen-size control on static meshes. This only matters if Lumen or distance-field shadows stay on at Deck Low. | annoying | 1, 7 | grep: not found; `asset.generate_lods` uses default reduction only | Fold into gap 2's model-level `build` statement (`distance_field_scale=`, `lods{ screen= }`). | S |
| 19 | The host `.mcp.json` hard-codes Windows interpreter and project paths, so the MCP server cannot start on a Linux checkout of the same repo (observed this session). The CLI works. | annoying | all | host `.mcp.json`; `AGENT_INSTALL.md:37,47` documents per-OS commands only; `Content/Python/mcp_proxy.py:5396-5397` (script-relative token/port fallbacks already exist) | Document a portable entry in `AGENT_INSTALL.md`: a relative `Plugins/PinWright/Content/Python/mcp_proxy.py` with no `--token-file`/`--port-file`, launched by a `python3` that is on PATH. Fix the host `.mcp.json` separately. | S |
| 20 | `editor_run_tests` and `editor_instance_start` have no `display` option (xvfb/xephyr), unlike `editor_start`. | annoying | 7 (tests) | `Content/Python/mcp_proxy.py:446-500` (filter, reason, mode, slot_wait); `editor_start` `display` `:248`, `:3755-3821` | Add `display` to both tools and reuse `start_private_display` as `_editor_start` does. | S |
| 21 | Captures cannot un-cull foliage/ISM detail meshes. This only affects editor-level review shots that use foliage, not package parts. | annoying | 6 | `docs/lessons.md:133` | No change now; revisit if editor-level review uses foliage. | - |

## Per-step verb inventory

**1. Concrete import.**
- Compile and check: `model.validate` (creates nothing), `model.compile` (one file in, one asset out), `static_mesh.describe`.
- Mesh settings after compile, each of which trips the recompile guard: `static_mesh.set_collision_complexity`, `asset.nanite_rebuild_mesh` (one mesh per call, waits up to 120 s), `asset.generate_lods` (batch, default reduction, waits up to 60 s).
- Material instances: `material.authoring.create_material_instance` and `set_material_instance_parameters`.
- Collision comes from the `collision { complexity = complex_as_simple }` block in the source.
- Placement: `actor.spawn_batch`. The tiles are authored in world coordinates with the pivot at the origin, so every tile goes at the identity transform.
- Blocking: gap 2. Annoying: gaps 5, 6, 11 and 18.

**2. Backdrop landscape.**
- `landscape.create` builds the 7x7 component layout but is flat. Set the scale afterwards with `actor.set_transform`.
- Heights: `landscape.edit` `set`, in strips under the 1 MiB request cap.
- Material and layers: `material.authoring.create_landscape_material`, `configure_layer_blend`, `add_landscape_layer`, then `landscape.set_material`.
- Blocking: gap 4. Annoying: gaps 8 and 17.

**3. Props and trees.**
- Verbs: `foliage.add_type`, `foliage.add_instances` (explicit transforms with per-instance yaw and scale), `actor.add_instances` (HISM, up to 5,000 rows, `replace`), `actor.spawn_batch`, and `spatial.ground_instances` / `spatial.ground_actors` with an `apply:false` dry run.
- Assets on disk: 31 props in `/Game/Skatepark/Props` and all 14 trees in `/Game/Skatepark/Trees`.
- `instances.json` (`template`, `location_cm`, `yaw_deg`, `scale`) maps to `foliage.add_instances` rows with a few lines of client code.
- Gap 14 applies, with low impact.

**4. Lighting.**
- Verbs: `actor.set_blueprint_variables` and `property.set` on the UltraDynamicSky actor, `lighting.ensure_single_sky_light {recapture:true}`, `lighting.set_exposure` (auto-exposure fields only).
- Per-capture fixed exposure (`exposure: {mode:"fixed", ev100}`) covers the review gate.
- The package's Lighting attributes are the real source of the sun. Gaps 12 and 13 apply.

**5. World package.**
- Host tooling (`RCPackageProducer`, `world.json`, decision 235). Nothing in PinWright builds, stages or cooks it.
- Supporting reads: `asset.get_dependencies`, `asset.get_dependencies_classified`, `asset.get_asset_graph`, `asset.references`, `asset.validate` (exists and loads only).
- Gap 16 applies.

**6. Review gate.**
- `editor.screenshot` covers the game/PIE viewport: exact size, pose, fixed EV100, a `CAPTURE_NOT_READY` shader gate and `BLANK_CAPTURE` refusal.
- `render.capture_open_level` covers the editor world only: exact size, pose, `fov`, exposure.
- `image.compare` gives side-by-side, difference and stats, and reads JPG photos. `image.contact_sheet` builds the sheets.
- `mrq.*` needs a Level Sequence and has no per-shot camera. Not recommended.
- Blocking: gap 1. Annoying: gaps 7, 9, 15 and 21.

**7. Performance.**
- Launch a game: `editor_instance_start {game:true, extra_args:["-ResX=1280","-ResY=800","-windowed"]}` (CLI `start --game`).
- Measure inside the game process: `performance.set_scalability`, `performance.run_benchmark`, `insights.start_session` / `stop_session`, `system.console_command` (scalability CVars need `force:true`).
- Export in the editor: `insights.export_trace` (editor-only; `frame_series.csv` has no GPU column, which only `timer_stats` carries).
- The host CLI drives the 8 cars.
- Blocking: gap 3. Annoying: gap 10.

## This week's open annoyances

| Annoyance | Status on 2026-12-10 | Evidence |
|---|---|---|
| `material.compile_mgir` leaves an empty asset on failure | Being fixed, uncommitted. Each block now rehearses against a temporary copy before the target asset is created or touched. Still open: in a multi-block document, blocks written before a failing block stay written (a deliberate shortcut per the code comment), and broken Custom HLSL still passes because rehearsal checks the graph only. `model.compile` never had this problem: the asset is created last. | `Source/PinWright/Private/MGIR/MGIRCompiler.cpp:1016` (`RehearseBlock`), `:1102`, `:1191`; `Source/PinWrightGeometry/Private/Model/PwModelCompiler.cpp:6147-6190` |
| Editor stop refused when the map is `/Engine/Maps/Entry` | Being fixed, uncommitted. The new quit policy never refuses on, and never saves, `/Engine/...` and `/Temp/...` packages; it lists them as `ignoredDirtyPackages`. It has a new test. This also unblocks stopping an editor after PIE of a package world, which runs on Entry. | `Source/PinWrightRuntime/Private/Handlers/Editor/EditorQuitHandler.cpp:151` (registered description), `Public/Handlers/Editor/EditorQuitPolicy.h`, `Private/Tests/EditorOps/TestEditorQuitPolicy.cpp` (all in `git diff --stat`) |
| `editor_run_tests` has no xvfb / private display option | Open (gap 20). `offscreen` mode needs no X server (`-RenderOffscreen` with SDL's dummy driver), so `visible` mode is the only one that lacks a display choice. | `Content/Python/mcp_proxy.py:446-500`, `:248`; `Content/Python/pinwright_supervisor.py:293-311` |
| sdf compile speed | Being fixed, uncommitted. `sdf reduce=` simplifies 40x40-column blocks in parallel, about 10x faster per the CHANGELOG entry. Measured today in the running editor: `model.validate` on a 16-20k triangle tile takes 1.4-2.1 s, so all 168 tiles take about 5-6 minutes serially. Gap 6 remains: one call per tile. | `Source/PinWrightGeometry/Private/Model/PwModelSdf.cpp` (+1632 lines uncommitted), `CHANGELOG.md` diff, measurements above |

## Not checked

- No compile, landscape creation, placement, capture, `image.*` call (they write files) or benchmark was run: they all
  write or need a running PIE/`-game`. Gap 1's claim that fov cannot be set is from the parameter list, not from a
  failed shot.
- Whether `foliage.add_instances` and `spatial.ground_instances` keep the foliage ledger consistent was not checked.
- Vulkan GPU timing on this Linux host is unmeasured; gap 3's fix must prove its GPU numbers there.
- Steam Deck itself: nothing here measures Deck hardware; a 1280x800 Low run on the dev machine is a proxy.
