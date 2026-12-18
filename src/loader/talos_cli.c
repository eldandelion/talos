#include "loader/talos_cli.h"
#include "loader/talos_defaults.h"
#include "loader/talos_engine.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Strict base-10 integer parse: digits only, full string, value in [min, max]. */
static int parse_int(const char *str, int min, int max, int *out) {
    if (!str || str[0] < '0' || str[0] > '9') return -1;
    char *endp = NULL;
    errno = 0;
    long v = strtol(str, &endp, 10);
    if (endp == str || *endp != '\0' || errno == ERANGE || v < min || v > max)
        return -1;
    *out = (int)v;
    return 0;
}

void talos_cli_options_init(talos_cli_options_t *opts,
                            const talos_game_profile_t *profile) {
    if (!opts) return;
    memset(opts, 0, sizeof(*opts));

    if (profile && profile->device_profile) {
        opts->device = *profile->device_profile;
    }

    m2_config_t *cfg = &opts->m2;
    cfg->data_dir = "./savedata";
    cfg->frames = 5;
    if (profile) {
        cfg->package_name = profile->package_name;
        cfg->activity_class = profile->activity_class;
        cfg->version_code = profile->version_code;
        cfg->version_name = profile->version_name;
        cfg->display_width = profile->default_width;
        cfg->display_height = profile->default_height;
        cfg->display_dpi = profile->default_dpi;
        cfg->il2cpp_lib_name = profile->il2cpp_lib_name;
        cfg->extra_settings = profile->extra_settings;
        cfg->extra_setting_count = profile->extra_setting_count;
        cfg->denied_class_prefixes = profile->denied_class_prefixes;
        cfg->denied_class_prefix_count = profile->denied_class_prefix_count;
        cfg->runtime_mode = profile->runtime_mode;
        cfg->assets_dir = profile->default_assets_dir;
        cfg->on_modules_loaded = profile->on_modules_loaded;
        cfg->on_register_jni = profile->on_register_jni;
        cfg->on_boot_and_run = profile->on_boot_and_run;
        cfg->on_filter_input = profile->on_filter_input;
        cfg->hook_user_data = profile->user_data;
    }
    cfg->device_profile = &opts->device;

    m3_graphics_config_t *m3_cfg = &opts->m3;
    m3_cfg->width = (profile && profile->default_width > 0) ? profile->default_width : TALOS_DEFAULT_WIDTH;
    m3_cfg->height = (profile && profile->default_height > 0) ? profile->default_height : TALOS_DEFAULT_HEIGHT;
    m3_cfg->gles_major = (profile && profile->default_gles_major > 0) ? profile->default_gles_major : 3;
    m3_cfg->vsync = 1;
    m3_cfg->fullscreen = -1;
    m3_cfg->backend = M3_BACKEND_AUTO;
    m3_cfg->window_title = (profile && profile->app_name) ? profile->app_name : "Talos";

    m4_audio_config_t *m4_cfg = &opts->m4;
    m4_cfg->backend = M4_AUDIO_AUTO;
    m4_cfg->sample_rate_hz = TALOS_DEFAULT_SAMPLE_RATE;
    m4_cfg->channels = TALOS_DEFAULT_CHANNELS;
    m4_cfg->buffer_frames = TALOS_DEFAULT_BUFFER_FRAMES;

    m5_input_config_t *m5_cfg = &opts->m5;
    m5_cfg->width = m3_cfg->width;
    m5_cfg->height = m3_cfg->height;
    m5_cfg->stick_deadzone = 0.08f;
    m5_cfg->enable_sdl = 1;
    m5_cfg->virtual_gamepad = 1;
    m5_cfg->gamepad_name = (profile && profile->gamepad_name) ? profile->gamepad_name : "Generic Gamepad";
    m5_cfg->right_stick_mode = profile ? profile->right_stick_mode : M5_RSTICK_Z_RZ;

    /* Control-profile CLI overrides: explicit sentinels because zero-valued
     * enums (M5_BTN_A, M5_STICK_LEFT) do not mean "unset". */
    opts->cursor_hotkey_set = 0;
    opts->cursor_hotkey_btn = M5_BTN_NONE;
    opts->cursor_hotkey_chord_btn = M5_BTN_NONE;
    opts->accel_stick_set = 0;
    opts->accel_stick = TALOS_ACCEL_STICK_NONE;
}

