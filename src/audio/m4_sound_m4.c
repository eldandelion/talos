/* m4_sound_m4.c - Host-side OGG file mixer for the M4 audio subsystem.
 *
 * Decodes Ogg Vorbis files (bundled stb_vorbis, included as a single
 * translation unit here) from an assets directory, an APK zip, or an
 * absolute host path, and mixes one looping/one-shot BGM stream plus a small
 * pool of SoundPool-like effect voices into an SDL2 audio device. Mirrors
 * the volume/rate clamping semantics of the Cocos2dxActivity Java hooks. */

#include "loader/m4_sound.h"
#include "loader/m4_audio.h"
#include "loader/talos_zip.h"

#include <SDL.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_vorbis.c"
#pragma GCC diagnostic pop

#define M4_SOUND_MAX_PATH 256
#define M4_SOUND_MAX_EFFECT_CACHE 16
#define M4_SOUND_MAX_EFFECT_VOICES 8
#define M4_SOUND_DEFAULT_VOLUME 0.5f
#define M4_SOUND_MAX_FRAMES (44100u * 300u)
#define M4_SOUND_MIN_RATE 0.501f
#define M4_SOUND_MAX_RATE 1.99f
#define M4_SOUND_MIX_CHUNK 512
#define M4_SOUND_MAX_FILE_BYTES (64u * 1024u * 1024u)
#define M4_SOUND_MAX_CHANNELS 8

typedef struct {
    int16_t *samples;
    uint32_t frames;
    uint32_t sample_rate;
} m4_sound_pcm_t;

typedef struct {
    int used;
    char path[M4_SOUND_MAX_PATH];
    m4_sound_pcm_t pcm;
} m4_sound_effect_slot_t;

typedef struct {
    char path[M4_SOUND_MAX_PATH];
    m4_sound_pcm_t pcm;
    int loaded, playing, paused, looping;
    double pos;
} m4_sound_bgm_t;

typedef struct {
    int active, handle, slot, loop, paused;
    double pos;
    float volume;
    float rate;
} m4_sound_voice_t;

static pthread_mutex_t g_sound_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_initialized = 0;
static SDL_AudioDeviceID g_dev = 0;
static int g_pump_started = 0;
static int g_pump_stop = 0;
static pthread_t g_pump_thread;
static int g_out_freq = 44100;
static char g_assets_dir[512];
static char g_apk_path[512];
static m4_sound_bgm_t g_bgm;
static m4_sound_effect_slot_t g_eff_cache[M4_SOUND_MAX_EFFECT_CACHE];
static m4_sound_voice_t g_voices[M4_SOUND_MAX_EFFECT_VOICES];
static int g_next_handle = 1;
static float g_bgm_volume = M4_SOUND_DEFAULT_VOLUME;
static float g_effects_volume = M4_SOUND_DEFAULT_VOLUME;
static m4_sound_stats_t g_stats;

static float clamp01(float v) {
    if (!(v > 0.0f)) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float clamp_rate(float v) {
    if (!(v >= M4_SOUND_MIN_RATE)) return M4_SOUND_MIN_RATE;
    if (v > M4_SOUND_MAX_RATE) return M4_SOUND_MAX_RATE;
    return v;
}

static void pcm_free(m4_sound_pcm_t *pcm) {
    if (!pcm) return;
    free(pcm->samples);
    pcm->samples = NULL;
    pcm->frames = 0;
    pcm->sample_rate = 0;
}

static int m4_sound_read_file(const char *path, uint8_t **out_buf, size_t *out_len,
                              size_t max_bytes) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    if (sz <= 0 || (size_t)sz > max_bytes) {
        fclose(f);
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return -1;
    }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = n;
    return 0;
}

static int has_dotdot_component(const char *rel) {
    const char *p = rel;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t len = slash ? (size_t)(slash - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.') return 1;
        if (!slash) break;
        p = slash + 1;
    }
    return 0;
}

