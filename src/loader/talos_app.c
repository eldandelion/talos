#include "loader/talos_app.h"
#include "loader/abi_bionic.h"
#include "loader/apk_inspect.h"
#include "loader/jni_and_stubs.h"
#include "loader/ndk_runtime.h"
#include "loader/so_util.h"
#include "loader/talos_cli.h"
#include "loader/talos_config.h"
#include "loader/talos_jni_runtime.hpp"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

typedef int (*jni_onload_fn)(void *vm, void *reserved);

static so_module *volatile g_trace_mods[TALOS_MAX_MODULES];
static volatile sig_atomic_t g_trace_mod_count = 0;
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

static void alarm_diag_handler(int sig, siginfo_t *info, void *uctx) {
    (void)sig;
    (void)info;
#if defined(__arm__)
    const ucontext_t *uc = (const ucontext_t *)uctx;
    uintptr_t pc = (uintptr_t)uc->uc_mcontext.arm_pc;
    uintptr_t lr = (uintptr_t)uc->uc_mcontext.arm_lr;
    uintptr_t sp = (uintptr_t)uc->uc_mcontext.arm_sp;
    int n_mods = g_trace_mod_count;
    if (n_mods > TALOS_MAX_MODULES) n_mods = TALOS_MAX_MODULES;

    write_str_async("\n[WATCHDOG] SIGALRM PC=");
    write_hex_async(pc);
    write_str_async(" LR=");
    write_hex_async(lr);
    write_str_async(" SP=");
    write_hex_async(sp);
    write_str_async("\n");

    for (int i = 0; i < n_mods; i++) {
        so_module *m = g_trace_mods[i];
        if (m && pc >= m->load_base + m->min_vaddr && pc < m->load_base + m->min_vaddr + m->map_size) {
            write_str_async("[WATCHDOG] PC inside ");
            write_str_async(m->name);
            write_str_async(" +");
            write_hex_async(pc - m->load_base);
            write_str_async("\n");
        }
        if (m && lr >= m->load_base + m->min_vaddr && lr < m->load_base + m->min_vaddr + m->map_size) {
            write_str_async("[WATCHDOG] LR inside ");
            write_str_async(m->name);
            write_str_async(" +");
            write_hex_async(lr - m->load_base);
            write_str_async("\n");
        }
    }
    const uintptr_t *stk = (const uintptr_t *)sp;
    for (int w = 0; w < 96; w++) {
        uintptr_t val = stk[w];
        for (int i = 0; i < n_mods; i++) {
            so_module *m = g_trace_mods[i];
            if (m && val >= m->load_base + m->min_vaddr && val < m->load_base + m->min_vaddr + m->map_size) {
                write_str_async("[WATCHDOG] STK ");
                write_str_async(m->name);
                write_str_async(" +");
                write_hex_async(val - m->load_base);
                write_str_async("\n");
            }
        }
    }
    if (g_watchdog_maps) {
        int mfd = open("/proc/self/maps", O_RDONLY);
        if (mfd >= 0) {
            char mbuf[2048];
            ssize_t n;
            write_str_async("[WATCHDOG] --- maps ---\n");
            while ((n = read(mfd, mbuf, sizeof(mbuf))) > 0) {
                (void)write(STDERR_FILENO, mbuf, (size_t)n);
            }
            close(mfd);
        }
    }
#else
    (void)uctx;
    write_str_async("\n[WATCHDOG] SIGALRM\n");
#endif
    _exit(124);
}

static void join_path_bounded(char *out, size_t out_sz, const char *dir, const char *name) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    size_t dl = strlen(dir);
    if (dl >= out_sz) dl = out_sz - 1;
    memcpy(out, dir, dl);
    size_t pos = dl;
    if (pos + 1 < out_sz) out[pos++] = '/';
    size_t nl = strlen(name);
    if (nl > out_sz - 1 - pos) nl = out_sz - 1 - pos;
    memcpy(out + pos, name, nl);
    out[pos + nl] = '\0';
}

