#include "jni/android_classes_m2.hpp"
#include "jni/jni_softfp_hooks.h"
#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"

#include <jnivm.h>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <unistd.h>

typedef jint (*jni_onload_fn)(void *vm, void *reserved);

static std::unique_ptr<jnivm::VM> g_m2_vm;
static int g_m2_rendered_frames = 0;
static JNINativeInterface g_orig_findclass_base;
static decltype(JNINativeInterface::FindClass) g_orig_findclass_fn = nullptr;

static jclass m2_FindClass_hook(JNIEnv *env, const char *name) {
    if (m2_is_denied_class_probe(name)) {
        m2_runtime_state().denied_probe_count.fetch_add(1);
        std::printf("[JNIVM-PROBE-DENY] FindClass(\"%s\") -> NULL\n", name);
        return nullptr;
    }
    return g_orig_findclass_fn ? g_orig_findclass_fn(env, name) : nullptr;
}

static std::once_flag g_findclass_once;

static void install_m2_jni_hooks(JNINativeInterface &iface) {
    jni_install_softfp_hooks(iface);
    std::call_once(g_findclass_once, [&iface]() {
        g_orig_findclass_base = iface;
        g_orig_findclass_fn = g_orig_findclass_base.FindClass;
    });
    iface.FindClass = m2_FindClass_hook;
}

static std::string parent_dir_of(const char *file_path) {
    if (!file_path) return "";
    std::string p(file_path);
    size_t pos = p.find_last_of('/');
    return pos != std::string::npos ? p.substr(0, pos) : ".";
}

/* libunity.so nativeFile/ApkFileSystem requires leading '/' absolute paths. */
static std::string to_absolute_path(const char *path) {
    if (!path || !*path) return "";
    char resolved[PATH_MAX];
    if (realpath(path, resolved) != nullptr) {
        return std::string(resolved);
    }
    if (path[0] == '/') {
        return std::string(path);
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) == nullptr) {
        return std::string(path);
    }
    std::string base(cwd);
    const char *rel = path;
    while (rel[0] == '.' && rel[1] == '/') {
        rel += 2;
    }
    if (rel[0] == '.' && rel[1] == '\0') {
        return base;
    }
    if (base.empty() || base.back() != '/') {
        base.push_back('/');
    }
    return base + rel;
}

int jni_m2_init(const m2_config_t *cfg) {
    if (!cfg) return -1;
    jni_m2_shutdown();

    /* Configure data + OBB roots and ensure sandbox directories exist. */
    M2RuntimeState &s = m2_runtime_state();
    s.lib_dir = to_absolute_path(cfg->lib_dir);
    s.apk_path = to_absolute_path(cfg->apk_path);
    s.obb_path = to_absolute_path(cfg->obb_path);
    s.data_dir = to_absolute_path((cfg->data_dir && *cfg->data_dir) ? cfg->data_dir : "./savedata");
    abi_ensure_dir_recursive(s.data_dir.c_str());
    s.data_dir = to_absolute_path(s.data_dir.c_str());
    s.files_dir = s.data_dir + "/files";
    s.cache_dir = s.data_dir + "/cache";
    s.ext_files_dir = s.data_dir + "/external_files";
    s.ext_cache_dir = s.data_dir + "/external_cache";
    s.pop_input_event = cfg->pop_input_event;
    s.pop_focus_event = cfg->pop_focus_event;
    s.is_gamepad_present = cfg->is_gamepad_present;
    s.get_gamepad_name = cfg->get_gamepad_name;
    s.on_input_injected = cfg->on_input_injected;

    abi_set_data_root(s.data_dir.c_str());
    abi_ensure_dir_recursive(s.files_dir.c_str());
    abi_ensure_dir_recursive(s.cache_dir.c_str());
    abi_ensure_dir_recursive(s.ext_files_dir.c_str());
    abi_ensure_dir_recursive(s.ext_cache_dir.c_str());
    if (!s.obb_path.empty()) {
        abi_set_obb_root(parent_dir_of(s.obb_path.c_str()).c_str());
    }

    /* Upgrade EGL/GLESv2 symbols to headless M2 implementation unless M3 already registered them. */
    if (!cfg || !cfg->use_external_egl) {
        size_t n_egl = 0;
        const so_default_dynlib *egl_tbl = egl_gles_m2_get_entries(&n_egl);
        if (shadowgun_dynlib_register(egl_tbl, n_egl) != 0) {
            std::fprintf(stderr, "[M2] FAIL: unable to register headless EGL/GLESv2 table\n");
            return -1;
        }
    }

    g_m2_vm.reset(new jnivm::VM(true /* skipInit */, false /* ReturnNull */));
    g_m2_vm->AddHook(install_m2_jni_hooks);
    g_m2_vm->initialize();

    auto env = g_m2_vm->GetEnv();
    m2_register_all_classes(env.get());
    return 0;
}

