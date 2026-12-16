# Implementation Report: Talos Architecture Hardening — Phase 1

## Summary
Implemented **Phase 1 only** (test integrity and dead-code removal) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`:

- **Task 1.1**: Re-enabled `tests/test_m1_abi.c` assertions in Release builds by `#undef NDEBUG` before `<assert.h>`; all 116 `assert()` calls unchanged.
- **Task 1.2**: Removed confirmed dead APIs/wrappers (`jni_get_orig_hardfp_interface`, three `talos_jni_*` aliases + inline `talos_jni_str_or`, `jni_m2_request_quit`, `m5_input_set_display_size`/`m5_input_reset_stats`, `jni_bridge_dump_classes`, `egl_m1_lookup`/`ndk_m1_lookup`/`softfp_math_lookup`, `hook_arm`/`hook_thumb`/`hook_addr`), write-only `m4_audio_stats_t.bytes_queued`, dead macros (`ZIP_EOCD_SIG`, unused M2/M3 EGL/GL constants, five unused `SL_*` constants, `M5_GAMEPAD_SOURCES`), and unused includes.
- **Task 1.3**: Created shared `tests/test_util.h` (`TEST_CHECK`, `rm_nftw_cb`, `rm_rf_dir`, `make_temp_dir`); removed duplicate helpers from the six C++ test suites; fixed the `/tmp/talos_ndk_test_*` leak in `tests/test_ndk_runtime.cpp` on both normal and abort/failure paths.
- **Task 1.4**: Corrected `README.md:9` loader claim: supported relocations `R_ARM_RELATIVE`, `R_ARM_ABS32`, `R_ARM_GLOB_DAT`, `R_ARM_JUMP_SLOT`; `R_ARM_IRELATIVE` rejected; TLS not supported.

Phases 2–7 were **not** implemented.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | XL (whole 7-phase plan) | Low–Medium (Phase 1 only) |
| Confidence | Not specified | High |
| Files Changed | 32 (whole plan: 12 created, 20 updated) | 31 (Phase 1: 1 created, 30 updated) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 1.1 | Make ABI assertions release-safe | [done] Complete | `tests/test_m1_abi.c`: `#undef NDEBUG` before `<assert.h>`; object references `__assert_fail`; Release `talos_abi_tests` prints all `[PASS]` lines |
| 1.2 | Remove confirmed dead code and write-only state | [done] Complete | Deviated — kept `<unistd.h>` in `bionic_net_misc.c` (needed for `syscall()`) |
| 1.3 | Consolidate test harness helpers and fix temp-dir leaks | [done] Complete | Deviated — helpers are `static inline`; added `<string>` to `test_util.h`; NDK cleanup uses `atexit` + `SIGABRT` handler |
| 1.4 | Correct documentation drift | [done] Complete | Line matches `src/loader/so_util.c:388-402` behavior |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release build: zero first-party warnings (only known `third_party/libjnivm` warnings); tree-wide grep for removed symbols returned no hits |
| Unit Tests | [done] Pass | ctest 7/7 passed (100%, 3.77 sec); 0 new test functions (Phase 1 hardens/consolidates existing suites) |
| Build | [done] Pass | `cmake -B build-armhf -DCMAKE_BUILD_TYPE=Release -DTALOS_BUILD_TESTS=ON -DTALOS_BUILD_CLI=ON && cmake --build build-armhf --parallel 4` |
| Integration | N/A | No runtime/CLI behavior changes in Phase 1 |
| Edge Cases | [done] Pass | Release `-DNDEBUG` present in `flags.make` yet asserts active; normal `talos_ndk_tests` leaves 0 `/tmp/talos_ndk_test_*` dirs; forced failure via `LD_PRELOAD` `mkdir` failure aborts with `[FAIL] test_ndk_runtime.cpp:348` and leaves 0 dirs; full ctest leaves 0 `/tmp/talos_*` / `/tmp/sg_*` dirs |

## Files Changed

