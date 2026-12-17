#include "loader/m3_graphics.h"
#include "loader/abi_bionic.h"
#include "loader/talos_defaults.h"
#include "graphics/egl_common.h"

#include <SDL.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * Minimal EGL / GLES2 / GLES3 constants (no conflicting GLES/EGL prototypes)
 * -------------------------------------------------------------------------- */
typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef void           GLvoid;
typedef signed char    GLbyte;
typedef short          GLshort;
typedef int            GLint;
typedef unsigned char  GLubyte;
typedef unsigned short GLushort;
typedef unsigned int   GLuint;
typedef int            GLsizei;
typedef float          GLfloat;
typedef float          GLclampf;
typedef char           GLchar;

typedef int          EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef void        *EGLConfig;
typedef void        *EGLContext;
typedef void        *EGLDisplay;
typedef void        *EGLSurface;
typedef void        *EGLNativeDisplayType;
typedef void        *EGLNativeWindowType;

#define M3_EGL_FALSE               0u
#define M3_EGL_TRUE                1u
#define M3_EGL_DONT_CARE           (-1)
#define M3_EGL_NO_CONTEXT          ((EGLContext)0)
#define M3_EGL_NO_DISPLAY          ((EGLDisplay)0)
#define M3_EGL_NO_SURFACE          ((EGLSurface)0)
#define M3_EGL_SUCCESS             0x3000
#define M3_EGL_BAD_ACCESS          0x3002
#define M3_EGL_BAD_ALLOC           0x3003
#define M3_EGL_BAD_CONFIG          0x3005
#define M3_EGL_BAD_CONTEXT         0x3006
#define M3_EGL_BAD_DISPLAY         0x3008
#define M3_EGL_BAD_PARAMETER       0x300C
#define M3_EGL_BAD_SURFACE         0x300D

#define M3_EGL_BUFFER_SIZE         0x3020
#define M3_EGL_ALPHA_SIZE          0x3021
#define M3_EGL_BLUE_SIZE           0x3022
#define M3_EGL_GREEN_SIZE          0x3023
#define M3_EGL_RED_SIZE            0x3024
#define M3_EGL_DEPTH_SIZE          0x3025
#define M3_EGL_STENCIL_SIZE        0x3026
#define M3_EGL_CONFIG_ID           0x3028
#define M3_EGL_NATIVE_VISUAL_ID    0x302E
#define M3_EGL_SAMPLES             0x3031
#define M3_EGL_SAMPLE_BUFFERS      0x3032
#define M3_EGL_SURFACE_TYPE        0x3033
#define M3_EGL_NONE                TALOS_EGL_NONE
#define M3_EGL_RENDERABLE_TYPE     0x3040
#define M3_EGL_VENDOR              0x3053
#define M3_EGL_VERSION             0x3054
#define M3_EGL_EXTENSIONS          0x3055
#define M3_EGL_HEIGHT              0x3056
#define M3_EGL_WIDTH               0x3057
#define M3_EGL_READ                0x305A
#define M3_EGL_CONTEXT_CLIENT_VER  0x3098
#define M3_EGL_CLIENT_APIS         0x308D
#define M3_EGL_OPENGL_ES_API       0x30A0
#define M3_EGL_PBUFFER_BIT         0x0001
#define M3_EGL_WINDOW_BIT          0x0004
#define M3_EGL_OPENGL_ES2_BIT      0x0004
#define M3_EGL_OPENGL_ES3_BIT      0x0040
#define M3_EGL_PLATFORM_SURFACELESS 0x31DD

#define M3_GL_VENDOR               0x1F00u
#define M3_GL_RENDERER             0x1F01u
#define M3_GL_VERSION              0x1F02u
#define M3_GL_EXTENSIONS           0x1F03u
#define M3_GL_SHADING_LANG_VERSION 0x8B8Cu
#define M3_GL_RGBA                 0x1908u
#define M3_GL_UNSIGNED_BYTE        0x1401u
#define M3_GL_PACK_ALIGNMENT       0x0D05u
#define M3_GL_FRAMEBUFFER          0x8D40u
#define M3_GL_RENDERBUFFER         0x8D41u
#define M3_GL_READ_FRAMEBUFFER     0x8CA8u
#define M3_GL_DRAW_FRAMEBUFFER     0x8CA9u
#define M3_GL_FRAMEBUFFER_BINDING  0x8CA6u
#define M3_GL_RENDERBUFFER_BINDING 0x8CA7u
#define M3_GL_READ_FB_BINDING      0x8CAAu
#define M3_GL_COLOR_ATTACHMENT0    0x8CE0u
#define M3_GL_DEPTH_ATTACHMENT     0x8D00u
#define M3_GL_STENCIL_ATTACHMENT   0x8D20u
#define M3_GL_FRAMEBUFFER_COMPLETE 0x8CD5u
#define M3_GL_RGBA8_OES            0x8058u
#define M3_GL_DEPTH24_STENCIL8_OES 0x88F0u
#define M3_GL_DEPTH_COMPONENT16    0x81A5u
#define M3_GL_COLOR_EXT            0x1800u
#define M3_GL_DEPTH_EXT            0x1801u
#define M3_GL_STENCIL_EXT          0x1802u
#define M3_GL_MAJOR_VERSION        0x821Bu
#define M3_GL_MINOR_VERSION        0x821Cu
#define M3_GL_NUM_EXTENSIONS       0x821Du
#define M3_GL_MAX_SAMPLES          0x8D57u

/* Virtual cursor overlay GL constants */
#define M3_GL_TRIANGLES               0x0004u
#define M3_GL_FLOAT                   0x1406u
#define M3_GL_VERTEX_SHADER           0x8B31u
#define M3_GL_FRAGMENT_SHADER         0x8B30u
#define M3_GL_COMPILE_STATUS          0x8B81u
#define M3_GL_LINK_STATUS             0x8B82u
#define M3_GL_CURRENT_PROGRAM         0x8B8Du
#define M3_GL_ARRAY_BUFFER            0x8892u
#define M3_GL_ARRAY_BUFFER_BINDING    0x8894u
#define M3_GL_STATIC_DRAW             0x88E4u
#define M3_GL_VIEWPORT                0x0BA2u
#define M3_GL_SCISSOR_TEST            0x0C11u
#define M3_GL_BLEND                   0x0BE2u
#define M3_GL_DEPTH_TEST              0x0B71u
#define M3_GL_STENCIL_TEST            0x0B90u
#define M3_GL_CULL_FACE               0x0B44u
#define M3_GL_BLEND_SRC_RGB           0x80C9u
#define M3_GL_BLEND_DST_RGB           0x80C8u
#define M3_GL_BLEND_SRC_ALPHA         0x80CBu
#define M3_GL_BLEND_DST_ALPHA         0x80CAu
#define M3_GL_BLEND_EQUATION_RGB      0x8009u
#define M3_GL_BLEND_EQUATION_ALPHA    0x883Du
#define M3_GL_FUNC_ADD                0x8006u
#define M3_GL_SRC_ALPHA               0x0302u
#define M3_GL_ONE_MINUS_SRC_ALPHA     0x0303u
#define M3_GL_ONE                     0x0001u
#define M3_GL_COLOR_WRITEMASK         0x0C23u
#define M3_GL_VERTEX_ATTRIB_ARRAY_ENABLED        0x8622u
#define M3_GL_VERTEX_ATTRIB_ARRAY_SIZE           0x8623u
#define M3_GL_VERTEX_ATTRIB_ARRAY_STRIDE         0x8624u
#define M3_GL_VERTEX_ATTRIB_ARRAY_TYPE           0x8625u
#define M3_GL_VERTEX_ATTRIB_ARRAY_NORMALIZED     0x886Au
#define M3_GL_VERTEX_ATTRIB_ARRAY_POINTER        0x8645u
#define M3_GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING 0x889Fu

/* --------------------------------------------------------------------------
 * Host (hardfp) function pointers - NEVER mark these ABI_SOFTFP
 * -------------------------------------------------------------------------- */
typedef void *(*host_egl_get_proc_t)(const char *);
typedef EGLDisplay (*host_egl_get_platform_display_t)(EGLenum, void *, const EGLint *);
typedef EGLDisplay (*host_egl_get_display_t)(EGLNativeDisplayType);
typedef EGLBoolean (*host_egl_init_t)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean (*host_egl_term_t)(EGLDisplay);
typedef EGLBoolean (*host_egl_bind_api_t)(EGLenum);
typedef EGLBoolean (*host_egl_choose_cfg_t)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
typedef EGLContext (*host_egl_create_ctx_t)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
typedef EGLBoolean (*host_egl_destroy_ctx_t)(EGLDisplay, EGLContext);
typedef EGLBoolean (*host_egl_make_cur_t)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
typedef const char *(*host_egl_query_str_t)(EGLDisplay, EGLint);
typedef EGLint (*host_egl_get_err_t)(void);

typedef const GLubyte *(*host_gl_get_string_t)(GLenum);
typedef const GLubyte *(*host_gl_get_stringi_t)(GLenum, GLuint);
typedef void (*host_gl_get_integerv_t)(GLenum, GLint *);
typedef void (*host_gl_gen_ids_t)(GLsizei, GLuint *);
typedef void (*host_gl_del_ids_t)(GLsizei, const GLuint *);
typedef void (*host_gl_bind_id_t)(GLenum, GLuint);
typedef void (*host_gl_rb_storage_t)(GLenum, GLenum, GLsizei, GLsizei);
typedef void (*host_gl_fb_rb_t)(GLenum, GLenum, GLenum, GLuint);
typedef GLenum (*host_gl_check_fb_t)(GLenum);
typedef void (*host_gl_viewport_t)(GLint, GLint, GLsizei, GLsizei);
typedef void (*host_gl_finish_t)(void);
typedef void (*host_gl_pixel_storei_t)(GLenum, GLint);
typedef void (*host_gl_read_pixels_t)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
typedef void (*host_gl_discard_fb_t)(GLenum, GLsizei, const GLenum *);
typedef void (*host_gl_clear_t)(GLbitfield);
typedef void (*host_gl_draw_arrays_t)(GLenum, GLint, GLsizei);
typedef void (*host_gl_draw_elements_t)(GLenum, GLsizei, GLenum, const void *);

/* Float-by-value host function pointer types (hardfp ABI) */
typedef void (*host_gl_4f_t)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_1f_t)(GLfloat);
typedef void (*host_gl_2f_t)(GLfloat, GLfloat);
typedef void (*host_gl_sample_cov_t)(GLclampf, GLboolean);
typedef void (*host_gl_tex_paramf_t)(GLenum, GLenum, GLfloat);
typedef void (*host_gl_uniform1f_t)(GLint, GLfloat);
typedef void (*host_gl_uniform2f_t)(GLint, GLfloat, GLfloat);
typedef void (*host_gl_uniform3f_t)(GLint, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_uniform4f_t)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_vattrib1f_t)(GLuint, GLfloat);
typedef void (*host_gl_vattrib2f_t)(GLuint, GLfloat, GLfloat);
typedef void (*host_gl_vattrib3f_t)(GLuint, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_vattrib4f_t)(GLuint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_clear_buf_fi_t)(GLenum, GLint, GLfloat, GLint);
typedef void (*host_gl_prog_u1f_t)(GLuint, GLint, GLfloat);
typedef void (*host_gl_prog_u2f_t)(GLuint, GLint, GLfloat, GLfloat);
typedef void (*host_gl_prog_u3f_t)(GLuint, GLint, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_prog_u4f_t)(GLuint, GLint, GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_poff_clamp_t)(GLfloat, GLfloat, GLfloat);
typedef void (*host_gl_prim_bbox_t)(GLfloat, GLfloat, GLfloat, GLfloat, GLfloat, GLfloat, GLfloat, GLfloat);

/* Host GL types for the virtual cursor overlay (resolved lazily via host_gles_symbol) */
typedef GLuint (*host_gl_create_shader_t)(GLenum);
typedef void (*host_gl_shader_source_t)(GLuint, GLsizei, const GLchar *const *, const GLint *);
typedef void (*host_gl_shader_op_t)(GLuint);
typedef void (*host_gl_get_statusiv_t)(GLuint, GLenum, GLint *);
typedef GLuint (*host_gl_create_program_t)(void);
typedef void (*host_gl_prog_pair_op_t)(GLuint, GLuint);
typedef void (*host_gl_bind_attrib_loc_t)(GLuint, GLuint, const GLchar *);
typedef GLint (*host_gl_get_uniform_loc_t)(GLuint, const GLchar *);
typedef void (*host_gl_bind_buffer_t)(GLenum, GLuint);
typedef void (*host_gl_buffer_data_t)(GLenum, intptr_t, const void *, GLenum);
typedef void (*host_gl_enable_t)(GLenum);
typedef GLboolean (*host_gl_is_enabled_t)(GLenum);
typedef void (*host_gl_attrib_array_t)(GLuint);
typedef void (*host_gl_vattrib_pointer_t)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
typedef void (*host_gl_get_vattribiv_t)(GLuint, GLenum, GLint *);
typedef void (*host_gl_get_vattrib_pointerv_t)(GLuint, GLenum, void **);
typedef void (*host_gl_blend_func_sep_t)(GLenum, GLenum, GLenum, GLenum);
typedef void (*host_gl_blend_eq_sep_t)(GLenum, GLenum);
typedef void (*host_gl_color_mask_t)(GLboolean, GLboolean, GLboolean, GLboolean);
typedef void (*host_gl_get_booleanv_t)(GLenum, GLboolean *);

/* --------------------------------------------------------------------------
 * Virtualized EGL surfaces/contexts & shared runtime state
 * -------------------------------------------------------------------------- */
#define M3_MAX_SURFACES      64
#define M3_MAX_CONTEXTS      16
#define M3_MAX_EXT_TOKENS    48
#define M3_MAX_PROC_CACHE    512
#define M3_MAX_DEFERRED_FBOS 64

typedef struct {
    GLuint fbo;
    GLuint col;
    GLuint dep;
} m3_deferred_fbo_t;

typedef struct {
    int    in_use;
    int    is_pbuffer;
    int    width;
    int    height;
    GLuint fbo;
    GLuint color_rbo;
    GLuint depth_rbo;
} m3_surface_t;

typedef struct {
    int        in_use;
    EGLContext share;
    int        client_version;
} m3_context_t;

typedef struct {
    char      name[96];
    uintptr_t addr;
} m3_proc_cache_t;

static pthread_mutex_t g_m3_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_frame_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_cache_mtx = PTHREAD_MUTEX_INITIALIZER;

static int                  g_initialized = 0;
static m3_graphics_config_t g_cfg;
static m3_backend_t         g_active_backend = M3_BACKEND_AUTO;

/* SDL2 backend handles */
static SDL_Window   *g_sdl_win = NULL;
static SDL_GLContext g_sdl_ctx = NULL;
static int           g_sdl_video_owned = 0;

/* Mesa Surfaceless backend handles */
static void      *g_host_egl_dl = NULL;
static void      *g_host_gles_dl = NULL;
static EGLDisplay g_mesa_dpy = M3_EGL_NO_DISPLAY;
static EGLConfig  g_mesa_cfg = NULL;
static EGLContext g_mesa_ctx = M3_EGL_NO_CONTEXT;

static host_egl_get_proc_t             p_eglGetProcAddress = NULL;
static host_egl_get_platform_display_t p_eglGetPlatformDisplayEXT = NULL;
static host_egl_get_display_t          p_eglGetDisplay = NULL;
static host_egl_init_t                 p_eglInitialize = NULL;
static host_egl_term_t                 p_eglTerminate = NULL;
static host_egl_bind_api_t             p_eglBindAPI = NULL;
static host_egl_choose_cfg_t           p_eglChooseConfig = NULL;
static host_egl_create_ctx_t           p_eglCreateContext = NULL;
static host_egl_destroy_ctx_t          p_eglDestroyContext = NULL;
static host_egl_make_cur_t             p_eglMakeCurrent = NULL;
static host_egl_query_str_t            p_eglQueryString = NULL;
static host_egl_get_err_t              p_eglGetError = NULL;

/* Resolved host GL entrypoints used internally & by softfp wrappers */
static host_gl_get_string_t    p_glGetString = NULL;
static host_gl_get_stringi_t   p_glGetStringi = NULL;
static host_gl_get_integerv_t  p_glGetIntegerv = NULL;
static host_gl_gen_ids_t       p_glGenFramebuffers = NULL;
static host_gl_del_ids_t       p_glDeleteFramebuffers = NULL;
static host_gl_bind_id_t       p_glBindFramebuffer = NULL;
static host_gl_gen_ids_t       p_glGenRenderbuffers = NULL;
static host_gl_del_ids_t       p_glDeleteRenderbuffers = NULL;
static host_gl_bind_id_t       p_glBindRenderbuffer = NULL;
static host_gl_rb_storage_t    p_glRenderbufferStorage = NULL;
static host_gl_fb_rb_t         p_glFramebufferRenderbuffer = NULL;
static host_gl_check_fb_t      p_glCheckFramebufferStatus = NULL;
static host_gl_viewport_t      p_glViewport = NULL;
static host_gl_finish_t        p_glFinish = NULL;
static host_gl_pixel_storei_t  p_glPixelStorei = NULL;
static host_gl_read_pixels_t   p_glReadPixels = NULL;
static host_gl_discard_fb_t    p_glDiscardFramebufferEXT = NULL;
static host_gl_discard_fb_t    p_glInvalidateFramebuffer = NULL;
static host_gl_clear_t         p_glClear = NULL;
static host_gl_draw_arrays_t   p_glDrawArrays = NULL;
static host_gl_draw_elements_t p_glDrawElements = NULL;

