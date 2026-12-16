#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "test_util.h"

#include <cstdio>
#include <cstring>
#include <jnivm.h>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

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

int main(void) {
    test_reset_before_init_is_safe();
    test_reset_state_restores_all_fields();
    test_reset_m2_class_globals_audit();
    test_sdk_int_hook_tracks_state();
    test_repeated_jni_init_shutdown_cycles();
    test_cocos2dx_state_and_hooks();
    test_cocos2dx_init_defaults();
    std::printf("ALL TALOS M2 STATE TESTS PASSED\n");
    return 0;
}
