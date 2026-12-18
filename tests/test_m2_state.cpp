#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "engines/cocos2dx/cocos_text_m2.hpp"
#include "loader/m4_audio.h"
#include "loader/m4_sound.h"
#include "loader/talos_jni_ext.hpp"
#include "test_util.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <jnivm.h>
#include <memory>
#include <mutex>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

static_assert(M2_INPUT_MAX_POINTERS == 8, "m2_input_event_t must carry 8 touch pointers");
static_assert(sizeof(((m2_input_event_t *)nullptr)->pointer_ids) ==
                  M2_INPUT_MAX_POINTERS * sizeof(int32_t),
              "pointer_ids must be sized by M2_INPUT_MAX_POINTERS");
static_assert(sizeof(((m2_input_event_t *)nullptr)->x) == M2_INPUT_MAX_POINTERS * sizeof(float),
              "x must be sized by M2_INPUT_MAX_POINTERS");
static_assert(sizeof(((m2_input_event_t *)nullptr)->y) == M2_INPUT_MAX_POINTERS * sizeof(float),
              "y must be sized by M2_INPUT_MAX_POINTERS");
static_assert(M2_SENSOR_ACCELEROMETER == 1, "M2_SENSOR_ACCELEROMETER must match TYPE_ACCELEROMETER");
static_assert(M2_SENSOR_GYROSCOPE == 4, "M2_SENSOR_GYROSCOPE must match TYPE_GYROSCOPE");
static_assert(M2_SENSOR_GRAVITY == 9, "M2_SENSOR_GRAVITY must match TYPE_GRAVITY");
static_assert(std::is_same<decltype(m2_config_t::poll_sensor_sample),
                           int (*)(int, float *, int64_t *)>::value,
              "m2_config_t must expose the poll_sensor_sample callback");
static_assert(std::is_same<decltype(M2RuntimeState::poll_sensor_sample),
                           int (*)(int, float *, int64_t *)>::value,
              "M2RuntimeState must store the poll_sensor_sample callback");

static int dummy_pop_input_event(m2_input_event_t *out_ev) {
    if (out_ev) std::memset(out_ev, 0, sizeof(*out_ev));
    return 0;
}

static int dummy_pop_focus_event(int *out_has_focus) {
    if (out_has_focus) *out_has_focus = 0;
    return 0;
}

static int dummy_is_gamepad_present(void) { return 1; }
static const char *dummy_get_gamepad_name(int device_id) {
    (void)device_id;
    return "Dummy Gamepad";
}
static void dummy_on_input_injected(void) {}

static int sentinel_poll_sensor_sample(int sensor_type, float out_xyz[3],
                                       int64_t *out_timestamp_ns) {
    if (!out_xyz || !out_timestamp_ns) return -1;
    out_xyz[0] = 0.25f;
    out_xyz[1] = -1.5f;
    out_xyz[2] = 9.75f;
    *out_timestamp_ns = 123456789LL;
    return sensor_type == M2_SENSOR_ACCELEROMETER ? 0 : -1;
}

static void check_state_defaults(M2RuntimeState &s) {
    TEST_CHECK(s.lib_dir.empty());
    TEST_CHECK(s.apk_path.empty());
    TEST_CHECK(s.obb_path.empty());
    TEST_CHECK(s.data_dir.empty());
    TEST_CHECK(s.assets_dir.empty());
    TEST_CHECK(s.files_dir.empty());
    TEST_CHECK(s.cache_dir.empty());
    TEST_CHECK(s.ext_files_dir.empty());
    TEST_CHECK(s.ext_cache_dir.empty());
    TEST_CHECK(s.runtime_mode == M2_RUNTIME_UNITY);

    TEST_CHECK(s.package_name == "com.example.app");
    TEST_CHECK(s.activity_class == "com/unity3d/player/UnityPlayerActivity");
    TEST_CHECK(s.version_code == 1);
    TEST_CHECK(s.version_name == "1.0");
    TEST_CHECK(s.display_width == TALOS_DEFAULT_WIDTH);
    TEST_CHECK(s.display_height == TALOS_DEFAULT_HEIGHT);
    TEST_CHECK(s.display_dpi == TALOS_DEFAULT_DPI);
    TEST_CHECK(s.default_gamepad_name == "Generic Gamepad");

    TEST_CHECK(s.device_model == "ARM Linux");
    TEST_CHECK(s.device_mfr == "Talos");
    TEST_CHECK(s.device_name == "armhf");
    TEST_CHECK(s.device_hw == "armhf");
    TEST_CHECK(s.device_abi == "armeabi-v7a");
    TEST_CHECK(s.build_id == "MRA58K");
    TEST_CHECK(s.build_release == "6.0");
    TEST_CHECK(s.build_incremental == "1.0");
    TEST_CHECK(s.build_sdk_int == 23);

    TEST_CHECK(s.extra_settings.empty());
    TEST_CHECK(s.extra_denied_prefixes.empty());

    TEST_CHECK(!s.quit_requested.load());
    TEST_CHECK(!s.finishing.load());
    TEST_CHECK(s.denied_probe_count.load() == 0);
    TEST_CHECK(s.orientation.load() == 0);

    TEST_CHECK(s.activity == nullptr);
    TEST_CHECK(s.unity_player == nullptr);
    TEST_CHECK(s.native_activity == nullptr);

    TEST_CHECK(s.pop_input_event == nullptr);
    TEST_CHECK(s.pop_focus_event == nullptr);
    TEST_CHECK(s.is_gamepad_present == nullptr);
    TEST_CHECK(s.get_gamepad_name == nullptr);
    TEST_CHECK(s.on_input_injected == nullptr);
    TEST_CHECK(s.poll_sensor_sample == nullptr);

    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    TEST_CHECK(s.prefs_buckets.empty());
}

static void test_reset_before_init_is_safe(void) {
    m2_runtime_reset_state();
    m2_runtime_reset_state();
    check_state_defaults(m2_runtime_state());
    std::printf("[PASS] test_reset_before_init_is_safe\n");
}

