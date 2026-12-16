#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/m2_runtime.h"
#include "loader/m5_input.h"
#include "loader/so_util.h"
#include "loader/talos_config.h"
#include "loader/talos_jni_ext.hpp"
#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "test_util.h"

#include <elf.h>
#include <jnivm.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <vector>

static void test_bionic_path_and_dirs(void) {
    std::string base = make_temp_dir("sg_m2_dirs");
    std::string data_dir = base + "/data";
    std::string obb_dir = base + "/obb";
    std::string data_arg = data_dir + "///";
    std::string obb_arg = obb_dir + "///";

    abi_set_package_name("com.example.testapp");
    abi_set_data_root(data_arg.c_str());
    abi_set_obb_root(obb_arg.c_str());
    TEST_CHECK(std::strcmp(abi_get_package_name(), "com.example.testapp") == 0);
    TEST_CHECK(std::strcmp(abi_get_data_root(), data_dir.c_str()) == 0);
    TEST_CHECK(std::strcmp(abi_get_obb_root(), obb_dir.c_str()) == 0);

    struct stat st;
    TEST_CHECK(stat(data_dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
    std::string nested = data_dir + "/nested/sub";
    TEST_CHECK(abi_ensure_dir_recursive(nested.c_str()) == 0);
    TEST_CHECK(stat(nested.c_str(), &st) == 0 && S_ISDIR(st.st_mode));

    char buf[512];
    /* Both slashless and slash-suffixed forms */
    TEST_CHECK(std::strcmp(abi_translate_path("/data/data/com.example.testapp", buf, sizeof(buf)),
                           data_dir.c_str()) == 0);
    std::string expected_a = data_dir + "/files/a.bin";
    TEST_CHECK(std::strcmp(abi_translate_path("/data/user/0/com.example.testapp/files/a.bin", buf, sizeof(buf)),
                           expected_a.c_str()) == 0);
    std::string expected_obb = obb_dir + "/main.obb";
    TEST_CHECK(std::strcmp(abi_translate_path("/sdcard/Android/obb/com.example.testapp/main.obb", buf, sizeof(buf)),
                           expected_obb.c_str()) == 0);
    TEST_CHECK(std::strcmp(abi_translate_path("/storage/emulated/0/Android/obb/com.example.testapp", buf, sizeof(buf)),
                           obb_dir.c_str()) == 0);

    /* Boundary guard: sibling package must not match */
    const char *other = "/data/data/com.example.testapp_other/files";
    TEST_CHECK(abi_translate_path(other, buf, sizeof(buf)) == other);
    rm_rf_dir(base.c_str());
    std::printf("[PASS] test_bionic_path_and_dirs\n");
}

static uintptr_t g_test_real_addr = 0;
static int g_test_interposed_called = 0;
static void stub_interposed_target(void) { g_test_interposed_called++; }
static uintptr_t test_interposer(uintptr_t real_addr) {
    g_test_real_addr = real_addr;
    return (uintptr_t)stub_interposed_target;
}

static void test_dlsym_interposer_and_system_handles(void) {
    size_t n_egl = 0;
    const so_default_dynlib *egl_tbl = egl_gles_m2_get_entries(&n_egl);
    TEST_CHECK(talos_dynlib_register(egl_tbl, n_egl) == 0);

    void *h_gles = abi_dlopen("libGLESv2.so", 0);
    void *h_egl = abi_dlopen("libEGL.so", 0);
    void *h_sys = abi_dlopen("libc.so", 0);
    void *h_sles = abi_dlopen("libOpenSLES.so", 0);
    TEST_CHECK(h_gles != nullptr && h_egl != nullptr && h_sys != nullptr);
    TEST_CHECK(h_sles == nullptr);

    /* Strict isolation: libc symbols must NOT resolve via libGLESv2 or libEGL */
    TEST_CHECK(abi_dlsym(h_gles, "printf") == nullptr);
    TEST_CHECK(abi_dlsym(h_egl, "glGetString") == nullptr);
    TEST_CHECK(abi_dlsym(h_gles, "glGetString") != nullptr);
    TEST_CHECK(abi_dlsym(h_sys, "stat") != nullptr);

    /* Interposer wraps RTLD_DEFAULT / talos_lookup_dynlib matches */
    TEST_CHECK(abi_dlsym_register_interposer("glFinish", test_interposer) == 0);
    void *resolved = abi_dlsym(nullptr, "glFinish");
    TEST_CHECK(resolved == (void *)stub_interposed_target);
    TEST_CHECK(g_test_real_addr == egl_gles_m2_lookup("glFinish"));
    ((void (*)(void))resolved)();
    TEST_CHECK(g_test_interposed_called == 1);
    abi_dlsym_clear_interposers();
    std::printf("[PASS] test_dlsym_interposer_and_system_handles\n");
}

static void test_headless_egl_gles_softfp(void) {
    egl_gles_m2_reset_counters();
    size_t n_egl = 0;
    TEST_CHECK(talos_dynlib_register(egl_gles_m2_get_entries(&n_egl), n_egl) == 0);

    /* M2 EGL backend descriptor wraps the headless table accessors. */
    const egl_backend_desc_t *m2_backend = egl_gles_m2_get_backend();
    TEST_CHECK(m2_backend != nullptr && m2_backend->name != nullptr);
    TEST_CHECK(m2_backend->get_entries == egl_gles_m2_get_entries);
    TEST_CHECK(m2_backend->lookup == egl_gles_m2_lookup);
    TEST_CHECK(m2_backend->reset_counters == egl_gles_m2_reset_counters);
    size_t n_desc = 0;
    TEST_CHECK(m2_backend->get_entries(&n_desc) == egl_gles_m2_get_entries(&n_egl));
    TEST_CHECK(n_desc == n_egl);

    typedef void *(ABI_SOFTFP *get_disp_fn)(void *);
    typedef unsigned int (ABI_SOFTFP *init_fn)(void *, int *, int *);
    typedef void *(ABI_SOFTFP *create_pb_fn)(void *, void *, const int *);
    typedef unsigned int (ABI_SOFTFP *query_surf_fn)(void *, void *, int, int *);
    typedef void *(ABI_SOFTFP *create_ctx_fn)(void *, void *, void *, const int *);
    typedef unsigned int (ABI_SOFTFP *make_cur_fn)(void *, void *, void *, void *);
    typedef void *(ABI_SOFTFP *get_cur_fn)(void);
    typedef void *(ABI_SOFTFP *get_proc_fn)(const char *);
    typedef unsigned int (ABI_SOFTFP *swap_fn)(void *, void *);

    auto p_getDisp = (get_disp_fn)egl_gles_m2_lookup("eglGetDisplay");
    auto p_init = (init_fn)egl_gles_m2_lookup("eglInitialize");
    auto p_pb = (create_pb_fn)egl_gles_m2_lookup("eglCreatePbufferSurface");
    auto p_qs = (query_surf_fn)egl_gles_m2_lookup("eglQuerySurface");
    auto p_ctx = (create_ctx_fn)egl_gles_m2_lookup("eglCreateContext");
    auto p_mc = (make_cur_fn)egl_gles_m2_lookup("eglMakeCurrent");
    auto p_gc = (get_cur_fn)egl_gles_m2_lookup("eglGetCurrentContext");
    auto p_gp = (get_proc_fn)egl_gles_m2_lookup("eglGetProcAddress");
    auto p_swap = (swap_fn)egl_gles_m2_lookup("eglSwapBuffers");

    void *dpy = p_getDisp(nullptr);
    int maj = 0, min = 0;
    TEST_CHECK(p_init(dpy, &maj, &min) == 1 && maj == 1 && min == 4);

    int pb_attrs[] = {0x3057, 1, 0x3056, 1, 0x3038};
    void *surf = p_pb(dpy, (void *)1, pb_attrs);
    int w = 0, h = 0;
    TEST_CHECK(p_qs(dpy, surf, 0x3057, &w) == 1 && w == 1);
    TEST_CHECK(p_qs(dpy, surf, 0x3056, &h) == 1 && h == 1);

    void *ctx = p_ctx(dpy, (void *)1, nullptr, nullptr);
    TEST_CHECK(p_gc() == nullptr);
    TEST_CHECK(p_mc(dpy, surf, surf, ctx) == 1);
    TEST_CHECK(p_gc() == ctx);

    typedef const char *(ABI_SOFTFP *gl_str_fn)(unsigned int);
    typedef unsigned int (ABI_SOFTFP *gl_chk_fbo_fn)(unsigned int);
    /* GCC drops pcs("aapcs") on pointer typedefs: model softfp floats as raw uint32_t bits. */
    typedef void (*gl_clear_color_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (ABI_SOFTFP *gl_clear_fn)(unsigned int);
    typedef void (ABI_SOFTFP *gl_ub_name_fn)(unsigned int, unsigned int, int, int *, char *);
    typedef void (ABI_SOFTFP *gl_ub_iv_fn)(unsigned int, unsigned int, unsigned int, int *);
    typedef void (ABI_SOFTFP *gl_unis_iv_fn)(unsigned int, int, const unsigned int *, unsigned int, int *);
    typedef void (ABI_SOFTFP *gl_obj_lbl_fn)(unsigned int, unsigned int, int, int *, char *);
    typedef void (ABI_SOFTFP *gl_prog_iface_fn)(unsigned int, unsigned int, unsigned int, int *);
    typedef void (ABI_SOFTFP *gl_prog_res_name_fn)(unsigned int, unsigned int, unsigned int, int, int *, char *);
    typedef void (ABI_SOFTFP *gl_prog_res_iv_fn)(unsigned int, unsigned int, unsigned int, int,
                                                  const unsigned int *, int, int *, int *);

    auto p_glGetString = (gl_str_fn)p_gp("glGetString");
    auto p_glCheckFbo = (gl_chk_fbo_fn)p_gp("glCheckFramebufferStatus");
    auto p_glClearColor = (gl_clear_color_fn)p_gp("glClearColor");
    auto p_glClear = (gl_clear_fn)p_gp("glClear");
    TEST_CHECK(p_glGetString && p_glCheckFbo && p_glClearColor && p_glClear);
    TEST_CHECK(std::strncmp(p_glGetString(0x1F02), "OpenGL ES 2.0", 13) == 0);
    TEST_CHECK(p_glCheckFbo(0x8D40) == 0x8CD5);

    /* Verify multi-argument GL query stubs match exact arity & parameter positions */
    auto p_glGetActiveUniformBlockName = (gl_ub_name_fn)p_gp("glGetActiveUniformBlockName");
    auto p_glGetActiveUniformBlockiv = (gl_ub_iv_fn)p_gp("glGetActiveUniformBlockiv");
    auto p_glGetActiveUniformsiv = (gl_unis_iv_fn)p_gp("glGetActiveUniformsiv");
    auto p_glGetObjectLabel = (gl_obj_lbl_fn)p_gp("glGetObjectLabel");
    auto p_glGetProgramInterfaceiv = (gl_prog_iface_fn)p_gp("glGetProgramInterfaceiv");
    auto p_glGetProgramResourceName = (gl_prog_res_name_fn)p_gp("glGetProgramResourceName");
    auto p_glGetProgramResourceiv = (gl_prog_res_iv_fn)p_gp("glGetProgramResourceiv");
    TEST_CHECK(p_glGetActiveUniformBlockName && p_glGetActiveUniformBlockiv && p_glGetActiveUniformsiv &&
               p_glGetObjectLabel && p_glGetProgramInterfaceiv && p_glGetProgramResourceName &&
               p_glGetProgramResourceiv);

    int qlen = -1;
    char qstr[16] = "sentinel";
    p_glGetActiveUniformBlockName(1, 0, (int)sizeof(qstr), &qlen, qstr);
    TEST_CHECK(qlen == 0 && qstr[0] == '\0');

    int qval = -1;
    p_glGetActiveUniformBlockiv(1, 0, 0x8A40, &qval);
    TEST_CHECK(qval == 0);

    static const unsigned int ro_indices[2] = {7u, 9u};
    int qparams[2] = {-1, -1};
    p_glGetActiveUniformsiv(1, 2, ro_indices, 0x8A37, qparams);
    TEST_CHECK(qparams[0] == 0 && qparams[1] == 0);

    qlen = -1; std::strcpy(qstr, "sentinel");
    p_glGetObjectLabel(0x82E2, 1, (int)sizeof(qstr), &qlen, qstr);
    TEST_CHECK(qlen == 0 && qstr[0] == '\0');

    qval = -1;
    p_glGetProgramInterfaceiv(1, 0x92E1, 0x92F5, &qval);
    TEST_CHECK(qval == 0);

    qlen = -1; std::strcpy(qstr, "sentinel");
    p_glGetProgramResourceName(1, 0x92E1, 0, (int)sizeof(qstr), &qlen, qstr);
    TEST_CHECK(qlen == 0 && qstr[0] == '\0');

    static const unsigned int ro_props[1] = {0x92F9};
    qlen = -1; qval = -1;
    p_glGetProgramResourceiv(1, 0x92E1, 0, 1, ro_props, 1, &qlen, &qval);
    TEST_CHECK(qlen == 0 && qval == 0);

    p_glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    p_glClear(0x4000);
    p_swap(dpy, surf);
    TEST_CHECK(gl_m2_get_draw_count() == 1);
    TEST_CHECK(egl_m2_get_swap_count() == 1);
    std::printf("[PASS] test_headless_egl_gles_softfp\n");
}

static ABI_SOFTFP jfloat guest_softfp_location(JNIEnv *, jobject,
                                               jfloat a, jfloat b, jfloat c, jfloat d, jdouble e, jfloat f) {
    return (jfloat)(a + b + c + d + e + f);
}

static void *jni_worker_thread(void *arg) {
    int tid = (int)(uintptr_t)arg;
    TEST_CHECK(tid >= 0);
    JavaVM *jvm = (JavaVM *)jni_m2_get_javavm_softfp();
    JNIEnv *env = nullptr;
    TEST_CHECK(jvm->AttachCurrentThread(&env, nullptr) == JNI_OK && env != nullptr);

    jclass act_cls = env->FindClass("com/example/testapp/TestActivity");
    jclass wm_cls = env->FindClass("android/view/WindowManager");
    jclass disp_cls = env->FindClass("android/view/Display");
    jmethodID mid_pkg = env->GetMethodID(act_cls, "getPackageName", "()Ljava/lang/String;");
    jmethodID mid_wm = env->GetMethodID(act_cls, "getWindowManager", "()Landroid/view/WindowManager;");
    jmethodID mid_defd = env->GetMethodID(wm_cls, "getDefaultDisplay", "()Landroid/view/Display;");
    jmethodID mid_w = env->GetMethodID(disp_cls, "getWidth", "()I");
    TEST_CHECK(act_cls && wm_cls && disp_cls && mid_pkg && mid_wm && mid_defd && mid_w);

    auto act_obj = (jobject)m2_get_activity_obj().get();
    for (int i = 0; i < 200; i++) {
        env->PushLocalFrame(32);
        jobject s = env->CallObjectMethod(act_obj, mid_pkg);
        const char *cs = env->GetStringUTFChars((jstring)s, nullptr);
        TEST_CHECK(cs && std::strcmp(cs, "com.example.testapp") == 0);
        env->ReleaseStringUTFChars((jstring)s, cs);
        jobject wm = env->CallObjectMethod(act_obj, mid_wm);
        jobject disp = wm ? env->CallObjectMethod(wm, mid_defd) : nullptr;
        TEST_CHECK(disp != nullptr && env->CallIntMethod(disp, mid_w) == 800);
        env->PopLocalFrame(nullptr);
    }
    TEST_CHECK(jvm->DetachCurrentThread() == JNI_OK);
    return nullptr;
}

static int g_custom_jni_hook_called = 0;

static void test_custom_register_jni(void *raw_env, void *user_data) {
    int *marker = static_cast<int *>(user_data);
    TEST_CHECK(marker && *marker == 777);
    jnivm::ENV *env = talos_jni_env(raw_env);
    auto cl = env->GetClass("com/example/plugin/CustomHelper");
    cl->Hook(env, "ping", +[](jnivm::ENV *e, jint v) -> std::shared_ptr<jnivm::String> {
        g_custom_jni_hook_called++;
        return talos_jni_make_string(e, v == 42 ? "pong" : "nope");
    });
}

static void test_libjnivm_surface_concurrency_and_softfp(void) {
    std::string data_dir = make_temp_dir("talos_m2_jni");
    static const m2_unity_setting_t k_settings[] = {
        {"custom_flag", M2_SETTING_BOOL, 1, 0, nullptr},
        {"custom_int", M2_SETTING_INT, 0, 99, nullptr},
        {"custom_str", M2_SETTING_STRING, 0, 0, "hello"},
    };
    static const char *const k_denied[] = {"com/example/denied/"};
    m2_device_profile_t dp{};
    dp.model = "TestDevice";
    dp.manufacturer = "ExampleCorp";
    dp.hardware = "test_hw";

    int user_marker = 777;
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.frames = 1;
    cfg.package_name = "com.example.testapp";
    cfg.activity_class = "com.example.testapp.TestActivity";
    cfg.version_code = 42;
    cfg.version_name = "2.1.0";
    cfg.display_width = 800;
    cfg.display_height = 600;
    cfg.display_dpi = 240;
    cfg.device_profile = &dp;
    cfg.extra_settings = k_settings;
    cfg.extra_setting_count = 3;
    cfg.denied_class_prefixes = k_denied;
    cfg.denied_class_prefix_count = 1;
    cfg.on_register_jni = test_custom_register_jni;
    cfg.hook_user_data = &user_marker;

    g_custom_jni_hook_called = 0;
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);

    /* Default and custom probe deny-list verification */
    TEST_CHECK(jenv->FindClass("com/unity3d/ads/android/unity3d/UnityAdsUnityEngineWrapper") == nullptr);
    TEST_CHECK(jenv->FindClass("com/example/denied/SecretAnalytics") == nullptr);
    TEST_CHECK(jni_m2_get_denied_probe_count() == 2);

    /* Verify custom plugin hook registered via on_register_jni */
    jclass cust_cls = jenv->FindClass("com/example/plugin/CustomHelper");
    TEST_CHECK(cust_cls != nullptr);
    jmethodID m_ping = jenv->GetStaticMethodID(cust_cls, "ping", "(I)Ljava/lang/String;");
    TEST_CHECK(m_ping != nullptr);
    auto ping_res = (jstring)jenv->CallStaticObjectMethod(cust_cls, m_ping, (jint)42);
    const char *ping_utf = ping_res ? jenv->GetStringUTFChars(ping_res, nullptr) : nullptr;
    TEST_CHECK(ping_utf && std::strcmp(ping_utf, "pong") == 0);
    jenv->ReleaseStringUTFChars(ping_res, ping_utf);
    TEST_CHECK(g_custom_jni_hook_called == 1);

    /* Verify dynamic Build.* and ro.product.* system properties */
    char prop_buf[92] = {0};
    TEST_CHECK(abi___system_property_get("ro.product.model", prop_buf) > 0 &&
               std::strcmp(prop_buf, "TestDevice") == 0);
    TEST_CHECK(abi___system_property_get("ro.hardware", prop_buf) > 0 &&
               std::strcmp(prop_buf, "test_hw") == 0);

    /* Verify UnityPlayer.getSettings() includes extra_settings */
    jobject up_obj = (jobject)talos_jni_get_unity_player().get();
    jclass up_cls_pre = jenv->FindClass("com/unity3d/player/UnityPlayer");
    jmethodID m_get_settings = jenv->GetMethodID(up_cls_pre, "getSettings", "()Landroid/os/Bundle;");
    jobject settings_bnd = jenv->CallObjectMethod(up_obj, m_get_settings);
    jclass bnd_cls = jenv->FindClass("android/os/Bundle");
    jmethodID m_bnd_getb = jenv->GetMethodID(bnd_cls, "getBoolean", "(Ljava/lang/String;Z)Z");
    jmethodID m_bnd_geti = jenv->GetMethodID(bnd_cls, "getInt", "(Ljava/lang/String;I)I");
    jmethodID m_bnd_gets = jenv->GetMethodID(bnd_cls, "getString", "(Ljava/lang/String;)Ljava/lang/String;");
    TEST_CHECK(jenv->CallBooleanMethod(settings_bnd, m_bnd_getb, jenv->NewStringUTF("custom_flag"), JNI_FALSE) == JNI_TRUE);
    TEST_CHECK(jenv->CallIntMethod(settings_bnd, m_bnd_geti, jenv->NewStringUTF("custom_int"), 0) == 99);
    auto bnd_str = (jstring)jenv->CallObjectMethod(settings_bnd, m_bnd_gets, jenv->NewStringUTF("custom_str"));
    const char *bnd_utf = bnd_str ? jenv->GetStringUTFChars(bnd_str, nullptr) : nullptr;
    TEST_CHECK(bnd_utf && std::strcmp(bnd_utf, "hello") == 0);
    jenv->ReleaseStringUTFChars(bnd_str, bnd_utf);

    /* Context & DisplayMetrics & SharedPreferences softfp float checks */
    jobject act = (jobject)m2_get_activity_obj().get();
    jclass ctx_cls = jenv->FindClass("android/content/Context");
    jmethodID m_prefs = jenv->GetMethodID(ctx_cls, "getSharedPreferences",
                                          "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
    jobject prefs = jenv->CallObjectMethod(act, m_prefs, jenv->NewStringUTF("test"), 0);
    jclass prefs_cls = jenv->FindClass("android/content/SharedPreferences");
    jclass ed_cls = jenv->FindClass("android/content/SharedPreferences$Editor");
    jmethodID m_edit = jenv->GetMethodID(prefs_cls, "edit", "()Landroid/content/SharedPreferences$Editor;");
    jmethodID m_putf = jenv->GetMethodID(ed_cls, "putFloat",
                                         "(Ljava/lang/String;F)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_getf = jenv->GetMethodID(prefs_cls, "getFloat", "(Ljava/lang/String;F)F");
    jobject ed = jenv->CallObjectMethod(prefs, m_edit);
    jenv->CallObjectMethod(ed, m_putf, jenv->NewStringUTF("vol"), 0.375f);

    /* Verify softfp CallFloatMethod returns IEEE-754 float in r0 (0x3ec00000) */
    typedef uint32_t (*call_float_varg_t)(JNIEnv *, jobject, jmethodID, ...);
    call_float_varg_t fn_softfp_getf = nullptr;
    {
        void *raw_fn = (void *)jenv->functions->CallFloatMethod;
        std::memcpy(&fn_softfp_getf, &raw_fn, sizeof(raw_fn));
    }
    uint32_t bits = fn_softfp_getf(jenv, prefs, m_getf, jenv->NewStringUTF("vol"), 0.0f);
    jfloat read_vol = 0.0f;
    std::memcpy(&read_vol, &bits, sizeof(read_vol));
    TEST_CHECK(std::fabs(read_vol - 0.375f) < 1e-6f);

    /* Verify softfp CallFloatMethodA + Get/SetFloatField */
    jvalue args_getf[2]{};
    args_getf[0].l = jenv->NewStringUTF("vol");
    args_getf[1].f = 0.0f;
    typedef uint32_t (ABI_SOFTFP *call_float_a_t)(JNIEnv *, jobject, jmethodID, jvalue *);
    call_float_a_t fn_softfp_getf_a = nullptr;
    {
        void *raw_a = (void *)jenv->functions->CallFloatMethodA;
        std::memcpy(&fn_softfp_getf_a, &raw_a, sizeof(raw_a));
    }
    uint32_t bits_a = fn_softfp_getf_a(jenv, prefs, m_getf, args_getf);
    jfloat read_vol_a = 0.0f;
    std::memcpy(&read_vol_a, &bits_a, sizeof(read_vol_a));
    TEST_CHECK(std::fabs(read_vol_a - 0.375f) < 1e-6f);

    jclass dm_cls = jenv->FindClass("android/util/DisplayMetrics");
    jmethodID dm_ctor = jenv->GetMethodID(dm_cls, "<init>", "()V");
    jobject dm = jenv->NewObject(dm_cls, dm_ctor);
    jfieldID f_xdpi = jenv->GetFieldID(dm_cls, "xdpi", "F");
    typedef uint32_t (ABI_SOFTFP *get_ff_t)(JNIEnv *, jobject, jfieldID);
    typedef void (ABI_SOFTFP *set_ff_t)(JNIEnv *, jobject, jfieldID, uint32_t);
    auto fn_getff = (get_ff_t)(void *)jenv->functions->GetFloatField;
    auto fn_setff = (set_ff_t)(void *)jenv->functions->SetFloatField;
    uint32_t f_bits_in = 0;
    jfloat target_dpi = 264.5f;
    std::memcpy(&f_bits_in, &target_dpi, sizeof(target_dpi));
    fn_setff(jenv, dm, f_xdpi, f_bits_in);
    uint32_t f_bits_out = fn_getff(jenv, dm, f_xdpi);
    jfloat got_dpi = 0.0f;
    std::memcpy(&got_dpi, &f_bits_out, sizeof(got_dpi));
    TEST_CHECK(std::fabs(got_dpi - target_dpi) < 1e-5f);

    /* Verify AudioManager.PROPERTY_OUTPUT_SAMPLE_RATE static field & getProperty */
    jclass am_cls = jenv->FindClass("android/media/AudioManager");
    jfieldID f_sr = jenv->GetStaticFieldID(am_cls, "PROPERTY_OUTPUT_SAMPLE_RATE", "Ljava/lang/String;");
    TEST_CHECK(f_sr != nullptr);
    jstring sr_key = (jstring)jenv->GetStaticObjectField(am_cls, f_sr);
    TEST_CHECK(sr_key != nullptr);
    jmethodID m_get_svc = jenv->GetMethodID(ctx_cls, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;");
    jobject am_obj = jenv->CallObjectMethod(act, m_get_svc, jenv->NewStringUTF("audio"));
    jmethodID m_get_prop = jenv->GetMethodID(am_cls, "getProperty", "(Ljava/lang/String;)Ljava/lang/String;");
    jstring sr_val = (jstring)jenv->CallObjectMethod(am_obj, m_get_prop, sr_key);
    const char *sr_chars = sr_val ? jenv->GetStringUTFChars(sr_val, nullptr) : nullptr;
    TEST_CHECK(sr_chars && std::strcmp(sr_chars, "44100") == 0);
    jenv->ReleaseStringUTFChars(sr_val, sr_chars);

    /* Verify ToReflectedMethod/Field + GlobalRef/WeakGlobalRef + ReflectionHelper.getConstructorID */
    jclass rh_cls = jenv->FindClass("com/unity3d/player/ReflectionHelper");
    jmethodID m_get_ctor = jenv->GetStaticMethodID(
        rh_cls, "getConstructorID",
        "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Constructor;");
    jclass intent_cls = jenv->FindClass("android/content/Intent");
    TEST_CHECK(rh_cls && m_get_ctor && intent_cls);
    jobject refl_ctor = jenv->CallStaticObjectMethod(rh_cls, m_get_ctor, intent_cls,
                                                     jenv->NewStringUTF("(Ljava/lang/String;)V"));
    TEST_CHECK(refl_ctor != nullptr);
    jobject g_refl_ctor = jenv->NewGlobalRef(refl_ctor);
    jweak w_refl_ctor = jenv->NewWeakGlobalRef(refl_ctor);
    jmethodID ctor_from_local = jenv->FromReflectedMethod(refl_ctor);
    jmethodID ctor_from_global = jenv->FromReflectedMethod(g_refl_ctor);
    jmethodID ctor_from_weak = jenv->FromReflectedMethod(w_refl_ctor);
    TEST_CHECK(ctor_from_local != nullptr);
    TEST_CHECK(ctor_from_local == ctor_from_global && ctor_from_local == ctor_from_weak);
    TEST_CHECK(jenv->FromReflectedMethod(jenv->NewStringUTF("not_a_method")) == nullptr);
    jobject to_f = jenv->ToReflectedMethod(intent_cls, ctor_from_local, JNI_FALSE);
    jobject to_t = jenv->ToReflectedMethod(intent_cls, ctor_from_local, JNI_TRUE);
    TEST_CHECK(to_f != nullptr && to_t != nullptr);
    jenv->DeleteWeakGlobalRef(w_refl_ctor);
    jenv->DeleteGlobalRef(g_refl_ctor);

    jobject refl_field = jenv->ToReflectedField(am_cls, f_sr, JNI_TRUE);
    TEST_CHECK(refl_field != nullptr);
    jobject g_refl_field = jenv->NewGlobalRef(refl_field);
    TEST_CHECK(jenv->FromReflectedField(refl_field) == f_sr);
    TEST_CHECK(jenv->FromReflectedField(g_refl_field) == f_sr);
    TEST_CHECK(jenv->FromReflectedField(refl_ctor) == nullptr);
    jenv->DeleteGlobalRef(g_refl_field);

    /* Verify Method::j2invoke with ABI_SOFTFP RegisterNatives method taking floats/double */
    jclass up_cls_j = jenv->FindClass("com/unity3d/player/UnityPlayer");
    JNINativeMethod nm = {const_cast<char *>("testSoftfpLoc"),
                          const_cast<char *>("(FFFFDF)F"),
                          (void *)&guest_softfp_location};
    TEST_CHECK(jenv->RegisterNatives(up_cls_j, &nm, 1) == 0);
    auto up_cls = jnivm::ENV::FromJNIEnv(jenv)->GetClass("com/unity3d/player/UnityPlayer");
    auto m_loc = m2_find_registered_native(up_cls, "testSoftfpLoc", "(FFFFDF)F");
    TEST_CHECK(m_loc != nullptr);
    jvalue res = m_loc->invoke(*jenv, m2_get_unity_player_obj().get(),
                               (jfloat)1.5f, (jfloat)2.25f, (jfloat)3.0f, (jfloat)4.0f,
                               (jdouble)5.5, (jfloat)0.75f);
    TEST_CHECK(std::fabs(res.f - 17.0f) < 1e-5f);

    /* Multithreaded stress across 8 threads */
    pthread_t ths[8];
    for (int i = 0; i < 8; i++) {
        TEST_CHECK(pthread_create(&ths[i], nullptr, jni_worker_thread, (void *)(uintptr_t)i) == 0);
    }
    for (int i = 0; i < 8; i++) {
        TEST_CHECK(pthread_join(ths[i], nullptr) == 0);
    }

    jni_m2_shutdown();
    rm_rf_dir(data_dir.c_str());
    std::printf("[PASS] test_libjnivm_surface_concurrency_and_softfp\n");
}

static talos_jni_hook_entry_t make_partial_hook(talos_jni_hook_kind_t kind, const char *cls,
                                                const char *member, const char *sig,
                                                const char *spec) {
    talos_jni_hook_entry_t h{};
    h.kind = kind;
    h.class_name = const_cast<char *>(cls);
    h.member_name = const_cast<char *>(member);
    h.signature = const_cast<char *>(sig);
    h.return_spec = const_cast<char *>(spec);
    return h;
}

static void test_partial_jni_hook_install_warns_and_boots(void) {
    std::string tmp = make_temp_dir("talos_m2_partial_hooks");
    std::string data_dir = tmp + "/data";
    std::string err_path = tmp + "/stderr.log";

    talos_jni_hook_entry_t hooks[2];
    hooks[0] = make_partial_hook(TALOS_HOOK_STATIC_METHOD, "com/example/PartialHooks",
                                 "partialInt", "()I", "77");
    hooks[1] = make_partial_hook(TALOS_HOOK_STATIC_METHOD, "com/example/PartialHooks",
                                 "", "()V", "void");

    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.partial";
    cfg.frames = 1;
    cfg.jni_hooks = hooks;
    cfg.jni_hook_count = 2;

    std::fflush(stderr);
    int saved_stderr = dup(STDERR_FILENO);
    TEST_CHECK(saved_stderr >= 0);
    int err_fd = open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    TEST_CHECK(err_fd >= 0);
    TEST_CHECK(dup2(err_fd, STDERR_FILENO) >= 0);
    close(err_fd);

    int init_rc = jni_m2_init(&cfg);

    std::fflush(stderr);
    TEST_CHECK(dup2(saved_stderr, STDERR_FILENO) >= 0);
    close(saved_stderr);
    TEST_CHECK(init_rc == 0);

    std::string captured;
    {
        std::FILE *f = std::fopen(err_path.c_str(), "rb");
        TEST_CHECK(f != nullptr);
        char buf[512];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) captured.append(buf, n);
        std::fclose(f);
    }
    TEST_CHECK(captured.find("[JNI-HOOK] WARN: installed 1 of 2 configured hook(s)") !=
               std::string::npos);
    TEST_CHECK(captured.find("skipping hook #1") != std::string::npos);

    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);
    jclass hook_cls = jenv->FindClass("com/example/PartialHooks");
    TEST_CHECK(hook_cls != nullptr);
    jmethodID m_int = jenv->GetStaticMethodID(hook_cls, "partialInt", "()I");
    TEST_CHECK(m_int != nullptr);
    TEST_CHECK(jenv->CallStaticIntMethod(hook_cls, m_int) == 77);

    jni_m2_shutdown();
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_partial_jni_hook_install_warns_and_boots\n");
}

static int g_cocos_onload = 0;
static int g_cocos_init_calls = 0;
static int g_cocos_init_w = 0;
static int g_cocos_init_h = 0;
static int g_cocos_render_calls = 0;
static int g_cocos_resize_calls = 0;
static int g_cocos_resize_w = 0;
static int g_cocos_resize_h = 0;
static int g_cocos_resume_calls = 0;
static int g_cocos_pause_calls = 0;
static int g_cocos_touch_begin_calls = 0;
static int g_cocos_touch_id = -1;
static float g_cocos_touch_x = 0.0f;
static float g_cocos_touch_y = 0.0f;
static int g_cocos_touch_move_calls = 0;
static int g_cocos_move_count = 0;
static int g_cocos_move_id = -1;
static float g_cocos_move_x = 0.0f;
static float g_cocos_move_y = 0.0f;
static int g_cocos_key_calls = 0;
static int g_cocos_key_code = -1;
static int g_cocos_input_injected = 0;
static int g_cocos_paths_calls = 0;
static std::string g_cocos_paths_value;
static int g_cocos_bitmap_calls = 0;
static int g_cocos_bitmap_w = 0;
static int g_cocos_bitmap_h = 0;
static std::vector<uint8_t> g_cocos_bitmap_dc;

static ABI_SOFTFP jint fake_cocos_jni_onload(JavaVM *, void *) {
    g_cocos_onload++;
    return JNI_VERSION_1_4;
}
static ABI_SOFTFP void fake_cocos_native_init(JNIEnv *, jclass, jint w, jint h) {
    g_cocos_init_calls++;
    g_cocos_init_w = w;
    g_cocos_init_h = h;
}
static ABI_SOFTFP void fake_cocos_native_render(JNIEnv *jenv, jclass) {
    g_cocos_render_calls++;
    if (g_cocos_render_calls == 1 && jenv) {
        jclass bmp_cls = jenv->FindClass("org/cocos2dx/lib/Cocos2dxBitmap");
        if (bmp_cls) {
            jmethodID m_create = jenv->GetStaticMethodID(
                bmp_cls, "createTextBitmap", "(Ljava/lang/String;Ljava/lang/String;IIII)V");
            if (m_create) {
                jstring jtext = jenv->NewStringUTF("Hello");
                jstring jfont = jenv->NewStringUTF("Arial");
                jenv->CallStaticVoidMethod(bmp_cls, m_create, jtext, jfont, (jint)24, (jint)3,
                                           (jint)0, (jint)0);
                if (jtext) jenv->DeleteLocalRef(jtext);
                if (jfont) jenv->DeleteLocalRef(jfont);
            }
        }
    }
}
static ABI_SOFTFP void fake_cocos_native_resize(JNIEnv *, jclass, jint w, jint h) {
    g_cocos_resize_calls++;
    g_cocos_resize_w = w;
    g_cocos_resize_h = h;
}
static ABI_SOFTFP void fake_cocos_native_resume(JNIEnv *, jclass) {
    g_cocos_resume_calls++;
}
static ABI_SOFTFP void fake_cocos_native_pause(JNIEnv *, jclass) {
    g_cocos_pause_calls++;
}
static ABI_SOFTFP void fake_cocos_touch_begin(JNIEnv *, jclass, jint pointer_id, jfloat x, jfloat y) {
    g_cocos_touch_begin_calls++;
    g_cocos_touch_id = pointer_id;
    g_cocos_touch_x = x;
    g_cocos_touch_y = y;
}
static ABI_SOFTFP void fake_cocos_touch_move(JNIEnv *jenv, jclass, jintArray ids,
                                             jfloatArray xs, jfloatArray ys) {
    g_cocos_touch_move_calls++;
    jsize n = jenv->GetArrayLength(ids);
    g_cocos_move_count = (int)n;
    if (n > 0) {
        jint id0 = -1;
        jfloat x0 = 0.0f;
        jfloat y0 = 0.0f;
        jenv->GetIntArrayRegion(ids, 0, 1, &id0);
        jenv->GetFloatArrayRegion(xs, 0, 1, &x0);
        jenv->GetFloatArrayRegion(ys, 0, 1, &y0);
        g_cocos_move_id = (int)id0;
        g_cocos_move_x = x0;
        g_cocos_move_y = y0;
    }
}
static ABI_SOFTFP jboolean fake_cocos_key_down(JNIEnv *, jclass, jint keycode) {
    g_cocos_key_calls++;
    g_cocos_key_code = keycode;
    return JNI_TRUE;
}
static ABI_SOFTFP void fake_cocos_set_paths(JNIEnv *jenv, jclass, jstring jpath) {
    g_cocos_paths_calls++;
    const char *utf = jpath ? jenv->GetStringUTFChars(jpath, nullptr) : nullptr;
    if (utf) {
        g_cocos_paths_value = utf;
        jenv->ReleaseStringUTFChars(jpath, utf);
    }
}
static ABI_SOFTFP void fake_cocos_native_bitmap_dc(JNIEnv *jenv, jclass, jint w, jint h,
                                                   jbyteArray pixels) {
    g_cocos_bitmap_calls++;
    g_cocos_bitmap_w = w;
    g_cocos_bitmap_h = h;
    g_cocos_bitmap_dc.clear();
    if (jenv && pixels) {
        jsize n = jenv->GetArrayLength(pixels);
        if (n > 0) {
            g_cocos_bitmap_dc.resize((size_t)n);
            jenv->GetByteArrayRegion(pixels, 0, n,
                                     reinterpret_cast<jbyte *>(g_cocos_bitmap_dc.data()));
        }
    }
}

static std::vector<m2_input_event_t> g_cocos_input_events;
static size_t g_cocos_input_idx = 0;

static int fake_cocos_pop_input_event(m2_input_event_t *out_ev) {
    if (!out_ev || g_cocos_input_idx >= g_cocos_input_events.size()) return 0;
    *out_ev = g_cocos_input_events[g_cocos_input_idx++];
    return 1;
}
static int fake_cocos_pop_focus_event(int *out_has_focus) {
    if (out_has_focus) *out_has_focus = 1;
    return 0;
}
static void fake_cocos_on_input_injected(void) {
    g_cocos_input_injected++;
}

static void add_fake_cocos_sym(std::vector<Elf32_Sym> &syms, std::string &strtab,
                               const char *name, void *fn) {
    Elf32_Sym s{};
    s.st_name = (Elf32_Word)strtab.size();
    strtab += name;
    strtab.push_back('\0');
    s.st_value = (Elf32_Addr)(uintptr_t)fn;
    s.st_size = 0;
    s.st_info = ELF32_ST_INFO(STB_GLOBAL, STT_FUNC);
    s.st_other = 0;
    s.st_shndx = 1;
    syms.push_back(s);
}

static void reset_cocos_mock_counters(void) {
    g_cocos_onload = 0;
    g_cocos_init_calls = 0;
    g_cocos_init_w = 0;
    g_cocos_init_h = 0;
    g_cocos_render_calls = 0;
    g_cocos_resize_calls = 0;
    g_cocos_resize_w = 0;
    g_cocos_resize_h = 0;
    g_cocos_resume_calls = 0;
    g_cocos_pause_calls = 0;
    g_cocos_touch_begin_calls = 0;
    g_cocos_touch_id = -1;
    g_cocos_touch_x = 0.0f;
    g_cocos_touch_y = 0.0f;
    g_cocos_touch_move_calls = 0;
    g_cocos_move_count = 0;
    g_cocos_move_id = -1;
    g_cocos_move_x = 0.0f;
    g_cocos_move_y = 0.0f;
    g_cocos_key_calls = 0;
    g_cocos_key_code = -1;
    g_cocos_input_injected = 0;
    g_cocos_paths_calls = 0;
    g_cocos_paths_value.clear();
    g_cocos_bitmap_calls = 0;
    g_cocos_bitmap_w = 0;
    g_cocos_bitmap_h = 0;
    g_cocos_bitmap_dc.clear();
    g_cocos_input_events.clear();
    g_cocos_input_idx = 0;
}

static void test_cocos2dx_boot_rejects_invalid_modules(void) {
    m2_config_t cfg{};
    cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
    so_module dummy{};
    TEST_CHECK(talos_boot_cocos2dx(nullptr, 0, &cfg, nullptr, nullptr) == -1);
    TEST_CHECK(talos_boot_cocos2dx(&dummy, 1, nullptr, nullptr, nullptr) == -1);
    TEST_CHECK(talos_boot_cocos2dx(&dummy, 1, &cfg, nullptr, nullptr) == -1);
    std::printf("[PASS] test_cocos2dx_boot_rejects_invalid_modules\n");
}

static void test_cocos2dx_boot_loop_m2(void) {
    std::string tmp = make_temp_dir("talos_m2_cocos_boot");
    std::string data_dir = tmp + "/data";
    std::string apk = tmp + "/game.apk";
    {
        std::FILE *af = std::fopen(apk.c_str(), "wb");
        TEST_CHECK(af != nullptr);
        std::fputs("fake apk", af);
        std::fclose(af);
    }

    std::vector<Elf32_Sym> syms;
    std::string strtab(1, '\0');
    add_fake_cocos_sym(syms, strtab, "JNI_OnLoad", (void *)&fake_cocos_jni_onload);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeInit",
                       (void *)&fake_cocos_native_init);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeRender",
                       (void *)&fake_cocos_native_render);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeResize",
                       (void *)&fake_cocos_native_resize);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnResume",
                       (void *)&fake_cocos_native_resume);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeOnPause",
                       (void *)&fake_cocos_native_pause);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesBegin",
                       (void *)&fake_cocos_touch_begin);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeTouchesMove",
                       (void *)&fake_cocos_touch_move);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxRenderer_nativeKeyDown",
                       (void *)&fake_cocos_key_down);
    add_fake_cocos_sym(syms, strtab, "Java_org_cocos2dx_lib_Cocos2dxActivity_nativeSetPaths",
                       (void *)&fake_cocos_set_paths);
    add_fake_cocos_sym(syms, strtab,
                       "Java_org_cocos2dx_lib_Cocos2dxBitmap_nativeInitBitmapDC",
                       (void *)&fake_cocos_native_bitmap_dc);

    so_module fake{};
    std::strcpy(fake.name, "libgame.so");
    fake.dynsym = syms.data();
    fake.num_dynsym = syms.size();
    fake.dynstr = strtab.c_str();
    fake.dynstr_size = strtab.size();
    fake.load_base = 0;

    reset_cocos_mock_counters();
    m2_input_event_t touch_down{};
    touch_down.type = M2_INPUT_MOTION;
    touch_down.source = M5_SOURCE_TOUCHSCREEN;
    touch_down.action = M5_ACTION_DOWN;
    touch_down.pointer_count = 1;
    touch_down.pointer_ids[0] = 7;
    touch_down.x[0] = 123.5f;
    touch_down.y[0] = 234.25f;
    touch_down.tool_type = 1;
    g_cocos_input_events.push_back(touch_down);

    m2_input_event_t touch_move{};
    touch_move.type = M2_INPUT_MOTION;
    touch_move.source = M5_SOURCE_TOUCHSCREEN;
    touch_move.action = M5_ACTION_MOVE;
    touch_move.pointer_count = 1;
    touch_move.pointer_ids[0] = 7;
    touch_move.x[0] = 130.5f;
    touch_move.y[0] = 240.25f;
    g_cocos_input_events.push_back(touch_move);

    m2_input_event_t key_down{};
    key_down.type = M2_INPUT_KEY;
    key_down.source = M5_SOURCE_KEYBOARD;
    key_down.action = M5_ACTION_DOWN;
    key_down.keycode = 4;
    g_cocos_input_events.push_back(key_down);

    m2_config_t cfg{};
    cfg.runtime_mode = M2_RUNTIME_COCOS2DX;
    cfg.data_dir = data_dir.c_str();
    cfg.apk_path = apk.c_str();
    cfg.package_name = "com.test.cocos";
    cfg.activity_class = "com/test/CocosActivity";
    cfg.display_width = 640;
    cfg.display_height = 480;
    cfg.frames = 3;
    cfg.use_external_egl = 0;
    cfg.pop_input_event = fake_cocos_pop_input_event;
    cfg.pop_focus_event = fake_cocos_pop_focus_event;
    cfg.on_input_injected = fake_cocos_on_input_injected;

    egl_gles_m2_reset_counters();
    setenv("TALOS_FONT_PATH", "tests/fixtures/test_font.ttf", 1);
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    TEST_CHECK(talos_boot_cocos2dx(&fake, 1, &cfg, nullptr, nullptr) == 0);
    TEST_CHECK(g_cocos_onload == 1);
    TEST_CHECK(g_cocos_init_calls == 1);
    TEST_CHECK(g_cocos_init_w == 640 && g_cocos_init_h == 480);
    TEST_CHECK(g_cocos_resize_calls >= 1);
    TEST_CHECK(g_cocos_resize_w == 640 && g_cocos_resize_h == 480);
    TEST_CHECK(g_cocos_render_calls == 3);
    TEST_CHECK(g_cocos_resume_calls >= 1);
    TEST_CHECK(g_cocos_pause_calls >= 1);
    TEST_CHECK(g_cocos_touch_begin_calls == 1);
    TEST_CHECK(g_cocos_touch_id == 7);
    TEST_CHECK(std::fabs(g_cocos_touch_x - 123.5f) < 0.001f);
    TEST_CHECK(std::fabs(g_cocos_touch_y - 234.25f) < 0.001f);
    TEST_CHECK(g_cocos_touch_move_calls == 1);
    TEST_CHECK(g_cocos_move_count == 1);
    TEST_CHECK(g_cocos_move_id == 7);
    TEST_CHECK(std::fabs(g_cocos_move_x - 130.5f) < 0.001f);
    TEST_CHECK(std::fabs(g_cocos_move_y - 240.25f) < 0.001f);
    TEST_CHECK(g_cocos_key_calls == 1 && g_cocos_key_code == 4);
    TEST_CHECK(g_cocos_input_injected == 3);
    TEST_CHECK(g_cocos_paths_calls == 1);
    TEST_CHECK(g_cocos_paths_value == apk);
    TEST_CHECK(jni_m2_get_rendered_frames() == 3);
    TEST_CHECK(egl_m2_get_swap_count() >= 3);
    TEST_CHECK(g_cocos_bitmap_calls == 1);
    TEST_CHECK(g_cocos_bitmap_w > 0 && g_cocos_bitmap_h > 0);
    TEST_CHECK(g_cocos_bitmap_dc.size() ==
               (size_t)g_cocos_bitmap_w * (size_t)g_cocos_bitmap_h * 4u);
    bool bitmap_nonzero = false;
    for (uint8_t b : g_cocos_bitmap_dc) {
        if (b != 0) {
            bitmap_nonzero = true;
            break;
        }
    }
    TEST_CHECK(bitmap_nonzero);
    for (size_t i = 0; i + 3 < g_cocos_bitmap_dc.size(); i += 4) {
        TEST_CHECK(g_cocos_bitmap_dc[i] == g_cocos_bitmap_dc[i + 1] &&
                   g_cocos_bitmap_dc[i + 1] == g_cocos_bitmap_dc[i + 2] &&
                   g_cocos_bitmap_dc[i + 2] == g_cocos_bitmap_dc[i + 3]);
    }
    jni_m2_shutdown();
    unsetenv("TALOS_FONT_PATH");
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_cocos2dx_boot_loop_m2\n");
}

int main(void) {
    test_bionic_path_and_dirs();
    test_dlsym_interposer_and_system_handles();
    test_headless_egl_gles_softfp();
    test_libjnivm_surface_concurrency_and_softfp();
    test_partial_jni_hook_install_warns_and_boots();
    test_cocos2dx_boot_rejects_invalid_modules();
    test_cocos2dx_boot_loop_m2();
    std::printf("ALL TALOS RUNTIME UNIT TESTS PASSED\n");
    return 0;
}