talos_cli_status_t talos_cli_parse(talos_cli_options_t *opts,
                                   int argc, char **argv,
                                   const talos_game_profile_t *profile) {
    if (!opts) return TALOS_CLI_ERROR;

    m2_config_t *cfg = &opts->m2;
    m2_device_profile_t *dev_prof = &opts->device;
    m3_graphics_config_t *m3_cfg = &opts->m3;
    m4_audio_config_t *m4_cfg = &opts->m4;
    m5_input_config_t *m5_cfg = &opts->m5;
    opts->want_usage = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--m2") == 0) {
            opts->use_m2 = 1;
            opts->use_m3 = 0;
            opts->use_m4 = 0;
            opts->use_m5 = 0;
        } else if (strcmp(argv[i], "--m2-gl") == 0) {
            opts->use_m2 = 1;
            opts->use_m3 = 1;
            opts->use_m4 = 0;
            opts->use_m5 = 0;
        } else if (strcmp(argv[i], "--m3") == 0 ||
                   strcmp(argv[i], "--m4") == 0 ||
                   strcmp(argv[i], "--m5") == 0) {
            opts->use_m2 = 1;
            opts->use_m3 = 1;
            if (m4_cfg->backend != M4_AUDIO_DISABLED) opts->use_m4 = 1;
            if (!opts->disable_input) opts->use_m5 = 1;
        } else if (strcmp(argv[i], "--m1-only") == 0) {
            opts->use_m2 = 0;
            opts->use_m3 = 0;
            opts->use_m4 = 0;
            opts->use_m5 = 0;
            opts->force_m1_only = 1;
        } else if (strncmp(argv[i], "--m2-frames=", 12) == 0) {
            int frames = 0;
            if (parse_int(argv[i] + 12, 0, INT_MAX, &frames) != 0) {
                fprintf(stderr, "Invalid --m2-frames value '%s' (expected non-negative integer)\n",
                        argv[i] + 12);
                return TALOS_CLI_ERROR;
            }
            opts->use_m2 = 1;
            opts->use_m3 = 0;
            opts->use_m4 = 0;
            opts->use_m5 = 0;
            cfg->frames = frames;
        } else if (strncmp(argv[i], "--m3-frames=", 12) == 0) {
            int frames = 0;
            if (parse_int(argv[i] + 12, 0, INT_MAX, &frames) != 0) {
                fprintf(stderr, "Invalid --m3-frames value '%s' (expected non-negative integer)\n",
                        argv[i] + 12);
                return TALOS_CLI_ERROR;
            }
            opts->use_m2 = 1;
            opts->use_m3 = 1;
            if (m4_cfg->backend != M4_AUDIO_DISABLED) opts->use_m4 = 1;
            if (!opts->disable_input) opts->use_m5 = 1;
            cfg->frames = frames;
        } else if (strcmp(argv[i], "--lib") == 0 && i + 1 < argc) {
            if (opts->cli_lib_count >= TALOS_MAX_MODULES) {
                fprintf(stderr, "Too many --lib arguments (max %d)\n", TALOS_MAX_MODULES);
                return TALOS_CLI_ERROR;
            }
            opts->cli_libs[opts->cli_lib_count++] = argv[++i];
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            const char *val = argv[++i];
            if (parse_int(val, 1, INT_MAX, &m3_cfg->width) != 0) {
                fprintf(stderr, "Invalid --width value '%s' (expected positive integer)\n", val);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            const char *val = argv[++i];
            if (parse_int(val, 1, INT_MAX, &m3_cfg->height) != 0) {
                fprintf(stderr, "Invalid --height value '%s' (expected positive integer)\n", val);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--dpi") == 0 && i + 1 < argc) {
            const char *val = argv[++i];
            if (parse_int(val, 1, INT_MAX, &cfg->display_dpi) != 0) {
                fprintf(stderr, "Invalid --dpi value '%s' (expected positive integer)\n", val);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            m3_cfg->window_title = argv[++i];
        } else if (strcmp(argv[i], "--package") == 0 && i + 1 < argc) {
            cfg->package_name = argv[++i];
        } else if (strcmp(argv[i], "--activity") == 0 && i + 1 < argc) {
            cfg->activity_class = argv[++i];
        } else if (strcmp(argv[i], "--device-model") == 0 && i + 1 < argc) {
            dev_prof->model = argv[++i];
        } else if (strcmp(argv[i], "--device-mfr") == 0 && i + 1 < argc) {
            dev_prof->manufacturer = argv[++i];
        } else if (strcmp(argv[i], "--device-hw") == 0 && i + 1 < argc) {
            dev_prof->hardware = argv[++i];
        } else if (strcmp(argv[i], "--gamepad-name") == 0 && i + 1 < argc) {
            m5_cfg->gamepad_name = argv[++i];
        } else if (strcmp(argv[i], "--rstick") == 0 && i + 1 < argc) {
            const char *rm = argv[++i];
            if (strcmp(rm, "rx_ry") == 0) {
                m5_cfg->right_stick_mode = M5_RSTICK_RX_RY;
            } else if (strcmp(rm, "z_rz") == 0) {
                m5_cfg->right_stick_mode = M5_RSTICK_Z_RZ;
            } else {
                fprintf(stderr, "Unknown --rstick mode '%s' (expected z_rz or rx_ry)\n", rm);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--cursor-hotkey") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value for --cursor-hotkey\n");
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            }
            const char *spec = argv[++i];
            m5_button_id_t btn = M5_BTN_NONE, chord = M5_BTN_NONE;
            if (m5_hotkey_parse(spec, &btn, &chord) != 0) {
                fprintf(stderr,
                        "Invalid --cursor-hotkey value '%s' (expected a button or button+button, e.g. l3 or select+x)\n",
                        spec);
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            }
            opts->cursor_hotkey_set = 1;
            opts->cursor_hotkey_btn = btn;
            opts->cursor_hotkey_chord_btn = chord;
        } else if (strcmp(argv[i], "--accel-stick") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value for --accel-stick\n");
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            }
            const char *stick = argv[++i];
            if (strcmp(stick, "left") == 0) {
                opts->accel_stick = TALOS_ACCEL_STICK_LEFT;
            } else if (strcmp(stick, "right") == 0) {
                opts->accel_stick = TALOS_ACCEL_STICK_RIGHT;
            } else if (strcmp(stick, "none") == 0) {
                opts->accel_stick = TALOS_ACCEL_STICK_NONE;
            } else {
                fprintf(stderr, "Invalid --accel-stick value '%s' (expected left, right, or none)\n", stick);
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            }
            opts->accel_stick_set = 1;
        } else if (strcmp(argv[i], "--no-input") == 0) {
            opts->disable_input = 1;
            opts->use_m5 = 0;
        } else if (strcmp(argv[i], "--controller-db") == 0 && i + 1 < argc) {
            m5_cfg->controller_db_path = argv[++i];
        } else if (strcmp(argv[i], "--deadzone") == 0 && i + 1 < argc) {
            const char *dz_str = argv[++i];
            char *endp = NULL;
            float dz = strtof(dz_str, &endp);
            if (endp == dz_str || *endp != '\0' || dz < 0.0f || dz > 0.5f) {
                fprintf(stderr, "Invalid --deadzone value '%s' (expected float in [0.0, 0.5])\n", dz_str);
                return TALOS_CLI_ERROR;
            }
            m5_cfg->stick_deadzone = dz;
        } else if (strcmp(argv[i], "--no-audio") == 0) {
            m4_cfg->backend = M4_AUDIO_DISABLED;
            opts->use_m4 = 0;
        } else if (strcmp(argv[i], "--mute") == 0) {
            m4_cfg->muted = 1;
        } else if (strcmp(argv[i], "--audio") == 0 && i + 1 < argc) {
            const char *amode = argv[++i];
            if (strcmp(amode, "auto") == 0) {
                m4_cfg->backend = M4_AUDIO_AUTO;
                if (opts->use_m3) opts->use_m4 = 1;
            } else if (strcmp(amode, "live") == 0) {
                m4_cfg->backend = M4_AUDIO_SDL2_LIVE;
                if (opts->use_m3) opts->use_m4 = 1;
            } else if (strcmp(amode, "dummy") == 0) {
                m4_cfg->backend = M4_AUDIO_SDL2_DUMMY;
                if (opts->use_m3) opts->use_m4 = 1;
            } else if (strcmp(amode, "none") == 0) {
                m4_cfg->backend = M4_AUDIO_DISABLED;
                opts->use_m4 = 0;
            } else {
                fprintf(stderr, "Unknown --audio mode: %s\n", amode);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--offscreen") == 0) {
            m3_cfg->backend = M3_BACKEND_MESA_SURFACELESS;
        } else if (strcmp(argv[i], "--sdl2") == 0) {
            m3_cfg->backend = M3_BACKEND_SDL2;
        } else if (strcmp(argv[i], "--fullscreen") == 0) {
            m3_cfg->fullscreen = 1;
        } else if (strcmp(argv[i], "--windowed") == 0) {
            m3_cfg->fullscreen = 0;
        } else if (strcmp(argv[i], "--gles2") == 0) {
            m3_cfg->gles_major = 2;
        } else if (strcmp(argv[i], "--gles3") == 0) {
            m3_cfg->gles_major = 3;
        } else if (strcmp(argv[i], "--no-vsync") == 0) {
            m3_cfg->vsync = 0;
        } else if (strcmp(argv[i], "--dump-frames") == 0 && i + 1 < argc) {
            m3_cfg->dump_frames_dir = argv[++i];
        } else if (strncmp(argv[i], "--dump-frames=", 14) == 0) {
            m3_cfg->dump_frames_dir = argv[i] + 14;
        } else if (strcmp(argv[i], "--apk") == 0 && i + 1 < argc) {
            cfg->apk_path = argv[++i];
        } else if (strcmp(argv[i], "--obb") == 0 && i + 1 < argc) {
            cfg->obb_path = argv[++i];
        } else if (strcmp(argv[i], "--assets-dir") == 0 && i + 1 < argc) {
            cfg->assets_dir = argv[++i];
        } else if (strcmp(argv[i], "--engine") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Missing value for --engine\n");
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            }
            const char *engine_id = argv[++i];
            const talos_engine_desc_t *engine = talos_engine_find(engine_id);
            if (!engine) {
                fprintf(stderr, "Unknown --engine id '%s'\n", engine_id);
                return TALOS_CLI_ERROR;
            }
            cfg->runtime_mode = engine->mode;
            opts->runtime_mode_explicit = 1;
        } else if (strcmp(argv[i], "--native-activity") == 0) {
            cfg->runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
            opts->runtime_mode_explicit = 1;
        } else if (strcmp(argv[i], "--cocos2dx") == 0) {
            cfg->runtime_mode = M2_RUNTIME_COCOS2DX;
            opts->runtime_mode_explicit = 1;
        } else if (strcmp(argv[i], "--data-dir") == 0 && i + 1 < argc) {
            cfg->data_dir = argv[++i];
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            const char *val = argv[++i];
            if (parse_int(val, 0, INT_MAX, &cfg->frames) != 0) {
                fprintf(stderr, "Invalid --frames value '%s' (expected non-negative integer)\n", val);
                return TALOS_CLI_ERROR;
            }
        } else if (strcmp(argv[i], "--dump-jni") == 0 && i + 1 < argc) {
            cfg->dump_jni_path = argv[++i];
        } else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            opts->config_path = argv[++i];
        } else if (strcmp(argv[i], "--generate-config") == 0 && i + 1 < argc) {
            opts->generate_config_path = argv[++i];
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            return TALOS_CLI_HELP;
        } else if (profile && profile->on_parse_arg) {
            int consumed = profile->on_parse_arg(argc, argv, i, profile->user_data);
            if (consumed > 0) {
                i += consumed - 1;
            } else if (consumed < 0) {
                return TALOS_CLI_ERROR;
            } else if (argv[i][0] == '-') {
                fprintf(stderr, "Unknown option: %s\n", argv[i]);
                opts->want_usage = 1;
                return TALOS_CLI_ERROR;
            } else {
                cfg->lib_dir = argv[i];
            }
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            opts->want_usage = 1;
            return TALOS_CLI_ERROR;
        } else {
            size_t len = strlen(argv[i]);
            if (len > 4 && (strcmp(argv[i] + len - 4, ".apk") == 0 ||
                            strcmp(argv[i] + len - 4, ".APK") == 0)) {
                opts->apk_path_positional = argv[i];
            } else if (len > 4 && (strcmp(argv[i] + len - 4, ".ini") == 0 ||
                                   strcmp(argv[i] + len - 4, ".INI") == 0)) {
                opts->ini_path_positional = argv[i];
            } else {
                cfg->lib_dir = argv[i];
                opts->input_is_libdir = 1;
            }
        }
    }

    return TALOS_CLI_OK;
}
