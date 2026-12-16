#!/usr/bin/env bash
# Repeatable gcov line/branch coverage run for the Talos armhf test suite.
# Run inside the armhf Docker image from the repository root:
#   docker run --rm --platform linux/arm/v7 -v "$PWD":/src -w /src talos-armhf-buster bash -c 'bash tools/coverage.sh'
# The image ships gcov (no lcov/gcovr), so the summary is aggregated from the
# generated .gcov files; third_party/ is excluded from gcov input and totals.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$REPO_ROOT"

BUILD_DIR="${TALOS_COV_BUILD_DIR:-build-cov}"
JOBS="${TALOS_COV_JOBS:-4}"
if ! [[ "$JOBS" =~ ^[1-9][0-9]*$ ]]; then
  echo "[coverage] ERROR: TALOS_COV_JOBS must be a positive integer (got '$JOBS')" >&2
  exit 1
fi
if (( JOBS > 4 )); then
  echo "[coverage] clamping TALOS_COV_JOBS=$JOBS to 4 for QEMU emulation" >&2
  JOBS=4
fi

echo "[coverage] Configure ${BUILD_DIR} (Debug + --coverage -O0)..."
cmake -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Debug \
  -DTALOS_BUILD_TESTS=ON \
  -DTALOS_BUILD_CLI=ON \
  -DCMAKE_C_FLAGS="--coverage -O0" \
  -DCMAKE_CXX_FLAGS="--coverage -O0" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"

echo "[coverage] Build (--parallel ${JOBS})..."
cmake --build "$BUILD_DIR" --parallel "$JOBS"

echo "[coverage] Reset .gcda counters and run ctest..."
find "$BUILD_DIR" -name '*.gcda' -delete
(cd "$BUILD_DIR" && ctest --output-on-failure)

BUILD_ABS="$(cd "$BUILD_DIR" && pwd)"
OUT_DIR="$BUILD_ABS/coverage"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR"

echo "[coverage] Collecting gcov data (third_party/ excluded)..."
GCOV_LOG="$OUT_DIR/gcov.log"
: > "$GCOV_LOG"
find "$BUILD_ABS" -name '*.gcda' -not -path '*/third_party/*' -printf '%h\n' \
  | sort -u \
  | while IFS= read -r objdir; do
      if ! (cd "$OUT_DIR" && gcov -b -c -o "$objdir" "$objdir"/*.gcda >> "$GCOV_LOG" 2>&1); then
        echo "[coverage] WARN: gcov failed for $objdir (see $GCOV_LOG)" >&2
      fi
    done

RAW="$OUT_DIR/summary.raw"
find "$OUT_DIR" -name '*.gcov' | sort | xargs -r cat | awk -v repo="$REPO_ROOT/" '
function flush() {
  if (keep) printf "%d %d %d %d %s\n", lhit, ltot, bhit, btot, rel
  keep = 0; lhit = 0; ltot = 0; bhit = 0; btot = 0; rel = ""
}
/^ *-: *0:Source:/ {
  flush()
  src = substr($0, index($0, "Source:") + 7)
  if (substr(src, 1, length(repo)) == repo) {
    rel = substr(src, length(repo) + 1)
    if (rel !~ /^third_party\//) keep = 1
  }
  next
}
keep && /^ *[0-9]+\*?: *[0-9]+:/ { ltot++; lhit++ }
keep && /^ *(#####|=====|\$\$\$\$\$): *[0-9]+:/ { ltot++ }
keep && /^branch +[0-9]+ +/ {
  if ($0 ~ /never executed/) {
    btot++
  } else if ($3 == "taken") {
    btot++
    if (($4 + 0) > 0) bhit++
  }
}
END { flush() }
' > "$RAW"

if [[ ! -s "$RAW" ]]; then
  echo "[coverage] ERROR: no gcov data collected (did ctest run?)" >&2
  exit 1
fi

sort -k5 "$RAW" | awk '
{
  lhit = $1; ltot = $2; bhit = $3; btot = $4; rel = $5
  lpos += lhit; ltot_t += ltot; bpos += bhit; btot_t += btot; files++
  lpct = (ltot > 0) ? 100.0 * lhit / ltot : 0.0
  bpct = (btot > 0) ? 100.0 * bhit / btot : 0.0
  printf "[coverage] %-50s lines %7d/%-7d %5.1f%%  branches %7d/%-7d %5.1f%%\n",
         rel, lhit, ltot, lpct, bhit, btot, bpct
}
END {
  lpct = (ltot_t > 0) ? 100.0 * lpos / ltot_t : 0.0
  bpct = (btot_t > 0) ? 100.0 * bpos / btot_t : 0.0
  printf "[coverage] %-50s lines %7d/%-7d %5.1f%%  branches %7d/%-7d %5.1f%%\n",
         "TOTAL (" files " files)", lpos, ltot_t, lpct, bpos, btot_t, bpct
}' | tee "$OUT_DIR/summary.txt"

echo "[coverage] .gcov files and summary.txt are under $OUT_DIR"
