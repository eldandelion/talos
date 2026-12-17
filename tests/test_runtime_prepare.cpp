#include "loader/talos_runtime_internal.h"
#include "test_util.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <unistd.h>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static void write_file(const std::string &path, const std::string &data) {
    FILE *f = std::fopen(path.c_str(), "wb");
    TEST_CHECK(f != nullptr);
    if (!data.empty())
        TEST_CHECK(std::fwrite(data.data(), 1, data.size(), f) == data.size());
    TEST_CHECK(std::fclose(f) == 0);
}

static bool path_equals(const char *actual, const std::string &expected) {
    return actual != nullptr && expected == actual;
}

static std::string capture_stderr(const std::function<void()> &fn) {
    char tpl[] = "/tmp/talos_rt_prep_stderr_XXXXXX";
    int fd = ::mkstemp(tpl);
    TEST_CHECK(fd >= 0);
    std::fflush(stderr);
    int saved = ::dup(STDERR_FILENO);
    TEST_CHECK(saved >= 0);
    TEST_CHECK(::dup2(fd, STDERR_FILENO) >= 0);
    fn();
    std::fflush(stderr);
    TEST_CHECK(::dup2(saved, STDERR_FILENO) >= 0);
    ::close(saved);
    ::close(fd);
    std::string content;
    FILE *f = std::fopen(tpl, "rb");
    if (f) {
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            content.append(buf, n);
        std::fclose(f);
    }
    ::unlink(tpl);
    return content;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_prepare_default_libs_from_libdir(void) {
    std::string dir = make_temp_dir("talos_rt_prep_libs");

    /* No APK, no INI, no profile: default Unity libs resolved under lib_dir. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(ctx.tcfg_loaded == 0);
        TEST_CHECK(ctx.want_usage == 0);
        TEST_CHECK(ctx.discovered_lib_count == 0);
        TEST_CHECK(ctx.lib_count == 3);
        TEST_CHECK(std::strcmp(ctx.lib_names[0], "libmain.so") == 0);
        TEST_CHECK(std::strcmp(ctx.lib_names[1], "libunity.so") == 0);
        TEST_CHECK(std::strcmp(ctx.lib_names[2], "libil2cpp.so") == 0);
        TEST_CHECK(path_equals(ctx.mod_paths[0], dir + "/libmain.so"));
        TEST_CHECK(path_equals(ctx.mod_paths[1], dir + "/libunity.so"));
        TEST_CHECK(path_equals(ctx.mod_paths[2], dir + "/libil2cpp.so"));
        TEST_CHECK(opts.m2.display_width == opts.m3.width);
        TEST_CHECK(opts.m2.display_height == opts.m3.height);

        /* Shutdown is idempotent and safe with no loaded modules/stages. */
        talos_runtime_shutdown(&ctx);
        talos_runtime_shutdown(&ctx);
    }

    /* CLI --lib entries override the default list; absolute paths stay verbatim. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();
        opts.cli_libs[0] = "libfoo.so";
        opts.cli_libs[1] = "/opt/game/libbar.so";
        opts.cli_lib_count = 2;

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(ctx.lib_count == 2);
        TEST_CHECK(std::strcmp(ctx.lib_names[0], "libfoo.so") == 0);
        TEST_CHECK(std::strcmp(ctx.lib_names[1], "/opt/game/libbar.so") == 0);
        TEST_CHECK(path_equals(ctx.mod_paths[0], dir + "/libfoo.so"));
        TEST_CHECK(std::strcmp(ctx.mod_paths[1], "/opt/game/libbar.so") == 0);
        talos_runtime_shutdown(&ctx);
    }

    /* Profile default_lib_dir fallback and default_libs ordering. */
    {
        const char *profile_libs[] = {"libprofile.so", "libextra.so"};
        talos_game_profile_t profile;
        std::memset(&profile, 0, sizeof(profile));
        profile.default_lib_dir = dir.c_str();
        profile.default_libs = profile_libs;
        profile.default_lib_count = 2;

        talos_cli_options_t opts;
        talos_cli_options_init(&opts, &profile);
        opts.use_m2 = 1;

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, &profile) == 0);
        TEST_CHECK(path_equals(opts.m2.lib_dir, dir));
        TEST_CHECK(ctx.lib_count == 2);
        TEST_CHECK(std::strcmp(ctx.lib_names[0], "libprofile.so") == 0);
        TEST_CHECK(std::strcmp(ctx.lib_names[1], "libextra.so") == 0);
        TEST_CHECK(path_equals(ctx.mod_paths[0], dir + "/libprofile.so"));
        talos_runtime_shutdown(&ctx);
    }

    /* Non-Unity engine with no descriptor default libs: no Unity fallback. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();
        opts.m2.runtime_mode = M2_RUNTIME_COCOS2DX;
        opts.runtime_mode_explicit = 1;

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(ctx.lib_count == 0);
        talos_runtime_shutdown(&ctx);
    }

    /* NativeActivity descriptor also declares no default libs. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();
        opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
        opts.runtime_mode_explicit = 1;

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(ctx.lib_count == 0);
        talos_runtime_shutdown(&ctx);
    }

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_default_libs_from_libdir\n");
}

static void test_prepare_ini_merge_and_order(void) {
    std::string dir = make_temp_dir("talos_rt_prep_ini");
    std::string ini_path = dir + "/config.ini";
    write_file(ini_path,
               "[app]\n"
               "width = 800\n"
               "height = 480\n"
               "dpi = 240\n"
               "frames = 9\n"
               "package = com.example.cfg\n"
               "runtime_mode = native_activity\n"
               "\n"
               "[libraries]\n"
               "order = libfoo.so, libbar.so\n"
               "\n"
               "[jni.deny]\n"
               "com/example/Deny = true\n"
               "com/example/Other\n"
               "\n"
               "[jni.settings]\n"
               "unity.foo = true\n"
               "unity.num = 42\n"
               "unity.str = hello\n");

    const char *profile_deny[] = {"com/example/ProfileDeny"};
    m2_unity_setting_t profile_settings[1];
    std::memset(profile_settings, 0, sizeof(profile_settings));
    profile_settings[0].key = "profile.bool";
    profile_settings[0].type = M2_SETTING_BOOL;
    profile_settings[0].bool_val = 0;

    talos_game_profile_t profile;
    std::memset(&profile, 0, sizeof(profile));
    profile.denied_class_prefixes = profile_deny;
    profile.denied_class_prefix_count = 1;
    profile.extra_settings = profile_settings;
    profile.extra_setting_count = 1;

    talos_cli_options_t opts;
    talos_cli_options_init(&opts, &profile);
    opts.m2.lib_dir = dir.c_str();
    opts.config_path = ini_path.c_str();

    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, &profile) == 0);
    TEST_CHECK(ctx.tcfg_loaded == 1);

    /* [app] values applied to opts. */
    TEST_CHECK(opts.m3.width == 800 && opts.m3.height == 480);
    TEST_CHECK(opts.m2.display_width == 800 && opts.m2.display_height == 480);
    TEST_CHECK(opts.m2.display_dpi == 240);
    TEST_CHECK(opts.m2.frames == 9);
    TEST_CHECK(opts.m2.package_name != nullptr &&
               std::strcmp(opts.m2.package_name, "com.example.cfg") == 0);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);

    /* [jni.deny]: profile prefixes first, then INI entries in file order. */
    TEST_CHECK(ctx.merged_deny_count == 3);
    TEST_CHECK(opts.m2.denied_class_prefix_count == 3);
    TEST_CHECK(opts.m2.denied_class_prefixes[0] != nullptr);
    TEST_CHECK(std::strcmp(opts.m2.denied_class_prefixes[0], "com/example/ProfileDeny") == 0);
    TEST_CHECK(std::strcmp(opts.m2.denied_class_prefixes[1], "com/example/Deny") == 0);
    TEST_CHECK(std::strcmp(opts.m2.denied_class_prefixes[2], "com/example/Other") == 0);

    /* [jni.settings]: profile settings first, then typed INI settings. */
    TEST_CHECK(ctx.merged_settings_count == 4);
    TEST_CHECK(opts.m2.extra_setting_count == 4);
    TEST_CHECK(ctx.merged_settings[0].key != nullptr &&
               std::strcmp(ctx.merged_settings[0].key, "profile.bool") == 0);
    TEST_CHECK(ctx.merged_settings[0].type == M2_SETTING_BOOL);
    TEST_CHECK(ctx.merged_settings[0].bool_val == 0);
    TEST_CHECK(std::strcmp(ctx.merged_settings[1].key, "unity.foo") == 0);
    TEST_CHECK(ctx.merged_settings[1].type == M2_SETTING_BOOL);
    TEST_CHECK(ctx.merged_settings[1].bool_val == 1);
    TEST_CHECK(std::strcmp(ctx.merged_settings[2].key, "unity.num") == 0);
    TEST_CHECK(ctx.merged_settings[2].type == M2_SETTING_INT);
    TEST_CHECK(ctx.merged_settings[2].int_val == 42);
    TEST_CHECK(std::strcmp(ctx.merged_settings[3].key, "unity.str") == 0);
    TEST_CHECK(ctx.merged_settings[3].type == M2_SETTING_STRING);
    TEST_CHECK(ctx.merged_settings[3].str_val != nullptr &&
               std::strcmp(ctx.merged_settings[3].str_val, "hello") == 0);

    /* [libraries] order overrides default libs. */
    TEST_CHECK(ctx.lib_count == 2);
    TEST_CHECK(std::strcmp(ctx.lib_names[0], "libfoo.so") == 0);
    TEST_CHECK(std::strcmp(ctx.lib_names[1], "libbar.so") == 0);
    TEST_CHECK(path_equals(ctx.mod_paths[0], dir + "/libfoo.so"));
    TEST_CHECK(path_equals(ctx.mod_paths[1], dir + "/libbar.so"));

    talos_runtime_shutdown(&ctx);
    TEST_CHECK(ctx.tcfg_loaded == 0);

    /* CLI --lib overrides INI [libraries] order; positional .ini is picked up. */
    {
        talos_cli_options_t cli_opts;
        talos_cli_options_init(&cli_opts, &profile);
        cli_opts.m2.lib_dir = dir.c_str();
        cli_opts.ini_path_positional = ini_path.c_str();
        cli_opts.cli_libs[0] = "libcli.so";
        cli_opts.cli_lib_count = 1;

        talos_runtime_ctx_t cli_ctx;
        TEST_CHECK(talos_runtime_prepare(&cli_ctx, &cli_opts, &profile) == 0);
        TEST_CHECK(path_equals(cli_opts.config_path, ini_path));
        TEST_CHECK(cli_ctx.tcfg_loaded == 1);
        TEST_CHECK(cli_ctx.lib_count == 1);
        TEST_CHECK(std::strcmp(cli_ctx.lib_names[0], "libcli.so") == 0);
        TEST_CHECK(path_equals(cli_ctx.mod_paths[0], dir + "/libcli.so"));
        talos_runtime_shutdown(&cli_ctx);
    }

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_ini_merge_and_order\n");
}

