# Implementation Report: Talos Architecture Hardening — Phase 6

## Summary

Implemented **Phase 6 only** (shared defaults, utilities, config ownership, streaming ZIP, EGL seam) of `.claude/PRPs/plans/talos-architecture-hardening.plan.md`, then ran one round of independent read-only sub-agent code review of the uncommitted diff and fixed both genuine findings before re-validating:

- **Task 6.1**: Created `include/loader/talos_defaults.h` (`TALOS_DEFAULT_WIDTH 480`, `TALOS_DEFAULT_HEIGHT 320`, `TALOS_DEFAULT_DPI 160`, `TALOS_DEFAULT_SAMPLE_RATE 44100`, `TALOS_DEFAULT_CHANNELS 2`, `TALOS_DEFAULT_BUFFER_FRAMES 512`, `TALOS_EGL_NONE 0x3038`, `TALOS_MAX_EGL_ATTRS 64`) and replaced duplicated default magic numbers in `talos_cli.c`, `talos_app.c`, `android_classes_m2.hpp/.cpp`, `jni_bridge_m2.cpp`, `egl_gles_headless_m2.c`, `egl_gles_m3.c`, `egl_stubs_m1.c`, `sdl2_input_m5.c`, `ndk_stubs_m1.c`, `opensl_sdl2_m4.c` and in the tests that assert defaults (`test_cli.cpp`, `test_m2_state.cpp`). Pure symbolic replacement — no default value changed. EGL protocol constants (`EGL_WIDTH 0x3057`, `EGL_HEIGHT 0x3056`, `M3_EGL_*`) stay locally named so protocol ids remain distinguishable from runtime defaults.
- **Task 6.2**: Created `include/loader/talos_strutil.h` + `src/loader/talos_strutil.c` (`talos_strdup`, `talos_trim_inplace`, `talos_append_str`, `talos_read_le16`, `talos_read_le32`, `talos_join_path_bounded`) and compiled them into `talos_loader`. Deleted `cfg_strdup`/`trim_inplace`/`cfg_append_str` (`talos_config.c`), `axml_strdup`/`bounded_append`/`path_join_n`/`rd_u16`/`rd_u32` (`apk_inspect.c`), and the static `read_le16`/`read_le32` (`talos_zip.c`). Added `char base_dir[1024]` to `talos_config_t`, captured by `talos_config_load`, read by the new `cfg_resolve_path(cfg, ...)` and cleared by the existing `memset` in `talos_config_free`; the process-global `g_cfg_base_dir` is gone (0 grep hits in `src`/`include`/`tests`). Path semantics are unchanged: absolute values and exactly `"./savedata"` pass through, `~/`/bare `~` expand `$HOME`, other relative values anchor to `base_dir` unless it is empty or `"."`, truncation bounds identical.
- **Task 6.3**: `talos_zip_extract_to_file` no longer allocates `entry->comp_size`; the DEFLATE path inflates through two 64 KiB stack chunks, keeps zlib's own input cursor, switches to `Z_FINISH` once every compressed byte has been delivered, guards against no-progress, requires `Z_STREAM_END` plus `total_out == uncomp_size`, and preserves `chmod(dest_path, mode)` on success only. The uncompressed chunk loop and `talos_zip_read_entry` (whole-buffer API for metadata/AXML) are untouched; the misleading "streaming" comment is now accurate.
- **Task 6.4**: Created the EGL seam `include/graphics/egl_common.h` with `egl_backend_desc_t { name, get_entries, lookup, reset_counters }` and added `egl_m1_get_backend`, `egl_gles_m2_get_backend`, `m3_graphics_get_backend` returning file-scope `static const` descriptors over the existing tables — no function bodies moved, no backend merged. Prototypes live in `include/loader/jni_and_stubs.h`, `m2_runtime.h`, `m3_graphics.h`, which include the seam header. M2/M3 attribute loops are bounded by `TALOS_MAX_EGL_ATTRS` and terminated by `TALOS_EGL_NONE`.

Phases 1–5 and Phase 7 were **not** modified.

## Assessment vs Reality

| Metric | Predicted (Plan) | Actual |
|---|---|---|
| Complexity | Low–Medium (mechanical dedup + one algorithmic change) | Medium — the ZIP streaming rewrite and the public-header placement of the EGL seam needed real design work |
| Confidence | High | High |
| Files Changed | 4 created + ~14 updated (plan text) | 4 created + 25 updated (incl. 5 test suites) |
| Behaviour change expected | None | None (13/13 suites identical before and after) |