| File | Action | Lines |
|---|---|---|
| `tests/test_util.h` | CREATED | +37 |
| `README.md` | UPDATED | +1 / -1 |
| `include/loader/jni_and_stubs.h` | UPDATED | +1 / -5 |
| `include/loader/m2_runtime.h` | UPDATED | +0 / -1 |
| `include/loader/m4_audio.h` | UPDATED | +0 / -1 |
| `include/loader/m5_input.h` | UPDATED | +0 / -3 |
| `include/loader/so_util.h` | UPDATED | +0 / -5 |
| `include/loader/talos_jni_ext.hpp` | UPDATED | +0 / -9 |
| `src/abi/bionic_pthread.c` | UPDATED | +0 / -1 |
| `src/abi/softfp_math_wrappers.c` | UPDATED | +0 / -11 |
| `src/audio/opensl_sdl2_m4.c` | UPDATED | +0 / -6 |
| `src/graphics/egl_gles_m3.c` | UPDATED | +0 / -7 |
| `src/input/sdl2_input_m5.c` | UPDATED | +0 / -14 |
| `src/jni/android_classes_m2.cpp` | UPDATED | +0 / -14 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +0 / -4 |
| `src/jni/jni_softfp_hooks.cpp` | UPDATED | +0 / -4 |
| `src/jni/jni_softfp_hooks.h` | UPDATED | +0 / -3 |
| `src/loader/dynlib_table.c` | UPDATED | +0 / -2 |
| `src/loader/so_util.c` | UPDATED | +0 / -46 |
| `src/loader/talos_zip.c` | UPDATED | +0 / -1 |
| `src/stubs/egl_gles_headless_m2.c` | UPDATED | +0 / -10 |
| `src/stubs/egl_stubs_m1.c` | UPDATED | +0 / -13 |
| `src/stubs/jni_bridge_m1.cpp` | UPDATED | +0 / -10 |
| `src/stubs/ndk_stubs_m1.c` | UPDATED | +0 / -10 |
| `tests/test_apk_config.cpp` | UPDATED | +8 / -32 |
| `tests/test_m1_abi.c` | UPDATED | +5 / -1 |
| `tests/test_m2_boot.cpp` | UPDATED | +1 / -29 |
| `tests/test_m3_graphics.cpp` | UPDATED | +1 / -29 |
| `tests/test_m4_audio.cpp` | UPDATED | +1 / -32 |
| `tests/test_m5_input.cpp` | UPDATED | +1 / -30 |
| `tests/test_ndk_runtime.cpp` | UPDATED | +32 / -8 |

## Deviations from Plan

1. **`tests/test_util.h` helpers use `static inline`** (plan said copy `rm_nftw_cb`/`rm_rf_dir`/`make_temp_dir` verbatim as `static`). WHY: suites that do not call all helpers (e.g. `test_m3_graphics.cpp`, `test_m4_audio.cpp`) would emit `-Wunused-function` warnings under `-Wall -Wextra`, violating the zero-warning requirement.
2. **Added `#include <string>` to `tests/test_util.h`**. WHY: `make_temp_dir` returns `std::string`; the plan's include list omitted it and the header must be self-contained.
3. **Did not remove `#include <unistd.h>` from `src/abi/bionic_net_misc.c`** (listed in Task 1.2). WHY: `syscall()` at line 364 is declared in `<unistd.h>`; removal caused `-Wimplicit-function-declaration`. Restored the include, leaving that file with no net change.
4. **NDK temp-dir cleanup extended beyond the literal minimum** (`rm_rf_dir` before `main` returns): added `g_tmp_dirs` tracking, `std::atexit(cleanup_tmp_dirs)`, and a `SIGABRT` handler (`cleanup_on_signal`) because `TEST_CHECK` calls `std::abort()`, which bypasses `atexit`. WHY: plan requires "including on failure paths where practical" and the edge-case checklist requires temp dirs removed on failure paths.
5. **Removed additional now-unused includes from test files** (`<ftw.h>`, `<sys/stat.h>`, `<unistd.h>`, `<vector>`, `<cstdlib>`, `<string>`, `<dirent.h>` where no longer referenced) as part of helper consolidation / zero-warning validation.
6. **Plan not archived to `.claude/PRPs/plans/completed/`**. WHY: the user requested only Phase 1 of a 7-phase plan; moving the whole plan would misrepresent Phases 2–7 as completed. Plan remains at `.claude/PRPs/plans/talos-architecture-hardening.plan.md`.
7. **Report filename is `talos-architecture-hardening-report.md`** scoped to Phase 1 (no PRD phase tracking applicable).

## Issues Encountered

- Removing `<unistd.h>` from `src/abi/bionic_net_misc.c` produced an implicit-declaration warning for `syscall()`; resolved by restoring the include. No other build or test issues.

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| — | 0 new | Phase 1 contains no new behavior; it restores Release assertion execution (`tests/test_m1_abi.c`) and consolidates existing test harnesses. Existing 7 suites all pass. |

## Next Steps
- [ ] Code review via `/code-review`
- [ ] Commit changes
- [ ] Proceed to Phase 2 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 2`
