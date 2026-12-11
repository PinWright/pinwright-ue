---
name: mcp-version-matrix
description: Drive the PinWright plugin to a green compile + automation suite on every installed UE version (5.5-5.9), on Windows or Linux, one version at a time, windowless, as a background Workflow — front-loading a primary version, fixing each host to green, and pushing one commit per version to a local hub repo's master until all versions are green at one commit; a human then promotes the hub to GitHub. Use when the user says "mcp-version-matrix", "fix all UE versions", "test against every engine version", "version matrix", "make all versions green", or asks to compile+test the plugin across the whole UE matrix.
---

# MCP Version Matrix

Take the PinWright plugin to green stdio-connector unit tests + a clean compile + green automation suite + a
clean Rocket packaging gate on **every installed UE version** (5.5-5.9), on Win64 or Linux, as a background
Workflow. Builds are machine-serial on one box, so the run processes **one version at a time**: it syncs that
version's host clone to the local hub's `master`, then runs the Python connector's unit tests on that engine's bundled interpreter, builds,
tests, and packages it to green with the editor running in **`offscreen`** mode (`-RenderOffScreen`, real RHI), then pushes
**one commit per version** to the hub's `master` so the other clones inherit the fix on their next sync. It front-loads a primary version (default 5.8) so version-agnostic fixes land once and propagate, then
walks the rest newest-to-oldest and defers 5.9 to the very end (order: 5.8, 5.7, 5.6, 5.5, 5.9), then
converges to an all-green cross-version fixpoint. Once every non-blocked version is green at one commit, a
final **Fab artifacts** phase stages a Fab-ready zip per green version (staging only, no compile; Windows only).

The run is **finite and git-resumable**: the only durable state is the hub. Relaunching with the same args
re-derives the remaining work from git and converges — so a session/message-limit death is survivable.

## The local hub

The matrix never pushes to GitHub or any other remote host. Every host's `Plugins/PinWright` is a clone whose
`origin` is one **local bare repo, the hub**, and every per-version commit is pushed to the hub's `master`. Nothing
reaches GitHub until the matrix has passed: after the fixpoint a human reviews the hub's `master` and promotes it.

Set it up once per box (the paths are examples):

```
git clone --bare https://github.com/PinWright/pinwright-ue.git <hub>    # or push the branch under test into a fresh bare repo
git clone <hub> <hostsRoot>/<hostPrefix>58/Plugins/PinWright            # one clone per host, origin = the hub's plain path
```

Use the hub's plain filesystem path as `origin` (not a `file://` URL) and leave no `pushurl` override:
preflight and every commit step resolve both `origin` URLs with `git -C <url> rev-parse --absolute-git-dir`
and refuse (`fatal`) unless they land on the hub.

**Promotion (human, after `stop_reason: fixpoint`):** `git -C <hub> fetch <github url> master`, then
`git -C <hub> log --oneline FETCH_HEAD..master` to review what the hub adds, then
`git -C <hub> push <github url> master`. The run never does this step.

## Preflight (main conversation)

- **One matrix run per box.** This run owns the editor + build slot for every host it touches. Do not start
  it while CI is building, or while another UE build/editor for these hosts is live — UBT's machine-global
  mutex and the editor instance lock will collide.
- The MCP need not be connected up front; the run never talks to the editor over MCP, and each leg leaves
  its host editor down when it finishes.

## Launch (background workflow)

