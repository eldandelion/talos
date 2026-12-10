#ifndef LOADER_M4_AUDIO_H
#define LOADER_M4_AUDIO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    M4_AUDIO_AUTO = 0,       /* Try live SDL2 audio (pulseaudio/alsa/sndio/dsp), fallback to dummy */
    M4_AUDIO_SDL2_LIVE = 1,  /* Require live SDL2 audio driver (fail if unavailable) */
    M4_AUDIO_SDL2_DUMMY = 2, /* Force SDL2 dummy audio driver (headless verification) */
    M4_AUDIO_DISABLED = 3    /* Disable OpenSL ES virtualization */
} m4_audio_backend_t;

typedef struct {
    m4_audio_backend_t backend;
    int                sample_rate_hz; /* Default 44100 */
    int                channels;       /* Default 2 (stereo) */
    int                buffer_frames;  /* Default 512 */
    int                muted;          /* 1 = output silence to SDL2 while preserving pipeline/metrics */
} m4_audio_config_t;

typedef struct {
    uint32_t enqueue_count;
    uint32_t callback_count;
    uint32_t underrun_count;
    uint64_t bytes_queued;
    uint64_t bytes_played;
    int      peak_abs_sample;
    int      sample_rate_hz;
    int      channels;
    int      play_state;
} m4_audio_stats_t;

/* Initialize M4 OpenSL ES -> SDL2 audio runtime and register abi_dlopen("libOpenSLES.so"). */
int  m4_audio_init(const m4_audio_config_t *cfg);
void m4_audio_shutdown(void);

int  m4_audio_is_initialized(void);
void m4_audio_set_muted(int muted);
int  m4_audio_is_muted(void);

const char *m4_audio_get_driver_name(void);
void        m4_audio_get_stats(m4_audio_stats_t *out_stats);
void        m4_audio_reset_stats(void);

/* Virtual libOpenSLES.so symbol lookup (functions and SL_IID_* data pointers). */
uintptr_t m4_audio_lookup_opensl(const char *symbol);

/* Read current & peak process RSS in KiB from /proc/self/status (0 on failure). */
void m4_read_process_memory_kb(uint64_t *out_vm_rss_kb, uint64_t *out_vm_hwm_kb);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M4_AUDIO_H */