static void test_reset_state_restores_all_fields(void) {
    M2RuntimeState &s = m2_runtime_state();
    s.lib_dir = "/tmp/m2/lib";
    s.apk_path = "/tmp/m2/game.apk";
    s.obb_path = "/tmp/m2/game.obb";
    s.data_dir = "/tmp/m2/data";
    s.assets_dir = "/tmp/m2/assets";
    s.files_dir = "/tmp/m2/files";
    s.cache_dir = "/tmp/m2/cache";
    s.ext_files_dir = "/tmp/m2/ext_files";
    s.ext_cache_dir = "/tmp/m2/ext_cache";
    s.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
    s.package_name = "com.mutated.app";
    s.activity_class = "com/mutated/Activity";
    s.version_code = 77;
    s.version_name = "7.7";
    s.display_width = 1280;
    s.display_height = 720;
    s.display_dpi = 320;
    s.default_gamepad_name = "Mutated Gamepad";
    s.device_model = "Mutated Model";
    s.device_mfr = "Mutated Mfr";
    s.device_name = "mutated";
    s.device_hw = "mutated-hw";
    s.device_abi = "x86";
    s.build_id = "MUTATED";
    s.build_release = "99.0";
    s.build_incremental = "9.9";
    s.build_sdk_int = 99;
    s.extra_settings.push_back(M2UnitySetting{"k", M2_SETTING_INT, false, 5, "v"});
    s.extra_denied_prefixes.push_back("com/mutated/");
    s.quit_requested.store(true);
    s.finishing.store(true);
    s.denied_probe_count.store(4);
    s.orientation.store(1);
    s.native_activity = std::make_shared<jnivm::Object>();
    s.pop_input_event = dummy_pop_input_event;
    s.pop_focus_event = dummy_pop_focus_event;
    s.is_gamepad_present = dummy_is_gamepad_present;
    s.get_gamepad_name = dummy_get_gamepad_name;
    s.on_input_injected = dummy_on_input_injected;
    s.poll_sensor_sample = sentinel_poll_sensor_sample;
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        s.prefs_buckets["playerprefs"].ints["mutated"] = 1;
        s.prefs_buckets["other"].strings["s"] = "v";
        s.prefs_buckets["third"].bools["b"] = true;
        s.prefs_buckets["fourth"].floats["f"] = 1.5f;
    }

    m2_runtime_reset_state();
    check_state_defaults(s);
    std::printf("[PASS] test_reset_state_restores_all_fields\n");
}

/* The wrapper-facing quit API must flip the shared state flag and be cleared
 * by the standard state reset (used by game wrappers' terminate hooks). */
static void test_request_quit_public_api(void) {
    m2_runtime_reset_state();
    TEST_CHECK(jni_m2_is_quit_requested() == 0);

    jni_m2_request_quit();
    TEST_CHECK(jni_m2_is_quit_requested() == 1);
    TEST_CHECK(m2_runtime_state().quit_requested.load());

    m2_runtime_reset_state();
    TEST_CHECK(jni_m2_is_quit_requested() == 0);
    check_state_defaults(m2_runtime_state());
    std::printf("[PASS] test_request_quit_public_api\n");
}

/* Game ports (talos-ports) link against this public helper surface. Keep it
 * exercised here so a dead-code sweep cannot silently break published wrappers:
 * these symbols were once removed as unused and broke two ports at compile time. */
static void test_wrapper_ext_api_surface(void) {
    m2_runtime_reset_state();

    TEST_CHECK(talos_jni_env(nullptr) == nullptr);

    TEST_CHECK(talos_jni_str_or(nullptr) == "");
    TEST_CHECK(talos_jni_str_or(nullptr, "fallback") == "fallback");
    auto str = talos_jni_make_string(nullptr, "value");
    TEST_CHECK(str != nullptr);
    TEST_CHECK(talos_jni_str_or(str) == "value");
    TEST_CHECK(talos_jni_str_or(nullptr, nullptr) == "");

    TEST_CHECK(talos_jni_find_registered_native(nullptr, "m", "()V") == nullptr);
    TEST_CHECK(talos_jni_get_activity() == nullptr);

    /* NULL env must be a safe no-op (ports call this from terminate hooks). */
    talos_jni_send_unity_message(nullptr, "GameObject", "Method", "arg");

    m2_runtime_reset_state();
    check_state_defaults(m2_runtime_state());
    std::printf("[PASS] test_wrapper_ext_api_surface\n");
}

static void test_sdk_int_hook_tracks_state(void) {
    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();

    /* NULL env must be a no-op */
    m2_register_all_classes(nullptr);

    s.build_sdk_int = 99;
    s.display_width = 640;
    s.display_height = 480;
    s.native_activity = std::make_shared<jnivm::Object>();

    auto vm = std::unique_ptr<jnivm::VM>(new jnivm::VM(true /* skipInit */, false /* ReturnNull */));
    vm->initialize();
    auto env = vm->GetEnv();
    TEST_CHECK(env != nullptr);

    m2_register_all_classes(env.get());

    JNIEnv *jenv = env->GetJNIEnv();
    TEST_CHECK(jenv != nullptr);
    jclass bver = jenv->FindClass("android/os/Build$VERSION");
    TEST_CHECK(bver != nullptr);
    jfieldID sdk_fid = jenv->GetStaticFieldID(bver, "SDK_INT", "I");
    TEST_CHECK(sdk_fid != nullptr);
    TEST_CHECK(jenv->GetStaticIntField(bver, sdk_fid) == 99);

    /* Registration populates singletons and seeds PlayerPrefs */
    TEST_CHECK(s.activity != nullptr);
    TEST_CHECK(s.unity_player != nullptr);
    TEST_CHECK(!s.native_activity);
    TEST_CHECK(g_unity_current_activity != nullptr);
    TEST_CHECK(m2_get_activity_obj() != nullptr);
    TEST_CHECK(m2_get_unity_player_obj() != nullptr);
    jobject gref = m2_get_activity_global_ref(jenv);
    TEST_CHECK(gref != nullptr);
    jenv->DeleteGlobalRef(gref);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto it = s.prefs_buckets.find("playerprefs");
        TEST_CHECK(it != s.prefs_buckets.end());
        TEST_CHECK(it->second.ints["Screenmanager Resolution Width"] == 640);
        TEST_CHECK(it->second.ints["Screenmanager Resolution Height"] == 480);
    }

    /* Reset drops singletons, prefs and restores the live SDK_INT hook value */
    m2_runtime_reset_state();
    check_state_defaults(s);
    TEST_CHECK(jenv->GetStaticIntField(bver, sdk_fid) == 23);
    TEST_CHECK(m2_get_activity_obj() == nullptr);
    TEST_CHECK(m2_get_unity_player_obj() == nullptr);
    TEST_CHECK(m2_get_activity_global_ref(jenv) == nullptr);
    TEST_CHECK(g_unity_current_activity == nullptr);

    vm.reset();
    check_state_defaults(s);
    std::printf("[PASS] test_sdk_int_hook_tracks_state\n");
}

