#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/so_util.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ftw.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

static int rm_nftw_cb(const char *fpath, const struct stat *, int, struct FTW *) {
    return ::remove(fpath);
}

static void rm_rf_dir(const char *path) {
    if (!path || !*path) return;
    ::nftw(path, rm_nftw_cb, 32, FTW_DEPTH | FTW_PHYS);
}

static std::string make_temp_dir(const char *prefix) {
    char tpl[256];
    std::snprintf(tpl, sizeof(tpl), "/tmp/%s_XXXXXX", prefix);
    char *dir = ::mkdtemp(tpl);
    TEST_CHECK(dir != nullptr);
    return std::string(dir);
}

/* Guest softfp function pointer typedefs */
typedef int          EGLint;
typedef unsigned int EGLBoolean;
typedef void        *EGLDisplay;
typedef void        *EGLConfig;
typedef void        *EGLContext;
typedef void        *EGLSurface;
typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef unsigned int GLbitfield;
typedef int          GLint;
typedef int          GLsizei;
typedef float        GLfloat;
typedef unsigned char GLboolean;

typedef EGLDisplay (ABI_SOFTFP *pfn_eglGetDisplay)(void *);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglTerminate)(EGLDisplay);
typedef const char *(ABI_SOFTFP *pfn_eglQueryString)(EGLDisplay, EGLint);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglGetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint *);
typedef EGLSurface (ABI_SOFTFP *pfn_eglCreateWindowSurface)(EGLDisplay, EGLConfig, void *, const EGLint *);
typedef EGLSurface (ABI_SOFTFP *pfn_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglDestroySurface)(EGLDisplay, EGLSurface);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglQuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);
typedef EGLContext (ABI_SOFTFP *pfn_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglDestroyContext)(EGLDisplay, EGLContext);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef EGLContext (ABI_SOFTFP *pfn_eglGetCurrentContext)(void);
typedef EGLBoolean (ABI_SOFTFP *pfn_eglSwapBuffers)(EGLDisplay, EGLSurface);
typedef void *(ABI_SOFTFP *pfn_eglGetProcAddress)(const char *);