Invoke the **Workflow** tool with:
- `scriptPath`: `<host project>/.claude/skills/mcp-version-matrix/mcp-version-matrix.workflow.js`
- `args`:
  - `hostsRoot` (**required**) — directory holding the per-version host projects.
  - `hostPrefix` (**required**) — their common name prefix: version `5.6` uses `<hostsRoot>/<hostPrefix>56`
    with `<hostPrefix>56.uproject` and `Plugins/PinWright` inside (e.g. `PwHost55` ... `PwHost59`). Make each
    host a blank project from that engine's `TP_Blank` template, with PinWright's optional engine plugins
    (the `Plugins[]` entries of `PinWright.uplugin`) enabled so every integration sub-module compiles in,
    plus the engine's experimental `MoverExamples` plugin (the mannequin test fixtures load its
    `/MoverExamples/Characters/Mannequins/...` content; UE enables its `Mover` dependencies), and
    `Plugins/PinWright` a real git clone of the hub on `master`. A C++ host (one with a
    `Source/<hostPrefix><nn>Editor.Target.cs`) builds that target, like `editor_build`; a content-only host
    builds `UnrealEditor -Project=`. On a **source-built** engine use a C++ host, so the build writes into
    the host and plugin rather than the engine's own binaries. Set each `.uproject`'s `EngineAssociation` to
    the name the engine is registered under. There is no default: a baked-in checkout path would only ever be
    right on one machine.
  - `hub` (**required**) — the local bare repo every host clone's `origin` points at (see **The local hub**).
  - `platform` (`"Win64"` or `"Linux"`) — default: `Linux` when `hostsRoot` starts with `/`, else `Win64`.
    It picks the engine binaries, `Build.bat` / `Linux/Build.sh`, the bundled Python, the packaging script,
    the shell the agents use (PowerShell / bash) and their process checks.
  - `engineRootTemplate` (default `C:\UE_{version}` on Win64, `/opt/UE_{version}` on Linux) — engine install
    per version; `{version}` is substituted.
  - `protoDir` (optional) — directory holding this skill's fix protocols; defaults to the skill source in
    the `primary` version's plugin clone (`Plugins/PinWright/.polyskill/skills/mcp-version-matrix`).
  - `primary` (default `"5.8"`) — the front-load version greened first.
  - `deferLast` (default `"5.9"`) — the version held back to the very end. Everything between `primary`
    and `deferLast` runs newest-to-oldest, so the deepest compat drift (oldest engines) is hit while there
    is still cycle budget, and the newest engine — the baseline the code is written against — is the final
    cheap confirmation.
  - `maxCyclesPerVersion` (default `20`) — compile/test cycle cap before a version is declared BLOCKED.
  - `versions` (optional) — explicit candidate list; default is the full `5.5`-`5.9` matrix. A version whose
    engine or host is not on the machine is **skipped** in preflight and returned under `skipped`; that is not
    a failure and not `blocked`.
  - `maxRegressions` (default `3`) — a version that regresses this many times is treated as non-converging
    ping-pong and hard-fails the run.
  - `emitFabZips` (default `true` on Win64): after the fixpoint, stage a Fab-ready zip per green version
    (staging only, no compile). Pass `false` to skip the Fab artifacts phase. `package-fab.ps1` is PowerShell,
    so on Linux the phase never runs (`fabZips: []`; `true` only logs that it was skipped).
  - `packageEditorOnly` (default `false`): the packaging gate compiles the editor target only
    (`-EditorOnly`, BuildPlugin `-NoTargetPlatforms`). For an engine with no game-target binaries to link
    the plugin's runtime module against, typically a source build that never built `UnrealGame`.
  - `skipPackageVersions` (default `[]`): versions that skip the packaging gate, e.g. `["5.8"]`. Pytest,
    compile and the full suite still run and still gate green. For a host where the Rocket `BuildPlugin`
    cannot finish (on a source-built engine it can rebuild the whole editor, for hours). Such a version's
    result carries `packageSkipped: true` (and `gatePassed: false`), and the run's return lists it under
    `packageSkipped`: it is green **without** a packaging pass, never a packaging pass.

Example (Linux, two source-built engines registered as `5.8` / `5.9`):

```json
{"hostsRoot": "/work/pw-hosts", "hostPrefix": "PwHost", "hub": "/work/pinwright-hub.git",
 "engineRootTemplate": "/work/UE_{version}", "versions": ["5.8", "5.9"], "packageEditorOnly": true}
```