static void cleanup_all(so_module *mods, int count, int use_m2, int use_m3, int use_m4, int use_m5) {
    if (use_m2 && !talos_native_activity_did_exit()) {
        if (use_m5) {
            m5_input_shutdown();
        }
        if (use_m4) {
            m4_audio_shutdown();
        }
        if (use_m3) {
            m3_graphics_shutdown();
        }
        return;
    }
    if (use_m2) {
        jni_m2_shutdown();
    } else {
        jni_bridge_shutdown();
    }
    if (use_m5) {
        m5_input_shutdown();
    }
    if (use_m4) {
        m4_audio_shutdown();
    }
    if (use_m3) {
        m3_graphics_shutdown();
    }
    for (int i = count - 1; i >= 0; i--) {
        so_unload(&mods[i]);
    }
}

static void print_usage(const char *prog, const talos_game_profile_t *profile) {
    const char *title = (profile && profile->app_name) ? profile->app_name : "Talos";
    fprintf(stderr,
            "%s (Talos Android-to-ARM-Linux translation layer)\n"
            "Usage:\n"
            "  %s [options] <dir-containing-armeabi-v7a-so-files | game.apk | game.ini>\n"
            "\n"
            "Modes:\n"
            "  (default)             M1 ELF load, relocate, symbol resolution, and JNI_OnLoad check\n"
            "  --m1-only             Force M1 verification only\n"
            "  --m2                  Headless UnityPlayer + IL2CPP/GC boot check\n"
            "  --m3 | --m4 | --m5    Full graphics/audio/input runtime\n"
            "\n"
            "APK / Config:\n"
            "  --config <talos.ini>  Load INI config file\n"
            "  --generate-config <p> Trace JNI probes and write starter talos.ini\n"
            "\n"
            "Graphics / Display:\n"
            "  --offscreen | --sdl2  Backend selection (Mesa surfaceless vs SDL2)\n"
            "  --fullscreen | --windowed\n"
            "  --gles2 | --gles3     Target OpenGL ES context version\n"
            "  --no-vsync            Disable swap interval vsync\n"
            "  --width <px>          Framebuffer / display width (default %d)\n"
            "  --height <px>         Framebuffer / display height (default %d)\n"
            "  --dpi <dpi>           Display density DPI (default %d)\n"
            "  --title <name>        Window title\n"
            "  --dump-frames <dir>   Save swapped frames as PPM files\n"
            "\n"
            "Audio / Input:\n"
            "  --audio auto|live|dummy|none\n"
            "  --no-audio            Disable OpenSL ES audio backend\n"
            "  --mute                Start muted\n"
            "  --no-input            Disable SDL2 GameController input\n"
            "  --controller-db <p>   SDL2 gamecontrollerdb.txt path\n"
            "  --deadzone <float>    Analog stick deadzone in [0.0, 0.5]\n"
            "  --gamepad-name <str>  Reported Android InputDevice name\n"
            "  --rstick z_rz|rx_ry   Right-stick Android MotionEvent axes\n"
            "\n"
            "App / Android Identity:\n"
            "  --lib <so-name>       Add library to load (repeatable, overrides default list)\n"
            "  --apk <apk>           Path to APK archive\n"
            "  --obb <obb>           Path to main OBB archive\n"
            "  --assets-dir <dir>    Extracted APK assets/ directory\n"
            "  --native-activity     Boot via ANativeActivity_onCreate instead of UnityPlayer\n"
            "  --data-dir <dir>      Writable save/cache root (default ./savedata)\n"
            "  --package <name>      Android package name\n"
            "  --activity <class>    Launch Activity class name\n"
            "  --device-model <str>  Android Build.MODEL\n"
            "  --device-mfr <str>    Android Build.MANUFACTURER\n"
            "  --device-hw <str>     Android Build.HARDWARE\n"
            "  --frames <N>          Frames to run (0 = continuous)\n"
            "  --dump-jni <path>     Dump jnivm class table (requires JNIVM_ENABLE_DEBUG)\n",
            title, prog,
            (profile && profile->default_width > 0) ? profile->default_width : 480,
            (profile && profile->default_height > 0) ? profile->default_height : 320,
            (profile && profile->default_dpi > 0) ? profile->default_dpi : 160);
    if (profile && profile->print_extra_usage) {
        profile->print_extra_usage(stderr, prog, profile->user_data);
    }
}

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

