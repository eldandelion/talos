#include "loader/talos_runtime_internal.h"
#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/jni_and_stubs.h"
#include "loader/m4_sound.h"
#include "loader/ndk_runtime.h"
#include "loader/talos_jni_runtime.hpp"
#include "loader/talos_engine.h"
#include "loader/talos_input_config.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

static int reject_unbootable_engine(const talos_engine_desc_t *eng) {
    if (eng && !eng->boot) {
        fprintf(stderr, "[M2] FAIL: engine '%s' has no runtime boot implementation\n", eng->id);
        return 1;
    }
    return 0;
}

/* Descriptor-owned PASS lines are plain text with a "{frames}" placeholder;
 * never pass them through printf as a format string. */
static void print_engine_pass_message(const char *message, int rendered) {
    const char *ph = strstr(message, "{frames}");
    if (ph) {
        printf("%.*s%d%s", (int)(ph - message), message, rendered, ph + 8);
    } else {
        fputs(message, stdout);
    }
}

/* ------------------------------------------------------------------ */
/* Watchdog snapshot                                                   */
/* ------------------------------------------------------------------ */

typedef struct {
    uintptr_t base;      /* load_base + min_vaddr: first mapped byte */
    uintptr_t end;       /* base + map_size */
    uintptr_t load_base; /* module load base used for "+offset" diagnostics */
    char      name[256]; /* matches so_module.name so snprintf cannot truncate */
} talos_watchdog_range_t;

static volatile sig_atomic_t g_wd_range_count = 0;
static talos_watchdog_range_t g_wd_ranges[TALOS_MAX_MODULES];
static volatile sig_atomic_t g_watchdog_maps = 0;

static void write_str_async(const char *s) {
    size_t len = 0;
    while (s[len]) len++;
    (void)write(STDERR_FILENO, s, len);
}

static void write_hex_async(uintptr_t v) {
    char buf[2 + sizeof(uintptr_t) * 2 + 1];
    static const char hex[] = "0123456789abcdef";
    buf[0] = '0';
    buf[1] = 'x';
    int pos = 2;
    for (int shift = (int)(sizeof(uintptr_t) * 8 - 4); shift >= 0; shift -= 4) {
        buf[pos++] = hex[(v >> shift) & 0xFu];
    }
    buf[pos] = '\0';
    write_str_async(buf);
}

typedef struct {
    int         sig;
    const char *name;
} talos_diag_signal_name_t;

static const talos_diag_signal_name_t g_diag_signal_names[] = {
    { SIGALRM, "SIGALRM" },
    { SIGSEGV, "SIGSEGV" },
    { SIGBUS,  "SIGBUS" },
    { SIGABRT, "SIGABRT" },
    { SIGILL,  "SIGILL" },
    { SIGFPE,  "SIGFPE" },
};

static const char *diag_signal_name(int sig) {
    for (size_t i = 0; i < sizeof(g_diag_signal_names) / sizeof(g_diag_signal_names[0]); i++) {
        if (g_diag_signal_names[i].sig == sig) return g_diag_signal_names[i].name;
    }
    return "SIGUNKNOWN";
}

static void write_diag_tag_async(const char *tag) {
    write_str_async("[");
    write_str_async(tag);
    write_str_async("] ");
}

#if defined(__arm__)
static void write_diag_match_async(const char *tag, const char *label,
                                   const talos_watchdog_range_t *r, uintptr_t addr) {
    write_diag_tag_async(tag);
    write_str_async(label);
    write_str_async(r->name);
    write_str_async(" +");
    write_hex_async(addr - r->load_base);
    write_str_async("\n");
}
#endif

/* Shared by the watchdog and fatal-signal handlers: reads only immutable
 * snapshot data and never dereferences the runtime context. */
static void diag_dump_context(const char *tag, int sig, const siginfo_t *info,
                              const void *uctx, int include_fault) {
#if defined(__arm__)
    const ucontext_t *uc = (const ucontext_t *)uctx;
    uintptr_t pc = (uintptr_t)uc->uc_mcontext.arm_pc;
    uintptr_t lr = (uintptr_t)uc->uc_mcontext.arm_lr;
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.arm_sp;
    int n_ranges = (int)__atomic_load_n(&g_wd_range_count, __ATOMIC_ACQUIRE);
    if (n_ranges > TALOS_MAX_MODULES) n_ranges = TALOS_MAX_MODULES;

    write_str_async("\n");
    write_diag_tag_async(tag);
    write_str_async(diag_signal_name(sig));
    write_str_async(" PC=");
    write_hex_async(pc);
    write_str_async(" LR=");
    write_hex_async(lr);
    write_str_async(" SP=");
    write_hex_async(sp);
    if (include_fault && info && info->si_code > 0 && info->si_addr) {
        write_str_async(" fault=");
        write_hex_async((uintptr_t)info->si_addr);
    }
    write_str_async("\n");

    for (int i = 0; i < n_ranges; i++) {
        const talos_watchdog_range_t *r = &g_wd_ranges[i];
        if (pc >= r->base && pc < r->end)
            write_diag_match_async(tag, "PC inside ", r, pc);
        if (lr >= r->base && lr < r->end)
            write_diag_match_async(tag, "LR inside ", r, lr);
    }
    const uintptr_t *stk = (const uintptr_t *)sp;
    for (int w = 0; w < 96; w++) {
        uintptr_t val = stk[w];
        for (int i = 0; i < n_ranges; i++) {
            const talos_watchdog_range_t *r = &g_wd_ranges[i];
            if (val >= r->base && val < r->end)
                write_diag_match_async(tag, "STK ", r, val);
        }
    }
    if (g_watchdog_maps) {
        int mfd = open("/proc/self/maps", O_RDONLY);
        if (mfd >= 0) {
            char mbuf[2048];
            ssize_t n;
            write_diag_tag_async(tag);
            write_str_async("--- maps ---\n");
            while ((n = read(mfd, mbuf, sizeof(mbuf))) > 0) {
                (void)write(STDERR_FILENO, mbuf, (size_t)n);
            }
            close(mfd);
        }
    }
#else
    (void)uctx;
    write_str_async("\n");
    write_diag_tag_async(tag);
    write_str_async(diag_signal_name(sig));
    if (include_fault && info && info->si_code > 0 && info->si_addr) {
        write_str_async(" fault=");
        write_hex_async((uintptr_t)info->si_addr);
    }
    write_str_async("\n");
#endif
}