/* Pre-resolved float-by-value host GL entrypoints (eliminates hot-path cache mutex/strcmp) */
static host_gl_4f_t         p_glClearColor = NULL;
static host_gl_4f_t         p_glBlendColor = NULL;
static host_gl_1f_t         p_glClearDepthf = NULL;
static host_gl_1f_t         p_glLineWidth = NULL;
static host_gl_2f_t         p_glDepthRangef = NULL;
static host_gl_2f_t         p_glPolygonOffset = NULL;
static host_gl_sample_cov_t p_glSampleCoverage = NULL;
static host_gl_tex_paramf_t p_glTexParameterf = NULL;
static host_gl_tex_paramf_t p_glSamplerParameterf = NULL;
static host_gl_uniform1f_t  p_glUniform1f = NULL;
static host_gl_uniform2f_t  p_glUniform2f = NULL;
static host_gl_uniform3f_t  p_glUniform3f = NULL;
static host_gl_uniform4f_t  p_glUniform4f = NULL;
static host_gl_vattrib1f_t  p_glVertexAttrib1f = NULL;
static host_gl_vattrib2f_t  p_glVertexAttrib2f = NULL;
static host_gl_vattrib3f_t  p_glVertexAttrib3f = NULL;
static host_gl_vattrib4f_t  p_glVertexAttrib4f = NULL;
static host_gl_clear_buf_fi_t p_glClearBufferfi = NULL;
static host_gl_prog_u1f_t   p_glProgramUniform1f = NULL;
static host_gl_prog_u2f_t   p_glProgramUniform2f = NULL;
static host_gl_prog_u3f_t   p_glProgramUniform3f = NULL;
static host_gl_prog_u4f_t   p_glProgramUniform4f = NULL;
static host_gl_1f_t         p_glMinSampleShading = NULL;
static host_gl_poff_clamp_t p_glPolygonOffsetClampEXT = NULL;
static host_gl_prog_u1f_t   p_glProgramUniform1fEXT = NULL;
static host_gl_prog_u2f_t   p_glProgramUniform2fEXT = NULL;
static host_gl_prog_u3f_t   p_glProgramUniform3fEXT = NULL;
static host_gl_prog_u4f_t   p_glProgramUniform4fEXT = NULL;
static host_gl_1f_t         p_glMinSampleShadingOES = NULL;
static host_gl_prim_bbox_t  p_glPrimitiveBoundingBox = NULL;
static host_gl_prim_bbox_t  p_glPrimitiveBoundingBoxEXT = NULL;
static host_gl_prim_bbox_t  p_glPrimitiveBoundingBoxOES = NULL;

static m3_surface_t      g_surfaces[M3_MAX_SURFACES];
static m3_context_t      g_contexts[M3_MAX_CONTEXTS];
static m3_deferred_fbo_t g_deferred_fbos[M3_MAX_DEFERRED_FBOS];
static size_t            g_deferred_fbo_count = 0;
static GLuint            g_default_fbo = 0;
static GLuint       g_default_color_rbo = 0;
static GLuint       g_default_depth_rbo = 0;

static char g_vendor_str[128] = "Unknown";
static char g_renderer_str[256] = "Unknown";
static char g_host_version_str[256] = "OpenGL ES 2.0";
static char g_es2_version_str[300] = "OpenGL ES 2.0 (Talos)";
static char g_window_title[128] = "Talos";
static char g_es2_glsl_str[128] = "OpenGL ES GLSL ES 1.00";
static char g_host_glsl_str[128] = "OpenGL ES GLSL ES 1.00";
static char g_es2_ext_str[2048] = "";
static char g_host_ext_str[4096] = "";
static const char *g_es2_ext_tokens[M3_MAX_EXT_TOKENS];
static int  g_es2_ext_count = 0;

static volatile uint32_t g_swap_count = 0;
static volatile uint32_t g_draw_count = 0;
static int      g_gl_audit = 0;
static int      g_audit_err_logs = 0;
static uint32_t g_audit_tex_img = 0;
static uint32_t g_audit_comp_tex_img = 0;
static uint32_t g_audit_comp_tex_sub = 0;
static uint32_t g_audit_tex_storage = 0;
static uint32_t g_audit_gen_mip = 0;
static uint32_t g_audit_tex_parami = 0;
static uint32_t g_audit_shader_fail = 0;
static uint32_t g_audit_prog_fail = 0;
static uint32_t g_audit_gl_errors = 0;
static uint32_t g_audit_prog_bin = 0;
static char     g_dump_dir[512] = "";
static uint8_t *g_last_rgba = NULL;
static size_t   g_last_rgba_cap = 0;
static int      g_last_rgba_w = 0;
static int      g_last_rgba_h = 0;

static m3_proc_cache_t g_proc_cache[M3_MAX_PROC_CACHE];
static size_t          g_proc_cache_count = 0;

/* Per-thread EGL & virtual FBO state */
static __thread EGLDisplay tls_cur_dpy = M3_EGL_NO_DISPLAY;
static __thread EGLSurface tls_cur_draw = M3_EGL_NO_SURFACE;
static __thread EGLSurface tls_cur_read = M3_EGL_NO_SURFACE;
static __thread EGLContext tls_cur_ctx = M3_EGL_NO_CONTEXT;
static __thread EGLint     tls_egl_err = M3_EGL_SUCCESS;
static __thread GLuint     tls_active_fbo = 0;
static __thread GLuint     tls_guest_draw_fb = 0;
static __thread GLuint     tls_guest_read_fb = 0;

static uintptr_t host_gles_symbol(const char *name) {
    if (!name || !*name) return 0;
    if (g_host_gles_dl) {
        void *p = dlsym(g_host_gles_dl, name);
        if (p) return (uintptr_t)p;
    }
    if (g_active_backend == M3_BACKEND_SDL2) {
        void *p = SDL_GL_GetProcAddress(name);
        if (p) return (uintptr_t)p;
    }
    if (p_eglGetProcAddress) {
        void *p = p_eglGetProcAddress(name);
        if (p) return (uintptr_t)p;
    }
    return 0;
}

static uintptr_t cached_host_gles_symbol(const char *name) {
    if (!name || !*name) return 0;
    pthread_mutex_lock(&g_cache_mtx);
    for (size_t i = 0; i < g_proc_cache_count; i++) {
        if (strcmp(g_proc_cache[i].name, name) == 0) {
            uintptr_t a = g_proc_cache[i].addr;
            pthread_mutex_unlock(&g_cache_mtx);
            return a;
        }
    }
    pthread_mutex_unlock(&g_cache_mtx);

    uintptr_t addr = host_gles_symbol(name);
    /* Common ES2 OES aliases if host exposes only core ES3 symbol name */
    if (!addr) {
        if (strcmp(name, "glGenVertexArraysOES") == 0) addr = host_gles_symbol("glGenVertexArrays");
        else if (strcmp(name, "glDeleteVertexArraysOES") == 0) addr = host_gles_symbol("glDeleteVertexArrays");
        else if (strcmp(name, "glBindVertexArrayOES") == 0) addr = host_gles_symbol("glBindVertexArray");
        else if (strcmp(name, "glIsVertexArrayOES") == 0) addr = host_gles_symbol("glIsVertexArray");
        else if (strcmp(name, "glUnmapBufferOES") == 0) addr = host_gles_symbol("glUnmapBuffer");
        else if (strcmp(name, "glDiscardFramebufferEXT") == 0) addr = host_gles_symbol("glInvalidateFramebuffer");
    }

    pthread_mutex_lock(&g_cache_mtx);
    if (g_proc_cache_count < M3_MAX_PROC_CACHE) {
        snprintf(g_proc_cache[g_proc_cache_count].name,
                 sizeof(g_proc_cache[g_proc_cache_count].name), "%s", name);
        g_proc_cache[g_proc_cache_count].addr = addr;
        g_proc_cache_count++;
    }
    pthread_mutex_unlock(&g_cache_mtx);
    return addr;
}

static void open_host_gles_dl(void) {
    if (g_host_gles_dl) return;
    static const char *const k_gles_libs[] = {
        "libGLESv2.so.2",
        "libGLESv2.so",
        "libmali-bifrost-g31-rxp0-gbm.so",
        "libMali.so"
    };
    for (size_t i = 0; i < sizeof(k_gles_libs) / sizeof(k_gles_libs[0]); i++) {
        g_host_gles_dl = dlopen(k_gles_libs[i], RTLD_NOW | RTLD_LOCAL);
        if (g_host_gles_dl) break;
    }
}

static void resolve_core_host_gl(void) {
    p_glGetString              = (host_gl_get_string_t)host_gles_symbol("glGetString");
    p_glGetStringi             = (host_gl_get_stringi_t)host_gles_symbol("glGetStringi");
    p_glGetIntegerv            = (host_gl_get_integerv_t)host_gles_symbol("glGetIntegerv");
    p_glGenFramebuffers        = (host_gl_gen_ids_t)host_gles_symbol("glGenFramebuffers");
    p_glDeleteFramebuffers     = (host_gl_del_ids_t)host_gles_symbol("glDeleteFramebuffers");
    p_glBindFramebuffer        = (host_gl_bind_id_t)host_gles_symbol("glBindFramebuffer");
    p_glGenRenderbuffers       = (host_gl_gen_ids_t)host_gles_symbol("glGenRenderbuffers");
    p_glDeleteRenderbuffers    = (host_gl_del_ids_t)host_gles_symbol("glDeleteRenderbuffers");
    p_glBindRenderbuffer       = (host_gl_bind_id_t)host_gles_symbol("glBindRenderbuffer");
    p_glRenderbufferStorage    = (host_gl_rb_storage_t)host_gles_symbol("glRenderbufferStorage");
    p_glFramebufferRenderbuffer = (host_gl_fb_rb_t)host_gles_symbol("glFramebufferRenderbuffer");
    p_glCheckFramebufferStatus = (host_gl_check_fb_t)host_gles_symbol("glCheckFramebufferStatus");
    p_glViewport               = (host_gl_viewport_t)host_gles_symbol("glViewport");
    p_glFinish                 = (host_gl_finish_t)host_gles_symbol("glFinish");
    p_glPixelStorei            = (host_gl_pixel_storei_t)host_gles_symbol("glPixelStorei");
    p_glReadPixels             = (host_gl_read_pixels_t)host_gles_symbol("glReadPixels");
    p_glDiscardFramebufferEXT  = (host_gl_discard_fb_t)host_gles_symbol("glDiscardFramebufferEXT");
    p_glInvalidateFramebuffer  = (host_gl_discard_fb_t)host_gles_symbol("glInvalidateFramebuffer");
    p_glClear                  = (host_gl_clear_t)host_gles_symbol("glClear");
    p_glDrawArrays             = (host_gl_draw_arrays_t)host_gles_symbol("glDrawArrays");
    p_glDrawElements           = (host_gl_draw_elements_t)host_gles_symbol("glDrawElements");

    p_glClearColor             = (host_gl_4f_t)host_gles_symbol("glClearColor");
    p_glBlendColor             = (host_gl_4f_t)host_gles_symbol("glBlendColor");
    p_glClearDepthf            = (host_gl_1f_t)host_gles_symbol("glClearDepthf");
    p_glLineWidth              = (host_gl_1f_t)host_gles_symbol("glLineWidth");
    p_glDepthRangef            = (host_gl_2f_t)host_gles_symbol("glDepthRangef");
    p_glPolygonOffset          = (host_gl_2f_t)host_gles_symbol("glPolygonOffset");
    p_glSampleCoverage         = (host_gl_sample_cov_t)host_gles_symbol("glSampleCoverage");
    p_glTexParameterf          = (host_gl_tex_paramf_t)host_gles_symbol("glTexParameterf");
    p_glSamplerParameterf      = (host_gl_tex_paramf_t)host_gles_symbol("glSamplerParameterf");
    p_glUniform1f              = (host_gl_uniform1f_t)host_gles_symbol("glUniform1f");
    p_glUniform2f              = (host_gl_uniform2f_t)host_gles_symbol("glUniform2f");
    p_glUniform3f              = (host_gl_uniform3f_t)host_gles_symbol("glUniform3f");
    p_glUniform4f              = (host_gl_uniform4f_t)host_gles_symbol("glUniform4f");
    p_glVertexAttrib1f         = (host_gl_vattrib1f_t)host_gles_symbol("glVertexAttrib1f");
    p_glVertexAttrib2f         = (host_gl_vattrib2f_t)host_gles_symbol("glVertexAttrib2f");
    p_glVertexAttrib3f         = (host_gl_vattrib3f_t)host_gles_symbol("glVertexAttrib3f");
    p_glVertexAttrib4f         = (host_gl_vattrib4f_t)host_gles_symbol("glVertexAttrib4f");
    p_glClearBufferfi          = (host_gl_clear_buf_fi_t)host_gles_symbol("glClearBufferfi");
    p_glProgramUniform1f       = (host_gl_prog_u1f_t)host_gles_symbol("glProgramUniform1f");
    p_glProgramUniform2f       = (host_gl_prog_u2f_t)host_gles_symbol("glProgramUniform2f");
    p_glProgramUniform3f       = (host_gl_prog_u3f_t)host_gles_symbol("glProgramUniform3f");
    p_glProgramUniform4f       = (host_gl_prog_u4f_t)host_gles_symbol("glProgramUniform4f");
    p_glMinSampleShading       = (host_gl_1f_t)host_gles_symbol("glMinSampleShading");
    p_glPolygonOffsetClampEXT  = (host_gl_poff_clamp_t)host_gles_symbol("glPolygonOffsetClampEXT");
    p_glProgramUniform1fEXT    = (host_gl_prog_u1f_t)host_gles_symbol("glProgramUniform1fEXT");
    p_glProgramUniform2fEXT    = (host_gl_prog_u2f_t)host_gles_symbol("glProgramUniform2fEXT");
    p_glProgramUniform3fEXT    = (host_gl_prog_u3f_t)host_gles_symbol("glProgramUniform3fEXT");
    p_glProgramUniform4fEXT    = (host_gl_prog_u4f_t)host_gles_symbol("glProgramUniform4fEXT");
    p_glMinSampleShadingOES    = (host_gl_1f_t)host_gles_symbol("glMinSampleShadingOES");
    p_glPrimitiveBoundingBox   = (host_gl_prim_bbox_t)host_gles_symbol("glPrimitiveBoundingBox");
    p_glPrimitiveBoundingBoxEXT = (host_gl_prim_bbox_t)host_gles_symbol("glPrimitiveBoundingBoxEXT");
    p_glPrimitiveBoundingBoxOES = (host_gl_prim_bbox_t)host_gles_symbol("glPrimitiveBoundingBoxOES");
}

static int has_token_in_ext_list(const char *exts, const char *tok) {
    if (!exts || !tok) return 0;
    size_t tlen = strlen(tok);
    const char *p = exts;
    while ((p = strstr(p, tok)) != NULL) {
        int left_ok = (p == exts || p[-1] == ' ');
        int right_ok = (p[tlen] == '\0' || p[tlen] == ' ');
        if (left_ok && right_ok) return 1;
        p += tlen;
    }
    return 0;
}

static void cache_gl_caps_from_current_ctx(void) {
    const char *v = p_glGetString ? (const char *)p_glGetString(M3_GL_VENDOR) : NULL;
    const char *r = p_glGetString ? (const char *)p_glGetString(M3_GL_RENDERER) : NULL;
    const char *ver = p_glGetString ? (const char *)p_glGetString(M3_GL_VERSION) : NULL;
    const char *sl = p_glGetString ? (const char *)p_glGetString(M3_GL_SHADING_LANG_VERSION) : NULL;
    const char *ext = p_glGetString ? (const char *)p_glGetString(M3_GL_EXTENSIONS) : NULL;

    snprintf(g_vendor_str, sizeof(g_vendor_str), "%s", v ? v : "Unknown");
    snprintf(g_renderer_str, sizeof(g_renderer_str), "%s", r ? r : "Unknown");
    snprintf(g_host_version_str, sizeof(g_host_version_str), "%s", ver ? ver : "OpenGL ES 2.0");
    snprintf(g_host_glsl_str, sizeof(g_host_glsl_str), "%s", sl ? sl : "OpenGL ES GLSL ES 1.00");
    snprintf(g_es2_version_str, sizeof(g_es2_version_str), "OpenGL ES 2.0 (%.240s)", g_renderer_str);
    snprintf(g_es2_glsl_str, sizeof(g_es2_glsl_str), "OpenGL ES GLSL ES 1.00");
    snprintf(g_host_ext_str, sizeof(g_host_ext_str), "%s", ext ? ext : "");

    static const char *const k_safe_es2_exts[] = {
        "GL_OES_compressed_ETC1_RGB8_texture",
        "GL_OES_depth24",
        "GL_OES_depth_texture",
        "GL_OES_packed_depth_stencil",
        "GL_OES_rgb8_rgba8",
        "GL_OES_standard_derivatives",
        "GL_OES_vertex_array_object",
        "GL_OES_element_index_uint",
        "GL_OES_texture_npot",
        "GL_OES_texture_half_float",
        "GL_OES_texture_half_float_linear",
        "GL_OES_texture_float",
        "GL_OES_texture_float_linear",
        "GL_OES_vertex_half_float",
        "GL_OES_fbo_render_mipmap",
        "GL_OES_mapbuffer",
        "GL_EXT_discard_framebuffer",
        "GL_EXT_texture_format_BGRA8888",
        "GL_EXT_read_format_bgra",
        "GL_EXT_blend_minmax",
        "GL_EXT_texture_rg",
        "GL_APPLE_texture_max_level"
    };

    g_es2_ext_str[0] = '\0';
    g_es2_ext_count = 0;
    size_t used = 0;
    for (size_t i = 0; i < sizeof(k_safe_es2_exts) / sizeof(k_safe_es2_exts[0]); i++) {
        const char *e = k_safe_es2_exts[i];
        int present = has_token_in_ext_list(g_host_ext_str, e);
        /* On surfaceless Mesa we virtualize discard cleanly even if advertised */
        if (!present && strcmp(e, "GL_EXT_discard_framebuffer") == 0) {
            present = 1;
        }
        if (present && g_es2_ext_count < M3_MAX_EXT_TOKENS) {
            size_t elen = strlen(e);
            if (used + elen + 2 < sizeof(g_es2_ext_str)) {
                if (used > 0) g_es2_ext_str[used++] = ' ';
                memcpy(g_es2_ext_str + used, e, elen + 1);
                used += elen;
                g_es2_ext_tokens[g_es2_ext_count++] = e;
            }
        }
    }
}