static void test_reset_m2_class_globals_audit(void) {
    M2RuntimeState &s = m2_runtime_state();

    g_context_mode_private = 3;
    g_context_bind_auto_create = 0;
    g_pm_get_meta_data = 999;
    g_pm_permission_granted = 1;
    g_am_stream_music = 9;
    g_am_focus_gain = 0;
    g_am_focus_granted = 0;
    g_mr_route_live_video = 5;
    g_cm_type_mobile = 4;
    g_wmlp_keep_screen_on = 0;
    g_ai_orient_unspec = 42;
    g_ai_orient_landscape = 99;
    g_ai_orient_portrait = 99;
    g_ai_orient_sensor = 99;
    g_ai_orient_sensor_land = 99;
    g_ai_orient_sensor_port = 99;
    g_ai_orient_rev_land = 99;
    g_ai_orient_rev_port = 99;
    g_ai_orient_full_sensor = 99;
    g_ke_vol_up = 1;
    g_ke_vol_down = 2;
    g_ke_zoom_in = 3;
    g_ke_zoom_out = 4;
    auto mut = []() { return std::make_shared<jnivm::String>(std::string("mutated")); };
    g_ctx_window_svc = mut();
    g_ctx_vibrator_svc = mut();
    g_ctx_conn_svc = mut();
    g_ctx_audio_svc = mut();
    g_ctx_router_svc = mut();
    g_ctx_tel_svc = mut();
    g_ctx_disp_svc = mut();
    g_pm_feat_low_latency = mut();
    g_am_prop_sample_rate = mut();
    g_am_prop_frames = mut();
    g_build_inc = mut();
    g_build_rel = mut();
    g_build_id = mut();
    g_build_device = mut();
    g_build_mfr = mut();
    g_build_model = mut();
    g_build_tags = mut();
    g_build_hw = mut();
    g_build_abi = mut();
    g_env_media_mounted = mut();
    g_set_android_id = mut();
    g_set_screen_off = mut();
    g_perm_read_phone = mut();
    g_perm_vibrate = mut();
    g_intent_action_view = mut();

    reset_m2_class_globals();

    TEST_CHECK(g_context_mode_private == 0);
    TEST_CHECK(g_context_bind_auto_create == 1);
    TEST_CHECK(g_pm_get_meta_data == 128);
    TEST_CHECK(g_pm_permission_granted == 0);
    TEST_CHECK(g_am_stream_music == 3);
    TEST_CHECK(g_am_focus_gain == 1);
    TEST_CHECK(g_am_focus_granted == 1);
    TEST_CHECK(g_mr_route_live_video == 2);
    TEST_CHECK(g_cm_type_mobile == 0);
    TEST_CHECK(g_wmlp_keep_screen_on == 128);
    TEST_CHECK(g_ai_orient_unspec == -1);
    TEST_CHECK(g_ai_orient_landscape == 0);
    TEST_CHECK(g_ai_orient_portrait == 1);
    TEST_CHECK(g_ai_orient_sensor == 4);
    TEST_CHECK(g_ai_orient_sensor_land == 6);
    TEST_CHECK(g_ai_orient_sensor_port == 7);
    TEST_CHECK(g_ai_orient_rev_land == 8);
    TEST_CHECK(g_ai_orient_rev_port == 9);
    TEST_CHECK(g_ai_orient_full_sensor == 10);
    TEST_CHECK(g_ke_vol_up == 24);
    TEST_CHECK(g_ke_vol_down == 25);
    TEST_CHECK(g_ke_zoom_in == 168);
    TEST_CHECK(g_ke_zoom_out == 169);
    TEST_CHECK(g_ctx_window_svc == nullptr);
    TEST_CHECK(g_ctx_vibrator_svc == nullptr);
    TEST_CHECK(g_ctx_conn_svc == nullptr);
    TEST_CHECK(g_ctx_audio_svc == nullptr);
    TEST_CHECK(g_ctx_router_svc == nullptr);
    TEST_CHECK(g_ctx_tel_svc == nullptr);
    TEST_CHECK(g_ctx_disp_svc == nullptr);
    TEST_CHECK(g_pm_feat_low_latency == nullptr);
    TEST_CHECK(g_am_prop_sample_rate == nullptr);
    TEST_CHECK(g_am_prop_frames == nullptr);
    TEST_CHECK(g_build_inc == nullptr);
    TEST_CHECK(g_build_rel == nullptr);
    TEST_CHECK(g_build_id == nullptr);
    TEST_CHECK(g_build_device == nullptr);
    TEST_CHECK(g_build_mfr == nullptr);
    TEST_CHECK(g_build_model == nullptr);
    TEST_CHECK(g_build_tags == nullptr);
    TEST_CHECK(g_build_hw == nullptr);
    TEST_CHECK(g_build_abi == nullptr);
    TEST_CHECK(g_env_media_mounted == nullptr);
    TEST_CHECK(g_set_android_id == nullptr);
    TEST_CHECK(g_set_screen_off == nullptr);
    TEST_CHECK(g_perm_read_phone == nullptr);
    TEST_CHECK(g_perm_vibrate == nullptr);
    TEST_CHECK(g_intent_action_view == nullptr);
    TEST_CHECK(g_unity_current_activity == nullptr);

    /* m2_runtime_reset_state() routes through reset_m2_class_globals(). */
    g_context_mode_private = 7;
    g_build_id = mut();
    m2_runtime_reset_state();
    TEST_CHECK(g_context_mode_private == 0);
    TEST_CHECK(g_build_id == nullptr);
    check_state_defaults(s);
    std::printf("[PASS] test_reset_m2_class_globals_audit\n");
}