static inline uint32_t f2u(float f) {
    uint32_t u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

struct worker_thread_args {
    EGLDisplay dpy;
    EGLConfig  cfg;
    EGLContext ctx;
    EGLSurface win;
};

static void *worker_render_thread(void *arg) {
    auto *w = (worker_thread_args *)arg;
    auto fn_getDisp  = (pfn_eglGetDisplay)m3_graphics_lookup_proc("eglGetDisplay");
    auto fn_init     = (pfn_eglInitialize)m3_graphics_lookup_proc("eglInitialize");
    auto fn_qstr     = (pfn_eglQueryString)m3_graphics_lookup_proc("eglQueryString");
    auto fn_choose   = (pfn_eglChooseConfig)m3_graphics_lookup_proc("eglChooseConfig");
    auto fn_attrib   = (pfn_eglGetConfigAttrib)m3_graphics_lookup_proc("eglGetConfigAttrib");
    auto fn_pbuf     = (pfn_eglCreatePbufferSurface)m3_graphics_lookup_proc("eglCreatePbufferSurface");
    auto fn_qsurf    = (pfn_eglQuerySurface)m3_graphics_lookup_proc("eglQuerySurface");
    auto fn_dsurf    = (pfn_eglDestroySurface)m3_graphics_lookup_proc("eglDestroySurface");
    auto fn_wsurf    = (pfn_eglCreateWindowSurface)m3_graphics_lookup_proc("eglCreateWindowSurface");
    auto fn_cctx     = (pfn_eglCreateContext)m3_graphics_lookup_proc("eglCreateContext");
    auto fn_dctx     = (pfn_eglDestroyContext)m3_graphics_lookup_proc("eglDestroyContext");
    auto fn_mc       = (pfn_eglMakeCurrent)m3_graphics_lookup_proc("eglMakeCurrent");
    auto fn_curctx   = (pfn_eglGetCurrentContext)m3_graphics_lookup_proc("eglGetCurrentContext");
    auto fn_swap     = (pfn_eglSwapBuffers)m3_graphics_lookup_proc("eglSwapBuffers");

    TEST_CHECK(fn_curctx() == nullptr);

    EGLDisplay dpy = fn_getDisp(nullptr);
    EGLint maj = 0, min = 0;
    TEST_CHECK(fn_init(dpy, &maj, &min) == 1 && maj == 1 && min == 4);
    TEST_CHECK(fn_qstr(dpy, 0x3055) != nullptr && std::strstr(fn_qstr(dpy, 0x3055), "EGL_KHR_image_base") == nullptr);

    /* ES3-only probe should return 0 configs in ES2 mode */
    EGLint es3_only[] = {0x3040, 0x0040, 0x3038};
    EGLint nc = -1;
    TEST_CHECK(fn_choose(dpy, es3_only, nullptr, 0, &nc) == 1 && nc == 0);

    /* Unity combined ES3|ES2 probe (0x44) should return 1 config */
    EGLint combined[] = {0x3040, 0x0044, 0x3038};
    EGLConfig cfg = nullptr;
    TEST_CHECK(fn_choose(dpy, combined, nullptr, 0, &nc) == 1 && nc == 1);
    nc = 0;
    TEST_CHECK(fn_choose(dpy, combined, &cfg, 1, &nc) == 1 && nc == 1 && cfg != nullptr);

    EGLint rtype = 0;
    TEST_CHECK(fn_attrib(dpy, cfg, 0x3040, &rtype) == 1 && (rtype & 0x04) != 0);

    /* 16x16 Pbuffer probe + virtual GL strings + safe destroy */
    EGLint pb_attr[] = {0x3057, 16, 0x3056, 16, 0x3038};
    EGLSurface pb = fn_pbuf(dpy, cfg, pb_attr);
    TEST_CHECK(pb != nullptr);
    EGLint pw = 0, ph = 0;
    TEST_CHECK(fn_qsurf(dpy, pb, 0x3057, &pw) == 1 && pw == 16);
    TEST_CHECK(fn_qsurf(dpy, pb, 0x3056, &ph) == 1 && ph == 16);

    EGLint ctx_es1[] = {0x3098, 1, 0x3038};
    TEST_CHECK(fn_cctx(dpy, cfg, nullptr, ctx_es1) == nullptr);
    EGLint ctx_es3[] = {0x3098, 3, 0x3038};
    TEST_CHECK(fn_cctx(dpy, cfg, nullptr, ctx_es3) == nullptr);
    EGLint ctx_es2[] = {0x3098, 2, 0x3038};
    EGLContext probe_ctx = fn_cctx(dpy, cfg, nullptr, ctx_es2);
    TEST_CHECK(probe_ctx != nullptr);
    TEST_CHECK(fn_mc(dpy, pb, pb, probe_ctx) == 1);

    void *h_gles = abi_dlopen("libGLESv2.so", 0);
    TEST_CHECK(h_gles != nullptr);
    typedef const char *(ABI_SOFTFP *pfn_glGetString)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glGetIntegerv)(GLenum, GLint *);
    typedef void (ABI_SOFTFP *pfn_glBindFramebuffer)(GLenum, GLuint);
    typedef void (ABI_SOFTFP *pfn_glDiscardFramebufferEXT)(GLenum, GLsizei, const GLenum *);
    typedef GLenum (ABI_SOFTFP *pfn_glGetError)(void);

    auto gl_getstr  = (pfn_glGetString)abi_dlsym(h_gles, "glGetString");
    auto gl_getintv = (pfn_glGetIntegerv)abi_dlsym(h_gles, "glGetIntegerv");
    auto gl_bindfb  = (pfn_glBindFramebuffer)abi_dlsym(h_gles, "glBindFramebuffer");
    auto gl_discard = (pfn_glDiscardFramebufferEXT)m3_graphics_lookup_proc("glDiscardFramebufferEXT");
    auto gl_geterr  = (pfn_glGetError)abi_dlsym(h_gles, "glGetError");
    TEST_CHECK(gl_getstr && gl_getintv && gl_bindfb && gl_discard && gl_geterr);
    TEST_CHECK(std::strncmp(gl_getstr(0x1F02), "OpenGL ES 2.0", 13) == 0);
    TEST_CHECK(std::strstr(gl_getstr(0x1F03), "GL_OES_compressed_ETC1_RGB8_texture") != nullptr);

    TEST_CHECK(fn_mc(dpy, nullptr, nullptr, nullptr) == 1);
    TEST_CHECK(fn_dsurf(dpy, pb) == 1);
    TEST_CHECK(fn_dctx(dpy, probe_ctx) == 1);

    /* Primary 480x320 window surface + virtual FBO 0 + DiscardFramebuffer remap */
    EGLSurface win = fn_wsurf(dpy, cfg, (void *)(uintptr_t)0x1234, nullptr);
    TEST_CHECK(win != nullptr);
    EGLint ww = 0, wh = 0;
    TEST_CHECK(fn_qsurf(dpy, win, 0x3057, &ww) == 1 && ww == 480);
    TEST_CHECK(fn_qsurf(dpy, win, 0x3056, &wh) == 1 && wh == 320);

    EGLContext main_ctx = fn_cctx(dpy, cfg, nullptr, ctx_es2);
    TEST_CHECK(main_ctx != nullptr);
    TEST_CHECK(fn_mc(dpy, win, win, main_ctx) == 1);
    TEST_CHECK(fn_curctx() == main_ctx);

    gl_bindfb(0x8D40, 0);
    GLint bound_fb = -1;
    gl_getintv(0x8CA6, &bound_fb);
    TEST_CHECK(bound_fb == 0);

    const GLenum discard_atts[2] = {0x1800, 0x1801};
    gl_discard(0x8D40, 2, discard_atts);
    TEST_CHECK(gl_geterr() == 0);

    w->dpy = dpy;
    w->cfg = cfg;
    w->ctx = main_ctx;
    w->win = win;

    /* Draw a real shader-rendered centered quad using ABI_SOFTFP float wrappers */
    typedef GLuint (ABI_SOFTFP *pfn_glCreateShader)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glShaderSource)(GLuint, GLsizei, const char **, const GLint *);
    typedef void (ABI_SOFTFP *pfn_glCompileShader)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glGetShaderiv)(GLuint, GLenum, GLint *);
    typedef GLuint (ABI_SOFTFP *pfn_glCreateProgram)(void);
    typedef void (ABI_SOFTFP *pfn_glAttachShader)(GLuint, GLuint);
    typedef void (ABI_SOFTFP *pfn_glLinkProgram)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glGetProgramiv)(GLuint, GLenum, GLint *);
    typedef void (ABI_SOFTFP *pfn_glUseProgram)(GLuint);
    typedef GLint (ABI_SOFTFP *pfn_glGetAttribLocation)(GLuint, const char *);
    typedef GLint (ABI_SOFTFP *pfn_glGetUniformLocation)(GLuint, const char *);
    typedef void (ABI_SOFTFP *pfn_glEnableVertexAttribArray)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glDisableVertexAttribArray)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    /* g++ 8 silently drops pcs("aapcs") on function-pointer typedefs, so a hardfp caller
     * would pass floats in s0-s3. Emulate a softfp guest caller by passing the raw
     * IEEE-754 bit patterns as uint32_t in core registers / stack (identical layout). */
    typedef void (*pfn_glVertexAttrib4f)(GLuint, uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (*pfn_glUniform4f)(GLint, uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (*pfn_glClearColor)(uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (*pfn_glClearDepthf)(uint32_t);
    typedef void (ABI_SOFTFP *pfn_glClear)(GLbitfield);
    typedef void (ABI_SOFTFP *pfn_glDrawArrays)(GLenum, GLint, GLsizei);
    typedef void (ABI_SOFTFP *pfn_glDeleteShader)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glDeleteProgram)(GLuint);

    auto gl_cs   = (pfn_glCreateShader)abi_dlsym(h_gles, "glCreateShader");
    auto gl_ss   = (pfn_glShaderSource)abi_dlsym(h_gles, "glShaderSource");
    auto gl_comp = (pfn_glCompileShader)abi_dlsym(h_gles, "glCompileShader");
    auto gl_gsiv = (pfn_glGetShaderiv)abi_dlsym(h_gles, "glGetShaderiv");
    auto gl_cp   = (pfn_glCreateProgram)abi_dlsym(h_gles, "glCreateProgram");
    auto gl_as   = (pfn_glAttachShader)abi_dlsym(h_gles, "glAttachShader");
    auto gl_lp   = (pfn_glLinkProgram)abi_dlsym(h_gles, "glLinkProgram");
    auto gl_gpiv = (pfn_glGetProgramiv)abi_dlsym(h_gles, "glGetProgramiv");
    auto gl_up   = (pfn_glUseProgram)abi_dlsym(h_gles, "glUseProgram");
    auto gl_gal  = (pfn_glGetAttribLocation)abi_dlsym(h_gles, "glGetAttribLocation");
    auto gl_gul  = (pfn_glGetUniformLocation)abi_dlsym(h_gles, "glGetUniformLocation");
    auto gl_eva  = (pfn_glEnableVertexAttribArray)abi_dlsym(h_gles, "glEnableVertexAttribArray");
    auto gl_dva  = (pfn_glDisableVertexAttribArray)abi_dlsym(h_gles, "glDisableVertexAttribArray");
    auto gl_vap  = (pfn_glVertexAttribPointer)abi_dlsym(h_gles, "glVertexAttribPointer");
    auto gl_va4f = (pfn_glVertexAttrib4f)abi_dlsym(h_gles, "glVertexAttrib4f");
    auto gl_u4f  = (pfn_glUniform4f)m3_graphics_lookup_proc("glUniform4f");
    auto gl_cc   = (pfn_glClearColor)abi_dlsym(h_gles, "glClearColor");
    auto gl_cd   = (pfn_glClearDepthf)abi_dlsym(h_gles, "glClearDepthf");
    auto gl_clr  = (pfn_glClear)abi_dlsym(h_gles, "glClear");
    auto gl_da   = (pfn_glDrawArrays)abi_dlsym(h_gles, "glDrawArrays");
    auto gl_ds   = (pfn_glDeleteShader)abi_dlsym(h_gles, "glDeleteShader");
    auto gl_dp   = (pfn_glDeleteProgram)abi_dlsym(h_gles, "glDeleteProgram");
    TEST_CHECK(gl_cs && gl_ss && gl_comp && gl_gsiv && gl_cp && gl_as && gl_lp && gl_gpiv &&
               gl_up && gl_gal && gl_gul && gl_eva && gl_dva && gl_vap && gl_va4f && gl_u4f &&
               gl_cc && gl_cd && gl_clr && gl_da && gl_ds && gl_dp);

    const char *vsrc =
        "attribute vec2 aPos;\n"
        "attribute vec4 aAddColor;\n"
        "varying vec4 vCol;\n"
        "void main() {\n"
        "  vCol = aAddColor;\n"
        "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
        "}\n";
    const char *fsrc =
        "precision mediump float;\n"
        "uniform vec4 uBaseColor;\n"
        "varying vec4 vCol;\n"
        "void main() {\n"
        "  gl_FragColor = clamp(uBaseColor + vCol, 0.0, 1.0);\n"
        "}\n";

    GLuint vs = gl_cs(0x8B31);
    gl_ss(vs, 1, &vsrc, nullptr);
    gl_comp(vs);
    GLint ok = 0;
    gl_gsiv(vs, 0x8B81, &ok);
    TEST_CHECK(ok == 1);

    GLuint fs = gl_cs(0x8B30);
    gl_ss(fs, 1, &fsrc, nullptr);
    gl_comp(fs);
    ok = 0;
    gl_gsiv(fs, 0x8B81, &ok);
    TEST_CHECK(ok == 1);

    GLuint prog = gl_cp();
    gl_as(prog, vs);
    gl_as(prog, fs);
    gl_lp(prog);
    ok = 0;
    gl_gpiv(prog, 0x8B82, &ok);
    TEST_CHECK(ok == 1);

    GLint a_pos = gl_gal(prog, "aPos");
    GLint a_col = gl_gal(prog, "aAddColor");
    GLint u_base = gl_gul(prog, "uBaseColor");
    TEST_CHECK(a_pos >= 0 && a_col >= 0 && u_base >= 0);

    gl_up(prog);
    /* Background: RGBA (64, 128, 191, 255) */
    gl_cc(f2u(0.25f), f2u(0.5f), f2u(0.75f), f2u(1.0f));
    gl_cd(f2u(1.0f));
    gl_clr(0x4100u);

    /* Quad fills center [-0.5, 0.5]^2; uBaseColor=(0.5,0.25,0,0.5) + aAddColor=(0.5,0.25,0.25,0.5) -> (255,128,64,255) */
    static const GLfloat k_quad[8] = {-0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f};
    gl_eva((GLuint)a_pos);
    gl_vap((GLuint)a_pos, 2, 0x1406, 0, 0, k_quad);
    gl_va4f((GLuint)a_col, f2u(0.5f), f2u(0.25f), f2u(0.25f), f2u(0.5f));
    gl_u4f(u_base, f2u(0.5f), f2u(0.25f), f2u(0.0f), f2u(0.5f));
    gl_da(0x0005u /* GL_TRIANGLE_STRIP */, 0, 4);
    TEST_CHECK(gl_geterr() == 0);

    TEST_CHECK(fn_swap(dpy, win) == 1);

    gl_dva((GLuint)a_pos);
    gl_dp(prog);
    gl_ds(vs);
    gl_ds(fs);
    TEST_CHECK(fn_mc(dpy, nullptr, nullptr, nullptr) == 1);
    TEST_CHECK(fn_dsurf(dpy, win) == 1);
    TEST_CHECK(fn_dctx(dpy, main_ctx) == 1);
    return nullptr;
}

static void test_m3_egl_and_softfp_shader_render(void) {
    m3_graphics_config_t gfx{};
    gfx.width = 480;
    gfx.height = 320;
    gfx.gles_major = 2;
    gfx.vsync = 0;
    gfx.backend = M3_BACKEND_MESA_SURFACELESS;
    gfx.capture_last_rgba = 1;

    TEST_CHECK(m3_graphics_init(&gfx) == 0);
    TEST_CHECK(m3_graphics_get_active_backend() == M3_BACKEND_MESA_SURFACELESS);

    size_t n_egl = 0;
    TEST_CHECK(shadowgun_dynlib_register(m3_graphics_get_dynlib_entries(&n_egl), n_egl) == 0);
    TEST_CHECK(n_egl == 19);

    worker_thread_args args{};
    pthread_t th;
    TEST_CHECK(pthread_create(&th, nullptr, worker_render_thread, &args) == 0);
    TEST_CHECK(pthread_join(th, nullptr) == 0);

    TEST_CHECK(m3_graphics_get_swap_count() == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == 2); /* glClear + glDrawArrays */

    std::vector<uint8_t> rgba(480u * 320u * 4u, 0);
    int fw = 0, fh = 0;
    TEST_CHECK(m3_graphics_read_last_frame_rgba(rgba.data(), rgba.size(), &fw, &fh) == 0);
    TEST_CHECK(fw == 480 && fh == 320);

    /* Corner (4,4): clear color ~(64, 128, 191, 255) */
    size_t corner = (4u * 480u + 4u) * 4u;
    size_t center = (160u * 480u + 240u) * 4u;
    TEST_CHECK(std::abs((int)rgba[corner + 0] - 64) <= 2);
    TEST_CHECK(std::abs((int)rgba[corner + 1] - 128) <= 2);
    TEST_CHECK(std::abs((int)rgba[corner + 2] - 191) <= 2);
    TEST_CHECK(rgba[corner + 3] == 255);

    /* Center (240,160): shader quad ~(255, 128, 64, 255) */
    TEST_CHECK(std::abs((int)rgba[center + 0] - 255) <= 2);
    TEST_CHECK(std::abs((int)rgba[center + 1] - 128) <= 2);
    TEST_CHECK(std::abs((int)rgba[center + 2] - 64) <= 2);
    TEST_CHECK(rgba[center + 3] == 255);

    m3_graphics_shutdown();
    TEST_CHECK(m3_graphics_get_active_backend() == M3_BACKEND_AUTO);
    std::printf("[PASS] test_m3_egl_and_softfp_shader_render (renderer=%s)\n",
                m3_graphics_get_renderer_string());
}

static void test_m3_full_shadowgun_real_gles_render(void) {
    const char *lib_dir = "./inspection_output/extracted/lib/armeabi-v7a";
    const char *apk = "./SHADOWGUN-v1+7+0+Mali.apk";
    const char *obb = "./runtime/obb/main.170000014.com.madfingergames.shadowgun.obb";
    if (access("./inspection_output/extracted/lib/armeabi-v7a/libunity.so", R_OK) != 0 ||
        access(apk, R_OK) != 0 ||
        access(obb, R_OK) != 0) {
        std::printf("[SKIP] test_m3_full_shadowgun_real_gles_render (runtime assets not prepared)\n");
        return;
    }

    std::string tmp_root = make_temp_dir("sg_m3_int");
    std::string data_dir = tmp_root + "/data";
    std::string dump_dir = tmp_root + "/frames";

    m3_graphics_config_t gfx{};
    gfx.width = 480;
    gfx.height = 320;
    gfx.gles_major = 2;
    gfx.vsync = 0;
    gfx.backend = M3_BACKEND_MESA_SURFACELESS;
    gfx.dump_frames_dir = dump_dir.c_str();
    gfx.max_dump_frames = 2;
    gfx.capture_last_rgba = 1;

    TEST_CHECK(m3_graphics_init(&gfx) == 0);
    size_t n_egl = 0;
    TEST_CHECK(shadowgun_dynlib_register(m3_graphics_get_dynlib_entries(&n_egl), n_egl) == 0);

    m2_config_t cfg{};
    cfg.lib_dir = lib_dir;
    cfg.apk_path = apk;
    cfg.obb_path = obb;
    cfg.data_dir = data_dir.c_str();
    cfg.frames = 10;
    cfg.use_external_egl = 1;
    cfg.on_frame_poll = m3_graphics_poll_events;
    cfg.get_swap_count = m3_graphics_get_swap_count;
    cfg.get_draw_count = m3_graphics_get_draw_count;

    TEST_CHECK(jni_m2_init(&cfg) == 0);

    size_t total_n = 0;
    const so_default_dynlib *table = shadowgun_get_dynlib(&total_n);
    so_module mods[3]{};
    const char *names[3] = {"libmain.so", "libunity.so", "libil2cpp.so"};
    for (int i = 0; i < 3; i++) {
        char p[512];
        std::snprintf(p, sizeof(p), "%s/%s", lib_dir, names[i]);
        TEST_CHECK(so_load(&mods[i], p, 0) == 0);
        TEST_CHECK(so_relocate(&mods[i]) == 0);
        TEST_CHECK(so_resolve(&mods[i], table, total_n, 1) == 0);
        TEST_CHECK(so_finalize_protections(&mods[i]) == 0);
    }
    for (int i = 0; i < 3; i++) {
        so_initialize(&mods[i]);
    }

    TEST_CHECK(jni_m2_boot_and_run(mods, &cfg) == 0);
    TEST_CHECK(gc_bridge_is_initialized() == 1);
    TEST_CHECK(m3_graphics_get_swap_count() == 10);
    TEST_CHECK(m3_graphics_get_draw_count() >= 25);

    /* Inspect dumped frame_00001.ppm (first Shadowgun rendered frame) for non-trivial content */
    std::string ppm1 = dump_dir + "/frame_00001.ppm";
    FILE *fp = std::fopen(ppm1.c_str(), "rb");
    TEST_CHECK(fp != nullptr);
    char hdr[64]{};
    size_t hn = std::fread(hdr, 1, 15, fp);
    TEST_CHECK(hn == 15 && std::memcmp(hdr, "P6\n480 320\n255\n", 15) == 0);
    std::vector<uint8_t> rgb(480u * 320u * 3u);
    TEST_CHECK(std::fread(rgb.data(), 1, rgb.size(), fp) == rgb.size());
    std::fclose(fp);

    int nonblack = 0;
    for (size_t i = 0; i < rgb.size(); i += 3u) {
        if (rgb[i] || rgb[i + 1] || rgb[i + 2]) nonblack++;
    }
    TEST_CHECK(nonblack > 20000);

    std::vector<uint8_t> rgba(480u * 320u * 4u);
    int rw = 0, rh = 0;
    TEST_CHECK(m3_graphics_read_last_frame_rgba(rgba.data(), rgba.size(), &rw, &rh) == 0);
    TEST_CHECK(rw == 480 && rh == 320);

    for (int i = 2; i >= 0; i--) {
        so_unload(&mods[i]);
    }
    jni_m2_shutdown();
    m3_graphics_shutdown();
    rm_rf_dir(tmp_root.c_str());
    std::printf("[PASS] test_m3_full_shadowgun_real_gles_render (frame1_nonblack=%d)\n", nonblack);
}

int main(void) {
    test_m3_egl_and_softfp_shader_render();
    test_m3_full_shadowgun_real_gles_render();
    std::printf("ALL M3 GRAPHICS TESTS PASSED\n");
    return 0;
}
