#!/usr/bin/env bash
# Mode-matrix smoke runner for Talos loaders.
# Runs an APK/loader through the headless smoke modes and reports per-mode PASS/FAIL:
#   m2     M2 JNI boot on stub GL, 2 frames (default; --frames overrides)
#   m2-gl  M2 JNI boot on real M3 EGL/GLES (Mesa surfaceless offscreen), 10 frames
#   m5     Full runtime: M3 EGL/GLES + M4 dummy audio + M5 input (offscreen), 10 frames
# Exits non-zero if any selected mode fails.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

LOADER="$REPO_ROOT/build-armhf/talos-loader"
APK=""
CONFIG=""
MODES="m2,m2-gl,m5"
FRAMES=""
DATA_ROOT_ARG=""
KEEP_LOGS=0
ROOT=""
LOG_DIR=""
CREATED_TMP=0

usage() {
  cat <<'EOF'
Usage: tools/smoke_matrix.sh --apk <app.apk> [options]

Run a Talos loader through the headless mode matrix and report per-mode PASS/FAIL.

Modes:
  m2     M2 JNI boot on stub GL (default 2 frames)
  m2-gl  M2 JNI boot on real M3 EGL/GLES, offscreen (default 10 frames)
  m5     Full runtime: M3 EGL/GLES + M4 dummy audio + M5 input, offscreen (default 10 frames)

Options:
  --loader <bin>    Loader executable (default: ./build-armhf/talos-loader)
  --apk <path>      APK to run (required)
  --config <ini>    Talos INI config passed through to the loader
  --modes <list>    Comma-separated subset of m2,m2-gl,m5 (default: m2,m2-gl,m5)
  --frames <N>      Override frame count for every mode
  --data-dir <dir>  Root for per-mode data dirs and logs (default: fresh temp dir)
  --keep-logs       Keep the temp work dir and logs after the run
  -h, --help        Show this help
EOF
}

die() {
  echo "[SMOKE] ERROR: $*" >&2
  exit 2
}

abspath() {
  local p="$1" d b
  if [[ -d "$p" ]]; then
    (cd "$p" && pwd)
  else
    d="$(dirname "$p")"
    b="$(basename "$p")"
    printf '%s/%s\n' "$(cd "$d" && pwd)" "$b"
  fi
}

cleanup() {
  if [[ "$CREATED_TMP" -eq 1 && "$KEEP_LOGS" -eq 0 && -n "$ROOT" ]]; then
    rm -rf "$ROOT"
  fi
}
trap cleanup EXIT

while [[ $# -gt 0 ]]; do
  case "$1" in
    --loader)     [[ $# -ge 2 ]] || die "missing value for --loader"; LOADER="$2"; shift 2 ;;
    --loader=*)   LOADER="${1#*=}"; shift ;;
    --apk)        [[ $# -ge 2 ]] || die "missing value for --apk"; APK="$2"; shift 2 ;;
    --apk=*)      APK="${1#*=}"; shift ;;
    --config)     [[ $# -ge 2 ]] || die "missing value for --config"; CONFIG="$2"; shift 2 ;;
    --config=*)   CONFIG="${1#*=}"; shift ;;
    --modes)      [[ $# -ge 2 ]] || die "missing value for --modes"; MODES="$2"; shift 2 ;;
    --modes=*)    MODES="${1#*=}"; shift ;;
    --frames)     [[ $# -ge 2 ]] || die "missing value for --frames"; FRAMES="$2"; shift 2 ;;
    --frames=*)   FRAMES="${1#*=}"; shift ;;
    --data-dir)   [[ $# -ge 2 ]] || die "missing value for --data-dir"; DATA_ROOT_ARG="$2"; shift 2 ;;
    --data-dir=*) DATA_ROOT_ARG="${1#*=}"; shift ;;
    --keep-logs)  KEEP_LOGS=1; shift ;;
    -h|--help)    usage; exit 0 ;;
    *)            die "unknown option: $1 (see --help)" ;;
  esac
done

