#!/usr/bin/env bash
# Linux twin of package-prebuilt.ps1: one-shot prebuilt plugin zip for a single engine.
#   1. Stages the curated public file set: scripts/release-manifest.json `include` minus
#      `excludePaths`, the same set package-fab.ps1 stages, with the manifest's descriptor flags.
#   2. Compiles the staged plugin against the engine via RunUAT BuildPlugin -Rocket.
#   3. Strips build scratch (Intermediate / HostProject), keeps binaries (+ .debug / .sym).
#   4. Emits <OutputDir>/PinWright-<Version>-<EngineLabel>-Linux.zip with a single PinWright/ root.
# package-fab.ps1's text and publicity validations are PowerShell and do not run here: the Fab
# submission itself is still staged by package-fab.ps1. Same parameter names as the .ps1:
#
#   package-prebuilt.sh -EngineRoot <engine> [-OutputDir <dir>] [-ScratchRoot <dir>]
#                       [-BuildLogPath <file>] [-StrictIncludes] [-EditorOnly] [-NoSymbols]
#
# -EditorOnly passes -NoTargetPlatforms (compile the editor target only): a source-built engine
# that never built UnrealGame has no game-target engine binaries for BuildPlugin to link against.
set -euo pipefail

PLUGIN_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENGINE_ROOT='' OUTPUT_DIR="$PLUGIN_ROOT/dist" SCRATCH_ROOT="${TMPDIR:-/tmp}/pw_pkg_tmp" BUILD_LOG=''
STRICT=0 EDITOR_ONLY=0 NO_SYMBOLS=0
while [ $# -gt 0 ]; do
    case "$1" in
        -EngineRoot) ENGINE_ROOT="$2"; shift 2 ;;
        -OutputDir) OUTPUT_DIR="$2"; shift 2 ;;
        -ScratchRoot) SCRATCH_ROOT="$2"; shift 2 ;;
        -BuildLogPath) BUILD_LOG="$2"; shift 2 ;;
        -StrictIncludes) STRICT=1; shift ;;
        -EditorOnly) EDITOR_ONLY=1; shift ;;
        -NoSymbols) NO_SYMBOLS=1; shift ;;
        *) echo "unknown argument: $1" >&2; exit 2 ;;
    esac
done
[ -n "$ENGINE_ROOT" ] || { echo "-EngineRoot is required" >&2; exit 2; }
RUNUAT="$ENGINE_ROOT/Engine/Build/BatchFiles/RunUAT.sh"
# The bundled Python moved from Python3/Linux/ (3.11, UE 5.5-5.8) to Python3/3.13/Linux/ (UE 5.9.0).
PY_ROOT="$ENGINE_ROOT/Engine/Binaries/ThirdParty/Python3"
PY="$(ls -d "$PY_ROOT/Linux/bin/python3" "$PY_ROOT"/*/Linux/bin/python3 2>/dev/null | head -n 1 || true)"
[ -f "$RUNUAT" ] || { echo "RunUAT not found under EngineRoot: $RUNUAT" >&2; exit 1; }
[ -n "$PY" ] || { echo "Bundled Python not found under $PY_ROOT" >&2; exit 1; }
[ -f "$PLUGIN_ROOT/PinWright.uplugin" ] || { echo "Plugin descriptor missing: $PLUGIN_ROOT/PinWright.uplugin" >&2; exit 1; }

STAGE="$SCRATCH_ROOT/_stage/PinWright"
PKG_DIR="$SCRATCH_ROOT/PinWright"
rm -rf "$SCRATCH_ROOT"
mkdir -p "$STAGE"