static void test_prepare_cocos2dx_ini_routing(void) {
    std::string dir = make_temp_dir("talos_rt_prep_cocos");
    std::string ini_path = dir + "/cocos.ini";
    write_file(ini_path,
               "[app]\n"
               "runtime_mode = cocos2dx\n"
               "width = 960\n"
               "height = 544\n"
               "dpi = 240\n");
    talos_game_profile_t profile;
    std::memset(&profile, 0, sizeof(profile));
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, &profile);
    opts.m2.lib_dir = dir.c_str();
    opts.config_path = ini_path.c_str();

    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, &profile) == 0);
    TEST_CHECK(ctx.tcfg_loaded == 1);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(opts.m3.width == 960 && opts.m3.height == 544);
    TEST_CHECK(opts.m2.display_width == 960 && opts.m2.display_height == 544);
    TEST_CHECK(opts.m2.display_dpi == 240);
    talos_runtime_shutdown(&ctx);
    TEST_CHECK(ctx.tcfg_loaded == 0);
    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_cocos2dx_ini_routing\n");
}

static void test_prepare_sidecar_ini_detection(void) {
    std::string dir = make_temp_dir("talos_rt_prep_sidecar");
    std::string apk = dir + "/game.apk";
    write_file(apk, "not a real apk");

    /* (a) <apk-without-.apk>.ini wins over <apk_dir>/talos.ini when both exist. */
    std::string sidecar = dir + "/game.ini";
    write_file(sidecar,
               "[app]\n"
               "width = 1024\n"
               "height = 768\n");
    std::string dir_ini = dir + "/talos.ini";
    write_file(dir_ini,
               "[app]\n"
               "width = 640\n"
               "height = 360\n");

    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 1);
        TEST_CHECK(path_equals(opts.config_path, sidecar));
        TEST_CHECK(ctx.want_usage == 0);
        /* Config was loaded and applied, then released when APK inspection failed. */
        TEST_CHECK(ctx.tcfg_loaded == 0);
        TEST_CHECK(opts.m3.width == 1024 && opts.m3.height == 768);
        talos_runtime_shutdown(&ctx);
    }

    /* (b) Fallback <apk_dir>/talos.ini when no sidecar INI exists. */
    TEST_CHECK(::unlink(sidecar.c_str()) == 0);

    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 1);
        TEST_CHECK(path_equals(opts.config_path, dir_ini));
        TEST_CHECK(ctx.want_usage == 0);
        TEST_CHECK(ctx.tcfg_loaded == 0);
        TEST_CHECK(opts.m3.width == 640 && opts.m3.height == 360);
        talos_runtime_shutdown(&ctx);
    }

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_sidecar_ini_detection\n");
}

