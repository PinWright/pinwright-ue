// mcp-version-matrix — drive the PinWright plugin to a green compile + automation
// suite on every installed UE version (5.5-5.9), one version at a time, then push
// one commit per version to the local hub's master so the other host clones inherit
// the fix on their next sync. Nothing here pushes anywhere but the hub: a human
// promotes the hub's master to the public remote after the fixpoint.
//
// Single box => builds are machine-serial: exactly one version builds/tests at a
// time (a `for` over versions, awaited). The editor never shows a window
// (-RenderOffScreen). The run is finite and git-resumable: relaunching with the same
// args re-derives remaining work from git and converges to the all-green fixpoint.
// Win64 and Linux hosts: args.platform, else detected from hostsRoot.
//
// Sandbox: standard JS only (no fs/shell/Math.random/Date). Every effect is an
// agent(). The script owns sequencing + the fixpoint; agents own all shell + git.

export const meta = {
    name: 'mcp-version-matrix',
    description: 'Drive the PinWright plugin to green stdio-connector unit tests + compile + automation suite on every installed UE version (Win64 or Linux), serially and windowless, pushing one commit per version to a local hub repo, converging to an all-green cross-version fixpoint.',
    phases: [
        { title: 'Preflight' },
        { title: 'Versions' },
        { title: 'Fab artifacts' },
    ],
};

const opts = (args && typeof args === 'object') ? args
    : (typeof args === 'string' && args.trim()
        ? (() => { try { return JSON.parse(args); } catch (e) { return {}; } })()
        : {});

// Front-load version: greened first so version-agnostic fixes land once on
// the hub's master and the rest inherit them on sync (then only chase compat deltas).
const PRIMARY = opts.primary || '5.8';
// Deferred to the very end: the newest engine is the baseline the code is written
// against, so it is the cheapest confirmation and earns the least by running early.
// Going PRIMARY -> oldest first surfaces the deep compat drift while there is still
// cycle budget to fix it.
const DEFER_LAST = opts.deferLast || '5.9';
// Hard cap on compile/test cycles for one version before it is declared BLOCKED.
const MAX_CYCLES = (typeof opts.maxCyclesPerVersion === 'number' && opts.maxCyclesPerVersion > 0) ? opts.maxCyclesPerVersion : 20;
// A version that regresses (needs fixes again at a newer tip) more than this many
// times is cross-version ping-pong — hard-fail rather than spin.
const MAX_REGRESSIONS = (typeof opts.maxRegressions === 'number' && opts.maxRegressions > 0) ? opts.maxRegressions : 3;
// Every agent runs on Opus (override with args.model); never inherit the session model.
const MODEL = opts.model || 'opus';
// Optional explicit candidate list; default is the full 5.5-5.9 matrix. A candidate whose engine
// or host is missing is skipped in preflight and reported under `skipped`, never as a failure.
const CANDIDATES = Array.isArray(opts.versions) && opts.versions.length ? opts.versions : ['5.5', '5.6', '5.7', '5.8', '5.9'];

// One host project per engine version, laid out as <hostsRoot>/<hostPrefix><nn> with a matching
// <hostPrefix><nn>.uproject inside (a blank project with PinWright's optional engine plugins
// enabled, so every integration sub-module compiles in, plus MoverExamples, whose mannequin content
// the test fixtures load). The hub is the bare repo every host clone's origin points at. All three
// are mandatory: there is no canonical location, so a baked-in path would only fit one machine.
const HOSTS_ROOT = opts.hostsRoot;
const HOST_PREFIX = opts.hostPrefix;
const HUB = opts.hub;
if (!HOSTS_ROOT || !HOST_PREFIX || !HUB) {
    throw new Error('mcp-version-matrix: args.hostsRoot, args.hostPrefix and args.hub are required (host projects live at <hostsRoot>/<hostPrefix><nn>; hub is the local bare repo their Plugins/PinWright clones use as origin)');
}
const PLATFORM = opts.platform || (HOSTS_ROOT.startsWith('/') ? 'Linux' : 'Win64');
if (PLATFORM !== 'Win64' && PLATFORM !== 'Linux') {
    throw new Error(`mcp-version-matrix: args.platform must be "Win64" or "Linux", got ${JSON.stringify(PLATFORM)}`);
}
const WIN = PLATFORM === 'Win64';
const SHELL = WIN ? 'PowerShell' : 'bash';
const SEP = WIN ? '\\' : '/';
const join = (...parts) => parts.join(SEP);
// Engine installs, one per version; `{version}` is substituted.
const ENGINE_ROOT_TEMPLATE = opts.engineRootTemplate || (WIN ? 'C:\\UE_{version}' : '/opt/UE_{version}');
// After the matrix reaches its fixpoint, stage a Fab-ready zip per green version (staging only,
// no compile). package-fab.ps1 is PowerShell, so the phase runs on Win64 only; pass
// emitFabZips:false to skip it there too.
const EMIT_FAB_ZIPS = WIN && opts.emitFabZips !== false;
// Packaging gate: compile the editor target only (BuildPlugin -NoTargetPlatforms), for engines with
// no game-target binaries to link against (a source build that never built UnrealGame).
const PACKAGE_EDITOR_ONLY = opts.packageEditorOnly === true;
// Versions that skip the packaging gate (pytest, compile and suite still run). For a host where the
// Rocket BuildPlugin cannot finish, e.g. a source-built engine it rebuilds whole. Such a version can be
// green, but its result carries packageSkipped:true and is never a packaging pass.
const SKIP_PACKAGE = Array.isArray(opts.skipPackageVersions) ? opts.skipPackageVersions.map(String) : [];

