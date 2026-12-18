#include "loader/talos_cli.h"
#include "loader/talos_defaults.h"
#include "loader/talos_engine.h"
#include "helpers.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* Owns the argv strings for the duration of the current parse so that
 * pointers stored in talos_cli_options_t stay valid until the next call. */
static std::vector<std::string> g_arg_storage;
static std::vector<char *> g_argv_storage;

static talos_cli_status_t parse_args(talos_cli_options_t *opts,
                                     const talos_game_profile_t *profile,
                                     const std::vector<std::string> &args) {
    g_arg_storage = args;
    g_argv_storage.clear();
    g_argv_storage.push_back(const_cast<char *>("talos-loader"));
    for (std::string &a : g_arg_storage)
        g_argv_storage.push_back(&a[0]);
    return talos_cli_parse(opts, (int)g_argv_storage.size(), g_argv_storage.data(), profile);
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_defaults(void) {
    /* NULL opts must be a safe no-op; NULL opts in parse returns an error without touching argv. */
    talos_cli_options_init(nullptr, nullptr);
    TEST_CHECK(talos_cli_parse(nullptr, 0, nullptr, nullptr) == TALOS_CLI_ERROR);

    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);

    TEST_CHECK(opts.m2.data_dir && std::strcmp(opts.m2.data_dir, "./savedata") == 0);
    TEST_CHECK(opts.m2.frames == 5);
    TEST_CHECK(opts.m2.device_profile == &opts.device);
    TEST_CHECK(opts.use_m2 == 0 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.disable_input == 0 && opts.force_m1_only == 0 && opts.input_is_libdir == 0);
    TEST_CHECK(opts.cli_lib_count == 0);
    TEST_CHECK(opts.config_path == nullptr && opts.generate_config_path == nullptr);
    TEST_CHECK(opts.apk_path_positional == nullptr && opts.ini_path_positional == nullptr);

    TEST_CHECK(opts.m3.width == TALOS_DEFAULT_WIDTH && opts.m3.height == TALOS_DEFAULT_HEIGHT);
    TEST_CHECK(opts.m3.gles_major == 3);
    TEST_CHECK(opts.m3.vsync == 1 && opts.m3.fullscreen == -1);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_AUTO);
    TEST_CHECK(opts.m3.window_title && std::strcmp(opts.m3.window_title, "Talos") == 0);

    TEST_CHECK(opts.m4.backend == M4_AUDIO_AUTO);
    TEST_CHECK(opts.m4.sample_rate_hz == TALOS_DEFAULT_SAMPLE_RATE);
    TEST_CHECK(opts.m4.channels == TALOS_DEFAULT_CHANNELS);
    TEST_CHECK(opts.m4.buffer_frames == TALOS_DEFAULT_BUFFER_FRAMES);
    TEST_CHECK(opts.m4.muted == 0);

    TEST_CHECK(opts.m5.width == TALOS_DEFAULT_WIDTH && opts.m5.height == TALOS_DEFAULT_HEIGHT);
    TEST_CHECK(std::fabs(opts.m5.stick_deadzone - 0.08f) < 1e-6f);
    TEST_CHECK(opts.m5.enable_sdl == 1 && opts.m5.virtual_gamepad == 1);
    TEST_CHECK(opts.m5.gamepad_name && std::strcmp(opts.m5.gamepad_name, "Generic Gamepad") == 0);
    TEST_CHECK(opts.m5.right_stick_mode == M5_RSTICK_Z_RZ);

    /* Empty argv keeps defaults and reports OK. */
    TEST_CHECK(parse_args(&opts, nullptr, {}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 0 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.m3.width == TALOS_DEFAULT_WIDTH && opts.m3.height == TALOS_DEFAULT_HEIGHT);

    std::printf("[PASS] test_defaults\n");
}

static int g_extra_calls = 0;
static const char *g_extra_value = nullptr;

static int profile_parse_arg(int argc, char **argv, int index, void *user_data) {
    (void)user_data;
    g_extra_calls++;
    if (std::strcmp(argv[index], "--extra") == 0) {
        if (index + 1 >= argc) return -1;
        g_extra_value = argv[index + 1];
        return 2;
    }
    if (std::strcmp(argv[index], "--extra-bad") == 0) return -1;
    return 0;
}

