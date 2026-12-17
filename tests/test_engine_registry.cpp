#include "test_util.h"
#include "loader/apk_inspect.h"
#include "loader/m2_runtime.h"
#include "loader/talos_engine.h"
#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"

#include <cstdio>
#include <cstring>
#include <jnivm.h>
#include <memory>
#include <mutex>
#include <string>

static bool class_has_method(const std::shared_ptr<jnivm::Class> &cl, const char *name) {
    if (!cl || !name) return false;
    std::lock_guard<std::recursive_mutex> lock(cl->mtx);
    for (const auto &m : cl->methods) {
        if (m && m->name == name) return true;
    }
    return false;
}

static bool has_single_frames_token(const char *msg) {
    if (!msg || std::strchr(msg, '%') != nullptr) return false;
    const char *first = std::strstr(msg, "{frames}");
    if (!first) return false;
    return std::strstr(first + 8, "{frames}") == nullptr;
}

/* Rewrites a plain-text pass message back into printf form to pin the exact
 * output bytes the runtime produced before the format-string removal. */
static std::string pass_message_printf_form(const char *msg) {
    std::string s(msg ? msg : "");
    size_t pos = s.find("{frames}");
    TEST_CHECK(pos != std::string::npos);
    s.replace(pos, 8, "%d");
    return s;
}

static void test_engine_lookup_by_id(void) {
    const talos_engine_desc_t *unity = talos_engine_find("unity");
    const talos_engine_desc_t *native = talos_engine_find("native_activity");
    const talos_engine_desc_t *cocos = talos_engine_find("cocos2dx");
    const talos_engine_desc_t *sdl = talos_engine_find("sdl");
    TEST_CHECK(unity && native && cocos && sdl);

    TEST_CHECK(unity->mode == M2_RUNTIME_UNITY);
    TEST_CHECK(unity->apk_kind == APK_ENGINE_UNITY);
    TEST_CHECK(unity->label && std::strcmp(unity->label, "UnityPlayer") == 0);
    TEST_CHECK(unity->default_activity &&
               std::strcmp(unity->default_activity, "com/unity3d/player/UnityPlayerActivity") == 0);
    TEST_CHECK(unity->auto_select == 0);
    TEST_CHECK(unity->register_classes && unity->hook_classes && unity->instantiate && unity->boot);
    TEST_CHECK(unity->default_libs != nullptr && unity->default_lib_count == 3);
    TEST_CHECK(std::strcmp(unity->default_libs[0], "libmain.so") == 0);
    TEST_CHECK(std::strcmp(unity->default_libs[1], "libunity.so") == 0);
    TEST_CHECK(std::strcmp(unity->default_libs[2], "libil2cpp.so") == 0);
    TEST_CHECK(unity->default_lib_dir == nullptr);
    TEST_CHECK(has_single_frames_token(unity->m2_pass_message));
    TEST_CHECK(pass_message_printf_form(unity->m2_pass_message) ==
               "[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
               "and %d nativeRender() frame(s) succeeded!\n");

    TEST_CHECK(native->mode == M2_RUNTIME_NATIVE_ACTIVITY);
    TEST_CHECK(native->apk_kind == APK_ENGINE_NATIVE_ACTIVITY);
    TEST_CHECK(native->label && std::strcmp(native->label, "NativeActivity") == 0);
    TEST_CHECK(native->default_activity &&
               std::strcmp(native->default_activity, "android/app/NativeActivity") == 0);
    TEST_CHECK(native->auto_select == 1);
    TEST_CHECK(native->register_classes == nullptr && native->hook_classes == nullptr);
    TEST_CHECK(native->instantiate && native->boot);
    TEST_CHECK(native->default_libs == nullptr && native->default_lib_count == 0);
    TEST_CHECK(native->default_lib_dir == nullptr);
    TEST_CHECK(has_single_frames_token(native->m2_pass_message));
    TEST_CHECK(pass_message_printf_form(native->m2_pass_message) ==
               "[M2] PASS: NativeActivity boot and %d frame(s) succeeded!\n");

    TEST_CHECK(cocos->mode == M2_RUNTIME_COCOS2DX);
    TEST_CHECK(cocos->apk_kind == APK_ENGINE_COCOS2DX);
    TEST_CHECK(cocos->label && std::strcmp(cocos->label, "Cocos2d-x") == 0);
    TEST_CHECK(cocos->default_activity &&
               std::strcmp(cocos->default_activity, "org/cocos2dx/lib/Cocos2dxActivity") == 0);
    TEST_CHECK(cocos->auto_select == 1);
    TEST_CHECK(cocos->register_classes && cocos->hook_classes && cocos->instantiate && cocos->boot);
    TEST_CHECK(cocos->default_libs == nullptr && cocos->default_lib_count == 0);
    TEST_CHECK(cocos->default_lib_dir == nullptr);
    TEST_CHECK(has_single_frames_token(cocos->m2_pass_message));
    TEST_CHECK(pass_message_printf_form(cocos->m2_pass_message) ==
               "[M2] PASS: Cocos2d-x boot and %d nativeRender() frame(s) succeeded!\n");

    TEST_CHECK(sdl->mode == M2_RUNTIME_SDL);
    TEST_CHECK(sdl->apk_kind == APK_ENGINE_SDL);
    TEST_CHECK(sdl->label && std::strcmp(sdl->label, "SDL") == 0);
    TEST_CHECK(sdl->default_activity &&
               std::strcmp(sdl->default_activity, "org/libsdl/app/SDLActivity") == 0);
    TEST_CHECK(sdl->auto_select == 0);
    TEST_CHECK(sdl->register_classes == nullptr && sdl->hook_classes == nullptr);
    TEST_CHECK(sdl->instantiate == nullptr && sdl->boot == nullptr);
    TEST_CHECK(sdl->default_libs == nullptr && sdl->default_lib_count == 0);
    TEST_CHECK(sdl->default_lib_dir == nullptr);
    TEST_CHECK(sdl->m2_pass_message == nullptr);

    TEST_CHECK(talos_engine_find("bogus") == nullptr);
    TEST_CHECK(talos_engine_find("") == nullptr);
    TEST_CHECK(talos_engine_find(nullptr) == nullptr);

    std::printf("[PASS] test_engine_lookup_by_id\n");
}