// Per-version parameters, derived from the version string.
function paramsFor(v) {
    const nn = v.replace('.', '');
    const name = `${HOST_PREFIX}${nn}`;
    const engine = ENGINE_ROOT_TEMPLATE.replace('{version}', v);
    const host = join(HOSTS_ROOT, name);
    const clone = join(host, 'Plugins', 'PinWright');
    const logs = join(host, 'Saved', 'Logs');
    return {
        version: v,
        name,
        engine,
        editorExe: WIN ? join(engine, 'Engine', 'Binaries', 'Win64', 'UnrealEditor.exe') : join(engine, 'Engine', 'Binaries', 'Linux', 'UnrealEditor'),
        buildScript: WIN ? join(engine, 'Engine', 'Build', 'BatchFiles', 'Build.bat') : join(engine, 'Engine', 'Build', 'BatchFiles', 'Linux', 'Build.sh'),
        host,
        uproject: join(host, `${name}.uproject`),
        // A code host (one with a <name>Editor target) builds that target, like editor_build; a
        // content-only host builds UnrealEditor with -Project.
        editorTargetCs: join(host, 'Source', `${name}Editor.Target.cs`),
        clone,
        testLog: join(logs, `${name}.log`),
        buildLog: join(logs, 'mcp-version-matrix-build.log'),
        ubtLog: join(logs, 'ubt-mtx.txt'),
        packageLog: join(logs, 'mcp-version-matrix-package.log'),
        // Per-version BUNDLED Python: the stdio MCP proxy runs on it, so its unit tests must pass here to
        // prove the connector works stdlib-only on this UE version. Its folder moved: Python3/<Platform>/
        // (3.11, UE 5.5-5.8) became Python3/<python version>/<Platform>/ (3.13, UE 5.9.0), so the agent
        // locates it (locatePythonCmd) instead of this script hardcoding one path.
        pythonRoot: join(engine, 'Engine', 'Binaries', 'ThirdParty', 'Python3'),
        pyTestsDir: join(clone, 'Content', 'Python', 'tests'),
        pyTestLog: join(logs, 'mcp-version-matrix-pytest.log'),
        packageScript: join(clone, 'scripts', WIN ? 'package-prebuilt.ps1' : 'package-prebuilt.sh'),
        // The capped, detached supervisor behind the proxy's editor_build / editor_run_tests, driven
        // through its multi-engine entry point (`--spawn <request.json>`, see spawn_request in the
        // module): the proxy tools are bound to the MCP client's own project and EngineAssociation,
        // so they cannot build or test another engine's host. Run on the bundled Python; lives in the
        // clone, so it arrives with the S1 pull and is always the version under test.
        supervisor: join(clone, 'Content', 'Python', 'pinwright_supervisor.py'),
        checkSuiteLog: join(clone, 'Content', 'Python', 'check_suite_log.py'),
        buildRequest: join(logs, 'mcp-version-matrix-build.request.json'),
        suiteRequest: join(logs, 'mcp-version-matrix-suite.request.json'),
        // The supervisor writes its one-line verdict to <log>.result.txt.
        buildResult: join(logs, 'mcp-version-matrix-build.log.result.txt'),
        suiteResult: join(logs, `${name}.log.result.txt`),
        pkgOut: join(host, 'Saved', 'mcp-matrix-pkg'),
        // Windows: a short root keeps BuildPlugin's deep intermediate paths under MAX_PATH.
        scratchRoot: WIN ? 'C:\\ea_pkg_tmp_mtx' : join(host, 'Saved', 'mcp-matrix-pkg-tmp'),
    };
}

// Directory holding this skill's fix protocols, handed to agents by path rather than pasted.
// Defaults to the skill source inside the primary version's plugin clone; override with
// args.protoDir when the skill is invoked from a different location.
const PROTO_DIR = opts.protoDir || join(HOSTS_ROOT, `${HOST_PREFIX}${PRIMARY.replace('.', '')}`, 'Plugins', 'PinWright', '.polyskill', 'skills', 'mcp-version-matrix');

// --- Shell snippets: the only platform-specific text the agents see ---
// Run an executable with arguments and print its exit code as EXIT=<n>.
function runCmd(exe, ...argv) {
    return WIN
        ? `& '${exe}' ${argv.map((a) => `'${a}'`).join(' ')}; "EXIT=$LASTEXITCODE"`
        : `"${exe}" ${argv.map((a) => `"${a}"`).join(' ')}; echo "EXIT=$?"`;
}
// Write a JSON request file (JSON.stringify output, so no quote of the shell's own appears in it
// except an apostrophe inside a path, which the PowerShell literal doubles).
function writeJsonCmd(path, obj) {
    const text = JSON.stringify(obj);
    return WIN
        ? `Set-Content -LiteralPath '${path}' -Encoding utf8 -Value '${text.replace(/'/g, "''")}'`
        : `cat > '${path}' <<'PW_REQUEST_EOF'\n${text}\nPW_REQUEST_EOF`;
}
// Print the bundled interpreter's path: <root>/<Platform>/ first, then <root>/<python version>/<Platform>/.
function locatePythonCmd(p) {
    return WIN
        ? `Get-ChildItem -Path "${p.pythonRoot}" -Filter python.exe -Recurse -Depth 2 | Where-Object { $_.Directory.Name -eq 'Win64' } | Sort-Object { $_.FullName.Length } | Select-Object -First 1 -ExpandProperty FullName`
        : `ls -d "${p.pythonRoot}/Linux/bin/python3" "${p.pythonRoot}"/*/Linux/bin/python3 2>/dev/null | head -n 1`;
}
const tailCmd = (file, n) => (WIN ? `Get-Content "${file}" -Tail ${n}` : `tail -n ${n} "${file}"`);
const catCmd = (file) => (WIN ? `Get-Content "${file}"` : `cat "${file}"`);
// Block on a pid for up to 9.5 min; the caller repeats it until the pid is gone.
const WAIT_STEP = WIN
    ? 'run Wait-Process -Id <supervisorPid> -Timeout 570. If it throws a timeout (still running), run the EXACT same Wait-Process again; repeat until it returns. "Cannot find a process" means it has already finished.'
    : 'run timeout 570 tail --pid=<supervisorPid> -f /dev/null; echo "WAIT=$?". WAIT=124 means still running: run the EXACT same command again; repeat until it prints WAIT=0 (the pid is gone, also immediately when it had already finished).';
function stopEditorStep(p) {
    return WIN
        ? `stop the UnrealEditor.exe whose command line contains "${p.host}" (Get-CimInstance Win32_Process filter, Stop-Process by that PID). NEVER a blanket taskkill /IM UnrealEditor.exe. Wait until it exits.`
        : `list the editors of THIS host with pgrep -af '[U]nrealEditor.*${p.uproject}' (the [U] keeps the pgrep's own shell out of the match), kill each listed PID (SIGTERM; SIGKILL only if it is still alive after 60 s), and wait until it exits (timeout 120 tail --pid=<pid> -f /dev/null). NEVER pkill / killall by name: other sessions' editors share this machine.`;
}

// Retry an agent() that died on a TRANSIENT failure — the runtime returns null
// after its own API-level retries (e.g. "Connection closed mid-response"). A fresh
// agent re-runs the same step; a returned object passes straight through.
async function agentOrRetry(make, tries = 3) {
    let r = null;
    for (let i = 0; i < tries; i++) {
        r = await make();
        if (r) return r;
        if (i + 1 < tries) log(`agent died (transient); retrying (attempt ${i + 2}/${tries})`);
    }
    return r;
}