echo "[1/4] Staging curated source..."
read -r VERSION ENGINE_LABEL < <("$PY" - "$PLUGIN_ROOT" "$STAGE" "$ENGINE_ROOT" <<'EOF'
import json, os, re, shutil, sys
root, stage, engine = sys.argv[1:4]
with open(os.path.join(root, "scripts", "release-manifest.json"), encoding="utf-8") as fh:
    m = json.load(fh)
excluded = [p.strip("/") for p in m["excludePaths"]]
for entry in m["include"]:
    src = os.path.join(root, entry["path"])
    if not os.path.exists(src):
        sys.exit("Required release path is missing: " + entry["path"])
    files = [src] if os.path.isfile(src) else [os.path.join(d, f) for d, _, fs in os.walk(src) for f in fs]
    for f in files:
        rel = os.path.relpath(f, root).replace(os.sep, "/")
        if any(rel == e or rel.startswith(e + "/") for e in excluded):
            continue
        dst = os.path.join(stage, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(f, dst)
for rel in m.get("createEmptyPaths") or []:
    os.makedirs(os.path.join(stage, rel), exist_ok=True)
for rel in m.get("requiredFiles") or []:
    if not os.path.isfile(os.path.join(stage, rel)):
        sys.exit("Stage is missing required file: " + rel)
# The descriptor flags the release process owns, edited in place like package-fab.ps1 does.
path = os.path.join(stage, "PinWright.uplugin")
with open(path, encoding="utf-8") as fh:
    text = fh.read()
for key, flag in (("IsBetaVersion", "isBetaVersion"), ("IsExperimentalVersion", "isExperimentalVersion")):
    value = (m.get("descriptor") or {}).get(flag)
    if value is not None:
        text, n = re.subn(r'"%s"\s*:\s*(true|false)' % key, '"%s": %s' % (key, str(bool(value)).lower()), text, count=1)
        if not n:
            sys.exit("Descriptor key not found for in-place edit: " + key)
with open(path, "w", encoding="utf-8", newline="") as fh:
    fh.write(text)
with open(os.path.join(engine, "Engine", "Build", "Build.version"), encoding="utf-8") as fh:
    ver = json.load(fh)
print(json.loads(text).get("VersionName") or "0.0.0", "UE%s.%s" % (ver["MajorVersion"], ver["MinorVersion"]))
EOF
)

echo "[2/4] BuildPlugin against $ENGINE_LABEL ($ENGINE_ROOT)..."
args=(BuildPlugin "-Plugin=$STAGE/PinWright.uplugin" "-Package=$PKG_DIR" -Rocket)
if [ "$EDITOR_ONLY" = 1 ]; then args+=(-NoTargetPlatforms); else args+=(-TargetPlatforms=Linux); fi
[ "$STRICT" = 1 ] && args+=(-StrictIncludes)
if [ -n "$BUILD_LOG" ]; then
    mkdir -p "$(dirname "$BUILD_LOG")"
    "$RUNUAT" "${args[@]}" 2>&1 | tee "$BUILD_LOG"
else
    "$RUNUAT" "${args[@]}"
fi

echo "[3/4] Pruning build scratch..."
rm -rf "$PKG_DIR/Intermediate" "$PKG_DIR/HostProject"
[ "$NO_SYMBOLS" = 1 ] && find "$PKG_DIR" -type f \( -name '*.debug' -o -name '*.sym' \) -delete
[ -d "$PKG_DIR/Binaries/Linux" ] || { echo "Build produced no Binaries/Linux; aborting." >&2; exit 1; }

mkdir -p "$OUTPUT_DIR"
ZIP="$(cd "$OUTPUT_DIR" && pwd)/PinWright-$VERSION-$ENGINE_LABEL-Linux.zip"
echo "[4/4] Zipping -> $ZIP"
rm -f "$ZIP"
"$PY" -c 'import shutil, sys; shutil.make_archive(sys.argv[1], "zip", sys.argv[2], "PinWright")' "${ZIP%.zip}" "$SCRATCH_ROOT"
rm -rf "$SCRATCH_ROOT"
echo "Done: $ZIP ($(du -m "$ZIP" | cut -f1) MB)"