static void test_profile_defaults_and_hooks(void) {
    m2_device_profile_t dev;
    std::memset(&dev, 0, sizeof(dev));
    dev.model = "TestModel";
    dev.sdk_int = 33;

    talos_game_profile_t profile;
    std::memset(&profile, 0, sizeof(profile));
    profile.app_name = "MyGame";
    profile.package_name = "com.test.game";
    profile.activity_class = "com/test/Act";
    profile.version_code = 7;
    profile.version_name = "7.0";
    profile.default_width = 1024;
    profile.default_height = 768;
    profile.default_dpi = 240;
    profile.default_gles_major = 2;
    profile.gamepad_name = "Test Pad";
    profile.right_stick_mode = M5_RSTICK_RX_RY;
    profile.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
    profile.device_profile = &dev;
    profile.on_parse_arg = profile_parse_arg;

    talos_cli_options_t opts;
    talos_cli_options_init(&opts, &profile);
    TEST_CHECK(opts.m2.package_name && std::strcmp(opts.m2.package_name, "com.test.game") == 0);
    TEST_CHECK(opts.m2.activity_class && std::strcmp(opts.m2.activity_class, "com/test/Act") == 0);
    TEST_CHECK(opts.m2.version_code == 7);
    TEST_CHECK(opts.m2.version_name && std::strcmp(opts.m2.version_name, "7.0") == 0);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
    TEST_CHECK(opts.m2.display_width == 1024 && opts.m2.display_height == 768 && opts.m2.display_dpi == 240);
    TEST_CHECK(opts.m2.device_profile == &opts.device);
    TEST_CHECK(opts.device.model && std::strcmp(opts.device.model, "TestModel") == 0 && opts.device.sdk_int == 33);
    TEST_CHECK(opts.m3.width == 1024 && opts.m3.height == 768);
    TEST_CHECK(opts.m3.gles_major == 2);
    TEST_CHECK(opts.m3.window_title && std::strcmp(opts.m3.window_title, "MyGame") == 0);
    TEST_CHECK(opts.m5.width == 1024 && opts.m5.height == 768);
    TEST_CHECK(opts.m5.gamepad_name && std::strcmp(opts.m5.gamepad_name, "Test Pad") == 0);
    TEST_CHECK(opts.m5.right_stick_mode == M5_RSTICK_RX_RY);

    /* consumed > 0: loop advances past the profile-owned argument pair. */
    g_extra_calls = 0;
    g_extra_value = nullptr;
    TEST_CHECK(parse_args(&opts, &profile, {"--extra", "payload", "--frames", "3"}) == TALOS_CLI_OK);
    TEST_CHECK(g_extra_calls == 1);
    TEST_CHECK(g_extra_value && std::strcmp(g_extra_value, "payload") == 0);
    TEST_CHECK(opts.m2.frames == 3);

    /* consumed == 0 on a non-flag positional: lib_dir (profile path never sets input_is_libdir). */
    g_extra_calls = 0;
    TEST_CHECK(parse_args(&opts, &profile, {"/tmp/some-libdir"}) == TALOS_CLI_OK);
    TEST_CHECK(g_extra_calls == 1);
    TEST_CHECK(opts.m2.lib_dir && std::strcmp(opts.m2.lib_dir, "/tmp/some-libdir") == 0);
    TEST_CHECK(opts.input_is_libdir == 0);

    /* consumed == 0 on a flag: unknown option, usage requested. */
    talos_cli_status_t st = TALOS_CLI_OK;
    std::string err = capture_stderr([&] {
        g_extra_calls = 0;
        st = parse_args(&opts, &profile, {"--nope"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(g_extra_calls == 1);
    TEST_CHECK(err.find("Unknown option: --nope") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);

    /* consumed < 0: error propagates silently. */
    err = capture_stderr([&] {
        g_extra_calls = 0;
        st = parse_args(&opts, &profile, {"--extra-bad"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(g_extra_calls == 1);
    TEST_CHECK(err.empty());

    std::printf("[PASS] test_profile_defaults_and_hooks\n");
}

static void test_mode_transitions(void) {
    talos_cli_options_t opts;

    /* --m2 alone: only M2. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);

    /* --m3 / --m4 / --m5 each enable M2/M3/M4/M5. */
    for (const char *flag : {"--m3", "--m4", "--m5"}) {
        talos_cli_options_init(&opts, nullptr);
        TEST_CHECK(parse_args(&opts, nullptr, {flag}) == TALOS_CLI_OK);
        TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 1 && opts.use_m5 == 1);
    }

    /* Order-sensitive: --m2 after --m3 clears M3/M4/M5. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--m2"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);

    /* --m2 then --m3 re-enables all. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2", "--m3"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 1 && opts.use_m5 == 1);

    /* --m1-only clears all and sets the force flag. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--m1-only"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 0 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.force_m1_only == 1);

    /* --no-input before --m3 keeps M5 off; after --m3 turns it off. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--no-input", "--m3"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 1 && opts.use_m5 == 0);
    TEST_CHECK(opts.disable_input == 1);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--no-input"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m3 == 1 && opts.use_m5 == 0);

    /* --no-audio disables M4; later --m3 does not re-enable it. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--no-audio", "--m3"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m3 == 1 && opts.use_m4 == 0 && opts.m4.backend == M4_AUDIO_DISABLED);

    /* --audio live after --no-audio re-enables M4 because M3 is on. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--no-audio", "--audio", "live"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m4.backend == M4_AUDIO_SDL2_LIVE && opts.use_m4 == 1);

    /* --audio none disables M4. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--audio", "none"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m4.backend == M4_AUDIO_DISABLED && opts.use_m4 == 0);

    /* --m2-frames= sets only M2 and frames. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--m2-frames=2"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.m2.frames == 2);

    /* --m3-frames= enables M2/M3/M4/M5 and sets frames. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3-frames=4"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 1 && opts.use_m5 == 1);
    TEST_CHECK(opts.m2.frames == 4);

    /* --mute sets only the muted flag. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--mute"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m4.muted == 1);

    /* --cocos2dx selects Cocos2d-x runtime mode; last mode flag wins. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(opts.runtime_mode_explicit == 0);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--native-activity", "--cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx", "--native-activity"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    std::printf("[PASS] test_mode_transitions\n");
}

static void test_engine_flag(void) {
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(opts.runtime_mode_explicit == 0);
    TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "cocos2dx"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "native_activity"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    /* Last engine/mode flag wins. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cocos2dx", "--engine", "unity"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_UNITY);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "sdl"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_SDL);
    TEST_CHECK(opts.runtime_mode_explicit == 1);

    /* Unknown id is rejected with a diagnostic; missing value reports "Missing value for --engine". */
    talos_cli_options_init(&opts, nullptr);
    std::string err = capture_stderr([&] {
        TEST_CHECK(parse_args(&opts, nullptr, {"--engine", "bogus"}) == TALOS_CLI_ERROR);
    });
    TEST_CHECK(err.find("Unknown --engine id 'bogus'") != std::string::npos);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_UNITY);

    talos_cli_options_init(&opts, nullptr);
    err = capture_stderr([&] {
        TEST_CHECK(parse_args(&opts, nullptr, {"--engine"}) == TALOS_CLI_ERROR);
    });
    TEST_CHECK(err.find("Missing value for --engine") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);

    std::printf("[PASS] test_engine_flag\n");
}

static void test_value_flags(void) {
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr,
                          {"--width", "800", "--height", "600", "--dpi", "240",
                           "--frames", "9", "--title", "Window", "--package", "com.x.y",
                           "--activity", "com/x/Y", "--device-model", "Model",
                           "--device-mfr", "Mfr", "--device-hw", "Hw",
                           "--gamepad-name", "Pad", "--data-dir", "/tmp/data",
                           "--apk", "/tmp/game.apk", "--obb", "/tmp/main.obb",
                           "--assets-dir", "/tmp/assets", "--controller-db", "/tmp/db.txt",
                           "--dump-jni", "/tmp/jni.txt", "--config", "/tmp/t.ini",
                           "--generate-config", "/tmp/gen.ini",
                           "--native-activity", "--mute",
                           "--offscreen", "--fullscreen", "--gles2", "--no-vsync",
                           "--dump-frames=/tmp/frames"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m3.width == 800 && opts.m3.height == 600);
    TEST_CHECK(opts.m2.display_dpi == 240);
    TEST_CHECK(opts.m2.frames == 9);
    TEST_CHECK(opts.m3.window_title && std::strcmp(opts.m3.window_title, "Window") == 0);
    TEST_CHECK(opts.m2.package_name && std::strcmp(opts.m2.package_name, "com.x.y") == 0);
    TEST_CHECK(opts.m2.activity_class && std::strcmp(opts.m2.activity_class, "com/x/Y") == 0);
    TEST_CHECK(opts.device.model && std::strcmp(opts.device.model, "Model") == 0);
    TEST_CHECK(opts.device.manufacturer && std::strcmp(opts.device.manufacturer, "Mfr") == 0);
    TEST_CHECK(opts.device.hardware && std::strcmp(opts.device.hardware, "Hw") == 0);
    TEST_CHECK(opts.m5.gamepad_name && std::strcmp(opts.m5.gamepad_name, "Pad") == 0);
    TEST_CHECK(opts.m2.data_dir && std::strcmp(opts.m2.data_dir, "/tmp/data") == 0);
    TEST_CHECK(opts.m2.apk_path && std::strcmp(opts.m2.apk_path, "/tmp/game.apk") == 0);
    TEST_CHECK(opts.m2.obb_path && std::strcmp(opts.m2.obb_path, "/tmp/main.obb") == 0);
    TEST_CHECK(opts.m2.assets_dir && std::strcmp(opts.m2.assets_dir, "/tmp/assets") == 0);
    TEST_CHECK(opts.m5.controller_db_path && std::strcmp(opts.m5.controller_db_path, "/tmp/db.txt") == 0);
    TEST_CHECK(opts.m2.dump_jni_path && std::strcmp(opts.m2.dump_jni_path, "/tmp/jni.txt") == 0);
    TEST_CHECK(opts.config_path && std::strcmp(opts.config_path, "/tmp/t.ini") == 0);
    TEST_CHECK(opts.generate_config_path && std::strcmp(opts.generate_config_path, "/tmp/gen.ini") == 0);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
    TEST_CHECK(opts.m4.muted == 1);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_MESA_SURFACELESS);
    TEST_CHECK(opts.m3.fullscreen == 1);
    TEST_CHECK(opts.m3.gles_major == 2);
    TEST_CHECK(opts.m3.vsync == 0);
    TEST_CHECK(opts.m3.dump_frames_dir && std::strcmp(opts.m3.dump_frames_dir, "/tmp/frames") == 0);

    /* Separate-argument --dump-frames and the override flags. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr,
                          {"--dump-frames", "/tmp/out", "--sdl2", "--windowed",
                           "--gles3", "--rstick", "rx_ry", "--deadzone", "0.25",
                           "--audio", "dummy"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m3.dump_frames_dir && std::strcmp(opts.m3.dump_frames_dir, "/tmp/out") == 0);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_SDL2);
    TEST_CHECK(opts.m3.fullscreen == 0);
    TEST_CHECK(opts.m3.gles_major == 3);
    TEST_CHECK(opts.m5.right_stick_mode == M5_RSTICK_RX_RY);
    TEST_CHECK(std::fabs(opts.m5.stick_deadzone - 0.25f) < 1e-6f);
    TEST_CHECK(opts.m4.backend == M4_AUDIO_SDL2_DUMMY);

    /* --rstick z_rz restores default; deadzone bounds [0.0, 0.5] are inclusive. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--rstick", "z_rz", "--deadzone", "0.5"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m5.right_stick_mode == M5_RSTICK_Z_RZ);
    TEST_CHECK(std::fabs(opts.m5.stick_deadzone - 0.5f) < 1e-6f);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--deadzone", "0.0"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m5.stick_deadzone == 0.0f);

    /* All --audio modes. */
    struct { const char *mode; m4_audio_backend_t backend; } modes[] = {
        {"auto", M4_AUDIO_AUTO},
        {"live", M4_AUDIO_SDL2_LIVE},
        {"dummy", M4_AUDIO_SDL2_DUMMY},
    };
    for (const auto &m : modes) {
        talos_cli_options_init(&opts, nullptr);
        TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--audio", m.mode}) == TALOS_CLI_OK);
        TEST_CHECK(opts.m4.backend == m.backend && opts.use_m4 == 1);
    }

    std::printf("[PASS] test_value_flags\n");
}

static void test_lib_flags(void) {
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);

    TEST_CHECK(parse_args(&opts, nullptr,
                          {"--lib", "libextra.so", "--lib", "libcustom.so"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.cli_lib_count == 2);
    TEST_CHECK(opts.cli_libs[0] && std::strcmp(opts.cli_libs[0], "libextra.so") == 0);
    TEST_CHECK(opts.cli_libs[1] && std::strcmp(opts.cli_libs[1], "libcustom.so") == 0);

    /* Fill to TALOS_MAX_MODULES. */
    talos_cli_options_init(&opts, nullptr);
    std::vector<std::string> max_args;
    std::vector<std::string> names;
    names.reserve(TALOS_MAX_MODULES);
    for (int i = 0; i < TALOS_MAX_MODULES; i++) {
        names.push_back("libm" + std::to_string(i) + ".so");
        max_args.push_back("--lib");
        max_args.push_back(names.back());
    }
    TEST_CHECK(parse_args(&opts, nullptr, max_args) == TALOS_CLI_OK);
    TEST_CHECK(opts.cli_lib_count == (size_t)TALOS_MAX_MODULES);
    for (int i = 0; i < TALOS_MAX_MODULES; i++)
        TEST_CHECK(opts.cli_libs[i] && std::strcmp(opts.cli_libs[i], names[i].c_str()) == 0);

    /* One more --lib overflows. */
    max_args.push_back("--lib");
    max_args.push_back("liboverflow.so");
    talos_cli_status_t st = TALOS_CLI_OK;
    std::string err = capture_stderr([&] {
        st = parse_args(&opts, nullptr, max_args);
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    std::string expected_err = "Too many --lib arguments (max " +
                               std::to_string(TALOS_MAX_MODULES) + ")";
    TEST_CHECK(err.find(expected_err) != std::string::npos);
    TEST_CHECK(opts.cli_lib_count == (size_t)TALOS_MAX_MODULES);
    TEST_CHECK(opts.want_usage == 0);

    std::printf("[PASS] test_lib_flags\n");
}

static void test_positionals(void) {
    talos_cli_options_t opts;

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"game.apk"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.apk_path_positional && std::strcmp(opts.apk_path_positional, "game.apk") == 0);
    TEST_CHECK(opts.ini_path_positional == nullptr);
    TEST_CHECK(opts.m2.lib_dir == nullptr && opts.input_is_libdir == 0);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"game.ini"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.ini_path_positional && std::strcmp(opts.ini_path_positional, "game.ini") == 0);
    TEST_CHECK(opts.apk_path_positional == nullptr);
    TEST_CHECK(opts.m2.lib_dir == nullptr && opts.input_is_libdir == 0);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"GAME.APK", "CFG.INI"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.apk_path_positional && std::strcmp(opts.apk_path_positional, "GAME.APK") == 0);
    TEST_CHECK(opts.ini_path_positional && std::strcmp(opts.ini_path_positional, "CFG.INI") == 0);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"/path/to/libs"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.lib_dir && std::strcmp(opts.m2.lib_dir, "/path/to/libs") == 0);
    TEST_CHECK(opts.input_is_libdir == 1);
    TEST_CHECK(opts.apk_path_positional == nullptr && opts.ini_path_positional == nullptr);

    /* --apk sets the option directly; the last positional wins. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--apk", "explicit.apk", "a.apk", "b.apk"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.apk_path && std::strcmp(opts.m2.apk_path, "explicit.apk") == 0);
    TEST_CHECK(opts.apk_path_positional && std::strcmp(opts.apk_path_positional, "b.apk") == 0);

    std::printf("[PASS] test_positionals\n");
}

static void test_invalid_values(void) {
    talos_cli_options_t opts;
    talos_cli_status_t st = TALOS_CLI_OK;

    talos_cli_options_init(&opts, nullptr);
    std::string err = capture_stderr([&] {
        st = parse_args(&opts, nullptr, {"--rstick", "bogus"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(err.find("Unknown --rstick mode 'bogus' (expected z_rz or rx_ry)") != std::string::npos);
    TEST_CHECK(opts.want_usage == 0);

    talos_cli_options_init(&opts, nullptr);
    err = capture_stderr([&] {
        st = parse_args(&opts, nullptr, {"--audio", "bogus"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(err.find("Unknown --audio mode: bogus") != std::string::npos);
    TEST_CHECK(opts.want_usage == 0);

    for (const char *bad : {"0.51", "-0.1", "abc", "0.2x"}) {
        talos_cli_options_init(&opts, nullptr);
        std::string dz_err = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {"--deadzone", bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(dz_err.find("Invalid --deadzone value") != std::string::npos);
        TEST_CHECK(opts.want_usage == 0);
    }

    /* Garbage or out-of-range numeric values are rejected without mutating state. */
    for (const char *bad : {"abc", "7x", "", "-1", "+5", " 5", "-0", "99999999999999999999"}) {
        talos_cli_options_init(&opts, nullptr);
        std::string num_err = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {"--frames", bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(num_err.find("Invalid --frames value") != std::string::npos);
        TEST_CHECK(opts.want_usage == 0);
        TEST_CHECK(opts.m2.frames == 5);
    }

    struct { const char *flag; const char *diagnostic; } dim_flags[] = {
        {"--width", "Invalid --width value"},
        {"--height", "Invalid --height value"},
        {"--dpi", "Invalid --dpi value"},
    };
    for (const auto &df : dim_flags) {
        for (const char *bad : {"abc", "0", "-5", "12px", "99999999999999999999"}) {
            talos_cli_options_init(&opts, nullptr);
            int width0 = opts.m3.width, height0 = opts.m3.height, dpi0 = opts.m2.display_dpi;
            std::string dim_err = capture_stderr([&] {
                st = parse_args(&opts, nullptr, {df.flag, bad});
            });
            TEST_CHECK(st == TALOS_CLI_ERROR);
            TEST_CHECK(dim_err.find(df.diagnostic) != std::string::npos);
            TEST_CHECK(opts.want_usage == 0);
            TEST_CHECK(opts.m3.width == width0 && opts.m3.height == height0 &&
                       opts.m2.display_dpi == dpi0);
        }
    }

    for (const char *bad : {"", "abc", "-1", "3z", "99999999999999999999"}) {
        talos_cli_options_init(&opts, nullptr);
        std::string eq_err = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {std::string("--m2-frames=") + bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(eq_err.find("Invalid --m2-frames value") != std::string::npos);
        TEST_CHECK(opts.use_m2 == 0 && opts.m2.frames == 5);
        TEST_CHECK(opts.want_usage == 0);
    }

    for (const char *bad : {"", "abc", "-1", "3z", "99999999999999999999"}) {
        talos_cli_options_init(&opts, nullptr);
        std::string eq_err = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {std::string("--m3-frames=") + bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(eq_err.find("Invalid --m3-frames value") != std::string::npos);
        TEST_CHECK(opts.use_m3 == 0 && opts.m2.frames == 5);
        TEST_CHECK(opts.want_usage == 0);
    }

    /* Boundary values stay valid: --frames 0 (continuous), --width 1. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--frames", "0", "--width", "1"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.m2.frames == 0 && opts.m3.width == 1);

    /* Unknown flag prints diagnostic and asks the caller to print usage. */
    talos_cli_options_init(&opts, nullptr);
    err = capture_stderr([&] {
        st = parse_args(&opts, nullptr, {"--definitely-not-a-flag"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(err.find("Unknown option: --definitely-not-a-flag") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);

    /* Missing value: trailing --width behaves like an unknown option. */
    talos_cli_options_init(&opts, nullptr);
    err = capture_stderr([&] {
        st = parse_args(&opts, nullptr, {"--width"});
    });
    TEST_CHECK(st == TALOS_CLI_ERROR);
    TEST_CHECK(err.find("Unknown option: --width") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);

    std::printf("[PASS] test_invalid_values\n");
}

static void test_help(void) {
    talos_cli_options_t opts;
    talos_cli_status_t st_h = TALOS_CLI_OK, st_help = TALOS_CLI_OK, st_m1help = TALOS_CLI_OK;
    std::string err = capture_stderr([&] {
        talos_cli_options_init(&opts, nullptr);
        st_h = parse_args(&opts, nullptr, {"-h"});
        talos_cli_options_init(&opts, nullptr);
        st_help = parse_args(&opts, nullptr, {"--help"});
        talos_cli_options_init(&opts, nullptr);
        st_m1help = parse_args(&opts, nullptr, {"--m1-only", "--help"});
    });
    TEST_CHECK(st_h == TALOS_CLI_HELP);
    TEST_CHECK(st_help == TALOS_CLI_HELP);
    TEST_CHECK(st_m1help == TALOS_CLI_HELP);
    /* The parser never prints help text itself; the caller does. */
    TEST_CHECK(err.empty());
    std::printf("[PASS] test_help\n");
}

static void test_help_lists_engine_ids(void) {
    int rc = -1;
    std::string err = capture_stderr([&] {
        char a0[] = "talos-loader";
        char a1[] = "--help";
        char *argv[] = {a0, a1, nullptr};
        rc = talos_run_cli(2, argv, nullptr);
    });
    TEST_CHECK(rc == 0);
    TEST_CHECK(err.find("Headless M2 JNI runtime boot check (selected engine)") != std::string::npos);

    size_t pos = err.find("--engine <id>");
    TEST_CHECK(pos != std::string::npos);
    size_t eol = err.find('\n', pos);
    TEST_CHECK(eol != std::string::npos);
    std::string engine_line = err.substr(pos, eol - pos);
    for (size_t i = 0; i < talos_engine_count(); i++) {
        const talos_engine_desc_t *e = talos_engine_at(i);
        TEST_CHECK(e && e->id);
        TEST_CHECK(engine_line.find(e->id) != std::string::npos);
    }
    std::printf("[PASS] test_help_lists_engine_ids\n");
}

static void test_control_flags(void) {
    talos_cli_options_t opts;

    /* Defaults: no control overrides recorded, sentinels not zero-valued enums. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(opts.cursor_hotkey_set == 0);
    TEST_CHECK(opts.cursor_hotkey_btn == M5_BTN_NONE);
    TEST_CHECK(opts.cursor_hotkey_chord_btn == M5_BTN_NONE);
    TEST_CHECK(opts.accel_stick_set == 0);
    TEST_CHECK(opts.accel_stick == TALOS_ACCEL_STICK_NONE);

    /* Single-button and chord hotkeys are accepted and stored parsed. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cursor-hotkey", "l3"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.cursor_hotkey_set == 1);
    TEST_CHECK(opts.cursor_hotkey_btn == M5_BTN_L3);
    TEST_CHECK(opts.cursor_hotkey_chord_btn == M5_BTN_NONE);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--cursor-hotkey", "select+x"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.cursor_hotkey_set == 1);
    TEST_CHECK(opts.cursor_hotkey_btn == M5_BTN_SELECT);
    TEST_CHECK(opts.cursor_hotkey_chord_btn == M5_BTN_X);

    /* Repeated flag: last one wins and clears the previous chord. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr,
                          {"--cursor-hotkey", "select+x", "--cursor-hotkey", "start"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.cursor_hotkey_btn == M5_BTN_START);
    TEST_CHECK(opts.cursor_hotkey_chord_btn == M5_BTN_NONE);

    /* Invalid hotkey specs are rejected with a diagnostic and a usage request,
     * leaving the parsed state untouched. */
    for (const char *bad : {"banana", "a+", "+a", "a+b+c", "a+a", ""}) {
        talos_cli_options_init(&opts, nullptr);
        talos_cli_status_t st = TALOS_CLI_OK;
        std::string aerr = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {"--cursor-hotkey", bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(aerr.find("Invalid --cursor-hotkey") != std::string::npos);
        TEST_CHECK(opts.want_usage == 1);
        TEST_CHECK(opts.cursor_hotkey_set == 0);
        TEST_CHECK(opts.cursor_hotkey_btn == M5_BTN_NONE);
        TEST_CHECK(opts.cursor_hotkey_chord_btn == M5_BTN_NONE);
    }

    /* Missing value is rejected like --engine. */
    talos_cli_options_init(&opts, nullptr);
    std::string err = capture_stderr([&] {
        TEST_CHECK(parse_args(&opts, nullptr, {"--cursor-hotkey"}) == TALOS_CLI_ERROR);
    });
    TEST_CHECK(err.find("Missing value for --cursor-hotkey") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);
    TEST_CHECK(opts.cursor_hotkey_set == 0);

    /* --accel-stick left|right|none. */
    struct { const char *arg; talos_accel_stick_t expected; } modes[] = {
        {"left", TALOS_ACCEL_STICK_LEFT},
        {"right", TALOS_ACCEL_STICK_RIGHT},
        {"none", TALOS_ACCEL_STICK_NONE},
    };
    for (const auto &m : modes) {
        talos_cli_options_init(&opts, nullptr);
        TEST_CHECK(parse_args(&opts, nullptr, {"--accel-stick", m.arg}) == TALOS_CLI_OK);
        TEST_CHECK(opts.accel_stick_set == 1);
        TEST_CHECK(opts.accel_stick == m.expected);
    }

    /* Invalid accel-stick values are rejected with usage; state stays untouched. */
    for (const char *bad : {"up", "dpad", "bogus", ""}) {
        talos_cli_options_init(&opts, nullptr);
        talos_cli_status_t st = TALOS_CLI_OK;
        std::string aerr = capture_stderr([&] {
            st = parse_args(&opts, nullptr, {"--accel-stick", bad});
        });
        TEST_CHECK(st == TALOS_CLI_ERROR);
        TEST_CHECK(aerr.find("Invalid --accel-stick") != std::string::npos);
        TEST_CHECK(opts.want_usage == 1);
        TEST_CHECK(opts.accel_stick_set == 0);
        TEST_CHECK(opts.accel_stick == TALOS_ACCEL_STICK_NONE);
    }

    talos_cli_options_init(&opts, nullptr);
    err = capture_stderr([&] {
        TEST_CHECK(parse_args(&opts, nullptr, {"--accel-stick"}) == TALOS_CLI_ERROR);
    });
    TEST_CHECK(err.find("Missing value for --accel-stick") != std::string::npos);
    TEST_CHECK(opts.want_usage == 1);
    TEST_CHECK(opts.accel_stick_set == 0);

    /* Both flags combine with regular options in one invocation. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr,
                          {"--cursor-hotkey", "l3", "--accel-stick", "right", "--frames", "7"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.cursor_hotkey_set == 1 && opts.cursor_hotkey_btn == M5_BTN_L3);
    TEST_CHECK(opts.accel_stick_set == 1 && opts.accel_stick == TALOS_ACCEL_STICK_RIGHT);
    TEST_CHECK(opts.m2.frames == 7);
    TEST_CHECK(opts.want_usage == 0);

    std::printf("[PASS] test_control_flags\n");
}

static void test_usage_lists_control_flags(void) {
    int rc = -1;
    std::string err = capture_stderr([&] {
        char a0[] = "talos-loader";
        char a1[] = "--help";
        char *argv[] = {a0, a1, nullptr};
        rc = talos_run_cli(2, argv, nullptr);
    });
    TEST_CHECK(rc == 0);
    TEST_CHECK(err.find("--cursor-hotkey") != std::string::npos);
    TEST_CHECK(err.find("--accel-stick") != std::string::npos);
    std::printf("[PASS] test_usage_lists_control_flags\n");
}

static void test_m2_gl_flag(void) {
    talos_cli_options_t opts;

    /* --m2-gl alone: M2 + M3 only, M4/M5 off, backend left to the graphics flags. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2-gl"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_AUTO);

    /* --m2 alone stays stub-only. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);

    /* --offscreen / --sdl2 select the M3 backend; --m2-gl never overwrites it. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2-gl", "--offscreen"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_MESA_SURFACELESS);

    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--sdl2", "--m2-gl"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 0 && opts.use_m5 == 0);
    TEST_CHECK(opts.m3.backend == M3_BACKEND_SDL2);

    /* Order-sensitive: a later --m2 resets to stub-only M2. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2-gl", "--m2"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 0 && opts.use_m4 == 0 && opts.use_m5 == 0);

    /* --m2-gl after --m3 clears M4/M5 while keeping M3. */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m3", "--m2-gl"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 0 && opts.use_m5 == 0);

    /* A later --m3 restores the full runtime (order-sensitive). */
    talos_cli_options_init(&opts, nullptr);
    TEST_CHECK(parse_args(&opts, nullptr, {"--m2-gl", "--m3"}) == TALOS_CLI_OK);
    TEST_CHECK(opts.use_m2 == 1 && opts.use_m3 == 1 && opts.use_m4 == 1 && opts.use_m5 == 1);

    /* Usage lists --m2-gl with its description. */
    int rc = -1;
    std::string err = capture_stderr([&] {
        char a0[] = "talos-loader";
        char a1[] = "--help";
        char *argv[] = {a0, a1, nullptr};
        rc = talos_run_cli(2, argv, nullptr);
    });
    TEST_CHECK(rc == 0);
    TEST_CHECK(err.find("--m2-gl") != std::string::npos);
    TEST_CHECK(err.find("M2 JNI boot on the real M3 EGL/GLES backend (no audio/input)") !=
               std::string::npos);

    std::printf("[PASS] test_m2_gl_flag\n");
}

int main(void) {
    test_defaults();
    test_profile_defaults_and_hooks();
    test_mode_transitions();
    test_engine_flag();
    test_value_flags();
    test_lib_flags();
    test_positionals();
    test_invalid_values();
    test_help();
    test_help_lists_engine_ids();
    test_control_flags();
    test_usage_lists_control_flags();
    test_m2_gl_flag();
    std::printf("[PASS] test_cli: all 13 tests passed\n");
    return 0;
}