static void test_repeated_jni_init_shutdown_cycles(void) {
    std::string tmp = make_temp_dir("talos_m2_state_cycles");
    std::string data_dir = tmp + "/data";
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.cycle";
    cfg.frames = 1;

    M2RuntimeState &s = m2_runtime_state();
    for (int cycle = 0; cycle < 2; cycle++) {
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
        TEST_CHECK(jenv != nullptr);
        TEST_CHECK(s.activity != nullptr);
        TEST_CHECK(s.unity_player != nullptr);
        TEST_CHECK(g_unity_current_activity != nullptr);
        TEST_CHECK(s.package_name == "com.example.cycle");
        {
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            TEST_CHECK(s.prefs_buckets.find("playerprefs") != s.prefs_buckets.end());
        }

        /* Mutate per-run state between cycles. */
        s.build_sdk_int = 99;
        s.extra_denied_prefixes.push_back("com/mutated/");
        s.quit_requested.store(true);

        jni_m2_shutdown();
        check_state_defaults(s);
        TEST_CHECK(g_unity_current_activity == nullptr);
        /* Shutdown is idempotent. */
        jni_m2_shutdown();
        check_state_defaults(s);
    }

    /* Re-init without an explicit shutdown is clean because init tears down at entry. */
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    jni_m2_shutdown();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_repeated_jni_init_shutdown_cycles\n");
}

static void test_cocos2dx_state_and_hooks(void) {
    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();
    std::string tmp = make_temp_dir("talos_m2_cocos_state");
    s.runtime_mode = M2_RUNTIME_COCOS2DX;
    s.activity_class = "com/test/cocos/MainActivity";
    s.package_name = "com.test.cocos";
    s.data_dir = tmp + "/data";
    s.files_dir = s.data_dir + "/files";
    s.cache_dir = s.data_dir + "/cache";
    s.ext_files_dir = s.data_dir + "/external_files";
    s.ext_cache_dir = s.data_dir + "/external_cache";
    s.device_model = "TestModel";
    s.build_release = "9.0";

    auto vm = std::unique_ptr<jnivm::VM>(new jnivm::VM(true, false));
    vm->initialize();
    auto env = vm->GetEnv();
    TEST_CHECK(env != nullptr);
    m2_register_all_classes(env.get());
    JNIEnv *jenv = env->GetJNIEnv();
    TEST_CHECK(jenv != nullptr);

    /* Cocos instantiation populates native_activity, not Unity singletons. */
    TEST_CHECK(s.native_activity != nullptr);
    TEST_CHECK(s.activity == nullptr);
    TEST_CHECK(s.unity_player == nullptr);
    TEST_CHECK(g_unity_current_activity != nullptr);
    TEST_CHECK(m2_get_activity_obj() == s.native_activity);
    TEST_CHECK(m2_get_unity_player_obj() == nullptr);
    jobject gref = m2_get_activity_global_ref(jenv);
    TEST_CHECK(gref != nullptr);
    jenv->DeleteGlobalRef(gref);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        TEST_CHECK(s.prefs_buckets.find("playerprefs") == s.prefs_buckets.end());
    }

    /* Custom activity inherits Cocos2dxActivity. */
    auto main_cl = env->GetClass("com/test/cocos/MainActivity");
    auto cocos_base_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(main_cl != nullptr && cocos_base_cl != nullptr);
    TEST_CHECK(main_cl->baseclasses != nullptr);
    bool has_cocos_base = false;
    for (auto &b : main_cl->baseclasses(env.get())) {
        if (b == cocos_base_cl) has_cocos_base = true;
    }
    TEST_CHECK(has_cocos_base);

    /* Static hook behavior. */
    jclass act_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(act_cls != nullptr);
    jmethodID m_pkg = jenv->GetStaticMethodID(act_cls, "getCocos2dxPackageName", "()Ljava/lang/String;");
    jmethodID m_files = jenv->GetStaticMethodID(act_cls, "getFilesDirectory", "()Ljava/lang/String;");
    jmethodID m_lang = jenv->GetStaticMethodID(act_cls, "getCurrentLanguage", "()Ljava/lang/String;");
    jmethodID m_ver = jenv->GetStaticMethodID(act_cls, "getAndroidVersion", "()Ljava/lang/String;");
    jmethodID m_model = jenv->GetStaticMethodID(act_cls, "getAndroidModel", "()Ljava/lang/String;");
    TEST_CHECK(m_pkg && m_files && m_lang && m_ver && m_model);
    auto jstr_eq = [&](jstring js, const char *expected) {
        if (!js) return false;
        const char *utf = jenv->GetStringUTFChars(js, nullptr);
        bool ok = utf && std::strcmp(utf, expected) == 0;
        if (utf) jenv->ReleaseStringUTFChars(js, utf);
        return ok;
    };
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_pkg), "com.test.cocos"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_files),
                       (s.data_dir + "/files").c_str()));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_lang), "en"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_ver), "9.0"));
    TEST_CHECK(jstr_eq((jstring)jenv->CallStaticObjectMethod(act_cls, m_model), "TestModel"));

    /* AssetManager helper proxy. */
    jclass helper_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxHelper");
    TEST_CHECK(helper_cls != nullptr);
    jmethodID m_am = jenv->GetStaticMethodID(helper_cls, "getAssetManager",
                                             "()Landroid/content/res/AssetManager;");
    TEST_CHECK(m_am != nullptr);
    TEST_CHECK(jenv->CallStaticObjectMethod(helper_cls, m_am) != nullptr);

    /* UserDefault persistence into <data_dir>/shared_prefs/cocos2dxprefs.tsv. */
    jclass ud_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    TEST_CHECK(ud_cls != nullptr);
    jmethodID ud_seti = jenv->GetStaticMethodID(ud_cls, "setIntegerForKey", "(Ljava/lang/String;I)V");
    jmethodID ud_geti = jenv->GetStaticMethodID(ud_cls, "getIntegerForKey", "(Ljava/lang/String;I)I");
    jmethodID ud_has = jenv->GetStaticMethodID(ud_cls, "hasValue", "(Ljava/lang/String;)Z");
    jmethodID ud_flush = jenv->GetStaticMethodID(ud_cls, "flush", "()V");
    TEST_CHECK(ud_seti && ud_geti && ud_has && ud_flush);
    jstring jk = jenv->NewStringUTF("best_distance");
    jenv->CallStaticVoidMethod(ud_cls, ud_seti, jk, (jint)1234);
    TEST_CHECK(jenv->CallStaticBooleanMethod(ud_cls, ud_has, jk) == JNI_TRUE);
    TEST_CHECK(jenv->CallStaticIntMethod(ud_cls, ud_geti, jk, (jint)-1) == 1234);
    jenv->CallStaticVoidMethod(ud_cls, ud_flush);
    {
        std::FILE *f = std::fopen((s.data_dir + "/shared_prefs/cocos2dxprefs.tsv").c_str(), "rb");
        TEST_CHECK(f != nullptr);
        char buf[512]{};
        size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        TEST_CHECK(std::string(buf, n).find("I\tbest_distance\t1234") != std::string::npos);
    }

    /* Lifecycle hooks flip state flags. */
    jmethodID m_end = jenv->GetStaticMethodID(act_cls, "end", "()V");
    jmethodID m_term = jenv->GetStaticMethodID(act_cls, "terminateProcess", "()V");
    TEST_CHECK(m_end && m_term);
    jenv->CallStaticVoidMethod(act_cls, m_end);
    TEST_CHECK(s.finishing.load());
    jenv->CallStaticVoidMethod(act_cls, m_term);
    TEST_CHECK(s.quit_requested.load());

    m2_runtime_reset_state();
    vm.reset();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_state_and_hooks\n");
}

