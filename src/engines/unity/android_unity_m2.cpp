#include "jni/android_classes_m2_internal.hpp"
#include "jni/jni_bridge_m2_internal.hpp"
#include "loader/m2_runtime.h"
#include "loader/talos_engine.h"
#include "loader/talos_jni_ext.hpp"
#include "engines/talos_engine_packs.hpp"

#include <jnivm.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

typedef jint (*jni_onload_fn)(void *vm, void *reserved);

namespace {

struct JavaNativeLoader : jnivm::Extends<jnivm::Object> {};
struct JavaReflectionHelper : jnivm::Extends<jnivm::Object> {};
struct JavaJNIBridge : jnivm::Extends<jnivm::Object> {};
struct JavaWWW : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::Array<jnivm::Object>> unused_guard;
    void start() {}
    void join() {}
    jboolean isAlive() const { return JNI_FALSE; }
};
struct JavaUnityWebRequest : jnivm::Extends<jnivm::Object> {
    void run() {}
};
struct JavaFMODAudioDevice : jnivm::Extends<jnivm::Object> {
    void start() {}
    void stop() {}
    void close() {}
    jboolean isRunning() const { return JNI_FALSE; }
    jint startAudioRecord(jint, jint, jint) { return 0; }
    void stopAudioRecord() {}
};
} /* namespace */

static std::shared_ptr<jnivm::String> new_jstr(jnivm::ENV *env, const std::string &val) {
    auto s = std::make_shared<jnivm::String>(val);
    s->clazz = env->GetClass("java/lang/String");
    return s;
}

static void clear_pending_jni_exception(JNIEnv *jenv, const char *step) {
    if (jenv->ExceptionCheck()) {
        std::fprintf(stderr, "[M2] Pending Java exception after %s:\n", step);
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
    }
}

void m2_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg) {
    if (!env) return;
    auto cl = env->GetClass("com/unity3d/player/UnityPlayer");
    auto m = m2_find_registered_native(
        cl, "nativeUnitySendMessage",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!m) return;
    auto jgo = std::make_shared<jnivm::String>(go ? go : "");
    jgo->clazz = env->GetClass("java/lang/String");
    auto jmet = std::make_shared<jnivm::String>(method ? method : "");
    jmet->clazz = env->GetClass("java/lang/String");
    auto jarg = std::make_shared<jnivm::String>(arg ? arg : "");
    jarg->clazz = env->GetClass("java/lang/String");
    m->invoke(*env->GetJNIEnv(), cl.get(), jgo, jmet, jarg);
}

void register_unity_core_types(jnivm::ENV *env) {
    env->GetClass<JavaNativeLoader>("com/unity3d/player/NativeLoader");
    env->GetClass<JavaReflectionHelper>("com/unity3d/player/ReflectionHelper");
    env->GetClass<JavaJNIBridge>("bitter/jnibridge/JNIBridge");
    env->GetClass<JavaWWW>("com/unity3d/player/WWW");
    env->GetClass<JavaUnityWebRequest>("com/unity3d/player/UnityWebRequest");
    env->GetClass<JavaFMODAudioDevice>("org/fmod/FMODAudioDevice");
}

