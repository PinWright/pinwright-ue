# effect

Runtime/editor preview helpers for transient visual effects in the active world — debug shapes, Niagara spawning, and cleanup of preview objects. Distinct from `call("niagara")`, which is the persistent-asset authoring surface; never use `effect.*` for Niagara system / emitter / renderer / parameter / module edits.

## Niagara effect systems

`effect.spawn_niagara` requires a real `systemPath` (a `NiagaraSystem` asset path). An empty path returns `INVALID_ARGUMENT`, a missing asset returns `SYSTEM_NOT_FOUND`, and a path to another asset class returns `INVALID_ASSET_TYPE` before any actor is spawned. The target is the active PIE world while PIE is running and the editor world otherwise. A requested `attachToActor` label is resolved in that same world before spawning; a missing parent returns `ACTOR_NOT_FOUND`, and a parent from another world returns `ATTACH_FAILED`, rather than silently creating an unattached or cross-world effect.

Before spawning, the verb uses the same bounded compile wait and engine-readiness predicate as the `niagara` namespace. Because spawning is the demand that on-demand compilation defers to, that wait also drains a compile request the asset only has queued — the state a system is left in when its compile was deferred at load, where nothing is actively compiling and no other verb clears the request. A timed-out, explicitly failed, or engine-unready compile returns `SYSTEM_NOT_COMPILED` with measured `compileStatus`, wait time, pending state, and the compile diagnostics block. `compileStatus` and `outstandingCompilationRequests` are measured with the same predicate the refusal is decided on; the nested `compile` block reports the wider GPU-inclusive queue. That drain is not free, and the verb exposes no `timeoutSeconds` to opt out of it: it can hold the game thread — every other agent on the editor with it — for as long as the compile takes, up to the shared 60 s ceiling. It also has a side effect on the open level, because `UNiagaraSystem::RequestCompile` ends by destructing an `FNiagaraSystemUpdateContext` over the system, which reinitializes every live component using it. Call `niagara.compile_status` first if you need to know whether a spawn will be instant or will compile. Per-script status can remain unverified after on-demand compilation; when `UNiagaraSystem::IsReadyToRun()` is true and the bounded wait is quiet, that diagnostic does not override the runnable engine state. It prepares the system, scale, `autoDestroy`, and requested attachment while automatic component activation is disabled, then registers and activates the component exactly once. Attachment failure returns `ATTACH_FAILED`; a missing component, wrong assigned system, unapplied auto-destroy/attachment state, or `IsActive() == false` returns `EFFECT_NOT_ACTIVE`. Post-spawn failures destroy the new actor through its target world before responding, including for PIE actors.

Success means those states were read back. The response includes the normal actor verification fields plus `systemPath`, `componentPath`, `systemAssigned`, `active`, `autoDestroy`, `autoDestroyMeasured`, `attached`, optional `attachmentParent`, `compileStatus`, `compileWaited`, `compileWaitedMs`, `compileTimedOut`, and `outstandingCompilationRequests`. Optional `rotation`, `scale`, `autoDestroy`, and `attachToActor` control placement and component lifetime. For a purpose-built ribbon/beam spawn use [`niagara.create_ribbon`](niagara.md); to spawn a light use [`lighting.spawn_light`](lighting.md).

If you have no specific system in mind, paste the stock engine template that ships with the Niagara plugin: `/Niagara/DefaultAssets/DefaultSystem`. To find a project-specific one instead, list candidates with `asset.search_assets {"classNames":["NiagaraSystem"]}` and validate with `asset.exists` before passing the path.

## Set a user parameter on a placed effect

`effect.set_niagara_parameter` writes one user parameter on a placed system's component: `parameterType` `Float` (number), `Int` (whole number; a fractional value is refused, not truncated), `Bool`, `Vector2` (`[x, y]` or `{x, y}`), `Vector` (`[x, y, z]` or `{x, y, z}`, also matches Position parameters) or `Color` (`[r, g, b(, a)]`). The name must be declared on the system with that type, else `PARAMETER_NOT_FOUND`; the override survives a reset. `allowPieWorld: true` looks the actor up in the running PIE world.