## Tasks Completed

| # | Task | Status | Notes |
|---|---|---|---|
| 6.1 | Shared defaults header, dedup magic numbers | [done] Complete | 8 macros; 13 production files + 2 test files converted; Unity lib list **not** moved (no duplication remains — Deviation #2) |
| 6.2 | Shared str/LE utilities + config-owned `base_dir` | [done] Complete | 6 shared helpers; `g_cfg_base_dir` removed; exact path semantics preserved (Deviations #3–#5) |
| 6.3 | Streaming compressed ZIP extraction | [done] Complete | `malloc(comp_size)` gone; 3 new ZIP cases in `test_apk_config.cpp` incl. chunk-multiple boundary and zero-length deflated entry (Deviation #6) |
| 6.4 | EGL backend seam + shared constants (partial) | [done] Complete | Descriptor accessors for M1/M2/M3; descriptor-only header at `include/graphics/` (Deviations #7–#10); M3 live backend deliberately not merged into M2 |

## Validation Results

| Level | Status | Notes |
|---|---|---|
| Static Analysis | [done] Pass | Release clean rebuild (`--clean-first --parallel 4`) rc 0, **zero first-party warnings/errors** (only vendored `third_party/libjnivm` warnings); Debug build rc 0 with the one pre-existing `src/loader/talos_runtime.c:572` `-Wformat-truncation` warning (Phase 3 code, untouched); `git diff --check` clean for every Phase 6 path |
| Unit Tests | [done] Pass | Release ctest **13/13** (4.16 s after the clean rebuild; 4.19 s / 4.25 s at intermediate steps); Debug ctest **13/13** (6.11 s); `talos_apk_config_tests` now covers 6 ZIP entries + INI base-dir ownership |
| Build | [done] Pass | Release and Debug both reconfigured cleanly after the CMake source addition |
| Integration | [done] Pass (in-suite) | No synthetic APK run added: `talos_runtime_prepare_tests::test_prepare_ini_merge_and_order` loads a real INI through the production prepare path (exercises `base_dir` capture + `[paths]` anchoring), and `talos_cli_tests` keeps the positional `.ini` cases; `talos_cli_help`/`talos_cli_bad_flag` smoke unchanged |
| Edge Cases | [done] Pass | Absolute / `"./savedata"` / `$HOME` / relative / `"."` base-dir path resolution; INI dir with no directory component; second config loaded from another directory in the same process; `base_dir` cleared by free; >64 KiB deflated entry across several input chunks; uncompressed size an exact multiple of `ZIP_CHUNK_SZ`; deflated entry with `comp_size == 0`; stored empty entry; mode bits preserved; NUL/0xFF bytes inside compressed payload |

## Files Changed

| File | Action | Lines |
|---|---|---|
| `include/loader/talos_defaults.h` | CREATED | 15 |
| `include/loader/talos_strutil.h` | CREATED | 31 |
| `src/loader/talos_strutil.c` | CREATED | 58 |
| `include/graphics/egl_common.h` | CREATED | 21 |
| `src/loader/talos_zip.c` | UPDATED | +57 / -43 |
| `src/loader/apk_inspect.c` | UPDATED | +48 / -84 |
| `src/loader/talos_config.c` | UPDATED | +51 / -76 |
| `src/audio/opensl_sdl2_m4.c` | UPDATED | +15 / -14 |
| `src/graphics/egl_gles_m3.c` | UPDATED | +18 / -5 |
| `src/stubs/egl_gles_headless_m2.c` | UPDATED | +18 / -4 |
| `src/stubs/egl_stubs_m1.c` | UPDATED | +17 / -2 |
| `src/input/sdl2_input_m5.c` | UPDATED | +9 / -8 |
| `src/stubs/ndk_stubs_m1.c` | UPDATED | +3 / -2 |
| `src/loader/talos_cli.c` | UPDATED | +6 / -5 |
| `src/loader/talos_app.c` | UPDATED | +4 / -3 |
| `src/jni/android_classes_m2.hpp` | UPDATED | +4 / -3 |
| `src/jni/android_classes_m2.cpp` | UPDATED | +3 / -3 |
| `src/jni/jni_bridge_m2.cpp` | UPDATED | +4 / -3 |
| `include/loader/talos_config.h` | UPDATED | +3 (base_dir field) |
| `include/loader/m3_graphics.h` | UPDATED | +4 |
| `include/loader/m2_runtime.h` | UPDATED | +2 |
| `include/loader/jni_and_stubs.h` | UPDATED | +2 |
| `CMakeLists.txt` | UPDATED | +1 (`talos_strutil.c` in `talos_loader`) |
| `tests/test_apk_config.cpp` | UPDATED | +95 / -2 |
| `tests/test_m3_graphics.cpp` | UPDATED | +11 |
| `tests/test_m1_abi.c` | UPDATED | +10 |
| `tests/test_m2_boot.cpp` | UPDATED | +10 |
| `tests/test_cli.cpp` | UPDATED | +7 / -6 |
| `tests/test_m2_state.cpp` | UPDATED | +3 / -3 |

Net: 352 insertions / 271 deletions across 25 tracked files, plus 125 lines in 4 new files.

## Deviations from Plan

1. **Task 6.1 file list extended to `opensl_sdl2_m4.c` and `egl_stubs_m1.c`.** WHAT: 6 fallback sites in the audio backend now use `TALOS_DEFAULT_SAMPLE_RATE`/`_CHANNELS`/`_BUFFER_FRAMES`, and M1 `eglQuerySurface` returns `TALOS_DEFAULT_WIDTH`/`_HEIGHT`. WHY: those are the largest remaining duplications of exactly the values the plan enumerates (44100/2/512, 480x320); leaving them out would defeat the task.
2. **Shared Unity default library list not moved into `talos_defaults.h`.** WHAT: no list was added; `talos_runtime.c::k_default_unity_libs` stays as-is. WHY: the plan's conditional is false after Phase 3 — the `talos_app.c:274-278` vs `bionic_dl_unwind.c:104-115` duplication no longer exists, and `so_util.c`'s DT_NEEDED priority list has different semantics, so merging it would alter load order (plan GOTCHA forbids that).
3. **`join_path_bounded` did not exist in `talos_app.c`.** WHAT: the duplicated bounded helpers actually lived in `apk_inspect.c` (`path_join_n`, `bounded_append`, `axml_strdup`) and were mapped onto `talos_join_path_bounded`/`talos_append_str`/`talos_strdup`. WHY: the plan reference is stale after the Phase 3 CLI/app split; the dedup intent is preserved.
4. **`apk_inspect.c` kept its local `bounded_copy`.** WHAT: not replaced by a shared helper. WHY: fixed-width, NUL-padded field copy with different semantics from `talos_append_str`; `strutil_copy_bounded` stays file-private inside `talos_strutil.c`.
5. **`talos_read_le16`/`talos_read_le32` also replaced `apk_inspect.c`'s `rd_u16`/`rd_u32` and `talos_zip.c`'s static readers.** WHY: same helpers under three names; the plan only enumerated part of each file's set.
6. **Streaming DEFLATE loop restructured relative to the plan snippet.** WHAT: single `while (zr == Z_OK)` pump that refills `cbuf` only when zlib has consumed it (`zs.avail_in == 0`), selects `Z_FINISH` once `remaining == 0 && zs.avail_in == 0`, returns early for `comp_size == 0` (success only when `uncomp_size == 0`), and aborts on a detected no-progress iteration; `zs.total_out` is read before `inflateEnd`. WHY: the snippet's inner `while (zs.avail_in > 0)` loop can never observe `Z_STREAM_END` when the final bits exactly fill an output buffer (zlib reports stream end only on the next call), which would fail extraction of valid entries; the snippet also never reaches `Z_FINISH` for a zero-length deflated entry. Surfaced by review round 1 and covered by the new chunk-multiple / zero-length test entries.
7. **`egl_common.h` placed at `include/graphics/egl_common.h` instead of `src/graphics/egl_common.h`.** WHAT: the seam header is public. WHY: `include/loader/{jni_and_stubs,m2_runtime,m3_graphics}.h` must name `egl_backend_desc_t` to declare the accessors, and `include/` is the only directory on every target's include path — a `src/` copy made `talos_abi` fail to configure-compile until its include dirs were widened, and widening them would permanently leak `src/` into the public header closure. Review round 1 finding #3; the header now sits next to the other public loader headers and `CMakeLists.txt` keeps its original include-dir setup.
8. **`egl_common.h` contains no constant aliases.** WHAT: dropped the planned `TALOS_EGL_ATTR_SENTINEL`/`TALOS_EGL_ATTR_LIMIT`/`TALOS_EGL_DEFAULT_WIDTH`/`TALOS_EGL_DEFAULT_HEIGHT` defines; call sites use `TALOS_EGL_NONE`, `TALOS_MAX_EGL_ATTRS`, `TALOS_DEFAULT_WIDTH`/`_HEIGHT` from `loader/talos_defaults.h` directly. WHY: the aliases were unused indirection over the very constants the header would re-export, i.e. the dead code Phase 1 removed. The plan's "shared EGL attribute sentinel/limit constants and display defaults" requirement is satisfied by `talos_defaults.h` (`TALOS_EGL_NONE`, `TALOS_MAX_EGL_ATTRS`, `TALOS_DEFAULT_WIDTH`/`_HEIGHT`), which the EGL/M1/M2/M3 sources include.
9. **Descriptor accessors return `const egl_backend_desc_t *` and `M1`'s `lookup`/`reset_counters` are `NULL`.** WHAT: plan sketched a by-value typedef with three function pointers. WHY: a pointer keeps one stable identity per backend (the tests compare `desc->get_entries == egl_gles_m2_get_entries` etc.), and Phase 1 deleted `egl_m1_lookup` while M1 tracks no counters — fabricating stubs there would be fake API.
10. **`android_framework_m2.cpp` and `talos_runtime.c` left untouched.** WHAT: that framework TU still writes `480`/`320`/`160` into `DisplayMetrics` hooks and `"44100"`/`"512"` into Unity/`SystemProperties` strings; `talos_runtime.c` keeps its own Unity lib list. WHY: outside the plan's 6.1 file list, and those literals are JNI/property **strings** and semantic defaults in a different register, not the duplicated integer fallbacks the task targets. Recorded here so Phase 7 / follow-up can decide.

## Post-Review Fixes

### Review round 1

One independent read-only sub-agent reviewed the uncommitted Phase 6 diff (4 new files + 25 modified files) against the plan text. Findings and dispositions:

| # | Severity | Finding | Disposition |
|---|---|---|---|
| 1 | Minor (real defect) | `src/loader/talos_zip.c` DEFLATE pump: inner `while (zs.avail_in > 0)` loop never calls `inflate` with exhausted input, so a stream whose final bits exactly fill a `ZIP_CHUNK_SZ` output buffer returns `Z_OK` at loop exit and a **valid** entry fails extraction with `-1`; separately, `comp_size == 0 && uncomp_size == 0` (deflated empty entry) regressed from success to `-1` | Fixed — rewrote as the single `Z_OK` pump with `Z_FINISH` once all compressed bytes are delivered, explicit zero-length case, and a no-progress guard; added the chunk-multiple (196 608 B) and zero-length deflated entries to `test_apk_config.cpp` |
| 2 | Minor | `src/graphics/egl_common.h` was reachable only through `src/` from public headers, and its four `TALOS_EGL_*` alias macros were unused | Fixed — header moved to `include/graphics/egl_common.h`, aliases deleted, temporary `target_include_directories(talos_abi PRIVATE src)` reverted |
| 3 | Minor (accepted, no change) | `cfg_resolve_path` equivalence review: absolute, exact `"./savedata"`, `~/`, bare `~`, empty/`"."` base dir, and `snprintf`-style truncation (`"/game.ini"` → `"/game.ini"` unchanged, anchor-then-append bounds) all behave as before; `base_dir` is only read during load and has a single production call site | Accepted — reviewer confirmed no defect; assertions added instead |
| 4 | Verified clean (no action) | Defaults are exact numeric replacements; M1 table really has 19 entries and `get_entries(NULL)` is tolerated; descriptor field order/signatures match all three initializers; no include cycle; `extern "C"` unnecessary; strutil bounds/NUL-termination correct; `talos_join_path_bounded` reproduces `path_join_n` exactly; the LCG test payload is genuinely incompressible (`comp_size ≈ 200 015 > 65536`), so the size assertions pin the intended multi-chunk behaviour | Accepted |

After the fixes: Release incremental + Release clean rebuild (both rc 0, zero first-party warnings), Release ctest 13/13, Debug build + ctest 13/13, `git diff --check` clean on all Phase 6 paths.

## Issues Encountered

- First Release build failed with `fatal error: graphics/egl_common.h: No such file or directory` while compiling `src/abi/softfp_math_wrappers.c`: `include/loader/jni_and_stubs.h` had started to include a header that lived under `src/`, and the `talos_abi` OBJECT target only sees `include/`. Interim fix added a `PRIVATE src/` include dir; final fix (review finding #2) relocated the seam header to `include/graphics/` and reverted the CMake include-dir change, so only `+1` CMake line (the new `talos_strutil.c` source) remains.
- Bulk helper renames used `perl -pi -e 's/\bfoo\(/bar(/g'` because macOS BSD `sed` silently ignores `\b` word boundaries; verified afterwards with grep that no old names (`cfg_strdup`, `trim_inplace`, `axml_strdup`, `bounded_append`, `path_join_n`, `rd_u16`, `rd_u32`, `read_le16`, `read_le32`) survive in the touched files and that no double-prefixed `talos_talos_` symbols were produced.
- `git diff --check` executed **inside** the container reports trailing-whitespace hits for vendored `third_party/libjnivm` files; those are CRLF/`core.autocrlf` artifacts of the host checkout (the container's git has no autocrlf setting) and `git diff --check -- CMakeLists.txt include src tests` is clean on the host. No `third_party` file was modified.
- The container's CMake is too old for `ctest --test-dir`, so test runs use `cd build-armhf && ctest --output-on-failure` (same as Phases 1–5).

## Tests Written

| Test File | Tests | Coverage |
|---|---|---|
| `tests/test_apk_config.cpp` (extended) | `test_talos_zip_and_ndk_asset` now builds 6 ZIP entries instead of 3: `assets/large_deflated.bin` (200 000 deterministic incompressible bytes, `comp_size` and `uncomp_size` both asserted > 65536), `assets/edge_deflated.bin` (196 608 B = exact `3 × ZIP_CHUNK_SZ` boundary), `assets/empty_deflate.bin` (method 8, `comp_size == 0`, `uncomp_size == 0`), plus the pre-existing stored / ~18 KiB deflated / stored-empty cases. Each large case is verified through `talos_zip_read_entry` (full-buffer compare) and `talos_zip_extract_to_file` (temp-file `stat` size, mode bits `0600`/`0604`, byte-exact `read_file` compare) | Task 6.3 streaming extraction across chunk boundaries, chmod preservation, empty deflated entry, unchanged whole-buffer API |
| `tests/test_apk_config.cpp::test_talos_config_ini` (extended) | 3 new assertion groups: `cfg.base_dir == temp dir` after load, `cfg.base_dir[0] == '\0'` after `talos_config_free`, and a second config loaded from `tmp/sub/sub.ini` whose `base_dir`/`apk` resolve independently of the first config | Task 6.2 config-owned base dir replacing the process global |
| `tests/test_m1_abi.c` (extended) | M1 descriptor: non-NULL `name`/`get_entries`, `get_entries(&n) == egl_m1_get_entries(NULL)`, `n == 19`, `lookup == NULL`, `reset_counters == NULL` | Task 6.4 seam over the minimal M1 table |
| `tests/test_m2_boot.cpp` (extended) | M2 descriptor identity (`get_entries`/`lookup`/`reset_counters` are the module functions) and table/size parity with `egl_gles_m2_get_entries` | Task 6.4 seam + headless EGL regression |
| `tests/test_m3_graphics.cpp` (extended) | M3 descriptor identity, table parity (`n == 19`), and `desc->lookup("eglGetDisplay") == m3_graphics_lookup_proc("eglGetDisplay")` next to the live Mesa-surfaceless render checks | Task 6.4 seam + live GL regression |
| `tests/test_cli.cpp`, `tests/test_m2_state.cpp` (converted) | Default assertions now compare against `TALOS_DEFAULT_*` macros instead of re-typing 480/320/160/44100/2/512 | Task 6.1 keeps default assertions single-sourced |

## Next Steps

- [x] Code review via sub-agent (one round; 2 genuine findings fixed, 2 accepted/verified, re-validated in Release + Debug)
- [ ] Commit Phase 6 changes (`/prp-commit`)
- [ ] Proceed to Phase 7 via `/prp-implement .claude/PRPs/plans/talos-architecture-hardening.plan.md phase 7`
- [ ] Follow-up candidates recorded in Deviations #2/#10: optional `DisplayMetrics`/Unity property-string dedup in `android_framework_m2.cpp`, and the full M2↔M3 EGL backend merger explicitly out of this plan