void hook_unity_core(jnivm::ENV *env) {
    auto rh_cl = env->GetClass("com/unity3d/player/ReflectionHelper");
    rh_cl->Hook(env, "getConstructorID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                            std::shared_ptr<jnivm::String> sig) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !sig) return nullptr;
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = je->GetMethodID(jc, "<init>", sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, JNI_FALSE);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    {
        std::lock_guard<std::recursive_mutex> lock(rh_cl->mtx);
        for (auto &m : rh_cl->methods) {
            if (m && m->name == "getConstructorID" &&
                m->signature == "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Method;") {
                m->signature = "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Constructor;";
            }
        }
    }
    rh_cl->Hook(env, "getMethodID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                       std::shared_ptr<jnivm::String> name,
                                       std::shared_ptr<jnivm::String> sig,
                                       jboolean is_static) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_method_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = is_static ? je->GetStaticMethodID(jc, name->c_str(), sig->c_str())
                                  : je->GetMethodID(jc, name->c_str(), sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "getFieldID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                      std::shared_ptr<jnivm::String> name,
                                      std::shared_ptr<jnivm::String> sig,
                                      jboolean is_static) -> std::shared_ptr<jnivm::Field> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_field_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jfieldID fid = is_static ? je->GetStaticFieldID(jc, name->c_str(), sig->c_str())
                                 : je->GetFieldID(jc, name->c_str(), sig->c_str());
        if (!fid) return nullptr;
        jobject ref = je->ToReflectedField(jc, fid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Field>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Class>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });

    auto jb_cl = env->GetClass("bitter/jnibridge/JNIBridge");
    jb_cl->Hook(env, "newInterfaceProxy", +[](jlong, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    jb_cl->Hook(env, "disableInterfaceProxy", +[](std::shared_ptr<jnivm::Object>) {});

    auto www_cl = env->GetClass("com/unity3d/player/WWW");
    www_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jint, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<jnivm::Array<jbyte>>,
                                     std::shared_ptr<JavaMap>) -> std::shared_ptr<JavaWWW> {
        return make_jobj<JavaWWW>(e, "com/unity3d/player/WWW");
    });
    www_cl->Hook(env, "start", &JavaWWW::start);
    www_cl->Hook(env, "join", &JavaWWW::join);
    www_cl->Hook(env, "isAlive", &JavaWWW::isAlive);

    auto uwr_cl = env->GetClass("com/unity3d/player/UnityWebRequest");
    uwr_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jlong, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<JavaMap>,
                                     std::shared_ptr<jnivm::String>) -> std::shared_ptr<JavaUnityWebRequest> {
        return make_jobj<JavaUnityWebRequest>(e, "com/unity3d/player/UnityWebRequest");
    });
    uwr_cl->Hook(env, "run", &JavaUnityWebRequest::run);

    auto fmod_cl = env->GetClass("org/fmod/FMODAudioDevice");
    fmod_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaFMODAudioDevice>(e, "org/fmod/FMODAudioDevice"); });
    fmod_cl->Hook(env, "start", &JavaFMODAudioDevice::start);
    fmod_cl->Hook(env, "stop", &JavaFMODAudioDevice::stop);
    fmod_cl->Hook(env, "close", &JavaFMODAudioDevice::close);
    fmod_cl->Hook(env, "isRunning", &JavaFMODAudioDevice::isRunning);
    fmod_cl->Hook(env, "startAudioRecord", &JavaFMODAudioDevice::startAudioRecord);
    fmod_cl->Hook(env, "stopAudioRecord", &JavaFMODAudioDevice::stopAudioRecord);
}

std::shared_ptr<jnivm::Object> talos_jni_get_unity_player(void) {
    return m2_get_unity_player_obj();
}