/* Reads only immutable snapshot data; never dereferences the runtime context. */
static void alarm_diag_handler(int sig, siginfo_t *info, void *uctx) {
    diag_dump_context("WATCHDOG", sig, info, uctx, 0);
    _exit(124);
}

#define TALOS_DIAG_ALTSTACK_SIZE (64u * 1024u)
static uint64_t g_diag_altstack[TALOS_DIAG_ALTSTACK_SIZE / sizeof(uint64_t)];

static void crash_diag_handler(int sig, siginfo_t *info, void *uctx) {
    diag_dump_context("CRASH", sig, info, uctx, 1);

    /* Restore the default action, unblock, and re-raise so the process still
     * dies by signal and core dumps stay intact. */
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, NULL);
    sigset_t unblock;
    sigemptyset(&unblock);
    sigaddset(&unblock, sig);
    sigprocmask(SIG_UNBLOCK, &unblock, NULL);
    kill(getpid(), sig);
    _exit(128 + sig);
}

int talos_runtime_diag_install(void) {
    const char *opt_out = getenv("TALOS_CRASH_REPORT");
    if (opt_out && strcmp(opt_out, "0") == 0) return 0;

    /* The alternate stack covers the calling (main) thread only; guest threads
     * fall back to their normal stacks. Installed before guest init, so guest
     * abi_sigaction handlers override these naturally. */
    stack_t ss;
    ss.ss_sp = (void *)g_diag_altstack;
    ss.ss_size = sizeof(g_diag_altstack);
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) return -1;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = crash_diag_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    static const int fatal_signals[] = { SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE };
    struct sigaction old[sizeof(fatal_signals) / sizeof(fatal_signals[0])];
    size_t installed = 0;
    for (; installed < sizeof(fatal_signals) / sizeof(fatal_signals[0]); installed++) {
        if (sigaction(fatal_signals[installed], &sa, &old[installed]) != 0) {
            for (size_t j = 0; j < installed; j++)
                sigaction(fatal_signals[j], &old[j], NULL);
            return -1;
        }
    }
    return 0;
}

int talos_runtime_diag_install_watchdog(int secs) {
    if (secs <= 0) return -1;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = alarm_diag_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGALRM, &sa, NULL) != 0) return -1;
    alarm((unsigned int)secs);
    return 0;
}

void talos_runtime_diag_publish_range(size_t index, uintptr_t base, uintptr_t end,
                                      uintptr_t load_base, const char *name) {
    if (index >= TALOS_MAX_MODULES) return;
    g_wd_ranges[index].base = base;
    g_wd_ranges[index].end = end;
    g_wd_ranges[index].load_base = load_base;
    snprintf(g_wd_ranges[index].name, sizeof(g_wd_ranges[index].name), "%s",
             name ? name : "");
    __atomic_store_n(&g_wd_range_count, (sig_atomic_t)(index + 1), __ATOMIC_RELEASE);
}

/* ------------------------------------------------------------------ */
/* Preparation                                                         */
/* ------------------------------------------------------------------ */

static void free_loaded_config(talos_runtime_ctx_t *ctx) {
    if (ctx->tcfg_loaded) {
        talos_config_free(&ctx->tcfg);
        ctx->tcfg_loaded = 0;
    }
}

static void disarm_watchdog(talos_runtime_ctx_t *ctx) {
    if (ctx->wd_armed) {
        alarm(0);
        ctx->wd_armed = 0;
    }
}

/* Force synthetic accelerometer tilt onto one stick (none clears it). The M5
 * engine only emits accel samples for sticks in sensor_accel mode. */
static void apply_accel_stick_override(m5_control_profile_t *cp, talos_accel_stick_t sel) {
    for (int i = 0; i < M5_MAX_STICKS; i++) {
        if (cp->sticks[i].mode == M5_STICK_SENSOR_ACCEL)
            cp->sticks[i].mode = M5_STICK_PASSTHROUGH;
    }
    if (sel == TALOS_ACCEL_STICK_LEFT || sel == TALOS_ACCEL_STICK_RIGHT) {
        m5_stick_id_t sid = (sel == TALOS_ACCEL_STICK_LEFT) ? M5_STICK_LEFT : M5_STICK_RIGHT;
        cp->sticks[sid].mode = M5_STICK_SENSOR_ACCEL;
        cp->sensor.accel_enabled = 1;
    } else {
        cp->sensor.accel_enabled = 0;
    }
}

/*
 * Build the heap control profile for this run by layering profile defaults
 * -> CLI overrides -> INI [input.*] entries (INI wins). Sets *out_profile to
 * NULL when nothing configured the profile (zero behavior change for runs
 * without [input.*] entries, control flags or a profile control_profile).
 * Returns 0 on success or -1 on allocation failure.
 */
