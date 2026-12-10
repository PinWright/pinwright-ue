# performance

Scalability, CVar, and performance-capture helpers for the active editor or PIE session — apply baseline rendering settings, tune perf-related console variables, collect timing/stat data, and capture performance snapshots without editing asset content. Use `call("insights")` for trace capture and `call("system.console.search")` to discover CVar names before tuning them.

## CVar writes here cannot outlive the call

**Every `performance.*` verb that writes a console variable writes it at the priority that variable already carries, never at the default `ECVF_SetByCode`.** This matters because `IConsoleVariable::Set(Value)` defaults to `ECVF_SetByCode` = `0x0E000000`, six levels above the `ECVF_SetByScalability` = `0x02000000` that `Scalability::SetQualityLevels` — and therefore the editor's own *Settings → Engine Scalability Settings* panel — writes at. `FConsoleVariableBase::CanChange` is `NewPri >= OldPri`, so a single Code-priority write to a scalability CVar takes that quality group away from the human using the editor **for the rest of the session**, with no way to undo it short of a restart. Seven such CVars were reachable this way through `performance.apply_baseline_settings` and `performance.configure_texture_streaming` alone.

Writing at the CVar's existing priority is accepted unconditionally (the guard is `>=`, not `>`), never raises the priority, and never lowers it — so the write always lands and the user's panel keeps working. It is **not** the same as writing at `ECVF_SetByScalability`: that would be discarded outright for `r.VSync`, which `UGameUserSettings` writes at `ECVF_SetByGameSetting`, and the engine reserves Scalability priority for scalability-flagged variables.

The consequence for a caller: **a `performance.*` write is not sticky.** Anything at an equal or higher priority — a device profile, a project setting, the user's Scalability panel, a console line — can still change it afterwards. If you need a value to survive a scalability change, set the scalability level first with `performance.set_scalability` and tune after.

## No renderer (headless mode)

`performance.run_benchmark` needs a GPU renderer. In an editor launched with `-NullRHI` (mode `headless`, or a commandlet) it refuses with `RENDERING_UNAVAILABLE` before reading any parameter; the error data carries `method` and `renderingModes: ["offscreen", "visible"]`. Relaunch in mode `offscreen` or `visible`. A frame time measured without rendering would not describe the scene.

## See also

- [`performance-profiling`](performance-profiling.md) — the workflow these verbs serve: what to measure, in what order, and which of these numbers is allowed to conclude what. Read it before running an A/B; a non-interleaved before/after in a live editor measures machine drift, and a low percentile does not protect you.
- [`performance-profiling.headless-insights`](performance-profiling.headless-insights.md) — offline `.utrace` analysis without stalling the editor.
- [`insights`](insights.md) — recorded traces and offline timing breakdowns.

### performance.run_benchmark

