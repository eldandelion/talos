#include "jni/android_classes_m2_internal.hpp"
#include "engines/cocos2dx/cocos_text_m2.hpp"
#include "engines/talos_engine_packs.hpp"
#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_sound.h"
#include "loader/m5_input.h"
#include "loader/talos_defaults.h"
#include "loader/talos_engine.h"

#include <jnivm.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {

const char *const k_cocos_prefs_bucket = "cocos2dxprefs";

struct JavaCocos2dxRenderer : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxHelper : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxUserDefault : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxBitmap : jnivm::Extends<jnivm::Object> {};
struct JavaCocos2dxGLSurfaceView : jnivm::Extends<jnivm::Object> {};
struct JavaMessageRunInUIThread : jnivm::Extends<jnivm::Object> {
    void execute() {}
};

typedef jint (ABI_SOFTFP *cocos_jni_onload_fn)(JavaVM *, void *);
typedef void (ABI_SOFTFP *cocos_native_init_fn)(JNIEnv *, jclass, jint, jint);
typedef void (ABI_SOFTFP *cocos_native_render_fn)(JNIEnv *, jclass);
typedef void (ABI_SOFTFP *cocos_native_resize_fn)(JNIEnv *, jclass, jint, jint);
typedef void (ABI_SOFTFP *cocos_native_void_fn)(JNIEnv *, jclass);
typedef void (ABI_SOFTFP *cocos_native_touch_fn)(JNIEnv *, jclass, jint, jfloat, jfloat);
typedef void (ABI_SOFTFP *cocos_native_touches_multi_fn)(JNIEnv *, jclass, jintArray, jfloatArray, jfloatArray);
typedef jboolean (ABI_SOFTFP *cocos_native_keydown_fn)(JNIEnv *, jclass, jint);
typedef void (ABI_SOFTFP *cocos_native_string_fn)(JNIEnv *, jclass, jstring);
typedef void (ABI_SOFTFP *cocos_native_bitmap_dc_fn)(JNIEnv *, jclass, jint, jint, jbyteArray);

cocos_native_bitmap_dc_fn g_native_bitmap_dc = nullptr;
struct CocosBitmapDcGuard {
    ~CocosBitmapDcGuard() { g_native_bitmap_dc = nullptr; }
};

typedef void *(ABI_SOFTFP *cocos_egl_get_display_fn)(void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_initialize_fn)(void *, int *, int *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_choose_config_fn)(void *, const int *, void **, int, int *);
typedef void *(ABI_SOFTFP *cocos_egl_create_window_surface_fn)(void *, void *, void *, const int *);
typedef void *(ABI_SOFTFP *cocos_egl_create_context_fn)(void *, void *, void *, const int *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_make_current_fn)(void *, void *, void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_swap_buffers_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_destroy_surface_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_destroy_context_fn)(void *, void *);
typedef unsigned int (ABI_SOFTFP *cocos_egl_terminate_fn)(void *);
typedef int (ABI_SOFTFP *cocos_egl_get_error_fn)(void);

void cocos_clear_jni_exception(JNIEnv *jenv, const char *step) {
    if (jenv && jenv->ExceptionCheck()) {
        std::fprintf(stderr, "[Cocos2dx] Pending JNI exception after %s:\n", step);
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
    }
}

int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

struct CocosEgl {
    void *dpy = nullptr;
    void *surface = nullptr;
    void *context = nullptr;
    bool  initialized = false;
    cocos_egl_make_current_fn    make_current = nullptr;
    cocos_egl_destroy_surface_fn destroy_surface = nullptr;
    cocos_egl_destroy_context_fn destroy_context = nullptr;
    cocos_egl_terminate_fn       terminate = nullptr;

    void cleanup() {
        if (make_current) make_current(dpy, nullptr, nullptr, nullptr);
        if (dpy && surface && destroy_surface) destroy_surface(dpy, surface);
        if (dpy && context && destroy_context) destroy_context(dpy, context);
        if (dpy && terminate) terminate(dpy);
        dpy = nullptr;
        surface = nullptr;
        context = nullptr;
        initialized = false;
    }
    ~CocosEgl() { cleanup(); }
};

bool valid_jni_onload_version(jint v) {
    return v == JNI_VERSION_1_1 || v == JNI_VERSION_1_2 ||
           v == JNI_VERSION_1_4 || v == JNI_VERSION_1_6;
}

} /* namespace */