static void test_cocos2dx_init_defaults(void) {
    std::string tmp = make_temp_dir("talos_m2_cocos_init");
    std::string data_dir = tmp + "/data";
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.cocos";
    cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
    cfg.frames = 1;

    M2RuntimeState &s = m2_runtime_state();
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(s.runtime_mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(s.activity_class == "org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(s.native_activity != nullptr);
    TEST_CHECK(s.activity == nullptr);
    TEST_CHECK(s.unity_player == nullptr);
    TEST_CHECK(g_unity_current_activity != nullptr);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        TEST_CHECK(s.prefs_buckets.find("playerprefs") == s.prefs_buckets.end());
    }
    jni_m2_shutdown();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_init_defaults\n");
}

static bool copy_file_bytes(const std::string &src, const std::string &dst) {
    std::FILE *in = std::fopen(src.c_str(), "rb");
    if (!in) return false;
    std::FILE *out = std::fopen(dst.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        return false;
    }
    char buf[4096];
    size_t n = 0;
    bool ok = true;
    while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) {
        if (std::fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    std::fclose(in);
    if (std::fclose(out) != 0) ok = false;
    return ok;
}

static bool text_has_nonzero_alpha(const CocosTextBitmap &b) {
    for (size_t i = 3; i < b.pixels.size(); i += 4) {
        if (b.pixels[i] != 0) return true;
    }
    return false;
}

static bool text_is_premultiplied_white(const CocosTextBitmap &b) {
    for (size_t i = 0; i + 3 < b.pixels.size(); i += 4) {
        if (!(b.pixels[i] == b.pixels[i + 1] && b.pixels[i + 1] == b.pixels[i + 2] &&
              b.pixels[i + 2] == b.pixels[i + 3])) {
            return false;
        }
    }
    return true;
}

static int text_first_nonzero_row(const CocosTextBitmap &b) {
    for (int y = 0; y < b.height; ++y) {
        for (int x = 0; x < b.width; ++x) {
            if (b.pixels[((size_t)y * (size_t)b.width + (size_t)x) * 4u + 3u] != 0) return y;
        }
    }
    return -1;
}

static int text_last_nonzero_row(const CocosTextBitmap &b) {
    for (int y = b.height - 1; y >= 0; --y) {
        for (int x = 0; x < b.width; ++x) {
            if (b.pixels[((size_t)y * (size_t)b.width + (size_t)x) * 4u + 3u] != 0) return y;
        }
    }
    return -1;
}

static int text_first_nonzero_col(const CocosTextBitmap &b) {
    for (int x = 0; x < b.width; ++x) {
        for (int y = 0; y < b.height; ++y) {
            if (b.pixels[((size_t)y * (size_t)b.width + (size_t)x) * 4u + 3u] != 0) return x;
        }
    }
    return -1;
}

static int text_last_nonzero_col(const CocosTextBitmap &b) {
    for (int x = b.width - 1; x >= 0; --x) {
        for (int y = 0; y < b.height; ++y) {
            if (b.pixels[((size_t)y * (size_t)b.width + (size_t)x) * 4u + 3u] != 0) return x;
        }
    }
    return -1;
}

static void test_cocos_text_rasterizer(void) {
    const char *prev_font_env = std::getenv("TALOS_FONT_PATH");
    std::string prev_font = prev_font_env ? prev_font_env : "";
    setenv("TALOS_FONT_PATH", "tests/fixtures/test_font.ttf", 1);

    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();

    /* Basic render: auto-sized, white premultiplied RGBA. */
    CocosTextBitmap bmp;
    TEST_CHECK(talos_cocos_render_text("Hello", "Arial", 24, 1 | (1 << 4), 0, 0, bmp));
    TEST_CHECK(bmp.width > 0 && bmp.height > 0);
    TEST_CHECK(bmp.pixels.size() == (size_t)bmp.width * (size_t)bmp.height * 4u);
    TEST_CHECK(text_has_nonzero_alpha(bmp));
    TEST_CHECK(text_is_premultiplied_white(bmp));
    const int single_h = bmp.height;
    TEST_CHECK(single_h > 0);

    /* Empty text is refactored to a single space line. */
    CocosTextBitmap empty_bmp;
    TEST_CHECK(talos_cocos_render_text("", "Arial", 24, 1 | (1 << 4), 0, 0, empty_bmp));
    TEST_CHECK(empty_bmp.width > 0 && empty_bmp.height > 0);
    TEST_CHECK(empty_bmp.height == single_h);

    /* Newlines: explicit break doubles height, leading/trailing newline become space. */
    CocosTextBitmap a_bmp;
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 1 | (1 << 4), 0, 0, a_bmp));
    TEST_CHECK(a_bmp.width > 0 && a_bmp.height > 0);
    const int lh = a_bmp.height;
    CocosTextBitmap two_line;
    TEST_CHECK(talos_cocos_render_text("AB\nCD", "Arial", 24, 1 | (1 << 4), 0, 0, two_line));
    TEST_CHECK(two_line.height == 2 * lh);
    CocosTextBitmap trailing_nl;
    TEST_CHECK(talos_cocos_render_text("AB\n", "Arial", 24, 1 | (1 << 4), 0, 0, trailing_nl));
    TEST_CHECK(trailing_nl.height == lh);
    CocosTextBitmap leading_nl;
    TEST_CHECK(talos_cocos_render_text("\nAB", "Arial", 24, 1 | (1 << 4), 0, 0, leading_nl));
    TEST_CHECK(leading_nl.height == lh);

    /* Wrapping (one codepoint per line when narrower than a glyph) and clipping. */
    CocosTextBitmap wrap_bmp;
    TEST_CHECK(talos_cocos_render_text("abc", "Arial", 24, 1 | (1 << 4), 1, 0, wrap_bmp));
    TEST_CHECK(wrap_bmp.width == 1);
    TEST_CHECK(wrap_bmp.height == 3 * lh);
    CocosTextBitmap clip_bmp;
    TEST_CHECK(talos_cocos_render_text("abc", "Arial", 24, 1 | (1 << 4), 1, lh, clip_bmp));
    TEST_CHECK(clip_bmp.width == 1);
    TEST_CHECK(clip_bmp.height == lh);

    /* Vertical alignment (only when max_height > total_height). */
    const int big_h = 4 * lh;
    CocosTextBitmap vtop, vcenter, vbottom;
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 1 | (1 << 4), 0, big_h, vtop));
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 1 | (3 << 4), 0, big_h, vcenter));
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 1 | (2 << 4), 0, big_h, vbottom));
    TEST_CHECK(vtop.height == big_h && vcenter.height == big_h && vbottom.height == big_h);
    const int vtop_first = text_first_nonzero_row(vtop);
    const int vtop_last = text_last_nonzero_row(vtop);
    const int vcenter_first = text_first_nonzero_row(vcenter);
    const int vbottom_first = text_first_nonzero_row(vbottom);
    const int vbottom_last = text_last_nonzero_row(vbottom);
    TEST_CHECK(vtop_first >= 0 && vcenter_first >= 0 && vbottom_first >= 0);
    TEST_CHECK(vtop_first < vcenter_first && vcenter_first < vbottom_first);
    TEST_CHECK(vbottom_last > vtop_last + 2 * lh);

    /* Horizontal alignment: left(1), center(3), right(2). */
    const int w_single = a_bmp.width;
    TEST_CHECK(w_single > 0);
    const int wide_w = 4 * w_single;
    CocosTextBitmap hleft, hcenter, hright;
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 1 | (1 << 4), wide_w, 0, hleft));
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 3 | (1 << 4), wide_w, 0, hcenter));
    TEST_CHECK(talos_cocos_render_text("A", "Arial", 24, 2 | (1 << 4), wide_w, 0, hright));
    TEST_CHECK(hleft.width == wide_w && hcenter.width == wide_w && hright.width == wide_w);
    const int hleft_first = text_first_nonzero_col(hleft);
    const int hleft_last = text_last_nonzero_col(hleft);
    const int hcenter_first = text_first_nonzero_col(hcenter);
    const int hcenter_last = text_last_nonzero_col(hcenter);
    const int hright_first = text_first_nonzero_col(hright);
    const int hright_last = text_last_nonzero_col(hright);
    TEST_CHECK(hleft_first >= 0 && hcenter_first >= 0 && hright_first >= 0);
    TEST_CHECK(hleft_first < hcenter_first && hcenter_first < hright_first);
    TEST_CHECK(hleft_last < hcenter_last && hcenter_last < hright_last);
    TEST_CHECK(hright_last >= wide_w - w_single / 2);

    /* Asset font resolution: <assets_dir>/fonts/<name>. */
    std::string tmp = make_temp_dir("talos_cocos_text_assets");
    TEST_CHECK(::mkdir((tmp + "/assets").c_str(), 0755) == 0);
    TEST_CHECK(::mkdir((tmp + "/assets/fonts").c_str(), 0755) == 0);
    TEST_CHECK(copy_file_bytes("tests/fixtures/test_font.ttf", tmp + "/assets/fonts/test.ttf"));
    unsetenv("TALOS_FONT_PATH");
    s.assets_dir = tmp + "/assets";
    s.apk_path.clear();
    CocosTextBitmap asset_bmp;
    TEST_CHECK(talos_cocos_render_text("A", "test.ttf", 20, 1 | (1 << 4), 0, 0, asset_bmp));
    TEST_CHECK(asset_bmp.width > 0 && asset_bmp.height > 0);
    TEST_CHECK(text_has_nonzero_alpha(asset_bmp));
    TEST_CHECK(text_is_premultiplied_white(asset_bmp));
    s.assets_dir.clear();

    /* Missing font: no env override, no asset, no system fonts in image. */
    CocosTextBitmap missing_bmp;
    TEST_CHECK(!talos_cocos_render_text("A", "definitely_missing.ttf", 20, 1 | (1 << 4), 0, 0,
                                        missing_bmp));
    TEST_CHECK(missing_bmp.width == 0 && missing_bmp.height == 0 && missing_bmp.pixels.empty());

    rm_rf_dir(tmp.c_str());
    if (prev_font_env) {
        setenv("TALOS_FONT_PATH", prev_font.c_str(), 1);
    } else {
        unsetenv("TALOS_FONT_PATH");
    }
    m2_runtime_reset_state();
    std::printf("[PASS] test_cocos_text_rasterizer\n");
}

