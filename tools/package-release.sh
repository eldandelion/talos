#!/usr/bin/env bash
# Package a playable talos-loader release tarball (armhf binary, no game assets).
#
# Usage: tools/package-release.sh [--version <v>] [--out <dir>] [--bin <path>]
#
# The tarball contains the drop-in loader, a quickstart README, a starter sidecar
# INI, the porting guide and the license, so a user can run an APK without a
# compiler, Docker or a source checkout.
set -euo pipefail

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_DIR="${REPO_DIR}/dist"
BIN="${REPO_DIR}/build-armhf/talos-loader"
VERSION=""

usage() {
  awk 'NR>1 && /^#/ {sub(/^# ?/, ""); print; next} NR>1 {exit}' "${BASH_SOURCE[0]}"
}
die() { echo "package-release: ERROR: $*" >&2; exit 2; }
note() { echo "==> $*"; }

while [ "$#" -gt 0 ]; do
  case "$1" in
    --version) [ "$#" -ge 2 ] || die "--version requires a value"; VERSION="$2"; shift 2 ;;
    --out)     [ "$#" -ge 2 ] || die "--out requires a directory"; OUT_DIR="$2"; shift 2 ;;
    --bin)     [ "$#" -ge 2 ] || die "--bin requires a path"; BIN="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *)         die "unknown option '$1'" ;;
  esac
done

[ -f "${BIN}" ] || die "missing ${BIN}; build it first (see docs/build-armhf.md)"
if [ -z "${VERSION}" ]; then
  VERSION="$(git -C "${REPO_DIR}" describe --tags --always 2>/dev/null || echo dev)"
fi

mkdir -p "${OUT_DIR}"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"
name="talos-loader-armhf-${VERSION}"
stage="$(mktemp -d "${TMPDIR:-/tmp}/talos-release.XXXXXX")/${name}"
mkdir -p "${stage}/docs"

cp "${BIN}" "${stage}/talos-loader"
chmod +x "${stage}/talos-loader"
cp "${REPO_DIR}/LICENSE" "${stage}/LICENSE"
cp "${REPO_DIR}/docs/porting-guide.md" "${stage}/docs/porting-guide.md"

cat > "${stage}/game.ini.example" <<'EOF'
# Starter sidecar recipe. Save as <apk-stem>.ini next to your APK (or talos.ini in
# the same directory) and talos-loader picks it up automatically.
# Generate a traced starting point with:
#   ./talos-loader --generate-config game.ini game.apk

[app]
# package / activity / version are read from the APK manifest unless set here
width = 480
height = 320
dpi = 160
gles = 2
# runtime_mode = "cocos2dx"   # unity | native_activity | cocos2dx (auto-detected)

[paths]
apk = "game.apk"
data_dir = "./savedata"

[jni.deny]
# Hide unused SDK classes from FindClass (class-name prefixes)
# com/google/android/gms/ = true

[jni.hooks]
# Stub missing Java/JNI members. Return specs: void, null, true/false, 123,
# 1.5f, 1.5, "text", argN (pass the N-th parameter through), log.
# static com/vendor/game/MainActivity#getSettingInt(Ljava/lang/String;I)I = arg2
# static com/vendor/game/MainActivity#getDeviceLanguage()Ljava/lang/String; = "en"

[input]
# Gamepad -> touch/key bindings for touch-only games
# a = touch 0.85 0.80
# b = touch 0.15 0.85
# start = key 4

[input.cursor]
# Virtual cursor for menus: hotkey toggles it, left stick moves, A clicks
# hotkey = select
# stick = left
# speed = 240
# log_coords = true
EOF

cat > "${stage}/README.md" <<EOF
# Talos loader ${VERSION} (armhf binary)

Run unmodified 32-bit Android (\`armeabi-v7a\`) games on 32-bit ARM Linux
(\`armhf\`, glibc >= 2.28) — Anbernic RG351P / ArkOS + PortMaster class handhelds,
or an armhf desktop. No compiler, Docker or source checkout needed.

**No game assets are included.** Supply your own legal APK/OBB.

## Requirements

- 32-bit \`armhf\` Linux with glibc >= 2.28 (Debian 10 Buster / ArkOS).
- \`libSDL2-2.0.so.0\` (present on ArkOS / PortMaster devices).
- EGL/GLES drivers (device Mesa or Mali); opened at runtime.
- The APK must ship \`armeabi-v7a\` (or \`armeabi\`) native libraries.

## Quick start

    ./talos-loader game.apk

That parses the manifest, extracts and caches the native libraries under
\`./savedata/lib_cache/<package>/\`, finds the OBB, orders libraries by \`DT_NEEDED\`
and boots the full graphics/audio/input runtime.

Useful flags:

    ./talos-loader --m5 --fullscreen --frames 0 --data-dir ./savedata game.apk
    TALOS_OFFSCREEN=1 ./talos-loader --offscreen --audio dummy --frames 10 game.apk
    ./talos-loader --help

## When a game needs tuning

1. Trace the Java/JNI members Talos does not implement:

       ./talos-loader --generate-config game.ini game.apk

2. Edit \`game.ini\`: uncomment the traced \`[jni.hooks]\` probes and set return
   specs (\`arg2\` for fallback-style getters, \`"en"\`, \`false\`, \`0\`, \`void\`...).
   Add \`[input]\` bindings / \`[input.cursor]\` for touch-only games.
   See \`game.ini.example\` and \`docs/porting-guide.md\`.

3. Run again — the sidecar INI next to the APK is loaded automatically:

       ./talos-loader game.apk

Games that need real Java logic, arrays, callbacks into the guest, or binary
patches need a C++ wrapper instead; see the port catalog:
https://github.com/eldandelion/talos-ports

## Crash diagnostics

Fatal signals print a \`[CRASH]\` report (PC/LR/SP, fault address,
\`module + offset\`) before re-raising. \`TALOS_CRASH_REPORT=0\` disables it;
\`SO_WATCHDOG=<seconds>\` arms a watchdog and \`SO_WATCHDOG_MAPS=1\` appends
\`/proc/self/maps\`. Details in \`docs/porting-guide.md\`.

## License

MIT — see LICENSE. Game binaries and data remain the property of their
respective copyright holders.

Source: https://github.com/eldandelion/talos
EOF

tar -czf "${OUT_DIR}/${name}.tar.gz" -C "$(dirname "${stage}")" "${name}"
rm -rf "$(dirname "${stage}")"
note "packaged ${OUT_DIR}/${name}.tar.gz"

( cd "${OUT_DIR}"
  if command -v sha256sum >/dev/null 2>&1; then sha256sum ./*.tar.gz > SHA256SUMS
  else shasum -a 256 ./*.tar.gz > SHA256SUMS; fi )
note "wrote ${OUT_DIR}/SHA256SUMS"
ls -la "${OUT_DIR}"