const preflightSchema = {
    type: 'object', required: ['status', 'order', 'tip'],
    properties: {
        status: { type: 'string', enum: ['OK', 'FATAL'] },
        order: { type: 'array', items: { type: 'string' } },     // eligible versions, primary first
        tip: { type: 'string' },                                 // origin/master HEAD SHA
        skipped: { type: 'array', items: { type: 'object', properties: { version: { type: 'string' }, reason: { type: 'string' } } } },
        reason: { type: 'string' },
        note: { type: 'string' },
    },
};

// The per-version build-test-fix agent's structured result.
const btSchema = {
    type: 'object', required: ['status'],
    properties: {
        status: { type: 'string', enum: ['OK', 'BLOCKED', 'FATAL'] },
        green: { type: 'boolean' },              // true only after a passing Python-connector run AND a final clean full-suite run AND a clean Rocket packaging gate (unless packageSkipped)
        pyTestsPassed: { type: 'boolean' },      // mcp_proxy.py unit tests green under THIS version's bundled Python, stdlib-only
        tipBuiltAgainst: { type: 'string' },     // origin/master HEAD after the agent's pull --rebase
        touched: { type: 'array', items: { type: 'string' } },  // plugin source paths edited (empty if already green)
        cyclesRun: { type: 'number' },
        gatePassed: { type: 'boolean' },         // true after the Rocket packaging gate scanned clean (false when it was skipped)
        packageSkipped: { type: 'boolean' },     // true when the version is in skipPackageVersions: the gate never ran
        packageLogPath: { type: 'string' },      // the Rocket/BuildPlugin log for the supervisor
        packageWarnings: { type: 'array', items: { type: 'string' } },  // distinct plugin-attributable warning sites the gate fixed
        reason: { type: 'string' },              // for BLOCKED/FATAL
        phase: { type: 'string' },               // sync | pytest | compile | test | package (where a FATAL happened)
        logPath: { type: 'string' },             // cite the build or test log for the supervisor
        excerpt: { type: 'string' },             // salient error lines
        summary: { type: 'string' },
    },
};

const commitSchema = {
    type: 'object', required: ['status'],
    properties: {
        status: { type: 'string', enum: ['OK', 'FATAL'] },
        committed: { type: 'boolean' },
        pushed: { type: 'boolean' },
        newTip: { type: 'string' },              // origin/master HEAD after push (or the unchanged tip)
        reason: { type: 'string' },
        logPath: { type: 'string' },
        excerpt: { type: 'string' },
        note: { type: 'string' },
    },
};

// The per-version Fab-zip agent's structured result (post-fixpoint, staging only).
const fabZipSchema = {
    type: 'object', required: ['status'],
    properties: {
        status: { type: 'string', enum: ['OK', 'FAILED'] },
        zipPath: { type: 'string' },             // the staged Fab zip on success
        reason: { type: 'string' },              // failure text (reported only; never un-greens the version)
        logPath: { type: 'string' },
    },
};

// Proof that a clone's origin is the hub, the same three commands in preflight and before each push.
function hubCheck(clone) {
    return `git -C "${clone}" remote get-url origin and git -C "${clone}" remote get-url --push origin must each name the hub: for each URL, git -C "<url>" rev-parse --absolute-git-dir must print the same directory as git -C "${HUB}" rev-parse --absolute-git-dir (a URL that is not a local path, e.g. a GitHub remote, fails this check)`;
}

function preflightPrompt() {
    const table = CANDIDATES.map((v) => {
        const p = paramsFor(v);
        return `  ${v}: engine "${p.engine}", editor "${p.editorExe}", uproject "${p.uproject}", clone "${p.clone}"`;
    }).join('\n');
    return `Preflight for the PinWright cross-version test matrix (${PLATFORM}). Run ${SHELL}. Read-only except a git fetch.

Candidate versions and their paths:
${table}
Local hub (bare git repo every clone's origin must point at): ${HUB}

1. ELIGIBILITY: a candidate is eligible only if its engine root, editor binary AND host uproject all exist on disk. Record every other candidate as skipped with the reason ("engine not installed: <path>" / "host missing: <path>"). A skipped version is NOT a failure: never return FATAL for it.
2. HUB: git -C "${HUB}" rev-parse --is-bare-repository must print true. If the hub is missing or not bare -> return status FATAL with the reason.
3. CLONES: for each eligible version, confirm "<clone>${SEP}.git" exists, the clone is on branch master (git -C "<clone>" rev-parse --abbrev-ref HEAD), and its origin is the hub: ${hubCheck('<clone>')}. A missing clone, a clone off master, or an origin that is not the hub is a setup error for the whole run -> return status FATAL with the reason and the offending clone path. This run must never push anywhere but the hub, so do NOT "fix" a remote yourself.
4. TIP: in ONE eligible clone, run git -C "<clone>" fetch origin, then read git -C "<clone>" rev-parse origin/master — that SHA is the current tip. If the fetch fails, return status FATAL with the git error.
5. ORDER: return the eligible versions ordered as (a) "${PRIMARY}" FIRST if eligible, then (b) every remaining eligible version EXCEPT "${DEFER_LAST}", DESCENDING by version number (newest to oldest), then (c) "${DEFER_LAST}" LAST if eligible. "${DEFER_LAST}" must never appear anywhere but the very end, and "${PRIMARY}" never anywhere but the very front. With the whole 5.5-5.9 matrix eligible and the defaults, that is exactly: 5.8, 5.7, 5.6, 5.5, 5.9. If "${PRIMARY}" is not eligible, drop step (a) and keep the rest. If "${PRIMARY}" and "${DEFER_LAST}" are the same version, it goes first and is not repeated at the end.

Return {status:'OK', order:[...], tip:'<sha>', skipped:[{version,reason}], note} on success, or {status:'FATAL', reason, ...} if no version is eligible or a hub/clone/git problem blocks the whole run. Do NOT build anything.`;
}