static void test_prepare_missing_apk_error(void) {
    std::string dir = make_temp_dir("talos_rt_prep_missing_apk");
    std::string missing = dir + "/missing.apk";

    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);
    opts.m2.apk_path = missing.c_str();

    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 1);
    TEST_CHECK(ctx.tcfg_loaded == 0);
    TEST_CHECK(opts.config_path == nullptr);
    TEST_CHECK(ctx.want_usage == 0);
    talos_runtime_shutdown(&ctx);

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_missing_apk_error\n");
}

static void test_prepare_missing_libdir_requests_usage(void) {
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);

    talos_runtime_ctx_t ctx;
    TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 1);
    TEST_CHECK(ctx.want_usage == 1);
    TEST_CHECK(ctx.tcfg_loaded == 0);
    talos_runtime_shutdown(&ctx);

    /* NULL opts is rejected with ctx zeroed and safe to shut down. */
    talos_runtime_ctx_t null_opts_ctx;
    TEST_CHECK(talos_runtime_prepare(&null_opts_ctx, nullptr, nullptr) == 1);
    TEST_CHECK(null_opts_ctx.want_usage == 0);
    TEST_CHECK(null_opts_ctx.stages == TALOS_STAGE_NONE);
    talos_runtime_shutdown(&null_opts_ctx);

    std::printf("[PASS] test_prepare_missing_libdir_requests_usage\n");
}

