#include "loader/abi_bionic.h"
#include "loader/jni_and_stubs.h"
#include "loader/talos_defaults.h"
#include "graphics/egl_common.h"

/* Milestone 1 placeholder EGL stubs (virtualized SDL2 KMSDRM/Mali GBM comes in M3). */

#define EGL_NO_DISPLAY ((void *)0)
#define EGL_NO_CONTEXT ((void *)0)
#define EGL_NO_SURFACE ((void *)0)
#define EGL_SUCCESS    0x3000
#define EGL_TRUE       1
#define EGL_WIDTH      0x3057
#define EGL_HEIGHT     0x3056

static int stub_eglGetError(void) { return EGL_SUCCESS; }
static void *stub_eglGetDisplay(void *display_id) { (void)display_id; return (void *)1; }
static unsigned int stub_eglInitialize(void *dpy, int *major, int *minor) {
    (void)dpy;
    if (major) *major = 1;
    if (minor) *minor = 4;
    return EGL_TRUE;
}
static unsigned int stub_eglTerminate(void *dpy) { (void)dpy; return EGL_TRUE; }
static const char *stub_eglQueryString(void *dpy, int name) {
    (void)dpy; (void)name;
    return "EGL_KHR_image_base EGL_KHR_gl_texture_2D_image";
}
static unsigned int stub_eglChooseConfig(void *dpy, const int *attr, void **configs, int sz, int *num) {
    (void)dpy; (void)attr;
    if (configs && sz > 0) configs[0] = (void *)1;
    if (num) *num = 1;
    return EGL_TRUE;
}
static unsigned int stub_eglGetConfigAttrib(void *dpy, void *cfg, int attr, int *val) {
    (void)dpy; (void)cfg; (void)attr;
    if (val) *val = 8;
    return EGL_TRUE;
}
static void *stub_eglCreateWindowSurface(void *dpy, void *cfg, void *win, const int *attr) {
    (void)dpy; (void)cfg; (void)win; (void)attr;
    return (void *)1;
}
static void *stub_eglCreatePbufferSurface(void *dpy, void *cfg, const int *attr) {
    (void)dpy; (void)cfg; (void)attr;
    return (void *)2;
}
static unsigned int stub_eglDestroySurface(void *dpy, void *surf) { (void)dpy; (void)surf; return EGL_TRUE; }
static unsigned int stub_eglQuerySurface(void *dpy, void *surf, int attr, int *val) {
    (void)dpy; (void)surf;
    if (val) {
        if (attr == EGL_WIDTH) *val = TALOS_DEFAULT_WIDTH;
        else if (attr == EGL_HEIGHT) *val = TALOS_DEFAULT_HEIGHT;
        else *val = 0;
    }
    return EGL_TRUE;
}
static void *stub_eglCreateContext(void *dpy, void *cfg, void *share, const int *attr) {
    (void)dpy; (void)cfg; (void)share; (void)attr;
    return (void *)1;
}
static unsigned int stub_eglDestroyContext(void *dpy, void *ctx) { (void)dpy; (void)ctx; return EGL_TRUE; }
static unsigned int stub_eglMakeCurrent(void *dpy, void *draw, void *read, void *ctx) {
    (void)dpy; (void)draw; (void)read; (void)ctx;
    return EGL_TRUE;
}
static void *stub_eglGetCurrentContext(void) { return EGL_NO_CONTEXT; }
static void *stub_eglGetCurrentSurface(int readdraw) { (void)readdraw; return EGL_NO_SURFACE; }
static unsigned int stub_eglSwapBuffers(void *dpy, void *surf) { (void)dpy; (void)surf; return EGL_TRUE; }
static unsigned int stub_eglSwapInterval(void *dpy, int interval) { (void)dpy; (void)interval; return EGL_TRUE; }
static void *stub_eglGetProcAddress(const char *procname) {
    (void)procname;
    return NULL;
}

static const so_default_dynlib k_egl_m1[] = {
    {"eglChooseConfig",        (uintptr_t)stub_eglChooseConfig},
    {"eglCreateContext",       (uintptr_t)stub_eglCreateContext},
    {"eglCreatePbufferSurface",(uintptr_t)stub_eglCreatePbufferSurface},
    {"eglCreateWindowSurface", (uintptr_t)stub_eglCreateWindowSurface},
    {"eglDestroyContext",      (uintptr_t)stub_eglDestroyContext},
    {"eglDestroySurface",      (uintptr_t)stub_eglDestroySurface},
    {"eglGetConfigAttrib",     (uintptr_t)stub_eglGetConfigAttrib},
    {"eglGetCurrentContext",   (uintptr_t)stub_eglGetCurrentContext},
    {"eglGetCurrentSurface",   (uintptr_t)stub_eglGetCurrentSurface},
    {"eglGetDisplay",          (uintptr_t)stub_eglGetDisplay},
    {"eglGetError",            (uintptr_t)stub_eglGetError},
    {"eglGetProcAddress",      (uintptr_t)stub_eglGetProcAddress},
    {"eglInitialize",          (uintptr_t)stub_eglInitialize},
    {"eglMakeCurrent",         (uintptr_t)stub_eglMakeCurrent},
    {"eglQueryString",         (uintptr_t)stub_eglQueryString},
    {"eglQuerySurface",        (uintptr_t)stub_eglQuerySurface},
    {"eglSwapBuffers",         (uintptr_t)stub_eglSwapBuffers},
    {"eglSwapInterval",        (uintptr_t)stub_eglSwapInterval},
    {"eglTerminate",           (uintptr_t)stub_eglTerminate},
};

const so_default_dynlib *egl_m1_get_entries(size_t *out_count) {
    if (out_count) {
        *out_count = sizeof(k_egl_m1) / sizeof(k_egl_m1[0]);
    }
    return k_egl_m1;
}

static const egl_backend_desc_t k_egl_m1_backend = {
    "egl_m1",
    egl_m1_get_entries,
    NULL,
    NULL,
};

const egl_backend_desc_t *egl_m1_get_backend(void) {
    return &k_egl_m1_backend;
}