static void test_engine_lookup_mode_and_kind(void) {
    TEST_CHECK(talos_engine_find_mode(M2_RUNTIME_UNITY) == talos_engine_find("unity"));
    TEST_CHECK(talos_engine_find_mode(M2_RUNTIME_NATIVE_ACTIVITY) ==
               talos_engine_find("native_activity"));
    TEST_CHECK(talos_engine_find_mode(M2_RUNTIME_COCOS2DX) == talos_engine_find("cocos2dx"));
    TEST_CHECK(talos_engine_find_mode(M2_RUNTIME_SDL) == talos_engine_find("sdl"));
    TEST_CHECK(talos_engine_find_mode((m2_runtime_mode_t)99) == nullptr);

    TEST_CHECK(talos_engine_find_apk_kind(APK_ENGINE_UNITY) == talos_engine_find("unity"));
    TEST_CHECK(talos_engine_find_apk_kind(APK_ENGINE_NATIVE_ACTIVITY) ==
               talos_engine_find("native_activity"));
    TEST_CHECK(talos_engine_find_apk_kind(APK_ENGINE_SDL) == talos_engine_find("sdl"));
    TEST_CHECK(talos_engine_find_apk_kind(APK_ENGINE_COCOS2DX) == talos_engine_find("cocos2dx"));
    TEST_CHECK(talos_engine_find_apk_kind(APK_ENGINE_UNKNOWN) == nullptr);

    std::printf("[PASS] test_engine_lookup_mode_and_kind\n");
}

static void test_engine_table_integrity(void) {
    size_t n = talos_engine_count();
    TEST_CHECK(n == 4);
    TEST_CHECK(talos_engine_default() == talos_engine_find("unity"));
    for (size_t i = 0; i < n; i++) {
        const talos_engine_desc_t *e = talos_engine_at(i);
        TEST_CHECK(e != nullptr);
        TEST_CHECK(e->id != nullptr && e->label != nullptr && e->default_activity != nullptr);
        TEST_CHECK(e->default_lib_count == 0 || e->default_libs != nullptr);
        TEST_CHECK(e->m2_pass_message == nullptr ||
                   has_single_frames_token(e->m2_pass_message));
        for (size_t j = i + 1; j < n; j++) {
            const talos_engine_desc_t *o = talos_engine_at(j);
            TEST_CHECK(o != nullptr);
            TEST_CHECK(std::strcmp(e->id, o->id) != 0);
            TEST_CHECK(e->mode != o->mode);
            TEST_CHECK(e->apk_kind != o->apk_kind);
        }
    }
    TEST_CHECK(talos_engine_at(talos_engine_count()) == nullptr);

    std::printf("[PASS] test_engine_table_integrity\n");
}