void register_cocos2dx_types(jnivm::ENV *env) {
    env->GetClass<JavaCocos2dxRenderer>("org/cocos2dx/lib/Cocos2dxRenderer");
    env->GetClass<JavaCocos2dxHelper>("org/cocos2dx/lib/Cocos2dxHelper");
    env->GetClass<JavaCocos2dxUserDefault>("org/cocos2dx/lib/Cocos2dxUserDefault");
    env->GetClass<JavaCocos2dxBitmap>("org/cocos2dx/lib/Cocos2dxBitmap");
    env->GetClass<JavaCocos2dxGLSurfaceView>("org/cocos2dx/lib/Cocos2dxGLSurfaceView");
    env->GetClass<JavaMessageRunInUIThread>("org/cocos2dx/lib/MessageRunInUIThread");
}

void hook_cocos2dx(jnivm::ENV *env) {
    hook_cocos2dx_framework(env);

    auto act_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    act_cl->Hook(env, "getCurrentLanguage",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> { return make_jstr(e, "en"); });
    act_cl->Hook(env, "getCocos2dxPackageName",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().package_name);
                 });
    act_cl->Hook(env, "getFilesDirectory",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().files_dir);
                 });
    act_cl->Hook(env, "getAndroidVersion",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().build_release);
                 });
    act_cl->Hook(env, "getAndroidModel",
                 +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
                     return make_jstr(e, m2_runtime_state().device_model);
                 });

    act_cl->Hook(env, "disableAdManagerPopupDialogs", +[]() {});
    act_cl->Hook(env, "showMessageBox", +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "trackPage", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "showMore", +[]() {});
    act_cl->Hook(env, "requestInAppPurchaseGooglePlay",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "requestInAppPurchaseGooglePlay", +[](std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "requestInAppRestoreGooglePlay", +[]() {});
    act_cl->Hook(env, "requestInAppPurchaseGetJar",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>,
                     std::shared_ptr<jnivm::String>, jint) {});
    act_cl->Hook(env, "enterInGame", +[]() {});
    act_cl->Hook(env, "leaveInGame", +[]() {});
    act_cl->Hook(env, "startAdView", +[]() {});
    act_cl->Hook(env, "stopAdView", +[]() {});
    act_cl->Hook(env, "showInterstitialPromo", +[]() {});
    act_cl->Hook(env, "runInUiThread", +[](std::shared_ptr<JavaMessageRunInUIThread>) {});
    act_cl->Hook(env, "suggestAppRating", +[]() {});
    act_cl->Hook(env, "shareImage",
                 +[](std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>,
                     std::shared_ptr<jnivm::String>) {});
    act_cl->Hook(env, "iapFacebookLike", +[]() {});
    act_cl->Hook(env, "moreFacebookLike", +[]() {});
    act_cl->Hook(env, "iapViewVideo", +[]() {});
    act_cl->Hook(env, "enableAccelerometer", +[]() {});
    act_cl->Hook(env, "disableAccelerometer", +[]() {});
    act_cl->Hook(env, "preloadBackgroundMusic",
                 +[](std::shared_ptr<jnivm::String> path) {
                     m4_sound_bgm_preload(str_or(path).c_str());
                 });
    act_cl->Hook(env, "playBackgroundMusic",
                 +[](std::shared_ptr<jnivm::String> path, jboolean loop) {
                     m4_sound_bgm_play(str_or(path).c_str(), loop != JNI_FALSE);
                 });
    act_cl->Hook(env, "stopBackgroundMusic", +[]() { m4_sound_bgm_stop(); });
    act_cl->Hook(env, "pauseBackgroundMusic", +[]() { m4_sound_bgm_pause(); });
    act_cl->Hook(env, "resumeBackgroundMusic", +[]() { m4_sound_bgm_resume(); });
    act_cl->Hook(env, "rewindBackgroundMusic", +[]() { m4_sound_bgm_rewind(); });
    act_cl->Hook(env, "isBackgroundMusicPlaying",
                 +[]() -> jboolean { return m4_sound_bgm_is_playing() ? JNI_TRUE : JNI_FALSE; });
    act_cl->Hook(env, "getBackgroundMusicVolume",
                 +[]() -> jfloat { return (jfloat)m4_sound_bgm_get_volume(); });
    act_cl->Hook(env, "setBackgroundMusicVolume",
                 +[](jfloat volume) { m4_sound_bgm_set_volume((float)volume); });
    act_cl->Hook(env, "playEffect",
                 +[](std::shared_ptr<jnivm::String> path, jboolean loop, jfloat volume,
                     jfloat pitch) -> jint {
                     return (jint)m4_sound_effect_play(str_or(path).c_str(), loop != JNI_FALSE,
                                                       (float)volume, (float)pitch);
                 });
    act_cl->Hook(env, "stopEffect", +[](jint handle) { m4_sound_effect_stop((int)handle); });
    act_cl->Hook(env, "pauseEffect", +[](jint handle) { m4_sound_effect_pause((int)handle); });
    act_cl->Hook(env, "resumeEffect", +[](jint handle) { m4_sound_effect_resume((int)handle); });
    act_cl->Hook(env, "getEffectsVolume",
                 +[]() -> jfloat { return (jfloat)m4_sound_effect_get_volume(); });
    act_cl->Hook(env, "setEffectsVolume",
                 +[](jfloat volume) { m4_sound_effect_set_volume((float)volume); });
    act_cl->Hook(env, "setEffectVolume", +[](jint handle, jfloat volume) {
        m4_sound_effect_set_voice_volume((int)handle, (float)volume);
    });
    act_cl->Hook(env, "setEffectRate", +[](jint handle, jfloat rate) {
        m4_sound_effect_set_voice_rate((int)handle, (float)rate);
    });
    act_cl->Hook(env, "preloadEffect",
                 +[](std::shared_ptr<jnivm::String> path) {
                     m4_sound_effect_preload(str_or(path).c_str());
                 });
    act_cl->Hook(env, "unloadEffect",
                 +[](std::shared_ptr<jnivm::String> path) {
                     m4_sound_effect_unload(str_or(path).c_str());
                 });
    act_cl->Hook(env, "stopAllEffects", +[]() { m4_sound_effect_stop_all(); });
    act_cl->Hook(env, "pauseAllEffects", +[]() { m4_sound_effect_pause_all(); });
    act_cl->Hook(env, "resumeAllEffects", +[]() { m4_sound_effect_resume_all(); });
    act_cl->Hook(env, "end", +[]() { m2_runtime_state().finishing.store(true); });
    act_cl->Hook(env, "terminateProcess", +[]() {
        std::printf("[Cocos2dx] terminateProcess requested\n");
        m2_runtime_state().quit_requested.store(true);
    });

    auto renderer_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxRenderer");
    renderer_cl->Hook(env, "setAnimationInterval", +[](jdouble) {});

    auto gl_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxGLSurfaceView");
    gl_cl->Hook(env, "openIMEKeyboard", +[]() {});
    gl_cl->Hook(env, "closeIMEKeyboard", +[]() {});

    auto bmp_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
    if (bmp_cl) {
        bmp_cl->Hook(env, "createTextBitmap",
            +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> text,
                std::shared_ptr<jnivm::String> font, jint font_size, jint alignment,
                jint max_width, jint max_height) {
                CocosTextBitmap bmp;
                if (!talos_cocos_render_text(str_or(text), str_or(font), (int)font_size,
                                             (int)alignment, (int)max_width, (int)max_height, bmp)) {
                    return;
                }
                if (!g_native_bitmap_dc) {
                    static std::atomic<bool> warned{false};
                    if (!warned.exchange(true)) {
                        std::fprintf(stderr,
                                     "[Cocos2dx] Warning: nativeInitBitmapDC export not found; bitmap text skipped\n");
                    }
                    return;
                }
                JNIEnv *jenv = static_cast<JNIEnv *>(jni_m2_get_jnienv_softfp());
                if (!jenv || !e) return;
                auto bmp_cls = e->GetClass("org/cocos2dx/lib/Cocos2dxBitmap");
                if (!bmp_cls) return;
                jbyteArray arr = jenv->NewByteArray((jsize)bmp.pixels.size());
                if (!arr) {
                    cocos_clear_jni_exception(jenv, "createTextBitmap NewByteArray");
                    return;
                }
                jenv->SetByteArrayRegion(arr, 0, (jsize)bmp.pixels.size(),
                                         reinterpret_cast<const jbyte *>(bmp.pixels.data()));
                g_native_bitmap_dc(jenv, reinterpret_cast<jclass>(bmp_cls.get()),
                                   (jint)bmp.width, (jint)bmp.height, arr);
                cocos_clear_jni_exception(jenv, "nativeInitBitmapDC");
                jenv->DeleteLocalRef(arr);
            });
    }

    auto ud_cl = env->GetClass("org/cocos2dx/lib/Cocos2dxUserDefault");
    ud_cl->Hook(env, "setIntegerForKey",
                +[](std::shared_ptr<jnivm::String> k, jint v) {
                    m2_prefs_set_int(k_cocos_prefs_bucket, str_or(k).c_str(), (int32_t)v);
                });
    ud_cl->Hook(env, "setFloatForKey",
                +[](std::shared_ptr<jnivm::String> k, jfloat v) {
                    m2_prefs_set_float(k_cocos_prefs_bucket, str_or(k).c_str(), (float)v);
                });
    ud_cl->Hook(env, "setStringForKey",
                +[](std::shared_ptr<jnivm::String> k, std::shared_ptr<jnivm::String> v) {
                    m2_prefs_set_string(k_cocos_prefs_bucket, str_or(k).c_str(), str_or(v).c_str());
                });
    ud_cl->Hook(env, "hasValue", +[](std::shared_ptr<jnivm::String> k) -> jboolean {
        return m2_prefs_contains(k_cocos_prefs_bucket, str_or(k).c_str()) ? JNI_TRUE : JNI_FALSE;
    });
    ud_cl->Hook(env, "getIntegerForKey",
                +[](std::shared_ptr<jnivm::String> k, jint def) -> jint {
                    return (jint)m2_prefs_get_int(k_cocos_prefs_bucket, str_or(k).c_str(), (int32_t)def);
                });
    ud_cl->Hook(env, "getFloatForKey",
                +[](std::shared_ptr<jnivm::String> k, jfloat def) -> jfloat {
                    return (jfloat)m2_prefs_get_float(k_cocos_prefs_bucket, str_or(k).c_str(), (float)def);
                });
    ud_cl->Hook(env, "getStringForKey",
                +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> k,
                    std::shared_ptr<jnivm::String> def) -> std::shared_ptr<jnivm::String> {
                    std::string fallback = str_or(def);
                    return make_jstr(e, m2_prefs_get_string(k_cocos_prefs_bucket,
                                                            str_or(k).c_str(),
                                                            fallback.c_str()));
                });
    ud_cl->Hook(env, "flush", +[]() {
        if (!m2_prefs_flush(k_cocos_prefs_bucket)) {
            std::fprintf(stderr, "[Cocos2dx] Warning: failed to flush user defaults\n");
        }
    });
}