int talos_run_cli(int argc, char **argv, const talos_game_profile_t *profile) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    static const char *const k_default_unity_libs[] = {
        "libmain.so",
        "libunity.so",
        "libil2cpp.so",
    };

    talos_cli_options_t opts;
    talos_cli_options_init(&opts, profile);
    talos_cli_status_t st = talos_cli_parse(&opts, argc, argv, profile);
    if (st == TALOS_CLI_HELP) {
        print_usage(argv[0], profile);
        return 0;
    }
    if (st != TALOS_CLI_OK) {
        if (opts.want_usage) print_usage(argv[0], profile);
        return 1;
    }

    /* APK / INI positional input: auto-detect and configure */
    talos_config_t tcfg;
    memset(&tcfg, 0, sizeof(tcfg));
    int tcfg_loaded = 0;
    const char *merged_deny[128];
    size_t merged_deny_count = 0;
    m2_unity_setting_t merged_settings[128];
    size_t merged_settings_count = 0;
    apk_manifest_info_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    char extracted_lib_dir[512] = "";
    char discovered_libs[TALOS_MAX_MODULES][128];
    size_t discovered_lib_count = 0;

    if (!opts.config_path && opts.ini_path_positional) opts.config_path = opts.ini_path_positional;
    if (opts.apk_path_positional && !opts.m2.apk_path) opts.m2.apk_path = opts.apk_path_positional;

    /* Auto-detect sidecar INI next to APK */
    char sidecar_ini[512] = "";
    if (opts.m2.apk_path && !opts.config_path) {
        snprintf(sidecar_ini, sizeof(sidecar_ini), "%.*s.ini",
                 (int)(strlen(opts.m2.apk_path) - 4), opts.m2.apk_path);
        if (access(sidecar_ini, R_OK) == 0) {
            opts.config_path = sidecar_ini;
        } else {
            /* Try <apk_dir>/talos.ini */
            const char *slash = strrchr(opts.m2.apk_path, '/');
            if (slash) {
                snprintf(sidecar_ini, sizeof(sidecar_ini), "%.*s/talos.ini",
                         (int)(slash - opts.m2.apk_path), opts.m2.apk_path);
                if (access(sidecar_ini, R_OK) == 0) opts.config_path = sidecar_ini;
            }
        }
    }

    if (opts.config_path) {
        if (talos_config_load(opts.config_path, &tcfg) == 0) {
            tcfg_loaded = 1;
            printf("[CFG] Loaded config: %s\n", opts.config_path);
            if (tcfg.apk[0] && !opts.m2.apk_path) opts.m2.apk_path = tcfg.apk;
            if (tcfg.data_dir[0]) opts.m2.data_dir = tcfg.data_dir;
            if (tcfg.obb[0] && !opts.m2.obb_path) opts.m2.obb_path = tcfg.obb;
            if (tcfg.package[0] && !opts.m2.package_name) opts.m2.package_name = tcfg.package;
            if (tcfg.activity[0] && !opts.m2.activity_class) opts.m2.activity_class = tcfg.activity;
            if (tcfg.version_code > 0) opts.m2.version_code = tcfg.version_code;
            if (tcfg.version_name[0]) opts.m2.version_name = tcfg.version_name;
            if (tcfg.runtime_mode[0]) {
                if (strcmp(tcfg.runtime_mode, "native_activity") == 0)
                    opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
                else if (strcmp(tcfg.runtime_mode, "unity") == 0)
                    opts.m2.runtime_mode = M2_RUNTIME_UNITY;
            }
            if (tcfg.width > 0) opts.m3.width = tcfg.width;
            if (tcfg.height > 0) opts.m3.height = tcfg.height;
            if (tcfg.dpi > 0) opts.m2.display_dpi = tcfg.dpi;
            if (tcfg.gles == 2 || tcfg.gles == 3) opts.m3.gles_major = tcfg.gles;
            if (tcfg.frames >= 0 && tcfg.frames != 0) opts.m2.frames = tcfg.frames;
            if (tcfg.assets_dir[0]) opts.m2.assets_dir = tcfg.assets_dir;
            if (tcfg.il2cpp_lib[0]) opts.m2.il2cpp_lib_name = tcfg.il2cpp_lib;
            if (tcfg.device_model[0]) opts.device.model = tcfg.device_model;
            if (tcfg.device_manufacturer[0]) opts.device.manufacturer = tcfg.device_manufacturer;
            if (tcfg.device_hardware[0]) opts.device.hardware = tcfg.device_hardware;
            if (tcfg.device_abi[0]) opts.device.abi = tcfg.device_abi;
            if (tcfg.sdk_int > 0) opts.device.sdk_int = tcfg.sdk_int;

            /* Merge [jni.deny] prefixes and [jni.settings] with profile defaults. */
            merged_deny_count = 0;
            if (opts.m2.denied_class_prefixes) {
                for (size_t i = 0; i < opts.m2.denied_class_prefix_count &&
                                   merged_deny_count < sizeof(merged_deny) / sizeof(merged_deny[0]); i++)
                    merged_deny[merged_deny_count++] = opts.m2.denied_class_prefixes[i];
            }
            for (size_t i = 0; i < tcfg.deny_count &&
                               merged_deny_count < sizeof(merged_deny) / sizeof(merged_deny[0]); i++)
                merged_deny[merged_deny_count++] = tcfg.deny_prefixes[i];
            opts.m2.denied_class_prefixes = merged_deny_count ? merged_deny : NULL;
            opts.m2.denied_class_prefix_count = merged_deny_count;

            merged_settings_count = 0;
            if (opts.m2.extra_settings) {
                for (size_t i = 0; i < opts.m2.extra_setting_count &&
                                   merged_settings_count < sizeof(merged_settings) / sizeof(merged_settings[0]); i++)
                    merged_settings[merged_settings_count++] = opts.m2.extra_settings[i];
            }
            for (size_t i = 0; i < tcfg.settings_count &&
                               merged_settings_count < sizeof(merged_settings) / sizeof(merged_settings[0]); i++) {
                const talos_config_kv_t *kv = &tcfg.settings[i];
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
                merged_settings[merged_settings_count++] = s;
            }
            opts.m2.extra_settings = merged_settings_count ? merged_settings : NULL;
            opts.m2.extra_setting_count = merged_settings_count;
        } else {
            fprintf(stderr, "[CFG] FAIL loading config: %s\n", opts.config_path);
            return 1;
        }
    }

    if (opts.m2.apk_path && !opts.m2.lib_dir) {
        if (apk_inspect_archive(opts.m2.apk_path, &manifest) != 0) {
            fprintf(stderr, "[APK] FAIL inspecting %s\n", opts.m2.apk_path);
            return 1;
        }
        printf("[APK] package=%s version=%d activity=%s engine=%d abi=%s\n",
               manifest.package_name, manifest.version_code,
               manifest.activity_class, (int)manifest.engine_kind, manifest.selected_abi);

        if (!opts.m2.package_name || strcmp(opts.m2.package_name, "com.example.app") == 0)
            opts.m2.package_name = manifest.package_name;
        if (!opts.m2.activity_class && manifest.activity_class[0])
            opts.m2.activity_class = manifest.activity_class;
        if (manifest.version_code > 0 && opts.m2.version_code <= 0)
            opts.m2.version_code = manifest.version_code;

        if (manifest.engine_kind == APK_ENGINE_SDL) {
            fprintf(stderr, "[APK] Detected SDLActivity / libSDL2.so — not yet supported.\n");
            if (tcfg_loaded) talos_config_free(&tcfg);
            return 1;
        }
        if (manifest.engine_kind == APK_ENGINE_NATIVE_ACTIVITY &&
            opts.m2.runtime_mode != M2_RUNTIME_NATIVE_ACTIVITY) {
            opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
        }

        if (apk_extract_libs_cached(opts.m2.apk_path, opts.m2.data_dir, &manifest,
                                    extracted_lib_dir, sizeof(extracted_lib_dir),
                                    discovered_libs, TALOS_MAX_MODULES, &discovered_lib_count) != 0) {
            fprintf(stderr, "[APK] FAIL extracting libraries\n");
            if (tcfg_loaded) talos_config_free(&tcfg);
            return 1;
        }
        opts.m2.lib_dir = extracted_lib_dir;

        if (!opts.m2.obb_path) {
            char obb_buf[512];
            if (apk_find_obb(opts.m2.apk_path, &manifest, obb_buf, sizeof(obb_buf)) == 0) {
                static char s_obb_path[512];
                size_t olen = strlen(obb_buf);
                if (olen >= sizeof(s_obb_path)) olen = sizeof(s_obb_path) - 1;
                memcpy(s_obb_path, obb_buf, olen);
                s_obb_path[olen] = '\0';
                opts.m2.obb_path = s_obb_path;
                printf("[APK] Found OBB: %s\n", opts.m2.obb_path);
            }
        }

        /* Default to full M5 runtime for APK launches */
        if (!opts.use_m2 && !opts.input_is_libdir && !opts.force_m1_only) {
            opts.use_m2 = 1; opts.use_m3 = 1;
            if (opts.m4.backend != M4_AUDIO_DISABLED) opts.use_m4 = 1;
            if (!opts.disable_input) opts.use_m5 = 1;
            if (opts.m2.frames == 5) opts.m2.frames = 0;
        }
    }

    if (!opts.m2.lib_dir && opts.use_m2 && profile && profile->default_lib_dir &&
        access(profile->default_lib_dir, R_OK) == 0) {
        opts.m2.lib_dir = profile->default_lib_dir;
    }
    if (!opts.m2.lib_dir) {
        print_usage(argv[0], profile);
        return 1;
    }

    if (opts.use_m2 && profile) {
        if (!opts.m2.apk_path && profile->default_apk_path && access(profile->default_apk_path, R_OK) == 0) {
            opts.m2.apk_path = profile->default_apk_path;
        }
        if (!opts.m2.obb_path && profile->default_obb_path && access(profile->default_obb_path, R_OK) == 0) {
            opts.m2.obb_path = profile->default_obb_path;
        }
    }

    opts.m2.display_width = opts.m3.width;
    opts.m2.display_height = opts.m3.height;

    /* Wire config-driven JNI hooks and generate-config trace */
    opts.m2.generate_config_path = opts.generate_config_path;
    if (tcfg_loaded && tcfg.hook_count > 0) {
        opts.m2.jni_hooks = tcfg.hooks;
        opts.m2.jni_hook_count = tcfg.hook_count;
    }

    /* Sort discovered libs by DT_NEEDED dependencies */
    if (discovered_lib_count > 1) {
        char full_paths[TALOS_MAX_MODULES][128];
        for (size_t i = 0; i < discovered_lib_count; i++) {
            join_path_bounded(full_paths[i], sizeof(full_paths[i]),
                              extracted_lib_dir, discovered_libs[i]);
        }
        talos_sort_libs_by_deps(extracted_lib_dir, full_paths, discovered_lib_count);
        for (size_t i = 0; i < discovered_lib_count; i++) {
            const char *base = strrchr(full_paths[i], '/');
            base = base ? base + 1 : full_paths[i];
            size_t blen = strlen(base);
            if (blen > 127) blen = 127;
            memcpy(discovered_libs[i], base, blen);
            discovered_libs[i][blen] = '\0';
        }
    }

    const char *const *lib_names = k_default_unity_libs;
    size_t lib_count = sizeof(k_default_unity_libs) / sizeof(k_default_unity_libs[0]);
    const char *cfg_lib_ptrs[TALOS_MAX_MODULES];
    const char *disc_lib_ptrs[TALOS_MAX_MODULES];
    if (opts.cli_lib_count > 0) {
        lib_names = opts.cli_libs;
        lib_count = opts.cli_lib_count;
    } else if (tcfg_loaded && tcfg.order_count > 0) {
        for (size_t i = 0; i < tcfg.order_count && i < TALOS_MAX_MODULES; i++)
            cfg_lib_ptrs[i] = tcfg.order[i];
        lib_names = cfg_lib_ptrs;
        lib_count = tcfg.order_count;
    } else if (discovered_lib_count > 0) {
        for (size_t i = 0; i < discovered_lib_count && i < TALOS_MAX_MODULES; i++)
            disc_lib_ptrs[i] = discovered_libs[i];
        lib_names = disc_lib_ptrs;
        lib_count = discovered_lib_count;
    } else if (profile && profile->default_libs && profile->default_lib_count > 0) {
        lib_names = profile->default_libs;
        lib_count = profile->default_lib_count;
    }
    if (lib_count > TALOS_MAX_MODULES) lib_count = TALOS_MAX_MODULES;

    char mod_paths[TALOS_MAX_MODULES][512];
    for (size_t i = 0; i < lib_count; i++) {
        if (strchr(lib_names[i], '/')) {
            snprintf(mod_paths[i], sizeof(mod_paths[i]), "%s", lib_names[i]);
        } else {
            snprintf(mod_paths[i], sizeof(mod_paths[i]), "%s/%s", opts.m2.lib_dir, lib_names[i]);
        }
    }

    if (opts.use_m3) {
        if (m3_graphics_init(&opts.m3) != 0) {
            fprintf(stderr, "[M3] FAIL initializing graphics backend\n");
            return 1;
        }
        size_t n_egl = 0;
        const so_default_dynlib *m3_egl = m3_graphics_get_dynlib_entries(&n_egl);
        if (talos_dynlib_register(m3_egl, n_egl) != 0) {
            fprintf(stderr, "[M3] FAIL registering M3 EGL dynlib entries\n");
            m3_graphics_shutdown();
            return 1;
        }
        opts.m2.use_external_egl = 1;
        opts.m2.on_frame_poll = m3_graphics_poll_events;
        opts.m2.get_swap_count = m3_graphics_get_swap_count;
        opts.m2.get_draw_count = m3_graphics_get_draw_count;
        ndk_native_window_set_size(opts.m3.width, opts.m3.height);
        printf("[M3] Graphics ready: backend=%s renderer=\"%s\" version=\"%s\" (%dx%d)\n",
               m3_graphics_get_backend_name(), m3_graphics_get_renderer_string(),
               m3_graphics_get_version_string(), opts.m3.width, opts.m3.height);
    }

    if (opts.use_m4) {
        if (m4_audio_init(&opts.m4) != 0) {
            fprintf(stderr, "[M4] FAIL initializing OpenSL ES / SDL2 audio backend\n");
            if (opts.use_m3) m3_graphics_shutdown();
            return 1;
        }
        printf("[M4] Audio ready: driver=%s rate=%dHz ch=%d muted=%d\n",
               m4_audio_get_driver_name(), opts.m4.sample_rate_hz, opts.m4.channels, opts.m4.muted);
    }

    if (opts.use_m5) {
        opts.m5.width = opts.m3.width;
        opts.m5.height = opts.m3.height;
        if (!opts.m5.controller_db_path && access("./gamecontrollerdb.txt", R_OK) == 0) {
            opts.m5.controller_db_path = "./gamecontrollerdb.txt";
        }
        if (m5_input_init(&opts.m5) != 0) {
            fprintf(stderr, "[M5] FAIL initializing SDL2 GameController/Input backend\n");
            if (opts.use_m4) m4_audio_shutdown();
            if (opts.use_m3) m3_graphics_shutdown();
            return 1;
        }
        opts.m2.on_frame_poll = m5_input_poll_sdl_events;
        opts.m2.pop_input_event = m5_input_pop_event;
        opts.m2.pop_focus_event = m5_input_pop_focus_event;
        opts.m2.is_gamepad_present = m5_input_is_gamepad_present;
        opts.m2.get_gamepad_name = m5_input_get_gamepad_name;
        opts.m2.on_input_injected = m5_input_notify_injected;
        printf("[M5] Input ready: controllers=%d virtual_gamepad=%d preset=\"%s\"\n",
               m5_input_get_controller_count(), opts.m5.virtual_gamepad,
               m5_input_get_gamepad_name(1));
    }

    int jni_rc = opts.use_m2 ? jni_m2_init(&opts.m2) : jni_bridge_init();
    if (jni_rc != 0) {
        fprintf(stderr, "[%s] Failed to initialize libjnivm bridge\n",
                opts.use_m5 ? "M5" : (opts.use_m4 ? "M4" : (opts.use_m3 ? "M3" : (opts.use_m2 ? "M2" : "M1"))));
        if (opts.use_m5) m5_input_shutdown();
        if (opts.use_m4) m4_audio_shutdown();
        if (opts.use_m3) m3_graphics_shutdown();
        return 1;
    }

    if (!opts.use_m2) {
        size_t n_egl = 0;
        const so_default_dynlib *m2_egl = egl_gles_m2_get_entries(&n_egl);
        (void)talos_dynlib_register(m2_egl, n_egl);
    }

    size_t total_n = 0;
    const so_default_dynlib *table = talos_get_dynlib(&total_n);

    so_module mods[TALOS_MAX_MODULES];
    memset(mods, 0, sizeof(mods));
    memset((void *)g_trace_mods, 0, sizeof(g_trace_mods));
    g_trace_mod_count = (sig_atomic_t)lib_count;

    const char *wd_env = getenv("SO_WATCHDOG");
    g_watchdog_maps = getenv("SO_WATCHDOG_MAPS") ? 1 : 0;
    if (wd_env) {
        int secs = atoi(wd_env);
        if (secs > 0) {
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_sigaction = alarm_diag_handler;
            sa.sa_flags = SA_SIGINFO;
            sigaction(SIGALRM, &sa, NULL);
            alarm((unsigned int)secs);
        }
    }

    const char *tag = opts.use_m5 ? "M5" : (opts.use_m4 ? "M4" : (opts.use_m3 ? "M3" : (opts.use_m2 ? "M2" : "M1")));
    if (opts.use_m2) {
        abi_reset_storage_stats();
    }
    for (size_t i = 0; i < lib_count; i++) {
        printf("[%s] Loading %s...\n", tag, mod_paths[i]);
        if (so_load(&mods[i], mod_paths[i], 0) != 0 ||
            so_relocate(&mods[i]) != 0 ||
            so_resolve(&mods[i], table, total_n, 1 /* strict */) != 0 ||
            so_finalize_protections(&mods[i]) != 0) {
            fprintf(stderr, "[%s] FAIL loading/resolving %s\n", tag, mod_paths[i]);
            if (wd_env) alarm(0);
            cleanup_all(mods, (int)(i + 1), opts.use_m2, opts.use_m3, opts.use_m4, opts.use_m5);
            return 2;
        }
        g_trace_mods[i] = &mods[i];
        printf("[%s] OK: base=0x%lx size=%zu rel_dyn=%zu rel_plt=%zu init_arr=%zu exidx=%d\n",
               tag,
               (unsigned long)mods[i].load_base, mods[i].map_size,
               mods[i].rel_dyn_count, mods[i].rel_plt_count,
               mods[i].init_array_count, mods[i].exidx_count);
    }

    for (size_t i = 0; i < lib_count; i++) {
        printf("[%s] Running DT_INIT / DT_INIT_ARRAY for %s...\n", tag, mod_paths[i]);
        so_initialize(&mods[i]);
    }

    int rc = 0;
    if (opts.use_m2) {
        rc = jni_m2_boot_and_run(mods, lib_count, &opts.m2) == 0 ? 0 : 6;
        if (rc == 0) {
            int rendered = jni_m2_get_rendered_frames();
            uint64_t vm_rss_kb = 0, vm_hwm_kb = 0;
            uint64_t obb_ops = 0, data_ops = 0, xlat_hits = 0;
            m4_read_process_memory_kb(&vm_rss_kb, &vm_hwm_kb);
            abi_get_storage_stats(&obb_ops, &data_ops, &xlat_hits);
            if (opts.use_m4) {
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
            if (opts.use_m5) {
                m5_input_stats_t ist;
                m5_input_get_stats(&ist);
                printf("[M5] Input: controllers=%u polled=%u keys=%u motions=%u touch=%u injected=%u\n",
                       ist.controller_count, ist.sdl_events_polled, ist.key_events_queued,
                       ist.motion_events_queued, ist.touch_events_queued, ist.events_injected);
            }
            if (opts.use_m3) {
                printf("[%s] PASS: %s boot + %d live GLES frame(s) succeeded "
                       "(backend=%s, renderer=\"%s\", swaps=%u, draws=%u)!\n",
                       opts.use_m5 ? "M5" : (opts.use_m4 ? "M4" : "M3"),
                       opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY ? "NativeActivity" : "UnityPlayer",
                       rendered, m3_graphics_get_backend_name(),
                       m3_graphics_get_renderer_string(),
                       m3_graphics_get_swap_count(), m3_graphics_get_draw_count());
            } else {
                printf("[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
                       "and %d nativeRender() frame(s) succeeded!\n", rendered);
            }
        }
    } else {
        rc = run_m1_verification(mods, lib_count);
    }

    if (wd_env) {
        alarm(0);
    }
    cleanup_all(mods, (int)lib_count, opts.use_m2, opts.use_m3, opts.use_m4, opts.use_m5);
    if (opts.use_m2 && !talos_native_activity_did_exit()) {
        talos_jni_trace_flush_to_file();
        if (tcfg_loaded) talos_config_free(&tcfg);
        fflush(stdout);
        fflush(stderr);
        _exit(rc);
    }
    if (tcfg_loaded) talos_config_free(&tcfg);
    return rc;
}