function buildTestPrompt(p, regressing) {
    const buildRequest = {
        kind: 'command', reason: `version-matrix C2 build on UE ${p.version}`, launchedBy: 'mcp-version-matrix', outputPath: p.buildLog,
        argv: [p.buildScript, '<TARGET>', PLATFORM, 'Development', `-Project=${p.uproject}`, '-WaitMutex', '-NoHotReloadFromIDE', `-Log=${p.ubtLog}`],
    };
    const suiteRequest = {
        kind: 'suite', reason: `version-matrix T1 full suite on UE ${p.version}`, launchedBy: 'mcp-version-matrix', mode: 'offscreen',
        uproject: p.uproject, editorExe: p.editorExe, filter: 'PinWright', logPath: p.testLog,
        extraArgs: ['-PinWrightTestGcEvery=25', '-PinWrightTestMemoryWatermark=0.55'],
    };
    const pytestCmd = WIN
        ? `& "<PY>" -m unittest discover -s "${p.pyTestsDir}" -p "test_*.py" 2>&1 | Out-File -FilePath "${p.pyTestLog}" -Encoding utf8; "EXIT=$LASTEXITCODE" | Out-File -FilePath "${p.pyTestLog}" -Append -Encoding utf8`
        : `"<PY>" -m unittest discover -s "${p.pyTestsDir}" -p "test_*.py" > "${p.pyTestLog}" 2>&1; echo "EXIT=$?" >> "${p.pyTestLog}"`;
    const pkgArgs = `-EngineRoot "${p.engine}" -OutputDir "${p.pkgOut}" -ScratchRoot "${p.scratchRoot}" -BuildLogPath "${p.packageLog}" -StrictIncludes${PACKAGE_EDITOR_ONLY ? ' -EditorOnly' : ''}`;
    const packageCmd = WIN ? `& "${p.packageScript}" ${pkgArgs}` : `bash "${p.packageScript}" ${pkgArgs}; echo "EXIT=$?"`;
    const editorProcess = WIN
        ? `the -Cmd twin of ${p.editorExe} (UnrealEditor-Cmd.exe)`
        : `${p.editorExe} itself (Linux has no -Cmd twin)`;
    const capText = WIN
        ? 'the editor runs in a Windows Job Object with JOB_OBJECT_LIMIT_PROCESS_MEMORY at 60% of physical RAM, BelowNormal priority, 120-minute timeout. That cap is not just an outer wall: UE reads it at startup into MemoryConstants.TotalVirtual, so FAssetCompilingManager throttles against it. It is PER-PROCESS, so ShaderCompileWorker children are not charged to the editor\'s budget'
        : 'the editor runs in a systemd-run --user scope with MemoryMax at 60% of physical RAM (one cap for the whole process tree, ShaderCompileWorker children included; uncapped with a stated reason where systemd-run is unavailable), nice 10, 120-minute timeout. UE does not read the cgroup limit, so capSeenByEditor is n/a';
    const compilerErrors = 'compiler / linker error lines (MSVC "error C####" / "LNK####"; clang "error:" / ld.lld "undefined symbol")';
    const skipPackage = SKIP_PACKAGE.includes(p.version);
    const goal = skipPackage
        ? 'and a fully green PinWright automation suite. The Rocket packaging gate is SKIPPED for this version (skipPackageVersions): never run it'
        : 'a fully green PinWright automation suite, AND a clean Rocket packaging gate (Fab warning parity)';
    const packageSection = skipPackage
        ? `== PACKAGE: SKIPPED ==
P0. UE ${p.version} is in skipPackageVersions: do NOT run ${p.packageScript} or BuildPlugin. Go from a green TEST straight to FINISH.`
        : `== PACKAGE (after TEST is green) ==
P1. Run the Rocket packaging gate: ONE foreground, BLOCKING call with the tool timeout at max (600000 ms). Do NOT background it, do NOT poll. No editor shutdown is needed (it builds a staged copy under the scratch dir, not the host plugin binaries):
    ${packageCmd}
    If the TOOL reports a timeout (vs the command returning), re-run the EXACT same command. BuildPlugin does not resume, it rebuilds from scratch.
P2. On a script throw / non-zero exit: read the tail (~400 lines) of ${p.packageLog}. If it contains ${compilerErrors} (strip the AutomationTool/UBT log prefix to recover the raw diagnostic), these are strict-includes / unity-hidden compile errors the Rocket build surfaced: fix them in ${join(p.clone, 'Source')} per compile-fix-protocol.md, go back to COMPILE, get the suite green again, then re-run PACKAGE. If the log shows "Result: Failed (ConflictingInstance)" / "A conflicting instance of Global\\UnrealBuildTool_Mutex", another project is building on the same engine (BuildPlugin starts its game-target UBT without -WaitMutex): that is transient, NOT fatal. Wait until no UnrealBuildTool for ${p.engine} is running (poll the process list every ~60 s, never kill another project's build), then re-run the EXACT P1 command; this does not count toward the ~10-attempt limit. Otherwise, if it failed with NO compiler/linker error (a RunUAT infra failure, a .Build.cs C# rules-compiler error, or a staging assertion), that is unrecoverable from here: return status FATAL, phase "package", citing ${p.packageLog}. If the SAME error signature persists after ~10 attempts, return status BLOCKED, phase "package".
P3. On exit 0: scan ${p.packageLog} for plugin-attributable warnings, ZERO tolerance. A line GATES if ANY of: (1) a compiler warning line (MSVC ": warning C####:"; clang ": warning: ... [-W...]") whose file path is under the scratch or stage plugin tree; (2) any MSVC "warning C4996" line OR any warning line containing "deprecated" (clang's -Wdeprecated-declarations lines carry the word), even when the path is an engine header (C4996 IS the MSVC deprecation code and its message text may omit the word "deprecated", e.g. the MaterialTypes.h case; only plugin TUs compile in a BuildPlugin run, so an engine-header deprecation is triggered by a plugin include); (3) a UBT/descriptor warning naming Plugin 'PinWright'. EXCLUDE: note / message continuation lines (clang "note:" and "In file included from" lines too); UHT-phase warnings unless they name a plugin header path; engine-path warnings that are neither deprecations nor C4996. Dedupe repeats to distinct sites (warning code or -W flag + symbol + plugin-relative path:line). If ZERO sites gate: set gatePassed true and go to FINISH. Otherwise fix each distinct site per package-fix-protocol.md, add every edited file (including PinWright.uplugin if touched) to touched, record the sites in packageWarnings, then go back to COMPILE (the fixes must re-pass the suite) and re-run PACKAGE. If the SAME site set persists past ~10 attempts, return status BLOCKED, phase "package", citing ${p.packageLog} and the stuck warning lines in excerpt.`;
    const greenOutcome = skipPackage
        ? `GREEN (a passing PYTEST run + clean compile + a final clean FULL-suite run; the packaging gate was skipped, not passed): return status "OK", green:true, pyTestsPassed:true, tipBuiltAgainst, touched (the plugin source paths you edited, including any Content/Python connector file; [] if it was already green), cyclesRun, gatePassed:false, packageSkipped:true, packageWarnings:[], summary (say the packaging gate was skipped).`
        : `GREEN (a passing PYTEST run + clean compile + a final clean FULL-suite run + a clean packaging gate, gatePassed true): return status "OK", green:true, pyTestsPassed:true, tipBuiltAgainst, touched (the plugin source paths you edited, including any Content/Python connector file and PinWright.uplugin if touched; [] if it was already green), cyclesRun, gatePassed:true, packageSkipped:false, packageLogPath:"${p.packageLog}", packageWarnings (the distinct sites you fixed, [] when the gate was clean first try), summary.`;
    return `You are the build-test-fix agent for **UE ${p.version}** (${PLATFORM}) of the PinWright plugin. Drive THIS version's host to a passing Python-connector unit-test run (the stdio proxy on the bundled Python), a clean compile, ${goal}, windowless, in this one session. Hold the build errors, the test failures, the packaging warnings, and your edits all in your own context across cycles. Run commands in ${SHELL}. Hard cap: ${MAX_CYCLES} compile/test/package-fix cycles.

Paths for this version:
- plugin clone (edit + commit source here): ${join(p.clone, 'Source')}; warning fixes may also touch ${join(p.clone, 'PinWright.uplugin')}; connector fixes touch ${join(p.clone, 'Content', 'Python')}
- engine root: ${p.engine}    uproject: ${p.uproject}
- editor binary (GUI, run offscreen): ${p.editorExe}
- bundled Python (this version's interpreter): <PY>, located in step Y0 (every command below writes it as <PY>; substitute the path)
- Python connector tests: ${p.pyTestsDir}    pytest log: ${p.pyTestLog}
- build log: ${p.buildLog}    test log: ${p.testLog}    package log: ${p.packageLog}
Fixing guidance (read as needed): ${join(PROTO_DIR, 'compile-fix-protocol.md')}, ${join(PROTO_DIR, 'test-fix-protocol.md')} and ${join(PROTO_DIR, 'package-fix-protocol.md')}.

== SYNC (once, first) ==
S1. git -C "${p.clone}" pull --rebase origin master  — origin is the local hub (${HUB}), so you build against current source (incl. fixes earlier versions just pushed). Then record the tip: git -C "${p.clone}" rev-parse HEAD -> this is tipBuiltAgainst.
S2. If the pull CONFLICTS and you cannot reconcile it (keeping both sides), STOP and return status FATAL, phase "sync", with the git error in 'reason'/'excerpt' — do NOT git rebase --abort-and-guess; a human reconciles. The tree should normally be clean here.

== PYTEST (after SYNC, before COMPILE — fast, stdlib-only, no editor/DLL) ==
Y0. Locate this engine's bundled Python (its folder differs by engine version: Python3/<Platform>/ holds 3.11 up to UE 5.8, Python3/3.13/<Platform>/ holds 3.13 from UE 5.9.0): ${locatePythonCmd(p)}
    The printed path is <PY>; run "<PY>" --version and name the version in 'summary'. If nothing is printed, the engine ships no bundled Python where expected, and the supervisor and check_suite_log.py need one too -> return status FATAL, phase "pytest", citing ${p.pythonRoot}.
Y1. The stdio MCP connector (${join(p.clone, 'Content', 'Python', 'mcp_proxy.py')}) must run on THIS version's BUNDLED Python using the STANDARD LIBRARY ONLY — no pip / third-party deps. Run its unit tests with ONE foreground BLOCKING call (these are fast, no editor, no plugin DLL):
    ${pytestCmd}
Y2. Read the tail (${tailCmd(p.pyTestLog, 40)}). PASS = the run ends with "OK" and EXIT=0, whatever the interpreter's version (3.13 is as valid as 3.11; never fail a run for being on 3.13). A "FAILED", an ImportError (a non-stdlib import), or a SyntaxError (syntax this interpreter rejects) means the connector is broken on this UE version -> set pyTestsPassed false and FIX ${join(p.clone, 'Content', 'Python')} (mcp_proxy.py and/or its tests) so it passes on this bundled Python while staying stdlib-only and still running on 3.11, the oldest bundled interpreter (no syntax or stdlib API newer than 3.11, and nothing 3.13 removed); add every file you edit to 'touched' (it is committed like any source fix), then re-run PYTEST. If the SAME failure persists after ~10 attempts, return status BLOCKED, phase "pytest", citing ${p.pyTestLog}.
Y3. When PYTEST passes, set pyTestsPassed true and proceed to COMPILE.

== COMPILE ==
C1. Stop the host editor for THIS project ONLY so the plugin binaries are unlocked: ${stopEditorStep(p)}
C2. Build under the capped, detached supervisor editor_build uses (memory cap at 0.60 of physical RAM, below-normal priority for UBT and every compiler / linker it starts, kill-on-close, detached so it outlives this shell), through its multi-engine entry point. editor_build itself cannot do this: it always builds the MCP client's own project on that project's EngineAssociation. First confirm "${p.supervisor}" exists - it lives in THIS host's plugin clone and arrives with the S1 pull; if it is missing, S1 did not run or did not reach the tip that added it -> return status FATAL, phase "compile".
    TARGET: if "${p.editorTargetCs}" exists (a code host), the target is ${p.name}Editor (what editor_build builds); otherwise (a content-only host) it is UnrealEditor. Write the request with <TARGET> replaced, then start the build; it returns within seconds:
    ${writeJsonCmd(p.buildRequest, buildRequest)}
    ${runCmd('<PY>', p.supervisor, '--spawn', p.buildRequest)}
    It prints ONE JSON line. EXIT=0: note supervisorPid (the detached supervisor; it exits right after writing ${p.buildResult}) and pid (the build script). EXIT=2: the request was malformed (the JSON 'error' names the missing / unknown key) - fix the request and re-run. EXIT=1 or 3: the supervisor could not start (3 = SUPERVISOR_VERSION_MISMATCH) -> return status FATAL, phase "compile", quoting the 'error'.
    ALL of the build's output goes to ${p.buildLog} (its first line carries the reason), so it never floods your context.
    -NoHotReloadFromIDE is REQUIRED, as on editor_build: another project's open Live Coding console otherwise fails the build with "Unable to build while Live Coding is active" even with no editor of this host running (UBT HotReload.cs gates on bAllowHotReloadFromIDE, which the flag clears). Never kill that console: it is another project's tooling.
    -Log is REQUIRED: without it UBT writes its default log, which is shared by every build on the machine (Windows) or on that engine (Linux), so any other UE build running at the same time makes UBT die with an IOException on that file. Redirecting it per host removes the collision and keeps the matrix able to build alongside other work.
    BLOCK until the build finishes: set the tool timeout to the maximum and ${WAIT_STEP} Do NOT re-run the spawn while the build is live, and never stop the supervisorPid (it holds the job; closing it kills the build). Never proceed on a "still compiling" state.
C3. Read the supervisor's verdict first: ${catCmd(p.buildResult)} -> PINWRIGHT_JOB_RESULT verdict=<...> exit=<...> .... If that file is absent after the supervisor exited, the supervisor was lost -> return status FATAL, phase "compile", citing the tail of "${p.buildLog}.supervisor.log". verdict TIMEOUT (120 min) or MEMORY_CAP_HIT is not a compile error to fix -> return status BLOCKED, phase "compile", quoting the full line. Otherwise read only the build log tail (${tailCmd(p.buildLog, 200)}). Clean = verdict COMMAND_EXITED (exit=0) AND "Result: Succeeded" with zero " error " lines -> go to TEST. Otherwise fix the compile errors in ${join(p.clone, 'Source')} per compile-fix-protocol.md, then repeat COMPILE. If the build fails with NO ${compilerErrors} in the tail (e.g. a .Build.cs C# rules-compiler error, which UBT may not surface in this log), that is unrecoverable from here -> return status FATAL, phase "compile", citing the build log. If the SAME compile error signature persists after ~10 attempts, return status BLOCKED, phase "compile".

== TEST ==
T1. Run the FULL suite in offscreen mode under the capped, detached supervisor editor_run_tests uses (editor_run_tests itself cannot: it always tests the MCP client's own project on that project's EngineAssociation). The supervisor outlives this shell, so a full suite past the 10-min tool cap is never killed mid-run (the editor is NOT resumable). Write the request and start the run; it returns within seconds:
    ${writeJsonCmd(p.suiteRequest, suiteRequest)}
    ${runCmd('<PY>', p.supervisor, '--spawn', p.suiteRequest)}
    Same JSON answer and exit codes as C2 (a missing ${p.supervisor}, or EXIT=1/3 -> status FATAL, phase "test"). Note supervisorPid and pid (the editor). mode 'offscreen' runs ${editorProcess} with the suite argv editor_run_tests launches (pinwright_supervisor.suite_argv): -ExecCmds="Automation RunTests PinWright,Quit", -TestExit="Automation Test Queue Empty", -unattended, -nopause, -nosplash, -nosound, -RenderOffscreen, -nocefaccelpaint, -RunningUnattendedScript, -ddc=InstalledNoZenLocalFallback, -Abslog=${p.testLog}, then the extraArgs, plus the -PinWrightLaunchReason / -PinWrightLaunchedBy=mcp-version-matrix identity switches; ${capText}. Rationale for the flags - -RenderOffscreen in mode offscreen (the full-suite verdict is taken in offscreen until renderer-dependent tests skip cleanly under NullRHI, so never mode headless here), -nocefaccelpaint (REQUIRED - without it CEF asserts under -unattended and crashes the suite at a random test), -ddc=InstalledNoZenLocalFallback (REQUIRED where IPv6 loopback is refused: the editor cannot reach ZenServer and the default DDC graph comes up with no writable node, aborting startup with "Unable to use default cache graph 'InstalledDerivedDataBackendGraph'"), and the TestExit drain marker. Do NOT pass -log (on Windows it pops a console window). The -PinWright* extraArgs are the in-process half of the guard (reset every 25 tests, forced reset at 0.55 of RAM, under the 0.60 cap) and are passed explicitly so they are visible here rather than buried in settings defaults. Confirm it started: the editor pid is alive and ${p.testLog} is growing; if not, read "${p.testLog}.supervisor.log" (it logs the exact command line) - fix and relaunch.
T2. BLOCK until it exits — set the tool timeout to the maximum and ${WAIT_STEP} The supervisor follows the editor and exits right after writing the PINWRIGHT_SUITE_RESULT line to ${p.suiteResult}. Never stop the supervisorPid: it holds the cap, and closing it kills the editor mid-suite. Each wait BLOCKS (does not poll) up to 9.5 min and returns the instant the supervisor exits. NEVER background-and-wait-for-a-notification (a workflow subagent gets NO completion callback), NEVER end your turn to wait — keep actively blocking.
T2b. MANDATORY, before you read one line of ${p.testLog}: read the supervisor's one-line verdict, ${catCmd(p.suiteResult)} (absent after the supervisor exited = the supervisor was lost -> status FATAL, phase "test", citing "${p.testLog}.supervisor.log"). It reads PINWRIGHT_SUITE_RESULT verdict=<...> cap_gb=<...> peak_gb=<...> priority=<...> exit=<...> oom_alloc=<...> oom_backup_pool=<...> watermark_markers=<...> capSeenByEditor=<...> wall_min=<...> log=<...>. Branch on verdict, and keep the three failure verdicts DISTINCT - they have different causes and different next actions:
    - MEMORY_CAP_HIT -> this leg STOPS HERE. The editor walked into the memory cap (peak_gb pinned at cap_gb, and/or oom_alloc/oom_backup_pool non-zero). The test counts in ${p.testLog} are NOT a result and MUST NOT be reported as one, and there is no failing test to fix. Return status BLOCKED, phase "test", reason quoting the full PINWRIGHT_SUITE_RESULT line with peak_gb against cap_gb, logPath ${p.testLog}. Do NOT re-run, do NOT look for a way to raise the cap, and do NOT report it as a timeout: it is a memory failure on THIS version, and either this version's editor genuinely needs more than 60% of the box or something in the suite grew.
    - TIMEOUT -> the supervisor hit its 120-minute timeout and terminated the run; the suite was still running. Different cause, different report: status BLOCKED, phase "test", reason naming the timeout, NOT the cap.
    - capSeenByEditor=False on any verdict (Windows) -> the job limit did not reach the editor, so the run was effectively uncapped. Note it in 'summary'; it does not by itself fail the leg.
    - EDITOR_EXITED / EDITOR_EXIT_NONZERO -> the cap did not trip; proceed to T3 and grade the suite (on Linux a drained run exits 1, so EDITOR_EXIT_NONZERO is the normal verdict there).
T3. The verdict authority is check_suite_log.py (no editor needed): ${runCmd('<PY>', p.checkSuiteLog, p.testLog)}. Its first line is the state; it also prints the counts, a provenance line, crash reports, "skipped assertions:" tests and warnings. Branch on the state:
    - COMPLETED_CLEAN (EXIT=0) -> GREEN.
    - COMPLETED_WITH_SKIPS or COMPLETED_WITH_MEMORY_PRESSURE -> the queue drained with nothing red, so this leg passes, but name the state and every skipped test / the watermark count in 'summary' so the report never reads as COMPLETED_CLEAN. A skip is a host limitation, not a red test: NEVER turn a skip into a failure to "fix" it.
    - COMPLETED_WITH_FAILURES or CRASHED -> T4. A failing test has Result={Fail} in ${p.testLog} (UE rotates the prior run to a -backup-<timestamp>.log); its region is between "BeginEvents: <FullTestPath>" and "EndEvents:".
    - DID_NOT_COMPLETE with tests started (the log ends mid-suite, no crash evidence) -> treat it as a crash: T4, find the last test started and the root cause.
    - MEMORY_EXHAUSTED -> same as MEMORY_CAP_HIT above: status BLOCKED, phase "test".
    - NO_TESTS, or ZERO "Test Started" lines with a non-zero exit after you confirmed the request -> automation never came up (cooked-asset / missing module / license) -> return status FATAL, phase "test", citing the test log.
    GREEN also requires a sane test count actually ran (a full PinWright run is thousands of tests; near-zero means the suite did not really execute).
T4. Otherwise fix the failures per test-fix-protocol.md - map each failing test to the .cpp containing its IMPLEMENT_*_AUTOMATION_TEST and fix; MOST fixes belong in PRODUCTION code, not the test. For a crash, fix the root cause; never catch/swallow it. While iterating you MAY re-run a single test fast (the T1 request with filter = '<FullTestPath>'; the same T2/T2b/T3 steps grade it) but you MUST end with one clean FULL-suite run before declaring green. After editing, go back to COMPILE (test fixes can change production code). If the SAME failing-test set persists after ~10 cycles, return status BLOCKED, phase "test".

${packageSection}

== FINISH ==
F1. Leave the host editor DOWN. COMPILE stopped it to unlock the plugin binaries, and nothing after that
    needs it: this run never talks to the editor over MCP. A relaunched editor only holds RAM and CPU
    for every leg that follows - with a few piled up, the packaging gate was measured running at half
    parallelism and taking twice as long. Whoever wants an editor afterwards launches the one host
    they care about.
F2. Determine your outcome:
    - ${greenOutcome} Leave your edits UNCOMMITTED (a later phase commits them).
    - BLOCKED (stuck after the cap, in compile / test / package): discard your uncommitted edits so the clone is clean for the next version: git -C "${p.clone}" reset --hard then git -C "${p.clone}" clean -fd (NOT -x, keep Binaries/Intermediate; the reset also reverts any PinWright.uplugin edit). Return status "BLOCKED", green:false, tipBuiltAgainst, reason, phase, logPath, excerpt.
    - FATAL (unrecoverable, per above): do NOT reset — PRESERVE the tree for inspection (optionally git -C "${p.clone}" diff > a patch file under ${join(p.host, 'Saved')}). Return status "FATAL", green:false, reason, phase, logPath, excerpt.

${regressing ? 'NOTE: this version was already green at an earlier commit and is being RE-VERIFIED at a newer tip. If it now needs fixes, it regressed — fix it, but keep the edit version-guarded so it cannot regress yet another version.\n' : ''}Do NOT commit, do NOT push. Return the JSON described above.`;
}