## Advance an active effect in bounded steps

Use `effect.advance_simulation` after resolving a placed Niagara actor when you need manual ticks without a capture. Pass `systemName` (or `actorName`) plus optional `steps` (a positive whole number from `1` through `10000`, default `1`) and `deltaTime` (finite, at least `0.0001` seconds, default `0.1`). The product of the actual float delta and the step count may not exceed `60` seconds. Non-finite, non-positive, fractional, or over-limit values are refused with `INVALID_PARAMS` before the actor is resolved; every limit error names the per-step, step-count, and total-duration limits.

On success the response includes `steps`, the actual float `deltaTime` passed to `AdvanceSimulation`, `requestedSeconds` (the requested delta multiplied by the step count), and `simulatedSeconds` (the Niagara system age delta measured around the call). If the measured age falls materially short, the response also includes `stoppedEarly: true` and `stopReason`: `no_controller`, `paused`, `complete`, `no_progress`, or `advanced_less_than_requested`. The verb is deferred to a safe point when a request arrives inside the editor's world tick because Niagara's manual ticks run synchronously on the game thread.

## Capture a short effect at one exact instant

Use `effect.step_and_capture` for a placed Niagara system that may finish between separate RPCs. It composes activation and the open-level capture into one synchronous operation: reset/activate the component, let the viewport warm-up converge while world time still runs, freeze the Niagara actor's world, call `AdvanceSimulation`, draw and read the final frame, then restore the previous world time dilation on every exit path. Exposure is deliberately resolved before the freeze because eye adaptation cannot converge while world time is stopped. With auto exposure, a warm-up that does not settle fails the call (`CAPTURE_FAILED`), because the frame would carry a half-adapted exposure. With a pinned exposure (`exposure: <ev100>` or `{mode: "fixed"}`) there is nothing to converge, so an unsettled warm-up is not an error: a bright, animating effect (a flash, spark streaks) keeps the frame mean moving while the warm-up draws. `effect.exposureSettledBeforeFreeze` still reports which happened.

Pass `systemName` (or `actorName`) and optionally `reset` (default `true`), then use one positive time form: `seconds` or whole `frames`; omitting both samples one frame. `deltaTime` is optional and defaults to `1/60`. In seconds mode the verb chooses enough uniform steps to target the requested age without exceeding the requested step delta; for example, `seconds: 0.2` uses twelve approximately 1/60-second steps. Its editor-world camera, output, view-mode, `subject`, `hideEditorSprites`, and `exposure` arguments use the same formats as `render.capture_open_level`; it deliberately does not accept `allowPieWorld`, because the named effect is resolved in the editor world. `seconds` and `frames` together return `INVALID_ARGUMENT`. `reset: true` (here and on `effect.activate_niagara`) rebuilds the system instance with `UNiagaraComponent::ReinitializeSystem`, so no particle of an earlier run survives into the new one; the engine's `Activate(true)` alone is `EResetMode::ResetSystem`, which keeps live particles and shows a re-fired burst doubled. User parameter overrides survive the rebuild.

Simulation work is bounded: the actual per-step delta must be at least `0.0001` seconds, the call may use at most `10000` steps, and the total simulated duration may be at most `60` seconds. These limits apply in both frames and seconds mode. A seconds request is also rejected when deriving uniform steps would exceed `10000` or reduce the effective per-step delta below `0.0001`. Limit violations return `INVALID_PARAMS` and name all three numeric limits.

The verb returns the normal open-level capture response plus `effect`. `steps` and `deltaTime` are the values actually passed to `AdvanceSimulation`; `requestedSeconds` preserves the requested logical age, while `simulatedSeconds` is the Niagara system age delta measured around the call. The compatible `sampledSeconds` field preserves the same requested logical age and can differ from `simulatedSeconds` when Niagara pauses, completes, or otherwise applies fewer ticks. In that case the block also includes `stoppedEarly: true` and the same `stopReason` categories. The block also records `timeMode`, `exposureSettledBeforeFreeze`, measured activation state when available, and the before/frozen/restored world-time values.