int talos_boot_cocos2dx(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                        void *jnivm_env, void *user_data) {
    if (!mods || mod_count == 0 || !cfg) return -1;
    g_native_bitmap_dc = nullptr;
    CocosBitmapDcGuard bitmap_dc_guard;

    so_module *primary = nullptr;
    for (size_t i = 0; i < mod_count; i++) {
        if (so_symbol(&mods[i], "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit") != 0 ||
            so_symbol(&mods[i], "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender") != 0) {
            primary = &mods[i];
            break;
        }
    }
    if (!primary) {
        std::fprintf(stderr,
                     "[Cocos2dx] FAIL: no module exports Cocos2dxRenderer native methods (nativeInit/nativeRender)\n");
        return -1;
    }

    auto find_export = [&](const char *sym) -> uintptr_t {
        uintptr_t addr = so_symbol(primary, sym);
        if (addr) return addr;
        for (size_t i = 0; i < mod_count; i++) {
            if (&mods[i] == primary) continue;
            addr = so_symbol(&mods[i], sym);
            if (addr) return addr;
        }
        return 0;
    };

    jnivm::ENV *env = jnivm_env ? static_cast<jnivm::ENV *>(jnivm_env) : m2_get_cpp_env();
    if (!env) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: libjnivm environment is not initialized\n");
        return -1;
    }
    JNIEnv *jenv = static_cast<JNIEnv *>(jni_m2_get_jnienv_softfp());
    JavaVM *jvm = static_cast<JavaVM *>(jni_m2_get_javavm_softfp());
    if (!jenv || !jvm) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: JNIEnv/JavaVM unavailable\n");
        return -1;
    }

    auto renderer_cls = env->GetClass("org/cocos2dx/lib/Cocos2dxRenderer");
    auto activity_cls = env->GetClass("org/cocos2dx/lib/Cocos2dxActivity");
    if (!renderer_cls || !activity_cls) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: Cocos2d-x proxy classes are not registered\n");
        return -1;
    }
    jclass renderer_jclazz = reinterpret_cast<jclass>(renderer_cls.get());
    M2RuntimeState &s = m2_runtime_state();
    s.quit_requested.store(false);
    s.finishing.store(false);
    m2_set_rendered_frames(0);

    bool boot_failed = false;
    bool swap_failed = false;
    bool timed_out = false;
    int rendered = 0;
    bool resumed = false;
    CocosEgl egl;
    const int target_frames = (cfg->frames < 0) ? 5 : cfg->frames;
    cocos_native_init_fn native_init = nullptr;
    cocos_native_render_fn native_render = nullptr;
    cocos_native_resize_fn native_resize = nullptr;
    cocos_native_void_fn native_pause = nullptr;
    cocos_native_void_fn native_resume = nullptr;
    cocos_native_touch_fn touches_begin = nullptr;
    cocos_native_touch_fn touches_end = nullptr;
    cocos_native_touches_multi_fn touches_move = nullptr;
    cocos_native_touches_multi_fn touches_cancel = nullptr;
    cocos_native_keydown_fn key_down = nullptr;
    cocos_native_string_fn set_paths = nullptr;
    cocos_egl_swap_buffers_fn swap_buffers = nullptr;
    cocos_egl_get_error_fn get_error = nullptr;

    try {
        /* 1. JNI_OnLoad: primary first (fatal on failure), then auxiliary modules (tolerant). */
        for (int pass = 0; pass < 2 && !boot_failed; pass++) {
            for (size_t i = 0; i < mod_count; i++) {
                so_module *m = &mods[i];
                bool is_primary = (m == primary);
                if ((pass == 0) != is_primary) continue;
                uintptr_t addr = so_symbol(m, "JNI_OnLoad");
                if (!addr) {
                    if (is_primary) {
                        std::fprintf(stderr,
                                     "[Cocos2dx] Warning: %s has no JNI_OnLoad; calling JNI exports directly\n",
                                     m->name);
                    }
                    continue;
                }
                cocos_jni_onload_fn onload = (cocos_jni_onload_fn)addr;
                jint ver = onload(jvm, nullptr);
                std::printf("[Cocos2dx] %s JNI_OnLoad -> 0x%08x\n", m->name, (unsigned)ver);
                cocos_clear_jni_exception(jenv, "JNI_OnLoad");
                if (!valid_jni_onload_version(ver)) {
                    if (is_primary) {
                        std::fprintf(stderr, "[Cocos2dx] FAIL: %s JNI_OnLoad returned 0x%x\n",
                                     m->name, (unsigned)ver);
                        boot_failed = true;
                        break;
                    }
                    std::fprintf(stderr,
                                 "[Cocos2dx] Warning: %s JNI_OnLoad failed (0x%x); continuing\n",
                                 m->name, (unsigned)ver);
                }
            }
        }

        /* 2. Resolve required and optional guest JNI exports. */
        if (!boot_failed) {
            uintptr_t p_init = find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
            uintptr_t p_render = find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
            if (!p_init) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: missing required export %s\n",
                             "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit");
                boot_failed = true;
            } else if (!p_render) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: missing required export %s\n",
                             "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender");
                boot_failed = true;
            } else {
                native_init = (cocos_native_init_fn)p_init;
                native_render = (cocos_native_render_fn)p_render;
                native_resize = (cocos_native_resize_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeResize");
                native_pause = (cocos_native_void_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnPause");
                native_resume = (cocos_native_void_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnResume");
                touches_begin = (cocos_native_touch_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesBegin");
                touches_end = (cocos_native_touch_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesEnd");
                touches_move = (cocos_native_touches_multi_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesMove");
                touches_cancel = (cocos_native_touches_multi_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesCancel");
                key_down = (cocos_native_keydown_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeKeyDown");
                set_paths = (cocos_native_string_fn)find_export("Java_org_cocos2dx_lib_Cocos2dxActivity_nativeSetPaths");
                g_native_bitmap_dc = reinterpret_cast<cocos_native_bitmap_dc_fn>(
                    find_export("Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC"));
            }
        }

        /* 3. EGL setup over the active backend (M3 when use_external_egl, otherwise M2 stub). */
        if (!boot_failed) {
            const bool use_m3 = cfg->use_external_egl != 0;
            auto lookup = [use_m3](const char *name) -> void * {
                uintptr_t a = use_m3 ? m3_graphics_lookup_proc(name) : egl_gles_m2_lookup(name);
                return (void *)a;
            };
            cocos_egl_get_display_fn get_display = (cocos_egl_get_display_fn)lookup("eglGetDisplay");
            cocos_egl_initialize_fn initialize = (cocos_egl_initialize_fn)lookup("eglInitialize");
            cocos_egl_choose_config_fn choose_config = (cocos_egl_choose_config_fn)lookup("eglChooseConfig");
            cocos_egl_create_window_surface_fn create_window_surface =
                (cocos_egl_create_window_surface_fn)lookup("eglCreateWindowSurface");
            cocos_egl_create_context_fn create_context =
                (cocos_egl_create_context_fn)lookup("eglCreateContext");
            egl.make_current = (cocos_egl_make_current_fn)lookup("eglMakeCurrent");
            swap_buffers = (cocos_egl_swap_buffers_fn)lookup("eglSwapBuffers");
            egl.destroy_surface = (cocos_egl_destroy_surface_fn)lookup("eglDestroySurface");
            egl.destroy_context = (cocos_egl_destroy_context_fn)lookup("eglDestroyContext");
            egl.terminate = (cocos_egl_terminate_fn)lookup("eglTerminate");
            get_error = (cocos_egl_get_error_fn)lookup("eglGetError");
            if (!get_display || !initialize || !choose_config || !create_window_surface ||
                !create_context || !egl.make_current || !swap_buffers || !egl.destroy_surface ||
                !egl.destroy_context || !egl.terminate || !get_error) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: incomplete EGL backend symbol set\n");
                boot_failed = true;
            } else {
                const int cfg_attrs[] = {
                    0x3033, 4,          /* EGL_SURFACE_TYPE, EGL_WINDOW_BIT */
                    0x3040, 4,          /* EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT */
                    0x3024, 8,          /* EGL_RED_SIZE */
                    0x3023, 8,          /* EGL_GREEN_SIZE */
                    0x3022, 8,          /* EGL_BLUE_SIZE */
                    0x3021, 8,          /* EGL_ALPHA_SIZE */
                    0x3025, 16,         /* EGL_DEPTH_SIZE */
                    0x3026, 8,          /* EGL_STENCIL_SIZE */
                    TALOS_EGL_NONE
                };
                const int ctx_attrs[] = {0x3098 /* EGL_CONTEXT_CLIENT_VERSION */, 2, TALOS_EGL_NONE};
                int major = 0, minor = 0;
                int num_config = 0;
                void *config = nullptr;

                egl.dpy = get_display(nullptr);
                if (!egl.dpy || !initialize(egl.dpy, &major, &minor) ||
                    !(major > 1 || (major == 1 && minor >= 4))) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL initialize failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!choose_config(egl.dpy, cfg_attrs, &config, 1, &num_config) ||
                           !config || num_config < 1) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL choose config failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!(egl.surface = create_window_surface(egl.dpy, config, nullptr, nullptr))) {
                    std::fprintf(stderr,
                                 "[Cocos2dx] FAIL: EGL create window surface failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!(egl.context = create_context(egl.dpy, config, nullptr, ctx_attrs))) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL create context failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else if (!egl.make_current(egl.dpy, egl.surface, egl.surface, egl.context)) {
                    std::fprintf(stderr, "[Cocos2dx] FAIL: EGL make current failed (err=0x%x)\n",
                                 (unsigned)get_error());
                    boot_failed = true;
                } else {
                    egl.initialized = true;
                    std::printf("[Cocos2dx] EGL %d.%d initialized (%s backend)\n",
                                major, minor, use_m3 ? "M3" : "M2");
                    if (!use_m3 &&
                        (s.display_width != TALOS_DEFAULT_WIDTH ||
                         s.display_height != TALOS_DEFAULT_HEIGHT)) {
                        std::fprintf(stderr,
                                     "[Cocos2dx] Warning: M2 headless surface fixed at %dx%d; requested %dx%d\n",
                                     TALOS_DEFAULT_WIDTH, TALOS_DEFAULT_HEIGHT,
                                     s.display_width, s.display_height);
                    }
                }
            }
        }

        /* 4. nativeSetPaths(apk_path), nativeInit(w, h), nativeResize(w, h), nativeOnResume(). */
        if (!boot_failed && set_paths) {
            if (s.apk_path.empty()) {
                std::fprintf(stderr,
                             "[Cocos2dx] Warning: no APK path configured; skipping nativeSetPaths\n");
            } else {
                std::printf("[Cocos2dx] Calling nativeSetPaths(\"%s\")...\n", s.apk_path.c_str());
                jstring jpath = jenv->NewStringUTF(s.apk_path.c_str());
                if (jpath) {
                    set_paths(jenv, reinterpret_cast<jclass>(activity_cls.get()), jpath);
                    jenv->DeleteLocalRef(jpath);
                }
                cocos_clear_jni_exception(jenv, "nativeSetPaths");
            }
        }
        if (!boot_failed) {
            std::printf("[Cocos2dx] Calling nativeInit(%d, %d)...\n",
                        s.display_width, s.display_height);
            native_init(jenv, renderer_jclazz, (jint)s.display_width, (jint)s.display_height);
            cocos_clear_jni_exception(jenv, "nativeInit");
            if (native_resize) {
                native_resize(jenv, renderer_jclazz, (jint)s.display_width, (jint)s.display_height);
                cocos_clear_jni_exception(jenv, "nativeResize");
            }
            if (native_resume) {
                native_resume(jenv, renderer_jclazz);
                cocos_clear_jni_exception(jenv, "nativeOnResume");
            }
            resumed = true;
        }

        /* 5. Frame loop mirroring native_activity_m2.cpp. */
        const int64_t start_ms = monotonic_ms();
        const int64_t timeout_ms = 60000;
        while (!boot_failed) {
            int poll_quit = 0;
            if (cfg->on_frame_poll) cfg->on_frame_poll(&poll_quit);
            if (poll_quit || jni_m2_is_quit_requested() || s.finishing.load()) break;

            if (cfg->pop_focus_event) {
                int has_focus = 1;
                while (cfg->pop_focus_event(&has_focus)) {
                    if (!has_focus && resumed) {
                        if (native_pause) {
                            native_pause(jenv, renderer_jclazz);
                            cocos_clear_jni_exception(jenv, "nativeOnPause");
                        }
                        resumed = false;
                    } else if (has_focus && !resumed) {
                        if (native_resume) {
                            native_resume(jenv, renderer_jclazz);
                            cocos_clear_jni_exception(jenv, "nativeOnResume");
                        }
                        resumed = true;
                    }
                }
            }

            if (cfg->pop_input_event) {
                m2_input_event_t ev{};
                for (int n = 0; n < 64 && cfg->pop_input_event(&ev); n++) {
                    if (cfg->on_filter_input) cfg->on_filter_input(&ev, user_data);
                    if (ev.type == M2_INPUT_NONE) continue;
                    bool injected = false;
                    if (ev.type == M2_INPUT_KEY && ev.action == M5_ACTION_DOWN && key_down) {
                        key_down(jenv, renderer_jclazz, (jint)ev.keycode);
                        cocos_clear_jni_exception(jenv, "nativeKeyDown");
                        injected = true;
                    } else if (ev.type == M2_INPUT_MOTION &&
                               (ev.source & M5_SOURCE_TOUCHSCREEN) == M5_SOURCE_TOUCHSCREEN) {
                        int pc = ev.pointer_count;
                        if (pc < 1) pc = 1;
                        if (pc > M2_INPUT_MAX_POINTERS) pc = M2_INPUT_MAX_POINTERS;
                        int masked = ev.action & M5_ACTION_MASK;
                        int pidx = (ev.action & M5_ACTION_POINTER_INDEX_MASK) >>
                                   M5_ACTION_POINTER_INDEX_SHIFT;
                        if (pidx >= pc) pidx = pc - 1;
                        if (pidx < 0) pidx = 0;
                        if ((masked == M5_ACTION_DOWN || masked == M5_ACTION_POINTER_DOWN) &&
                            touches_begin) {
                            touches_begin(jenv, renderer_jclazz, (jint)ev.pointer_ids[pidx],
                                          (jfloat)ev.x[pidx], (jfloat)ev.y[pidx]);
                            cocos_clear_jni_exception(jenv, "nativeTouchesBegin");
                            injected = true;
                        } else if ((masked == M5_ACTION_UP || masked == M5_ACTION_POINTER_UP) &&
                                   touches_end) {
                            touches_end(jenv, renderer_jclazz, (jint)ev.pointer_ids[pidx],
                                        (jfloat)ev.x[pidx], (jfloat)ev.y[pidx]);
                            cocos_clear_jni_exception(jenv, "nativeTouchesEnd");
                            injected = true;
                        } else if ((masked == M5_ACTION_MOVE && touches_move) ||
                                   (masked == M5_ACTION_CANCEL && touches_cancel)) {
                            jintArray ids = jenv->NewIntArray(pc);
                            jfloatArray xs = jenv->NewFloatArray(pc);
                            jfloatArray ys = jenv->NewFloatArray(pc);
                            if (ids && xs && ys) {
                                jint idbuf[M2_INPUT_MAX_POINTERS] = {};
                                jfloat xbuf[M2_INPUT_MAX_POINTERS] = {};
                                jfloat ybuf[M2_INPUT_MAX_POINTERS] = {};
                                for (int i = 0; i < pc; i++) {
                                    idbuf[i] = (jint)ev.pointer_ids[i];
                                    xbuf[i] = (jfloat)ev.x[i];
                                    ybuf[i] = (jfloat)ev.y[i];
                                }
                                jenv->SetIntArrayRegion(ids, 0, pc, idbuf);
                                jenv->SetFloatArrayRegion(xs, 0, pc, xbuf);
                                jenv->SetFloatArrayRegion(ys, 0, pc, ybuf);
                                if (masked == M5_ACTION_MOVE) {
                                    touches_move(jenv, renderer_jclazz, ids, xs, ys);
                                    cocos_clear_jni_exception(jenv, "nativeTouchesMove");
                                } else {
                                    touches_cancel(jenv, renderer_jclazz, ids, xs, ys);
                                    cocos_clear_jni_exception(jenv, "nativeTouchesCancel");
                                }
                                injected = true;
                            } else {
                                cocos_clear_jni_exception(jenv, "touch array allocation");
                            }
                            if (ids) jenv->DeleteLocalRef(ids);
                            if (xs) jenv->DeleteLocalRef(xs);
                            if (ys) jenv->DeleteLocalRef(ys);
                        }
                    }
                    if (injected && cfg->on_input_injected) cfg->on_input_injected();
                }
            }

            native_render(jenv, renderer_jclazz);
            cocos_clear_jni_exception(jenv, "nativeRender");
            if (!swap_buffers(egl.dpy, egl.surface)) {
                std::fprintf(stderr, "[Cocos2dx] FAIL: eglSwapBuffers failed (err=0x%x)\n",
                             (unsigned)get_error());
                swap_failed = true;
                break;
            }
            rendered++;
            m2_set_rendered_frames(rendered);

            if (target_frames > 0) {
                if (rendered >= target_frames) break;
                if ((monotonic_ms() - start_ms) >= timeout_ms) {
                    std::fprintf(stderr,
                                 "[Cocos2dx] Timeout waiting for %d frame(s) (rendered=%d)\n",
                                 target_frames, rendered);
                    timed_out = true;
                    break;
                }
            }
            usleep(16000);
        }

        if (resumed && native_pause) {
            native_pause(jenv, renderer_jclazz);
            cocos_clear_jni_exception(jenv, "nativeOnPause");
            resumed = false;
        }
        egl.cleanup();

        uint32_t swaps = cfg->get_swap_count ? cfg->get_swap_count()
                                             : (cfg->use_external_egl ? m3_graphics_get_swap_count()
                                                                      : egl_m2_get_swap_count());
        uint32_t draws = cfg->get_draw_count ? cfg->get_draw_count()
                                             : (cfg->use_external_egl ? m3_graphics_get_draw_count()
                                                                      : gl_m2_get_draw_count());
        m2_set_rendered_frames(rendered);
        std::printf("[Cocos2dx] Completed %d nativeRender() frame(s) (swaps=%u draws=%u timed_out=%d)\n",
                    rendered, swaps, draws, timed_out ? 1 : 0);
        jni_m2_dump_classes(cfg->dump_jni_path);

        if (boot_failed) {
            egl.cleanup();
            return -1;
        }
        if (swap_failed) return -1;
        if (timed_out) {
            std::fprintf(stderr, "[Cocos2dx] FAIL: timed out waiting for %d frame(s) (rendered=%d)\n",
                         target_frames, rendered);
            return -1;
        }
        if (target_frames > 0 && (rendered == 0 || swaps == 0)) {
            std::fprintf(stderr, "[Cocos2dx] FAIL: 0 rendered/swapped frames produced\n");
            return -1;
        }
        return 0;
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "[Cocos2dx] FAIL: C++/JNI exception during Cocos2d-x boot: %s\n",
                     ex.what());
        cocos_clear_jni_exception(jenv, "boot");
        egl.cleanup();
        jni_m2_dump_classes(cfg->dump_jni_path);
        return -1;
    }
}

static void m2_instantiate_cocos2dx(jnivm::ENV *env) {
    M2RuntimeState &s = m2_runtime_state();
    auto act_obj = m2_instantiate_activity<JavaCocos2dxActivity>(
        env, g_cocos2dx_engine_desc.default_activity);
    s.native_activity = act_obj;
    s.activity.reset();
    s.unity_player.reset();
    g_unity_current_activity = act_obj;
}

static void cocos2dx_register_classes(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (!env) return;
    register_cocos2dx_framework_types(env);
    register_cocos2dx_types(env);
}

static void cocos2dx_hook_classes(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (env) hook_cocos2dx(env);
}

static void cocos2dx_instantiate(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (env) m2_instantiate_cocos2dx(env);
}

extern const talos_engine_desc_t g_cocos2dx_engine_desc = {
    "cocos2dx",
    "Cocos2d-x",
    M2_RUNTIME_COCOS2DX,
    APK_ENGINE_COCOS2DX,
    1,
    "org/cocos2dx/lib/Cocos2dxActivity",
    nullptr,
    0,
    nullptr,
    cocos2dx_register_classes,
    cocos2dx_hook_classes,
    cocos2dx_instantiate,
    talos_boot_cocos2dx,
    "[M2] PASS: Cocos2d-x boot and {frames} nativeRender() frame(s) succeeded!\n",
};
