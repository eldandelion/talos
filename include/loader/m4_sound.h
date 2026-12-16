#ifndef LOADER_M4_SOUND_H
#define LOADER_M4_SOUND_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct m4_sound_stats {
    uint64_t mixed_frames;
    uint64_t bgm_position;
    uint64_t bgm_frames;
    uint64_t total_effect_plays;
    int bgm_loaded;
    int bgm_playing;
    int bgm_paused;
    int bgm_looping;
    int effect_cache_entries;
    int active_effects;
    int peak_abs_sample;
} m4_sound_stats_t;

/* Host-side OGG file mixer used by the Cocos2dxActivity audio hooks.
 * Opened/closed by m4_audio_init()/m4_audio_shutdown(); source paths are
 * supplied after init via m4_sound_set_sources(). */
void m4_sound_init(void);
void m4_sound_shutdown(void);
void m4_sound_set_sources(const char *assets_dir, const char *apk_path);
int  m4_sound_is_initialized(void);
void m4_sound_get_stats(m4_sound_stats_t *out_stats);

void  m4_sound_bgm_preload(const char *path);
void  m4_sound_bgm_play(const char *path, int loop);
void  m4_sound_bgm_stop(void);
void  m4_sound_bgm_pause(void);
void  m4_sound_bgm_resume(void);
void  m4_sound_bgm_rewind(void);
int   m4_sound_bgm_is_playing(void);
float m4_sound_bgm_get_volume(void);
void  m4_sound_bgm_set_volume(float volume);

void  m4_sound_effect_preload(const char *path);
void  m4_sound_effect_unload(const char *path);
int   m4_sound_effect_play(const char *path, int loop, float volume, float pitch);
void  m4_sound_effect_stop(int handle);
void  m4_sound_effect_pause(int handle);
void  m4_sound_effect_resume(int handle);
float m4_sound_effect_get_volume(void);
void  m4_sound_effect_set_volume(float volume);
void  m4_sound_effect_set_voice_volume(int handle, float volume);
void  m4_sound_effect_set_voice_rate(int handle, float rate);
void  m4_sound_effect_stop_all(void);
void  m4_sound_effect_pause_all(void);
void  m4_sound_effect_resume_all(void);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_M4_SOUND_H */
