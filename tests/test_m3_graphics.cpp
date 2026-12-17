#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/so_util.h"
#include "test_util.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <vector>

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
    TEST_CHECK(fn_qstr(dpy, 0x3054) != nullptr && std::strcmp(fn_qstr(dpy, 0x3054), "1.4 Talos") == 0);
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
    gfx.window_title = "Talos Test";

    TEST_CHECK(m3_graphics_init(&gfx) == 0);
    TEST_CHECK(m3_graphics_get_active_backend() == M3_BACKEND_MESA_SURFACELESS);
    TEST_CHECK(m3_graphics_get_version_string() != nullptr && m3_graphics_get_version_string()[0] != '\0');

    size_t n_egl = 0;
    TEST_CHECK(talos_dynlib_register(m3_graphics_get_dynlib_entries(&n_egl), n_egl) == 0);
    TEST_CHECK(n_egl == 19);

    /* M3 EGL backend descriptor wraps the live backend accessors. */
    const egl_backend_desc_t *m3_backend = m3_graphics_get_backend();
    TEST_CHECK(m3_backend != nullptr && m3_backend->name != nullptr);
    TEST_CHECK(m3_backend->get_entries == m3_graphics_get_dynlib_entries);
    TEST_CHECK(m3_backend->lookup == m3_graphics_lookup_proc);
    TEST_CHECK(m3_backend->reset_counters == m3_graphics_reset_counters);
    size_t n_desc_egl = 0;
    TEST_CHECK(m3_backend->get_entries(&n_desc_egl) == m3_graphics_get_dynlib_entries(nullptr));
    TEST_CHECK(n_desc_egl == n_egl);
    TEST_CHECK(m3_backend->lookup("eglGetDisplay") == m3_graphics_lookup_proc("eglGetDisplay"));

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

/* --------------------------------------------------------------------------
 * Cursor overlay tests (480x320 Mesa Surfaceless ES2)
 * -------------------------------------------------------------------------- */
struct frame_diff_t {
    int count;
    int min_x, max_x, min_y, max_y;
};

static frame_diff_t frame_diff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b) {
    frame_diff_t d{0, 480, -1, 320, -1};
    for (int y = 0; y < 320; ++y) {
        for (int x = 0; x < 480; ++x) {
            size_t off = ((size_t)y * 480u + (size_t)x) * 4u;
            if (std::memcmp(&a[off], &b[off], 4u) != 0) {
                d.count++;
                if (x < d.min_x) d.min_x = x;
                if (x > d.max_x) d.max_x = x;
                if (y < d.min_y) d.min_y = y;
                if (y > d.max_y) d.max_y = y;
            }
        }
    }
    return d;
}

static const uint8_t *frame_px(const std::vector<uint8_t> &f, int x, int y) {
    return &f[((size_t)y * 480u + (size_t)x) * 4u];
}

struct cursor_egl_t {
    EGLDisplay dpy;
    EGLConfig  cfg;
    EGLContext ctx;
    EGLSurface win;
    void      *h_gles;
    pfn_eglMakeCurrent    mc;
    pfn_eglSwapBuffers    swap;
    pfn_eglDestroySurface dsurf;
    pfn_eglDestroyContext dctx;
};

