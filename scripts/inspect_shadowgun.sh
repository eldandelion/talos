#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 1 ]]; then
  echo "Usage: $0 <path-to-shadowgun.apk> [path-to-obb-or-cache-zip] [output-dir]" >&2
  exit 1
fi

APK_PATH="$1"
OBB_OR_ZIP_PATH="${2:-}"
OUT_DIR="${3:-./inspection_output}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ ! -f "$APK_PATH" ]]; then
  echo "Error: APK not found: $APK_PATH" >&2
  exit 1
fi

mkdir -p "$OUT_DIR/extracted" "$OUT_DIR/jadx" "$OUT_DIR/disasm" "$OUT_DIR/.jadx_xdg"

echo "[1/6] Indexing APK archive..."
unzip -l "$APK_PATH" > "$OUT_DIR/apk_contents.txt"
if [[ -n "$OBB_OR_ZIP_PATH" ]]; then
  if [[ ! -f "$OBB_OR_ZIP_PATH" ]]; then
    echo "Error: OBB/cache file not found: $OBB_OR_ZIP_PATH" >&2
    exit 1
  fi
  unzip -l "$OBB_OR_ZIP_PATH" > "$OUT_DIR/obb_contents.txt" || true
fi

echo "[2/6] Extracting armeabi-v7a/armeabi .so libraries, Managed/IL2CPP metadata, and DEX..."
unzip -q -o "$APK_PATH" \
  "lib/armeabi-v7a/*.so" \
  "lib/armeabi/*.so" \
  "assets/bin/Data/Managed/*" \
  "assets/bin/Data/Managed/*/*" \
  "assets/bin/Data/*.xml" \
  "classes*.dex" \
  "AndroidManifest.xml" \
  -d "$OUT_DIR/extracted" || true

# Detect Android build-tools (aapt2 / dexdump) if present
BUILD_TOOLS_DIR=""
for sdk_root in "${ANDROID_HOME:-}" "${ANDROID_SDK_ROOT:-}" "$HOME/Library/Android/sdk" "/usr/lib/android-sdk"; do
  if [[ -n "$sdk_root" && -d "$sdk_root/build-tools" ]]; then
    latest_bt="$(ls -1 "$sdk_root/build-tools" | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1 || true)"
    if [[ -n "$latest_bt" ]]; then
      BUILD_TOOLS_DIR="$sdk_root/build-tools/$latest_bt"
      break
    fi
  fi
done

echo "[3/6] Inspecting AndroidManifest.xml and DEX bytecode..."
if [[ -n "$BUILD_TOOLS_DIR" && -x "$BUILD_TOOLS_DIR/aapt2" ]]; then
  "$BUILD_TOOLS_DIR/aapt2" dump badging "$APK_PATH" > "$OUT_DIR/aapt2_badging.txt" || true
  "$BUILD_TOOLS_DIR/aapt2" dump xmltree --file AndroidManifest.xml "$APK_PATH" > "$OUT_DIR/manifest_tree.txt" || true
fi

if command -v jadx >/dev/null 2>&1; then
  # Isolate XDG dirs so jadx runs cleanly under restricted sandboxes
  XDG_CONFIG_HOME="$OUT_DIR/.jadx_xdg/config" \
  XDG_CACHE_HOME="$OUT_DIR/.jadx_xdg/cache" \
  XDG_DATA_HOME="$OUT_DIR/.jadx_xdg/data" \
    jadx --no-res -d "$OUT_DIR/jadx" "$APK_PATH" > "$OUT_DIR/jadx.log" 2>&1 || true
  if [[ -d "$OUT_DIR/jadx/sources" ]]; then
    grep -rnE "System\.loadLibrary|native |UnityPlayer|FMODAudioDevice|AudioTrack|ReflectionHelper|com\.android\.vending|billing|xperia|moga|ouya|tegra|flurry|tapjoy|madfinger" \
      "$OUT_DIR/jadx/sources" > "$OUT_DIR/java_surface_grep.txt" || true
  fi
else
  echo "Warning: jadx not found; skipping Java decompilation." | tee "$OUT_DIR/java_surface_grep.txt"
fi

if [[ -n "$BUILD_TOOLS_DIR" && -x "$BUILD_TOOLS_DIR/dexdump" ]]; then
  for dex in "$OUT_DIR/extracted"/classes*.dex; do
    [[ -f "$dex" ]] || continue
    "$BUILD_TOOLS_DIR/dexdump" -f "$dex" | grep -E "Class descriptor|Method name|descriptor" > "$OUT_DIR/$(basename "$dex")_classes.txt" || true
  done
fi

echo "[4/6] Running pure-Python ELF32 + ECMA-335 Managed DLL audit..."
SO_FILES=()
while IFS= read -r -d '' f; do SO_FILES+=("$f"); done < <(find "$OUT_DIR/extracted" -name "*.so" -print0 | sort -z)
DLL_FILES=()
while IFS= read -r -d '' f; do DLL_FILES+=("$f"); done < <(find "$OUT_DIR/extracted" -name "*.dll" -print0 | sort -z)

python3 "$SCRIPT_DIR/audit_android_unity.py" \
  ${SO_FILES:+--elf "${SO_FILES[@]}"} \
  ${DLL_FILES:+--dll "${DLL_FILES[@]}"} \
  --out "$OUT_DIR/audit_report.json"

echo "[5/6] Exporting dynamic symbol tables and searching strings (if objdump/strings available)..."
OBJDUMP_BIN=""
for cand in arm-linux-gnueabihf-objdump llvm-objdump objdump; do
  if command -v "$cand" >/dev/null 2>&1; then
    OBJDUMP_BIN="$cand"
    break
  fi
done

if [[ -n "$OBJDUMP_BIN" ]]; then
  for so in "${SO_FILES[@]}"; do
    base="$(basename "$so")"
    "$OBJDUMP_BIN" -T "$so" > "$OUT_DIR/disasm/${base}.dynsym.txt" 2>/dev/null || true
    "$OBJDUMP_BIN" -d "$so" 2>/dev/null | grep -n -C 5 -E "mrc\s+p15,\s*#?0,.*c13,\s*c0,\s*#?3|__sF|sigaction@plt" \
      > "$OUT_DIR/disasm/${base}.tls_sig_sF_context.txt" || true
  done
fi

echo "[6/6] Optional managed IL disassembly (ilspycmd / monodis)..."
for dll in "$OUT_DIR/extracted/assets/bin/Data/Managed"/Assembly-*.dll; do
  [[ -f "$dll" ]] || continue
  base="$(basename "$dll" .dll)"
  if command -v ilspycmd >/dev/null 2>&1; then
    mkdir -p "$OUT_DIR/cs_${base}"
    ilspycmd -p -o "$OUT_DIR/cs_${base}" "$dll" || true
  elif command -v monodis >/dev/null 2>&1; then
    monodis "$dll" > "$OUT_DIR/disasm/${base}.il" || true
  fi
done

echo "Done. Review:"
echo "  - $OUT_DIR/audit_report.json (ELF DT_NEEDED, UND symbols, relocs, .ARM.attributes, Java_*, TLS MRC hits, DLL P/Invoke & AndroidJNI refs)"
echo "  - $OUT_DIR/java_surface_grep.txt (decompiled UnityPlayer, FMODAudioDevice, SDKs)"
echo "  - $OUT_DIR/disasm/*.dynsym.txt"