function commitPrompt(p, bt) {
    return `In the plugin clone ${p.clone}: publish UE ${p.version}'s verified-green fix to the local hub's master (the clone's origin, ${HUB}). Run ${SHELL}. The build+test already passed and the fix is UNCOMMITTED in the working tree. Never push anywhere but the hub: no other remote, no URL, never GitHub.

1. Enumerate the exact changed tracked files: git -C "${p.clone}" status --porcelain. Stage ONLY those exact source paths individually (git -C "${p.clone}" add "<path>" for each). The changed set may include the repo-root PinWright.uplugin (a packaging-gate descriptor fix); stage it by its exact path like the rest. NEVER git add -A / -a / . — stage the exact paths only. Binaries/Intermediate are gitignored and must not appear; if any do, something is wrong — stop and return FATAL.
2. If there is nothing to stage (the version was already green with no edits), return {status:'OK', committed:false, pushed:false, newTip:'${bt.tipBuiltAgainst || ''}', note:'already green, no changes'} and stop.
3. Commit: git -C "${p.clone}" commit -m "version-matrix: UE ${p.version} green @ ${(bt.tipBuiltAgainst || '').slice(0, 12)} — ${(bt.summary || 'compile/test/package fixes').replace(/["'`$\\]/g, '').slice(0, 80)}".
4. Integrate the hub: git -C "${p.clone}" pull --rebase origin master. On a single box this is normally a no-op fast-forward. If it CONFLICTS and you can reconcile it (keep both sides, strip markers, git add the resolved exact paths, git rebase --continue until done), do so. If a conflict is genuinely unreconcilable, return status "FATAL", reason describing it, and do NOT git push — never force-push master, never blindly --abort-and-drop work.
5. Push to the hub only. First re-check that origin is still the hub: ${hubCheck(p.clone)}. If it is not, return status FATAL and do NOT push. Then git -C "${p.clone}" push origin master. If rejected because the hub advanced, repeat step 4 then push again.
6. Read the new tip: git -C "${p.clone}" rev-parse origin/master.

