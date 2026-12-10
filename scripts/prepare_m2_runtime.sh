#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

APK_PATH="$ROOT_DIR/SHADOWGUN-v1+7+0+Mali.apk"
OBB_ZIP="$ROOT_DIR/com.madfingergames.shadowgun_mali_ru.zip"
OBB_MEMBER="com.madfingergames.shadowgun/main.170000014.com.madfingergames.shadowgun.obb"
OBB_DIR="$ROOT_DIR/runtime/obb"
OBB_FILE="$OBB_DIR/main.170000014.com.madfingergames.shadowgun.obb"
OBB_EXPECTED_SIZE=305662990
LIB_DIR="$ROOT_DIR/inspection_output/extracted/lib/armeabi-v7a"

if [[ ! -f "$APK_PATH" ]]; then
    echo "ERROR: Missing APK at $APK_PATH" >&2
    exit 1
fi
if [[ ! -f "$OBB_ZIP" ]]; then
    echo "ERROR: Missing OBB zip archive at $OBB_ZIP" >&2
    exit 1
fi

mkdir -p "$OBB_DIR" "$ROOT_DIR/savedata"

NEED_EXTRACT=1
if [[ -f "$OBB_FILE" ]]; then
    CUR_SIZE=$(wc -c < "$OBB_FILE" | tr -d ' ')
    if [[ "$CUR_SIZE" == "$OBB_EXPECTED_SIZE" ]]; then
        NEED_EXTRACT=0
    fi
fi

if [[ "$NEED_EXTRACT" == "1" ]]; then
    echo "[prepare_m2_runtime] Extracting $OBB_MEMBER ($OBB_EXPECTED_SIZE bytes)..."
    unzip -j -o "$OBB_ZIP" "$OBB_MEMBER" -d "$OBB_DIR"
    CUR_SIZE=$(wc -c < "$OBB_FILE" | tr -d ' ')
    if [[ "$CUR_SIZE" != "$OBB_EXPECTED_SIZE" ]]; then
        echo "ERROR: Extracted OBB size $CUR_SIZE != expected $OBB_EXPECTED_SIZE" >&2
        exit 1
    fi
else
    echo "[prepare_m2_runtime] OBB already present ($OBB_EXPECTED_SIZE bytes): $OBB_FILE"
fi

if [[ ! -f "$LIB_DIR/libunity.so" || ! -f "$LIB_DIR/libmain.so" || ! -f "$LIB_DIR/libil2cpp.so" ]]; then
    echo "[prepare_m2_runtime] Extracting lib/armeabi-v7a/*.so into $LIB_DIR..."
    mkdir -p "$LIB_DIR"
    unzip -j -o "$APK_PATH" "lib/armeabi-v7a/*.so" -d "$LIB_DIR"
fi

echo "[prepare_m2_runtime] Ready:"
echo "  LIB_DIR=$LIB_DIR"
echo "  APK_PATH=$APK_PATH"
echo "  OBB_FILE=$OBB_FILE"
