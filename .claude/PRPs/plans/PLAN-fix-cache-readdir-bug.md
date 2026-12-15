# PLAN: Fix apk_extract_libs_cached readdir enumeration bug

## Context

Project: `/Volumes/Files/Programming/android-to-arm-linux` (Talos — Android ARM → ARM Linux translation layer)
Branch: `feat/drop-apk-cache-config-runner`
Plan being implemented: `.claude/PRPs/plans/drop-apk-cache-config-runner.plan.md`

## Verified State

**Build**: green — zero errors, only benign `-Wformat-truncation` warnings in `apk_inspect.c`
**Tests**: 7/7 passing including new `talos_apk_config_tests`
**Docker image**: `shadowgun-armhf-buster`

```bash
# Build + test (primary verification)
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c "cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON && \
           cmake --build build-armhf --parallel 4 && \
           (cd build-armhf && ctest --output-on-failure)"
```

## Files Created/Modified (all done, all compiling)

| File | Status |
|------|--------|
| `include/loader/talos_zip.h` | NEW |
| `src/loader/talos_zip.c` | NEW |
| `include/loader/apk_inspect.h` | NEW |
| `src/loader/apk_inspect.c` | NEW |
| `include/loader/talos_config.h` | NEW |
| `src/loader/talos_config.c` | NEW |
| `include/loader/talos_jni_runtime.hpp` | NEW |
| `src/jni/talos_jni_runtime.cpp` | NEW |
| `tests/test_apk_config.cpp` | NEW |
| `src/stubs/ndk_stubs_m1.c` | MODIFIED — `load_asset_from_apk` now uses `talos_zip_*`; removed `read_le16`/`read_le32`/`zlib.h` |
| `include/loader/so_util.h` | MODIFIED — added `dt_needed[][128]`, `dt_needed_count`, `so_read_dt_needed()`, `talos_sort_libs_by_deps()` |
| `src/loader/so_util.c` | MODIFIED — DT_NEEDED collection in `so_load()`, two new functions appended |
| `include/loader/m2_runtime.h` | MODIFIED — added `generate_config_path`, `jni_hooks`, `jni_hook_count` |
| `src/jni/jni_bridge_m2.cpp` | MODIFIED — trace enable, hook registration in `jni_m2_init()`, trace flush in `jni_m2_shutdown()` |
| `src/loader/talos_app.c` | MODIFIED — APK/INI positional detection, config loading, `--config`, `--generate-config`, lib discovery + DT_NEEDED sort, trace flush before `_exit()` |
| `CMakeLists.txt` | MODIFIED — new sources + `talos_apk_config_tests` target |

## THE OPEN BUG

**Symptom**: `apk_extract_libs_cached` writes `.so` files to disk successfully, then the `readdir` enumeration finds zero of them and returns `-1`.

**Reproduce**:
```bash
docker run --rm -v "$(pwd)":/src -w /src shadowgun-armhf-buster \
  bash -c "./build-armhf/talos-loader 'Hotline+Miami+ver.1.61_SDK23_with.cache (1).apk' \
           --m1-only --data-dir /tmp/smoke 2>&1; \
           echo '--- disk contents ---'; \
           ls -la /tmp/smoke/lib_cache/com.devolver.hlm1/"
```

**Observed output**:
```
[CACHE] Extracted 3 libraries to /tmp/smoke/lib_cache/com.devolver.hlm1
[CACHE] No native libraries available in /tmp/smoke/lib_cache/com.devolver.hlm1
[APK] FAIL extracting libraries
--- disk contents ---
libAmazonGamesJni.so   (304416 bytes, -rwxr-xr-x)
libTestSuite.so        (6722980 bytes, -rwxr-xr-x)
libfmodex.so           (871096 bytes, -rwxr-xr-x)
.talos_cache.stamp     (48 bytes)
```

Files exist with correct names/permissions; `readdir` sees none of them.

**Code under investigation** — `src/loader/apk_inspect.c`:

- Extraction loop: lines ~607-625, writes via `talos_zip_extract_to_file(zip, e, dest, 0755)`
- `ends_with()` helper: lines 414-418 — logic appears correct (`strcmp(s + ls - lf, suffix) == 0`)
- `cache_dir` declared: line 577, `snprintf` at 578 — function-scope, no shadowing
- Enumeration loop: lines 646-658:
```c
DIR *d = opendir(cache_dir);          // line 646
if (!d) { ...; return -1; }
size_t count = 0;
struct dirent *de;
while ((de = readdir(d)) != NULL) {  // line 653
    if (!ends_with(de->d_name, ".so")) continue;
    if (out_libs && count < max_libs)
        snprintf(out_libs[count], 128, "%s", de->d_name);
    count++;
}
closedir(d);
if (count == 0) { ...; return -1; }  // line 662 — hits this
```

**Hypotheses to test in order**:
1. `readdir` stale directory stream — extraction and enumeration in same process without `rewinddir`; try closing and reopening the dir, or `opendir` after a `sync()`.
2. `out_libs` parameter is NULL and the `snprintf` guard prevents the copy, but `count++` is inside the `if` — **re-read lines 655-657 carefully**: if `count++` is nested inside `if (out_libs && count < max_libs)`, then NULL `out_libs` → count never increments. This is the most likely cause.
3. `d_type` / filesystem quirk on the Docker overlay fs.

**First thing to check**: the exact brace nesting of lines 655-657. If `count++` sits inside the `if (out_libs && ...)` block, move it outside.

## After Bug Fix

1. Re-run smoke test above — expect `[CACHE] 3 native libraries ready` then M1 verification.
2. Run full ctest — expect 7/7.
3. Verify cache HIT path: run the same command twice, second run should log `[CACHE] Hit for ...` and skip extraction.
4. Smoke test the `.ini` path: `talos-loader some.ini` with `[paths] apk = game.apk`.
5. Smoke test `--generate-config /tmp/gen.ini` with `--m2 --m2-frames=2`.

## Remaining Plan Work (after bug fix)

- `tests/test_apk_config.cpp` currently has a minimal placeholder (ZIP basic, INI parse, two negative tests). The comprehensive version from the plan's Task 7 was deferred. Expand if time allows: AXML UTF-16LE, cache stamp invalidation, OBB priority, DT_NEEDED synthetic ELF sort, dynamic JNI hook invocation.
- `apk_inspect.c` `-Wformat-truncation` warnings: ~14 instances, all benign (bounded snprintf). Optionally add `-Wno-format-truncation` or widen buffers.

## Key Patterns (for consistency)

- Error returns: `0` success, `-1` failure
- Log prefixes: `[ZIP]`, `[APK]`, `[CACHE]`, `[SO]`, `[CFG]`, `[JNI-HOOK]`, `[JNI-GEN]`
- C11 only in `src/loader/*.c` — no C++ headers
- `talos_app.c` is pure C11; `talos_jni_runtime.hpp` is C-compatible (`extern "C"` guarded)
- Test macro: `TEST_CHECK(cond)` with `std::fprintf(stderr, "[FAIL] ...")` + `std::abort()`