static int build_control_profile(const talos_runtime_ctx_t *ctx,
                                 const talos_cli_options_t *opts,
                                 m5_control_profile_t **out_profile) {
    *out_profile = NULL;
    const m5_control_profile_t *base =
        (ctx->profile && ctx->profile->control_profile) ? ctx->profile->control_profile : NULL;
    int cli_set = opts->cursor_hotkey_set || opts->accel_stick_set;
    if (!base && !cli_set && !ctx->tcfg_loaded) return 0;

    m5_control_profile_t *cp = (m5_control_profile_t *)calloc(1, sizeof(*cp));
    if (!cp) return -1;
    if (base) {
        *cp = *base;
    } else {
        talos_input_config_profile_init(cp);
    }
    if (opts->cursor_hotkey_set) {
        /* Any cursor hotkey override implies an enabled virtual cursor. */
        cp->cursor.enabled = 1;
        cp->cursor.hotkey_btn = opts->cursor_hotkey_btn;
        cp->cursor.hotkey_chord_btn = opts->cursor_hotkey_chord_btn;
    }
    if (opts->accel_stick_set) {
        apply_accel_stick_override(cp, opts->accel_stick);
    }
    int applied = ctx->tcfg_loaded ? talos_input_config_apply(&ctx->tcfg, cp) : 0;
    if (!base && !cli_set && applied <= 0) {
        free(cp);
        return 0;
    }
    *out_profile = cp;
    return 0;
}

/* M5 frame-poll wrapper: pump SDL input, then mirror cursor state into M3. */
static void talos_frame_poll(int *out_quit_requested) {
    m5_input_poll_sdl_events(out_quit_requested);
    int visible = 0, pressed = 0;
    float nx = 0.0f, ny = 0.0f;
    m5_input_get_cursor_state(&visible, &nx, &ny, &pressed);
    m3_graphics_set_cursor(visible, nx, ny, pressed);
}