static int create_fbo_backing(int w, int h, GLuint *out_fbo, GLuint *out_col, GLuint *out_depth) {
    if (!p_glGenFramebuffers || !p_glBindFramebuffer || !p_glGenRenderbuffers ||
        !p_glBindRenderbuffer || !p_glRenderbufferStorage ||
        !p_glFramebufferRenderbuffer || !p_glCheckFramebufferStatus) {
        return -1;
    }
    GLint prev_fb = 0, prev_rb = 0;
    if (p_glGetIntegerv) {
        p_glGetIntegerv(M3_GL_FRAMEBUFFER_BINDING, &prev_fb);
        p_glGetIntegerv(M3_GL_RENDERBUFFER_BINDING, &prev_rb);
    }
    GLuint fbo = 0, col = 0, dep = 0;
    p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(M3_GL_FRAMEBUFFER, fbo);

    p_glGenRenderbuffers(1, &col);
    p_glBindRenderbuffer(M3_GL_RENDERBUFFER, col);
    p_glRenderbufferStorage(M3_GL_RENDERBUFFER, M3_GL_RGBA8_OES, w, h);
    p_glFramebufferRenderbuffer(M3_GL_FRAMEBUFFER, M3_GL_COLOR_ATTACHMENT0, M3_GL_RENDERBUFFER, col);

    p_glGenRenderbuffers(1, &dep);
    p_glBindRenderbuffer(M3_GL_RENDERBUFFER, dep);
    p_glRenderbufferStorage(M3_GL_RENDERBUFFER, M3_GL_DEPTH24_STENCIL8_OES, w, h);
    p_glFramebufferRenderbuffer(M3_GL_FRAMEBUFFER, M3_GL_DEPTH_ATTACHMENT, M3_GL_RENDERBUFFER, dep);
    p_glFramebufferRenderbuffer(M3_GL_FRAMEBUFFER, M3_GL_STENCIL_ATTACHMENT, M3_GL_RENDERBUFFER, dep);

    GLenum st = p_glCheckFramebufferStatus(M3_GL_FRAMEBUFFER);
    if (st != M3_GL_FRAMEBUFFER_COMPLETE) {
        /* Fallback to 16-bit depth without packed stencil if driver lacks OES_packed_depth_stencil */
        p_glFramebufferRenderbuffer(M3_GL_FRAMEBUFFER, M3_GL_STENCIL_ATTACHMENT, M3_GL_RENDERBUFFER, 0);
        p_glRenderbufferStorage(M3_GL_RENDERBUFFER, M3_GL_DEPTH_COMPONENT16, w, h);
        p_glFramebufferRenderbuffer(M3_GL_FRAMEBUFFER, M3_GL_DEPTH_ATTACHMENT, M3_GL_RENDERBUFFER, dep);
        st = p_glCheckFramebufferStatus(M3_GL_FRAMEBUFFER);
    }
    p_glBindRenderbuffer(M3_GL_RENDERBUFFER, (GLuint)prev_rb);
    p_glBindFramebuffer(M3_GL_FRAMEBUFFER, (GLuint)prev_fb);

    if (st != M3_GL_FRAMEBUFFER_COMPLETE) {
        p_glDeleteFramebuffers(1, &fbo);
        p_glDeleteRenderbuffers(1, &col);
        p_glDeleteRenderbuffers(1, &dep);
        fprintf(stderr, "[M3] Virtual FBO %dx%d incomplete (0x%x)\n", w, h, st);
        return -1;
    }
    *out_fbo = fbo;
    *out_col = col;
    *out_depth = dep;
    return 0;
}

static void destroy_fbo_backing(GLuint fbo, GLuint col, GLuint dep) {
    if (fbo && p_glDeleteFramebuffers) p_glDeleteFramebuffers(1, &fbo);
    if (col && p_glDeleteRenderbuffers) p_glDeleteRenderbuffers(1, &col);
    if (dep && p_glDeleteRenderbuffers) p_glDeleteRenderbuffers(1, &dep);
}

static void queue_deferred_fbo(GLuint fbo, GLuint col, GLuint dep) {
    if (!fbo && !col && !dep) return;
    pthread_mutex_lock(&g_m3_mtx);
    if (g_deferred_fbo_count < M3_MAX_DEFERRED_FBOS) {
        g_deferred_fbos[g_deferred_fbo_count].fbo = fbo;
        g_deferred_fbos[g_deferred_fbo_count].col = col;
        g_deferred_fbos[g_deferred_fbo_count].dep = dep;
        g_deferred_fbo_count++;
    }
    pthread_mutex_unlock(&g_m3_mtx);
}

static void drain_deferred_fbos(void) {
    m3_deferred_fbo_t local[M3_MAX_DEFERRED_FBOS];
    size_t count = 0;
    pthread_mutex_lock(&g_m3_mtx);
    if (g_deferred_fbo_count > 0) {
        count = g_deferred_fbo_count;
        memcpy(local, g_deferred_fbos, count * sizeof(local[0]));
        g_deferred_fbo_count = 0;
    }
    pthread_mutex_unlock(&g_m3_mtx);
    for (size_t i = 0; i < count; i++) {
        destroy_fbo_backing(local[i].fbo, local[i].col, local[i].dep);
    }
}

static int init_sdl2_backend(void) {
    if (SDL_InitSubSystem(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "[M3] SDL_InitSubSystem(VIDEO) failed: %s\n", SDL_GetError());
        return -1;
    }
    g_sdl_video_owned = 1;
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");

    const char *drv = SDL_GetCurrentVideoDriver();
    Uint32 win_flags = SDL_WINDOW_OPENGL;
    if (g_cfg.fullscreen > 0 || (g_cfg.fullscreen < 0 && drv && strcasecmp(drv, "kmsdrm") == 0)) {
        win_flags |= SDL_WINDOW_FULLSCREEN;
    } else {
        win_flags |= SDL_WINDOW_SHOWN;
    }

    static const int k_profiles[][5] = {
        {8, 8, 8, 8, 24},
        {8, 8, 8, 0, 16},
        {5, 6, 5, 0, 16},
    };
    int try_vers[2] = {g_cfg.gles_major >= 3 ? 3 : 2, 2};
    int n_vers = (try_vers[0] > 2) ? 2 : 1;
    int selected_ver = try_vers[0];
    for (int v = 0; v < n_vers && !g_sdl_ctx; v++) {
        for (size_t i = 0; i < sizeof(k_profiles) / sizeof(k_profiles[0]); i++) {
            SDL_GL_ResetAttributes();
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, try_vers[v]);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
            SDL_GL_SetAttribute(SDL_GL_RED_SIZE, k_profiles[i][0]);
            SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, k_profiles[i][1]);
            SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, k_profiles[i][2]);
            SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, k_profiles[i][3]);
            SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, k_profiles[i][4]);
            SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, k_profiles[i][4] == 24 ? 8 : 0);
            SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);

            g_sdl_win = SDL_CreateWindow(g_window_title,
                                         SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                         g_cfg.width, g_cfg.height, win_flags);
            if (!g_sdl_win) continue;
            g_sdl_ctx = SDL_GL_CreateContext(g_sdl_win);
            if (g_sdl_ctx) {
                selected_ver = try_vers[v];
                break;
            }
            SDL_DestroyWindow(g_sdl_win);
            g_sdl_win = NULL;
        }
    }
    if (g_sdl_ctx && selected_ver < g_cfg.gles_major) {
        g_cfg.gles_major = selected_ver;
    }

    if (!g_sdl_win || !g_sdl_ctx) {
        fprintf(stderr, "[M3] SDL2 GL window/context creation failed (%s): %s\n",
                drv ? drv : "none", SDL_GetError());
        if (g_sdl_win) { SDL_DestroyWindow(g_sdl_win); g_sdl_win = NULL; }
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        g_sdl_video_owned = 0;
        return -1;
    }

    g_active_backend = M3_BACKEND_SDL2;
    if (SDL_GL_MakeCurrent(g_sdl_win, g_sdl_ctx) != 0) {
        fprintf(stderr, "[M3] SDL_GL_MakeCurrent failed: %s\n", SDL_GetError());
        SDL_GL_DeleteContext(g_sdl_ctx);
        SDL_DestroyWindow(g_sdl_win);
        g_sdl_ctx = NULL;
        g_sdl_win = NULL;
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        g_sdl_video_owned = 0;
        g_active_backend = M3_BACKEND_AUTO;
        return -1;
    }

    int dw = g_cfg.width, dh = g_cfg.height;
    SDL_GL_GetDrawableSize(g_sdl_win, &dw, &dh);
    if (dw > 0 && dh > 0) {
        g_cfg.width = dw;
        g_cfg.height = dh;
    }
    SDL_GL_SetSwapInterval(g_cfg.vsync ? 1 : 0);

    open_host_gles_dl();
    resolve_core_host_gl();
    cache_gl_caps_from_current_ctx();

    if (g_gl_audit) {
        int ar = -1, ag = -1, ab = -1, aa = -1, ad = -1, as = -1, amaj = -1, amin = -1;
        SDL_GL_GetAttribute(SDL_GL_RED_SIZE, &ar);
        SDL_GL_GetAttribute(SDL_GL_GREEN_SIZE, &ag);
        SDL_GL_GetAttribute(SDL_GL_BLUE_SIZE, &ab);
        SDL_GL_GetAttribute(SDL_GL_ALPHA_SIZE, &aa);
        SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &ad);
        SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &as);
        SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &amaj);
        SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &amin);
        fprintf(stderr, "[M3-AUDIT] SDL GL attrs: RGBA=%d/%d/%d/%d D=%d S=%d ver=%d.%d host_ver=\"%s\"\n",
                ar, ag, ab, aa, ad, as, amaj, amin, g_host_version_str);
    }

    /* Release creator-thread ownership so UnityMain can bind cleanly on Mali GBM */
    SDL_GL_MakeCurrent(g_sdl_win, NULL);
    return 0;
}

static int init_mesa_surfaceless_backend(void) {
    setenv("LIBGL_ALWAYS_SOFTWARE", "1", 0);
    if (access("/usr/share/glvnd/egl_vendor.d/50_mesa.json", R_OK) == 0) {
        setenv("__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/50_mesa.json", 0);
    }

    static const char *const k_egl_libs[] = {"libEGL.so.1", "libEGL.so", "libEGL_mesa.so.0"};
    const char *egl_err = NULL;
    for (size_t i = 0; i < sizeof(k_egl_libs) / sizeof(k_egl_libs[0]); i++) {
        g_host_egl_dl = dlopen(k_egl_libs[i], RTLD_NOW | RTLD_LOCAL);
        if (g_host_egl_dl) break;
        egl_err = dlerror();
    }
    open_host_gles_dl();
    if (!g_host_egl_dl || !g_host_gles_dl) {
        const char *gles_err = dlerror();
        fprintf(stderr, "[M3] Failed to open host Mesa EGL/GLESv2 (%s)\n",
                !g_host_egl_dl ? (egl_err ? egl_err : "EGL missing")
                               : (gles_err ? gles_err : "GLESv2 missing"));
        return -1;
    }

    p_eglGetProcAddress = (host_egl_get_proc_t)dlsym(g_host_egl_dl, "eglGetProcAddress");
    p_eglGetDisplay     = (host_egl_get_display_t)dlsym(g_host_egl_dl, "eglGetDisplay");
    p_eglInitialize     = (host_egl_init_t)dlsym(g_host_egl_dl, "eglInitialize");
    p_eglTerminate      = (host_egl_term_t)dlsym(g_host_egl_dl, "eglTerminate");
    p_eglBindAPI        = (host_egl_bind_api_t)dlsym(g_host_egl_dl, "eglBindAPI");
    p_eglChooseConfig   = (host_egl_choose_cfg_t)dlsym(g_host_egl_dl, "eglChooseConfig");
    p_eglCreateContext  = (host_egl_create_ctx_t)dlsym(g_host_egl_dl, "eglCreateContext");
    p_eglDestroyContext = (host_egl_destroy_ctx_t)dlsym(g_host_egl_dl, "eglDestroyContext");
    p_eglMakeCurrent    = (host_egl_make_cur_t)dlsym(g_host_egl_dl, "eglMakeCurrent");
    p_eglQueryString    = (host_egl_query_str_t)dlsym(g_host_egl_dl, "eglQueryString");
    p_eglGetError       = (host_egl_get_err_t)dlsym(g_host_egl_dl, "eglGetError");
    if (!p_eglInitialize || !p_eglChooseConfig || !p_eglCreateContext || !p_eglMakeCurrent) {
        fprintf(stderr, "[M3] Missing core EGL symbols in host libEGL\n");
        return -1;
    }
    if (p_eglGetProcAddress) {
        p_eglGetPlatformDisplayEXT =
            (host_egl_get_platform_display_t)p_eglGetProcAddress("eglGetPlatformDisplayEXT");
    }

    if (p_eglGetPlatformDisplayEXT) {
        g_mesa_dpy = p_eglGetPlatformDisplayEXT(M3_EGL_PLATFORM_SURFACELESS, NULL, NULL);
    }
    if (g_mesa_dpy == M3_EGL_NO_DISPLAY && p_eglGetDisplay) {
        g_mesa_dpy = p_eglGetDisplay(NULL);
    }
    EGLint maj = 0, min = 0;
    if (g_mesa_dpy == M3_EGL_NO_DISPLAY || !p_eglInitialize(g_mesa_dpy, &maj, &min)) {
        fprintf(stderr, "[M3] Mesa surfaceless eglInitialize failed (err=0x%x)\n",
                p_eglGetError ? p_eglGetError() : 0);
        g_mesa_dpy = M3_EGL_NO_DISPLAY;
        return -1;
    }
    if (p_eglBindAPI) {
        p_eglBindAPI(M3_EGL_OPENGL_ES_API);
    }

    static const EGLint k_cfg_full[] = {
        M3_EGL_SURFACE_TYPE,    M3_EGL_DONT_CARE,
        M3_EGL_RENDERABLE_TYPE, M3_EGL_OPENGL_ES2_BIT,
        M3_EGL_RED_SIZE, 8, M3_EGL_GREEN_SIZE, 8, M3_EGL_BLUE_SIZE, 8, M3_EGL_ALPHA_SIZE, 8,
        M3_EGL_DEPTH_SIZE, 24, M3_EGL_STENCIL_SIZE, 8,
        M3_EGL_NONE
    };
    static const EGLint k_cfg_min[] = {
        M3_EGL_SURFACE_TYPE,    M3_EGL_DONT_CARE,
        M3_EGL_RENDERABLE_TYPE, M3_EGL_OPENGL_ES2_BIT,
        M3_EGL_NONE
    };
    EGLint ncfg = 0;
    if (!p_eglChooseConfig(g_mesa_dpy, k_cfg_full, &g_mesa_cfg, 1, &ncfg) || ncfg == 0) {
        ncfg = 0;
        p_eglChooseConfig(g_mesa_dpy, k_cfg_min, &g_mesa_cfg, 1, &ncfg);
    }

    EGLint ctx_attrs[3] = {M3_EGL_CONTEXT_CLIENT_VER, g_cfg.gles_major >= 3 ? 3 : 2, M3_EGL_NONE};
    g_mesa_ctx = p_eglCreateContext(g_mesa_dpy, g_mesa_cfg, M3_EGL_NO_CONTEXT, ctx_attrs);
    if (g_mesa_ctx == M3_EGL_NO_CONTEXT && g_cfg.gles_major >= 3) {
        ctx_attrs[1] = 2;
        g_mesa_ctx = p_eglCreateContext(g_mesa_dpy, g_mesa_cfg, M3_EGL_NO_CONTEXT, ctx_attrs);
        if (g_mesa_ctx != M3_EGL_NO_CONTEXT) {
            g_cfg.gles_major = 2;
        }
    }
    if (g_mesa_ctx == M3_EGL_NO_CONTEXT) {
        fprintf(stderr, "[M3] Mesa eglCreateContext failed (err=0x%x)\n",
                p_eglGetError ? p_eglGetError() : 0);
        p_eglTerminate(g_mesa_dpy);
        g_mesa_dpy = M3_EGL_NO_DISPLAY;
        return -1;
    }

    if (!p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, g_mesa_ctx)) {
        fprintf(stderr, "[M3] Mesa eglMakeCurrent failed (err=0x%x)\n",
                p_eglGetError ? p_eglGetError() : 0);
        p_eglDestroyContext(g_mesa_dpy, g_mesa_ctx);
        p_eglTerminate(g_mesa_dpy);
        g_mesa_ctx = M3_EGL_NO_CONTEXT;
        g_mesa_dpy = M3_EGL_NO_DISPLAY;
        return -1;
    }

    g_active_backend = M3_BACKEND_MESA_SURFACELESS;
    resolve_core_host_gl();
    cache_gl_caps_from_current_ctx();

    if (create_fbo_backing(g_cfg.width, g_cfg.height,
                           &g_default_fbo, &g_default_color_rbo, &g_default_depth_rbo) != 0) {
        p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, M3_EGL_NO_CONTEXT);
        p_eglDestroyContext(g_mesa_dpy, g_mesa_ctx);
        p_eglTerminate(g_mesa_dpy);
        g_mesa_ctx = M3_EGL_NO_CONTEXT;
        g_mesa_dpy = M3_EGL_NO_DISPLAY;
        g_active_backend = M3_BACKEND_AUTO;
        return -1;
    }

    p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, M3_EGL_NO_CONTEXT);
    return 0;
}