After editing the skill sources under `.polyskill/`, re-run `npx --yes polyskill` in
`Plugins/PinWright/.polyskill/` to regenerate the compiled copies (under the host's `.claude/skills/` and
`.agents/skills/`) the `scriptPath` above points at.

Report the task id, then **begin supervision** — do not fully return control; keep the run alive per
"Supervision" below until it reaches the fixpoint, hard-fails, or the user stops it.

## Connector compat gate (bundled Python)

Before COMPILE, the per-version agent runs the stdio MCP connector's unit tests on **that engine's bundled
Python**, which it locates per engine because the folder moved: `Engine/Binaries/ThirdParty/Python3/<Platform>/`
(3.11, UE 5.5-5.8) became `Python3/3.13/<Platform>/` (3.13, UE 5.9.0); the interpreter is `python.exe` on
Win64 and `bin/python3` on Linux. The same interpreter runs the supervisor and `check_suite_log.py`. The step
runs `python -m unittest discover` under `Content/Python/tests`, teed to
`Saved/Logs/mcp-version-matrix-pytest.log`.
This proves `mcp_proxy.py` imports and passes stdlib-only on every supported UE version — a non-stdlib import
or syntax the bundled interpreter rejects fails the run; passing on 3.13 is as green as passing on 3.11. The
agent fixes `Content/Python` (keeping it stdlib-only and still running on 3.11, the oldest bundled
interpreter) and re-runs; the fix is committed like any source change. It **gates green**
(`pyTestsPassed`), so a version whose connector tests fail is `blocked`, not green. The step is fast (no editor,
no plugin DLL) and runs before the expensive compile so a broken connector fails early.

## Packaging gate (Fab parity)

After a version's suite is green, the per-version agent runs the **Rocket packaging gate**:
`scripts/package-prebuilt.ps1` (Win64) or its twin `scripts/package-prebuilt.sh` (Linux, same parameters)
drives RunUAT `BuildPlugin -Rocket` with `-StrictIncludes` and tees the output to
`Saved/Logs/mcp-version-matrix-package.log`. Only the **test-stripped staged tree** (the
`scripts/release-manifest.json` file set) is compiled, so the gate sees exactly the file set Fab would. The
`.sh` stages that set itself; `package-fab.ps1`'s text and publicity validations run only on Windows.

The gate **fails** on any plugin-attributable warning in the log: a compiler warning (MSVC `warning C####`,
clang `warning: ... [-W...]`) under the staged plugin tree, any `deprecated` warning (even from an engine header, since only plugin TUs compile here), or a UBT
descriptor warning naming `Plugin 'PinWright'`. Strict-includes / unity-hidden **compile** errors that only the
Rocket build surfaces are fixed and fed back through COMPILE. A warning-only fix (a version-guarded API swap, a
header switch, or a `.uplugin` descriptor entry) still counts as a real change and still produces that
version's per-version commit.

A version in `skipPackageVersions` never runs the gate; report it as "packaging skipped", not as passed.

## Supervision (you, the main conversation, after launch)

There is no separate supervisor process — you are it. The run is long (a full cold matrix is hours), so watch
it two ways: **on the task's completion notification** (authoritative — it carries the return value with
`stop_reason`), and with a **periodic progress check** (every ~15 min via `CronCreate`, or `ScheduleWakeup` /
`/loop`). The workflow already retries transient agent deaths in-script; supervision is the outer layer for
when the whole task dies.

### Reading progress (durable signals only)