**Submit deferred Niagara render state before drawing.** `AdvanceSimulation` completes the manual game-thread ticks even while world time is frozen, but `UNiagaraComponent::MarkRenderDynamicDataDirty` queues the resulting render data for the world's end-of-frame pass. The capture therefore calls `UWorld::SendAllEndOfFrameUpdates()` before `SceneViewport::Draw()`; `FlushRenderingCommands()` alone cannot submit a world-side queue that was never sent, so hand-driven viewport captures must preserve this ordering.

`effect.particles` is the measured live state after the advance: `systemAge`, `complete`, `total` and `emitters[]` (`name`, `count`, `simTarget`, `state`, `countExact`; a GPU count read before its readback fence is `TotalSpawnedParticles` and `countExact: false`), `bounds` (component bounds, what culling uses: the system's fixed bounds when it sets them) and `particleBounds` (world-space box around every live CPU particle position plus each live GPU emitter's own bounds; absent when nothing is live; `particleBoundsFrom` = CPU positions read, `particleBoundsGpuEmitters` = GPU emitters added). Niagara has no dynamic bounds for GPU emitters and their positions never reach the CPU, so a GPU emitter contributes its emitter fixed bounds (component-local, transformed to world), which is tighter than a system-wide fixed box but still the authored box, not the particles. A tile with `total: 0` is an emission problem, not a camera one.