/* --------------------------------------------------------------------------
 * Frame readback & PPM screenshot helper
 * -------------------------------------------------------------------------- */
static void capture_frame_from_bound_ctx(int w, int h, uint32_t swap_index) {
    if (w <= 0 || h <= 0 || !p_glReadPixels) return;
    int need_read = (g_dump_dir[0] != '\0' &&
                     (g_cfg.max_dump_frames <= 0 || (int)swap_index <= g_cfg.max_dump_frames)) ||
                    g_cfg.capture_last_rgba;
    if (!need_read) return;

    if ((size_t)w > (16u * 1024u * 1024u) / 4u / (size_t)h) return;
    size_t row_bytes = (size_t)w * 4u;
    size_t total = row_bytes * (size_t)h;

    uint8_t *raw = (uint8_t *)malloc(total);
    if (!raw) return;

    if (p_glFinish) p_glFinish();
    GLuint prev_read_fb = tls_guest_read_fb;
    GLuint target_default_fb = tls_active_fbo;
    GLenum bind_tgt = (g_cfg.gles_major < 3 || (tls_active_fbo == 0 && tls_guest_draw_fb == prev_read_fb))
                          ? M3_GL_FRAMEBUFFER
                          : M3_GL_READ_FRAMEBUFFER;
    if (p_glBindFramebuffer && prev_read_fb != 0) {
        p_glBindFramebuffer(bind_tgt, target_default_fb);
    }
    GLint prev_pack = 4;
    if (p_glGetIntegerv) p_glGetIntegerv(M3_GL_PACK_ALIGNMENT, &prev_pack);
    if (p_glPixelStorei && prev_pack != 1) p_glPixelStorei(M3_GL_PACK_ALIGNMENT, 1);

    p_glReadPixels(0, 0, w, h, M3_GL_RGBA, M3_GL_UNSIGNED_BYTE, raw);

    if (p_glPixelStorei && prev_pack != 1) p_glPixelStorei(M3_GL_PACK_ALIGNMENT, prev_pack);
    if (p_glBindFramebuffer && prev_read_fb != 0) {
        GLuint restore_fb = (bind_tgt == M3_GL_FRAMEBUFFER && tls_guest_draw_fb != 0)
                                ? tls_guest_draw_fb
                                : prev_read_fb;
        p_glBindFramebuffer(bind_tgt, restore_fb);
    }

    /* Store flipped top-down RGBA for verification */
    pthread_mutex_lock(&g_frame_mtx);
    if (g_last_rgba_cap < total) {
        uint8_t *nb = (uint8_t *)realloc(g_last_rgba, total);
        if (nb) {
            g_last_rgba = nb;
            g_last_rgba_cap = total;
        }
    }
    if (g_last_rgba && g_last_rgba_cap >= total) {
        for (int y = 0; y < h; y++) {
            const uint8_t *src = raw + (size_t)(h - 1 - y) * row_bytes;
            uint8_t *dst = g_last_rgba + (size_t)y * row_bytes;
            memcpy(dst, src, row_bytes);
        }
        g_last_rgba_w = w;
        g_last_rgba_h = h;
    }
    pthread_mutex_unlock(&g_frame_mtx);

    /* Optionally write binary PPM (P6) */
    if (g_dump_dir[0] != '\0' &&
        (g_cfg.max_dump_frames <= 0 || (int)swap_index <= g_cfg.max_dump_frames)) {
        char path[600];
        snprintf(path, sizeof(path), "%s/frame_%05u.ppm", g_dump_dir, swap_index);
        FILE *fp = fopen(path, "wb");
        if (fp) {
            fprintf(fp, "P6\n%d %d\n255\n", w, h);
            size_t rgb_sz = (size_t)w * 3u;
            uint8_t *row_rgb = (uint8_t *)malloc(rgb_sz);
            if (row_rgb) {
                for (int y = 0; y < h; y++) {
                    const uint8_t *s = raw + (size_t)(h - 1 - y) * row_bytes;
                    for (int x = 0; x < w; x++) {
                        row_rgb[x * 3 + 0] = s[x * 4 + 0];
                        row_rgb[x * 3 + 1] = s[x * 4 + 1];
                        row_rgb[x * 3 + 2] = s[x * 4 + 2];
                    }
                    fwrite(row_rgb, 1, rgb_sz, fp);
                }
                free(row_rgb);
            }
            fclose(fp);
        }
    }
    free(raw);
}

/* --------------------------------------------------------------------------
 * Virtual cursor overlay (drawn immediately before frame capture on swap)
 * -------------------------------------------------------------------------- */
typedef struct {
    host_gl_create_shader_t        create_shader;
    host_gl_shader_source_t        shader_source;
    host_gl_shader_op_t            compile_shader;
    host_gl_get_statusiv_t         get_shaderiv;
    host_gl_create_program_t       create_program;
    host_gl_prog_pair_op_t         attach_shader;
    host_gl_bind_attrib_loc_t      bind_attrib_location;
    host_gl_shader_op_t            link_program;
    host_gl_get_statusiv_t         get_programiv;
    host_gl_shader_op_t            delete_shader;
    host_gl_shader_op_t            delete_program;
    host_gl_shader_op_t            use_program;
    host_gl_get_uniform_loc_t      get_uniform_location;
    host_gl_uniform2f_t            uniform2f;
    host_gl_uniform4f_t            uniform4f;
    host_gl_gen_ids_t              gen_buffers;
    host_gl_del_ids_t              delete_buffers;
    host_gl_bind_buffer_t          bind_buffer;
    host_gl_buffer_data_t          buffer_data;
    host_gl_enable_t               enable;
    host_gl_enable_t               disable;
    host_gl_is_enabled_t           is_enabled;
    host_gl_attrib_array_t         enable_vertex_attrib_array;
    host_gl_attrib_array_t         disable_vertex_attrib_array;
    host_gl_vattrib_pointer_t      vertex_attrib_pointer;
    host_gl_get_vattribiv_t        get_vertex_attribiv;
    host_gl_get_vattrib_pointerv_t get_vertex_attrib_pointerv;
    host_gl_blend_func_sep_t       blend_func_separate;
    host_gl_blend_eq_sep_t         blend_equation_separate;
    host_gl_color_mask_t           color_mask;
    host_gl_get_booleanv_t         get_booleanv;
    host_gl_get_integerv_t         get_integerv;
    host_gl_viewport_t             viewport;
    host_gl_bind_id_t              bind_framebuffer;
    host_gl_draw_arrays_t          draw_arrays;
} m3_cursor_gl_api_t;

typedef struct {
    GLuint program;
    GLuint vbo;
    GLint  u_center;
    GLint  u_scale;
    GLint  u_color;
    int    ready;
    int    failed;
} m3_cursor_res_t;

/* Cursor position/visibility may be set from any thread (mutex-protected), but the
 * GL API table and the GL program/VBO are owned exclusively by the render/swap thread:
 * m3_graphics_init()/m3_graphics_shutdown() must not race an in-flight swap, which is
 * the same lifecycle contract the rest of the M3 GL context state relies on. */
static pthread_mutex_t    g_cursor_state_mtx = PTHREAD_MUTEX_INITIALIZER;
static int                g_cursor_visible = 0;
static int                g_cursor_pressed = 0;
static float              g_cursor_nx = 0.5f;
static float              g_cursor_ny = 0.5f;
static m3_cursor_gl_api_t g_cursor_gl;
static m3_cursor_res_t    g_cursor_res;

/* Crosshair geometry in cursor-local pixels (x right, y down), 2 floats/vertex.
 * Verts 0..11: black outline bars; verts 12..23: fill bars. */
static const GLfloat k_cursor_vertices[48] = {
    /* outline: horizontal bar (-12..12, -3..3) */
    -12.0f,  -3.0f,  12.0f,  -3.0f, -12.0f,   3.0f,
    -12.0f,   3.0f,  12.0f,  -3.0f,  12.0f,   3.0f,
    /* outline: vertical bar (-3..3, -12..12) */
     -3.0f, -12.0f,   3.0f, -12.0f,  -3.0f,  12.0f,
     -3.0f,  12.0f,   3.0f, -12.0f,   3.0f,  12.0f,
    /* fill: horizontal bar (-10..10, -1.5..1.5) */
    -10.0f,  -1.5f,  10.0f,  -1.5f, -10.0f,   1.5f,
    -10.0f,   1.5f,  10.0f,  -1.5f,  10.0f,   1.5f,
    /* fill: vertical bar (-1.5..1.5, -10..10) */
     -1.5f, -10.0f,   1.5f, -10.0f,  -1.5f,  10.0f,
     -1.5f,  10.0f,   1.5f, -10.0f,   1.5f,  10.0f,
};

static void cursor_reset_state(void) {
    pthread_mutex_lock(&g_cursor_state_mtx);
    g_cursor_visible = 0;
    g_cursor_pressed = 0;
    g_cursor_nx = 0.5f;
    g_cursor_ny = 0.5f;
    pthread_mutex_unlock(&g_cursor_state_mtx);
}

static void cursor_destroy_resources(int gl_current) {
    if (gl_current && g_cursor_res.ready) {
        if (g_cursor_gl.delete_program && g_cursor_res.program) {
            g_cursor_gl.delete_program(g_cursor_res.program);
        }
        if (g_cursor_gl.delete_buffers && g_cursor_res.vbo) {
            g_cursor_gl.delete_buffers(1, &g_cursor_res.vbo);
        }
    }
    memset(&g_cursor_res, 0, sizeof(g_cursor_res));
    memset(&g_cursor_gl, 0, sizeof(g_cursor_gl));
}

static int cursor_resolve_api(void) {
    if (g_cursor_gl.draw_arrays) return 1; /* already resolved */
    memset(&g_cursor_gl, 0, sizeof(g_cursor_gl));
    g_cursor_gl.create_shader = (host_gl_create_shader_t)cached_host_gles_symbol("glCreateShader");
    g_cursor_gl.shader_source = (host_gl_shader_source_t)cached_host_gles_symbol("glShaderSource");
    g_cursor_gl.compile_shader = (host_gl_shader_op_t)cached_host_gles_symbol("glCompileShader");
    g_cursor_gl.get_shaderiv = (host_gl_get_statusiv_t)cached_host_gles_symbol("glGetShaderiv");
    g_cursor_gl.create_program = (host_gl_create_program_t)cached_host_gles_symbol("glCreateProgram");
    g_cursor_gl.attach_shader = (host_gl_prog_pair_op_t)cached_host_gles_symbol("glAttachShader");
    g_cursor_gl.bind_attrib_location = (host_gl_bind_attrib_loc_t)cached_host_gles_symbol("glBindAttribLocation");
    g_cursor_gl.link_program = (host_gl_shader_op_t)cached_host_gles_symbol("glLinkProgram");
    g_cursor_gl.get_programiv = (host_gl_get_statusiv_t)cached_host_gles_symbol("glGetProgramiv");
    g_cursor_gl.delete_shader = (host_gl_shader_op_t)cached_host_gles_symbol("glDeleteShader");
    g_cursor_gl.delete_program = (host_gl_shader_op_t)cached_host_gles_symbol("glDeleteProgram");
    g_cursor_gl.use_program = (host_gl_shader_op_t)cached_host_gles_symbol("glUseProgram");
    g_cursor_gl.get_uniform_location = (host_gl_get_uniform_loc_t)cached_host_gles_symbol("glGetUniformLocation");
    g_cursor_gl.uniform2f = (host_gl_uniform2f_t)cached_host_gles_symbol("glUniform2f");
    g_cursor_gl.uniform4f = (host_gl_uniform4f_t)cached_host_gles_symbol("glUniform4f");
    g_cursor_gl.gen_buffers = (host_gl_gen_ids_t)cached_host_gles_symbol("glGenBuffers");
    g_cursor_gl.delete_buffers = (host_gl_del_ids_t)cached_host_gles_symbol("glDeleteBuffers");
    g_cursor_gl.bind_buffer = (host_gl_bind_buffer_t)cached_host_gles_symbol("glBindBuffer");
    g_cursor_gl.buffer_data = (host_gl_buffer_data_t)cached_host_gles_symbol("glBufferData");
    g_cursor_gl.enable = (host_gl_enable_t)cached_host_gles_symbol("glEnable");
    g_cursor_gl.disable = (host_gl_enable_t)cached_host_gles_symbol("glDisable");
    g_cursor_gl.is_enabled = (host_gl_is_enabled_t)cached_host_gles_symbol("glIsEnabled");
    g_cursor_gl.enable_vertex_attrib_array = (host_gl_attrib_array_t)cached_host_gles_symbol("glEnableVertexAttribArray");
    g_cursor_gl.disable_vertex_attrib_array = (host_gl_attrib_array_t)cached_host_gles_symbol("glDisableVertexAttribArray");
    g_cursor_gl.vertex_attrib_pointer = (host_gl_vattrib_pointer_t)cached_host_gles_symbol("glVertexAttribPointer");
    g_cursor_gl.get_vertex_attribiv = (host_gl_get_vattribiv_t)cached_host_gles_symbol("glGetVertexAttribiv");
    g_cursor_gl.get_vertex_attrib_pointerv = (host_gl_get_vattrib_pointerv_t)cached_host_gles_symbol("glGetVertexAttribPointerv");
    g_cursor_gl.blend_func_separate = (host_gl_blend_func_sep_t)cached_host_gles_symbol("glBlendFuncSeparate");
    g_cursor_gl.blend_equation_separate = (host_gl_blend_eq_sep_t)cached_host_gles_symbol("glBlendEquationSeparate");
    g_cursor_gl.color_mask = (host_gl_color_mask_t)cached_host_gles_symbol("glColorMask");
    g_cursor_gl.get_booleanv = (host_gl_get_booleanv_t)cached_host_gles_symbol("glGetBooleanv");
    g_cursor_gl.get_integerv = (host_gl_get_integerv_t)cached_host_gles_symbol("glGetIntegerv");
    g_cursor_gl.viewport = (host_gl_viewport_t)cached_host_gles_symbol("glViewport");
    g_cursor_gl.bind_framebuffer = (host_gl_bind_id_t)cached_host_gles_symbol("glBindFramebuffer");
    g_cursor_gl.draw_arrays = (host_gl_draw_arrays_t)cached_host_gles_symbol("glDrawArrays");

    if (!g_cursor_gl.create_shader || !g_cursor_gl.shader_source || !g_cursor_gl.compile_shader ||
        !g_cursor_gl.get_shaderiv || !g_cursor_gl.create_program || !g_cursor_gl.attach_shader ||
        !g_cursor_gl.bind_attrib_location || !g_cursor_gl.link_program || !g_cursor_gl.get_programiv ||
        !g_cursor_gl.delete_shader || !g_cursor_gl.delete_program || !g_cursor_gl.use_program ||
        !g_cursor_gl.get_uniform_location || !g_cursor_gl.uniform2f || !g_cursor_gl.uniform4f ||
        !g_cursor_gl.gen_buffers || !g_cursor_gl.delete_buffers || !g_cursor_gl.bind_buffer ||
        !g_cursor_gl.buffer_data || !g_cursor_gl.enable || !g_cursor_gl.disable ||
        !g_cursor_gl.is_enabled || !g_cursor_gl.enable_vertex_attrib_array ||
        !g_cursor_gl.disable_vertex_attrib_array || !g_cursor_gl.vertex_attrib_pointer ||
        !g_cursor_gl.get_vertex_attribiv || !g_cursor_gl.get_vertex_attrib_pointerv ||
        !g_cursor_gl.blend_func_separate || !g_cursor_gl.blend_equation_separate ||
        !g_cursor_gl.color_mask || !g_cursor_gl.get_booleanv || !g_cursor_gl.get_integerv ||
        !g_cursor_gl.viewport || !g_cursor_gl.bind_framebuffer || !g_cursor_gl.draw_arrays) {
        fprintf(stderr, "[M3] Cursor overlay disabled: host GLES2 entrypoints unavailable\n");
        memset(&g_cursor_gl, 0, sizeof(g_cursor_gl));
        return 0;
    }
    return 1;
}

static GLuint cursor_compile_shader(GLenum type, const char *const src, const char *label) {
    m3_cursor_gl_api_t *gl = &g_cursor_gl;
    GLuint sh = gl->create_shader(type);
    if (!sh) {
        fprintf(stderr, "[M3] Cursor overlay: glCreateShader(%s) failed\n", label);
        return 0;
    }
    gl->shader_source(sh, 1, &src, NULL);
    gl->compile_shader(sh);
    GLint ok = 0;
    gl->get_shaderiv(sh, M3_GL_COMPILE_STATUS, &ok);
    if (!ok) {
        fprintf(stderr, "[M3] Cursor overlay: %s shader compile failed\n", label);
        gl->delete_shader(sh);
        return 0;
    }
    return sh;
}