static int unity_engine_boot(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                             void *jnivm_env, void *user_data) {
    (void)user_data;
    if (!mods || mod_count == 0 || !jnivm_env || !cfg) return -1;
    jnivm::ENV *env = static_cast<jnivm::ENV *>(jnivm_env);

    JNIEnv *jenv = env->GetJNIEnv();
    void *jvm = jni_m2_get_javavm_softfp();
    M2RuntimeState &s = m2_runtime_state();

    /* Step 1: Call JNI_OnLoad on libmain.so (or first module exporting JNI_OnLoad) -> registers NativeLoader */
    so_module *main_mod = find_module_by_name_or_symbol(mods, mod_count, "libmain.so", "JNI_OnLoad");
    if (!main_mod) main_mod = &mods[0];
    jni_onload_fn main_onload = (jni_onload_fn)so_symbol(main_mod, "JNI_OnLoad");
    if (!main_onload || main_onload(jvm, nullptr) != JNI_VERSION_1_6) {
        std::fprintf(stderr, "[M2] FAIL: %s JNI_OnLoad failed\n", main_mod->name);
        return -1;
    }

    /* Step 2: NativeLoader.load(lib_dir) -> loads libunity.so + runs its JNI_OnLoad */
    auto nl_cls = env->GetClass("com/unity3d/player/NativeLoader");
    auto m_load = m2_find_registered_native(nl_cls, "load", "(Ljava/lang/String;)Z");
    if (!m_load) {
        std::fprintf(stderr, "[M2] FAIL: NativeLoader.load not registered\n");
        return -1;
    }
    try {
        jvalue r = m_load->invoke(*jenv, nl_cls.get(), new_jstr(env, s.lib_dir));
        clear_pending_jni_exception(jenv, "NativeLoader.load");
        if (!r.z) {
            std::fprintf(stderr, "[M2] FAIL: NativeLoader.load returned false\n");
            return -1;
        }
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "[M2] FAIL: NativeLoader.load threw: %s\n", ex.what());
        return -1;
    }
    std::printf("[M2] NativeLoader.load(\"%s\") -> true\n", s.lib_dir.c_str());

    auto up_cls = env->GetClass("com/unity3d/player/UnityPlayer");
    auto up_obj = m2_get_unity_player_obj();
    auto act_obj = m2_get_activity_obj();

    auto req_up_method = [&](const char *name, const char *sig) {
        auto m = m2_find_registered_native(up_cls, name, sig);
        if (!m) {
            std::fprintf(stderr, "[M2] FAIL: missing UnityPlayer.%s%s\n", name, sig);
        }
        return m;
    };

    auto m_initJni     = req_up_method("initJni", "(Landroid/content/Context;)V");
    auto m_nativeFile  = req_up_method("nativeFile", "(Ljava/lang/String;)V");
    auto m_initWWW     = req_up_method("nativeInitWWW", "(Ljava/lang/Class;)V");
    auto m_initWebReq  = req_up_method("nativeInitWebRequest", "(Ljava/lang/Class;)V");
    auto m_recreateGfx = req_up_method("nativeRecreateGfxState", "(ILandroid/view/Surface;)V");
    auto m_focus       = req_up_method("nativeFocusChanged", "(Z)V");
    auto m_resume      = req_up_method("nativeResume", "()V");
    auto m_render      = req_up_method("nativeRender", "()Z");
    auto m_pause       = req_up_method("nativePause", "()Z");
    auto m_inject      = m2_find_registered_native(up_cls, "nativeInjectEvent", "(Landroid/view/InputEvent;)Z");
    auto m_done        = req_up_method("nativeDone", "()V");

    if (!m_initJni || !m_nativeFile || !m_recreateGfx || !m_focus || !m_resume || !m_render) {
        return -1;
    }

    try {
        /* Step 3: UnityPlayer.initJni(activity) */
        std::printf("[M2] Calling UnityPlayer.initJni...\n");
        m_initJni->invoke(*jenv, up_obj.get(), act_obj);
        clear_pending_jni_exception(jenv, "initJni");

        /* Step 4: nativeFile(apk_path) & nativeFile(obb_path) */
        if (!s.apk_path.empty()) {
            std::printf("[M2] Calling UnityPlayer.nativeFile(\"%s\")...\n", s.apk_path.c_str());
            m_nativeFile->invoke(*jenv, up_obj.get(), new_jstr(env, s.apk_path));
            clear_pending_jni_exception(jenv, "nativeFile(apk)");
        }
        if (!s.obb_path.empty()) {
            std::printf("[M2] Calling UnityPlayer.nativeFile(\"%s\")...\n", s.obb_path.c_str());
            m_nativeFile->invoke(*jenv, up_obj.get(), new_jstr(env, s.obb_path));
            clear_pending_jni_exception(jenv, "nativeFile(obb)");
        }

        /* Step 5: nativeInitWWW / nativeInitWebRequest */
        if (m_initWWW) {
            m_initWWW->invoke(*jenv, up_obj.get(), env->GetClass("com/unity3d/player/WWW"));
            clear_pending_jni_exception(jenv, "nativeInitWWW");
        }
        if (m_initWebReq) {
            m_initWebReq->invoke(*jenv, up_obj.get(), env->GetClass("com/unity3d/player/UnityWebRequest"));
            clear_pending_jni_exception(jenv, "nativeInitWebRequest");
        }

        /* Step 6: nativeRecreateGfxState(0, surface) -> nativeFocusChanged(true) -> nativeResume() */
        auto surface = m2_create_surface_obj(env);
        std::printf("[M2] Calling UnityPlayer.nativeRecreateGfxState(0, surface)...\n");
        m_recreateGfx->invoke(*jenv, up_obj.get(), (jint)0, surface);
        clear_pending_jni_exception(jenv, "nativeRecreateGfxState");

        std::printf("[M2] Calling UnityPlayer.nativeFocusChanged(true)...\n");
        m_focus->invoke(*jenv, up_obj.get(), (jboolean)JNI_TRUE);
        clear_pending_jni_exception(jenv, "nativeFocusChanged");

        std::printf("[M2] Calling UnityPlayer.nativeResume()...\n");
        m_resume->invoke(*jenv, up_obj.get());
        clear_pending_jni_exception(jenv, "nativeResume");

        /* Step 7: Enter nativeRender loop for N frames (0 = continuous until quit) */
        int target_frames = cfg->frames < 0 ? 5 : cfg->frames;
        int rendered = 0;
        m2_set_rendered_frames(0);
        for (int i = 0; (target_frames == 0 || i < target_frames) && !s.quit_requested.load(); i++) {
            if (cfg->on_frame_poll) {
                int quit_req = 0;
                cfg->on_frame_poll(&quit_req);
                if (quit_req) {
                    s.quit_requested.store(true);
                    break;
                }
            }
            m2_dispatch_sensor_samples(env);
            if (cfg->pop_focus_event && m_focus) {
                int has_focus = 1;
                while (cfg->pop_focus_event(&has_focus)) {
                    jenv->PushLocalFrame(8);
                    try {
                        m_focus->invoke(*jenv, up_obj.get(),
                                        has_focus ? (jboolean)JNI_TRUE : (jboolean)JNI_FALSE);
                        clear_pending_jni_exception(jenv, "nativeFocusChanged");
                    } catch (...) {
                        jenv->PopLocalFrame(nullptr);
                        throw;
                    }
                    jenv->PopLocalFrame(nullptr);
                }
            }
            if (cfg->pop_input_event && m_inject) {
                m2_input_event_t ev;
                for (int n_ev = 0; n_ev < 64 && cfg->pop_input_event(&ev); n_ev++) {
                    if (cfg->on_filter_input) {
                        cfg->on_filter_input(&ev, cfg->hook_user_data);
                    }
                    if (ev.type == M2_INPUT_NONE) {
                        continue;
                    }
                    jenv->PushLocalFrame(16);
                    try {
                        auto jev = m2_create_input_event_obj(env, ev);
                        if (jev) {
                            (void)m_inject->invoke(*jenv, up_obj.get(), jev);
                            clear_pending_jni_exception(jenv, "nativeInjectEvent");
                            if (cfg->on_input_injected) cfg->on_input_injected();
                        }
                    } catch (...) {
                        jenv->PopLocalFrame(nullptr);
                        throw;
                    }
                    jenv->PopLocalFrame(nullptr);
                }
            }
            jenv->PushLocalFrame(64);
            jvalue cont{};
            try {
                cont = m_render->invoke(*jenv, up_obj.get());
            } catch (...) {
                jenv->PopLocalFrame(nullptr);
                throw;
            }
            jenv->PopLocalFrame(nullptr);
            clear_pending_jni_exception(jenv, "nativeRender");
            rendered++;
            m2_set_rendered_frames(rendered);
            if (!cont.z) {
                std::printf("[M2] nativeRender() returned false at frame %d\n", i);
                break;
            }
        }
        uint32_t swaps = cfg->get_swap_count ? cfg->get_swap_count() : egl_m2_get_swap_count();
        uint32_t draws = cfg->get_draw_count ? cfg->get_draw_count() : gl_m2_get_draw_count();
        const char *mtag = cfg->pop_input_event ? "M5" : (cfg->use_external_egl ? "M3" : "M2");
        std::printf("[%s] Completed %d nativeRender() frame(s) (swaps=%u draws=%u gc_init=%d)\n",
                    mtag, rendered, swaps, draws, gc_bridge_is_initialized());
    } catch (const std::exception &ex) {
        std::fprintf(stderr, "[M2] FAIL: C++/JNI exception during Unity boot: %s\n", ex.what());
        try {
            if (m_done) m_done->invoke(*jenv, up_obj.get());
        } catch (...) {
        }
        jni_m2_dump_classes(cfg->dump_jni_path);
        return -1;
    }

    /* Step 8: Verify Boehm GC root registration & full stop-the-world GC cycle */
    if (gc_bridge_is_initialized() && gc_bridge_verify_roots_and_collect() != 0) {
        std::fprintf(stderr, "[M2] FAIL: Boehm GC root/collection verification failed\n");
        try {
            if (m_done) m_done->invoke(*jenv, up_obj.get());
        } catch (...) {
        }
        jni_m2_dump_classes(cfg->dump_jni_path);
        return -1;
    }

    /* Clean shutdown: follow UnityPlayer.f() -> nativeDone() lifecycle.
     * Calling nativePause() before nativeDone() leaves Unity 3.5's FMOD
     * OutputAudioTrack::stop holding SystemI::mStreamListCrit across pause
     * (only unlocked on a resumed frame), which deadlocks SystemI::close(). */
    try {
        if (m_focus) m_focus->invoke(*jenv, up_obj.get(), (jboolean)JNI_FALSE);
        if (m_recreateGfx) {
            m_recreateGfx->invoke(*jenv, up_obj.get(), (jint)0, std::shared_ptr<jnivm::Object>(nullptr));
        }
        if (m_done) m_done->invoke(*jenv, up_obj.get());
    } catch (...) {
        /* Tolerate cleanup exceptions during M2 headless teardown */
    }
    jni_m2_dump_classes(cfg->dump_jni_path);
    return 0;
}

