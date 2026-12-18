#ifndef LOADER_TALOS_RUNTIME_INTERNAL_H
#define LOADER_TALOS_RUNTIME_INTERNAL_H

#include "loader/apk_inspect.h"
#include "loader/so_util.h"
#include "loader/talos_app.h"
#include "loader/talos_cli.h"
#include "loader/talos_config.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Init stages tracked in talos_runtime_ctx_t.stages; shutdown unwinds in reverse. */
typedef enum {
    TALOS_STAGE_NONE = 0,
    TALOS_STAGE_M3   = 1u << 0,
    TALOS_STAGE_M4   = 1u << 1,
    TALOS_STAGE_M5   = 1u << 2,
    TALOS_STAGE_JNI  = 1u << 3
} talos_runtime_stage_t;

/*
 * Single owned context for one talos-loader run: INI/APK preparation,
 * loaded modules, init stages and teardown.
 *
 * opts is mutable because prepare/init fill derived paths, callback wiring
 * and frame defaults on the caller-owned talos_cli_options_t.
 */
typedef struct {
    talos_cli_options_t        *opts;
    const talos_game_profile_t *profile;
    talos_config_t              tcfg;
    int                         tcfg_loaded;
    /* Heap-owned control profile built in prepare (profile -> CLI -> INI);
     * ~10 KB struct, kept off the stack and freed in shutdown. */
    m5_control_profile_t       *control_profile;
    const char                 *merged_deny[128];
    size_t                      merged_deny_count;
    m2_unity_setting_t          merged_settings[128];
    size_t                      merged_settings_count;
    apk_manifest_info_t         manifest;
    char                        extracted_lib_dir[512];
    char                        discovered_libs[TALOS_MAX_MODULES][128];
    size_t                      discovered_lib_count;
    char                        sidecar_ini[512];
    char                        obb_storage[512];
    const char                 *lib_names[TALOS_MAX_MODULES];
    char                        mod_paths[TALOS_MAX_MODULES][512];
    size_t                      lib_count;
    so_module                   mods[TALOS_MAX_MODULES];
    unsigned                    stages;
    int                         wd_armed;   /* SO_WATCHDOG alarm armed by talos_runtime_run */
    int                         want_usage; /* prepare failed: caller should print usage */
} talos_runtime_ctx_t;

/*
 * Populate ctx from opts/profile: INI load + merge, APK inspection/extract,
 * OBB discovery, DT_NEEDED sort and derived lib selection. Returns 0 on
 * success or 1 on failure (same exit code contract as the old inline code);
 * on failure the loaded config is released and ctx is safe to shut down.
 */
int  talos_runtime_prepare(talos_runtime_ctx_t *ctx, talos_cli_options_t *opts,
                           const talos_game_profile_t *profile);

/*
 * Initialize subsystems in stage order: M3 graphics -> M3 dynlib registration
 * -> M4 audio -> M5 input -> JNI -> EGL registration for non-M2. Each success
 * sets its stage bit. On failure unwinds through talos_runtime_shutdown()
 * and returns 1.
 */
int  talos_runtime_init(talos_runtime_ctx_t *ctx);

/*
 * Arm the watchdog, load/relocate/resolve modules, run DT_INIT, boot the
 * runtime and print diagnostics. Returns the process exit code (0 on success).
 */
int  talos_runtime_run(talos_runtime_ctx_t *ctx);

/*
 * Strict LIFO teardown: disarm watchdog, JNI -> M5 -> M4 -> M3 (only stages
 * that were initialized), unload modules in reverse index order, free config.
 * Idempotent.
 */
void talos_runtime_shutdown(talos_runtime_ctx_t *ctx);

/*
 * Publish one module mapping range into the shared async-safe watchdog/crash
 * snapshot: fills the entry first, then release-stores count = index + 1.
 * Exposed for tests to install synthetic ranges.
 */
void talos_runtime_diag_publish_range(size_t index, uintptr_t base, uintptr_t end,
                                      uintptr_t load_base, const char *name);

/*
 * Install fatal-signal handlers (SIGSEGV/SIGBUS/SIGABRT/SIGILL/SIGFPE) with a
 * static 64 KiB alternate signal stack. No-op when TALOS_CRASH_REPORT=0.
 * Returns 0 on success, -1 on failure.
 */
int  talos_runtime_diag_install(void);

/*
 * Install the SIGALRM watchdog handler and arm alarm(secs).
 * Returns 0 on success, -1 on failure.
 */
int  talos_runtime_diag_install_watchdog(int secs);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_RUNTIME_INTERNAL_H */
