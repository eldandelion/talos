#include "loader/talos_app.h"
#include "loader/talos_cli.h"
#include "loader/talos_defaults.h"
#include "loader/talos_engine.h"
#include "loader/talos_runtime_internal.h"

#include <stdio.h>

static void format_engine_ids(char *buf, size_t cap) {
    if (cap == 0) return;
    size_t off = 0;
    buf[0] = '\0';
    for (size_t i = 0; i < talos_engine_count(); i++) {
        const talos_engine_desc_t *e = talos_engine_at(i);
        if (!e || !e->id) continue;
        int n = snprintf(buf + off, cap - off, "%s%s", off ? ", " : "", e->id);
        if (n < 0 || (size_t)n >= cap - off) {
            if (off >= 2) off -= 2;
            buf[off] = '\0';
            break;
        }
        off += (size_t)n;
    }
}

static void print_usage(const char *prog, const talos_game_profile_t *profile) {
    const char *title = (profile && profile->app_name) ? profile->app_name : "Talos";
    char engine_ids[128];
    format_engine_ids(engine_ids, sizeof(engine_ids));
    fprintf(stderr,
            "%s (Talos Android-to-ARM-Linux translation layer)\n"
            "Usage:\n"
            "  %s [options] <game.apk | game.ini | dir-containing-armeabi-v7a-so-files>\n"
            "\n"
            "Modes:\n"
            "  (default)             game.apk/game.ini: auto-configures and runs the full M5\n"
            "                        graphics/audio/input runtime; .so dir: M1 load check\n"
            "  --m1-only             Force M1 verification only\n"
            "  --m2                  Headless M2 JNI runtime boot check (selected engine)\n"
            "  --m2-gl               M2 JNI boot on the real M3 EGL/GLES backend (no audio/input)\n"
            "  --m3 | --m4 | --m5    Full graphics/audio/input runtime\n"
            "\n"
            "APK / Config:\n"
            "  --config <talos.ini>  Load INI config file (game.apk also auto-loads a\n"
            "                        sidecar <game>.ini or talos.ini next to the APK)\n"
            "  --generate-config <p> Trace unimplemented JNI probes and write a starter INI\n"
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
            "  --cursor-hotkey <spec> Virtual cursor toggle hotkey (btn or btn+btn, e.g. l3, select+x)\n"
            "  --accel-stick left|right|none\n"
            "                        Stick driving synthetic accelerometer tilt (default none)\n"
            "\n"
            "App / Android Identity:\n"
            "  --lib <so-name>       Add library to load (repeatable, overrides default list)\n"
            "  --apk <apk>           Path to APK archive (manifest fills package/activity/\n"
            "                        engine; native libs are cached in <data-dir>/lib_cache)\n"
            "  --obb <obb>           Path to main OBB archive (auto-discovered if omitted)\n"
            "  --assets-dir <dir>    Extracted APK assets/ directory\n"
            "  --native-activity     Boot via ANativeActivity_onCreate instead of UnityPlayer\n"
            "  --cocos2dx            Boot via Cocos2d-x Java/JNI bridge instead of UnityPlayer\n"
            "  --engine <id>         Select engine by id (%s)\n"
            "  --data-dir <dir>      Writable save/cache root (default ./savedata)\n"
            "  --package <name>      Android package name\n"
            "  --activity <class>    Launch Activity class name\n"
            "  --device-model <str>  Android Build.MODEL\n"
            "  --device-mfr <str>    Android Build.MANUFACTURER\n"
            "  --device-hw <str>     Android Build.HARDWARE\n"
            "  --frames <N>          Frames to run (0 = continuous; APK/INI default 0)\n"
            "  --dump-jni <path>     Dump jnivm class table (requires JNIVM_ENABLE_DEBUG)\n",
            title, prog,
            (profile && profile->default_width > 0) ? profile->default_width : TALOS_DEFAULT_WIDTH,
            (profile && profile->default_height > 0) ? profile->default_height : TALOS_DEFAULT_HEIGHT,
            (profile && profile->default_dpi > 0) ? profile->default_dpi : TALOS_DEFAULT_DPI,
            engine_ids);
    if (profile && profile->print_extra_usage) {
        profile->print_extra_usage(stderr, prog, profile->user_data);
    }
}

int talos_run_cli(int argc, char **argv, const talos_game_profile_t *profile) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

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

    talos_runtime_ctx_t ctx;
    if (talos_runtime_prepare(&ctx, &opts, profile) != 0) {
        if (ctx.want_usage) print_usage(argv[0], profile);
        talos_runtime_shutdown(&ctx);
        return 1;
    }

    int rc = talos_runtime_init(&ctx);
    if (rc == 0) rc = talos_runtime_run(&ctx);
    talos_runtime_shutdown(&ctx);
    fflush(stdout);
    fflush(stderr);
    return rc;
}
