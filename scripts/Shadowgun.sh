#!/usr/bin/env bash
set -euo pipefail

# Standalone PortMaster launcher for Anbernic RG351P (ArkOS armhf KMSDRM + Mali-G31 GBM)
# Supports both PortMaster nested layout (/roms/ports/Shadowgun.sh + shadowgun/)
# and self-contained directory layout (/roms/ports/shadowgun/Shadowgun.sh + shadowgun-loader).

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -d "${SCRIPT_DIR}/shadowgun" ]; then
  GAMEDIR="${SCRIPT_DIR}/shadowgun"
elif [ -x "${SCRIPT_DIR}/shadowgun-loader" ] || [ -f "${SCRIPT_DIR}/SHADOWGUN-v1+7+0+Mali.apk" ]; then
  GAMEDIR="${SCRIPT_DIR}"
else
  GAMEDIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
fi
cd "${GAMEDIR}"

export PORT_32BIT="Y"

# Optional PortMaster control.txt integration (sets SDL_GAMECONTROLLERCONFIG & helper hooks)
PM_CONTROL=""
for pm_dir in \
  "${PORTMASTER_DIR:-}" \
  "/opt/system/Tools/PortMaster" \
  "/opt/tools/PortMaster" \
  "/roms/ports/PortMaster" \
  "/roms2/ports/PortMaster"; do
  if [ -n "${pm_dir}" ] && [ -f "${pm_dir}/control.txt" ]; then
    export controlfolder="${pm_dir}"
    PM_CONTROL="${pm_dir}/control.txt"
    break
  fi
done

if [ -n "${PM_CONTROL}" ]; then
  set +eu
  # shellcheck disable=SC1090
  source "${PM_CONTROL}"
  if [ -f "${controlfolder}/device_info.txt" ]; then
    # shellcheck disable=SC1090
    source "${controlfolder}/device_info.txt"
  fi
  if declare -F get_controls >/dev/null 2>&1; then
    get_controls
  fi
  set -eu
fi

export SDL_GAMECONTROLLERCONFIG="${SDL_GAMECONTROLLERCONFIG:-${sdl_controllerconfig:-}}"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-kmsdrm}"
export SDL_AUDIODRIVER="${SDL_AUDIODRIVER:-alsa}"
export LD_LIBRARY_PATH="/usr/local/lib/arm-linux-gnueabihf:/usr/lib/arm-linux-gnueabihf:${GAMEDIR}/libs.armhf${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

LOADER_BIN="${GAMEDIR}/shadowgun-loader"
if [ ! -x "${LOADER_BIN}" ] && [ -x "${GAMEDIR}/build-armhf/shadowgun-loader" ]; then
  LOADER_BIN="${GAMEDIR}/build-armhf/shadowgun-loader"
fi

LIBDIR="${GAMEDIR}/lib"
if [ ! -d "${LIBDIR}" ] && [ -d "${GAMEDIR}/inspection_output/extracted/lib/armeabi-v7a" ]; then
  LIBDIR="${GAMEDIR}/inspection_output/extracted/lib/armeabi-v7a"
fi

APK_PATH="${GAMEDIR}/SHADOWGUN-v1+7+0+Mali.apk"
OBB_PATH="${GAMEDIR}/main.170000014.com.madfingergames.shadowgun.obb"
if [ ! -f "${OBB_PATH}" ] && [ -f "${GAMEDIR}/runtime/obb/main.170000014.com.madfingergames.shadowgun.obb" ]; then
  OBB_PATH="${GAMEDIR}/runtime/obb/main.170000014.com.madfingergames.shadowgun.obb"
fi

if [ ! -x "${LOADER_BIN}" ]; then
  echo "[Shadowgun.sh] ERROR: Missing executable loader binary: ${LOADER_BIN}" >&2
  exit 1
fi
if [ ! -d "${LIBDIR}" ]; then
  echo "[Shadowgun.sh] ERROR: Missing Android ARMv7 library dir: ${LIBDIR}" >&2
  exit 1
fi
if [ ! -f "${APK_PATH}" ]; then
  echo "[Shadowgun.sh] ERROR: Missing APK: ${APK_PATH}" >&2
  exit 1
fi
if [ ! -f "${OBB_PATH}" ]; then
  echo "[Shadowgun.sh] ERROR: Missing OBB: ${OBB_PATH}" >&2
  exit 1
fi

EXTRA_ARGS=()
if [ -f "${GAMEDIR}/gamecontrollerdb.txt" ]; then
  EXTRA_ARGS+=(--controller-db "${GAMEDIR}/gamecontrollerdb.txt")
elif [ -n "${controlfolder:-}" ] && [ -f "${controlfolder}/gamecontrollerdb.txt" ]; then
  EXTRA_ARGS+=(--controller-db "${controlfolder}/gamecontrollerdb.txt")
fi

mkdir -p "${GAMEDIR}/savedata"
LOG_FILE="${GAMEDIR}/log.txt"
: > "${LOG_FILE}"

if [ -n "${ESUDO:-}" ]; then
  set +e
  ${ESUDO} chmod 666 /dev/tty0 2>/dev/null || true
  set -e
fi

rc=0
"${LOADER_BIN}" \
  --m5 \
  --fullscreen \
  --frames 0 \
  --apk "${APK_PATH}" \
  --obb "${OBB_PATH}" \
  --data-dir "${GAMEDIR}/savedata" \
  "${EXTRA_ARGS[@]}" \
  "$@" \
  "${LIBDIR}" >> "${LOG_FILE}" 2>&1 || rc=$?

set +eu
if declare -F pm_finish >/dev/null 2>&1; then
  pm_finish
else
  if [ -n "${ESUDO:-}" ]; then
    ${ESUDO} systemctl restart oga_events >/dev/null 2>&1 &
  fi
  if [ -w /dev/tty0 ]; then
    printf "\033c" > /dev/tty0 2>/dev/null || true
  fi
fi
set -eu

exit "${rc}"
