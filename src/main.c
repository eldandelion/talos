#include "loader/abi_bionic.h"
#include "loader/jni_and_stubs.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_audio.h"
#include "loader/m5_input.h"
#include "loader/so_util.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ucontext.h>
#include <unistd.h>

typedef int (*jni_onload_fn)(void *vm, void *reserved);

static so_module *volatile g_trace_mods[3] = {NULL, NULL, NULL};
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
    write_str_async("\n[WATCHDOG] SIGALRM PC=");
    write_hex_async(pc);
    write_str_async(" LR=");
    write_hex_async(lr);
    write_str_async(" SP=");
    write_hex_async(sp);
    write_str_async("\n");
    for (int i = 0; i < 3; i++) {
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
        for (int i = 0; i < 3; i++) {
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

static void cleanup_all(so_module mods[3], int count, int use_m2, int use_m3, int use_m4, int use_m5) {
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

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s <dir-containing-armeabi-v7a-so-files>\n"
            "  %s --m2 [--apk <apk>] [--obb <obb>] [--data-dir <dir>] [--frames <N>] "
            "[--dump-jni <path>] <lib-dir>\n"
            "  %s --m3|--m4|--m5 [--offscreen|--sdl2] [--fullscreen|--windowed] [--gles2|--gles3] [--no-vsync]\n"
            "          [--occlusion-culling] [--audio auto|live|dummy|none] [--no-audio] [--mute]\n"
            "          [--no-input] [--controller-db <path>] [--deadzone <float>]\n"
            "          [--dump-frames <dir>] [--apk <apk>] [--obb <obb>] [--data-dir <dir>]\n"
            "          [--frames <N>] [--dump-jni <path>] <lib-dir>\n",
            prog, prog, prog);
}

static int run_m1_verification(so_module mods[3]) {
    void *jvm = jni_bridge_get_javavm_softfp();
    jni_onload_fn main_onload = (jni_onload_fn)so_symbol(&mods[0], "JNI_OnLoad");
    if (!main_onload) {
        fprintf(stderr, "[M1] FAIL: missing JNI_OnLoad in libmain.so\n");
        return 3;
    }
    int ver_main = main_onload(jvm, NULL);
    printf("[M1] libmain.so JNI_OnLoad returned 0x%x\n", ver_main);

    jni_onload_fn unity_onload = (jni_onload_fn)so_symbol(&mods[1], "JNI_OnLoad");
    if (!unity_onload) {
        fprintf(stderr, "[M1] FAIL: missing JNI_OnLoad in libunity.so\n");
        return 4;
    }
    int ver_unity = unity_onload(jvm, NULL);
    printf("[M1] libunity.so JNI_OnLoad returned 0x%x\n", ver_unity);

    uintptr_t il2cpp_init_addr = so_symbol(&mods[2], "il2cpp_init");
    uintptr_t gc_add_roots_addr = so_symbol(&mods[2], "GC_add_roots");
    printf("[M1] libil2cpp.so il2cpp_init=0x%lx GC_add_roots=0x%lx\n",
           (unsigned long)il2cpp_init_addr, (unsigned long)gc_add_roots_addr);

    if (ver_main != 0x10006 || ver_unity != 0x10006 || il2cpp_init_addr == 0 || gc_add_roots_addr == 0) {
        fprintf(stderr, "[M1] FAIL: unexpected JNI version or missing IL2CPP exports\n");
        return 5;
    }

    printf("[M1] PASS: All 3 Shadowgun ELF32 ARM libraries loaded, relocated, resolved (0 UND gaps), and completed JNI_OnLoad!\n");
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    int use_m2 = 0;
    int use_m3 = 0;
    int use_m4 = 0;
    int use_m5 = 0;
    int disable_input = 0;
    m2_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.data_dir = "./savedata";
    cfg.frames = 5;

    m3_graphics_config_t m3_cfg;
    memset(&m3_cfg, 0, sizeof(m3_cfg));
    m3_cfg.width = 480;
    m3_cfg.height = 320;
    m3_cfg.gles_major = 3;
    m3_cfg.vsync = 1;
    m3_cfg.fullscreen = -1;
    m3_cfg.backend = M3_BACKEND_AUTO;

    m4_audio_config_t m4_cfg;
    memset(&m4_cfg, 0, sizeof(m4_cfg));
    m4_cfg.backend = M4_AUDIO_AUTO;
    m4_cfg.sample_rate_hz = 44100;
    m4_cfg.channels = 2;
    m4_cfg.buffer_frames = 512;

    m5_input_config_t m5_cfg;
    memset(&m5_cfg, 0, sizeof(m5_cfg));
    m5_cfg.width = 480;
    m5_cfg.height = 320;
    m5_cfg.stick_deadzone = 0.08f;
    m5_cfg.enable_sdl = 1;
    m5_cfg.virtual_gamepad = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--m2") == 0) {
            use_m2 = 1;
            use_m3 = 0;
            use_m4 = 0;
            use_m5 = 0;
        } else if (strcmp(argv[i], "--m3") == 0) {
            use_m2 = 1;
            use_m3 = 1;
            if (m4_cfg.backend != M4_AUDIO_DISABLED) use_m4 = 1;
            if (!disable_input) use_m5 = 1;
        } else if (strcmp(argv[i], "--m4") == 0) {
            use_m2 = 1;
            use_m3 = 1;
            if (m4_cfg.backend != M4_AUDIO_DISABLED) use_m4 = 1;
            if (!disable_input) use_m5 = 1;
        } else if (strcmp(argv[i], "--m5") == 0) {
            use_m2 = 1;
            use_m3 = 1;
            if (m4_cfg.backend != M4_AUDIO_DISABLED) use_m4 = 1;
            if (!disable_input) use_m5 = 1;
        } else if (strcmp(argv[i], "--m1-only") == 0) {
            use_m2 = 0;
            use_m3 = 0;
            use_m4 = 0;
            use_m5 = 0;
        } else if (strncmp(argv[i], "--m2-frames=", 12) == 0) {
            use_m2 = 1;
            use_m3 = 0;
            use_m4 = 0;
            use_m5 = 0;
            cfg.frames = atoi(argv[i] + 12);
        } else if (strncmp(argv[i], "--m3-frames=", 12) == 0) {
            use_m2 = 1;
            use_m3 = 1;
            if (m4_cfg.backend != M4_AUDIO_DISABLED) use_m4 = 1;
            if (!disable_input) use_m5 = 1;
            cfg.frames = atoi(argv[i] + 12);
        } else if (strcmp(argv[i], "--no-input") == 0) {
            disable_input = 1;
            use_m5 = 0;
        } else if (strcmp(argv[i], "--controller-db") == 0 && i + 1 < argc) {
            m5_cfg.controller_db_path = argv[++i];
        } else if (strcmp(argv[i], "--deadzone") == 0 && i + 1 < argc) {
            const char *dz_str = argv[++i];
            char *endp = NULL;
            float dz = strtof(dz_str, &endp);
            if (endp == dz_str || *endp != '\0' || dz < 0.0f || dz > 0.5f) {
                fprintf(stderr, "Invalid --deadzone value '%s' (expected float in [0.0, 0.5])\n", dz_str);
                return 1;
            }
            m5_cfg.stick_deadzone = dz;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            m4_cfg.backend = M4_AUDIO_DISABLED;
            use_m4 = 0;
        } else if (strcmp(argv[i], "--mute") == 0) {
            m4_cfg.muted = 1;
        } else if (strcmp(argv[i], "--audio") == 0 && i + 1 < argc) {
            const char *amode = argv[++i];
            if (strcmp(amode, "auto") == 0) {
                m4_cfg.backend = M4_AUDIO_AUTO;
                if (use_m3) use_m4 = 1;
            } else if (strcmp(amode, "live") == 0) {
                m4_cfg.backend = M4_AUDIO_SDL2_LIVE;
                if (use_m3) use_m4 = 1;
            } else if (strcmp(amode, "dummy") == 0) {
                m4_cfg.backend = M4_AUDIO_SDL2_DUMMY;
                if (use_m3) use_m4 = 1;
            } else if (strcmp(amode, "none") == 0) {
                m4_cfg.backend = M4_AUDIO_DISABLED;
                use_m4 = 0;
            } else {
                fprintf(stderr, "Unknown --audio mode: %s\n", amode);
                return 1;
            }
        } else if (strcmp(argv[i], "--offscreen") == 0) {
            m3_cfg.backend = M3_BACKEND_MESA_SURFACELESS;
        } else if (strcmp(argv[i], "--sdl2") == 0) {
            m3_cfg.backend = M3_BACKEND_SDL2;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            m3_cfg.fullscreen = 1;
        } else if (strcmp(argv[i], "--windowed") == 0) {
            m3_cfg.fullscreen = 0;
        } else if (strcmp(argv[i], "--gles2") == 0) {
            m3_cfg.gles_major = 2;
        } else if (strcmp(argv[i], "--gles3") == 0) {
            m3_cfg.gles_major = 3;
        } else if (strcmp(argv[i], "--no-vsync") == 0) {
            m3_cfg.vsync = 0;
        } else if (strcmp(argv[i], "--occlusion-culling") == 0) {
            cfg.keep_occlusion_culling = 1;
        } else if (strcmp(argv[i], "--dump-frames") == 0 && i + 1 < argc) {
            m3_cfg.dump_frames_dir = argv[++i];
        } else if (strncmp(argv[i], "--dump-frames=", 14) == 0) {
            m3_cfg.dump_frames_dir = argv[i] + 14;
        } else if (strcmp(argv[i], "--apk") == 0 && i + 1 < argc) {
            cfg.apk_path = argv[++i];
        } else if (strcmp(argv[i], "--obb") == 0 && i + 1 < argc) {
            cfg.obb_path = argv[++i];
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            cfg.data_dir = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            cfg.frames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--dump-jni") == 0 && i + 1 < argc) {
            cfg.dump_jni_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        } else {
            cfg.lib_dir = argv[i];
        }
    }

    if (!cfg.lib_dir) {
        if (use_m2 && access("./inspection_output/extracted/lib/armeabi-v7a/libunity.so", R_OK) == 0) {
            cfg.lib_dir = "./inspection_output/extracted/lib/armeabi-v7a";
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (use_m2) {
        if (!cfg.apk_path && access("./SHADOWGUN-v1+7+0+Mali.apk", R_OK) == 0) {
            cfg.apk_path = "./SHADOWGUN-v1+7+0+Mali.apk";
        }
        if (!cfg.obb_path && access("./runtime/obb/main.170000014.com.madfingergames.shadowgun.obb", R_OK) == 0) {
            cfg.obb_path = "./runtime/obb/main.170000014.com.madfingergames.shadowgun.obb";
        }
    }

    const char *lib_dir = cfg.lib_dir;
    char path_main[512], path_unity[512], path_il2cpp[512];
    snprintf(path_main, sizeof(path_main), "%s/libmain.so", lib_dir);
    snprintf(path_unity, sizeof(path_unity), "%s/libunity.so", lib_dir);
    snprintf(path_il2cpp, sizeof(path_il2cpp), "%s/libil2cpp.so", lib_dir);

    if (use_m3) {
        if (m3_graphics_init(&m3_cfg) != 0) {
            fprintf(stderr, "[M3] FAIL initializing graphics backend\n");
            return 1;
        }
        size_t n_egl = 0;
        const so_default_dynlib *m3_egl = m3_graphics_get_dynlib_entries(&n_egl);
        if (shadowgun_dynlib_register(m3_egl, n_egl) != 0) {
            fprintf(stderr, "[M3] FAIL registering M3 EGL dynlib entries\n");
            m3_graphics_shutdown();
            return 1;
        }
        cfg.use_external_egl = 1;
        cfg.on_frame_poll = m3_graphics_poll_events;
        cfg.get_swap_count = m3_graphics_get_swap_count;
        cfg.get_draw_count = m3_graphics_get_draw_count;
        printf("[M3] Graphics ready: backend=%s renderer=\"%s\" version=\"%s\" (%dx%d)\n",
               m3_graphics_get_backend_name(), m3_graphics_get_renderer_string(),
               m3_graphics_get_version_string(), m3_cfg.width, m3_cfg.height);
    }

    if (use_m4) {
        if (m4_audio_init(&m4_cfg) != 0) {
            fprintf(stderr, "[M4] FAIL initializing OpenSL ES / SDL2 audio backend\n");
            if (use_m3) m3_graphics_shutdown();
            return 1;
        }
        printf("[M4] Audio ready: driver=%s rate=%dHz ch=%d muted=%d\n",
               m4_audio_get_driver_name(), m4_cfg.sample_rate_hz, m4_cfg.channels, m4_cfg.muted);
    }

    if (use_m5) {
        m5_cfg.width = m3_cfg.width;
        m5_cfg.height = m3_cfg.height;
        if (!m5_cfg.controller_db_path && access("./gamecontrollerdb.txt", R_OK) == 0) {
            m5_cfg.controller_db_path = "./gamecontrollerdb.txt";
        }
        if (m5_input_init(&m5_cfg) != 0) {
            fprintf(stderr, "[M5] FAIL initializing SDL2 GameController/Input backend\n");
            if (use_m4) m4_audio_shutdown();
            if (use_m3) m3_graphics_shutdown();
            return 1;
        }
        cfg.on_frame_poll = m5_input_poll_sdl_events;
        cfg.pop_input_event = m5_input_pop_event;
        cfg.pop_focus_event = m5_input_pop_focus_event;
        cfg.is_gamepad_present = m5_input_is_gamepad_present;
        cfg.get_gamepad_name = m5_input_get_gamepad_name;
        cfg.on_input_injected = m5_input_notify_injected;
        printf("[M5] Input ready: controllers=%d virtual_gamepad=%d preset=\"%s\"\n",
               m5_input_get_controller_count(), m5_cfg.virtual_gamepad,
               m5_input_get_gamepad_name(1));
    }

    int jni_rc = use_m2 ? jni_m2_init(&cfg) : jni_bridge_init();
    if (jni_rc != 0) {
        fprintf(stderr, "[%s] Failed to initialize libjnivm bridge\n",
                use_m5 ? "M5" : (use_m4 ? "M4" : (use_m3 ? "M3" : (use_m2 ? "M2" : "M1"))));
        if (use_m5) m5_input_shutdown();
        if (use_m4) m4_audio_shutdown();
        if (use_m3) m3_graphics_shutdown();
        return 1;
    }

    size_t total_n = 0;
    const so_default_dynlib *table = shadowgun_get_dynlib(&total_n);

    so_module mods[3];
    memset(mods, 0, sizeof(mods));
    const char *paths[3] = {path_main, path_unity, path_il2cpp};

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

    const char *tag = use_m5 ? "M5" : (use_m4 ? "M4" : (use_m3 ? "M3" : (use_m2 ? "M2" : "M1")));
    if (use_m2) {
        abi_reset_storage_stats();
    }
    for (int i = 0; i < 3; i++) {
        printf("[%s] Loading %s...\n", tag, paths[i]);
        if (so_load(&mods[i], paths[i], 0) != 0 ||
            so_relocate(&mods[i]) != 0 ||
            so_resolve(&mods[i], table, total_n, 1 /* strict */) != 0 ||
            so_finalize_protections(&mods[i]) != 0) {
            fprintf(stderr, "[%s] FAIL loading/resolving %s\n", tag, paths[i]);
            if (wd_env) alarm(0);
            cleanup_all(mods, i + 1, use_m2, use_m3, use_m4, use_m5);
            return 2;
        }
        g_trace_mods[i] = &mods[i];
        printf("[%s] OK: base=0x%lx size=%zu rel_dyn=%zu rel_plt=%zu init_arr=%zu exidx=%d\n",
               tag,
               (unsigned long)mods[i].load_base, mods[i].map_size,
               mods[i].rel_dyn_count, mods[i].rel_plt_count,
               mods[i].init_array_count, mods[i].exidx_count);
    }

    for (int i = 0; i < 3; i++) {
        printf("[%s] Running DT_INIT / DT_INIT_ARRAY for %s...\n", tag, paths[i]);
        so_initialize(&mods[i]);
    }

    int rc = 0;
    if (use_m2) {
        rc = jni_m2_boot_and_run(mods, &cfg) == 0 ? 0 : 6;
        if (rc == 0) {
            int rendered = jni_m2_get_rendered_frames();
            uint64_t vm_rss_kb = 0, vm_hwm_kb = 0;
            uint64_t obb_ops = 0, data_ops = 0, xlat_hits = 0;
            m4_read_process_memory_kb(&vm_rss_kb, &vm_hwm_kb);
            abi_get_storage_stats(&obb_ops, &data_ops, &xlat_hits);
            if (use_m4) {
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
            if (use_m5) {
                m5_input_stats_t ist;
                m5_input_get_stats(&ist);
                printf("[M5] Input: controllers=%u polled=%u keys=%u motions=%u touch=%u injected=%u\n",
                       ist.controller_count, ist.sdl_events_polled, ist.key_events_queued,
                       ist.motion_events_queued, ist.touch_events_queued, ist.events_injected);
            }
            if (use_m3) {
                printf("[%s] PASS: UnityPlayer boot + %d live GLES frame(s) succeeded "
                       "(backend=%s, renderer=\"%s\", swaps=%u, draws=%u)!\n",
                       use_m5 ? "M5" : (use_m4 ? "M4" : "M3"),
                       rendered, m3_graphics_get_backend_name(),
                       m3_graphics_get_renderer_string(),
                       m3_graphics_get_swap_count(), m3_graphics_get_draw_count());
            } else {
                printf("[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
                       "and %d nativeRender() frame(s) succeeded!\n", rendered);
            }
        }
    } else {
        rc = run_m1_verification(mods);
    }

    if (wd_env) {
        alarm(0);
    }
    cleanup_all(mods, 3, use_m2, use_m3, use_m4, use_m5);
    return rc;
}