**It measures frame cost, and it is the only `performance.*` verb that returns a measured quantity.** It runs in the editor, in PIE (the editor process measures its own frames, PIE included) and in a `-game` process started with `-PinWright` (reach it with `call`'s `instance`). After `warmupSeconds` of frame time (default 0) it samples every frame for `duration` seconds (default 5) and completes with one block per selected metric:

```json
{
  "requestedDurationSeconds": 10,
  "measuredDurationSeconds": 10.02,
  "warmupSeconds": 3.01, "warmupFrames": 92,
  "frameCount": 301,
  "frameTimeMs":    { "min": 29.1, "p50": 33.2, "p95": 36.0, "p99": 41.8, "max": 52.3, "mean": 33.3 },
  "gpuTimeMs":      { "min": 21.0, "p50": 24.4, "p95": 27.9, "p99": 30.2, "max": 33.0, "mean": 24.6 },
  "gameThreadMs":   { "...": "same six fields" },
  "renderThreadMs": { "...": "" },
  "drawCalls":      { "...": "" },
  "primitives":     { "...": "" },
  "memoryMB":       { "...": "" },
  "avgFps": 30.0,
  "metrics": ["frame", "gpu", "game", "render", "rhi", "drawcalls", "primitives", "memory"],
  "unavailableMetrics": [ { "metric": "rhi", "block": "rhiThreadMs", "reason": "no separate RHI thread runs here, ..." } ],
  "budget": { "frameTimeMs": { "p95": 33.3 }, "gpuTimeMs": { "p95": 30 } },
  "budgetPassed": false,
  "budgetFailures": [ { "metric": "frameTimeMs", "stat": "p95", "limit": 33.3, "measured": 36.0 } ],
  "csvPath": "/abs/Saved/Perf/low.csv", "csvWritten": true, "csvRows": 301,
  "statFileCaptured": false,
  "backgroundThrottle": { "throttledFrames": 0, "backgroundFrames": 0, "guardHeldFrames": 301, "throttleCPUWhenNotForegroundFrames": 0 },
  "warnings": ["No .uestats file: ..."]
}
```

**Metrics and their sources.** `metrics` selects any of `frame` (always sampled), `gpu`, `game`, `render`, `rhi`, `drawcalls`, `primitives`, `memory`; the default is all of them. They are the values `stat unit` reads, sampled once per frame: `frameTimeMs` is the frame delta; `gpuTimeMs` is `RHIGetGPUFrameCycles` (GPU 0); `gameThreadMs`, `renderThreadMs` and `rhiThreadMs` are `GGameThreadTime`, `GRenderThreadTime` and `GRHIThreadTime` (busy time, idle excluded); `drawCalls` and `primitives` are `GNumDrawCallsRHI` and `GNumPrimitivesDrawnRHI` (GPU 0); `memoryMB` is the process's used physical memory. Thread, GPU and draw values are published when a frame is drawn, so in each frame's sample they trail the frame time by one to two frames. A frame time near `gpuTimeMs` with lower thread times is GPU-bound; near `gameThreadMs` or `renderThreadMs`, CPU-bound on that thread.

**A metric that cannot be measured is never published as zeros.** A selected metric that read 0 on every sampled frame has no block; `unavailableMetrics` lists it with the reason. The usual ones: `rhi` where no separate RHI thread runs (the RHI work is then inside `renderThreadMs`), `gpu` where the RHI or driver records no GPU timestamps (or `r.GPUStatsEnabled` is 0), `game`/`render` when no viewport drew in the window. `render` and `rhi` are also withheld whenever more than one Slate window was visible during the run (the editor's Content Browser, a floating tab, a notification toast): the engine sets both once per window present, as the gap since the previous present, so the value left at frame end covers only the last window and reads a few microseconds. `stat unit` shows the same wrong number there. Close the extra windows or measure in a `-game` process. Which ones Vulkan on Linux publishes is measured per host, not assumed: read `unavailableMetrics` on the first run.

**Percentiles are nearest-rank, no interpolation** — every `min`/`p50`/`p95`/`p99`/`max` is a sample that was actually observed. Read the tail rather than `mean`: a stalling frame can only add time, so the mean hides exactly the spikes worth benchmarking for.

**`budget` is checked by the verb.** Give upper limits per result block and statistic, `{"frameTimeMs": {"p95": 33.3}, "gpuTimeMs": {"p99": 40}, "drawCalls": {"max": 2000}}`; a limit passes when the measured value is at or below it. The result carries `budgetPassed` and `budgetFailures` (`measured` over `limit`, or `reason: "unmeasured"` for a block in `unavailableMetrics`: a budget never passes on missing data). A budget block whose metric `metrics` does not select, an unknown block or statistic, or a non-number limit is refused up front with `INVALID_ARGUMENT`, as is an unknown metric name or a negative `warmupSeconds`.

**`csvPath` writes one row per sampled frame** (`frame` index plus one column per selected block, warmup frames excluded), project-relative or absolute. The result reports the absolute `csvPath`, `csvWritten` and `csvRows`; a write that fails is `csvWritten: false` with a warning, and the summary still stands.

**For a target-hardware check** set the quality first (`performance.set_scalability` with its default `persist: false`, so the shared editor is not left at that level after a restart), then measure with a warmup so streaming and shader compiles settle: `{"duration": 30, "warmupSeconds": 5, "budget": {"frameTimeMs": {"p95": 33.3}}, "csvPath": "Saved/Perf/run.csv"}` for a 30 fps target. Restore the level with `previousLevel` from the `set_scalability` response.

**Async.** The call returns a ticket; poll `system.job_status` with it, or send `_meta.progressToken` plus `Accept: text/event-stream` to block and stream. The measurement is on the ticket's result, not on the immediate response.

**Requested and measured are separate numbers.** Whole frames are sampled, so the window closes on the first frame that carries `measuredDurationSeconds` past `requestedDurationSeconds` and overruns it by up to one frame. `frameCount`, `avgFps` and every metric block describe the **measured** window. A `warnings` entry appears when the two differ by more than 10%.

**It never succeeds without numbers.** If no frame time could be observed the job **fails** with `FRAME_TIME_NOT_MEASURED`. It used to complete a successful job whose whole payload was `{captured:false}`; that shape is gone, and the regression test `PinWright.performance.run_benchmark.ReportsMeasurementOrFails` keeps it gone. A non-positive `duration` is refused up front with `INVALID_ARGUMENT`.

**`backgroundThrottle` says whether the numbers measure the editor's background throttle.** Each field counts sampled frames: `throttledFrames` where the engine's own decision (`UEditorEngine::ShouldThrottleCPUUsage`) capped the editor at 3 FPS, `backgroundFrames` where the editor was neither foreground nor focused, `guardHeldFrames` where PinWright's agent-activity guard held the throttle off, and `throttleCPUWhenNotForegroundFrames` where the effective *Use Less CPU when in Background* flag was on. Any `throttledFrames` adds a `warnings` entry: those frame times are the 3 FPS cap, not scene cost. See `performance-profiling` > *Background Throttling While An Agent Is Active*.

**The `.uestats` capture is a side artefact, not the measurement.** Where the engine still compiles the legacy stat-file capture in, one runs alongside and its path comes back as `statFilePath` with `statFileCaptured: true`. **UE 5.8 compiles it out** — `UE_ENABLE_STATS_FILE_DEPRECATED_IN_5_8` defaults to 0, so `stat startfile` no longer parses — and there `statFileCaptured` is `false` with a `warnings` entry saying so. The frame measurement is unaffected either way; for a full trace use `insights.start_session` / `insights.export_trace`.

**There is no `type` parameter.** It was declared, defaulted to `"all"`, read by nothing and validated by nothing — it advertised benchmark modes this verb has never had. Sending it now returns `UNKNOWN_PARAMS`.

**Its two siblings are not fixable the same way.** `performance.start_profiling` / `performance.stop_profiling` exist only to drive that legacy capture, so on UE 5.8 they correctly refuse with `NOT_SUPPORTED` rather than reporting a capture that cannot happen.

### performance.set_scalability

**Session only by default.** `persist` defaults to `false`: the `sg.*` levels apply to the running editor or game (the console-variable sinks run before the call returns, so cached render settings follow at once) and nothing is written to an ini. A low-quality perf run therefore cannot leave a shared editor at that level after its next restart. `persist: true` also saves the levels where the engine loads them at startup: the editor's `EditorSettings` ini (editor and PIE), or `GameUserSettings` in a game process; the response names it as `persistedTo`. `persisted` says which happened.

**Restore with `previousLevel`.** The response carries the single quality level the session had before the call (`-1` when the groups were mixed), so a measurement run ends with `set_scalability {level: previousLevel}`.

### performance.apply_baseline_settings

Sets a curated bundle of seven `r.*` render CVars for a `profile` of `"performance"`, `"quality"`, or `"balanced"` (default). It touches **no** `sg.*` group — `performance.set_scalability` is the verb for those — and the response says so with `scalabilityGroupsChanged: false`.

**Six of the seven CVars are scalability members even though no `sg.*` value moves.** `r.VSync`, `r.MotionBlurQuality`, `r.DepthOfFieldQuality`, `r.BloomQuality`, `r.ShadowQuality` and `r.MaxAnisotropy` all carry `ECVF_Scalability` and belong to the PostProcessQuality, ShadowQuality and TextureQuality groups; only `r.AllowHDR` does not. Reading `scalabilityGroupsChanged: false` as "this call left the user's scalability settings alone" was therefore a mistake the response invited: the field is literally true and materially incomplete. **`scalabilityCVarsPinned: false` is the field that answers it** — every write goes in at the CVar's existing SetBy priority, so the call cannot raise one above the editor's Scalability panel. See "CVar writes here cannot outlive the call" on `call("performance")`.

**`appliedCVars` reports what the CVar reads AFTER the write, not what was requested.** The two differ when the engine clamps a value, and when `CanChange` discarded the write because something already sits at a higher priority. Each entry is `{cvar, value}`.

**`r.VSync` is the one worth knowing about.** `UGameUserSettings::ApplyNonResolutionSettings` writes it at `ECVF_SetByGameSetting`, above this verb on a host that has applied game user settings — so on such a host the write is discarded and `appliedCVars` will report the value that survived, not the profile's.

### performance.configure_texture_streaming

Writes `r.TextureStreaming` from `enabled` (default true), `r.Streaming.PoolSize` from `poolSize` when that parameter is present, and optionally pushes the editor camera location into the streaming manager with `boostPlayerLocation`.

**`poolSize` is in MB and is only written when you pass it.** Omitting it leaves the pool alone rather than resetting it; `-1` is the engine's "default pool size" sentinel.

**`r.Streaming.PoolSize` is a TextureQuality scalability member**, so it is written at its existing SetBy priority and this call cannot pin it above the editor's Scalability panel. `r.TextureStreaming` is not scalability-flagged but takes the same write rule. See "CVar writes here cannot outlive the call" on `call("performance")`.

**The response is an acknowledgement, not a measurement.** It does not read the pool size back, and the streaming pool the engine actually uses is subject to `r.Streaming.UseFixedPoolSize` and platform limits. Read the effective value with `system.console.search` on `r.Streaming.PoolSize` if it matters.