/* Caller holds g_sound_mtx (reads g_assets_dir/g_apk_path directly). */
static int m4_sound_read_asset(const char *rel, uint8_t **out_buf, size_t *out_len) {
    if (!rel || !*rel || !out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;

    if (rel[0] == '/') {
        if (m4_sound_read_file(rel, out_buf, out_len, M4_SOUND_MAX_FILE_BYTES) == 0) return 0;
        fprintf(stderr, "[M4-SOUND] Warning: cannot load audio asset \"%s\"\n", rel);
        return -1;
    }
    if (has_dotdot_component(rel)) {
        fprintf(stderr, "[M4-SOUND] Warning: cannot load audio asset \"%s\"\n", rel);
        return -1;
    }

    if (g_assets_dir[0]) {
        char path[1024];
        int n = snprintf(path, sizeof(path), "%s/%s", g_assets_dir, rel);
        if (n > 0 && (size_t)n < sizeof(path)) {
            if (m4_sound_read_file(path, out_buf, out_len, M4_SOUND_MAX_FILE_BYTES) == 0) {
                return 0;
            }
        }
    }

    if (g_apk_path[0]) {
        char entry[600];
        int n = snprintf(entry, sizeof(entry), "assets/%s", rel);
        if (n > 0 && (size_t)n < sizeof(entry)) {
            talos_zip_t *zip = talos_zip_open(g_apk_path);
            if (zip) {
                const talos_zip_entry_t *e = talos_zip_find(zip, entry);
                uint8_t *buf = NULL;
                size_t len = 0;
                if (e && talos_zip_read_entry(zip, e, &buf, &len) == 0 && buf && len > 0 &&
                    len <= M4_SOUND_MAX_FILE_BYTES) {
                    *out_buf = buf;
                    *out_len = len;
                    talos_zip_close(zip);
                    return 0;
                }
                free(buf);
                talos_zip_close(zip);
            }
        }
    }

    fprintf(stderr, "[M4-SOUND] Warning: cannot load audio asset \"%s\"\n", rel);
    return -1;
}

static int m4_sound_decode_ogg(const uint8_t *data, size_t len, m4_sound_pcm_t *out) {
    if (!data || len == 0 || !out) return -1;
    int err = 0;
    stb_vorbis *v = stb_vorbis_open_memory(data, (int)len, &err, NULL);
    if (!v) {
        fprintf(stderr, "[M4-SOUND] Warning: OGG open failed (err=%d)\n", err);
        return -1;
    }
    stb_vorbis_info info = stb_vorbis_get_info(v);
    int ch = info.channels;
    if (ch < 1 || ch > M4_SOUND_MAX_CHANNELS || info.sample_rate <= 0) {
        fprintf(stderr, "[M4-SOUND] Warning: unsupported OGG stream (ch=%d rate=%u)\n",
                ch, (unsigned)info.sample_rate);
        stb_vorbis_close(v);
        return -1;
    }
    uint32_t frames = stb_vorbis_stream_length_in_samples(v);
    if (frames == 0 || frames > M4_SOUND_MAX_FRAMES) {
        fprintf(stderr, "[M4-SOUND] Warning: unsupported OGG length (%u frames)\n",
                (unsigned)frames);
        stb_vorbis_close(v);
        return -1;
    }
    int16_t *pcm = (int16_t *)malloc((size_t)frames * 2u * sizeof(int16_t));
    if (!pcm) {
        stb_vorbis_close(v);
        return -1;
    }

    int16_t chunk[M4_SOUND_MIX_CHUNK * 2 * M4_SOUND_MAX_CHANNELS];
    uint32_t total = 0;
    while (total < frames) {
        int want = (int)(frames - total);
        if (want > M4_SOUND_MIX_CHUNK * 2) want = M4_SOUND_MIX_CHUNK * 2;
        int n = stb_vorbis_get_samples_short_interleaved(v, ch, chunk, want * ch);
        if (n <= 0) break;
        for (int i = 0; i < n && total < frames; i++) {
            int16_t l = chunk[i * ch];
            int16_t r = (ch >= 2) ? chunk[i * ch + 1] : l;
            pcm[(size_t)total * 2u] = l;
            pcm[(size_t)total * 2u + 1u] = r;
            total++;
        }
    }
    stb_vorbis_close(v);
    if (total == 0) {
        free(pcm);
        fprintf(stderr, "[M4-SOUND] Warning: OGG decode produced no samples\n");
        return -1;
    }
    out->samples = pcm;
    out->frames = total;
    out->sample_rate = (uint32_t)info.sample_rate;
    return 0;
}

/* Caller holds g_sound_mtx. */
static int m4_sound_load_pcm_locked(const char *path, m4_sound_pcm_t *out) {
    uint8_t *buf = NULL;
    size_t len = 0;
    if (m4_sound_read_asset(path, &buf, &len) != 0) return -1;
    int rc = m4_sound_decode_ogg(buf, len, out);
    free(buf);
    return rc;
}

/* Caller holds g_sound_mtx. */
static int m4_sound_effect_find_or_load(const char *path, int load_if_missing) {
    if (!path || !*path) return -1;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_CACHE; i++) {
        if (g_eff_cache[i].used &&
            strncmp(g_eff_cache[i].path, path, M4_SOUND_MAX_PATH - 1) == 0) {
            return i;
        }
    }
    if (!load_if_missing) return -1;
    int slot = -1;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_CACHE; i++) {
        if (!g_eff_cache[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -1;
    m4_sound_pcm_t pcm;
    memset(&pcm, 0, sizeof(pcm));
    if (m4_sound_load_pcm_locked(path, &pcm) != 0) return -1;
    g_eff_cache[slot].used = 1;
    snprintf(g_eff_cache[slot].path, sizeof(g_eff_cache[slot].path), "%s", path);
    g_eff_cache[slot].pcm = pcm;
    return slot;
}

/* Caller holds g_sound_mtx. */
static void m4_sound_bgm_clear_locked(void) {
    pcm_free(&g_bgm.pcm);
    memset(&g_bgm, 0, sizeof(g_bgm));
}

/* Caller holds g_sound_mtx. */
static int m4_sound_bgm_load_locked(const char *path) {
    if (g_bgm.loaded && strncmp(g_bgm.path, path, M4_SOUND_MAX_PATH - 1) == 0) return 0;
    m4_sound_bgm_clear_locked();
    m4_sound_pcm_t pcm;
    memset(&pcm, 0, sizeof(pcm));
    if (m4_sound_load_pcm_locked(path, &pcm) != 0) {
        g_bgm.loaded = 0;
        g_bgm.playing = 0;
        return -1;
    }
    snprintf(g_bgm.path, sizeof(g_bgm.path), "%s", path);
    g_bgm.pcm = pcm;
    g_bgm.loaded = 1;
    return 0;
}

/* SDL audio callback thread. Holds g_sound_mtx for the whole mix (lock
 * order: g_sound_mtx -> g_audio_mtx via m4_audio_is_muted()). */
static void m4_sound_callback(void *ud, Uint8 *stream, int len) {
    (void)ud;
    if (!stream || len <= 0) return;
    int total_frames = len / (int)(sizeof(int16_t) * 2);
    if (total_frames <= 0) return;

    pthread_mutex_lock(&g_sound_mtx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_sound_mtx);
        memset(stream, 0, (size_t)len);
        return;
    }

    const int muted = m4_audio_is_muted();
    int16_t *out = (int16_t *)stream;
    float mix[M4_SOUND_MIX_CHUNK * 2];
    int done = 0;
    while (done < total_frames) {
        int n = total_frames - done;
        if (n > M4_SOUND_MIX_CHUNK) n = M4_SOUND_MIX_CHUNK;
        memset(mix, 0, (size_t)n * 2u * sizeof(float));

        if (g_bgm.loaded && g_bgm.playing && !g_bgm.paused &&
            g_bgm.pcm.frames > 0 && g_bgm.pcm.samples) {
            const m4_sound_pcm_t *pcm = &g_bgm.pcm;
            const double step = (double)pcm->sample_rate / (double)g_out_freq;
            const float vol = g_bgm_volume / 32768.0f;
            for (int f = 0; f < n; f++) {
                if (g_bgm.pos >= (double)pcm->frames) {
                    if (g_bgm.looping) {
                        g_bgm.pos = fmod(g_bgm.pos, (double)pcm->frames);
                    } else {
                        g_bgm.playing = 0;
                        g_bgm.paused = 0;
                        g_bgm.pos = (double)pcm->frames;
                        break;
                    }
                }
                uint32_t idx = (uint32_t)g_bgm.pos;
                float frac = (float)(g_bgm.pos - (double)idx);
                const int16_t *s = pcm->samples;
                float l0 = (float)s[(size_t)idx * 2u];
                float r0 = (float)s[(size_t)idx * 2u + 1u];
                float l1 = l0, r1 = r0;
                if (idx + 1u < pcm->frames) {
                    l1 = (float)s[((size_t)idx + 1u) * 2u];
                    r1 = (float)s[((size_t)idx + 1u) * 2u + 1u];
                }
                mix[f * 2] += (l0 + (l1 - l0) * frac) * vol;
                mix[f * 2 + 1] += (r0 + (r1 - r0) * frac) * vol;
                g_bgm.pos += step;
            }
            if (g_bgm.playing && g_bgm.pos >= (double)pcm->frames) {
                if (g_bgm.looping) {
                    g_bgm.pos = fmod(g_bgm.pos, (double)pcm->frames);
                } else {
                    g_bgm.playing = 0;
                    g_bgm.paused = 0;
                    g_bgm.pos = (double)pcm->frames;
                }
            }
        }

        for (int vi = 0; vi < M4_SOUND_MAX_EFFECT_VOICES; vi++) {
            m4_sound_voice_t *v = &g_voices[vi];
            if (!v->active || v->paused) continue;
            if (v->slot < 0 || v->slot >= M4_SOUND_MAX_EFFECT_CACHE) {
                v->active = 0;
                continue;
            }
            const m4_sound_pcm_t *pcm = &g_eff_cache[v->slot].pcm;
            if (pcm->frames == 0 || !pcm->samples) {
                v->active = 0;
                continue;
            }
            const double step = (double)v->rate * (double)pcm->sample_rate / (double)g_out_freq;
            const float vol = v->volume / 32768.0f;
            for (int f = 0; f < n; f++) {
                if (v->pos >= (double)pcm->frames) {
                    if (v->loop) {
                        v->pos = fmod(v->pos, (double)pcm->frames);
                    } else {
                        v->active = 0;
                        v->paused = 0;
                        v->pos = (double)pcm->frames;
                        break;
                    }
                }
                uint32_t idx = (uint32_t)v->pos;
                float frac = (float)(v->pos - (double)idx);
                const int16_t *s = pcm->samples;
                float l0 = (float)s[(size_t)idx * 2u];
                float r0 = (float)s[(size_t)idx * 2u + 1u];
                float l1 = l0, r1 = r0;
                if (idx + 1u < pcm->frames) {
                    l1 = (float)s[((size_t)idx + 1u) * 2u];
                    r1 = (float)s[((size_t)idx + 1u) * 2u + 1u];
                }
                mix[f * 2] += (l0 + (l1 - l0) * frac) * vol;
                mix[f * 2 + 1] += (r0 + (r1 - r0) * frac) * vol;
                v->pos += step;
            }
            if (v->active && v->pos >= (double)pcm->frames) {
                if (v->loop) {
                    v->pos = fmod(v->pos, (double)pcm->frames);
                } else {
                    v->active = 0;
                    v->paused = 0;
                    v->pos = (double)pcm->frames;
                }
            }
        }

        for (int f = 0; f < n; f++) {
            float l = mix[f * 2];
            float r = mix[f * 2 + 1];
            if (l < -1.0f) l = -1.0f;
            else if (l > 1.0f) l = 1.0f;
            if (r < -1.0f) r = -1.0f;
            else if (r > 1.0f) r = 1.0f;
            int il = muted ? 0 : (int)lrintf(l * 32767.0f);
            int ir = muted ? 0 : (int)lrintf(r * 32767.0f);
            if (il < -32768) il = -32768;
            else if (il > 32767) il = 32767;
            if (ir < -32768) ir = -32768;
            else if (ir > 32767) ir = 32767;
            out[(size_t)(done + f) * 2u] = (int16_t)il;
            out[(size_t)(done + f) * 2u + 1u] = (int16_t)ir;
            if (!muted) {
                int al = il < 0 ? -il : il;
                int ar = ir < 0 ? -ir : ir;
                if (al > g_stats.peak_abs_sample) g_stats.peak_abs_sample = al;
                if (ar > g_stats.peak_abs_sample) g_stats.peak_abs_sample = ar;
            }
        }
        done += n;
    }

    g_stats.mixed_frames += (uint64_t)total_frames;
    g_stats.bgm_position = (uint64_t)g_bgm.pos;
    g_stats.bgm_frames = (uint64_t)g_bgm.pcm.frames;
    g_stats.bgm_loaded = g_bgm.loaded;
    g_stats.bgm_playing = (g_bgm.loaded && g_bgm.playing && !g_bgm.paused) ? 1 : 0;
    g_stats.bgm_paused = g_bgm.paused;
    g_stats.bgm_looping = g_bgm.looping;
    pthread_mutex_unlock(&g_sound_mtx);
}

/* Fallback mixer clock for SDL2's dummy/single-device driver: drives the same
 * m4_sound_callback at real-time pace without occupying an SDL device (which
 * must stay available for OpenSL ES player devices). */
static void *m4_sound_pump_main(void *arg) {
    (void)arg;
    int16_t buf[M4_SOUND_MIX_CHUNK * 2];
    struct timespec next;
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        pthread_mutex_lock(&g_sound_mtx);
        int stop = g_pump_stop;
        int freq = g_out_freq > 0 ? g_out_freq : 44100;
        pthread_mutex_unlock(&g_sound_mtx);
        if (stop) break;

        m4_sound_callback(NULL, (Uint8 *)buf, (int)sizeof(buf));

        long long step_ns = (long long)M4_SOUND_MIX_CHUNK * 1000000000LL / (long long)freq;
        long long ns = (long long)next.tv_nsec + step_ns;
        next.tv_sec += (time_t)(ns / 1000000000LL);
        next.tv_nsec = (long)(ns % 1000000000LL);
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
    }
    return NULL;
}