static cursor_egl_t cursor_egl_open(void) {
    cursor_egl_t e{};
    size_t n_egl = 0;
    TEST_CHECK(talos_dynlib_register(m3_graphics_get_dynlib_entries(&n_egl), n_egl) == 0);

    auto fn_getDisp = (pfn_eglGetDisplay)m3_graphics_lookup_proc("eglGetDisplay");
    auto fn_init    = (pfn_eglInitialize)m3_graphics_lookup_proc("eglInitialize");
    auto fn_choose  = (pfn_eglChooseConfig)m3_graphics_lookup_proc("eglChooseConfig");
    auto fn_wsurf   = (pfn_eglCreateWindowSurface)m3_graphics_lookup_proc("eglCreateWindowSurface");
    auto fn_cctx    = (pfn_eglCreateContext)m3_graphics_lookup_proc("eglCreateContext");
    e.mc    = (pfn_eglMakeCurrent)m3_graphics_lookup_proc("eglMakeCurrent");
    e.swap  = (pfn_eglSwapBuffers)m3_graphics_lookup_proc("eglSwapBuffers");
    e.dsurf = (pfn_eglDestroySurface)m3_graphics_lookup_proc("eglDestroySurface");
    e.dctx  = (pfn_eglDestroyContext)m3_graphics_lookup_proc("eglDestroyContext");
    TEST_CHECK(fn_getDisp && fn_init && fn_choose && fn_wsurf && fn_cctx &&
               e.mc && e.swap && e.dsurf && e.dctx);

    e.dpy = fn_getDisp(nullptr);
    EGLint maj = 0, min = 0;
    TEST_CHECK(fn_init(e.dpy, &maj, &min) == 1);

    EGLint combined[] = {0x3040, 0x0044, 0x3038};
    EGLint nc = 0;
    TEST_CHECK(fn_choose(e.dpy, combined, &e.cfg, 1, &nc) == 1 && nc == 1 && e.cfg != nullptr);

    e.win = fn_wsurf(e.dpy, e.cfg, (void *)(uintptr_t)0x1234, nullptr);
    TEST_CHECK(e.win != nullptr);

    EGLint ctx_es2[] = {0x3098, 2, 0x3038};
    e.ctx = fn_cctx(e.dpy, e.cfg, nullptr, ctx_es2);
    TEST_CHECK(e.ctx != nullptr);
    TEST_CHECK(e.mc(e.dpy, e.win, e.win, e.ctx) == 1);

    e.h_gles = abi_dlopen("libGLESv2.so", 0);
    TEST_CHECK(e.h_gles != nullptr);
    return e;
}