static void test_cocos2dx_audio_hooks(void) {
    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();

    m4_audio_config_t acfg{};
    acfg.backend = M4_AUDIO_SDL2_DUMMY;
    acfg.sample_rate_hz = 44100;
    acfg.channels = 2;
    acfg.buffer_frames = 512;
    acfg.muted = 0;
    TEST_CHECK(m4_audio_init(&acfg) == 0);
    TEST_CHECK(m4_audio_is_initialized() == 1);
    TEST_CHECK(m4_sound_is_initialized() == 1);
    m4_sound_set_sources("tests/fixtures", nullptr);

    std::string tmp = make_temp_dir("talos_m2_cocos_audio");
    s.runtime_mode = M2_RUNTIME_COCOS2DX;
    s.activity_class = "org/cocos2dx/lib/Cocos2dxActivity";
    s.package_name = "com.test.cocos";
    s.data_dir = tmp + "/data";
    s.files_dir = s.data_dir + "/files";
    s.cache_dir = s.data_dir + "/cache";
    s.ext_files_dir = s.data_dir + "/external_files";
    s.ext_cache_dir = s.data_dir + "/external_cache";

    auto vm = std::unique_ptr<jnivm::VM>(new jnivm::VM(true, false));
    vm->initialize();
    auto env = vm->GetEnv();
    TEST_CHECK(env != nullptr);
    m2_register_all_classes(env.get());
    JNIEnv *jenv = env->GetJNIEnv();
    TEST_CHECK(jenv != nullptr);

    jclass act_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxActivity");
    TEST_CHECK(act_cls != nullptr);
    jmethodID m_bgm_get_vol = jenv->GetStaticMethodID(act_cls, "getBackgroundMusicVolume", "()F");
    jmethodID m_bgm_set_vol = jenv->GetStaticMethodID(act_cls, "setBackgroundMusicVolume", "(F)V");
    jmethodID m_bgm_preload =
        jenv->GetStaticMethodID(act_cls, "preloadBackgroundMusic", "(Ljava/lang/String;)V");
    jmethodID m_bgm_play =
        jenv->GetStaticMethodID(act_cls, "playBackgroundMusic", "(Ljava/lang/String;Z)V");
    jmethodID m_bgm_stop = jenv->GetStaticMethodID(act_cls, "stopBackgroundMusic", "()V");
    jmethodID m_bgm_pause = jenv->GetStaticMethodID(act_cls, "pauseBackgroundMusic", "()V");
    jmethodID m_bgm_resume = jenv->GetStaticMethodID(act_cls, "resumeBackgroundMusic", "()V");
    jmethodID m_bgm_rewind = jenv->GetStaticMethodID(act_cls, "rewindBackgroundMusic", "()V");
    jmethodID m_bgm_is_playing =
        jenv->GetStaticMethodID(act_cls, "isBackgroundMusicPlaying", "()Z");
    jmethodID m_eff_get_vol = jenv->GetStaticMethodID(act_cls, "getEffectsVolume", "()F");
    jmethodID m_eff_set_vol = jenv->GetStaticMethodID(act_cls, "setEffectsVolume", "(F)V");
    jmethodID m_eff_play = jenv->GetStaticMethodID(act_cls, "playEffect", "(Ljava/lang/String;ZFF)I");
    jmethodID m_eff_stop = jenv->GetStaticMethodID(act_cls, "stopEffect", "(I)V");
    jmethodID m_eff_pause = jenv->GetStaticMethodID(act_cls, "pauseEffect", "(I)V");
    jmethodID m_eff_resume = jenv->GetStaticMethodID(act_cls, "resumeEffect", "(I)V");
    jmethodID m_eff_set_voice_vol = jenv->GetStaticMethodID(act_cls, "setEffectVolume", "(IF)V");
    jmethodID m_eff_set_rate = jenv->GetStaticMethodID(act_cls, "setEffectRate", "(IF)V");
    jmethodID m_eff_preload =
        jenv->GetStaticMethodID(act_cls, "preloadEffect", "(Ljava/lang/String;)V");
    jmethodID m_eff_unload = jenv->GetStaticMethodID(act_cls, "unloadEffect", "(Ljava/lang/String;)V");
    jmethodID m_eff_stop_all = jenv->GetStaticMethodID(act_cls, "stopAllEffects", "()V");
    jmethodID m_eff_pause_all = jenv->GetStaticMethodID(act_cls, "pauseAllEffects", "()V");
    jmethodID m_eff_resume_all = jenv->GetStaticMethodID(act_cls, "resumeAllEffects", "()V");
    TEST_CHECK(m_bgm_get_vol && m_bgm_set_vol && m_bgm_preload && m_bgm_play && m_bgm_stop &&
               m_bgm_pause && m_bgm_resume && m_bgm_rewind && m_bgm_is_playing);
    TEST_CHECK(m_eff_get_vol && m_eff_set_vol && m_eff_play && m_eff_stop && m_eff_pause &&
               m_eff_resume && m_eff_set_voice_vol && m_eff_set_rate && m_eff_preload &&
               m_eff_unload && m_eff_stop_all && m_eff_pause_all && m_eff_resume_all);

    /* Background music volume hooks forward to m4_sound (default 0.5, clamped [0,1]). */
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_bgm_get_vol) == 0.5f);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_set_vol, (jfloat)2.0f);
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_bgm_get_vol) == 1.0f);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_set_vol, (jfloat)-1.0f);
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_bgm_get_vol) == 0.0f);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_set_vol, (jfloat)0.5f);
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_bgm_get_vol) == 0.5f);

    /* Background music transport hooks. */
    jstring j_tone = jenv->NewStringUTF("tone_440.ogg");
    TEST_CHECK(j_tone != nullptr);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_preload, j_tone);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_play, j_tone, JNI_TRUE);
    TEST_CHECK(jenv->CallStaticBooleanMethod(act_cls, m_bgm_is_playing) == JNI_TRUE);
    {
        m4_sound_stats_t st{};
        m4_sound_get_stats(&st);
        TEST_CHECK(st.bgm_loaded == 1);
        TEST_CHECK(st.bgm_playing == 1);
        TEST_CHECK(st.bgm_looping == 1);
        TEST_CHECK(st.bgm_frames > 0);
    }
    jenv->CallStaticVoidMethod(act_cls, m_bgm_pause);
    TEST_CHECK(jenv->CallStaticBooleanMethod(act_cls, m_bgm_is_playing) == JNI_FALSE);
    {
        m4_sound_stats_t st{};
        m4_sound_get_stats(&st);
        TEST_CHECK(st.bgm_paused == 1);
    }
    jenv->CallStaticVoidMethod(act_cls, m_bgm_resume);
    TEST_CHECK(jenv->CallStaticBooleanMethod(act_cls, m_bgm_is_playing) == JNI_TRUE);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_rewind);
    TEST_CHECK(jenv->CallStaticBooleanMethod(act_cls, m_bgm_is_playing) == JNI_TRUE);
    jenv->CallStaticVoidMethod(act_cls, m_bgm_stop);
    TEST_CHECK(jenv->CallStaticBooleanMethod(act_cls, m_bgm_is_playing) == JNI_FALSE);

    /* Effect volume hooks. */
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_eff_get_vol) == 0.5f);
    jenv->CallStaticVoidMethod(act_cls, m_eff_set_vol, (jfloat)2.0f);
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_eff_get_vol) == 1.0f);
    jenv->CallStaticVoidMethod(act_cls, m_eff_set_vol, (jfloat)0.5f);
    TEST_CHECK(jenv->CallStaticFloatMethod(act_cls, m_eff_get_vol) == 0.5f);

    /* Effect playback and per-voice hooks. */
    jint h = jenv->CallStaticIntMethod(act_cls, m_eff_play, j_tone, JNI_FALSE, (jfloat)1.0f,
                                       (jfloat)1.0f);
    TEST_CHECK(h > 0);
    {
        m4_sound_stats_t st{};
        m4_sound_get_stats(&st);
        TEST_CHECK(st.active_effects >= 1);
    }
    jenv->CallStaticVoidMethod(act_cls, m_eff_pause, h);
    jenv->CallStaticVoidMethod(act_cls, m_eff_resume, h);
    jenv->CallStaticVoidMethod(act_cls, m_eff_set_voice_vol, h, (jfloat)0.25f);
    jenv->CallStaticVoidMethod(act_cls, m_eff_set_rate, h, (jfloat)1.5f);
    jenv->CallStaticVoidMethod(act_cls, m_eff_stop, h);
    {
        m4_sound_stats_t st{};
        m4_sound_get_stats(&st);
        TEST_CHECK(st.active_effects == 0);
    }

    /* Missing effect returns -1; preload/unload/stop-all hooks are safe. */
    jstring j_missing = jenv->NewStringUTF("missing.ogg");
    TEST_CHECK(j_missing != nullptr);
    TEST_CHECK(jenv->CallStaticIntMethod(act_cls, m_eff_play, j_missing, JNI_FALSE, (jfloat)1.0f,
                                         (jfloat)1.0f) == -1);
    jenv->CallStaticVoidMethod(act_cls, m_eff_preload, j_tone);
    jint h2 = jenv->CallStaticIntMethod(act_cls, m_eff_play, j_tone, JNI_TRUE, (jfloat)1.0f,
                                        (jfloat)1.0f);
    TEST_CHECK(h2 > 0);
    jenv->CallStaticVoidMethod(act_cls, m_eff_pause_all);
    jenv->CallStaticVoidMethod(act_cls, m_eff_resume_all);
    jenv->CallStaticVoidMethod(act_cls, m_eff_stop_all);
    {
        m4_sound_stats_t st{};
        m4_sound_get_stats(&st);
        TEST_CHECK(st.active_effects == 0);
    }
    jenv->CallStaticVoidMethod(act_cls, m_eff_unload, j_tone);

    vm.reset();
    m4_audio_shutdown();
    TEST_CHECK(m4_audio_is_initialized() == 0);
    TEST_CHECK(m4_sound_is_initialized() == 0);

    m2_runtime_reset_state();
    check_state_defaults(s);
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_audio_hooks\n");
}