`velocity: {x, y, z}` (cm/s) moves the Niagara actor one step at a time while advancing (one `AdvanceSimulation` tick per move, because Niagara derives owner velocity from each tick's transform change), then puts it back; `effect.velocity` and `effect.emitterLocation` (where it was at the capture) are reported.

This is a single-instant placed-world capture. For isolated asset-preview time series use [`render.capture-time`](render.capture-time.md). For how auto and fixed exposure are measured, see [`render.capture-exposure`](render.capture-exposure.md).

## Debug shapes

`effect.draw_debug_shape` draws into the editor world's line batcher. Each shape draws with a fixed set of controls, and passing a control the shape would not use is refused with `INVALID_ARGUMENT` naming the controls that shape accepts — nothing is drawn. sphere: `size`, `scale`, `color`, `thickness`. box and plane: `size` or `boxSize` (not both), `rotation`, `scale`, `color`, `thickness`. circle: `size`, `scale`, `color`, `thickness`. line: `endLocation`, `color`, `thickness`. point: `size`, `scale`, `color`. coordinate: `size`, `rotation`, `scale`, `thickness` (axis colors are fixed). cylinder and arrow: `size`, `endLocation`, `scale`, `color`, `thickness`. cone: `direction`, `length`, `angle`, `scale`, `color`, `thickness`. capsule: `size`, `halfHeight`, `rotation`, `scale`, `color`, `thickness`.

`scale` is a non-negative multiplier on the shape's dimensions, never on `location` / `endLocation`. box and plane take `[x,y,z]` and multiply the half-extent per axis (`boxSize`, default `size` on every axis; plane default `[size, size, 1]`). Every other shape takes one uniform factor (a number, or an `[x,y,z]` with equal components) on its radius / size / axis length / cone `length` / capsule `halfHeight`; a non-uniform scale is refused, and line refuses `scale` because it has no dimension to scale. `boxSize` must be exactly three finite non-negative numbers.

Lifetime: `autoDestroy: true` (the default) draws lines that expire after `duration` seconds (default `5`; `0` = one frame). `autoDestroy: false` draws persistent lines that stay until `effect.clear_debug_shapes`; `duration` is refused with it. A negative or non-finite `duration`, `size`, `thickness`, `length`, `angle` or `halfHeight` is refused. The response echoes what was handed to the draw call: `scale` `[x,y,z]`, a `geometry` object (for example `extent` and `rotation` for box/plane, `radius` for sphere/circle/cylinder/capsule, `endLocation`, `length` / `angleDegrees` / `direction` for cone), `autoDestroy`, `persistent`, and `duration` for an auto-destroying shape only.

## Cross-cluster overlap

Particle authoring helpers such as `effect.add_*` are not part of the persistent Niagara asset workflow. Niagara systems, emitters, renderers, parameters, stack entries, and graph edits go through the read-first `niagara.*` workflow: `asset.dump` or `niagara.inspect`, then one individual `niagara.*` edit RPC, then `niagara.validate`.

## No renderer (headless mode)

`effect.step_and_capture` needs a GPU renderer. In an editor launched with `-NullRHI` (mode `headless`, or a commandlet) it refuses with `RENDERING_UNAVAILABLE` before reading any parameter; the error data carries `method` and `renderingModes: ["offscreen", "visible"]`. Relaunch in mode `offscreen` or `visible`.

## See also

- [`niagara`](niagara.md) for persistent Niagara systems, emitters, renderers, parameters, stack entries, and graph edits.
- [`render`](render.md) for open-level camera and image-output details shared by `effect.step_and_capture`.
- [`sequencer`](sequencer.md) for authored timeline playback and VFX driven from cinematics.

### effect.capture_sheet

One call, N instants of one Niagara system composed into a labelled contact sheet: an effect's onset, peak and dissipation, or an N x N grid over its lifetime, side by side. Each tile is an `effect.step_and_capture`.

Target: `systemName` (a placed actor label) or `systemPath` (a `NiagaraSystem` asset spawned through `effect.spawn_niagara` at `spawnLocation`, same compile wait and refusals, and destroyed when the call ends; the level's dirty flag is restored if it was clean). Exactly one is required.

**Instants.** One of:

- `grid: N` (1..8): N x N tiles at ages spread evenly over `timeRange: [start, end]` (0 < start <= end <= 60; default `[duration / N^2, duration]`), N columns, and a whole-sheet size `sheetWidth` x `sheetHeight` (default 1920 x 1080) from which the tile size is derived. `width` / `height` are refused with a sheet size; a sheet leaving tiles under 64 px is refused.
- `times` (1..64 seconds, each in (0, 60]).
- neither: `duration * [0.1, 0.35, 0.8]` (`duration` default 2 s) labelled `onset`, `peak`, `dissipation`.

`labels` overrides the captions (one per time; 3x5 font: letters, digits, `. - : /`); `T:<age>` is appended to every caption.

**Timeline.** `timeline: "single"` (default) resets once and carries the same run from tile to tile: every tile shows the same particles later in their life, so random spawn cannot make tiles disagree, and the world stays frozen between tiles. Times must increase. `timeline: "reset"` resets before every tile (any order; a non-deterministic emitter then shows different particles per tile unless it sets `Determinism` with a fixed `RandomSeed`). `warmup: true` (default) captures the first instant once and deletes it before the real tiles, because first-use GPU work (shaders, sim buffers) can leave the first capture of a run without the effect; the response's `warmup` block says whether it was captured and discarded, and a failed warm-up does not fail the call.

**Camera.** `location` + `rotation` as `render.capture_open_level`, or `orbit` around the emitter:

| `orbit` field | Meaning |
|---|---|
| `distance` | Camera distance from the focus, cm. Exactly one of `distance` or `fitBounds`. |
| `fitBounds` | `true` (= `"union"`, the default form) or `"tile"`. Before capturing, run the effect once through every tile age without drawing and measure `particleBounds` relative to the emitter (so motion does not widen them; component bounds only when no emitter is live). `union` (the default form): one fixed camera over the world-space box the effect covers across all ages (a moving emitter's whole path included), so every tile has the same framing, growth and travel read directly, and an early, small effect is small. `tile` (opt-in): each tile is fitted to its own age's box relative to the emitter and follows it, so every tile shows the particles large but camera and scale differ between tiles. The camera sits on the `yaw`/`pitch` view line through the box centre at the distance where the projected box reaches `fill` of the frame in its limiting dimension: the farthest projected corner lies `fill` x half-width or `fill` x half-height from the frame centre. `ERR_BOUNDS_EMPTY` when nothing was measured. The `fitBounds` block reports `mode`, the emitter-relative and world union boxes, `fill` and the per-tile `distances`. The camera is not tested for occlusion: geometry between it and the effect (a rock, a post) shows in the tile, so pick `yaw`/`pitch` with an open line of sight. |
| `fill` | With `fitBounds`: 0.05..0.95, default 0.5, so the effect spans about half the frame in its limiting dimension (a long low trail is width-limited and reads short in height). |
| `yaw`, `pitch` | The camera's own rotation in degrees (default 0, -15): yaw 0 looks along +X, negative pitch looks down. |
| `targetOffset` | `{x, y, z}` added to the focus. |

With `distance` or `fitBounds: "tile"` the orbit follows the emitter, so with `velocity` every tile frames the emitter where it is at that age; `fitBounds: true` keeps one camera. Each tile row reports the `camera` it used and `boundsOnScreen` (`minX`, `minY`, `maxX`, `maxY` pixels and `widthFraction` / `heightFraction` of the tile covered by the projected `particleBounds`), so framing is checked by number: an effect at 0.02 of the frame is a framing problem even when its particle count is fine.

**PIE and runtime-only worlds.** A world that only exists at runtime (content a game loads into its own world, with the game's lighting and exposure) can be reviewed in PIE: start PIE, `editor.eject`, then pass `allowPieWorld: true`. `systemName` is then resolved in the PIE world, `systemPath` spawns there and is destroyed there, and every tile captures the ejected PIE viewport (the `render.capture_open_level` `allowPieWorld` contract, including its same-map rule). While PIE runs without `allowPieWorld`, a `systemPath` call is refused with `INVALID_ARGUMENT`, because the spawn would land in PIE while the tiles look in the editor world.

**Moving emitter.** `velocity: {x, y, z}` (cm/s) moves the emitter's actor one simulation step at a time while it advances (Niagara derives owner velocity from each tick's transform change, so trails, inherited velocity and spawn interpolation behave as in motion). The actor is put back at its start position when the call ends.

**Conditions.**

- `effectsQuality`: `low|medium|high|epic|cinematic` or `0..4`: the Niagara quality level this one system is evaluated at for the whole call. Every platform set of the system (system, effect type, emitters, emitter overrides, renderers) answers that level through its editor override delegate, the system's cached scalability is rebuilt, and the previous delegates come back afterwards, including the preview binding an open Niagara system editor's Scalability mode installs (that binding otherwise wins over any global level for its system). Nothing global changes: not `sg.EffectsQuality`, whose group also switches `r.MaterialQualityLevel` and makes the editor recompile materials until no frame settles, and not `fx.Niagara.QualityLevel`, so the rest of the engine renders at its own scalability. The `effectsQuality` block reports `requested`, the untouched `globalNiagaraQualityLevel`, `platformSetsPinned` and `emittersAllowed` (each emitter's measured enable state at the pinned level). Stateless emitters are not pinned.
- `parameters`: `[{name, type, value}]` user parameters set before the first tile through `effect.set_niagara_parameter` (same checks; an unknown name fails the call with that verb's error and the entry index).
- `viewMode`: any capture view mode for every tile (`shader_complexity`, `quad_overdraw` for particle overdraw, `unlit`, `lighting_only`, `wireframe`, ...); see [`render.view-modes`](render.view-modes.md).
- `exposure`: omit it to get the image the world's own post process and auto exposure give (the capture warm-up settles eye adaptation first; the tile's `viewport.exposure.ev100Equivalent` reports where it settled). Pin a fixed `ev100` only to compare runs, and take the value from that report for the same spot: a pinned value from another scene (for example `0` in a night-lit level) gives a dark or blown frame, not a different effect.
- `hideEditorSprites` and `cleanRender` default to `true` here: the actor icon sits on the emitter, and the grid, axis gizmo and other editor overlays draw over the ground under the effect (in a PIE viewport too). Pass `false` to see them.

**Reference and overlays.** `reference: <image path>` loads a design image, fits it into the tile size (aspect kept, dark bars) as the first tile captioned `referenceLabel` (default `REF`), and writes it as `<filename>_ref.png`, the same size as every tile, so [`image.compare`](image.compare.md) can diff it against any tile. `drawBounds: true` draws each tile's bounds box (yellow; particle bounds when measurable, else component bounds) and the emitter origin (cyan cross) on the sheet copy of the tile; perspective tiles with a known camera only, otherwise `boundsOverlayWarning` says why. `boundsOverlays` counts tiles that got a box.

**Output.** Tiles `<filename>_t<i>.png` (clean, no overlay) and the sheet `<filename>_sheet.png` in `Saved/Screenshots/OpenLevel/` (`filename` default `EffectSheet_<timestamp>`). The response carries `path` (the sheet), `width`, `height`, `tileWidth`, `tileHeight`, `columns`, `rows`, `timeline`, `systemName`, `transientSpawn`, and `tiles[]`: `index`, `label`, `seconds`, `path`, `imageStats` (luminance mean, variance, range, lit fraction), `camera`, and the tile's `effect` block from `effect.step_and_capture`, including `particles` (see there). A failed tile aborts the call with that tile's error code, `failedTile`, `failedSeconds` and the tiles captured before it.

```json
{"systemPath": "/Game/FX/NS_Dust", "spawnLocation": {"x": 0, "y": 0, "z": 50},
 "grid": 3, "timeRange": [0.1, 1.5], "orbit": {"fitBounds": true, "yaw": 30, "pitch": -20},
 "velocity": {"x": 400, "y": 0, "z": 0}, "parameters": [{"name": "User.Rate", "type": "Float", "value": 200}],
 "effectsQuality": "low", "reference": "Saved/Design/dust.png", "drawBounds": true,
 "filename": "dust_review"}
```

Time: one capture per tile plus the warm-up; a 3 x 3 sheet at 1920 x 1080 took ~12 s on the development host. Needs a GPU renderer (`RENDERING_UNAVAILABLE` under `-NullRHI`). Editor only; in a `-game` process use `effect.activate_niagara` / `effect.advance_simulation` and `editor.screenshot` (see [`game-mode`](game-mode.md)).

### effect.diagnose

One call answering "why is this Niagara effect not visible?" with measured facts and machine-readable findings. Content defects are success with `findings`; bad arguments and missing targets are RPC errors.

Target: `systemName` (placed actor label in the editor world, alias `actorName`) or `systemPath` (a `NiagaraSystem` spawned through `effect.spawn_niagara` at `spawnLocation`, destroyed when the call ends; the level's dirty flag is restored if it was clean). Exactly one, else `INVALID_ARGUMENT`; an unknown label is `SYSTEM_NOT_FOUND`.

Time: `seconds` (0..60, default 1) resets, activates and advances the effect with `deltaTime` steps (default 1/60, uniform step reduced to fit, at least 0.0001 s) before measuring, so the report describes it mid-life. This mutates the live effect; a placed effect that was inactive before is deactivated again (`restoredInactive: true`). `seconds: 0` measures the current state untouched. Out-of-range values are `INVALID_PARAMS`, checked before the target is resolved.

Response:
- `simulation`: `requestedSeconds`, `reset`, `steps`, `deltaTime`, `simulatedSeconds`, `stoppedEarly` / `stopReason` (as `effect.advance_simulation`).
- `component`: `registered`, `visible`, `hiddenInGame`, `actorHiddenInEditor`, `renderingEnabled`, `activeBefore`, `active`, `autoActivate`, `complete`, `paused`, `executionState`, `requestedExecutionState`, `age`, and `culling` (`allowScalability`, `registeredWithScalabilityManager`, `usingCullProxy`, plus the scalability manager's cached `culled`, `culledByDistance`, `culledByInstanceCount`, `culledByVisibility`, `culledByGlobalBudget`, `significance` when the component is registered with it).
- `scalability`: `niagaraQualityLevel` (`fx.Niagara.QualityLevel`), `effectsQuality` (`sg.EffectsQuality`), `systemAllowedAtQuality`, `effectType` path or null, `cullReaction`, `allowCullingForLocalPlayers`, `significanceHandler` class, `settings` (the system's scalability settings resolved for the active platform and quality: `cullByDistance`, `maxDistance`, `cullMaxInstanceCount`, `maxInstances`, `cullPerSystemMaxInstanceCount`, `maxSystemInstances`, `cullWhenNotRendered`, `maxTimeWithoutRender`, `cullByViewFrustum`, `maxTimeOutsideViewFrustum`), `cameraDistance`, `withinMaxDistance`.
- `emitters[]`: `name`, `enabled`, `allowedAtQuality`, `simTarget` (`cpu`/`gpu`), `calculateBoundsMode`, `fixedBounds`, `executionState`, `particleCount`, `countExact` (GPU counts are read after a render flush; `false` while the readback fence is pending or GPU shaders compile), `renderers[]` (`index`, `class`, `enabled`, `simTargetSupported`, `materials[]`: `assigned`, `path`, `defaultMaterial`, `blendMode`, `usageFlag` + `usedWith` + `autoSetUsageInEditor` for sprite / ribbon / mesh renderers, `compileErrors` for the current shader platform).
- `bounds`: component world `min`, `max`, `center`, `sphereRadius`, `systemFixedBounds`, `componentFixedBoundsOverride`, and `camera` (active level viewport: `location`, `rotation`, `projectionMode`, `distanceToCenter`, `centerInFront`, `inFrustum`, `horizontalFov`). The frustum assumes the viewport's FOV is horizontal (unconstrained aspect ratio).
- `findings[]`: `{code, message, emitter?, renderer?}`. Codes: `COMPONENT_NOT_REGISTERED`, `COMPONENT_HIDDEN`, `HIDDEN_IN_GAME`, `ACTOR_HIDDEN_IN_EDITOR`, `RENDERING_DISABLED`, `NOT_ACTIVE`, `SYSTEM_COMPLETE`, `NOT_AUTO_ACTIVATE`, `SIMULATION_STOPPED_EARLY`, `CULLED_BY_DISTANCE` (manager state, or camera beyond `maxDistance` with distance culling on), `CULLED_BY_SCALABILITY`, `SYSTEM_NOT_ALLOWED_AT_QUALITY`, `EMITTER_DISABLED`, `EMITTER_NOT_ALLOWED_AT_QUALITY`, `EMITTER_NOT_ACTIVE`, `NO_PARTICLES` (exact count 0), `GPU_COUNT_INEXACT`, `NO_RENDERERS`, `RENDERER_DISABLED`, `RENDERER_SIM_TARGET_UNSUPPORTED`, `DEFAULT_MATERIAL`, `MATERIAL_MISSING_USAGE_FLAG`, `MATERIAL_COMPILE_ERROR`, `BOUNDS_EMPTY`, `OUT_OF_VIEW`.
- `unmeasured`: dotted field name to the reason it is absent (no viewport, orthographic view, no live instance, engine version).

```json
{"systemPath": "/Game/FX/NS_Example", "spawnLocation": {"x": 0, "y": 0, "z": 100}, "seconds": 0.5}
```

```json
{"systemName": "PwEffectDiagnose_ab12", "transientSpawn": true,
 "simulation": {"requestedSeconds": 0.5, "reset": true, "steps": 30, "deltaTime": 0.0167, "simulatedSeconds": 0.5},
 "emitters": [{"name": "Sparks", "enabled": true, "allowedAtQuality": true, "simTarget": "gpu", "executionState": "active",
   "particleCount": 0, "countExact": true, "renderers": [{"index": 0, "class": "NiagaraSpriteRendererProperties", "enabled": true,
   "materials": [{"assigned": true, "path": "/Game/FX/M_Spark.M_Spark", "usageFlag": "bUsedWithNiagaraSprites", "usedWith": false, "compileErrors": []}]}]}],
 "findings": [{"code": "NO_PARTICLES", "message": "Emitter has 0 live particles.", "emitter": "Sparks"},
   {"code": "MATERIAL_MISSING_USAGE_FLAG", "message": "...", "emitter": "Sparks", "renderer": 0}]}
```

Needs a GPU renderer (`RENDERING_UNAVAILABLE` under `-NullRHI`). Editor only. `withinMaxDistance` is geometry against the editor camera; whether the scalability manager actually culled the component is `component.culling`, read from its cached state.