/* Lazy GL program/VBO creation (only on the first visible frame). */
static int cursor_ensure_resources(void) {
    if (g_cursor_res.ready) return 1;
    if (g_cursor_res.failed) return 0;
    if (!cursor_resolve_api()) {
        g_cursor_res.failed = 1;
        return 0;
    }
    m3_cursor_gl_api_t *gl = &g_cursor_gl;

    static const char *const k_vs =
        "attribute vec2 aPos;\n"
        "uniform vec2 uCenter;\n"
        "uniform vec2 uScale;\n"
        "void main() {\n"
        "  gl_Position = vec4(uCenter + vec2(aPos.x * uScale.x, -aPos.y * uScale.y), 0.0, 1.0);\n"
        "}\n";
    static const char *const k_fs =
        "precision mediump float;\n"
        "uniform vec4 uColor;\n"
        "void main() {\n"
        "  gl_FragColor = uColor;\n"
        "}\n";

    GLuint vs = cursor_compile_shader(M3_GL_VERTEX_SHADER, k_vs, "vertex");
    if (!vs) {
        g_cursor_res.failed = 1;
        return 0;
    }
    GLuint fs = cursor_compile_shader(M3_GL_FRAGMENT_SHADER, k_fs, "fragment");
    if (!fs) {
        gl->delete_shader(vs);
        g_cursor_res.failed = 1;
        return 0;
    }

    GLuint prog = gl->create_program();
    int ok = 0;
    if (!prog) {
        fprintf(stderr, "[M3] Cursor overlay: glCreateProgram failed\n");
    } else {
        gl->attach_shader(prog, vs);
        gl->attach_shader(prog, fs);
        gl->bind_attrib_location(prog, 0, "aPos");
        gl->link_program(prog);
        GLint linked = 0;
        gl->get_programiv(prog, M3_GL_LINK_STATUS, &linked);
        if (!linked) {
            fprintf(stderr, "[M3] Cursor overlay: program link failed\n");
        } else {
            GLint loc_center = gl->get_uniform_location(prog, "uCenter");
            GLint loc_scale  = gl->get_uniform_location(prog, "uScale");
            GLint loc_color  = gl->get_uniform_location(prog, "uColor");
            if (loc_center < 0 || loc_scale < 0 || loc_color < 0) {
                fprintf(stderr, "[M3] Cursor overlay: program uniforms missing\n");
            } else {
                /* Upload crosshair geometry without disturbing the guest's bound array buffer. */
                GLint prev_buf = 0;
                gl->get_integerv(M3_GL_ARRAY_BUFFER_BINDING, &prev_buf);
                GLuint vbo = 0;
                gl->gen_buffers(1, &vbo);
                if (vbo) {
                    gl->bind_buffer(M3_GL_ARRAY_BUFFER, vbo);
                    gl->buffer_data(M3_GL_ARRAY_BUFFER, (intptr_t)sizeof(k_cursor_vertices),
                                    k_cursor_vertices, M3_GL_STATIC_DRAW);
                    gl->bind_buffer(M3_GL_ARRAY_BUFFER, (GLuint)prev_buf);
                    g_cursor_res.program = prog;
                    g_cursor_res.vbo = vbo;
                    g_cursor_res.u_center = loc_center;
                    g_cursor_res.u_scale = loc_scale;
                    g_cursor_res.u_color = loc_color;
                    g_cursor_res.ready = 1;
                    ok = 1;
                    prog = 0; /* owned by g_cursor_res */
                } else {
                    gl->bind_buffer(M3_GL_ARRAY_BUFFER, (GLuint)prev_buf);
                }
            }
        }
    }
    gl->delete_shader(vs);
    gl->delete_shader(fs);
    if (prog) gl->delete_program(prog);
    if (!ok) g_cursor_res.failed = 1;
    return ok;
}

/* Draw the overlay into the surface framebuffer on the current GL context.
 * Never touches g_draw_count; saves/restores every piece of GL state it modifies. */
static void cursor_draw_overlay(int sw, int sh) {
    pthread_mutex_lock(&g_cursor_state_mtx);
    int visible = g_cursor_visible;
    int pressed = g_cursor_pressed;
    float nx = g_cursor_nx;
    float ny = g_cursor_ny;
    pthread_mutex_unlock(&g_cursor_state_mtx);

    if (!visible || sw <= 0 || sh <= 0) return;
    if (!cursor_ensure_resources()) return;

    m3_cursor_gl_api_t *gl = &g_cursor_gl;

    /* Snapshot the guest-visible GL state we are about to touch. */
    GLint prev_program = 0;
    GLint prev_array_buf = 0;
    GLint prev_vp[4] = {0, 0, sw, sh};
    GLint prev_draw_fb = 0;
    GLint prev_src_rgb = M3_GL_ONE, prev_dst_rgb = M3_GL_ONE;
    GLint prev_src_a = M3_GL_ONE, prev_dst_a = M3_GL_ONE;
    GLint prev_eq_rgb = M3_GL_FUNC_ADD, prev_eq_a = M3_GL_FUNC_ADD;
    GLboolean prev_mask[4] = {1, 1, 1, 1};
    GLboolean prev_blend = 0, prev_depth = 0, prev_stencil = 0, prev_cull = 0, prev_scissor = 0;
    GLint prev_attrib_enabled = 0, prev_attrib_size = 4, prev_attrib_type = M3_GL_FLOAT;
    GLint prev_attrib_stride = 0, prev_attrib_normalized = 0, prev_attrib_buf = 0;
    void *prev_attrib_ptr = NULL;

    gl->get_integerv(M3_GL_CURRENT_PROGRAM, &prev_program);
    gl->get_integerv(M3_GL_ARRAY_BUFFER_BINDING, &prev_array_buf);
    gl->get_integerv(M3_GL_VIEWPORT, prev_vp);
    gl->get_integerv(M3_GL_FRAMEBUFFER_BINDING, &prev_draw_fb);
    gl->get_integerv(M3_GL_BLEND_SRC_RGB, &prev_src_rgb);
    gl->get_integerv(M3_GL_BLEND_DST_RGB, &prev_dst_rgb);
    gl->get_integerv(M3_GL_BLEND_SRC_ALPHA, &prev_src_a);
    gl->get_integerv(M3_GL_BLEND_DST_ALPHA, &prev_dst_a);
    gl->get_integerv(M3_GL_BLEND_EQUATION_RGB, &prev_eq_rgb);
    gl->get_integerv(M3_GL_BLEND_EQUATION_ALPHA, &prev_eq_a);
    gl->get_booleanv(M3_GL_COLOR_WRITEMASK, prev_mask);
    prev_blend   = gl->is_enabled(M3_GL_BLEND);
    prev_depth   = gl->is_enabled(M3_GL_DEPTH_TEST);
    prev_stencil = gl->is_enabled(M3_GL_STENCIL_TEST);
    prev_cull    = gl->is_enabled(M3_GL_CULL_FACE);
    prev_scissor = gl->is_enabled(M3_GL_SCISSOR_TEST);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_ENABLED, &prev_attrib_enabled);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_SIZE, &prev_attrib_size);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_TYPE, &prev_attrib_type);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_NORMALIZED, &prev_attrib_normalized);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_STRIDE, &prev_attrib_stride);
    gl->get_vertex_attribiv(0, M3_GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &prev_attrib_buf);
    gl->get_vertex_attrib_pointerv(0, M3_GL_VERTEX_ATTRIB_ARRAY_POINTER, &prev_attrib_ptr);

    /* Bind the surface draw target and set up overlay GL state. */
    const GLenum fb_target = (g_cfg.gles_major >= 3) ? M3_GL_DRAW_FRAMEBUFFER : M3_GL_FRAMEBUFFER;
    gl->bind_framebuffer(fb_target, tls_active_fbo);
    gl->viewport(0, 0, sw, sh);
    gl->disable(M3_GL_DEPTH_TEST);
    gl->disable(M3_GL_STENCIL_TEST);
    gl->disable(M3_GL_CULL_FACE);
    gl->disable(M3_GL_SCISSOR_TEST);
    gl->enable(M3_GL_BLEND);
    gl->blend_equation_separate(M3_GL_FUNC_ADD, M3_GL_FUNC_ADD);
    gl->blend_func_separate(M3_GL_SRC_ALPHA, M3_GL_ONE_MINUS_SRC_ALPHA,
                            M3_GL_ONE, M3_GL_ONE_MINUS_SRC_ALPHA);
    gl->color_mask(1, 1, 1, 1);

    gl->use_program(g_cursor_res.program);
    gl->bind_buffer(M3_GL_ARRAY_BUFFER, g_cursor_res.vbo);
    gl->enable_vertex_attrib_array(0);
    gl->vertex_attrib_pointer(0, 2, M3_GL_FLOAT, 0, 2 * (GLsizei)sizeof(GLfloat), (const void *)0);

    /* Normalized top-left-origin coords -> NDC (GL origin is bottom-left). */
    const float ndc_x = nx * 2.0f - 1.0f;
    const float ndc_y = 1.0f - ny * 2.0f;
    const float px_scale = (sh > 320) ? ((float)sh / 320.0f) : 1.0f;
    const float scale_x = (2.0f * px_scale) / (float)sw;
    const float scale_y = (2.0f * px_scale) / (float)sh;
    gl->uniform2f(g_cursor_res.u_center, ndc_x, ndc_y);
    gl->uniform2f(g_cursor_res.u_scale, scale_x, scale_y);

    /* Draw outline (verts 0..11) then fill (verts 12..23); bypass guest draw counter. */
    gl->uniform4f(g_cursor_res.u_color, 0.0f, 0.0f, 0.0f, 0.9f);
    gl->draw_arrays(M3_GL_TRIANGLES, 0, 12);
    if (pressed) {
        gl->uniform4f(g_cursor_res.u_color, 1.0f, 0.25f, 0.25f, 1.0f);
    } else {
        gl->uniform4f(g_cursor_res.u_color, 1.0f, 1.0f, 1.0f, 1.0f);
    }
    gl->draw_arrays(M3_GL_TRIANGLES, 12, 12);

    /* Restore guest-visible GL state (attribute pointer before ARRAY_BUFFER). */
    gl->disable_vertex_attrib_array(0);
    gl->bind_buffer(M3_GL_ARRAY_BUFFER, (GLuint)prev_attrib_buf);
    gl->vertex_attrib_pointer(0, prev_attrib_size, (GLenum)prev_attrib_type,
                              (GLboolean)prev_attrib_normalized, prev_attrib_stride,
                              prev_attrib_ptr);
    if (prev_attrib_enabled) gl->enable_vertex_attrib_array(0);
    gl->bind_buffer(M3_GL_ARRAY_BUFFER, (GLuint)prev_array_buf);
    gl->use_program((GLuint)prev_program);
    gl->bind_framebuffer(fb_target, (GLuint)prev_draw_fb);
    gl->viewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
    gl->blend_equation_separate((GLenum)prev_eq_rgb, (GLenum)prev_eq_a);
    gl->blend_func_separate((GLenum)prev_src_rgb, (GLenum)prev_dst_rgb,
                            (GLenum)prev_src_a, (GLenum)prev_dst_a);
    if (prev_blend) gl->enable(M3_GL_BLEND); else gl->disable(M3_GL_BLEND);
    if (prev_depth) gl->enable(M3_GL_DEPTH_TEST); else gl->disable(M3_GL_DEPTH_TEST);
    if (prev_stencil) gl->enable(M3_GL_STENCIL_TEST); else gl->disable(M3_GL_STENCIL_TEST);
    if (prev_cull) gl->enable(M3_GL_CULL_FACE); else gl->disable(M3_GL_CULL_FACE);
    if (prev_scissor) gl->enable(M3_GL_SCISSOR_TEST); else gl->disable(M3_GL_SCISSOR_TEST);
    gl->color_mask(prev_mask[0], prev_mask[1], prev_mask[2], prev_mask[3]);
}

static float cursor_clamp_norm(float v) {
    if (v != v) return 0.5f; /* NaN */
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

void m3_graphics_set_cursor(int visible, float norm_x, float norm_y, int pressed) {
    float cx = cursor_clamp_norm(norm_x);
    float cy = cursor_clamp_norm(norm_y);
    pthread_mutex_lock(&g_cursor_state_mtx);
    g_cursor_visible = visible ? 1 : 0;
    g_cursor_pressed = pressed ? 1 : 0;
    g_cursor_nx = cx;
    g_cursor_ny = cy;
    pthread_mutex_unlock(&g_cursor_state_mtx);
}

/* --------------------------------------------------------------------------
 * Guest EGL 1.4 Implementation (ABI_SOFTFP)
 * -------------------------------------------------------------------------- */
static EGLBoolean is_valid_dpy(EGLDisplay dpy) {
    return dpy == (EGLDisplay)(uintptr_t)1;
}

static m3_surface_t *lookup_surface(EGLSurface surf, size_t *out_idx) {
    uintptr_t idx = (uintptr_t)surf;
    if (idx == 0 || idx > M3_MAX_SURFACES) return NULL;
    m3_surface_t *s = &g_surfaces[idx - 1];
    if (!s->in_use) return NULL;
    if (out_idx) *out_idx = idx;
    return s;
}

static m3_context_t *lookup_context(EGLContext ctx, size_t *out_idx) {
    uintptr_t idx = (uintptr_t)ctx;
    if (idx == 0 || idx > M3_MAX_CONTEXTS) return NULL;
    m3_context_t *c = &g_contexts[idx - 1];
    if (!c->in_use) return NULL;
    if (out_idx) *out_idx = idx;
    return c;
}

static ABI_SOFTFP EGLint m3_eglGetError(void) {
    EGLint err = tls_egl_err;
    tls_egl_err = M3_EGL_SUCCESS;
    return err;
}

static ABI_SOFTFP EGLDisplay m3_eglGetDisplay(EGLNativeDisplayType native_dpy) {
    (void)native_dpy;
    tls_egl_err = M3_EGL_SUCCESS;
    return (EGLDisplay)(uintptr_t)1;
}

static ABI_SOFTFP EGLBoolean m3_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    if (major) *major = 1;
    if (minor) *minor = 4;
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLBoolean m3_eglTerminate(EGLDisplay dpy) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP const char *m3_eglQueryString(EGLDisplay dpy, EGLint name) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return NULL;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    switch (name) {
        case M3_EGL_VENDOR:      return g_active_backend == M3_BACKEND_SDL2 ? "ARM Mali / SDL2" : "Mesa Surfaceless";
        case M3_EGL_VERSION:     return "1.4 Talos";
        case M3_EGL_CLIENT_APIS: return "OpenGL_ES";
        case M3_EGL_EXTENSIONS:  return "";
        default:
            tls_egl_err = M3_EGL_BAD_PARAMETER;
            return NULL;
    }
}

static ABI_SOFTFP EGLBoolean m3_eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list,
                                                EGLConfig *configs, EGLint config_size, EGLint *num_config) {
    if (!is_valid_dpy(dpy) || !num_config) {
        tls_egl_err = !is_valid_dpy(dpy) ? M3_EGL_BAD_DISPLAY : M3_EGL_BAD_PARAMETER;
        return M3_EGL_FALSE;
    }
    if (attrib_list) {
        for (int i = 0; attrib_list[i] != M3_EGL_NONE; i += 2) {
            EGLint k = attrib_list[i];
            EGLint v = attrib_list[i + 1];
            if (k == M3_EGL_RENDERABLE_TYPE && g_cfg.gles_major < 3) {
                /* Reject ES3-only probes when ES2 compat mode is selected; allow ES2|ES3 (0x44) */
                if ((v & M3_EGL_OPENGL_ES2_BIT) == 0 && (v & M3_EGL_OPENGL_ES3_BIT) != 0) {
                    *num_config = 0;
                    tls_egl_err = M3_EGL_SUCCESS;
                    return M3_EGL_TRUE;
                }
            }
        }
    }
    if (!configs || config_size <= 0) {
        *num_config = 1;
        tls_egl_err = M3_EGL_SUCCESS;
        return M3_EGL_TRUE;
    }
    configs[0] = (EGLConfig)(uintptr_t)1;
    *num_config = 1;
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLBoolean m3_eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config,
                                                   EGLint attribute, EGLint *value) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    if (config != (EGLConfig)(uintptr_t)1) {
        tls_egl_err = M3_EGL_BAD_CONFIG;
        return M3_EGL_FALSE;
    }
    if (!value) {
        tls_egl_err = M3_EGL_BAD_PARAMETER;
        return M3_EGL_FALSE;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    switch (attribute) {
        case M3_EGL_BUFFER_SIZE:      *value = 32; break;
        case M3_EGL_RED_SIZE:         *value = 8; break;
        case M3_EGL_GREEN_SIZE:       *value = 8; break;
        case M3_EGL_BLUE_SIZE:        *value = 8; break;
        case M3_EGL_ALPHA_SIZE:       *value = 8; break;
        case M3_EGL_DEPTH_SIZE:       *value = 24; break;
        case M3_EGL_STENCIL_SIZE:     *value = 8; break;
        case M3_EGL_CONFIG_ID:        *value = 1; break;
        case M3_EGL_NATIVE_VISUAL_ID: *value = 1; break;
        case M3_EGL_SAMPLES:          *value = 0; break;
        case M3_EGL_SAMPLE_BUFFERS:   *value = 0; break;
        case M3_EGL_SURFACE_TYPE:     *value = M3_EGL_WINDOW_BIT | M3_EGL_PBUFFER_BIT; break;
        case M3_EGL_RENDERABLE_TYPE:
            *value = (g_cfg.gles_major >= 3) ? (M3_EGL_OPENGL_ES2_BIT | M3_EGL_OPENGL_ES3_BIT)
                                             : M3_EGL_OPENGL_ES2_BIT;
            break;
        default:
            *value = 0;
            break;
    }
    return M3_EGL_TRUE;
}

static EGLSurface alloc_virtual_surface(int is_pbuffer, int w, int h) {
    pthread_mutex_lock(&g_m3_mtx);
    for (size_t i = 0; i < M3_MAX_SURFACES; i++) {
        if (!g_surfaces[i].in_use) {
            memset(&g_surfaces[i], 0, sizeof(g_surfaces[i]));
            g_surfaces[i].in_use = 1;
            g_surfaces[i].is_pbuffer = is_pbuffer;
            g_surfaces[i].width = w > 0 ? w : 1;
            g_surfaces[i].height = h > 0 ? h : 1;
            g_surfaces[i].fbo = (!is_pbuffer && g_active_backend == M3_BACKEND_MESA_SURFACELESS)
                                ? g_default_fbo : 0;
            pthread_mutex_unlock(&g_m3_mtx);
            return (EGLSurface)(uintptr_t)(i + 1);
        }
    }
    pthread_mutex_unlock(&g_m3_mtx);
    return M3_EGL_NO_SURFACE;
}