static void test_sensor_callback_copy_and_reset(void) {
    std::string tmp = make_temp_dir("talos_m2_sensor_cb");
    std::string data_dir = tmp + "/data";
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.sensor";
    cfg.frames = 1;
    cfg.poll_sensor_sample = sentinel_poll_sensor_sample;

    M2RuntimeState &s = m2_runtime_state();
    m2_runtime_reset_state();

    /* Init copies the sensor callback into runtime state. */
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(s.poll_sensor_sample == sentinel_poll_sensor_sample);
    float xyz[3] = {0.0f, 0.0f, 0.0f};
    int64_t ts = 0;
    TEST_CHECK(s.poll_sensor_sample(M2_SENSOR_ACCELEROMETER, xyz, &ts) == 0);
    TEST_CHECK(xyz[0] == 0.25f && xyz[1] == -1.5f && xyz[2] == 9.75f);
    TEST_CHECK(ts == 123456789LL);
    TEST_CHECK(s.poll_sensor_sample(M2_SENSOR_GYROSCOPE, xyz, &ts) == -1);

    /* Shutdown/reset clears it. */
    jni_m2_shutdown();
    check_state_defaults(s);
    TEST_CHECK(s.poll_sensor_sample == nullptr);

    /* Init without a callback leaves it null; reset clears a direct mutation. */
    cfg.poll_sensor_sample = nullptr;
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(s.poll_sensor_sample == nullptr);
    jni_m2_shutdown();

    s.poll_sensor_sample = sentinel_poll_sensor_sample;
    m2_runtime_reset_state();
    TEST_CHECK(s.poll_sensor_sample == nullptr);
    check_state_defaults(s);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_sensor_callback_copy_and_reset\n");
}

int main(void) {
    test_reset_before_init_is_safe();
    test_reset_state_restores_all_fields();
    test_request_quit_public_api();
    test_wrapper_ext_api_surface();
    test_reset_m2_class_globals_audit();
    test_sdk_int_hook_tracks_state();
    test_sensor_callback_copy_and_reset();
    test_repeated_jni_init_shutdown_cycles();
    test_cocos2dx_state_and_hooks();
    test_cocos2dx_init_defaults();
    test_cocos_text_rasterizer();
    test_cocos2dx_audio_hooks();
    std::printf("ALL TALOS M2 STATE TESTS PASSED\n");
    return 0;
}