static void hook_unity_player(jnivm::ENV *env) {
    auto up_cl = env->GetClass("com/unity3d/player/UnityPlayer");
    up_cl->Hook(env, "currentActivity", &g_unity_current_activity);
    up_cl->Hook(env, "getSettings", &JavaUnityPlayer::getSettings);
    up_cl->Hook(env, "getSplashMode", &JavaUnityPlayer::getSplashMode);
    up_cl->Hook(env, "getView", &JavaUnityPlayer::getView);
    up_cl->Hook(env, "executeGLThreadJobs", &JavaUnityPlayer::executeGLThreadJobs);
    up_cl->Hook(env, "displayChanged", &JavaUnityPlayer::displayChanged);
    up_cl->Hook(env, "installPresentationDisplay", &JavaUnityPlayer::installPresentationDisplay);
    up_cl->Hook(env, "disableLogger", &JavaUnityPlayer::disableLogger);
    up_cl->Hook(env, "loadLibrary", &JavaUnityPlayer::loadLibrary);
    up_cl->Hook(env, "kill", &JavaUnityPlayer::kill);
    up_cl->Hook(env, "isFinishing", &JavaUnityPlayer::isFinishing);
    up_cl->Hook(env, "setFullscreen", &JavaUnityPlayer::setFullscreen);
    up_cl->Hook(env, "startActivityIndicator", &JavaUnityPlayer::startActivityIndicator);
    up_cl->Hook(env, "stopActivityIndicator", &JavaUnityPlayer::stopActivityIndicator);
    up_cl->Hook(env, "showSoftInput", &JavaUnityPlayer::showSoftInput);
    up_cl->Hook(env, "setSoftInputStr", &JavaUnityPlayer::setSoftInputStr);
    up_cl->Hook(env, "hideSoftInput", &JavaUnityPlayer::hideSoftInput);
    up_cl->Hook(env, "showVideoPlayer", &JavaUnityPlayer::showVideoPlayer);
    up_cl->Hook(env, "hideVideoPlayer", &JavaUnityPlayer::hideVideoPlayer);
    up_cl->Hook(env, "initCamera", &JavaUnityPlayer::initCamera);
    up_cl->Hook(env, "getNumCameras", &JavaUnityPlayer::getNumCameras);
    up_cl->Hook(env, "closeCamera", &JavaUnityPlayer::closeCamera);
    up_cl->Hook(env, "isCameraFrontFacing", &JavaUnityPlayer::isCameraFrontFacing);
    up_cl->Hook(env, "getCameraOrientation", &JavaUnityPlayer::getCameraOrientation);
    up_cl->Hook(env, "addPhoneCallListener", &JavaUnityPlayer::addPhoneCallListener);
    up_cl->Hook(env, "Location_IsServiceEnabledByUser", &JavaUnityPlayer::Location_IsServiceEnabledByUser);
    up_cl->Hook(env, "Location_SetDesiredAccuracy", &JavaUnityPlayer::Location_SetDesiredAccuracy);
    up_cl->Hook(env, "Location_SetDistanceFilter", &JavaUnityPlayer::Location_SetDistanceFilter);
    up_cl->Hook(env, "Location_StartUpdatingLocation", &JavaUnityPlayer::Location_StartUpdatingLocation);
    up_cl->Hook(env, "Location_StopUpdatingLocation", &JavaUnityPlayer::Location_StopUpdatingLocation);

    auto upa_cl = env->GetClass("com/unity3d/player/UnityPlayerActivity");
    upa_cl->Hook(env, "mUnityPlayer", &JavaUnityPlayerActivity::mUnityPlayer);
}