void jni_m2_shutdown(void) {
    abi_dlsym_clear_interposers();
    m2_runtime_reset_state();
    g_m2_rendered_frames = 0;
    g_m2_vm.reset();
}

void *jni_m2_get_javavm_softfp(void) {
    return g_m2_vm ? (void *)g_m2_vm->GetJavaVM() : nullptr;
}

void *jni_m2_get_jnienv_softfp(void) {
    if (!g_m2_vm) return nullptr;
    JNIEnv *env = nullptr;
    g_m2_vm->GetJavaVM()->AttachCurrentThread(&env, nullptr);
    return (void *)env;
}

int jni_m2_get_denied_probe_count(void) {
    return m2_runtime_state().denied_probe_count.load();
}

int jni_m2_get_rendered_frames(void) {
    return g_m2_rendered_frames;
}

void jni_m2_dump_classes(const char *out_path) {
#ifdef JNI_DEBUG
    if (g_m2_vm && out_path && *out_path) {
        g_m2_vm->GenerateClassDump(out_path);
    }
#else
    (void)out_path;
#endif
}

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

/* Helper disabling Umbra occlusion culling on active Unity cameras (breaks on ARMv7 RK3326). */
struct CameraOcclusionGuard {
    typedef void *(*res_icall_t)(const char *);
    typedef void *(*dom_get_t)(void);
    typedef void **(*dom_asms_t)(void *, size_t *);
    typedef void *(*asm_img_t)(void *);
    typedef void *(*cls_name_t)(void *, const char *, const char *);
    typedef void *(*arr_new_t)(void *, uintptr_t);
    typedef uint32_t (*gch_new_t)(void *, int);
    typedef void *(*gch_get_t)(uint32_t);
    typedef void (*gch_free_t)(uint32_t);
    typedef int (ABI_SOFTFP *all_cnt_t)(void);
    typedef int (ABI_SOFTFP *get_all_t)(void *);
    typedef int (ABI_SOFTFP *get_occ_t)(void *);
    typedef void (ABI_SOFTFP *set_occ_t)(void *, int);

    bool        init_done = false;
    bool        ready = false;
    bool        logged = false;
    so_module  *il2cpp = nullptr;
    dom_get_t   fn_dom_get = nullptr;
    dom_asms_t  fn_dom_asms = nullptr;
    asm_img_t   fn_asm_img = nullptr;
    cls_name_t  fn_cls_name = nullptr;
    arr_new_t   fn_arr_new = nullptr;
    gch_new_t   fn_gch_new = nullptr;
    gch_get_t   fn_gch_get = nullptr;
    gch_free_t  fn_gch_free = nullptr;
    all_cnt_t   fn_all_cnt = nullptr;
    get_all_t   fn_get_all = nullptr;
    get_occ_t   fn_get_occ = nullptr;
    set_occ_t   fn_set_occ = nullptr;
    void       *cam_cls = nullptr;
    uint32_t    cam_arr_gch = 0;

    void set_module(so_module *mod) { il2cpp = mod; }

    void ensure_init() {
        if (init_done || !il2cpp || !gc_bridge_is_initialized()) return;
        init_done = true;
        auto resolve = (res_icall_t)so_symbol(il2cpp, "il2cpp_resolve_icall");
        fn_dom_get   = (dom_get_t)so_symbol(il2cpp, "il2cpp_domain_get");
        fn_dom_asms  = (dom_asms_t)so_symbol(il2cpp, "il2cpp_domain_get_assemblies");
        fn_asm_img   = (asm_img_t)so_symbol(il2cpp, "il2cpp_assembly_get_image");
        fn_cls_name  = (cls_name_t)so_symbol(il2cpp, "il2cpp_class_from_name");
        fn_arr_new   = (arr_new_t)so_symbol(il2cpp, "il2cpp_array_new");
        fn_gch_new   = (gch_new_t)so_symbol(il2cpp, "il2cpp_gchandle_new");
        fn_gch_get   = (gch_get_t)so_symbol(il2cpp, "il2cpp_gchandle_get_target");
        fn_gch_free  = (gch_free_t)so_symbol(il2cpp, "il2cpp_gchandle_free");
        if (!resolve || !fn_dom_get || !fn_dom_asms || !fn_asm_img || !fn_cls_name ||
            !fn_arr_new || !fn_gch_new || !fn_gch_get || !fn_gch_free) {
            return;
        }
        fn_all_cnt = (all_cnt_t)resolve("UnityEngine.Camera::get_allCamerasCount()");
        fn_get_all = (get_all_t)resolve("UnityEngine.Camera::GetAllCameras(UnityEngine.Camera[])");
        fn_get_occ = (get_occ_t)resolve("UnityEngine.Camera::get_useOcclusionCulling()");
        fn_set_occ = (set_occ_t)resolve("UnityEngine.Camera::set_useOcclusionCulling(System.Boolean)");
        ready = (fn_all_cnt && fn_get_all && fn_get_occ && fn_set_occ);
    }

