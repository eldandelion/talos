#!/usr/bin/env bash
set -euo pipefail

# Development launch wrapper for Anbernic RG351P (ArkOS / PortMaster armhf KMSDRM + Mali-G31 GBM)
GAMEDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "${GAMEDIR}"

export PORT_32BIT="Y"

for pm_dir in \
  "${PORTMASTER_DIR:-}" \
  "/opt/system/Tools/PortMaster" \
  "/opt/tools/PortMaster" \
  "/roms/ports/PortMaster" \
  "/roms2/ports/PortMaster"; do
  if [ -n "${pm_dir}" ] && [ -f "${pm_dir}/control.txt" ]; then
    export controlfolder="${pm_dir}"
    set +eu
    # shellcheck disable=SC1090
    source "${pm_dir}/control.txt"
    if [ -f "${controlfolder}/device_info.txt" ]; then
      # shellcheck disable=SC1090
      source "${controlfolder}/device_info.txt"
    fi
    if declare -F get_controls >/dev/null 2>&1; then
      get_controls
    fi
    set -eu
    break
  fi
done

export SDL_GAMECONTROLLERCONFIG="${SDL_GAMECONTROLLERCONFIG:-${sdl_controllerconfig:-}}"
export SDL_VIDEODRIVER="${SDL_VIDEODRIVER:-kmsdrm}"
export SDL_AUDIODRIVER="${SDL_AUDIODRIVER:-alsa}"
export LD_LIBRARY_PATH="/usr/local/lib/arm-linux-gnueabihf:/usr/lib/arm-linux-gnueabihf:${GAMEDIR}/libs.armhf${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

EXTRA_ARGS=()
if [ -f "${GAMEDIR}/gamecontrollerdb.txt" ]; then
  EXTRA_ARGS+=(--controller-db "${GAMEDIR}/gamecontrollerdb.txt")
elif [ -n "${controlfolder:-}" ] && [ -f "${controlfolder}/gamecontrollerdb.txt" ]; then
  EXTRA_ARGS+=(--controller-db "${controlfolder}/gamecontrollerdb.txt")
fi

exec "${GAMEDIR}/build-armhf/shadowgun-loader" \
  --m5 \
  --fullscreen \
  --frames 0 \
  --apk "${GAMEDIR}/SHADOWGUN-v1+7+0+Mali.apk" \
  --obb "${GAMEDIR}/runtime/obb/main.170000014.com.madfingergames.shadowgun.obb" \
  --data-dir "${GAMEDIR}/savedata" \
  "${EXTRA_ARGS[@]}" \
  "$@" \
  "${GAMEDIR}/inspection_output/extracted/lib/armeabi-v7a"