The background Workflow is **not** a `TaskGet`/`TaskList` task — calling those returns "task not found". Read
progress from durable state instead:
- **Active leg:** Windows `Get-CimInstance Win32_Process -Filter "Name='cl.exe' or Name='UnrealEditor.exe' or Name='UnrealBuildTool.exe'"`; Linux `ps -eo pid,etime,args | grep -E '[U]nrealEditor|[U]nrealBuildTool|[c]lang'` — the `<hostPrefix><NN>` in a command line is the active version (`PwHost55`→5.5 … `PwHost59`→5.9). A compiler swarm (`cl.exe` / `clang++`) = compiling; an `UnrealEditor` on that host = running the suite; neither = the agent is fixing between cycles. Ignore `-fuzz` hosts (separate `mcp-fix-workflow` runs).
- **PACKAGE phase:** the Rocket packaging gate shows up as AutomationTool / UnrealBuildTool processes plus a
  compiler swarm under the scratch root (`C:\ea_pkg_tmp_mtx` on Windows, `<host>/Saved/mcp-matrix-pkg-tmp` on
  Linux; **not** the host's plugin clone), writing `<host>/Saved/Logs/mcp-version-matrix-package.log`. This is
  normal progress on a green version, not a stall.
- **Greens landed:** `git -C <hub> log master --oneline | grep version-matrix` — one `version-matrix: UE <v> green` commit per version that needed a fix. A version that passed with **no** fix (e.g. 5.7, kept healthy by the fuzz loop) produces no commit — that's a clean pass, not a skip.
- **Liveness:** the newest file under the run's transcript dir (`<session>/subagents/workflows/<runId>/agent-*.jsonl`) — its mtime shows the run is moving. Optionally tail the active host's `Saved/Logs/mcp-version-matrix-build.log` (compile state) or `Saved/Logs/<hostPrefix><NN>.log` (suite state).
- **Stall:** newest transcript file unchanged ~25+ min AND no build/editor process for any matrix host → investigate (tail the active log). A long suite run (editor up, agent blocking on its wait) is **not** a stall.

### Classifying the completion (`stop_reason`)

- **`fixpoint`** (bounded-done) — every non-blocked version is green at one commit. **Stop, do not relaunch.**
  Report the `green` list (naming every `packageSkipped` version as green without the packaging gate), the
  `finalTip` (the hub's `master`), any `skipped` versions (engine or host not on
  this machine), and any `blocked` versions, and tell the user the hub is ready for them to promote (see **The
  local hub**); never push it yourself. If `blocked` is non-empty, surface each
  blocked version with its reason + cited log — those need a human (a genuinely un-greenable version, e.g. a
  removed engine API, or a `.Build.cs` error). The matrix is otherwise done.
- **`agent_died`**, an abnormal/killed end, or a failure mentioning *session limit* / *connection* —
  **Transient.** Relaunch the **same Workflow with the same args** (it resumes from git: already-green
  versions reconfirm fast via an incremental build, only behind/red versions get worked). **Thrash bound:**
  count only consecutive relaunches that make **no forward progress** (no new green version, no new commit on
  the hub's `master`); after **2**, stop and report — a human is needed.
- **`fatal`** — **Critical / unrecoverable.** **Do not relaunch.** The payload carries `fatalVersion`,
  `fatalPhase`, `reason`, and `logPath`/`excerpt`. Read the cited log, summarize the root cause for the user,
  and leave the run stopped. These are environment/state errors that recur for every relaunch: editor won't
  launch at all, an engine/host path vanished, disk/DDC failure, a clone whose `origin` is not the hub, a git
  push failure, an unreconcilable rebase, or non-convergence (ping-pong / tip-advance ceiling). The failing version's working tree is
  preserved for inspection.

## Stopping the run (main conversation)

When the user asks to stop:
1. **Disarm supervision first** — cancel the hourly re-check (exit `/loop` / drop the scheduled wakeup) so the
   deliberate stop is not classified as a transient crash and relaunched.
2. `TaskStop` the background task.
3. **Kill only the editors this run started** (at most the active leg's suite editor), never
   an editor the user has open for another project or the `-fuzz` hosts. OS-kill scoped by command line is the practical mechanism
   (the MCP is wired to only one editor): kill the `UnrealEditor` whose command line matches
   `<hostPrefix>5[5-9]` **and not** `fuzz` (Windows `Stop-Process` by PID, never a blanket
   `taskkill /IM UnrealEditor.exe`; Linux `kill` the PIDs from `pgrep -af '[U]nrealEditor.*<hostPrefix>5[5-9]'`,
   never `pkill` / `killall` by name). Re-query to confirm — `Get-CimInstance` can read stale for a beat (a
   "still running" list right after the kill is usually already-dead processes).

## Notes

- **Capped launches:** the per-version agent builds (C2) and runs the full suite (T1) through the capped,
  detached supervisor behind `editor_build` / `editor_run_tests` (`Content/Python/pinwright_supervisor.py`
  in that host's clone), via its multi-engine entry point `--spawn <request.json>` (`spawn_request`):
  the proxy tools always target the MCP client's own project and its `EngineAssociation`, never the other
  matrix engines. Same guarantees: 0.60-of-RAM cap (Windows Job Object, Linux `systemd-run --user` scope),
  below-normal priority, kill-on-close, detached (WMI on Windows, a new session on Linux),
  required `reason` and (suite) `mode`, the one-line `PINWRIGHT_JOB_RESULT` / `PINWRIGHT_SUITE_RESULT`
  verdict beside the log; the suite verdict comes from `check_suite_log.py`.
- **Offscreen:** the suite runs with `mode: offscreen` (the `-Cmd` twin on Windows, the plain `UnrealEditor` on
  Linux, with the `editor_run_tests` argv:
  `-RenderOffScreen -unattended -nopause -nosplash -nocefaccelpaint -ddc=InstalledNoZenLocalFallback`, real
  RHI; a full-suite verdict is taken in `offscreen` until renderer-dependent tests skip cleanly under
  NullRHI) and never `-log`, so no editor or console window appears. The build redirects to a log
  file. (See the workflow script for the exact launch.) `-ddc=InstalledNoZenLocalFallback` is required wherever
  IPv6 loopback is refused machine-wide: so the editor cannot reach ZenServer and the default DDC graph
  comes up with no writable node, aborting startup with "Unable to use default cache graph
  'InstalledDerivedDataBackendGraph'".
- **Git:** all commits go to the hub's `master` (each clone's `origin`), one per version's green-achievement,
  staging exact paths (never `add -A`). A later regression re-fix is a new commit, never an amend; the run
  never force-pushes master and never pushes anywhere but the hub.
- **Independent severities:** a single version that can't go green is recorded `blocked` and the run
  continues the others; only environment/state errors hard-fail the whole run (see `fatal` above).

## Known characteristics (observed in practice)

- **The fixpoint sweep is a long tail.** Every per-version commit advances the tip, so when the forward walk
  finishes, the loop re-verifies *all* earlier versions at the final tip — a full incremental-build + suite
  per version (~15-20 min each, ~1+ hour total) even though the substantive fixes are already pushed. A
  concurrent writer (e.g. the `mcp-fix-workflow` fuzz hosts) pushing to the hub's `master` keeps the tip moving
  and lengthens the sweep. For a fast, clean run, **pause other UE work on the box first**.
- **No idle-editor accumulation.** A finished leg leaves its host editor **down** - COMPILE stops it to
  unlock the plugin DLL and FINISH no longer relaunches it - so at most one matrix editor is up: the leg
  currently running its suite. (The old FINISH relaunch existed "so the MCP reconnects", but the matrix
  never uses the MCP; with several piled up the packaging gate ran at half compile parallelism and took
  twice as long.) If you want the MCP against a host afterwards, launch that host's editor by hand.
- **Concurrent builds serialize, they don't fail.** `-WaitMutex` queues a matrix build behind any other UE
  build on the box, so the run still completes — just slower.
- **Partial-stop result is durable.** Each version's fix is committed+pushed the moment it greens, so stopping
  mid-sweep keeps every landed fix; only the cross-version regression *confirmation* is lost.
- **Packaging roughly doubles per-version wall time.** The gate is a full from-scratch Rocket `BuildPlugin`
  (no incremental reuse), so each newly-green version pays a second full build on top of its editor build. Per-version commits may now include `PinWright.uplugin` when the gate needed a descriptor
  fix.