static ABI_SOFTFP EGLSurface m3_eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config,
                                                         EGLNativeWindowType win, const EGLint *attrib_list) {
    (void)win; (void)attrib_list;
    if (!is_valid_dpy(dpy) || config != (EGLConfig)(uintptr_t)1) {
        tls_egl_err = !is_valid_dpy(dpy) ? M3_EGL_BAD_DISPLAY : M3_EGL_BAD_CONFIG;
        return M3_EGL_NO_SURFACE;
    }
    EGLSurface s = alloc_virtual_surface(0, g_cfg.width, g_cfg.height);
    if (s == M3_EGL_NO_SURFACE) {
        tls_egl_err = M3_EGL_BAD_ALLOC;
        return M3_EGL_NO_SURFACE;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return s;
}

static ABI_SOFTFP EGLSurface m3_eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig config, const EGLint *attrib_list) {
    if (!is_valid_dpy(dpy) || config != (EGLConfig)(uintptr_t)1) {
        tls_egl_err = !is_valid_dpy(dpy) ? M3_EGL_BAD_DISPLAY : M3_EGL_BAD_CONFIG;
        return M3_EGL_NO_SURFACE;
    }
    int w = 1, h = 1;
    if (attrib_list) {
        for (int i = 0; i < TALOS_MAX_EGL_ATTRS && attrib_list[i] != M3_EGL_NONE; i += 2) {
            if (attrib_list[i] == M3_EGL_WIDTH && attrib_list[i + 1] > 0) w = attrib_list[i + 1];
            else if (attrib_list[i] == M3_EGL_HEIGHT && attrib_list[i + 1] > 0) h = attrib_list[i + 1];
        }
    }
    EGLSurface s = alloc_virtual_surface(1, w, h);
    if (s == M3_EGL_NO_SURFACE) {
        tls_egl_err = M3_EGL_BAD_ALLOC;
        return M3_EGL_NO_SURFACE;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return s;
}

static ABI_SOFTFP EGLBoolean m3_eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    GLuint fbo = 0, col = 0, dep = 0;
    pthread_mutex_lock(&g_m3_mtx);
    m3_surface_t *s = lookup_surface(surface, NULL);
    if (!s) {
        pthread_mutex_unlock(&g_m3_mtx);
        tls_egl_err = M3_EGL_BAD_SURFACE;
        return M3_EGL_FALSE;
    }
    if (s->is_pbuffer && s->fbo != 0 && s->fbo != g_default_fbo) {
        fbo = s->fbo;
        col = s->color_rbo;
        dep = s->depth_rbo;
    }
    memset(s, 0, sizeof(*s));
    pthread_mutex_unlock(&g_m3_mtx);

    if (fbo) {
        if (tls_cur_ctx != M3_EGL_NO_CONTEXT &&
            surface != tls_cur_draw && surface != tls_cur_read) {
            destroy_fbo_backing(fbo, col, dep);
        } else {
            queue_deferred_fbo(fbo, col, dep);
        }
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLBoolean m3_eglQuerySurface(EGLDisplay dpy, EGLSurface surface,
                                                 EGLint attribute, EGLint *value) {
    if (!is_valid_dpy(dpy) || !value) {
        tls_egl_err = !is_valid_dpy(dpy) ? M3_EGL_BAD_DISPLAY : M3_EGL_BAD_PARAMETER;
        return M3_EGL_FALSE;
    }
    pthread_mutex_lock(&g_m3_mtx);
    m3_surface_t *s = lookup_surface(surface, NULL);
    int w = s ? s->width : 0;
    int h = s ? s->height : 0;
    pthread_mutex_unlock(&g_m3_mtx);
    if (!s) {
        tls_egl_err = M3_EGL_BAD_SURFACE;
        return M3_EGL_FALSE;
    }
    tls_egl_err = M3_EGL_SUCCESS;
    if (attribute == M3_EGL_WIDTH) *value = w;
    else if (attribute == M3_EGL_HEIGHT) *value = h;
    else *value = 0;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLContext m3_eglCreateContext(EGLDisplay dpy, EGLConfig config,
                                                 EGLContext share_ctx, const EGLint *attrib_list) {
    if (!is_valid_dpy(dpy) || config != (EGLConfig)(uintptr_t)1) {
        tls_egl_err = !is_valid_dpy(dpy) ? M3_EGL_BAD_DISPLAY : M3_EGL_BAD_CONFIG;
        return M3_EGL_NO_CONTEXT;
    }
    int client_ver = 2;
    if (attrib_list) {
        for (int i = 0; i < TALOS_MAX_EGL_ATTRS && attrib_list[i] != M3_EGL_NONE; i += 2) {
            if (attrib_list[i] == M3_EGL_CONTEXT_CLIENT_VER) {
                client_ver = attrib_list[i + 1];
            }
        }
    }
    if (client_ver < 2 || client_ver > g_cfg.gles_major) {
        tls_egl_err = M3_EGL_BAD_CONFIG;
        return M3_EGL_NO_CONTEXT;
    }
    pthread_mutex_lock(&g_m3_mtx);
    for (size_t i = 0; i < M3_MAX_CONTEXTS; i++) {
        if (!g_contexts[i].in_use) {
            g_contexts[i].in_use = 1;
            g_contexts[i].share = share_ctx;
            g_contexts[i].client_version = client_ver;
            pthread_mutex_unlock(&g_m3_mtx);
            tls_egl_err = M3_EGL_SUCCESS;
            return (EGLContext)(uintptr_t)(i + 1);
        }
    }
    pthread_mutex_unlock(&g_m3_mtx);
    tls_egl_err = M3_EGL_BAD_ALLOC;
    return M3_EGL_NO_CONTEXT;
}

static ABI_SOFTFP EGLBoolean m3_eglDestroyContext(EGLDisplay dpy, EGLContext ctx) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    pthread_mutex_lock(&g_m3_mtx);
    m3_context_t *c = lookup_context(ctx, NULL);
    if (!c) {
        pthread_mutex_unlock(&g_m3_mtx);
        tls_egl_err = M3_EGL_BAD_CONTEXT;
        return M3_EGL_FALSE;
    }
    memset(c, 0, sizeof(*c));
    pthread_mutex_unlock(&g_m3_mtx);
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLBoolean m3_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw,
                                               EGLSurface read, EGLContext ctx) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    if (ctx == M3_EGL_NO_CONTEXT && draw == M3_EGL_NO_SURFACE && read == M3_EGL_NO_SURFACE) {
        if (tls_cur_ctx != M3_EGL_NO_CONTEXT) {
            drain_deferred_fbos();
        }
        int ok = 1;
        if (g_active_backend == M3_BACKEND_SDL2) {
            ok = (SDL_GL_MakeCurrent(g_sdl_win, NULL) == 0);
        } else if (g_active_backend == M3_BACKEND_MESA_SURFACELESS) {
            ok = p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, M3_EGL_NO_CONTEXT) != 0;
        }
        tls_cur_dpy = M3_EGL_NO_DISPLAY;
        tls_cur_draw = M3_EGL_NO_SURFACE;
        tls_cur_read = M3_EGL_NO_SURFACE;
        tls_cur_ctx = M3_EGL_NO_CONTEXT;
        tls_active_fbo = 0;
        tls_guest_draw_fb = 0;
        tls_guest_read_fb = 0;
        tls_egl_err = ok ? M3_EGL_SUCCESS : M3_EGL_BAD_ACCESS;
        return ok ? M3_EGL_TRUE : M3_EGL_FALSE;
    }

    pthread_mutex_lock(&g_m3_mtx);
    m3_surface_t *s_draw = lookup_surface(draw, NULL);
    m3_surface_t *s_read = lookup_surface(read, NULL);
    m3_context_t *c = lookup_context(ctx, NULL);
    if (!s_draw || !s_read || !c) {
        pthread_mutex_unlock(&g_m3_mtx);
        tls_egl_err = !c ? M3_EGL_BAD_CONTEXT : M3_EGL_BAD_SURFACE;
        return M3_EGL_FALSE;
    }
    int is_pb = s_draw->is_pbuffer;
    int sw = s_draw->width;
    int sh = s_draw->height;
    GLuint surf_fbo = s_draw->fbo;
    pthread_mutex_unlock(&g_m3_mtx);

    if (g_active_backend == M3_BACKEND_SDL2) {
        if (SDL_GL_MakeCurrent(g_sdl_win, g_sdl_ctx) != 0) {
            fprintf(stderr, "[M3] eglMakeCurrent SDL2 failed: %s\n", SDL_GetError());
            tls_egl_err = M3_EGL_BAD_ACCESS;
            return M3_EGL_FALSE;
        }
    } else if (g_active_backend == M3_BACKEND_MESA_SURFACELESS) {
        if (!p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, g_mesa_ctx)) {
            fprintf(stderr, "[M3] eglMakeCurrent Mesa failed (err=0x%x)\n",
                    p_eglGetError ? p_eglGetError() : 0);
            tls_egl_err = M3_EGL_BAD_ACCESS;
            return M3_EGL_FALSE;
        }
    }

    drain_deferred_fbos();

    if ((g_active_backend == M3_BACKEND_SDL2 || g_active_backend == M3_BACKEND_MESA_SURFACELESS) &&
        surf_fbo == 0 && is_pb) {
        GLuint fbo = 0, col = 0, dep = 0;
        if (create_fbo_backing(sw, sh, &fbo, &col, &dep) != 0) {
            tls_egl_err = M3_EGL_BAD_ALLOC;
            return M3_EGL_FALSE;
        }
        pthread_mutex_lock(&g_m3_mtx);
        m3_surface_t *s_now = lookup_surface(draw, NULL);
        if (s_now && s_now->fbo == 0) {
            s_now->fbo = fbo;
            s_now->color_rbo = col;
            s_now->depth_rbo = dep;
            surf_fbo = fbo;
            fbo = col = dep = 0;
        } else if (s_now) {
            surf_fbo = s_now->fbo;
        }
        pthread_mutex_unlock(&g_m3_mtx);
        if (fbo) destroy_fbo_backing(fbo, col, dep);
    }

    if (g_active_backend == M3_BACKEND_SDL2) {
        tls_active_fbo = is_pb ? surf_fbo : 0;
    } else if (g_active_backend == M3_BACKEND_MESA_SURFACELESS) {
        tls_active_fbo = surf_fbo;
    }
    if (p_glBindFramebuffer && tls_guest_draw_fb == 0) {
        p_glBindFramebuffer(M3_GL_FRAMEBUFFER, tls_active_fbo);
    }

    if (p_glViewport) {
        p_glViewport(0, 0, sw, sh);
    }

    tls_cur_dpy = dpy;
    tls_cur_draw = draw;
    tls_cur_read = read;
    tls_cur_ctx = ctx;
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLContext m3_eglGetCurrentContext(void) {
    return tls_cur_ctx;
}

static ABI_SOFTFP EGLSurface m3_eglGetCurrentSurface(EGLint readdraw) {
    return readdraw == M3_EGL_READ ? tls_cur_read : tls_cur_draw;
}

static ABI_SOFTFP EGLBoolean m3_eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    pthread_mutex_lock(&g_m3_mtx);
    m3_surface_t *s = lookup_surface(surface, NULL);
    int is_pb = s ? s->is_pbuffer : 0;
    int sw = s ? s->width : g_cfg.width;
    int sh = s ? s->height : g_cfg.height;
    pthread_mutex_unlock(&g_m3_mtx);
    if (!s) {
        tls_egl_err = M3_EGL_BAD_SURFACE;
        return M3_EGL_FALSE;
    }

    uint32_t idx = __atomic_add_fetch(&g_swap_count, 1u, __ATOMIC_RELAXED);
    if (!is_pb && tls_cur_ctx != M3_EGL_NO_CONTEXT) {
        cursor_draw_overlay(sw, sh);
        capture_frame_from_bound_ctx(sw, sh, idx);
        if (g_active_backend == M3_BACKEND_SDL2 && g_sdl_win) {
            SDL_GL_SwapWindow(g_sdl_win);
        } else if (p_glFinish) {
            p_glFinish();
        }
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP EGLBoolean m3_eglSwapInterval(EGLDisplay dpy, EGLint interval) {
    if (!is_valid_dpy(dpy)) {
        tls_egl_err = M3_EGL_BAD_DISPLAY;
        return M3_EGL_FALSE;
    }
    if (g_active_backend == M3_BACKEND_SDL2) {
        SDL_GL_SetSwapInterval(interval);
    }
    tls_egl_err = M3_EGL_SUCCESS;
    return M3_EGL_TRUE;
}

static ABI_SOFTFP void *m3_eglGetProcAddress(const char *procname) {
    return (void *)m3_graphics_lookup_proc(procname);
}

/* --------------------------------------------------------------------------
 * Guest GLESv2/3 ABI_SOFTFP Float & Virtual FBO / Compat Wrappers
 * -------------------------------------------------------------------------- */
static ABI_SOFTFP const GLubyte *m3_glGetString(GLenum name) {
    if (g_cfg.gles_major < 3) {
        switch (name) {
            case M3_GL_VENDOR:             return (const GLubyte *)g_vendor_str;
            case M3_GL_RENDERER:           return (const GLubyte *)g_renderer_str;
            case M3_GL_VERSION:            return (const GLubyte *)g_es2_version_str;
            case M3_GL_SHADING_LANG_VERSION: return (const GLubyte *)g_es2_glsl_str;
            case M3_GL_EXTENSIONS:         return (const GLubyte *)g_es2_ext_str;
            default: break;
        }
    }
    return p_glGetString ? p_glGetString(name) : (const GLubyte *)"";
}

static ABI_SOFTFP const GLubyte *m3_glGetStringi(GLenum name, GLuint index) {
    if (g_cfg.gles_major < 3) {
        if (name == M3_GL_EXTENSIONS && index < (GLuint)g_es2_ext_count) {
            return (const GLubyte *)g_es2_ext_tokens[index];
        }
        return (const GLubyte *)"";
    }
    return p_glGetStringi ? p_glGetStringi(name, index) : (const GLubyte *)"";
}

static ABI_SOFTFP void m3_glBindFramebuffer(GLenum target, GLuint fb) {
    if (target == M3_GL_FRAMEBUFFER) {
        tls_guest_draw_fb = fb;
        tls_guest_read_fb = fb;
    } else if (target == M3_GL_DRAW_FRAMEBUFFER) {
        tls_guest_draw_fb = fb;
    } else if (target == M3_GL_READ_FRAMEBUFFER) {
        tls_guest_read_fb = fb;
    }
    if (p_glBindFramebuffer) {
        GLuint real_fb = (fb == 0 && tls_active_fbo != 0) ? tls_active_fbo : fb;
        p_glBindFramebuffer(target, real_fb);
    }
}

static ABI_SOFTFP void m3_glGetIntegerv(GLenum pname, GLint *params) {
    if (!params) return;
    if (g_cfg.gles_major < 3) {
        switch (pname) {
            case M3_GL_MAJOR_VERSION:  *params = 2; return;
            case M3_GL_MINOR_VERSION:  *params = 0; return;
            case M3_GL_NUM_EXTENSIONS: *params = g_es2_ext_count; return;
            case M3_GL_MAX_SAMPLES:    *params = 0; return;
            default: break;
        }
    }
    if (p_glGetIntegerv) {
        p_glGetIntegerv(pname, params);
    } else {
        *params = 0;
    }
    if (tls_active_fbo != 0 &&
        (pname == M3_GL_FRAMEBUFFER_BINDING || pname == M3_GL_READ_FB_BINDING) &&
        (GLuint)*params == tls_active_fbo) {
        *params = 0;
    }
}

static void remap_discard_and_call(host_gl_discard_fb_t host_fn, GLenum target,
                                   GLsizei num, const GLenum *atts) {
    if (!host_fn) return;
    if (tls_active_fbo != 0 && tls_guest_draw_fb == 0 && atts && num > 0) {
        GLenum local[16];
        GLsizei n = num > 16 ? 16 : num;
        for (GLsizei i = 0; i < n; i++) {
            switch (atts[i]) {
                case M3_GL_COLOR_EXT:   local[i] = M3_GL_COLOR_ATTACHMENT0; break;
                case M3_GL_DEPTH_EXT:   local[i] = M3_GL_DEPTH_ATTACHMENT; break;
                case M3_GL_STENCIL_EXT: local[i] = M3_GL_STENCIL_ATTACHMENT; break;
                default:                local[i] = atts[i]; break;
            }
        }
        host_fn(target, n, local);
        return;
    }
    host_fn(target, num, atts);
}

static ABI_SOFTFP void m3_glDiscardFramebufferEXT(GLenum target, GLsizei num, const GLenum *atts) {
    remap_discard_and_call(p_glDiscardFramebufferEXT ? p_glDiscardFramebufferEXT : p_glInvalidateFramebuffer,
                           target, num, atts);
}

static ABI_SOFTFP void m3_glInvalidateFramebuffer(GLenum target, GLsizei num, const GLenum *atts) {
    remap_discard_and_call(p_glInvalidateFramebuffer ? p_glInvalidateFramebuffer : p_glDiscardFramebufferEXT,
                           target, num, atts);
}

static ABI_SOFTFP void m3_glClear(GLbitfield mask) {
    __atomic_add_fetch(&g_draw_count, 1u, __ATOMIC_RELAXED);
    if (p_glClear) p_glClear(mask);
}

static ABI_SOFTFP void m3_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    __atomic_add_fetch(&g_draw_count, 1u, __ATOMIC_RELAXED);
    if (p_glDrawArrays) p_glDrawArrays(mode, first, count);
}