static void test_m3_cursor_overlay(void) {
    m3_graphics_config_t gfx{};
    gfx.width = 480;
    gfx.height = 320;
    gfx.gles_major = 2;
    gfx.vsync = 0;
    gfx.backend = M3_BACKEND_MESA_SURFACELESS;
    gfx.capture_last_rgba = 1;
    gfx.window_title = "Talos Cursor Test";

    TEST_CHECK(m3_graphics_init(&gfx) == 0);
    cursor_egl_t env = cursor_egl_open();

    typedef void (ABI_SOFTFP *pfn_glClear)(GLbitfield);
    typedef void (*pfn_glClearColorBits)(uint32_t, uint32_t, uint32_t, uint32_t);
    typedef void (ABI_SOFTFP *pfn_glGetIntegerv)(GLenum, GLint *);
    typedef GLboolean (ABI_SOFTFP *pfn_glIsEnabled)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glEnable)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glDisable)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
    typedef void (ABI_SOFTFP *pfn_glBlendEquationSeparate)(GLenum, GLenum);
    typedef void (ABI_SOFTFP *pfn_glViewport)(GLint, GLint, GLsizei, GLsizei);
    typedef GLuint (ABI_SOFTFP *pfn_glCreateShader)(GLenum);
    typedef void (ABI_SOFTFP *pfn_glShaderSource)(GLuint, GLsizei, const char **, const GLint *);
    typedef void (ABI_SOFTFP *pfn_glCompileShader)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glGetShaderiv)(GLuint, GLenum, GLint *);
    typedef GLuint (ABI_SOFTFP *pfn_glCreateProgram)(void);
    typedef void (ABI_SOFTFP *pfn_glAttachShader)(GLuint, GLuint);
    typedef void (ABI_SOFTFP *pfn_glLinkProgram)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glGetProgramiv)(GLuint, GLenum, GLint *);
    typedef void (ABI_SOFTFP *pfn_glUseProgram)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glDeleteShader)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glDeleteProgram)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glGenBuffers)(GLsizei, GLuint *);
    typedef void (ABI_SOFTFP *pfn_glDeleteBuffers)(GLsizei, const GLuint *);
    typedef void (ABI_SOFTFP *pfn_glBindBuffer)(GLenum, GLuint);
    typedef void (ABI_SOFTFP *pfn_glEnableVertexAttribArray)(GLuint);
    typedef void (ABI_SOFTFP *pfn_glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
    typedef void (ABI_SOFTFP *pfn_glGetVertexAttribiv)(GLuint, GLenum, GLint *);
    typedef void (ABI_SOFTFP *pfn_glGetVertexAttribPointerv)(GLuint, GLenum, void **);
    typedef void (ABI_SOFTFP *pfn_glColorMask)(GLboolean, GLboolean, GLboolean, GLboolean);
    typedef void (ABI_SOFTFP *pfn_glGetBooleanv)(GLenum, GLboolean *);

    auto gl_cc     = (pfn_glClearColorBits)abi_dlsym(env.h_gles, "glClearColor");
    auto gl_clr    = (pfn_glClear)abi_dlsym(env.h_gles, "glClear");
    auto gl_getiv  = (pfn_glGetIntegerv)abi_dlsym(env.h_gles, "glGetIntegerv");
    auto gl_isen   = (pfn_glIsEnabled)abi_dlsym(env.h_gles, "glIsEnabled");
    auto gl_enable = (pfn_glEnable)abi_dlsym(env.h_gles, "glEnable");
    auto gl_disen  = (pfn_glDisable)abi_dlsym(env.h_gles, "glDisable");
    auto gl_bfs    = (pfn_glBlendFuncSeparate)abi_dlsym(env.h_gles, "glBlendFuncSeparate");
    auto gl_bes    = (pfn_glBlendEquationSeparate)abi_dlsym(env.h_gles, "glBlendEquationSeparate");
    auto gl_vp     = (pfn_glViewport)abi_dlsym(env.h_gles, "glViewport");
    auto gl_cs     = (pfn_glCreateShader)abi_dlsym(env.h_gles, "glCreateShader");
    auto gl_ss     = (pfn_glShaderSource)abi_dlsym(env.h_gles, "glShaderSource");
    auto gl_csh    = (pfn_glCompileShader)abi_dlsym(env.h_gles, "glCompileShader");
    auto gl_gsiv   = (pfn_glGetShaderiv)abi_dlsym(env.h_gles, "glGetShaderiv");
    auto gl_cp     = (pfn_glCreateProgram)abi_dlsym(env.h_gles, "glCreateProgram");
    auto gl_as     = (pfn_glAttachShader)abi_dlsym(env.h_gles, "glAttachShader");
    auto gl_lp     = (pfn_glLinkProgram)abi_dlsym(env.h_gles, "glLinkProgram");
    auto gl_gpiv   = (pfn_glGetProgramiv)abi_dlsym(env.h_gles, "glGetProgramiv");
    auto gl_up     = (pfn_glUseProgram)abi_dlsym(env.h_gles, "glUseProgram");
    auto gl_dsh    = (pfn_glDeleteShader)abi_dlsym(env.h_gles, "glDeleteShader");
    auto gl_dp     = (pfn_glDeleteProgram)abi_dlsym(env.h_gles, "glDeleteProgram");
    auto gl_gbuf   = (pfn_glGenBuffers)abi_dlsym(env.h_gles, "glGenBuffers");
    auto gl_dbuf   = (pfn_glDeleteBuffers)abi_dlsym(env.h_gles, "glDeleteBuffers");
    auto gl_bbuf   = (pfn_glBindBuffer)abi_dlsym(env.h_gles, "glBindBuffer");
    auto gl_eva    = (pfn_glEnableVertexAttribArray)abi_dlsym(env.h_gles, "glEnableVertexAttribArray");
    auto gl_vap    = (pfn_glVertexAttribPointer)abi_dlsym(env.h_gles, "glVertexAttribPointer");
    auto gl_gvai   = (pfn_glGetVertexAttribiv)m3_graphics_lookup_proc("glGetVertexAttribiv");
    auto gl_gvap   = (pfn_glGetVertexAttribPointerv)m3_graphics_lookup_proc("glGetVertexAttribPointerv");
    auto gl_cmask  = (pfn_glColorMask)abi_dlsym(env.h_gles, "glColorMask");
    auto gl_getbv  = (pfn_glGetBooleanv)abi_dlsym(env.h_gles, "glGetBooleanv");
    TEST_CHECK(gl_cc && gl_clr && gl_getiv && gl_isen && gl_enable && gl_disen && gl_bfs &&
               gl_bes && gl_vp && gl_cs && gl_ss && gl_csh && gl_gsiv && gl_cp && gl_as &&
               gl_lp && gl_gpiv && gl_up && gl_dsh && gl_dp && gl_gbuf && gl_dbuf &&
               gl_bbuf && gl_eva && gl_vap && gl_gvai && gl_gvap && gl_cmask && gl_getbv);

    const size_t frame_bytes = 480u * 320u * 4u;
    std::vector<uint8_t> baseline(frame_bytes), visible(frame_bytes), hidden(frame_bytes),
        pressed(frame_bytes), moved(frame_bytes);
    int fw = 0, fh = 0;

    /* ---- 1. Baseline frame with the cursor hidden ---- */
    m3_graphics_set_cursor(0, 0.5f, 0.5f, 0);
    gl_cc(f2u(0.25f), f2u(0.5f), f2u(0.75f), f2u(1.0f)); /* (64, 128, 191, 255) */
    gl_clr(0x4000u /* GL_COLOR_BUFFER_BIT */);
    TEST_CHECK(m3_graphics_get_draw_count() == 1);
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == 1);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(baseline.data(), baseline.size(), &fw, &fh) == 0);
    TEST_CHECK(fw == 480 && fh == 320);
    TEST_CHECK(std::abs((int)frame_px(baseline, 240, 160)[0] - 64) <= 2);
    TEST_CHECK(std::abs((int)frame_px(baseline, 240, 160)[1] - 128) <= 2);
    TEST_CHECK(std::abs((int)frame_px(baseline, 240, 160)[2] - 191) <= 2);

    /* ---- 2. Visible unpressed cursor at (0.5,0.5): diff confined to cursor box ---- */
    m3_graphics_set_cursor(1, 0.5f, 0.5f, 0);
    gl_cc(f2u(0.25f), f2u(0.5f), f2u(0.75f), f2u(1.0f));
    gl_clr(0x4000u);
    uint32_t draws = m3_graphics_get_draw_count();
    TEST_CHECK(draws == 2);
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws); /* overlay never bumps draw count */
    TEST_CHECK(m3_graphics_read_last_frame_rgba(visible.data(), visible.size(), &fw, &fh) == 0);
    frame_diff_t d = frame_diff(baseline, visible);
    TEST_CHECK(d.count >= 64);
    TEST_CHECK(d.min_x >= 240 - 24 && d.max_x <= 240 + 24);
    TEST_CHECK(d.min_y >= 160 - 24 && d.max_y <= 160 + 24);
    TEST_CHECK(std::memcmp(frame_px(visible, 240 - 30, 160), frame_px(baseline, 240 - 30, 160), 4) == 0);
    TEST_CHECK(std::memcmp(frame_px(visible, 4, 4), frame_px(baseline, 4, 4), 4) == 0);
    const uint8_t *c = frame_px(visible, 240, 160);
    TEST_CHECK(c[0] >= 250 && c[1] >= 250 && c[2] >= 250 && c[3] == 255);
    /* Overlay must leave a never-enabled attribute 0 disabled. */
    GLint a0_enabled = -1;
    gl_gvai(0, 0x8622 /* ENABLED */, &a0_enabled);
    TEST_CHECK(a0_enabled == 0);

    /* ---- 3. Visible -> hidden restores a byte-identical frame ---- */
    m3_graphics_set_cursor(0, 0.5f, 0.5f, 0);
    gl_clr(0x4000u);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(hidden.data(), hidden.size(), &fw, &fh) == 0);
    TEST_CHECK(std::memcmp(hidden.data(), baseline.data(), frame_bytes) == 0);

    /* ---- 4. Pressed variant differs (red fill) and stays inside the cursor box ---- */
    m3_graphics_set_cursor(1, 0.5f, 0.5f, 1);
    gl_clr(0x4000u);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(pressed.data(), pressed.size(), &fw, &fh) == 0);
    TEST_CHECK(std::memcmp(pressed.data(), visible.data(), frame_bytes) != 0);
    const uint8_t *p = frame_px(pressed, 240, 160);
    TEST_CHECK(p[0] >= 240 && p[1] >= 40 && p[1] <= 110 && p[2] >= 40 && p[2] <= 110 && p[3] == 255);
    frame_diff_t dp = frame_diff(baseline, pressed);
    TEST_CHECK(dp.count >= 64);
    TEST_CHECK(dp.min_x >= 240 - 24 && dp.max_x <= 240 + 24);
    TEST_CHECK(dp.min_y >= 160 - 24 && dp.max_y <= 160 + 24);

    /* ---- 5. Normalized coords: (0.25, 0.25) -> pixel (120, 80) top-left origin ---- */
    m3_graphics_set_cursor(1, 0.25f, 0.25f, 0);
    gl_clr(0x4000u);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(moved.data(), moved.size(), &fw, &fh) == 0);
    frame_diff_t dm = frame_diff(baseline, moved);
    TEST_CHECK(dm.count >= 64);
    TEST_CHECK(dm.min_x >= 120 - 24 && dm.max_x <= 120 + 24);
    TEST_CHECK(dm.min_y >= 80 - 24 && dm.max_y <= 80 + 24);
    const uint8_t *mc = frame_px(moved, 120, 80);
    TEST_CHECK(mc[0] >= 250 && mc[1] >= 250 && mc[2] >= 250);
    TEST_CHECK(std::memcmp(frame_px(moved, 240, 160), frame_px(baseline, 240, 160), 4) == 0);

    /* ---- 6. Out-of-range coordinates are clamped to [0,1] (bottom-left corner) ---- */
    m3_graphics_set_cursor(1, -5.0f, 7.0f, 0);
    gl_clr(0x4000u);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(moved.data(), moved.size(), &fw, &fh) == 0);
    frame_diff_t dclamp = frame_diff(baseline, moved);
    TEST_CHECK(dclamp.count >= 32);
    TEST_CHECK(dclamp.min_x >= 0 && dclamp.max_x <= 14);
    TEST_CHECK(dclamp.min_y >= 306 && dclamp.max_y <= 319);

    /* ---- 7. Guest GL state is fully saved/restored around the overlay draw ---- */
    const char *vsrc = "attribute vec2 aPos;\nvoid main() { gl_Position = vec4(aPos, 0.0, 1.0); }\n";
    const char *fsrc = "precision mediump float;\nvoid main() { gl_FragColor = vec4(1.0); }\n";
    GLuint vs = gl_cs(0x8B31);
    gl_ss(vs, 1, &vsrc, nullptr);
    gl_csh(vs);
    GLint ok = 0;
    gl_gsiv(vs, 0x8B81, &ok);
    TEST_CHECK(ok == 1);
    GLuint fs = gl_cs(0x8B30);
    gl_ss(fs, 1, &fsrc, nullptr);
    gl_csh(fs);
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
    gl_dsh(vs);
    gl_dsh(fs);
    gl_up(prog);

    GLuint vbos[2] = {0, 0};
    gl_gbuf(2, vbos);
    TEST_CHECK(vbos[0] != 0 && vbos[1] != 0);
    gl_bbuf(0x8892 /* GL_ARRAY_BUFFER */, vbos[0]);
    gl_eva(0);
    gl_vap(0, 2, 0x1406 /* GL_FLOAT */, 0, 8, (const void *)0);
    gl_bbuf(0x8892, vbos[1]); /* ARRAY_BUFFER binding differs from attrib 0's buffer */
    gl_vp(10, 20, 100, 50);
    gl_enable(0x0B71 /* GL_DEPTH_TEST */);
    gl_enable(0x0B44 /* GL_CULL_FACE */);
    gl_disen(0x0BE2 /* GL_BLEND */);
    gl_bfs(0x0001 /* GL_ONE */, 0x0001, 0x0001, 0x0001);
    gl_bes(0x800A /* GL_FUNC_SUBTRACT */, 0x800B /* GL_FUNC_REVERSE_SUBTRACT */);

    m3_graphics_set_cursor(1, 0.5f, 0.5f, 0);
    gl_clr(0x4000u); /* clear with the default full color mask */
    gl_cmask(1, 1, 0, 1); /* hostile color mask set before the swap */
    gl_enable(0x0B90 /* GL_STENCIL_TEST */);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(pressed.data(), pressed.size(), &fw, &fh) == 0);
    frame_diff_t ds = frame_diff(baseline, pressed);
    TEST_CHECK(ds.count >= 64); /* cursor still renders despite hostile guest state */
    TEST_CHECK(ds.min_x >= 240 - 24 && ds.max_x <= 240 + 24);
    TEST_CHECK(ds.min_y >= 160 - 24 && ds.max_y <= 160 + 24);
    const uint8_t *cs = frame_px(pressed, 240, 160);
    TEST_CHECK(cs[0] >= 250 && cs[1] >= 250 && cs[2] >= 250);

    GLint v = -1;
    gl_getiv(0x8B8D /* GL_CURRENT_PROGRAM */, &v);
    TEST_CHECK(v == (GLint)prog);
    gl_getiv(0x8894 /* GL_ARRAY_BUFFER_BINDING */, &v);
    TEST_CHECK(v == (GLint)vbos[1]);
    GLint vp[4] = {0, 0, 0, 0};
    gl_getiv(0x0BA2 /* GL_VIEWPORT */, vp);
    TEST_CHECK(vp[0] == 10 && vp[1] == 20 && vp[2] == 100 && vp[3] == 50);
    TEST_CHECK(gl_isen(0x0B71) == 1); /* GL_DEPTH_TEST stayed enabled */
    TEST_CHECK(gl_isen(0x0B44) == 1); /* GL_CULL_FACE stayed enabled */
    TEST_CHECK(gl_isen(0x0BE2) == 0); /* GL_BLEND stayed disabled */
    TEST_CHECK(gl_isen(0x0C11) == 0); /* GL_SCISSOR_TEST stayed disabled */
    gl_getiv(0x80C9 /* GL_BLEND_SRC_RGB */, &v);
    TEST_CHECK(v == 0x0001);
    gl_getiv(0x80C8 /* GL_BLEND_DST_RGB */, &v);
    TEST_CHECK(v == 0x0001);
    gl_getiv(0x80CB /* GL_BLEND_SRC_ALPHA */, &v);
    TEST_CHECK(v == 0x0001);
    gl_getiv(0x80CA /* GL_BLEND_DST_ALPHA */, &v);
    TEST_CHECK(v == 0x0001);
    gl_getiv(0x8009 /* GL_BLEND_EQUATION_RGB */, &v);
    TEST_CHECK(v == 0x800A);
    gl_getiv(0x883D /* GL_BLEND_EQUATION_ALPHA */, &v);
    TEST_CHECK(v == 0x800B);
    TEST_CHECK(gl_isen(0x0B90 /* GL_STENCIL_TEST */) == 1);
    GLboolean cmask[4] = {0, 0, 0, 0};
    gl_getbv(0x0C23 /* GL_COLOR_WRITEMASK */, cmask);
    TEST_CHECK(cmask[0] == 1 && cmask[1] == 1 && cmask[2] == 0 && cmask[3] == 1);
    gl_getiv(0x8CA6 /* GL_FRAMEBUFFER_BINDING */, &v);
    TEST_CHECK(v == 0); /* guest still sees the default framebuffer */

    GLint a_enabled = -1, a_size = -1, a_type = -1, a_stride = -1, a_buffer = -1, a_norm = -1;
    gl_gvai(0, 0x8622 /* ENABLED */, &a_enabled);
    gl_gvai(0, 0x8623 /* SIZE */, &a_size);
    gl_gvai(0, 0x8625 /* TYPE */, &a_type);
    gl_gvai(0, 0x8624 /* STRIDE */, &a_stride);
    gl_gvai(0, 0x889F /* BUFFER_BINDING */, &a_buffer);
    gl_gvai(0, 0x886A /* NORMALIZED */, &a_norm);
    TEST_CHECK(a_enabled == 1 && a_size == 2 && a_type == 0x1406 && a_stride == 8);
    TEST_CHECK(a_buffer == (GLint)vbos[0] && a_norm == 0);
    void *a_ptr = (void *)(uintptr_t)0xBEEF;
    gl_gvap(0, 0x8645 /* POINTER */, &a_ptr);
    TEST_CHECK(a_ptr == nullptr);

    /* ---- 8. Guest rendering still targets the surface after an overlay swap ---- */
    m3_graphics_set_cursor(0, 0.5f, 0.5f, 0);
    gl_cmask(1, 1, 1, 1);
    gl_cc(f2u(0.75f), f2u(0.25f), f2u(0.5f), f2u(1.0f)); /* (191, 64, 128, 255) */
    gl_clr(0x4000u);
    draws = m3_graphics_get_draw_count();
    TEST_CHECK(env.swap(env.dpy, env.win) == 1);
    TEST_CHECK(m3_graphics_get_draw_count() == draws);
    TEST_CHECK(m3_graphics_read_last_frame_rgba(hidden.data(), hidden.size(), &fw, &fh) == 0);
    TEST_CHECK(std::abs((int)frame_px(hidden, 4, 4)[0] - 191) <= 2);
    TEST_CHECK(std::abs((int)frame_px(hidden, 4, 4)[1] - 64) <= 2);
    TEST_CHECK(std::abs((int)frame_px(hidden, 4, 4)[2] - 128) <= 2);
    TEST_CHECK(std::abs((int)frame_px(hidden, 240, 160)[0] - 191) <= 2);

    gl_up(0);
    gl_bbuf(0x8892, 0);
    gl_dp(prog);
    gl_dbuf(2, vbos);
    TEST_CHECK(env.mc(env.dpy, nullptr, nullptr, nullptr) == 1);
    TEST_CHECK(env.dsurf(env.dpy, env.win) == 1);
    TEST_CHECK(env.dctx(env.dpy, env.ctx) == 1);
    m3_graphics_shutdown();
    TEST_CHECK(m3_graphics_get_active_backend() == M3_BACKEND_AUTO);

    /* ---- 9. Re-init after shutdown rebuilds cursor resources cleanly ---- */
    TEST_CHECK(m3_graphics_init(&gfx) == 0);
    cursor_egl_t env2 = cursor_egl_open();
    auto gl_cc2  = (pfn_glClearColorBits)abi_dlsym(env2.h_gles, "glClearColor");
    auto gl_clr2 = (pfn_glClear)abi_dlsym(env2.h_gles, "glClear");
    TEST_CHECK(gl_cc2 && gl_clr2);
    gl_cc2(f2u(0.25f), f2u(0.5f), f2u(0.75f), f2u(1.0f));
    gl_clr2(0x4000u);
    m3_graphics_set_cursor(1, 0.5f, 0.5f, 0);
    TEST_CHECK(env2.swap(env2.dpy, env2.win) == 1);
    std::vector<uint8_t> again(frame_bytes, 0);
    int fw2 = 0, fh2 = 0;
    TEST_CHECK(m3_graphics_read_last_frame_rgba(again.data(), again.size(), &fw2, &fh2) == 0);
    const uint8_t *c2 = frame_px(again, 240, 160);
    TEST_CHECK(c2[0] >= 250 && c2[1] >= 250 && c2[2] >= 250);
    TEST_CHECK(std::memcmp(frame_px(again, 4, 4), frame_px(baseline, 4, 4), 4) == 0);
    TEST_CHECK(m3_graphics_get_draw_count() == 1);
    TEST_CHECK(env2.mc(env2.dpy, nullptr, nullptr, nullptr) == 1);
    TEST_CHECK(env2.dsurf(env2.dpy, env2.win) == 1);
    TEST_CHECK(env2.dctx(env2.dpy, env2.ctx) == 1);
    m3_graphics_shutdown();
    std::printf("[PASS] test_m3_cursor_overlay\n");
}

int main(void) {
    test_m3_egl_and_softfp_shader_render();
    test_m3_cursor_overlay();
    std::printf("ALL TALOS GRAPHICS TESTS PASSED\n");
    return 0;
}
