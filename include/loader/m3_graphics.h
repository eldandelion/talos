#ifndef LOADER_M3_GRAPHICS_H
#define LOADER_M3_GRAPHICS_H

#include "loader/so_util.h"
#include "graphics/egl_common.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    M3_BACKEND_AUTO = 0,
    M3_BACKEND_SDL2 = 1,
    M3_BACKEND_MESA_SURFACELESS = 2,
    M3_BACKEND_HEADLESS_STUB = 3
} m3_backend_t;

typedef struct {
    int          width;           /* Default 480 */
    int          height;          /* Default 320 */
    int          gles_major;      /* Default 2 (2 = ES 2.0 compat; 3 = pass-through ES 3.x) */
    int          vsync;           /* 1 = swap interval 1 (default), 0 = swap immediately */
    int          fullscreen;      /* -1 = auto (fullscreen on kmsdrm), 0 = windowed, 1 = fullscreen */
    m3_backend_t backend;         /* M3_BACKEND_AUTO tries SDL2 OpenGL then Mesa Surfaceless */
    const char  *dump_frames_dir; /* Optional directory for frame_NNNNN.ppm captures */
    int          max_dump_frames; /* 0 = capture all swaps when dump_frames_dir != NULL */
    int          capture_last_rgba; /* 1 = keep latest swapped RGBA frame for readback checks */
    const char  *window_title;      /* Optional SDL window title (default "Talos") */
} m3_graphics_config_t;

/* Initialize M3 graphics runtime and backend context (unbound from creator thread). */
int  m3_graphics_init(const m3_graphics_config_t *cfg);
void m3_graphics_shutdown(void);

m3_backend_t m3_graphics_get_active_backend(void);
const char  *m3_graphics_get_backend_name(void);
const char  *m3_graphics_get_renderer_string(void);
const char  *m3_graphics_get_version_string(void);

/* Symbol table for the 19 EGL 1.4 entrypoints + core ABI_SOFTFP/virtual GLES overrides. */
const so_default_dynlib *m3_graphics_get_dynlib_entries(size_t *out_count);

/* Unified EGL/GLES proc resolver for eglGetProcAddress() and abi_dlsym(libGLESv2). */
uintptr_t m3_graphics_lookup_proc(const char *name);

/* EGL backend descriptor sharing the M1/M2/M3 table seam. */
const egl_backend_desc_t *m3_graphics_get_backend(void);

/* Diagnostics & live SDL2 event polling. */
uint32_t m3_graphics_get_swap_count(void);
uint32_t m3_graphics_get_draw_count(void);
void     m3_graphics_reset_counters(void);
void     m3_graphics_poll_events(int *out_quit_requested);

/* Copy top-down RGBA8888 pixels from the most recently swapped frame. Returns 0 on success. */
int m3_graphics_read_last_frame_rgba(void *out_rgba, size_t buf_bytes, int *out_w, int *out_h);

/* Virtual cursor overlay composited into the framebuffer immediately before
 * frame capture/present on each swap. norm_x/norm_y are normalized [0,1] with a
 * top-left origin (clamped to [0,1]; NaN falls back to 0.5). visible=0 draws
 * nothing (safe no-op before init / after shutdown); pressed=1 selects the
 * pressed color variant. The overlay draw is internal and never increments
 * m3_graphics_get_draw_count(). m3_graphics_init() and m3_graphics_shutdown()
 * reset the cursor to hidden. */
void m3_graphics_set_cursor(int visible, float norm_x, float norm_y, int pressed);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M3_GRAPHICS_H */
