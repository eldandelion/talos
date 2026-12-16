#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"
#include "loader/talos_defaults.h"
#include "graphics/egl_common.h"

#include <pthread.h>
#include <stdint.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * Headless EGL 1.4 + ABI_SOFTFP GLESv2 shim for Milestone 2
 * Keeps full TLS context/surface state, supports 1x1 pbuffer/extension probes,
 * reports sane ES 2.0 caps, and avoids X11/Wayland/libMali dependencies.
 * Replaced in Milestone 3 by KMSDRM SDL2 + libMali GBM forwarding.
 * -------------------------------------------------------------------------- */

typedef unsigned int   GLenum;
typedef unsigned char  GLboolean;
typedef unsigned int   GLbitfield;
typedef signed char    GLbyte;
typedef short          GLshort;
typedef int            GLint;
typedef int            GLsizei;
typedef unsigned char  GLubyte;
typedef unsigned short GLushort;
typedef unsigned int   GLuint;
typedef float          GLfloat;
typedef float          GLclampf;
typedef intptr_t       GLintptr;
typedef intptr_t       GLsizeiptr;
typedef char           GLchar;
typedef uint64_t       GLuint64;
typedef void          *GLsync;

#define EGL_FALSE      0u
#define EGL_TRUE       1u
#define EGL_SUCCESS    0x3000
#define EGL_BAD_SURFACE 0x300D

#define EGL_BUFFER_SIZE        0x3020
#define EGL_ALPHA_SIZE         0x3021
#define EGL_BLUE_SIZE          0x3022
#define EGL_GREEN_SIZE         0x3023
#define EGL_RED_SIZE           0x3024
#define EGL_DEPTH_SIZE         0x3025
#define EGL_STENCIL_SIZE       0x3026
#define EGL_CONFIG_ID          0x3028
#define EGL_NATIVE_VISUAL_ID   0x302E
#define EGL_SAMPLES            0x3031
#define EGL_SAMPLE_BUFFERS     0x3032
#define EGL_SURFACE_TYPE       0x3033
#define EGL_NONE               TALOS_EGL_NONE
#define EGL_RENDERABLE_TYPE    0x3040
#define EGL_HEIGHT             0x3056
#define EGL_WIDTH              0x3057
#define EGL_VERSION            0x3054
#define EGL_EXTENSIONS         0x3055
#define EGL_CLIENT_APIS        0x308D
#define EGL_VENDOR             0x3053
#define EGL_READ               0x305A
#define EGL_WINDOW_BIT         0x0004
#define EGL_PBUFFER_BIT        0x0001
#define EGL_OPENGL_ES2_BIT     0x0004

#define GL_NO_ERROR                      0x0000
#define GL_TRUE                          1
#define GL_FALSE                         0
#define GL_VENDOR                        0x1F00
#define GL_RENDERER                      0x1F01
#define GL_VERSION                       0x1F02
#define GL_EXTENSIONS                    0x1F03
#define GL_SHADING_LANGUAGE_VERSION      0x8B8C
#define GL_MAX_TEXTURE_SIZE              0x0D33
#define GL_MAX_CUBE_MAP_TEXTURE_SIZE     0x851C
#define GL_MAX_RENDERBUFFER_SIZE         0x84E8
#define GL_MAX_VIEWPORT_DIMS             0x0D3A
#define GL_MAX_VERTEX_ATTRIBS            0x8869
#define GL_MAX_VERTEX_UNIFORM_VECTORS    0x8DFB
#define GL_MAX_VARYING_VECTORS           0x8DFC
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#define GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS   0x8B4C
#define GL_MAX_TEXTURE_IMAGE_UNITS       0x8872
#define GL_MAX_FRAGMENT_UNIFORM_VECTORS  0x8DFD
#define GL_VIEWPORT                      0x0BA2
#define GL_SCISSOR_BOX                   0x0C10
#define GL_RED_BITS                      0x0D52
#define GL_GREEN_BITS                    0x0D53
#define GL_BLUE_BITS                     0x0D54
#define GL_ALPHA_BITS                    0x0D55
#define GL_DEPTH_BITS                    0x0D56
#define GL_STENCIL_BITS                  0x0D57
#define GL_SUBPIXEL_BITS                 0x0D50
#define GL_NUM_COMPRESSED_TEXTURE_FORMATS 0x86A2
#define GL_COMPRESSED_TEXTURE_FORMATS    0x86A3
#define GL_NUM_SHADER_BINARY_FORMATS     0x8DF9
#define GL_NUM_PROGRAM_BINARY_FORMATS    0x87FE
#define GL_NUM_EXTENSIONS                0x821D
#define GL_MAJOR_VERSION                 0x821B
#define GL_MINOR_VERSION                 0x821C
#define GL_FRAMEBUFFER_BINDING           0x8CA6
#define GL_RENDERBUFFER_BINDING          0x8CA7
#define GL_ARRAY_BUFFER_BINDING          0x8894
#define GL_ELEMENT_ARRAY_BUFFER_BINDING  0x8895
#define GL_TEXTURE_BINDING_2D            0x8069
#define GL_TEXTURE_BINDING_CUBE_MAP      0x8514
#define GL_CURRENT_PROGRAM               0x8B8D
#define GL_MAX_SAMPLES                   0x8D57
#define GL_MAX_COLOR_ATTACHMENTS         0x8CDF
#define GL_MAX_DRAW_BUFFERS              0x8824
#define GL_FRAMEBUFFER_COMPLETE          0x8CD5
#define GL_COMPILE_STATUS                0x8B81
#define GL_LINK_STATUS                   0x8B82
#define GL_VALIDATE_STATUS               0x8B83
#define GL_INFO_LOG_LENGTH               0x8B84
#define GL_SHADER_SOURCE_LENGTH          0x8B88
#define GL_ACTIVE_UNIFORM_MAX_LENGTH     0x8B87
#define GL_ACTIVE_ATTRIBUTE_MAX_LENGTH   0x8B8A
#define GL_SHADER_TYPE                   0x8B4F
#define GL_VERTEX_SHADER                 0x8B31
#define GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT 0x8A34
#define GL_ALREADY_SIGNALED              0x911A

#define MAX_HEADLESS_SURFACES 32
typedef struct {
    int width;
    int height;
    int in_use;
} m2_surface_t;

static m2_surface_t g_surfaces[MAX_HEADLESS_SURFACES];
static pthread_mutex_t g_egl_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_next_res_id = 1;
static volatile uint32_t g_swap_count = 0;
static volatile uint32_t g_draw_count = 0;

static __thread void *tls_cur_dpy = NULL;
static __thread void *tls_cur_draw = NULL;
static __thread void *tls_cur_read = NULL;
static __thread void *tls_cur_ctx = NULL;
static __thread GLint tls_egl_err = EGL_SUCCESS;

static __thread GLint  tls_viewport[4] = {0, 0, TALOS_DEFAULT_WIDTH, TALOS_DEFAULT_HEIGHT};
static __thread GLint  tls_scissor[4] = {0, 0, TALOS_DEFAULT_WIDTH, TALOS_DEFAULT_HEIGHT};
static __thread GLuint tls_cur_prog = 0;
static __thread GLuint tls_cur_fbo = 0;
static __thread GLuint tls_cur_rbo = 0;
static __thread GLuint tls_cur_vbo = 0;
static __thread GLuint tls_cur_ebo = 0;
static __thread GLuint tls_cur_tex2d = 0;
static __thread GLuint tls_cur_texcube = 0;