static void test_engine_init_rejects_unknown_mode(void) {
    m2_config_t cfg{};
    cfg.runtime_mode = (m2_runtime_mode_t)42;
    TEST_CHECK(jni_m2_init(&cfg) == -1);
    TEST_CHECK(jni_m2_get_javavm_softfp() == nullptr);

    std::printf("[PASS] test_engine_init_rejects_unknown_mode\n");
}

static void test_engine_init_defaults_per_mode(void) {
    std::string tmp = make_temp_dir("talos_engine_init");
    std::string data = tmp + "/data";

    /* Unity: default activity plus UnityPlayer/Activity singletons. */
    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_UNITY;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        M2RuntimeState &s = m2_runtime_state();
        TEST_CHECK(s.activity_class == "com/unity3d/player/UnityPlayerActivity");
        TEST_CHECK(s.activity != nullptr);
        TEST_CHECK(s.unity_player != nullptr);
        TEST_CHECK(s.native_activity == nullptr);
        TEST_CHECK(m2_get_unity_player_obj() != nullptr);
        TEST_CHECK(m2_get_activity_obj() != nullptr);
        jni_m2_shutdown();
    }

    /* NativeActivity: default activity plus native_activity singleton only. */
    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        M2RuntimeState &s = m2_runtime_state();
        TEST_CHECK(s.activity_class == "android/app/NativeActivity");
        TEST_CHECK(s.native_activity != nullptr);
        TEST_CHECK(s.activity == nullptr);
        TEST_CHECK(s.unity_player == nullptr);
        jni_m2_shutdown();
    }

    /* Cocos2d-x: default activity plus native_activity singleton only. */
    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        M2RuntimeState &s = m2_runtime_state();
        TEST_CHECK(s.activity_class == "org/cocos2dx/lib/Cocos2dxActivity");
        TEST_CHECK(s.native_activity != nullptr);
        TEST_CHECK(s.activity == nullptr);
        TEST_CHECK(s.unity_player == nullptr);
        jni_m2_shutdown();
    }

    /* SDL: metadata-only descriptor -> default activity, no instantiated objects,
     * and boot fails cleanly because the descriptor has no boot implementation. */
    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_SDL;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        M2RuntimeState &s = m2_runtime_state();
        TEST_CHECK(s.activity_class == "org/libsdl/app/SDLActivity");
        TEST_CHECK(s.native_activity == nullptr);
        TEST_CHECK(s.activity == nullptr);
        TEST_CHECK(s.unity_player == nullptr);
        so_module fake{};
        TEST_CHECK(jni_m2_boot_and_run(&fake, 1, &cfg) == -1);
        jni_m2_shutdown();
    }

    /* Explicit activity_class override is normalized (dots -> slashes). */
    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_UNITY;
        cfg.data_dir = data.c_str();
        cfg.activity_class = "com.vendor.MainActivity";
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        M2RuntimeState &s = m2_runtime_state();
        TEST_CHECK(s.activity_class == "com/vendor/MainActivity");
        jni_m2_shutdown();
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_engine_init_defaults_per_mode\n");
}

static void test_engine_class_registration_gated_by_mode(void) {
    std::string tmp = make_temp_dir("talos_engine_gating");
    std::string data = tmp + "/data";

    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_UNITY;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        jnivm::ENV *env = m2_get_cpp_env();
        TEST_CHECK(env != nullptr);
        TEST_CHECK(class_has_method(env->GetClass("com/unity3d/player/UnityPlayer"), "getSettings"));
        TEST_CHECK(!class_has_method(env->GetClass("org/cocos2dx/lib/Cocos2dxActivity"),
                                     "getCocos2dxPackageName"));
        jni_m2_shutdown();
    }

    {
        m2_config_t cfg{};
        cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
        cfg.data_dir = data.c_str();
        TEST_CHECK(jni_m2_init(&cfg) == 0);
        jnivm::ENV *env = m2_get_cpp_env();
        TEST_CHECK(env != nullptr);
        TEST_CHECK(class_has_method(env->GetClass("org/cocos2dx/lib/Cocos2dxActivity"),
                                    "getCocos2dxPackageName"));
        TEST_CHECK(!class_has_method(env->GetClass("com/unity3d/player/UnityPlayer"), "getSettings"));
        jni_m2_shutdown();
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_engine_class_registration_gated_by_mode\n");
}

int main(void) {
    test_engine_lookup_by_id();
    test_engine_lookup_mode_and_kind();
    test_engine_table_integrity();
    test_engine_init_rejects_unknown_mode();
    test_engine_init_defaults_per_mode();
    test_engine_class_registration_gated_by_mode();
    std::printf("ALL TALOS ENGINE REGISTRY TESTS PASSED\n");
    return 0;
}