    void tick() {
        if (!ready) {
            ensure_init();
            if (!ready) return;
        }
        int cnt = fn_all_cnt();
        if (cnt <= 0) return;
        if (!cam_cls) {
            size_t n = 0;
            void **asms = fn_dom_asms(fn_dom_get(), &n);
            for (size_t i = 0; i < n && !cam_cls; i++) {
                cam_cls = fn_cls_name(fn_asm_img(asms[i]), "UnityEngine", "Camera");
            }
            if (!cam_cls) return;
        }
        void *arr = cam_arr_gch ? fn_gch_get(cam_arr_gch) : nullptr;
        int32_t arr_len = arr ? *(int32_t *)((uintptr_t)arr + 12) : 0;
        if (!arr || cnt > arr_len) {
            if (cam_arr_gch) {
                fn_gch_free(cam_arr_gch);
                cam_arr_gch = 0;
            }
            uintptr_t cap = (cnt > 8) ? (uintptr_t)cnt : 8u;
            arr = fn_arr_new(cam_cls, cap);
            if (!arr) return;
            cam_arr_gch = fn_gch_new(arr, 1);
        }
        int got = fn_get_all(arr);
        for (int i = 0; i < got; i++) {
            void *cam = *(void **)((uintptr_t)arr + 16 + (uintptr_t)i * 4u);
            if (cam && fn_get_occ(cam) != 0) {
                fn_set_occ(cam, 0);
                if (!logged) {
                    logged = true;
                    std::printf("[M3] Disabled Camera.useOcclusionCulling for ARMv7 visibility compatibility\n");
                }
            }
        }
    }

    void release() {
        if (cam_arr_gch && fn_gch_free) {
            fn_gch_free(cam_arr_gch);
            cam_arr_gch = 0;
        }
    }
    ~CameraOcclusionGuard() { release(); }
};

int jni_m2_boot_and_run(so_module mods[3], const m2_config_t *cfg) {
    if (!g_m2_vm || !mods || !cfg) return -1;

    if (gc_bridge_init(&mods[2]) != 0) {
        return -1;
    }

    auto env = g_m2_vm->GetEnv();
    JNIEnv *jenv = env->GetJNIEnv();
    void *jvm = jni_m2_get_javavm_softfp();
    M2RuntimeState &s = m2_runtime_state();

    /* Step 1: libmain.so JNI_OnLoad -> registers NativeLoader */
    jni_onload_fn main_onload = (jni_onload_fn)so_symbol(&mods[0], "JNI_OnLoad");
    if (!main_onload || main_onload(jvm, nullptr) != JNI_VERSION_1_6) {
        std::fprintf(stderr, "[M2] FAIL: libmain.so JNI_OnLoad failed\n");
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
        jvalue r = m_load->invoke(*jenv, nl_cls.get(), new_jstr(env.get(), s.lib_dir));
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
            m_nativeFile->invoke(*jenv, up_obj.get(), new_jstr(env.get(), s.apk_path));
            clear_pending_jni_exception(jenv, "nativeFile(apk)");
        }
        if (!s.obb_path.empty()) {
            std::printf("[M2] Calling UnityPlayer.nativeFile(\"%s\")...\n", s.obb_path.c_str());
            m_nativeFile->invoke(*jenv, up_obj.get(), new_jstr(env.get(), s.obb_path));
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
        auto surface = m2_create_surface_obj(env.get());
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
        CameraOcclusionGuard occ_guard;
        if (!cfg->keep_occlusion_culling) {
            occ_guard.set_module(&mods[2]);
        }
        int target_frames = cfg->frames < 0 ? 5 : cfg->frames;
        int rendered = 0;
        g_m2_rendered_frames = 0;
        for (int i = 0; (target_frames == 0 || i < target_frames) && !s.quit_requested.load(); i++) {
            if (cfg->on_frame_poll) {
                int quit_req = 0;
                cfg->on_frame_poll(&quit_req);
                if (quit_req) {
                    s.quit_requested.store(true);
                    break;
                }
            }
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
                    jenv->PushLocalFrame(16);
                    try {
                        auto jev = m2_create_input_event_obj(env.get(), ev);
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
            occ_guard.tick();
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
            g_m2_rendered_frames = rendered;
            if (!cont.z) {
                std::printf("[M2] nativeRender() returned false at frame %d\n", i);
                break;
            }
        }
        uint32_t swaps = cfg->get_swap_count ? cfg->get_swap_count() : egl_m2_get_swap_count();
        uint32_t draws = cfg->get_draw_count ? cfg->get_draw_count() : gl_m2_get_draw_count();
        occ_guard.release();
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
    if (gc_bridge_verify_roots_and_collect() != 0) {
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

jnivm::ENV *m2_get_cpp_env(void) {
    return g_m2_vm ? g_m2_vm->GetEnv().get() : nullptr;
}