#define MAX_SHADERS 4096
static GLenum g_shader_types[MAX_SHADERS];

static GLuint alloc_id(void) {
    GLuint id = __sync_fetch_and_add(&g_next_res_id, 1u);
    return id ? id : __sync_fetch_and_add(&g_next_res_id, 1u);
}

static void *alloc_surface(int w, int h) {
    pthread_mutex_lock(&g_egl_mtx);
    for (int i = 0; i < MAX_HEADLESS_SURFACES; i++) {
        if (!g_surfaces[i].in_use) {
            g_surfaces[i].in_use = 1;
            g_surfaces[i].width = w > 0 ? w : 1;
            g_surfaces[i].height = h > 0 ? h : 1;
            pthread_mutex_unlock(&g_egl_mtx);
            return (void *)(uintptr_t)(i + 1);
        }
    }
    pthread_mutex_unlock(&g_egl_mtx);
    return (void *)(uintptr_t)1;
}

static m2_surface_t *lookup_surface(void *surf) {
    uintptr_t idx = (uintptr_t)surf;
    if (idx == 0 || idx > MAX_HEADLESS_SURFACES) {
        return NULL;
    }
    return &g_surfaces[idx - 1];
}

/* ---------------- EGL 1.4 ---------------- */

static ABI_SOFTFP GLint m2_eglGetError(void) { return tls_egl_err; }

static ABI_SOFTFP void *m2_eglGetDisplay(void *display_id) {
    (void)display_id;
    tls_egl_err = EGL_SUCCESS;
    return (void *)(uintptr_t)1;
}