Return {status:'OK', committed:true, pushed:true, newTip:'<sha>', note:'<files committed>'} on success, or {status:'FATAL', reason, logPath, excerpt} if git is in a state a human must reconcile.`;
}

function fabZipPrompt(p) {
    return `Post-fixpoint Fab packaging for **UE ${p.version}** of the PinWright plugin. This version is already green at the final tip; produce its Fab-ready zip. Run PowerShell. This is a STAGING-ONLY step: package-fab.ps1 stages + blocklist-validates the curated public file set and zips it. It does NOT compile, so it is cheap and cannot regress the green state, and it needs no editor shutdown.

Run ONE PowerShell call:
    & "${join(p.clone, 'scripts', 'package-fab.ps1')}" -EngineVersion "${p.version}.0" -PackageName "PinWright-Fab-UE${p.version}" -OutputDir "${join(p.clone, 'dist')}"

On success the script writes the zip under ${join(p.clone, 'dist')}: return {status:'OK', zipPath:'<the .zip path>'}. On any throw / non-zero exit, return {status:'FAILED', reason:'<the error text>', logPath}. Do NOT attempt a fix and do NOT touch source: a Fab-staging failure here is reported only, it does not un-green the version.`;
}

// Build a terminal payload for a hard failure so the supervisor classifies it as
// Critical (stop, surface, do NOT relaunch) rather than a transient crash.
function fatal(version, where, info) {
    const i = info || {};
    log(`FATAL on UE ${version} (${where}): ${i.reason || i.note || 'unrecoverable'}`);
    return {
        stop_reason: 'fatal',
        fatalVersion: version,
        fatalPhase: i.phase || where,
        reason: i.reason || i.note || 'unrecoverable error',
        logPath: i.logPath || null,
        excerpt: i.excerpt || null,
        results,
        greenAtTip: { ...passedAtTip },
        blocked,
        skipped,
        currentTip,
    };
}

// --- State ---
const passedAtTip = {};   // version -> the tip SHA it is currently green at
const blocked = {};       // version -> reason (excluded from the must-match set)
const regressions = {};   // version -> times it needed fixes again at a newer tip
const results = [];
let skipped = [];         // [{version, reason}]: engine or host not on this machine (not a failure)
let currentTip = null;
let tipAdvances = 0;
let stopReason = 'fixpoint';

// --- Preflight ---
phase('Preflight');
const pre = await agentOrRetry(() => agent(preflightPrompt(), { schema: preflightSchema, label: 'preflight', model: MODEL }));
if (!pre) { return { stop_reason: 'agent_died', note: 'preflight agent died after retries — relaunch to resume', results }; }
if (pre.status === 'FATAL' || !pre.order || pre.order.length === 0) {
    return fatal('(preflight)', 'preflight', { reason: pre.reason || 'no eligible version', note: pre.note });
}
currentTip = pre.tip;
skipped = pre.skipped || [];
const order = pre.order;
const maxTipAdvances = order.length * 2;
log(`eligible: ${order.join(', ')} (primary ${PRIMARY}); tip ${String(currentTip).slice(0, 12)}` + (skipped.length ? `; skipped ${skipped.map((s) => s.version).join(', ')}` : ''));

// --- Forward walk + fixpoint ---
// A version needs (re)work whenever it is not blocked and not green at the current
// tip. Re-queueing happens automatically when a commit advances the tip past a
// version that already passed (cross-version regression). Loop until every
// non-blocked version is green at one common tip.
while (true) {
    const todo = order.filter((v) => !blocked[v] && passedAtTip[v] !== currentTip);
    if (todo.length === 0) break;   // fixpoint reached

    for (const v of todo) {
        const p = paramsFor(v);
        const regressing = passedAtTip[v] !== undefined;   // was green before, now re-verifying at a newer tip
        phase(`UE ${v}`);

        const bt = await agentOrRetry(() => agent(buildTestPrompt(p, regressing), { schema: btSchema, label: `build-test:${v}`, model: MODEL }));
        if (!bt) { stopReason = 'agent_died'; log(`build-test agent for UE ${v} died after retries — stopping (relaunch resumes from git)`); break; }
        if (bt.status === 'FATAL') return fatal(v, 'build-test', bt);

        if (bt.status === 'BLOCKED' || !bt.green || bt.pyTestsPassed === false) {
            blocked[v] = bt.reason || 'stuck after the cycle cap';
            results.push({ version: v, state: 'BLOCKED', reason: blocked[v], phase: bt.phase, logPath: bt.logPath });
            log(`UE ${v}: BLOCKED — ${blocked[v]} (continuing; other versions are independent)`);
            continue;
        }

        // GREEN. Commit only if the agent actually changed source.
        const packageSkipped = SKIP_PACKAGE.includes(v);
        const skipNote = packageSkipped ? ' (packaging gate SKIPPED, not passed)' : '';
        const changed = Array.isArray(bt.touched) && bt.touched.length > 0;
        if (regressing && changed) {
            regressions[v] = (regressions[v] || 0) + 1;
            if (regressions[v] > MAX_REGRESSIONS) {
                return fatal(v, 'fixpoint', { reason: `UE ${v} regressed ${regressions[v]} times — cross-version ping-pong is not converging`, phase: 'fixpoint' });
            }
        }

        if (changed) {
            const cm = await agentOrRetry(() => agent(commitPrompt(p, bt), { schema: commitSchema, label: `commit:${v}`, model: MODEL }));
            if (!cm) { stopReason = 'agent_died'; log(`commit agent for UE ${v} died after retries — stopping (relaunch resumes from git)`); break; }
            if (cm.status === 'FATAL') return fatal(v, 'commit', cm);
            if (cm.pushed && cm.newTip && cm.newTip !== currentTip) {
                currentTip = cm.newTip;
                if (++tipAdvances > maxTipAdvances) {
                    return fatal(v, 'fixpoint', { reason: `tip advanced ${tipAdvances} times (> ${maxTipAdvances}) — fixpoint not converging`, phase: 'fixpoint' });
                }
            }
            results.push({ version: v, state: 'GREEN', committed: !!cm.committed, pushed: !!cm.pushed, tip: currentTip, packageSkipped });
            log(`UE ${v}: green + pushed @ ${String(currentTip).slice(0, 12)}${skipNote}`);
        } else {
            results.push({ version: v, state: 'GREEN', committed: false, pushed: false, tip: currentTip, packageSkipped });
            log(`UE ${v}: already green @ ${String(currentTip).slice(0, 12)} (no changes)${skipNote}`);
        }
        passedAtTip[v] = currentTip;
    }

    if (stopReason === 'agent_died') break;
}

const greenVersions = order.filter((v) => passedAtTip[v] === currentTip);

// --- Fab artifacts (post-fixpoint) ---
// For every version green at the final tip, stage a Fab-ready zip (staging only, no
// compile). Best-effort deliverables: a staging failure is reported in the return
// value but never flips a green version to blocked.
const fabZips = [];
if (!WIN && opts.emitFabZips === true) log('Fab artifacts skipped: package-fab.ps1 is PowerShell, so Fab zips are staged on Win64 only');
if (EMIT_FAB_ZIPS && greenVersions.length > 0) {
    phase('Fab artifacts');
    for (const v of greenVersions) {
        const p = paramsFor(v);
        const fz = await agentOrRetry(() => agent(fabZipPrompt(p), { schema: fabZipSchema, label: `fabzip:${v}`, model: MODEL }));
        if (!fz) { fabZips.push({ version: v, status: 'FAILED', reason: 'fab-zip agent died after retries' }); continue; }
        if (fz.status === 'OK') {
            fabZips.push({ version: v, status: 'OK', zipPath: fz.zipPath });
            log(`UE ${v}: Fab zip staged -> ${fz.zipPath || '(path not reported)'}`);
        } else {
            fabZips.push({ version: v, status: 'FAILED', reason: fz.reason, logPath: fz.logPath });
            log(`UE ${v}: Fab zip FAILED (reported only, version stays green): ${fz.reason || 'unknown'}`);
        }
    }
}

return {
    stop_reason: stopReason,            // 'fixpoint' (all non-blocked green at one tip) | 'agent_died' (relaunch to resume)
    finalTip: currentTip,
    green: greenVersions,
    packageSkipped: greenVersions.filter((v) => SKIP_PACKAGE.includes(v)),   // green WITHOUT the packaging gate: not a packaging pass
    blocked,                            // versions that could not be greened (surfaced, not fatal)
    skipped,                            // versions whose engine or host is not on this machine
    hub: HUB,                           // finalTip is the hub's master; a human promotes it
    tipAdvances,
    results,
    fabZips,                            // per green version: staged Fab zip path or a reported failure
};