static void m2_instantiate_unity(jnivm::ENV *env) {
    M2RuntimeState &s = m2_runtime_state();
    auto act_obj = m2_instantiate_activity<JavaUnityPlayerActivity>(
        env, g_unity_engine_desc.default_activity);
    s.activity = act_obj;
    s.native_activity.reset();
    s.unity_player = make_jobj<JavaUnityPlayer>(
        env, "com/unity3d/player/UnityPlayer");
    s.activity->mUnityPlayer = s.unity_player;
    g_unity_current_activity = s.activity;

    ensure_shared_prefs_loaded(s, "playerprefs");
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto &b = s.prefs_buckets["playerprefs"];
        b.ints["Screenmanager%20Resolution%20Width"] = s.display_width;
        b.ints["Screenmanager%20Resolution%20Height"] = s.display_height;
        b.ints["Screenmanager%20Is%20Fullscreen%20mode"] = 0;
        b.ints["Screenmanager Resolution Width"] = s.display_width;
        b.ints["Screenmanager Resolution Height"] = s.display_height;
        b.ints["Screenmanager Is Fullscreen mode"] = 1;
    }
}

static void unity_register_classes(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (!env) return;
    register_unity_framework_types(env);
    register_unity_core_types(env);
}

static void unity_hook_classes(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (!env) return;
    hook_unity_player(env);
    hook_unity_core(env);
}

static void unity_instantiate(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (env) m2_instantiate_unity(env);
}

static const char *const k_unity_default_libs[] = {
    "libmain.so",
    "libunity.so",
    "libil2cpp.so",
};

extern const talos_engine_desc_t g_unity_engine_desc = {
    "unity",
    "UnityPlayer",
    M2_RUNTIME_UNITY,
    APK_ENGINE_UNITY,
    0,                                   /* Unity is the default mode: detection never overrides an explicit mode */
    "com/unity3d/player/UnityPlayerActivity",
    k_unity_default_libs,
    3,
    nullptr,
    unity_register_classes,
    unity_hook_classes,
    unity_instantiate,
    unity_engine_boot,
    "[M2] PASS: UnityPlayer boot, IL2CPP + metadata init, Boehm GC cycle, "
    "and {frames} nativeRender() frame(s) succeeded!\n",
};