static ABI_SOFTFP void m3_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    __atomic_add_fetch(&g_draw_count, 1u, __ATOMIC_RELAXED);
    if (p_glDrawElements) p_glDrawElements(mode, count, type, indices);
}

/* Float-by-value softfp <-> hardfp trampolines */
static ABI_SOFTFP void m3_glClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (p_glClearColor) p_glClearColor(r, g, b, a);
}
static ABI_SOFTFP void m3_glBlendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    if (p_glBlendColor) p_glBlendColor(r, g, b, a);
}
static ABI_SOFTFP void m3_glClearDepthf(GLfloat d) {
    if (p_glClearDepthf) p_glClearDepthf(d);
}
static ABI_SOFTFP void m3_glLineWidth(GLfloat w) {
    if (p_glLineWidth) p_glLineWidth(w);
}
static ABI_SOFTFP void m3_glDepthRangef(GLfloat n, GLfloat f) {
    if (p_glDepthRangef) p_glDepthRangef(n, f);
}
static ABI_SOFTFP void m3_glPolygonOffset(GLfloat factor, GLfloat units) {
    if (p_glPolygonOffset) p_glPolygonOffset(factor, units);
}
static ABI_SOFTFP void m3_glSampleCoverage(GLclampf value, GLboolean invert) {
    if (p_glSampleCoverage) p_glSampleCoverage(value, invert);
}
static ABI_SOFTFP void m3_glTexParameterf(GLenum target, GLenum pname, GLfloat param) {
    if (p_glTexParameterf) p_glTexParameterf(target, pname, param);
}
static ABI_SOFTFP void m3_glSamplerParameterf(GLuint sampler, GLenum pname, GLfloat param) {
    if (p_glSamplerParameterf) p_glSamplerParameterf(sampler, pname, param);
}
static ABI_SOFTFP void m3_glUniform1f(GLint loc, GLfloat v0) {
    if (p_glUniform1f) p_glUniform1f(loc, v0);
}
static ABI_SOFTFP void m3_glUniform2f(GLint loc, GLfloat v0, GLfloat v1) {
    if (p_glUniform2f) p_glUniform2f(loc, v0, v1);
}
static ABI_SOFTFP void m3_glUniform3f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2) {
    if (p_glUniform3f) p_glUniform3f(loc, v0, v1, v2);
}
static ABI_SOFTFP void m3_glUniform4f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    if (p_glUniform4f) p_glUniform4f(loc, v0, v1, v2, v3);
}
static ABI_SOFTFP void m3_glVertexAttrib1f(GLuint index, GLfloat x) {
    if (p_glVertexAttrib1f) p_glVertexAttrib1f(index, x);
}
static ABI_SOFTFP void m3_glVertexAttrib2f(GLuint index, GLfloat x, GLfloat y) {
    if (p_glVertexAttrib2f) p_glVertexAttrib2f(index, x, y);
}
static ABI_SOFTFP void m3_glVertexAttrib3f(GLuint index, GLfloat x, GLfloat y, GLfloat z) {
    if (p_glVertexAttrib3f) p_glVertexAttrib3f(index, x, y, z);
}
static ABI_SOFTFP void m3_glVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    if (p_glVertexAttrib4f) p_glVertexAttrib4f(index, x, y, z, w);
}
static ABI_SOFTFP void m3_glClearBufferfi(GLenum buffer, GLint drawbuffer, GLfloat depth, GLint stencil) {
    if (p_glClearBufferfi) p_glClearBufferfi(buffer, drawbuffer, depth, stencil);
}
static ABI_SOFTFP void m3_glProgramUniform1f(GLuint prog, GLint loc, GLfloat v0) {
    if (p_glProgramUniform1f) p_glProgramUniform1f(prog, loc, v0);
}
static ABI_SOFTFP void m3_glProgramUniform2f(GLuint prog, GLint loc, GLfloat v0, GLfloat v1) {
    if (p_glProgramUniform2f) p_glProgramUniform2f(prog, loc, v0, v1);
}
static ABI_SOFTFP void m3_glProgramUniform3f(GLuint prog, GLint loc, GLfloat v0, GLfloat v1, GLfloat v2) {
    if (p_glProgramUniform3f) p_glProgramUniform3f(prog, loc, v0, v1, v2);
}
static ABI_SOFTFP void m3_glProgramUniform4f(GLuint prog, GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    if (p_glProgramUniform4f) p_glProgramUniform4f(prog, loc, v0, v1, v2, v3);
}
static ABI_SOFTFP void m3_glMinSampleShading(GLfloat val) {
    if (p_glMinSampleShading) p_glMinSampleShading(val);
}
static ABI_SOFTFP void m3_glPolygonOffsetClampEXT(GLfloat factor, GLfloat units, GLfloat clamp) {
    if (p_glPolygonOffsetClampEXT) p_glPolygonOffsetClampEXT(factor, units, clamp);
}
static ABI_SOFTFP void m3_glProgramUniform1fEXT(GLuint prog, GLint loc, GLfloat v0) {
    if (p_glProgramUniform1fEXT) p_glProgramUniform1fEXT(prog, loc, v0);
}
static ABI_SOFTFP void m3_glProgramUniform2fEXT(GLuint prog, GLint loc, GLfloat v0, GLfloat v1) {
    if (p_glProgramUniform2fEXT) p_glProgramUniform2fEXT(prog, loc, v0, v1);
}
static ABI_SOFTFP void m3_glProgramUniform3fEXT(GLuint prog, GLint loc, GLfloat v0, GLfloat v1, GLfloat v2) {
    if (p_glProgramUniform3fEXT) p_glProgramUniform3fEXT(prog, loc, v0, v1, v2);
}
static ABI_SOFTFP void m3_glProgramUniform4fEXT(GLuint prog, GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    if (p_glProgramUniform4fEXT) p_glProgramUniform4fEXT(prog, loc, v0, v1, v2, v3);
}
static ABI_SOFTFP void m3_glMinSampleShadingOES(GLfloat val) {
    if (p_glMinSampleShadingOES) p_glMinSampleShadingOES(val);
}
static ABI_SOFTFP void m3_glPrimitiveBoundingBox(GLfloat minX, GLfloat minY, GLfloat minZ, GLfloat minW,
                                                GLfloat maxX, GLfloat maxY, GLfloat maxZ, GLfloat maxW) {
    if (p_glPrimitiveBoundingBox) p_glPrimitiveBoundingBox(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}
static ABI_SOFTFP void m3_glPrimitiveBoundingBoxEXT(GLfloat minX, GLfloat minY, GLfloat minZ, GLfloat minW,
                                                   GLfloat maxX, GLfloat maxY, GLfloat maxZ, GLfloat maxW) {
    if (p_glPrimitiveBoundingBoxEXT) p_glPrimitiveBoundingBoxEXT(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}
static ABI_SOFTFP void m3_glPrimitiveBoundingBoxOES(GLfloat minX, GLfloat minY, GLfloat minZ, GLfloat minW,
                                                   GLfloat maxX, GLfloat maxY, GLfloat maxZ, GLfloat maxW) {
    if (p_glPrimitiveBoundingBoxOES) p_glPrimitiveBoundingBoxOES(minX, minY, minZ, minW, maxX, maxY, maxZ, maxW);
}

/* --------------------------------------------------------------------------
 * Lookup Tables & Public M3 API
 * -------------------------------------------------------------------------- */
static const so_default_dynlib k_m3_egl_table[] = {
    {"eglChooseConfig",         (uintptr_t)m3_eglChooseConfig},
    {"eglCreateContext",        (uintptr_t)m3_eglCreateContext},
    {"eglCreatePbufferSurface", (uintptr_t)m3_eglCreatePbufferSurface},
    {"eglCreateWindowSurface",  (uintptr_t)m3_eglCreateWindowSurface},
    {"eglDestroyContext",       (uintptr_t)m3_eglDestroyContext},
    {"eglDestroySurface",       (uintptr_t)m3_eglDestroySurface},
    {"eglGetConfigAttrib",      (uintptr_t)m3_eglGetConfigAttrib},
    {"eglGetCurrentContext",    (uintptr_t)m3_eglGetCurrentContext},
    {"eglGetCurrentSurface",    (uintptr_t)m3_eglGetCurrentSurface},
    {"eglGetDisplay",           (uintptr_t)m3_eglGetDisplay},
    {"eglGetError",             (uintptr_t)m3_eglGetError},
    {"eglGetProcAddress",       (uintptr_t)m3_eglGetProcAddress},
    {"eglInitialize",           (uintptr_t)m3_eglInitialize},
    {"eglMakeCurrent",          (uintptr_t)m3_eglMakeCurrent},
    {"eglQueryString",          (uintptr_t)m3_eglQueryString},
    {"eglQuerySurface",         (uintptr_t)m3_eglQuerySurface},
    {"eglSwapBuffers",          (uintptr_t)m3_eglSwapBuffers},
    {"eglSwapInterval",         (uintptr_t)m3_eglSwapInterval},
    {"eglTerminate",            (uintptr_t)m3_eglTerminate},
};

static const so_default_dynlib k_m3_gl_overrides[] = {
    {"glGetString",             (uintptr_t)m3_glGetString},
    {"glGetStringi",            (uintptr_t)m3_glGetStringi},
    {"glBindFramebuffer",       (uintptr_t)m3_glBindFramebuffer},
    {"glGetIntegerv",           (uintptr_t)m3_glGetIntegerv},
    {"glDiscardFramebufferEXT", (uintptr_t)m3_glDiscardFramebufferEXT},
    {"glInvalidateFramebuffer", (uintptr_t)m3_glInvalidateFramebuffer},
    {"glClear",                 (uintptr_t)m3_glClear},
    {"glDrawArrays",            (uintptr_t)m3_glDrawArrays},
    {"glDrawElements",          (uintptr_t)m3_glDrawElements},
    {"glClearColor",            (uintptr_t)m3_glClearColor},
    {"glBlendColor",            (uintptr_t)m3_glBlendColor},
    {"glClearDepthf",           (uintptr_t)m3_glClearDepthf},
    {"glLineWidth",             (uintptr_t)m3_glLineWidth},
    {"glDepthRangef",           (uintptr_t)m3_glDepthRangef},
    {"glPolygonOffset",         (uintptr_t)m3_glPolygonOffset},
    {"glSampleCoverage",        (uintptr_t)m3_glSampleCoverage},
    {"glTexParameterf",         (uintptr_t)m3_glTexParameterf},
    {"glSamplerParameterf",     (uintptr_t)m3_glSamplerParameterf},
    {"glUniform1f",             (uintptr_t)m3_glUniform1f},
    {"glUniform2f",             (uintptr_t)m3_glUniform2f},
    {"glUniform3f",             (uintptr_t)m3_glUniform3f},
    {"glUniform4f",             (uintptr_t)m3_glUniform4f},
    {"glVertexAttrib1f",        (uintptr_t)m3_glVertexAttrib1f},
    {"glVertexAttrib2f",        (uintptr_t)m3_glVertexAttrib2f},
    {"glVertexAttrib3f",        (uintptr_t)m3_glVertexAttrib3f},
    {"glVertexAttrib4f",        (uintptr_t)m3_glVertexAttrib4f},
    {"glClearBufferfi",         (uintptr_t)m3_glClearBufferfi},
    {"glProgramUniform1f",      (uintptr_t)m3_glProgramUniform1f},
    {"glProgramUniform2f",      (uintptr_t)m3_glProgramUniform2f},
    {"glProgramUniform3f",      (uintptr_t)m3_glProgramUniform3f},
    {"glProgramUniform4f",      (uintptr_t)m3_glProgramUniform4f},
    {"glMinSampleShading",          (uintptr_t)m3_glMinSampleShading},
    {"glMinSampleShadingOES",       (uintptr_t)m3_glMinSampleShadingOES},
    {"glPolygonOffsetClampEXT",     (uintptr_t)m3_glPolygonOffsetClampEXT},
    {"glProgramUniform1fEXT",       (uintptr_t)m3_glProgramUniform1fEXT},
    {"glProgramUniform2fEXT",       (uintptr_t)m3_glProgramUniform2fEXT},
    {"glProgramUniform3fEXT",       (uintptr_t)m3_glProgramUniform3fEXT},
    {"glProgramUniform4fEXT",       (uintptr_t)m3_glProgramUniform4fEXT},
    {"glPrimitiveBoundingBox",      (uintptr_t)m3_glPrimitiveBoundingBox},
    {"glPrimitiveBoundingBoxEXT",   (uintptr_t)m3_glPrimitiveBoundingBoxEXT},
    {"glPrimitiveBoundingBoxOES",   (uintptr_t)m3_glPrimitiveBoundingBoxOES},
};

static void audit_check_gl_err(const char *fn, GLenum a0, GLint a1, GLenum a2, GLsizei a3, GLsizei a4) {
    if (!g_gl_audit) return;
    typedef GLenum (*host_gl_get_error_t)(void);
    host_gl_get_error_t fn_err = (host_gl_get_error_t)cached_host_gles_symbol("glGetError");
    if (!fn_err) return;
    GLenum err = fn_err();
    if (err != 0) {
        __atomic_add_fetch(&g_audit_gl_errors, 1u, __ATOMIC_RELAXED);
        if (__atomic_add_fetch(&g_audit_err_logs, 1, __ATOMIC_RELAXED) <= 80) {
            fprintf(stderr, "[M3-AUDIT] GL error 0x%x after %s(0x%x, %d, 0x%x, %dx%d)\n",
                    err, fn, a0, a1, a2, a3, a4);
        }
    }
}

static ABI_SOFTFP void m3_audit_glTexImage2D(GLenum target, GLint level, GLint internalformat,
                                             GLsizei width, GLsizei height, GLint border,
                                             GLenum format, GLenum type, const void *pixels) {
    typedef void (*fn_t)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    fn_t fn = (fn_t)cached_host_gles_symbol("glTexImage2D");
    if (fn) fn(target, level, internalformat, width, height, border, format, type, pixels);
    __atomic_add_fetch(&g_audit_tex_img, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glTexImage2D", target, level, (GLenum)internalformat, width, height);
}

static ABI_SOFTFP void m3_audit_glCompressedTexImage2D(GLenum target, GLint level, GLenum internalformat,
                                                       GLsizei width, GLsizei height, GLint border,
                                                       GLsizei imageSize, const void *data) {
    typedef void (*fn_t)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
    fn_t fn = (fn_t)cached_host_gles_symbol("glCompressedTexImage2D");
    if (fn) fn(target, level, internalformat, width, height, border, imageSize, data);
    __atomic_add_fetch(&g_audit_comp_tex_img, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glCompressedTexImage2D", target, level, internalformat, width, height);
}

static ABI_SOFTFP void m3_audit_glCompressedTexSubImage2D(GLenum target, GLint level, GLint xoff, GLint yoff,
                                                          GLsizei width, GLsizei height, GLenum format,
                                                          GLsizei imageSize, const void *data) {
    typedef void (*fn_t)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLsizei, const void *);
    fn_t fn = (fn_t)cached_host_gles_symbol("glCompressedTexSubImage2D");
    if (fn) fn(target, level, xoff, yoff, width, height, format, imageSize, data);
    __atomic_add_fetch(&g_audit_comp_tex_sub, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glCompressedTexSubImage2D", target, level, format, width, height);
}

static ABI_SOFTFP void m3_audit_glTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat,
                                               GLsizei width, GLsizei height) {
    typedef void (*fn_t)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    fn_t fn = (fn_t)cached_host_gles_symbol("glTexStorage2D");
    if (fn) fn(target, levels, internalformat, width, height);
    __atomic_add_fetch(&g_audit_tex_storage, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glTexStorage2D", target, levels, internalformat, width, height);
}

static ABI_SOFTFP void m3_audit_glGenerateMipmap(GLenum target) {
    typedef void (*fn_t)(GLenum);
    fn_t fn = (fn_t)cached_host_gles_symbol("glGenerateMipmap");
    if (fn) fn(target);
    __atomic_add_fetch(&g_audit_gen_mip, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glGenerateMipmap", target, 0, 0, 0, 0);
}

static ABI_SOFTFP void m3_audit_glTexParameteri(GLenum target, GLenum pname, GLint param) {
    typedef void (*fn_t)(GLenum, GLenum, GLint);
    fn_t fn = (fn_t)cached_host_gles_symbol("glTexParameteri");
    if (fn) fn(target, pname, param);
    __atomic_add_fetch(&g_audit_tex_parami, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glTexParameteri", target, param, pname, 0, 0);
}

static ABI_SOFTFP void m3_audit_glCompileShader(GLuint shader) {
    typedef void (*comp_t)(GLuint);
    typedef void (*getiv_t)(GLuint, GLenum, GLint *);
    typedef void (*getlog_t)(GLuint, GLsizei, GLsizei *, GLchar *);
    comp_t fn = (comp_t)cached_host_gles_symbol("glCompileShader");
    if (fn) fn(shader);
    if (!g_gl_audit) return;
    getiv_t giv = (getiv_t)cached_host_gles_symbol("glGetShaderiv");
    getlog_t glog = (getlog_t)cached_host_gles_symbol("glGetShaderInfoLog");
    GLint ok = 1;
    if (giv) giv(shader, 0x8B81u /* GL_COMPILE_STATUS */, &ok);
    if (!ok) {
        __atomic_add_fetch(&g_audit_shader_fail, 1u, __ATOMIC_RELAXED);
        char buf[512] = "";
        if (glog) glog(shader, sizeof(buf) - 1, NULL, buf);
        fprintf(stderr, "[M3-AUDIT] glCompileShader(%u) FAILED: %s\n", shader, buf);
    }
}

static ABI_SOFTFP void m3_audit_glLinkProgram(GLuint prog) {
    typedef void (*lnk_t)(GLuint);
    typedef void (*getiv_t)(GLuint, GLenum, GLint *);
    typedef void (*getlog_t)(GLuint, GLsizei, GLsizei *, GLchar *);
    lnk_t fn = (lnk_t)cached_host_gles_symbol("glLinkProgram");
    if (fn) fn(prog);
    if (!g_gl_audit) return;
    getiv_t giv = (getiv_t)cached_host_gles_symbol("glGetProgramiv");
    getlog_t glog = (getlog_t)cached_host_gles_symbol("glGetProgramInfoLog");
    GLint ok = 1;
    if (giv) giv(prog, 0x8B82u /* GL_LINK_STATUS */, &ok);
    if (!ok) {
        __atomic_add_fetch(&g_audit_prog_fail, 1u, __ATOMIC_RELAXED);
        char buf[512] = "";
        if (glog) glog(prog, sizeof(buf) - 1, NULL, buf);
        fprintf(stderr, "[M3-AUDIT] glLinkProgram(%u) FAILED: %s\n", prog, buf);
    }
}

static ABI_SOFTFP void m3_audit_glProgramBinary(GLuint prog, GLenum binFmt, const void *bin, GLsizei len) {
    typedef void (*pbin_t)(GLuint, GLenum, const void *, GLsizei);
    pbin_t fn = (pbin_t)cached_host_gles_symbol("glProgramBinary");
    if (!fn) fn = (pbin_t)cached_host_gles_symbol("glProgramBinaryOES");
    if (fn) fn(prog, binFmt, bin, len);
    __atomic_add_fetch(&g_audit_prog_bin, 1u, __ATOMIC_RELAXED);
    audit_check_gl_err("glProgramBinary", prog, len, binFmt, 0, 0);
}

static const so_default_dynlib k_m3_audit_gl_overrides[] = {
    {"glTexImage2D",              (uintptr_t)m3_audit_glTexImage2D},
    {"glCompressedTexImage2D",    (uintptr_t)m3_audit_glCompressedTexImage2D},
    {"glCompressedTexSubImage2D", (uintptr_t)m3_audit_glCompressedTexSubImage2D},
    {"glTexStorage2D",            (uintptr_t)m3_audit_glTexStorage2D},
    {"glTexStorage2DEXT",         (uintptr_t)m3_audit_glTexStorage2D},
    {"glGenerateMipmap",          (uintptr_t)m3_audit_glGenerateMipmap},
    {"glTexParameteri",           (uintptr_t)m3_audit_glTexParameteri},
    {"glCompileShader",           (uintptr_t)m3_audit_glCompileShader},
    {"glLinkProgram",             (uintptr_t)m3_audit_glLinkProgram},
    {"glProgramBinary",           (uintptr_t)m3_audit_glProgramBinary},
    {"glProgramBinaryOES",        (uintptr_t)m3_audit_glProgramBinary},
};

uintptr_t m3_graphics_lookup_proc(const char *name) {
    if (!name || !*name) return 0;
    for (size_t i = 0; i < sizeof(k_m3_egl_table) / sizeof(k_m3_egl_table[0]); i++) {
        if (strcmp(k_m3_egl_table[i].symbol, name) == 0) {
            return k_m3_egl_table[i].func;
        }
    }
    if (g_gl_audit) {
        for (size_t i = 0; i < sizeof(k_m3_audit_gl_overrides) / sizeof(k_m3_audit_gl_overrides[0]); i++) {
            if (strcmp(k_m3_audit_gl_overrides[i].symbol, name) == 0) {
                return k_m3_audit_gl_overrides[i].func;
            }
        }
    }
    for (size_t i = 0; i < sizeof(k_m3_gl_overrides) / sizeof(k_m3_gl_overrides[0]); i++) {
        if (strcmp(k_m3_gl_overrides[i].symbol, name) == 0) {
            return k_m3_gl_overrides[i].func;
        }
    }
    if (strncmp(name, "gl", 2) == 0) {
        return cached_host_gles_symbol(name);
    }
    return 0;
}

const so_default_dynlib *m3_graphics_get_dynlib_entries(size_t *out_count) {
    if (out_count) *out_count = sizeof(k_m3_egl_table) / sizeof(k_m3_egl_table[0]);
    return k_m3_egl_table;
}

static const egl_backend_desc_t k_m3_graphics_backend = {
    "m3_graphics",
    m3_graphics_get_dynlib_entries,
    m3_graphics_lookup_proc,
    m3_graphics_reset_counters,
};

const egl_backend_desc_t *m3_graphics_get_backend(void) {
    return &k_m3_graphics_backend;
}

int m3_graphics_init(const m3_graphics_config_t *cfg) {
    if (g_initialized) {
        m3_graphics_shutdown();
    }
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.width = (cfg && cfg->width > 0) ? cfg->width : TALOS_DEFAULT_WIDTH;
    g_cfg.height = (cfg && cfg->height > 0) ? cfg->height : TALOS_DEFAULT_HEIGHT;
    g_cfg.gles_major = (cfg && cfg->gles_major >= 3) ? 3 : 2;
    g_cfg.vsync = cfg ? cfg->vsync : 1;
    g_cfg.fullscreen = cfg ? cfg->fullscreen : -1;
    g_cfg.backend = cfg ? cfg->backend : M3_BACKEND_AUTO;
    g_cfg.dump_frames_dir = (cfg && cfg->dump_frames_dir) ? cfg->dump_frames_dir : NULL;
    g_cfg.max_dump_frames = cfg ? cfg->max_dump_frames : 0;
    g_cfg.capture_last_rgba = cfg ? cfg->capture_last_rgba : 0;
    snprintf(g_window_title, sizeof(g_window_title), "%s",
             (cfg && cfg->window_title && cfg->window_title[0]) ? cfg->window_title : "Talos");
    g_cfg.window_title = g_window_title;

    if (getenv("TALOS_OFFSCREEN") && g_cfg.backend == M3_BACKEND_AUTO) {
        g_cfg.backend = M3_BACKEND_MESA_SURFACELESS;
    }
    g_gl_audit = (getenv("TALOS_GL_AUDIT") && atoi(getenv("TALOS_GL_AUDIT")) > 0) ? 1 : 0;
    g_audit_err_logs = 0;
    g_audit_tex_img = g_audit_comp_tex_img = g_audit_comp_tex_sub = 0;
    g_audit_tex_storage = g_audit_gen_mip = g_audit_tex_parami = 0;
    g_audit_shader_fail = g_audit_prog_fail = g_audit_gl_errors = g_audit_prog_bin = 0;

    if (g_cfg.dump_frames_dir && g_cfg.dump_frames_dir[0]) {
        abi_ensure_dir_recursive(g_cfg.dump_frames_dir);
        snprintf(g_dump_dir, sizeof(g_dump_dir), "%s", g_cfg.dump_frames_dir);
    } else {
        g_dump_dir[0] = '\0';
    }

    memset(g_surfaces, 0, sizeof(g_surfaces));
    memset(g_contexts, 0, sizeof(g_contexts));
    pthread_mutex_lock(&g_cache_mtx);
    g_proc_cache_count = 0;
    pthread_mutex_unlock(&g_cache_mtx);
    cursor_reset_state();
    cursor_destroy_resources(0);
    m3_graphics_reset_counters();

    if (g_cfg.backend == M3_BACKEND_HEADLESS_STUB) {
        fprintf(stderr, "[M3] HEADLESS_STUB is handled by M2, not M3\n");
        m3_graphics_shutdown();
        return -1;
    }
    int rc = -1;
    if (g_cfg.backend == M3_BACKEND_SDL2) {
        rc = init_sdl2_backend();
    } else if (g_cfg.backend == M3_BACKEND_MESA_SURFACELESS) {
        rc = init_mesa_surfaceless_backend();
    } else {
        rc = init_sdl2_backend();
        if (rc != 0) {
            fprintf(stderr, "[M3] Falling back from SDL2 to Mesa Surfaceless offscreen backend...\n");
            rc = init_mesa_surfaceless_backend();
        }
    }
    if (rc != 0) {
        m3_graphics_shutdown();
        return -1;
    }

    abi_dlsym_set_gles_resolver(m3_graphics_lookup_proc);
    g_initialized = 1;
    return 0;
}

void m3_graphics_shutdown(void) {
    if (g_gl_audit) {
        fprintf(stderr,
                "[M3-AUDIT] Summary: texImg=%u compImg=%u compSub=%u storage2D=%u genMip=%u paramI=%u progBin=%u shaderFail=%u progFail=%u glErrs=%u\n",
                g_audit_tex_img, g_audit_comp_tex_img, g_audit_comp_tex_sub,
                g_audit_tex_storage, g_audit_gen_mip, g_audit_tex_parami,
                g_audit_prog_bin, g_audit_shader_fail, g_audit_prog_fail, g_audit_gl_errors);
    }
    abi_dlsym_set_gles_resolver(NULL);

    if (g_active_backend == M3_BACKEND_MESA_SURFACELESS && g_mesa_dpy != M3_EGL_NO_DISPLAY) {
        if (g_mesa_ctx != M3_EGL_NO_CONTEXT) {
            if (p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, g_mesa_ctx)) {
                drain_deferred_fbos();
                cursor_destroy_resources(1);
                if (g_default_fbo) {
                    destroy_fbo_backing(g_default_fbo, g_default_color_rbo, g_default_depth_rbo);
                }
                for (size_t i = 0; i < M3_MAX_SURFACES; i++) {
                    if (g_surfaces[i].in_use && g_surfaces[i].is_pbuffer &&
                        g_surfaces[i].fbo && g_surfaces[i].fbo != g_default_fbo) {
                        destroy_fbo_backing(g_surfaces[i].fbo, g_surfaces[i].color_rbo, g_surfaces[i].depth_rbo);
                    }
                }
                p_eglMakeCurrent(g_mesa_dpy, M3_EGL_NO_SURFACE, M3_EGL_NO_SURFACE, M3_EGL_NO_CONTEXT);
            }
            p_eglDestroyContext(g_mesa_dpy, g_mesa_ctx);
        }
        p_eglTerminate(g_mesa_dpy);
    }
    g_default_fbo = 0;
    g_default_color_rbo = 0;
    g_default_depth_rbo = 0;
    g_mesa_ctx = M3_EGL_NO_CONTEXT;
    g_mesa_cfg = NULL;
    g_mesa_dpy = M3_EGL_NO_DISPLAY;

    if (g_sdl_ctx) {
        if (g_sdl_win && SDL_GL_MakeCurrent(g_sdl_win, g_sdl_ctx) == 0) {
            drain_deferred_fbos();
            cursor_destroy_resources(1);
            for (size_t i = 0; i < M3_MAX_SURFACES; i++) {
                if (g_surfaces[i].in_use && g_surfaces[i].is_pbuffer && g_surfaces[i].fbo) {
                    destroy_fbo_backing(g_surfaces[i].fbo, g_surfaces[i].color_rbo, g_surfaces[i].depth_rbo);
                }
            }
        }
        SDL_GL_MakeCurrent(g_sdl_win, NULL);
        SDL_GL_DeleteContext(g_sdl_ctx);
        g_sdl_ctx = NULL;
    }
    if (g_sdl_win) {
        SDL_DestroyWindow(g_sdl_win);
        g_sdl_win = NULL;
    }
    if (g_sdl_video_owned) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        g_sdl_video_owned = 0;
    }
    if (g_host_egl_dl) { dlclose(g_host_egl_dl); g_host_egl_dl = NULL; }
    if (g_host_gles_dl) { dlclose(g_host_gles_dl); g_host_gles_dl = NULL; }

    p_eglGetProcAddress = NULL;
    p_eglGetPlatformDisplayEXT = NULL;
    p_eglGetDisplay = NULL;
    p_eglInitialize = NULL;
    p_eglTerminate = NULL;
    p_eglBindAPI = NULL;
    p_eglChooseConfig = NULL;
    p_eglCreateContext = NULL;
    p_eglDestroyContext = NULL;
    p_eglMakeCurrent = NULL;
    p_eglQueryString = NULL;
    p_eglGetError = NULL;

    p_glGetString = NULL;
    p_glGetStringi = NULL;
    p_glGetIntegerv = NULL;
    p_glGenFramebuffers = NULL;
    p_glDeleteFramebuffers = NULL;
    p_glBindFramebuffer = NULL;
    p_glGenRenderbuffers = NULL;
    p_glDeleteRenderbuffers = NULL;
    p_glBindRenderbuffer = NULL;
    p_glRenderbufferStorage = NULL;
    p_glFramebufferRenderbuffer = NULL;
    p_glCheckFramebufferStatus = NULL;
    p_glViewport = NULL;
    p_glFinish = NULL;
    p_glPixelStorei = NULL;
    p_glReadPixels = NULL;
    p_glDiscardFramebufferEXT = NULL;
    p_glInvalidateFramebuffer = NULL;
    p_glClear = NULL;
    p_glDrawArrays = NULL;
    p_glDrawElements = NULL;
    p_glClearColor = NULL;
    p_glBlendColor = NULL;
    p_glClearDepthf = NULL;
    p_glLineWidth = NULL;
    p_glDepthRangef = NULL;
    p_glPolygonOffset = NULL;
    p_glSampleCoverage = NULL;
    p_glTexParameterf = NULL;
    p_glSamplerParameterf = NULL;
    p_glUniform1f = NULL;
    p_glUniform2f = NULL;
    p_glUniform3f = NULL;
    p_glUniform4f = NULL;
    p_glVertexAttrib1f = NULL;
    p_glVertexAttrib2f = NULL;
    p_glVertexAttrib3f = NULL;
    p_glVertexAttrib4f = NULL;
    p_glClearBufferfi = NULL;
    p_glProgramUniform1f = NULL;
    p_glProgramUniform2f = NULL;
    p_glProgramUniform3f = NULL;
    p_glProgramUniform4f = NULL;
    p_glMinSampleShading = NULL;
    p_glPolygonOffsetClampEXT = NULL;
    p_glProgramUniform1fEXT = NULL;
    p_glProgramUniform2fEXT = NULL;
    p_glProgramUniform3fEXT = NULL;
    p_glProgramUniform4fEXT = NULL;
    p_glMinSampleShadingOES = NULL;
    p_glPrimitiveBoundingBox = NULL;
    p_glPrimitiveBoundingBoxEXT = NULL;
    p_glPrimitiveBoundingBoxOES = NULL;

    pthread_mutex_lock(&g_frame_mtx);
    free(g_last_rgba);
    g_last_rgba = NULL;
    g_last_rgba_cap = 0;
    g_last_rgba_w = 0;
    g_last_rgba_h = 0;
    pthread_mutex_unlock(&g_frame_mtx);

    pthread_mutex_lock(&g_m3_mtx);
    memset(g_surfaces, 0, sizeof(g_surfaces));
    memset(g_contexts, 0, sizeof(g_contexts));
    g_deferred_fbo_count = 0;
    pthread_mutex_unlock(&g_m3_mtx);
    pthread_mutex_lock(&g_cache_mtx);
    g_proc_cache_count = 0;
    pthread_mutex_unlock(&g_cache_mtx);
    g_dump_dir[0] = '\0';
    /* Fallback for an already-destroyed/failed context: clears fields only, makes no GL calls. */
    cursor_destroy_resources(0);
    cursor_reset_state();
    g_active_backend = M3_BACKEND_AUTO;
    g_initialized = 0;
}

m3_backend_t m3_graphics_get_active_backend(void) {
    return g_active_backend;
}

const char *m3_graphics_get_backend_name(void) {
    switch (g_active_backend) {
        case M3_BACKEND_SDL2:             return "SDL2_OPENGL_ES";
        case M3_BACKEND_MESA_SURFACELESS: return "MESA_SURFACELESS_FBO";
        case M3_BACKEND_HEADLESS_STUB:    return "HEADLESS_STUB";
        default:                          return "NONE";
    }
}

const char *m3_graphics_get_renderer_string(void) {
    return g_renderer_str;
}

const char *m3_graphics_get_version_string(void) {
    return g_cfg.gles_major < 3 ? g_es2_version_str : g_host_version_str;
}

uint32_t m3_graphics_get_swap_count(void) {
    return __atomic_load_n(&g_swap_count, __ATOMIC_RELAXED);
}

uint32_t m3_graphics_get_draw_count(void) {
    return __atomic_load_n(&g_draw_count, __ATOMIC_RELAXED);
}

void m3_graphics_reset_counters(void) {
    __atomic_store_n(&g_swap_count, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_draw_count, 0u, __ATOMIC_RELAXED);
}

void m3_graphics_poll_events(int *out_quit_requested) {
    if (g_active_backend != M3_BACKEND_SDL2) return;
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (ev.type == SDL_QUIT) {
            if (out_quit_requested) *out_quit_requested = 1;
        }
    }
}

int m3_graphics_read_last_frame_rgba(void *out_rgba, size_t buf_bytes, int *out_w, int *out_h) {
    if (!out_rgba) return -1;
    pthread_mutex_lock(&g_frame_mtx);
    if (!g_last_rgba || g_last_rgba_w <= 0 || g_last_rgba_h <= 0) {
        pthread_mutex_unlock(&g_frame_mtx);
        return -1;
    }
    size_t need = (size_t)g_last_rgba_w * (size_t)g_last_rgba_h * 4u;
    if (buf_bytes < need) {
        pthread_mutex_unlock(&g_frame_mtx);
        return -1;
    }
    memcpy(out_rgba, g_last_rgba, need);
    if (out_w) *out_w = g_last_rgba_w;
    if (out_h) *out_h = g_last_rgba_h;
    pthread_mutex_unlock(&g_frame_mtx);
    return 0;
}