void m4_sound_init(void) {
    m4_sound_shutdown();

    pthread_mutex_lock(&g_sound_mtx);
    g_bgm_volume = M4_SOUND_DEFAULT_VOLUME;
    g_effects_volume = M4_SOUND_DEFAULT_VOLUME;
    g_next_handle = 1;
    g_out_freq = 44100;
    g_pump_stop = 0;
    g_assets_dir[0] = '\0';
    g_apk_path[0] = '\0';
    memset(&g_bgm, 0, sizeof(g_bgm));
    memset(g_eff_cache, 0, sizeof(g_eff_cache));
    memset(g_voices, 0, sizeof(g_voices));
    memset(&g_stats, 0, sizeof(g_stats));
    g_initialized = 1;
    pthread_mutex_unlock(&g_sound_mtx);

    SDL_AudioDeviceID dev = 0;
    SDL_AudioSpec have;
    memset(&have, 0, sizeof(have));
    const char *driver = SDL_GetCurrentAudioDriver();

    /* SDL 2.0.9's dummy driver (OnlyHasDefaultOutputDevice) permits only one
     * open playback device and the OpenSL ES player devices need it. Leave the
     * dummy device alone (headless output is silent anyway) and use the timer
     * pump below; live drivers still get a real SDL output device. */
    if (!driver || strcmp(driver, "dummy") != 0) {
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = 44100;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 512;
        want.callback = m4_sound_callback;
        want.userdata = NULL;
        dev = SDL_OpenAudioDevice(NULL, 0, &want, &have,
                                  SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
        if (!dev) {
            fprintf(stderr, "[M4-SOUND] Warning: SDL_OpenAudioDevice failed: %s\n", SDL_GetError());
        }
    }

    if (dev) {
        pthread_mutex_lock(&g_sound_mtx);
        g_dev = dev;
        g_out_freq = have.freq > 0 ? have.freq : 44100;
        int out_freq = g_out_freq;
        pthread_mutex_unlock(&g_sound_mtx);
        SDL_PauseAudioDevice(dev, 0);
        printf("[M4-SOUND] File mixer ready: rate=%dHz\n", out_freq);
        return;
    }

    /* Create and publish the pump thread under g_sound_mtx so shutdown always
     * observes a valid g_pump_thread before g_pump_started becomes visible. */
    pthread_mutex_lock(&g_sound_mtx);
    g_pump_stop = 0;
    int out_freq = g_out_freq;
    int pump_ok = (pthread_create(&g_pump_thread, NULL, m4_sound_pump_main, NULL) == 0);
    if (pump_ok) {
        g_pump_started = 1;
    } else {
        g_initialized = 0;
    }
    pthread_mutex_unlock(&g_sound_mtx);
    if (!pump_ok) {
        fprintf(stderr, "[M4-SOUND] Warning: mixer thread creation failed\n");
        return;
    }
    printf("[M4-SOUND] File mixer ready: rate=%dHz (timer pump)\n", out_freq);
}

void m4_sound_shutdown(void) {
    pthread_mutex_lock(&g_sound_mtx);
    SDL_AudioDeviceID dev = g_dev;
    g_dev = 0;
    g_initialized = 0;
    int join_pump = g_pump_started;
    g_pump_stop = 1;
    g_pump_started = 0;
    pthread_mutex_unlock(&g_sound_mtx);

    /* Close/join outside g_sound_mtx: SDL_CloseAudioDevice waits for the
     * callback thread and the pump thread takes g_sound_mtx while mixing. */
    if (dev) {
        SDL_CloseAudioDevice(dev);
    }
    if (join_pump) {
        pthread_join(g_pump_thread, NULL);
    }

    pthread_mutex_lock(&g_sound_mtx);
    pcm_free(&g_bgm.pcm);
    memset(&g_bgm, 0, sizeof(g_bgm));
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_CACHE; i++) {
        pcm_free(&g_eff_cache[i].pcm);
    }
    memset(g_eff_cache, 0, sizeof(g_eff_cache));
    memset(g_voices, 0, sizeof(g_voices));
    memset(&g_stats, 0, sizeof(g_stats));
    g_bgm_volume = M4_SOUND_DEFAULT_VOLUME;
    g_effects_volume = M4_SOUND_DEFAULT_VOLUME;
    g_next_handle = 1;
    g_out_freq = 44100;
    g_pump_stop = 0;
    g_assets_dir[0] = '\0';
    g_apk_path[0] = '\0';
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_set_sources(const char *assets_dir, const char *apk_path) {
    pthread_mutex_lock(&g_sound_mtx);
    snprintf(g_assets_dir, sizeof(g_assets_dir), "%s", assets_dir ? assets_dir : "");
    snprintf(g_apk_path, sizeof(g_apk_path), "%s", apk_path ? apk_path : "");
    pthread_mutex_unlock(&g_sound_mtx);
}

int m4_sound_is_initialized(void) {
    pthread_mutex_lock(&g_sound_mtx);
    int r = g_initialized;
    pthread_mutex_unlock(&g_sound_mtx);
    return r;
}

void m4_sound_get_stats(m4_sound_stats_t *out_stats) {
    if (!out_stats) return;
    pthread_mutex_lock(&g_sound_mtx);
    m4_sound_stats_t st = g_stats;
    int entries = 0;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_CACHE; i++) {
        if (g_eff_cache[i].used) entries++;
    }
    int active = 0;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active) active++;
    }
    st.effect_cache_entries = entries;
    st.active_effects = active;
    st.bgm_position = (uint64_t)g_bgm.pos;
    st.bgm_frames = (uint64_t)g_bgm.pcm.frames;
    st.bgm_loaded = g_bgm.loaded;
    st.bgm_playing = (g_bgm.loaded && g_bgm.playing && !g_bgm.paused) ? 1 : 0;
    st.bgm_paused = g_bgm.paused;
    st.bgm_looping = g_bgm.looping;
    pthread_mutex_unlock(&g_sound_mtx);
    *out_stats = st;
}