[[ -n "$APK" ]] || die "--apk is required"
[[ -f "$APK" ]] || die "APK not found: $APK"
[[ -x "$LOADER" ]] || die "loader not executable or not found: $LOADER"
if [[ -n "$CONFIG" && ! -f "$CONFIG" ]]; then
  die "config not found: $CONFIG"
fi
if [[ -n "$FRAMES" && ! "$FRAMES" =~ ^[0-9]+$ ]]; then
  die "--frames must be a non-negative integer (got '$FRAMES')"
fi

IFS=',' read -r -a MODE_LIST <<< "$MODES"
[[ ${#MODE_LIST[@]} -gt 0 ]] || die "no modes selected"
for mode in "${MODE_LIST[@]}"; do
  case "$mode" in
    m2|m2-gl|m5) ;;
    "") die "empty mode in --modes '$MODES'" ;;
    *) die "unknown mode '$mode' (expected m2, m2-gl, or m5)" ;;
  esac
done

APK="$(abspath "$APK")"
[[ -z "$CONFIG" ]] || CONFIG="$(abspath "$CONFIG")"
LOADER="$(abspath "$LOADER")"

if [[ -z "$DATA_ROOT_ARG" ]]; then
  TMP_BASE="${TMPDIR:-/tmp}"
  TMP_BASE="${TMP_BASE%/}"
  ROOT="$(mktemp -d "$TMP_BASE/talos-smoke.XXXXXX")"
  CREATED_TMP=1
else
  mkdir -p "$DATA_ROOT_ARG"
  ROOT="$(abspath "$DATA_ROOT_ARG")"
fi
LOG_DIR="$ROOT/logs"
mkdir -p "$LOG_DIR"

pass_count=0
fail_count=0

for mode in "${MODE_LIST[@]}"; do
  cmd=("$LOADER")
  env_args=()
  case "$mode" in
    m2)
      frames="${FRAMES:-2}"
      tag="[M2] PASS"
      cmd+=(--m2)
      ;;
    m2-gl)
      frames="${FRAMES:-10}"
      tag="[M3] PASS"
      cmd+=(--m2-gl --offscreen)
      env_args=(TALOS_OFFSCREEN=1)
      ;;
    m5)
      frames="${FRAMES:-10}"
      tag="[M5] PASS"
      cmd+=(--m5 --offscreen --audio dummy)
      env_args=(TALOS_OFFSCREEN=1)
      ;;
  esac

  data_dir="$ROOT/data-$mode"
  log_file="$LOG_DIR/$mode.log"
  rm -rf "$data_dir"
  mkdir -p "$data_dir"

  cmd+=(--frames "$frames" --apk "$APK" --data-dir "$data_dir")
  if [[ -n "$CONFIG" ]]; then
    cmd+=(--config "$CONFIG")
  fi

  rc=0
  if [[ ${#env_args[@]} -gt 0 ]]; then
    env "${env_args[@]}" "${cmd[@]}" >"$log_file" 2>&1 || rc=$?
  else
    "${cmd[@]}" >"$log_file" 2>&1 || rc=$?
  fi

  status="FAIL"
  if [[ "$rc" -eq 0 ]] && grep -qF "$tag" "$log_file"; then
    status="PASS"
  fi

  echo "[SMOKE] $mode $status rc=$rc log=$log_file"
  if [[ "$status" == "PASS" ]]; then
    pass_count=$((pass_count + 1))
  else
    fail_count=$((fail_count + 1))
    echo "[SMOKE] $mode last log lines:" >&2
    tail -n 5 "$log_file" >&2 || true
  fi
done

echo "[SMOKE] Summary: $pass_count/$((pass_count + fail_count)) mode(s) passed"
if [[ "$CREATED_TMP" -eq 1 ]]; then
  if [[ "$KEEP_LOGS" -eq 1 ]]; then
    echo "[SMOKE] Logs kept in $LOG_DIR"
  else
    echo "[SMOKE] Temp work dir removed (use --keep-logs to keep logs)"
  fi
else
  echo "[SMOKE] Logs in $LOG_DIR"
fi

if [[ "$fail_count" -gt 0 ]]; then
  exit 1
fi