static void test_runtime_lifecycle_stages(void) {
    std::string dir = make_temp_dir("talos_rt_lifecycle");

    /* M1-mode init sets only the JNI stage; a failed run leaves stages intact
     * and shutdown unwinds them idempotently. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(ctx.stages == TALOS_STAGE_NONE);
        TEST_CHECK(ctx.wd_armed == 0);
        TEST_CHECK(talos_runtime_init(&ctx) == 0);
        TEST_CHECK(ctx.stages == TALOS_STAGE_JNI);
        TEST_CHECK(talos_runtime_run(&ctx) == 2); /* libmain.so missing */
        TEST_CHECK(ctx.stages == TALOS_STAGE_JNI);
        talos_runtime_shutdown(&ctx);
        TEST_CHECK(ctx.stages == TALOS_STAGE_NONE);
        talos_runtime_shutdown(&ctx);
        TEST_CHECK(ctx.stages == TALOS_STAGE_NONE);
    }

    /* Forced M3 init failure (explicit SDL2 backend, bogus SDL video driver)
     * returns 1 with no stages set; shutdown stays a safe no-op. */
    {
        const char *old_video = std::getenv("SDL_VIDEODRIVER");
        bool had_old = old_video != nullptr;
        std::string saved = had_old ? old_video : std::string();
        TEST_CHECK(::setenv("SDL_VIDEODRIVER", "talos_no_such_driver", 1) == 0);

        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();
        opts.use_m3 = 1;
        opts.m3.backend = M3_BACKEND_SDL2;

        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(talos_runtime_init(&ctx) == 1);
        TEST_CHECK(ctx.stages == TALOS_STAGE_NONE);
        talos_runtime_shutdown(&ctx);
        TEST_CHECK(ctx.stages == TALOS_STAGE_NONE);

        if (had_old) TEST_CHECK(::setenv("SDL_VIDEODRIVER", saved.c_str(), 1) == 0);
        else TEST_CHECK(::unsetenv("SDL_VIDEODRIVER") == 0);
    }

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_runtime_lifecycle_stages\n");
}