void m4_sound_bgm_preload(const char *path) {
    if (!path || !*path || strlen(path) >= M4_SOUND_MAX_PATH) return;
    pthread_mutex_lock(&g_sound_mtx);
    if (g_initialized) (void)m4_sound_bgm_load_locked(path);
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_bgm_play(const char *path, int loop) {
    if (!path || !*path || strlen(path) >= M4_SOUND_MAX_PATH) return;
    pthread_mutex_lock(&g_sound_mtx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_sound_mtx);
        return;
    }
    if (m4_sound_bgm_load_locked(path) != 0) {
        pthread_mutex_unlock(&g_sound_mtx);
        return;
    }
    g_bgm.looping = loop ? 1 : 0;
    g_bgm.pos = 0.0;
    g_bgm.playing = 1;
    g_bgm.paused = 0;
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_bgm_stop(void) {
    pthread_mutex_lock(&g_sound_mtx);
    g_bgm.playing = 0;
    g_bgm.paused = 0;
    g_bgm.pos = 0.0;
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_bgm_pause(void) {
    pthread_mutex_lock(&g_sound_mtx);
    if (g_bgm.playing) g_bgm.paused = 1;
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_bgm_resume(void) {
    pthread_mutex_lock(&g_sound_mtx);
    if (g_bgm.playing && g_bgm.paused) g_bgm.paused = 0;
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_bgm_rewind(void) {
    pthread_mutex_lock(&g_sound_mtx);
    g_bgm.pos = 0.0;
    pthread_mutex_unlock(&g_sound_mtx);
}

int m4_sound_bgm_is_playing(void) {
    pthread_mutex_lock(&g_sound_mtx);
    int r = (g_bgm.loaded && g_bgm.playing && !g_bgm.paused) ? 1 : 0;
    pthread_mutex_unlock(&g_sound_mtx);
    return r;
}

float m4_sound_bgm_get_volume(void) {
    pthread_mutex_lock(&g_sound_mtx);
    float v = g_initialized ? g_bgm_volume : M4_SOUND_DEFAULT_VOLUME;
    pthread_mutex_unlock(&g_sound_mtx);
    return v;
}

void m4_sound_bgm_set_volume(float volume) {
    float f = clamp01(volume);
    pthread_mutex_lock(&g_sound_mtx);
    g_bgm_volume = f;
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_preload(const char *path) {
    if (!path || !*path || strlen(path) >= M4_SOUND_MAX_PATH) return;
    pthread_mutex_lock(&g_sound_mtx);
    if (g_initialized) (void)m4_sound_effect_find_or_load(path, 1);
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_unload(const char *path) {
    if (!path || !*path || strlen(path) >= M4_SOUND_MAX_PATH) return;
    pthread_mutex_lock(&g_sound_mtx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_sound_mtx);
        return;
    }
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_CACHE; i++) {
        if (g_eff_cache[i].used && strcmp(g_eff_cache[i].path, path) == 0) {
            for (int vi = 0; vi < M4_SOUND_MAX_EFFECT_VOICES; vi++) {
                if (g_voices[vi].active && g_voices[vi].slot == i) {
                    memset(&g_voices[vi], 0, sizeof(g_voices[vi]));
                }
            }
            pcm_free(&g_eff_cache[i].pcm);
            memset(&g_eff_cache[i], 0, sizeof(g_eff_cache[i]));
        }
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

int m4_sound_effect_play(const char *path, int loop, float volume, float pitch) {
    if (!path || !*path || strlen(path) >= M4_SOUND_MAX_PATH) return -1;
    pthread_mutex_lock(&g_sound_mtx);
    if (!g_initialized) {
        pthread_mutex_unlock(&g_sound_mtx);
        return -1;
    }
    int slot = m4_sound_effect_find_or_load(path, 1);
    if (slot < 0) {
        pthread_mutex_unlock(&g_sound_mtx);
        return -1;
    }
    int vi = -1;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (!g_voices[i].active) {
            vi = i;
            break;
        }
    }
    if (vi < 0) {
        pthread_mutex_unlock(&g_sound_mtx);
        return -1;
    }
    int handle = g_next_handle;
    if (g_next_handle >= 0x7fffffff) g_next_handle = 1;
    else g_next_handle++;
    m4_sound_voice_t *v = &g_voices[vi];
    memset(v, 0, sizeof(*v));
    v->active = 1;
    v->handle = handle;
    v->slot = slot;
    v->loop = loop ? 1 : 0;
    v->paused = 0;
    v->pos = 0.0;
    v->volume = clamp01(volume);
    v->rate = clamp_rate(pitch);
    g_stats.total_effect_plays++;
    pthread_mutex_unlock(&g_sound_mtx);
    return handle;
}

void m4_sound_effect_stop(int handle) {
    if (handle <= 0) return;
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].handle == handle) {
            memset(&g_voices[i], 0, sizeof(g_voices[i]));
        }
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_pause(int handle) {
    if (handle <= 0) return;
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].handle == handle) g_voices[i].paused = 1;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_resume(int handle) {
    if (handle <= 0) return;
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].handle == handle) g_voices[i].paused = 0;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

float m4_sound_effect_get_volume(void) {
    pthread_mutex_lock(&g_sound_mtx);
    float v = g_initialized ? g_effects_volume : M4_SOUND_DEFAULT_VOLUME;
    pthread_mutex_unlock(&g_sound_mtx);
    return v;
}

void m4_sound_effect_set_volume(float volume) {
    float f = clamp01(volume);
    pthread_mutex_lock(&g_sound_mtx);
    g_effects_volume = f;
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active) g_voices[i].volume = f;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_set_voice_volume(int handle, float volume) {
    if (handle <= 0) return;
    float f = clamp01(volume);
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].handle == handle) g_voices[i].volume = f;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_set_voice_rate(int handle, float rate) {
    if (handle <= 0) return;
    float f = clamp_rate(rate);
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active && g_voices[i].handle == handle) g_voices[i].rate = f;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_stop_all(void) {
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active) memset(&g_voices[i], 0, sizeof(g_voices[i]));
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_pause_all(void) {
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active) g_voices[i].paused = 1;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}

void m4_sound_effect_resume_all(void) {
    pthread_mutex_lock(&g_sound_mtx);
    for (int i = 0; i < M4_SOUND_MAX_EFFECT_VOICES; i++) {
        if (g_voices[i].active) g_voices[i].paused = 0;
    }
    pthread_mutex_unlock(&g_sound_mtx);
}