static ABI_SOFTFP unsigned int m2_eglInitialize(void *dpy, GLint *major, GLint *minor) {
    (void)dpy;
    if (major) *major = 1;
    if (minor) *minor = 4;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP unsigned int m2_eglTerminate(void *dpy) {
    (void)dpy;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP const char *m2_eglQueryString(void *dpy, GLint name) {
    (void)dpy;
    tls_egl_err = EGL_SUCCESS;
    switch (name) {
        case EGL_VENDOR:      return "ARM";
        case EGL_VERSION:     return "1.4 Headless M2";
        case EGL_CLIENT_APIS: return "OpenGL_ES";
        case EGL_EXTENSIONS:  return "EGL_KHR_image_base EGL_KHR_gl_texture_2D_image";
        default:              return "";
    }
}

static ABI_SOFTFP unsigned int m2_eglChooseConfig(void *dpy, const GLint *attr, void **configs,
                                                  GLint sz, GLint *num) {
    (void)dpy; (void)attr;
    if (configs && sz > 0) {
        configs[0] = (void *)(uintptr_t)1;
    }
    if (num) *num = 1;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP unsigned int m2_eglGetConfigAttrib(void *dpy, void *cfg, GLint attr, GLint *val) {
    (void)dpy; (void)cfg;
    if (val) {
        switch (attr) {
            case EGL_BUFFER_SIZE:      *val = 32; break;
            case EGL_RED_SIZE:
            case EGL_GREEN_SIZE:
            case EGL_BLUE_SIZE:
            case EGL_ALPHA_SIZE:       *val = 8; break;
            case EGL_DEPTH_SIZE:       *val = 24; break;
            case EGL_STENCIL_SIZE:     *val = 8; break;
            case EGL_CONFIG_ID:        *val = 1; break;
            case EGL_NATIVE_VISUAL_ID: *val = 1; break;
            case EGL_SAMPLES:
            case EGL_SAMPLE_BUFFERS:   *val = 0; break;
            case EGL_SURFACE_TYPE:     *val = EGL_WINDOW_BIT | EGL_PBUFFER_BIT; break;
            case EGL_RENDERABLE_TYPE:  *val = EGL_OPENGL_ES2_BIT; break;
            default:                   *val = 0; break;
        }
    }
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP void *m2_eglCreateWindowSurface(void *dpy, void *cfg, void *win, const GLint *attr) {
    (void)dpy; (void)cfg; (void)win; (void)attr;
    tls_egl_err = EGL_SUCCESS;
    return alloc_surface(TALOS_DEFAULT_WIDTH, TALOS_DEFAULT_HEIGHT);
}

static ABI_SOFTFP void *m2_eglCreatePbufferSurface(void *dpy, void *cfg, const GLint *attr) {
    (void)dpy; (void)cfg;
    int w = 1, h = 1;
    if (attr) {
        for (size_t i = 0; i < TALOS_MAX_EGL_ATTRS && attr[i] != EGL_NONE; i += 2) {
            if (attr[i] == EGL_WIDTH) w = attr[i + 1];
            else if (attr[i] == EGL_HEIGHT) h = attr[i + 1];
        }
    }
    tls_egl_err = EGL_SUCCESS;
    return alloc_surface(w, h);
}

static ABI_SOFTFP unsigned int m2_eglDestroySurface(void *dpy, void *surf) {
    (void)dpy;
    pthread_mutex_lock(&g_egl_mtx);
    m2_surface_t *s = lookup_surface(surf);
    if (s) s->in_use = 0;
    pthread_mutex_unlock(&g_egl_mtx);
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP unsigned int m2_eglQuerySurface(void *dpy, void *surf, GLint attr, GLint *val) {
    (void)dpy;
    pthread_mutex_lock(&g_egl_mtx);
    m2_surface_t *s = lookup_surface(surf);
    if (!s || !s->in_use) {
        pthread_mutex_unlock(&g_egl_mtx);
        tls_egl_err = EGL_BAD_SURFACE;
        return EGL_FALSE;
    }
    int w = s->width;
    int h = s->height;
    pthread_mutex_unlock(&g_egl_mtx);
    if (val) {
        if (attr == EGL_WIDTH) *val = w;
        else if (attr == EGL_HEIGHT) *val = h;
        else *val = 0;
    }
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP void *m2_eglCreateContext(void *dpy, void *cfg, void *share, const GLint *attr) {
    (void)dpy; (void)cfg; (void)share; (void)attr;
    tls_egl_err = EGL_SUCCESS;
    return (void *)(uintptr_t)alloc_id();
}

static ABI_SOFTFP unsigned int m2_eglDestroyContext(void *dpy, void *ctx) {
    (void)dpy; (void)ctx;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP unsigned int m2_eglMakeCurrent(void *dpy, void *draw, void *read, void *ctx) {
    tls_cur_dpy = dpy;
    tls_cur_draw = draw;
    tls_cur_read = read;
    tls_cur_ctx = ctx;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP void *m2_eglGetCurrentContext(void) { return tls_cur_ctx; }

static ABI_SOFTFP void *m2_eglGetCurrentSurface(GLint readdraw) {
    return (readdraw == EGL_READ) ? tls_cur_read : tls_cur_draw;
}

static ABI_SOFTFP unsigned int m2_eglSwapBuffers(void *dpy, void *surf) {
    (void)dpy; (void)surf;
    __sync_fetch_and_add(&g_swap_count, 1u);
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP unsigned int m2_eglSwapInterval(void *dpy, GLint interval) {
    (void)dpy; (void)interval;
    tls_egl_err = EGL_SUCCESS;
    return EGL_TRUE;
}

static ABI_SOFTFP void *m2_eglGetProcAddress(const char *procname) {
    return (void *)egl_gles_m2_lookup(procname);
}

/* ---------------- Headless ABI_SOFTFP GLESv2 ---------------- */

static ABI_SOFTFP GLenum m2_glGetError(void) { return GL_NO_ERROR; }

static ABI_SOFTFP const GLubyte *m2_glGetString(GLenum name) {
    switch (name) {
        case GL_VENDOR:
            return (const GLubyte *)"ARM";
        case GL_RENDERER:
            return (const GLubyte *)"Mali-G31 (Headless M2)";
        case GL_VERSION:
            return (const GLubyte *)"OpenGL ES 2.0 (Headless M2)";
        case GL_SHADING_LANGUAGE_VERSION:
            return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
        case GL_EXTENSIONS:
            return (const GLubyte *)
                "GL_OES_compressed_ETC1_RGB8_texture "
                "GL_OES_depth24 "
                "GL_OES_depth_texture "
                "GL_OES_packed_depth_stencil "
                "GL_OES_rgb8_rgba8 "
                "GL_OES_standard_derivatives "
                "GL_OES_vertex_array_object "
                "GL_EXT_discard_framebuffer "
                "GL_EXT_texture_format_BGRA8888";
        default:
            return (const GLubyte *)"";
    }
}

static ABI_SOFTFP const GLubyte *m2_glGetStringi(GLenum name, GLuint index) {
    (void)name; (void)index;
    return (const GLubyte *)"";
}

static ABI_SOFTFP void m2_glGetIntegerv(GLenum pname, GLint *data) {
    if (!data) return;
    switch (pname) {
        case GL_MAX_TEXTURE_SIZE:
        case GL_MAX_CUBE_MAP_TEXTURE_SIZE:
        case GL_MAX_RENDERBUFFER_SIZE:           *data = 4096; break;
        case GL_MAX_VIEWPORT_DIMS:               data[0] = 4096; data[1] = 4096; break;
        case GL_MAX_VERTEX_ATTRIBS:              *data = 16; break;
        case GL_MAX_VERTEX_UNIFORM_VECTORS:
        case GL_MAX_FRAGMENT_UNIFORM_VECTORS:    *data = 256; break;
        case GL_MAX_VARYING_VECTORS:             *data = 15; break;
        case GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS:
        case GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS:
        case GL_MAX_TEXTURE_IMAGE_UNITS:         *data = 16; break;
        case GL_VIEWPORT:
            data[0] = tls_viewport[0]; data[1] = tls_viewport[1];
            data[2] = tls_viewport[2]; data[3] = tls_viewport[3];
            break;
        case GL_SCISSOR_BOX:
            data[0] = tls_scissor[0]; data[1] = tls_scissor[1];
            data[2] = tls_scissor[2]; data[3] = tls_scissor[3];
            break;
        case GL_RED_BITS:
        case GL_GREEN_BITS:
        case GL_BLUE_BITS:
        case GL_ALPHA_BITS:
        case GL_STENCIL_BITS:                    *data = 8; break;
        case GL_DEPTH_BITS:                      *data = 24; break;
        case GL_SUBPIXEL_BITS:                   *data = 4; break;
        case GL_NUM_COMPRESSED_TEXTURE_FORMATS:  *data = 1; break;
        case GL_COMPRESSED_TEXTURE_FORMATS:      *data = 0x8D64; break; /* ETC1_RGB8_OES */
        case GL_NUM_SHADER_BINARY_FORMATS:
        case GL_NUM_PROGRAM_BINARY_FORMATS:
        case GL_NUM_EXTENSIONS:
        case GL_MAX_SAMPLES:                     *data = 0; break;
        case GL_MAX_COLOR_ATTACHMENTS:
        case GL_MAX_DRAW_BUFFERS:                *data = 1; break;
        case GL_MAJOR_VERSION:                   *data = 2; break;
        case GL_MINOR_VERSION:                   *data = 0; break;
        case GL_FRAMEBUFFER_BINDING:             *data = (GLint)tls_cur_fbo; break;
        case GL_RENDERBUFFER_BINDING:            *data = (GLint)tls_cur_rbo; break;
        case GL_ARRAY_BUFFER_BINDING:            *data = (GLint)tls_cur_vbo; break;
        case GL_ELEMENT_ARRAY_BUFFER_BINDING:    *data = (GLint)tls_cur_ebo; break;
        case GL_TEXTURE_BINDING_2D:              *data = (GLint)tls_cur_tex2d; break;
        case GL_TEXTURE_BINDING_CUBE_MAP:        *data = (GLint)tls_cur_texcube; break;
        case GL_CURRENT_PROGRAM:                 *data = (GLint)tls_cur_prog; break;
        case GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT: *data = 256; break;
        default:                                 *data = 0; break;
    }
}

static ABI_SOFTFP void m2_glGetIntegeri_v(GLenum target, GLuint index, GLint *data) {
    (void)index;
    m2_glGetIntegerv(target, data);
}

static ABI_SOFTFP void m2_glGetInternalformativ(GLenum target, GLenum fmt, GLenum pname,
                                                GLsizei bufSize, GLint *params) {
    (void)target; (void)fmt; (void)pname;
    if (params && bufSize > 0) *params = 0;
}

static ABI_SOFTFP void m2_glGetActiveUniformBlockName(GLuint program, GLuint uniformBlockIndex,
                                                      GLsizei bufSize, GLsizei *length,
                                                      GLchar *uniformBlockName) {
    (void)program; (void)uniformBlockIndex;
    if (length) *length = 0;
    if (uniformBlockName && bufSize > 0) uniformBlockName[0] = '\0';
}

static ABI_SOFTFP void m2_glGetActiveUniformBlockiv(GLuint program, GLuint uniformBlockIndex,
                                                    GLenum pname, GLint *params) {
    (void)program; (void)uniformBlockIndex; (void)pname;
    if (params) *params = 0;
}

static ABI_SOFTFP void m2_glGetActiveUniformsiv(GLuint program, GLsizei uniformCount,
                                                const GLuint *uniformIndices, GLenum pname,
                                                GLint *params) {
    (void)program; (void)uniformIndices; (void)pname;
    if (params && uniformCount > 0) {
        memset(params, 0, (size_t)uniformCount * sizeof(GLint));
    }
}

static ABI_SOFTFP void m2_glGetObjectLabel(GLenum identifier, GLuint name, GLsizei bufSize,
                                           GLsizei *length, GLchar *label) {
    (void)identifier; (void)name;
    if (length) *length = 0;
    if (label && bufSize > 0) label[0] = '\0';
}

static ABI_SOFTFP void m2_glGetProgramInterfaceiv(GLuint program, GLenum programInterface,
                                                  GLenum pname, GLint *params) {
    (void)program; (void)programInterface; (void)pname;
    if (params) *params = 0;
}

static ABI_SOFTFP void m2_glGetProgramResourceName(GLuint program, GLenum programInterface,
                                                   GLuint index, GLsizei bufSize,
                                                   GLsizei *length, GLchar *name) {
    (void)program; (void)programInterface; (void)index;
    if (length) *length = 0;
    if (name && bufSize > 0) name[0] = '\0';
}

static ABI_SOFTFP void m2_glGetProgramResourceiv(GLuint program, GLenum programInterface,
                                                 GLuint index, GLsizei propCount,
                                                 const GLenum *props, GLsizei bufSize,
                                                 GLsizei *length, GLint *params) {
    (void)program; (void)programInterface; (void)index; (void)propCount; (void)props;
    if (length) *length = 0;
    if (params && bufSize > 0) *params = 0;
}

static ABI_SOFTFP void m2_glViewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    tls_viewport[0] = x; tls_viewport[1] = y; tls_viewport[2] = w; tls_viewport[3] = h;
}

static ABI_SOFTFP void m2_glScissor(GLint x, GLint y, GLsizei w, GLsizei h) {
    tls_scissor[0] = x; tls_scissor[1] = y; tls_scissor[2] = w; tls_scissor[3] = h;
}

static ABI_SOFTFP void gen_ids(GLsizei n, GLuint *ids) {
    if (!ids || n <= 0) return;
    for (GLsizei i = 0; i < n; i++) {
        ids[i] = alloc_id();
    }
}

static ABI_SOFTFP void m2_glGenBuffers(GLsizei n, GLuint *ids)       { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenFramebuffers(GLsizei n, GLuint *ids)  { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenRenderbuffers(GLsizei n, GLuint *ids) { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenTextures(GLsizei n, GLuint *ids)      { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenQueries(GLsizei n, GLuint *ids)       { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenSamplers(GLsizei n, GLuint *ids)      { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenTransformFeedbacks(GLsizei n, GLuint *ids) { gen_ids(n, ids); }
static ABI_SOFTFP void m2_glGenVertexArrays(GLsizei n, GLuint *ids)  { gen_ids(n, ids); }

static ABI_SOFTFP GLuint m2_glCreateProgram(void) { return alloc_id(); }
static ABI_SOFTFP GLuint m2_glCreateShader(GLenum type) {
    GLuint id = alloc_id();
    if (id < MAX_SHADERS) g_shader_types[id] = type;
    return id;
}

static ABI_SOFTFP void m2_glBindFramebuffer(GLenum target, GLuint fb) {
    (void)target; tls_cur_fbo = fb;
}
static ABI_SOFTFP void m2_glBindRenderbuffer(GLenum target, GLuint rb) {
    (void)target; tls_cur_rbo = rb;
}
static ABI_SOFTFP void m2_glBindBuffer(GLenum target, GLuint buf) {
    if (target == 0x8892) tls_cur_vbo = buf;
    else if (target == 0x8893) tls_cur_ebo = buf;
}
static ABI_SOFTFP void m2_glBindTexture(GLenum target, GLuint tex) {
    if (target == 0x0DE1) tls_cur_tex2d = tex;
    else if (target == 0x8513) tls_cur_texcube = tex;
}
static ABI_SOFTFP void m2_glUseProgram(GLuint prog) { tls_cur_prog = prog; }

static ABI_SOFTFP GLenum m2_glCheckFramebufferStatus(GLenum target) {
    (void)target;
    return GL_FRAMEBUFFER_COMPLETE;
}

static ABI_SOFTFP void m2_glGetShaderiv(GLuint shader, GLenum pname, GLint *params) {
    if (!params) return;
    switch (pname) {
        case GL_COMPILE_STATUS:       *params = GL_TRUE; break;
        case GL_INFO_LOG_LENGTH:
        case GL_SHADER_SOURCE_LENGTH: *params = 1; break;
        case GL_SHADER_TYPE:
            *params = (shader < MAX_SHADERS && g_shader_types[shader])
                          ? (GLint)g_shader_types[shader] : GL_VERTEX_SHADER;
            break;
        default:                      *params = 0; break;
    }
}

static ABI_SOFTFP void m2_glGetProgramiv(GLuint prog, GLenum pname, GLint *params) {
    (void)prog;
    if (!params) return;
    switch (pname) {
        case GL_LINK_STATUS:
        case GL_VALIDATE_STATUS:            *params = GL_TRUE; break;
        case GL_INFO_LOG_LENGTH:
        case GL_ACTIVE_UNIFORM_MAX_LENGTH:
        case GL_ACTIVE_ATTRIBUTE_MAX_LENGTH:*params = 1; break;
        default:                            *params = 0; break;
    }
}

static ABI_SOFTFP void m2_glGetInfoLog_stub(GLuint obj, GLsizei maxLen, GLsizei *len, GLchar *log) {
    (void)obj;
    if (len) *len = 0;
    if (log && maxLen > 0) log[0] = '\0';
}

static ABI_SOFTFP void m2_glGetShaderPrecisionFormat(GLenum stype, GLenum ptype,
                                                     GLint *range, GLint *precision) {
    (void)stype; (void)ptype;
    if (range) { range[0] = 127; range[1] = 127; }
    if (precision) *precision = 23;
}

static ABI_SOFTFP GLint m2_glGetUniformLocation(GLuint prog, const GLchar *name) {
    (void)prog; (void)name;
    return 0;
}

static ABI_SOFTFP GLint m2_glGetAttribLocation(GLuint prog, const GLchar *name) {
    (void)prog;
    if (!name) return 0;
    /* Deterministic attribute index from name hash (0..7) avoids collisions. */
    uint32_t h = 0;
    for (const char *p = name; *p; p++) h = h * 31u + (uint8_t)*p;
    return (GLint)(h & 7u);
}

static ABI_SOFTFP void m2_glGetActive_stub(GLuint prog, GLuint idx, GLsizei bufSz,
                                           GLsizei *len, GLint *sz, GLenum *type, GLchar *name) {
    (void)prog; (void)idx;
    if (len) *len = 0;
    if (sz) *sz = 1;
    if (type) *type = 0x8B52; /* GL_FLOAT_VEC4 */
    if (name && bufSz > 0) name[0] = '\0';
}

static ABI_SOFTFP void m2_glGetProgramBinary(GLuint p, GLsizei bsz, GLsizei *len, GLenum *bfmt, void *bin) {
    (void)p; (void)bsz; (void)bin;
    if (len) *len = 0;
    if (bfmt) *bfmt = 0;
}

static ABI_SOFTFP void m2_glGetQueryObjectuiv(GLuint q, GLenum pname, GLuint *params) {
    (void)q; (void)pname;
    if (params) *params = 0;
}

static ABI_SOFTFP void m2_glGetQueryObjectui64v(GLuint q, GLenum pname, GLuint64 *params) {
    (void)q; (void)pname;
    if (params) *params = 0;
}

static ABI_SOFTFP GLuint m2_glGetUniformBlockIndex(GLuint p, const GLchar *name) {
    (void)p; (void)name;
    return 0;
}

static ABI_SOFTFP GLboolean m2_glIsTrue(GLuint id) { return id != 0 ? GL_TRUE : GL_FALSE; }
static ABI_SOFTFP GLboolean m2_glIsEnabled(GLenum cap) { (void)cap; return GL_FALSE; }

static ABI_SOFTFP void m2_glClear(GLbitfield mask) {
    (void)mask;
    __sync_fetch_and_add(&g_draw_count, 1u);
}
static ABI_SOFTFP void m2_glDrawArrays(GLenum mode, GLint first, GLsizei count) {
    (void)mode; (void)first; (void)count;
    __sync_fetch_and_add(&g_draw_count, 1u);
}
static ABI_SOFTFP void m2_glDrawElements(GLenum mode, GLsizei count, GLenum type, const void *idx) {
    (void)mode; (void)count; (void)type; (void)idx;
    __sync_fetch_and_add(&g_draw_count, 1u);
}
static ABI_SOFTFP void m2_glDrawCountBump(void) {
    __sync_fetch_and_add(&g_draw_count, 1u);
}

static ABI_SOFTFP void m2_glGetBooleanv(GLenum pname, GLboolean *data) {
    GLint tmp[4] = {0, 0, 0, 0};
    m2_glGetIntegerv(pname, tmp);
    if (data) *data = tmp[0] ? GL_TRUE : GL_FALSE;
}
static ABI_SOFTFP void m2_glGetFloatv(GLenum pname, GLfloat *data) {
    GLint tmp[4] = {0, 0, 0, 0};
    m2_glGetIntegerv(pname, tmp);
    if (data) {
        if (pname == GL_VIEWPORT || pname == GL_SCISSOR_BOX) {
            for (int i = 0; i < 4; i++) data[i] = (GLfloat)tmp[i];
        } else if (pname == GL_MAX_VIEWPORT_DIMS) {
            data[0] = (GLfloat)tmp[0]; data[1] = (GLfloat)tmp[1];
        } else {
            data[0] = (GLfloat)tmp[0];
        }
    }
}
static ABI_SOFTFP void m2_glDepthRangef(GLclampf n, GLclampf f) { (void)n; (void)f; }
static ABI_SOFTFP void m2_glLineWidth(GLfloat w) { (void)w; }
static ABI_SOFTFP void m2_glClearColor(GLclampf r, GLclampf g, GLclampf b, GLclampf a) {
    (void)r; (void)g; (void)b; (void)a;
}
static ABI_SOFTFP void m2_glClearDepthf(GLclampf d) { (void)d; }
static ABI_SOFTFP void m2_glPolygonOffset(GLfloat f, GLfloat u) { (void)f; (void)u; }
static ABI_SOFTFP void m2_glTexParameterf(GLenum t, GLenum p, GLfloat v) { (void)t; (void)p; (void)v; }
static ABI_SOFTFP void m2_glVertexAttrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    (void)i; (void)x; (void)y; (void)z; (void)w;
}

static ABI_SOFTFP void m2_glGetVertexAttribfv(GLuint idx, GLenum pname, GLfloat *params) {
    (void)idx; (void)pname;
    if (params) { params[0] = 0.0f; }
}
static ABI_SOFTFP void m2_glGetVertexAttribiv(GLuint idx, GLenum pname, GLint *params) {
    (void)idx; (void)pname;
    if (params) *params = 0;
}
static ABI_SOFTFP void m2_glGetVertexAttribPointerv(GLuint idx, GLenum pname, void **pointer) {
    (void)idx; (void)pname;
    if (pointer) *pointer = NULL;
}
static ABI_SOFTFP void m2_glGetTexParameteriv(GLenum target, GLenum pname, GLint *params) {
    (void)target; (void)pname;
    if (params) *params = 0;
}
static ABI_SOFTFP void m2_glGetFramebufferAttachmentParameteriv(GLenum t, GLenum a, GLenum p, GLint *v) {
    (void)t; (void)a; (void)p;
    if (v) *v = 0;
}
static ABI_SOFTFP void m2_glGetUniformiv(GLuint p, GLint loc, GLint *params) {
    (void)p; (void)loc;
    if (params) *params = 0;
}
static ABI_SOFTFP void m2_glReadPixels(GLint x, GLint y, GLsizei w, GLsizei h,
                                       GLenum fmt, GLenum type, void *data) {
    (void)x; (void)y; (void)fmt; (void)type;
    if (data && w > 0 && h > 0) {
        size_t sz = (size_t)w * (size_t)h * 4u;
        if (sz <= 16u * 1024u * 1024u) {
            memset(data, 0, sz);
        }
    }
}
static ABI_SOFTFP void *m2_glMapBuffer(GLenum target, GLbitfield access) {
    (void)target; (void)access;
    return NULL;
}
static ABI_SOFTFP void *m2_glMapBufferRange(GLenum t, GLintptr o, GLsizeiptr l, GLbitfield a) {
    (void)t; (void)o; (void)l; (void)a;
    return NULL;
}
static ABI_SOFTFP GLboolean m2_glUnmapBuffer(GLenum target) { (void)target; return GL_TRUE; }
static ABI_SOFTFP GLsync m2_glFenceSync(GLenum cond, GLbitfield flags) {
    (void)cond; (void)flags;
    return (GLsync)(uintptr_t)alloc_id();
}
static ABI_SOFTFP GLenum m2_glClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout) {
    (void)sync; (void)flags; (void)timeout;
    return GL_ALREADY_SIGNALED;
}

static ABI_SOFTFP void m2_glUniform1f(GLint loc, GLfloat v) { (void)loc; (void)v; }
static ABI_SOFTFP void m2_glUniform2f(GLint loc, GLfloat v0, GLfloat v1) {
    (void)loc; (void)v0; (void)v1;
}
static ABI_SOFTFP void m2_glUniform3f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2) {
    (void)loc; (void)v0; (void)v1; (void)v2;
}
static ABI_SOFTFP void m2_glUniform4f(GLint loc, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3) {
    (void)loc; (void)v0; (void)v1; (void)v2; (void)v3;
}
static ABI_SOFTFP void m2_glNoop(void) {}

static const so_default_dynlib k_egl_gles_m2[] = {
    /* EGL 1.4 */
    {"eglChooseConfig",                        (uintptr_t)m2_eglChooseConfig},
    {"eglCreateContext",                       (uintptr_t)m2_eglCreateContext},
    {"eglCreatePbufferSurface",                (uintptr_t)m2_eglCreatePbufferSurface},
    {"eglCreateWindowSurface",                 (uintptr_t)m2_eglCreateWindowSurface},
    {"eglDestroyContext",                      (uintptr_t)m2_eglDestroyContext},
    {"eglDestroySurface",                      (uintptr_t)m2_eglDestroySurface},
    {"eglGetConfigAttrib",                     (uintptr_t)m2_eglGetConfigAttrib},
    {"eglGetCurrentContext",                   (uintptr_t)m2_eglGetCurrentContext},
    {"eglGetCurrentSurface",                   (uintptr_t)m2_eglGetCurrentSurface},
    {"eglGetDisplay",                          (uintptr_t)m2_eglGetDisplay},
    {"eglGetError",                            (uintptr_t)m2_eglGetError},
    {"eglGetProcAddress",                      (uintptr_t)m2_eglGetProcAddress},
    {"eglInitialize",                          (uintptr_t)m2_eglInitialize},
    {"eglMakeCurrent",                         (uintptr_t)m2_eglMakeCurrent},
    {"eglQueryString",                         (uintptr_t)m2_eglQueryString},
    {"eglQuerySurface",                        (uintptr_t)m2_eglQuerySurface},
    {"eglSwapBuffers",                         (uintptr_t)m2_eglSwapBuffers},
    {"eglSwapInterval",                        (uintptr_t)m2_eglSwapInterval},
    {"eglTerminate",                           (uintptr_t)m2_eglTerminate},

    /* GLES 2.0 + Unity ApiGLES probed symbols */
    {"glActiveTexture",                        (uintptr_t)m2_glNoop},
    {"glAttachShader",                         (uintptr_t)m2_glNoop},
    {"glBeginQuery",                           (uintptr_t)m2_glNoop},
    {"glBeginQueryEXT",                        (uintptr_t)m2_glNoop},
    {"glBeginTransformFeedback",               (uintptr_t)m2_glNoop},
    {"glBindAttribLocation",                   (uintptr_t)m2_glNoop},
    {"glBindBuffer",                           (uintptr_t)m2_glBindBuffer},
    {"glBindBufferBase",                       (uintptr_t)m2_glNoop},
    {"glBindFramebuffer",                      (uintptr_t)m2_glBindFramebuffer},
    {"glBindImageTexture",                     (uintptr_t)m2_glNoop},
    {"glBindRenderbuffer",                     (uintptr_t)m2_glBindRenderbuffer},
    {"glBindSampler",                          (uintptr_t)m2_glNoop},
    {"glBindTexture",                          (uintptr_t)m2_glBindTexture},
    {"glBindTransformFeedback",                (uintptr_t)m2_glNoop},
    {"glBindVertexArray",                      (uintptr_t)m2_glNoop},
    {"glBindVertexArrayOES",                   (uintptr_t)m2_glNoop},
    {"glBlendBarrierKHR",                      (uintptr_t)m2_glNoop},
    {"glBlendBarrierNV",                       (uintptr_t)m2_glNoop},
    {"glBlendEquation",                        (uintptr_t)m2_glNoop},
    {"glBlendEquationSeparate",                (uintptr_t)m2_glNoop},
    {"glBlendFunc",                            (uintptr_t)m2_glNoop},
    {"glBlendFuncSeparate",                    (uintptr_t)m2_glNoop},
    {"glBlitFramebuffer",                      (uintptr_t)m2_glNoop},
    {"glBlitFramebufferNV",                    (uintptr_t)m2_glNoop},
    {"glBufferData",                           (uintptr_t)m2_glNoop},
    {"glBufferStorage",                        (uintptr_t)m2_glNoop},
    {"glBufferStorageEXT",                     (uintptr_t)m2_glNoop},
    {"glBufferSubData",                        (uintptr_t)m2_glNoop},
    {"glCheckFramebufferStatus",               (uintptr_t)m2_glCheckFramebufferStatus},
    {"glClear",                                (uintptr_t)m2_glClear},
    {"glClearColor",                           (uintptr_t)m2_glClearColor},
    {"glClearDepthf",                          (uintptr_t)m2_glClearDepthf},
    {"glClearStencil",                         (uintptr_t)m2_glNoop},
    {"glClientWaitSync",                       (uintptr_t)m2_glClientWaitSync},
    {"glColorMask",                            (uintptr_t)m2_glNoop},
    {"glCompileShader",                        (uintptr_t)m2_glNoop},
    {"glCompressedTexImage2D",                 (uintptr_t)m2_glNoop},
    {"glCompressedTexSubImage2D",              (uintptr_t)m2_glNoop},
    {"glCopyBufferSubData",                    (uintptr_t)m2_glNoop},
    {"glCopyTexImage2D",                       (uintptr_t)m2_glNoop},
    {"glCopyTexSubImage2D",                    (uintptr_t)m2_glNoop},
    {"glCreateProgram",                        (uintptr_t)m2_glCreateProgram},
    {"glCreateShader",                         (uintptr_t)m2_glCreateShader},
    {"glCullFace",                             (uintptr_t)m2_glNoop},
    {"glDebugMessageCallback",                 (uintptr_t)m2_glNoop},
    {"glDebugMessageCallbackARB",              (uintptr_t)m2_glNoop},
    {"glDebugMessageCallbackKHR",              (uintptr_t)m2_glNoop},
    {"glDebugMessageControl",                  (uintptr_t)m2_glNoop},
    {"glDebugMessageControlARB",               (uintptr_t)m2_glNoop},
    {"glDebugMessageControlKHR",               (uintptr_t)m2_glNoop},
    {"glDebugMessageInsert",                   (uintptr_t)m2_glNoop},
    {"glDebugMessageInsertARB",                (uintptr_t)m2_glNoop},
    {"glDebugMessageInsertKHR",                (uintptr_t)m2_glNoop},
    {"glDeleteBuffers",                        (uintptr_t)m2_glNoop},
    {"glDeleteFramebuffers",                   (uintptr_t)m2_glNoop},
    {"glDeleteProgram",                        (uintptr_t)m2_glNoop},
    {"glDeleteQueries",                        (uintptr_t)m2_glNoop},
    {"glDeleteQueriesEXT",                     (uintptr_t)m2_glNoop},
    {"glDeleteRenderbuffers",                  (uintptr_t)m2_glNoop},
    {"glDeleteSamplers",                       (uintptr_t)m2_glNoop},
    {"glDeleteShader",                         (uintptr_t)m2_glNoop},
    {"glDeleteSync",                           (uintptr_t)m2_glNoop},
    {"glDeleteTextures",                       (uintptr_t)m2_glNoop},
    {"glDeleteTransformFeedbacks",             (uintptr_t)m2_glNoop},
    {"glDepthRangef",                          (uintptr_t)m2_glDepthRangef},
    {"glDeleteVertexArrays",                   (uintptr_t)m2_glNoop},
    {"glDeleteVertexArraysOES",                (uintptr_t)m2_glNoop},
    {"glDepthFunc",                            (uintptr_t)m2_glNoop},
    {"glDepthMask",                            (uintptr_t)m2_glNoop},
    {"glDisable",                              (uintptr_t)m2_glNoop},
    {"glDisableVertexAttribArray",             (uintptr_t)m2_glNoop},
    {"glDiscardFramebufferEXT",                (uintptr_t)m2_glNoop},
    {"glDispatchCompute",                      (uintptr_t)m2_glNoop},
    {"glDrawArrays",                           (uintptr_t)m2_glDrawArrays},
    {"glDrawArraysIndirect",                   (uintptr_t)m2_glDrawCountBump},
    {"glDrawArraysInstanced",                  (uintptr_t)m2_glDrawCountBump},
    {"glDrawBuffers",                          (uintptr_t)m2_glNoop},
    {"glDrawBuffersEXT",                       (uintptr_t)m2_glNoop},
    {"glDrawBuffersNV",                        (uintptr_t)m2_glNoop},
    {"glDrawElements",                         (uintptr_t)m2_glDrawElements},
    {"glDrawElementsBaseVertexEXT",            (uintptr_t)m2_glDrawCountBump},
    {"glDrawElementsBaseVertexOES",            (uintptr_t)m2_glDrawCountBump},
    {"glDrawElementsInstanced",                (uintptr_t)m2_glDrawCountBump},
    {"glDrawElementsInstancedBaseVertexEXT",   (uintptr_t)m2_glDrawCountBump},
    {"glDrawElementsInstancedBaseVertexOES",   (uintptr_t)m2_glDrawCountBump},
    {"glEnable",                               (uintptr_t)m2_glNoop},
    {"glEnableVertexAttribArray",              (uintptr_t)m2_glNoop},
    {"glEndQuery",                             (uintptr_t)m2_glNoop},
    {"glEndQueryEXT",                          (uintptr_t)m2_glNoop},
    {"glEndTransformFeedback",                 (uintptr_t)m2_glNoop},
    {"glFenceSync",                            (uintptr_t)m2_glFenceSync},
    {"glFinish",                               (uintptr_t)m2_glNoop},
    {"glFlush",                                (uintptr_t)m2_glNoop},
    {"glFlushMappedBufferRange",               (uintptr_t)m2_glNoop},
    {"glFlushMappedBufferRangeEXT",            (uintptr_t)m2_glNoop},
    {"glFramebufferRenderbuffer",              (uintptr_t)m2_glNoop},
    {"glFramebufferTexture2D",                 (uintptr_t)m2_glNoop},
    {"glFramebufferTexture2DMultisampleEXT",   (uintptr_t)m2_glNoop},
    {"glFramebufferTexture2DMultisampleIMG",   (uintptr_t)m2_glNoop},
    {"glFrontFace",                            (uintptr_t)m2_glNoop},
    {"glGenBuffers",                           (uintptr_t)m2_glGenBuffers},
    {"glGenFramebuffers",                      (uintptr_t)m2_glGenFramebuffers},
    {"glGenQueries",                           (uintptr_t)m2_glGenQueries},
    {"glGenQueriesEXT",                        (uintptr_t)m2_glGenQueries},
    {"glGenRenderbuffers",                     (uintptr_t)m2_glGenRenderbuffers},
    {"glGenSamplers",                          (uintptr_t)m2_glGenSamplers},
    {"glGenTextures",                          (uintptr_t)m2_glGenTextures},
    {"glGenTransformFeedbacks",                (uintptr_t)m2_glGenTransformFeedbacks},
    {"glGenVertexArrays",                      (uintptr_t)m2_glGenVertexArrays},
    {"glGenVertexArraysOES",                   (uintptr_t)m2_glGenVertexArrays},
    {"glGenerateMipmap",                       (uintptr_t)m2_glNoop},
    {"glGetActiveAttrib",                      (uintptr_t)m2_glGetActive_stub},
    {"glGetActiveUniform",                     (uintptr_t)m2_glGetActive_stub},
    {"glGetActiveUniformBlockName",            (uintptr_t)m2_glGetActiveUniformBlockName},
    {"glGetActiveUniformBlockiv",              (uintptr_t)m2_glGetActiveUniformBlockiv},
    {"glGetActiveUniformsiv",                  (uintptr_t)m2_glGetActiveUniformsiv},
    {"glGetAttribLocation",                    (uintptr_t)m2_glGetAttribLocation},
    {"glGetBooleanv",                          (uintptr_t)m2_glGetBooleanv},
    {"glGetError",                             (uintptr_t)m2_glGetError},
    {"glGetFloatv",                            (uintptr_t)m2_glGetFloatv},
    {"glGetFramebufferAttachmentParameteriv",  (uintptr_t)m2_glGetFramebufferAttachmentParameteriv},
    {"glGetIntegeri_v",                        (uintptr_t)m2_glGetIntegeri_v},
    {"glGetIntegerv",                          (uintptr_t)m2_glGetIntegerv},
    {"glGetInternalformativ",                  (uintptr_t)m2_glGetInternalformativ},
    {"glGetObjectLabel",                       (uintptr_t)m2_glGetObjectLabel},
    {"glGetObjectLabelEXT",                    (uintptr_t)m2_glGetObjectLabel},
    {"glGetObjectLabelKHR",                    (uintptr_t)m2_glGetObjectLabel},
    {"glGetProgramBinary",                     (uintptr_t)m2_glGetProgramBinary},
    {"glGetProgramBinaryOES",                  (uintptr_t)m2_glGetProgramBinary},
    {"glGetProgramInfoLog",                    (uintptr_t)m2_glGetInfoLog_stub},
    {"glGetProgramInterfaceiv",                (uintptr_t)m2_glGetProgramInterfaceiv},
    {"glGetProgramResourceName",               (uintptr_t)m2_glGetProgramResourceName},
    {"glGetProgramResourceiv",                 (uintptr_t)m2_glGetProgramResourceiv},
    {"glGetProgramiv",                         (uintptr_t)m2_glGetProgramiv},
    {"glGetQueryObjectui64vEXT",               (uintptr_t)m2_glGetQueryObjectui64v},
    {"glGetQueryObjectui64vNV",                (uintptr_t)m2_glGetQueryObjectui64v},
    {"glGetQueryObjectuiv",                    (uintptr_t)m2_glGetQueryObjectuiv},
    {"glGetQueryObjectuivEXT",                 (uintptr_t)m2_glGetQueryObjectuiv},
    {"glGetShaderInfoLog",                     (uintptr_t)m2_glGetInfoLog_stub},
    {"glGetShaderPrecisionFormat",             (uintptr_t)m2_glGetShaderPrecisionFormat},
    {"glGetShaderSource",                      (uintptr_t)m2_glGetInfoLog_stub},
    {"glGetShaderiv",                          (uintptr_t)m2_glGetShaderiv},
    {"glGetString",                            (uintptr_t)m2_glGetString},
    {"glGetStringi",                           (uintptr_t)m2_glGetStringi},
    {"glGetTexParameteriv",                    (uintptr_t)m2_glGetTexParameteriv},
    {"glGetUniformBlockIndex",                 (uintptr_t)m2_glGetUniformBlockIndex},
    {"glGetUniformLocation",                   (uintptr_t)m2_glGetUniformLocation},
    {"glGetUniformiv",                         (uintptr_t)m2_glGetUniformiv},
    {"glGetVertexAttribPointerv",              (uintptr_t)m2_glGetVertexAttribPointerv},
    {"glGetVertexAttribfv",                    (uintptr_t)m2_glGetVertexAttribfv},
    {"glGetVertexAttribiv",                    (uintptr_t)m2_glGetVertexAttribiv},
    {"glHint",                                 (uintptr_t)m2_glNoop},
    {"glInvalidateFramebuffer",                (uintptr_t)m2_glNoop},
    {"glIsEnabled",                            (uintptr_t)m2_glIsEnabled},
    {"glIsVertexArray",                        (uintptr_t)m2_glIsTrue},
    {"glLineWidth",                            (uintptr_t)m2_glLineWidth},
    {"glLabelObjectEXT",                       (uintptr_t)m2_glNoop},
    {"glLinkProgram",                          (uintptr_t)m2_glNoop},
    {"glMapBufferOES",                         (uintptr_t)m2_glMapBuffer},
    {"glMapBufferRange",                       (uintptr_t)m2_glMapBufferRange},
    {"glMapBufferRangeEXT",                    (uintptr_t)m2_glMapBufferRange},
    {"glMemoryBarrier",                        (uintptr_t)m2_glNoop},
    {"glObjectLabel",                          (uintptr_t)m2_glNoop},
    {"glObjectLabelKHR",                       (uintptr_t)m2_glNoop},
    {"glPatchParameterfv",                     (uintptr_t)m2_glNoop},
    {"glPatchParameterfvEXT",                  (uintptr_t)m2_glNoop},
    {"glPatchParameterfvOES",                  (uintptr_t)m2_glNoop},
    {"glPatchParameteri",                      (uintptr_t)m2_glNoop},
    {"glPatchParameteriEXT",                   (uintptr_t)m2_glNoop},
    {"glPatchParameteriOES",                   (uintptr_t)m2_glNoop},
    {"glPixelStorei",                          (uintptr_t)m2_glNoop},
    {"glPolygonOffset",                        (uintptr_t)m2_glPolygonOffset},
    {"glPopDebugGroup",                        (uintptr_t)m2_glNoop},
    {"glPopDebugGroupKHR",                     (uintptr_t)m2_glNoop},
    {"glPopGroupMarkerEXT",                    (uintptr_t)m2_glNoop},
    {"glProgramBinary",                        (uintptr_t)m2_glNoop},
    {"glProgramBinaryOES",                     (uintptr_t)m2_glNoop},
    {"glProgramParameteri",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform1fv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform1iv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform1uiv",                   (uintptr_t)m2_glNoop},
    {"glProgramUniform2fv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform2iv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform2uiv",                   (uintptr_t)m2_glNoop},
    {"glProgramUniform3fv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform3iv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform3uiv",                   (uintptr_t)m2_glNoop},
    {"glProgramUniform4fv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform4iv",                    (uintptr_t)m2_glNoop},
    {"glProgramUniform4uiv",                   (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix2fv",              (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix2x3fv",            (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix2x4fv",            (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix3fv",              (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix3x2fv",            (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix3x4fv",            (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix4fv",              (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix4x2fv",            (uintptr_t)m2_glNoop},
    {"glProgramUniformMatrix4x3fv",            (uintptr_t)m2_glNoop},
    {"glPushDebugGroup",                       (uintptr_t)m2_glNoop},
    {"glPushDebugGroupKHR",                    (uintptr_t)m2_glNoop},
    {"glPushGroupMarkerEXT",                   (uintptr_t)m2_glNoop},
    {"glQueryCounterEXT",                      (uintptr_t)m2_glNoop},
    {"glQueryCounterNV",                       (uintptr_t)m2_glNoop},
    {"glReadBuffer",                           (uintptr_t)m2_glNoop},
    {"glReadBufferNV",                         (uintptr_t)m2_glNoop},
    {"glReadPixels",                           (uintptr_t)m2_glReadPixels},
    {"glRenderbufferStorage",                  (uintptr_t)m2_glNoop},
    {"glRenderbufferStorageMultisample",       (uintptr_t)m2_glNoop},
    {"glRenderbufferStorageMultisampleAPPLE",  (uintptr_t)m2_glNoop},
    {"glRenderbufferStorageMultisampleEXT",    (uintptr_t)m2_glNoop},
    {"glRenderbufferStorageMultisampleIMG",    (uintptr_t)m2_glNoop},
    {"glRenderbufferStorageMultisampleNV",     (uintptr_t)m2_glNoop},
    {"glResolveMultisampleFramebufferAPPLE",   (uintptr_t)m2_glNoop},
    {"glSamplerParameteri",                    (uintptr_t)m2_glNoop},
    {"glScissor",                              (uintptr_t)m2_glScissor},
    {"glShaderSource",                         (uintptr_t)m2_glNoop},
    {"glStencilFunc",                          (uintptr_t)m2_glNoop},
    {"glStencilFuncSeparate",                  (uintptr_t)m2_glNoop},
    {"glStencilMask",                          (uintptr_t)m2_glNoop},
    {"glStencilOp",                            (uintptr_t)m2_glNoop},
    {"glStencilOpSeparate",                    (uintptr_t)m2_glNoop},
    {"glTexImage2D",                           (uintptr_t)m2_glNoop},
    {"glTexImage3D",                           (uintptr_t)m2_glNoop},
    {"glTexImage3DOES",                        (uintptr_t)m2_glNoop},
    {"glTexPageCommitmentARB",                 (uintptr_t)m2_glNoop},
    {"glTexPageCommitmentEXT",                 (uintptr_t)m2_glNoop},
    {"glTexParameterf",                        (uintptr_t)m2_glTexParameterf},
    {"glTexParameteri",                        (uintptr_t)m2_glNoop},
    {"glTexParameteriv",                       (uintptr_t)m2_glNoop},
    {"glTexStorage2D",                         (uintptr_t)m2_glNoop},
    {"glTexStorage2DEXT",                      (uintptr_t)m2_glNoop},
    {"glTexStorage2DMultisample",              (uintptr_t)m2_glNoop},
    {"glTexStorage3D",                         (uintptr_t)m2_glNoop},
    {"glTexStorage3DEXT",                      (uintptr_t)m2_glNoop},
    {"glTexSubImage2D",                        (uintptr_t)m2_glNoop},
    {"glTexSubImage3D",                        (uintptr_t)m2_glNoop},
    {"glTexSubImage3DOES",                     (uintptr_t)m2_glNoop},
    {"glTransformFeedbackVaryings",            (uintptr_t)m2_glNoop},
    {"glUniform1f",                            (uintptr_t)m2_glUniform1f},
    {"glUniform1fv",                           (uintptr_t)m2_glNoop},
    {"glUniform1i",                            (uintptr_t)m2_glNoop},
    {"glUniform1iv",                           (uintptr_t)m2_glNoop},
    {"glUniform2f",                            (uintptr_t)m2_glUniform2f},
    {"glUniform2fv",                           (uintptr_t)m2_glNoop},
    {"glUniform2iv",                           (uintptr_t)m2_glNoop},
    {"glUniform3f",                            (uintptr_t)m2_glUniform3f},
    {"glUniform3fv",                           (uintptr_t)m2_glNoop},
    {"glUniform3iv",                           (uintptr_t)m2_glNoop},
    {"glUniform4f",                            (uintptr_t)m2_glUniform4f},
    {"glUniform4fv",                           (uintptr_t)m2_glNoop},
    {"glUniform4iv",                           (uintptr_t)m2_glNoop},
    {"glUniformBlockBinding",                  (uintptr_t)m2_glNoop},
    {"glUniformMatrix2fv",                     (uintptr_t)m2_glNoop},
    {"glUniformMatrix3fv",                     (uintptr_t)m2_glNoop},
    {"glUniformMatrix4fv",                     (uintptr_t)m2_glNoop},
    {"glUnmapBuffer",                          (uintptr_t)m2_glUnmapBuffer},
    {"glUnmapBufferEXT",                       (uintptr_t)m2_glUnmapBuffer},
    {"glUnmapBufferOES",                       (uintptr_t)m2_glUnmapBuffer},
    {"glUseProgram",                           (uintptr_t)m2_glUseProgram},
    {"glValidateProgram",                      (uintptr_t)m2_glNoop},
    {"glVertexAttrib4f",                       (uintptr_t)m2_glVertexAttrib4f},
    {"glVertexAttribIPointer",                 (uintptr_t)m2_glNoop},
    {"glVertexAttribPointer",                  (uintptr_t)m2_glNoop},
    {"glViewport",                             (uintptr_t)m2_glViewport},
};

const so_default_dynlib *egl_gles_m2_get_entries(size_t *out_count) {
    if (out_count) {
        *out_count = sizeof(k_egl_gles_m2) / sizeof(k_egl_gles_m2[0]);
    }
    return k_egl_gles_m2;
}

uintptr_t egl_gles_m2_lookup(const char *name) {
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(k_egl_gles_m2) / sizeof(k_egl_gles_m2[0]); i++) {
        if (strcmp(k_egl_gles_m2[i].symbol, name) == 0) {
            return k_egl_gles_m2[i].func;
        }
    }
    return 0;
}

uint32_t egl_m2_get_swap_count(void) {
    __sync_synchronize();
    return g_swap_count;
}

uint32_t gl_m2_get_draw_count(void) {
    __sync_synchronize();
    return g_draw_count;
}

void egl_gles_m2_reset_counters(void) {
    pthread_mutex_lock(&g_egl_mtx);
    memset(g_surfaces, 0, sizeof(g_surfaces));
    g_swap_count = 0;
    g_draw_count = 0;
    pthread_mutex_unlock(&g_egl_mtx);
    tls_cur_dpy = NULL;
    tls_cur_draw = NULL;
    tls_cur_read = NULL;
    tls_cur_ctx = NULL;
    tls_egl_err = EGL_SUCCESS;
}

static const egl_backend_desc_t k_egl_gles_m2_backend = {
    "egl_gles_m2",
    egl_gles_m2_get_entries,
    egl_gles_m2_lookup,
    egl_gles_m2_reset_counters,
};

const egl_backend_desc_t *egl_gles_m2_get_backend(void) {
    return &k_egl_gles_m2_backend;
}