int talos_runtime_prepare(talos_runtime_ctx_t *ctx, talos_cli_options_t *opts,
                          const talos_game_profile_t *profile) {
    if (!ctx) return 1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->opts = opts;
    ctx->profile = profile;
    if (!opts) return 1;

    /* APK / INI positional input: auto-detect and configure */
    if (!opts->config_path && opts->ini_path_positional) opts->config_path = opts->ini_path_positional;
    if (opts->apk_path_positional && !opts->m2.apk_path) opts->m2.apk_path = opts->apk_path_positional;

    /* Auto-detect sidecar INI next to APK */
    if (opts->m2.apk_path && !opts->config_path) {
        size_t apk_len = strlen(opts->m2.apk_path);
        size_t strip = 0;
        if (apk_len > 4 &&
            (strcmp(opts->m2.apk_path + apk_len - 4, ".apk") == 0 ||
             strcmp(opts->m2.apk_path + apk_len - 4, ".APK") == 0)) {
            strip = 4;
        }
        snprintf(ctx->sidecar_ini, sizeof(ctx->sidecar_ini), "%.*s.ini",
                 (int)(apk_len - strip), opts->m2.apk_path);
        if (access(ctx->sidecar_ini, R_OK) == 0) {
            opts->config_path = ctx->sidecar_ini;
        } else {
            /* Try <apk_dir>/talos.ini */
            const char *slash = strrchr(opts->m2.apk_path, '/');
            if (slash) {
                snprintf(ctx->sidecar_ini, sizeof(ctx->sidecar_ini), "%.*s/talos.ini",
                         (int)(slash - opts->m2.apk_path), opts->m2.apk_path);
                if (access(ctx->sidecar_ini, R_OK) == 0) opts->config_path = ctx->sidecar_ini;
            }
        }
    }

    if (opts->config_path) {
        talos_config_t *tcfg = &ctx->tcfg;
        if (talos_config_load(opts->config_path, tcfg) == 0) {
            ctx->tcfg_loaded = 1;
            printf("[CFG] Loaded config: %s\n", opts->config_path);
            if (tcfg->apk[0] && !opts->m2.apk_path) opts->m2.apk_path = tcfg->apk;
            if (tcfg->data_dir[0]) opts->m2.data_dir = tcfg->data_dir;
            if (tcfg->obb[0] && !opts->m2.obb_path) opts->m2.obb_path = tcfg->obb;
            if (tcfg->package[0] && !opts->m2.package_name) opts->m2.package_name = tcfg->package;
            if (tcfg->activity[0] && !opts->m2.activity_class) opts->m2.activity_class = tcfg->activity;
            if (tcfg->version_code > 0) opts->m2.version_code = tcfg->version_code;
            if (tcfg->version_name[0]) opts->m2.version_name = tcfg->version_name;
            if (tcfg->runtime_mode[0]) {
                const talos_engine_desc_t *eng = talos_engine_find(tcfg->runtime_mode);
                if (eng) {
                    opts->m2.runtime_mode = eng->mode;
                    opts->runtime_mode_explicit = 1;
                } else {
                    fprintf(stderr, "[CFG] WARN: unknown runtime_mode '%s' ignored\n",
                            tcfg->runtime_mode);
                }
            }
            if (tcfg->width > 0) opts->m3.width = tcfg->width;
            if (tcfg->height > 0) opts->m3.height = tcfg->height;
            if (tcfg->dpi > 0) opts->m2.display_dpi = tcfg->dpi;
            if (tcfg->gles == 2 || tcfg->gles == 3) opts->m3.gles_major = tcfg->gles;
            if (tcfg->frames >= 0 && tcfg->frames != 0) opts->m2.frames = tcfg->frames;
            if (tcfg->assets_dir[0]) opts->m2.assets_dir = tcfg->assets_dir;
            if (tcfg->il2cpp_lib[0]) opts->m2.il2cpp_lib_name = tcfg->il2cpp_lib;
            if (tcfg->device_model[0]) opts->device.model = tcfg->device_model;
            if (tcfg->device_manufacturer[0]) opts->device.manufacturer = tcfg->device_manufacturer;
            if (tcfg->device_hardware[0]) opts->device.hardware = tcfg->device_hardware;
            if (tcfg->device_abi[0]) opts->device.abi = tcfg->device_abi;
            if (tcfg->sdk_int > 0) opts->device.sdk_int = tcfg->sdk_int;

            /* Merge [jni.deny] prefixes and [jni.settings] with profile defaults. */
            ctx->merged_deny_count = 0;
            if (opts->m2.denied_class_prefixes) {
                for (size_t i = 0; i < opts->m2.denied_class_prefix_count &&
                                   ctx->merged_deny_count < sizeof(ctx->merged_deny) / sizeof(ctx->merged_deny[0]); i++)
                    ctx->merged_deny[ctx->merged_deny_count++] = opts->m2.denied_class_prefixes[i];
            }
            for (size_t i = 0; i < tcfg->deny_count &&
                               ctx->merged_deny_count < sizeof(ctx->merged_deny) / sizeof(ctx->merged_deny[0]); i++)
                ctx->merged_deny[ctx->merged_deny_count++] = tcfg->deny_prefixes[i];
            opts->m2.denied_class_prefixes = ctx->merged_deny_count ? ctx->merged_deny : NULL;
            opts->m2.denied_class_prefix_count = ctx->merged_deny_count;

            ctx->merged_settings_count = 0;
            if (opts->m2.extra_settings) {
                for (size_t i = 0; i < opts->m2.extra_setting_count &&
                                   ctx->merged_settings_count < sizeof(ctx->merged_settings) / sizeof(ctx->merged_settings[0]); i++)
                    ctx->merged_settings[ctx->merged_settings_count++] = opts->m2.extra_settings[i];
            }
            for (size_t i = 0; i < tcfg->settings_count &&
                               ctx->merged_settings_count < sizeof(ctx->merged_settings) / sizeof(ctx->merged_settings[0]); i++) {
                const talos_config_kv_t *kv = &tcfg->settings[i];
                m2_unity_setting_t s;
                memset(&s, 0, sizeof(s));
                s.key = kv->key;
                if (strcmp(kv->value, "true") == 0) {
                    s.type = M2_SETTING_BOOL;
                    s.bool_val = 1;
                } else if (strcmp(kv->value, "false") == 0) {
                    s.type = M2_SETTING_BOOL;
                    s.bool_val = 0;
                } else {
                    char *end = NULL;
                    long iv = strtol(kv->value, &end, 0);
                    if (kv->value[0] != '\0' && end && *end == '\0') {
                        s.type = M2_SETTING_INT;
                        s.int_val = (int)iv;
                    } else {
                        s.type = M2_SETTING_STRING;
                        s.str_val = kv->value;
                    }
                }
                ctx->merged_settings[ctx->merged_settings_count++] = s;
            }
            opts->m2.extra_settings = ctx->merged_settings_count ? ctx->merged_settings : NULL;
            opts->m2.extra_setting_count = ctx->merged_settings_count;
        } else {
            fprintf(stderr, "[CFG] FAIL loading config: %s\n", opts->config_path);
            return 1;
        }
    }

    if (opts->m2.apk_path && !opts->m2.lib_dir) {
        if (apk_inspect_archive(opts->m2.apk_path, &ctx->manifest) != 0) {
            fprintf(stderr, "[APK] FAIL inspecting %s\n", opts->m2.apk_path);
            free_loaded_config(ctx);
            return 1;
        }
        printf("[APK] package=%s version=%d activity=%s engine=%d abi=%s\n",
               ctx->manifest.package_name, ctx->manifest.version_code,
               ctx->manifest.activity_class, (int)ctx->manifest.engine_kind, ctx->manifest.selected_abi);

        if (!opts->m2.package_name || strcmp(opts->m2.package_name, "com.example.app") == 0)
            opts->m2.package_name = ctx->manifest.package_name;
        if (!opts->m2.activity_class && ctx->manifest.activity_class[0])
            opts->m2.activity_class = ctx->manifest.activity_class;
        if (ctx->manifest.version_code > 0 && opts->m2.version_code <= 0)
            opts->m2.version_code = ctx->manifest.version_code;

        const talos_engine_desc_t *detected =
            talos_engine_find_apk_kind(ctx->manifest.engine_kind);
        if (detected && !detected->boot) {
            fprintf(stderr, "[APK] Detected %s engine — runtime support not implemented yet.\n",
                    detected->label);
            free_loaded_config(ctx);
            return 1;
        }
        if (detected && detected->auto_select && opts->m2.runtime_mode != detected->mode) {
            if (opts->runtime_mode_explicit) {
                const talos_engine_desc_t *prev =
                    talos_engine_find_mode(opts->m2.runtime_mode);
                fprintf(stderr, "[APK] WARN: engine detection auto-selected '%s', "
                        "overriding explicit runtime_mode '%s'\n",
                        detected->id, prev ? prev->id : "unknown");
            }
            opts->m2.runtime_mode = detected->mode;
        }

        if (reject_unbootable_engine(talos_engine_find_mode(opts->m2.runtime_mode))) {
            free_loaded_config(ctx);
            return 1;
        }

        if (apk_extract_libs_cached(opts->m2.apk_path, opts->m2.data_dir, &ctx->manifest,
                                    ctx->extracted_lib_dir, sizeof(ctx->extracted_lib_dir),
                                    ctx->discovered_libs, TALOS_MAX_MODULES, &ctx->discovered_lib_count) != 0) {
            fprintf(stderr, "[APK] FAIL extracting libraries\n");
            free_loaded_config(ctx);
            return 1;
        }
        opts->m2.lib_dir = ctx->extracted_lib_dir;

        if (!opts->m2.obb_path) {
            char obb_buf[512];
            if (apk_find_obb(opts->m2.apk_path, &ctx->manifest, obb_buf, sizeof(obb_buf)) == 0) {
                snprintf(ctx->obb_storage, sizeof(ctx->obb_storage), "%s", obb_buf);
                opts->m2.obb_path = ctx->obb_storage;
                printf("[APK] Found OBB: %s\n", opts->m2.obb_path);
            }
        }

        /* Default to full M5 runtime for APK launches */
        if (!opts->use_m2 && !opts->input_is_libdir && !opts->force_m1_only) {
            opts->use_m2 = 1; opts->use_m3 = 1;
            if (opts->m4.backend != M4_AUDIO_DISABLED) opts->use_m4 = 1;
            if (!opts->disable_input) opts->use_m5 = 1;
            if (opts->m2.frames == 5) opts->m2.frames = 0;
        }
    } else if (reject_unbootable_engine(talos_engine_find_mode(opts->m2.runtime_mode))) {
        free_loaded_config(ctx);
        return 1;
    }

    if (!opts->m2.lib_dir && opts->use_m2 && profile && profile->default_lib_dir &&
        access(profile->default_lib_dir, R_OK) == 0) {
        opts->m2.lib_dir = profile->default_lib_dir;
    }
    if (!opts->m2.lib_dir && opts->use_m2) {
        const talos_engine_desc_t *mode_eng =
            talos_engine_find_mode(opts->m2.runtime_mode);
        if (mode_eng && mode_eng->default_lib_dir &&
            access(mode_eng->default_lib_dir, R_OK) == 0) {
            opts->m2.lib_dir = mode_eng->default_lib_dir;
        }
    }
    if (!opts->m2.lib_dir) {
        ctx->want_usage = 1;
        free_loaded_config(ctx);
        return 1;
    }

    if (opts->use_m2 && profile) {
        if (!opts->m2.apk_path && profile->default_apk_path && access(profile->default_apk_path, R_OK) == 0) {
            opts->m2.apk_path = profile->default_apk_path;
        }
        if (!opts->m2.obb_path && profile->default_obb_path && access(profile->default_obb_path, R_OK) == 0) {
            opts->m2.obb_path = profile->default_obb_path;
        }
    }

    opts->m2.display_width = opts->m3.width;
    opts->m2.display_height = opts->m3.height;

    /* Wire config-driven JNI hooks and generate-config trace */
    opts->m2.generate_config_path = opts->generate_config_path;
    if (ctx->tcfg_loaded && ctx->tcfg.hook_count > 0) {
        opts->m2.jni_hooks = ctx->tcfg.hooks;
        opts->m2.jni_hook_count = ctx->tcfg.hook_count;
    }

    /* Sort discovered libs by DT_NEEDED dependencies.
     * talos_sort_libs_by_deps() joins basenames against the lib dir in its own
     * 1024-byte buffer, so discovered_libs stays untouched except for order. */
    if (ctx->discovered_lib_count > 1) {
        talos_sort_libs_by_deps(ctx->extracted_lib_dir, ctx->discovered_libs,
                                ctx->discovered_lib_count);
    }

    const talos_engine_desc_t *mode_eng =
        talos_engine_find_mode(opts->m2.runtime_mode);
    const char *const *names = NULL;
    size_t lib_count = 0;
    int names_in_ctx = 0;
    if (opts->cli_lib_count > 0) {
        names = opts->cli_libs;
        lib_count = opts->cli_lib_count;
    } else if (ctx->tcfg_loaded && ctx->tcfg.order_count > 0) {
        names_in_ctx = 1;
        lib_count = ctx->tcfg.order_count;
        for (size_t i = 0; i < lib_count && i < TALOS_MAX_MODULES; i++)
            ctx->lib_names[i] = ctx->tcfg.order[i];
    } else if (ctx->discovered_lib_count > 0) {
        names_in_ctx = 1;
        lib_count = ctx->discovered_lib_count;
        for (size_t i = 0; i < lib_count && i < TALOS_MAX_MODULES; i++)
            ctx->lib_names[i] = ctx->discovered_libs[i];
    } else if (profile && profile->default_libs && profile->default_lib_count > 0) {
        names = profile->default_libs;
        lib_count = profile->default_lib_count;
    } else if (mode_eng && mode_eng->default_libs && mode_eng->default_lib_count > 0) {
        names = mode_eng->default_libs;
        lib_count = mode_eng->default_lib_count;
    }
    if (lib_count > TALOS_MAX_MODULES) lib_count = TALOS_MAX_MODULES;
    if (!names_in_ctx) {
        for (size_t i = 0; i < lib_count; i++)
            ctx->lib_names[i] = names[i];
    }
    ctx->lib_count = lib_count;

    for (size_t i = 0; i < ctx->lib_count; i++) {
        if (strchr(ctx->lib_names[i], '/')) {
            snprintf(ctx->mod_paths[i], sizeof(ctx->mod_paths[i]), "%s", ctx->lib_names[i]);
        } else {
            snprintf(ctx->mod_paths[i], sizeof(ctx->mod_paths[i]), "%s/%s",
                     opts->m2.lib_dir, ctx->lib_names[i]);
        }
    }

    /* Control profile wiring: profile defaults -> CLI -> INI (INI wins).
     * Heap-owned (~10 KB); freed by talos_runtime_shutdown(). */
    opts->m5.control_profile = NULL;
    m5_control_profile_t *cp = NULL;
    if (build_control_profile(ctx, opts, &cp) != 0) {
        fprintf(stderr, "[TALOS] FAIL allocating control profile\n");
        free_loaded_config(ctx);
        return 1;
    }
    ctx->control_profile = cp;
    opts->m5.control_profile = cp;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Staged subsystem init                                               */
/* ------------------------------------------------------------------ */

int talos_runtime_init(talos_runtime_ctx_t *ctx) {
    if (!ctx || !ctx->opts) return 1;
    talos_cli_options_t *opts = ctx->opts;

    if (opts->use_m3) {
        if (m3_graphics_init(&opts->m3) != 0) {
            fprintf(stderr, "[M3] FAIL initializing graphics backend\n");
            talos_runtime_shutdown(ctx);
            return 1;
        }
        ctx->stages |= TALOS_STAGE_M3;
        size_t n_egl = 0;
        const so_default_dynlib *m3_egl = m3_graphics_get_dynlib_entries(&n_egl);
        if (talos_dynlib_register(m3_egl, n_egl) != 0) {
            fprintf(stderr, "[M3] FAIL registering M3 EGL dynlib entries\n");
            talos_runtime_shutdown(ctx);
            return 1;
        }
        opts->m2.use_external_egl = 1;
        opts->m2.on_frame_poll = m3_graphics_poll_events;
        opts->m2.get_swap_count = m3_graphics_get_swap_count;
        opts->m2.get_draw_count = m3_graphics_get_draw_count;
        ndk_native_window_set_size(opts->m3.width, opts->m3.height);
        printf("[M3] Graphics ready: backend=%s renderer=\"%s\" version=\"%s\" (%dx%d)\n",
               m3_graphics_get_backend_name(), m3_graphics_get_renderer_string(),
               m3_graphics_get_version_string(), opts->m3.width, opts->m3.height);
    }

    if (opts->use_m4) {
        if (m4_audio_init(&opts->m4) != 0) {
            fprintf(stderr, "[M4] FAIL initializing OpenSL ES / SDL2 audio backend\n");
            talos_runtime_shutdown(ctx);
            return 1;
        }
        ctx->stages |= TALOS_STAGE_M4;
        printf("[M4] Audio ready: driver=%s rate=%dHz ch=%d muted=%d\n",
               m4_audio_get_driver_name(), opts->m4.sample_rate_hz, opts->m4.channels, opts->m4.muted);
        m4_sound_set_sources(opts->m2.assets_dir ? opts->m2.assets_dir : NULL,
                             opts->m2.apk_path ? opts->m2.apk_path : NULL);
    }

    if (opts->use_m5) {
        opts->m5.width = opts->m3.width;
        opts->m5.height = opts->m3.height;
        if (!opts->m5.controller_db_path && access("./gamecontrollerdb.txt", R_OK) == 0) {
            opts->m5.controller_db_path = "./gamecontrollerdb.txt";
        }
        if (m5_input_init(&opts->m5) != 0) {
            fprintf(stderr, "[M5] FAIL initializing SDL2 GameController/Input backend\n");
            talos_runtime_shutdown(ctx);
            return 1;
        }
        ctx->stages |= TALOS_STAGE_M5;
        opts->m2.on_frame_poll = talos_frame_poll;
        opts->m2.pop_input_event = m5_input_pop_event;
        opts->m2.pop_focus_event = m5_input_pop_focus_event;
        opts->m2.is_gamepad_present = m5_input_is_gamepad_present;
        opts->m2.get_gamepad_name = m5_input_get_gamepad_name;
        opts->m2.on_input_injected = m5_input_notify_injected;
        opts->m2.poll_sensor_sample = m5_input_get_sensor_sample;
        ndk_sensor_set_provider(m5_input_get_sensor_sample);
        printf("[M5] Input ready: controllers=%d virtual_gamepad=%d preset=\"%s\"\n",
               m5_input_get_controller_count(), opts->m5.virtual_gamepad,
               m5_input_get_gamepad_name(1));
    }

    int jni_rc = opts->use_m2 ? jni_m2_init(&opts->m2) : jni_bridge_init();
    if (jni_rc != 0) {
        fprintf(stderr, "[%s] Failed to initialize libjnivm bridge\n",
                opts->use_m5 ? "M5" : (opts->use_m4 ? "M4" : (opts->use_m3 ? "M3" : (opts->use_m2 ? "M2" : "M1"))));
        talos_runtime_shutdown(ctx);
        return 1;
    }
    ctx->stages |= TALOS_STAGE_JNI;

    if (!opts->use_m2) {
        size_t n_egl = 0;
        const so_default_dynlib *m2_egl = egl_gles_m2_get_entries(&n_egl);
        (void)talos_dynlib_register(m2_egl, n_egl);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Module loading and boot                                             */
/* ------------------------------------------------------------------ */

typedef int (*jni_onload_fn)(void *vm, void *reserved);

static int run_m1_verification(so_module *mods, size_t mod_count) {
    void *jvm = jni_bridge_get_javavm_softfp();
    int checked_onload = 0;

    for (size_t i = 0; i < mod_count; i++) {
        uintptr_t na_addr = so_symbol(&mods[i], "ANativeActivity_onCreate");
        if (na_addr != 0) {
            printf("[M1] %s ANativeActivity_onCreate=0x%lx\n", mods[i].name, (unsigned long)na_addr);
            checked_onload++;
        }
        jni_onload_fn fn = (jni_onload_fn)so_symbol(&mods[i], "JNI_OnLoad");
        if (fn) {
            int ver = fn(jvm, NULL);
            printf("[M1] %s JNI_OnLoad returned 0x%x\n", mods[i].name, ver);
            if (ver != 0x10006 && ver != 0x10004 && ver != 0x10002) {
                fprintf(stderr, "[M1] FAIL: unexpected JNI version 0x%x in %s\n", ver, mods[i].name);
                return 5;
            }
            checked_onload++;
        }
        uintptr_t il2cpp_init_addr = so_symbol(&mods[i], "il2cpp_init");
        uintptr_t gc_add_roots_addr = so_symbol(&mods[i], "GC_add_roots");
        if (il2cpp_init_addr != 0 || gc_add_roots_addr != 0) {
            printf("[M1] %s il2cpp_init=0x%lx GC_add_roots=0x%lx\n",
                   mods[i].name,
                   (unsigned long)il2cpp_init_addr, (unsigned long)gc_add_roots_addr);
            if (il2cpp_init_addr == 0 || gc_add_roots_addr == 0) {
                fprintf(stderr, "[M1] FAIL: incomplete IL2CPP/GC exports in %s\n", mods[i].name);
                return 5;
            }
        }
    }

    if (mod_count == 0 || checked_onload == 0) {
        fprintf(stderr, "[M1] FAIL: no JNI_OnLoad or ANativeActivity_onCreate entrypoint found across %zu module(s)\n", mod_count);
        return 3;
    }

    printf("[M1] PASS: All %zu ELF32 ARM library(ies) loaded, relocated, resolved (0 UND gaps), and verified!\n",
           mod_count);
    return 0;
}

int talos_runtime_run(talos_runtime_ctx_t *ctx) {
    if (!ctx || !ctx->opts) return 1;
    talos_cli_options_t *opts = ctx->opts;

    size_t total_n = 0;
    const so_default_dynlib *table = talos_get_dynlib(&total_n);

    /* Reset the watchdog snapshot; ranges are published one module at a time. */
    __atomic_store_n(&g_wd_range_count, (sig_atomic_t)0, __ATOMIC_RELEASE);
    memset(g_wd_ranges, 0, sizeof(g_wd_ranges));

    const char *wd_env = getenv("SO_WATCHDOG");
    g_watchdog_maps = getenv("SO_WATCHDOG_MAPS") ? 1 : 0;
    if (wd_env) {
        int secs = atoi(wd_env);
        if (secs > 0 && talos_runtime_diag_install_watchdog(secs) == 0) {
            ctx->wd_armed = 1;
        }
    }

    /* Fatal-signal crash reporter: default-on, TALOS_CRASH_REPORT=0 opts out. */
    if (talos_runtime_diag_install() != 0)
        fprintf(stderr, "[TALOS] WARN: failed to install fatal-signal crash reporter\n");

    const char *tag = opts->use_m5 ? "M5" : (opts->use_m4 ? "M4" : (opts->use_m3 ? "M3" : (opts->use_m2 ? "M2" : "M1")));
    if (opts->use_m2) {
        abi_reset_storage_stats();
    }
    for (size_t i = 0; i < ctx->lib_count; i++) {
        printf("[%s] Loading %s...\n", tag, ctx->mod_paths[i]);
        if (so_load(&ctx->mods[i], ctx->mod_paths[i], 0) != 0 ||
            so_relocate(&ctx->mods[i]) != 0 ||
            so_resolve(&ctx->mods[i], table, total_n, 1 /* strict */) != 0 ||
            so_finalize_protections(&ctx->mods[i]) != 0) {
            fprintf(stderr, "[%s] FAIL loading/resolving %s\n", tag, ctx->mod_paths[i]);
            /* Modules that never reached so_initialize() keep initialized == 0,
             * so shutdown's so_unload() skips their ELF finalizers. */
            disarm_watchdog(ctx);
            return 2;
        }
        /* Publish the loaded range: fill the entry first, release-store the count last. */
        talos_runtime_diag_publish_range(
            i,
            ctx->mods[i].load_base + ctx->mods[i].min_vaddr,
            ctx->mods[i].load_base + ctx->mods[i].min_vaddr + ctx->mods[i].map_size,
            ctx->mods[i].load_base,
            ctx->mods[i].name);
        printf("[%s] OK: base=0x%lx size=%zu rel_dyn=%zu rel_plt=%zu init_arr=%zu exidx=%d\n",
               tag,
               (unsigned long)ctx->mods[i].load_base, ctx->mods[i].map_size,
               ctx->mods[i].rel_dyn_count, ctx->mods[i].rel_plt_count,
               ctx->mods[i].init_array_count, ctx->mods[i].exidx_count);
    }

    for (size_t i = 0; i < ctx->lib_count; i++) {
        printf("[%s] Running DT_INIT / DT_INIT_ARRAY for %s...\n", tag, ctx->mod_paths[i]);
        so_initialize(&ctx->mods[i]);
    }

    int rc = 0;
    if (opts->use_m2) {
        rc = jni_m2_boot_and_run(ctx->mods, ctx->lib_count, &opts->m2) == 0 ? 0 : 6;
        if (rc == 0) {
            int rendered = jni_m2_get_rendered_frames();
            uint64_t vm_rss_kb = 0, vm_hwm_kb = 0;
            uint64_t obb_ops = 0, data_ops = 0, xlat_hits = 0;
            m4_read_process_memory_kb(&vm_rss_kb, &vm_hwm_kb);
            abi_get_storage_stats(&obb_ops, &data_ops, &xlat_hits);
            if (opts->use_m4) {
                m4_audio_stats_t ast;
                m4_audio_get_stats(&ast);
                printf("[M4] Audio: driver=%s enqueues=%u cbs=%u played=%lluB peak=%d underruns=%u\n",
                       m4_audio_get_driver_name(), ast.enqueue_count, ast.callback_count,
                       (unsigned long long)ast.bytes_played, ast.peak_abs_sample, ast.underrun_count);
                printf("[M4] Storage/Mem: obb_ops=%llu savedata_ops=%llu xlat_hits=%llu rss=%.1fMB hwm=%.1fMB\n",
                       (unsigned long long)obb_ops, (unsigned long long)data_ops,
                       (unsigned long long)xlat_hits,
                       (double)vm_rss_kb / 1024.0, (double)vm_hwm_kb / 1024.0);
            }
            if (opts->use_m5) {
                m5_input_stats_t ist;
                m5_input_get_stats(&ist);
                printf("[M5] Input: controllers=%u polled=%u keys=%u motions=%u touch=%u injected=%u\n",
                       ist.controller_count, ist.sdl_events_polled, ist.key_events_queued,
                       ist.motion_events_queued, ist.touch_events_queued, ist.events_injected);
            }
            const talos_engine_desc_t *mode_eng =
                talos_engine_find_mode(opts->m2.runtime_mode);
            const char *mode_label = mode_eng ? mode_eng->label : "Unknown";
            if (opts->use_m3) {
                printf("[%s] PASS: %s boot + %d live GLES frame(s) succeeded "
                       "(backend=%s, renderer=\"%s\", swaps=%u, draws=%u)!\n",
                       opts->use_m5 ? "M5" : (opts->use_m4 ? "M4" : "M3"),
                       mode_label,
                       rendered, m3_graphics_get_backend_name(),
                       m3_graphics_get_renderer_string(),
                       m3_graphics_get_swap_count(), m3_graphics_get_draw_count());
            } else if (mode_eng && mode_eng->m2_pass_message) {
                print_engine_pass_message(mode_eng->m2_pass_message, rendered);
            } else {
                printf("[M2] PASS: %s boot and %d frame(s) succeeded!\n",
                       mode_label, rendered);
            }
        }
    } else {
        rc = run_m1_verification(ctx->mods, ctx->lib_count);
    }

    disarm_watchdog(ctx);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Strict LIFO shutdown                                                */
/* ------------------------------------------------------------------ */

void talos_runtime_shutdown(talos_runtime_ctx_t *ctx) {
    if (!ctx) return;

    /* Disarm the watchdog and hide the snapshot before any module code is unmapped. */
    disarm_watchdog(ctx);
    __atomic_store_n(&g_wd_range_count, (sig_atomic_t)0, __ATOMIC_RELEASE);

    /*
     * In NativeActivity mode a detached guest thread may still be executing
     * inside the loaded modules after APP_CMD_DESTROY timed out. Tearing down
     * libjnivm or unmapping modules under it would crash that thread; mirror
     * the historical safe path: flush the JNI trace, unwind the host
     * subsystems, keep modules mapped, and let src/main.c terminate the
     * process with _exit() right after talos_run_cli() returns.
     */
    int guest_thread_alive = ctx->opts && ctx->opts->use_m2 &&
                             !talos_native_activity_did_exit();

    if (ctx->stages & TALOS_STAGE_JNI) {
        if (guest_thread_alive) {
            talos_jni_trace_flush_to_file();
        } else if (ctx->opts && ctx->opts->use_m2) {
            jni_m2_shutdown();
        } else {
            jni_bridge_shutdown();
        }
        ctx->stages &= ~(unsigned)TALOS_STAGE_JNI;
    }
    if (ctx->stages & TALOS_STAGE_M5) {
        ndk_sensor_set_provider(NULL);
        m3_graphics_set_cursor(0, 0.0f, 0.0f, 0);
        m5_input_shutdown();
        ctx->stages &= ~(unsigned)TALOS_STAGE_M5;
    }
    if (ctx->stages & TALOS_STAGE_M4) {
        m4_audio_shutdown();
        ctx->stages &= ~(unsigned)TALOS_STAGE_M4;
    }
    if (ctx->stages & TALOS_STAGE_M3) {
        m3_graphics_shutdown();
        ctx->stages &= ~(unsigned)TALOS_STAGE_M3;
    }
    if (!guest_thread_alive) {
        /* Guest code/VM is stopped: drop process-wide GC interposer state before
         * any module code pages are unmapped, and surface stray guest threads. */
        gc_bridge_shutdown();
        size_t active_guest_threads = abi_pthread_active_guest_count();
        if (active_guest_threads > 0) {
            fprintf(stderr, "[TALOS] WARN: %zu guest thread slot(s) still active before module unload\n",
                    active_guest_threads);
        }
        for (size_t i = ctx->lib_count; i > 0; i--) {
            so_unload(&ctx->mods[i - 1]);
        }
    }
    if (ctx->control_profile) {
        if (ctx->opts && ctx->opts->m5.control_profile == ctx->control_profile) {
            ctx->opts->m5.control_profile = NULL;
        }
        free(ctx->control_profile);
        ctx->control_profile = NULL;
    }
    free_loaded_config(ctx);
}