static void test_prepare_ini_runtime_mode_registry(void) {
    std::string dir = make_temp_dir("talos_rt_engine_mode");
    std::string ini_sdl = dir + "/sdl.ini";
    write_file(ini_sdl, "[app]\nruntime_mode = sdl\n");
    std::string ini_unknown = dir + "/unknown.ini";
    write_file(ini_unknown, "[app]\nruntime_mode = no_such_engine\n");

    /* INI runtime_mode = sdl selects a boot-NULL descriptor: rejected early
     * during preparation, before any module load or cache side effect. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.lib_dir = dir.c_str();
        opts.config_path = ini_sdl.c_str();
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 1);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_SDL);
        TEST_CHECK(opts.runtime_mode_explicit == 1);
        TEST_CHECK(ctx.tcfg_loaded == 0);
        TEST_CHECK(err.find("[M2] FAIL: engine 'sdl' has no runtime boot implementation") !=
                   std::string::npos);
        talos_runtime_shutdown(&ctx);
    }

    /* Explicit --engine sdl is likewise rejected before any side effect. */
    {
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        char arg0[] = "talos-loader";
        char arg1[] = "--engine";
        char arg2[] = "sdl";
        char *argv[] = {arg0, arg1, arg2};
        TEST_CHECK(talos_cli_parse(&opts, 3, argv, nullptr) == TALOS_CLI_OK);
        TEST_CHECK(opts.runtime_mode_explicit == 1);
        opts.m2.lib_dir = dir.c_str();
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 1);
        TEST_CHECK(err.find("[M2] FAIL: engine 'sdl' has no runtime boot implementation") !=
                   std::string::npos);
        TEST_CHECK(ctx.lib_count == 0);
        talos_runtime_shutdown(&ctx);
    }

    /* Unknown INI runtime_mode is ignored with a warning; mode stays untouched. */
    talos_cli_options_t opts;
    talos_cli_options_init(&opts, nullptr);
    opts.m2.lib_dir = dir.c_str();
    opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
    opts.config_path = ini_unknown.c_str();
    talos_runtime_ctx_t ctx2;
    int rc = -1;
    std::string err = capture_stderr([&] {
        rc = talos_runtime_prepare(&ctx2, &opts, nullptr);
    });
    TEST_CHECK(rc == 0);
    TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY); /* unknown ignored */
    TEST_CHECK(err.find("[CFG] WARN: unknown runtime_mode 'no_such_engine' ignored") !=
               std::string::npos);
    talos_runtime_shutdown(&ctx2);

    rm_rf_dir(dir.c_str());
    std::printf("[PASS] test_prepare_ini_runtime_mode_registry\n");
}

int main(void) {
    test_prepare_default_libs_from_libdir();
    test_prepare_ini_merge_and_order();
    test_prepare_cocos2dx_ini_routing();
    test_prepare_sidecar_ini_detection();
    test_prepare_missing_apk_error();
    test_prepare_missing_libdir_requests_usage();
    test_runtime_lifecycle_stages();
    test_prepare_ini_runtime_mode_registry();
    std::printf("ALL TALOS RUNTIME PREPARE TESTS PASSED\n");
    return 0;
}
