#include "loader/m4_audio.h"
#include "loader/m4_sound.h"
#include "loader/abi_bionic.h"
#include "loader/so_util.h"
#include "loader/talos_defaults.h"

#include <SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------------------------
 * Minimal OpenSL ES 1.0.1 + Android extensions C ABI types & constants
 * -------------------------------------------------------------------------- */
typedef uint8_t  SLuint8;
typedef int16_t  SLint16;
typedef uint16_t SLuint16;
typedef int32_t  SLint32;
typedef uint32_t SLuint32;
typedef SLuint32 SLboolean;
typedef SLuint32 SLresult;
typedef SLint16  SLmillibel;
typedef SLint16  SLpermille;
typedef SLuint32 SLmillisecond;
typedef uint8_t  SLchar;

#define SL_BOOLEAN_FALSE 0u
#define SL_BOOLEAN_TRUE  1u

#define SL_RESULT_SUCCESS              0u
#define SL_RESULT_PARAMETER_INVALID    2u
#define SL_RESULT_MEMORY_FAILURE       3u
#define SL_RESULT_RESOURCE_ERROR       5u
#define SL_RESULT_BUFFER_INSUFFICIENT  8u
#define SL_RESULT_FEATURE_UNSUPPORTED 12u

#define SL_OBJECT_STATE_UNREALIZED 1u
#define SL_OBJECT_STATE_REALIZED   2u

#define SL_PLAYSTATE_STOPPED 1u
#define SL_PLAYSTATE_PAUSED  2u
#define SL_PLAYSTATE_PLAYING 3u

#define SL_DATAFORMAT_PCM                      2u

typedef struct SLInterfaceID_ {
    SLuint32 time_low;
    SLuint16 time_mid;
    SLuint16 time_hi_and_version;
    SLuint16 clock_seq;
    SLuint8  node[6];
} SLInterfaceID_struct;

typedef const struct SLInterfaceID_ *SLInterfaceID;

typedef const struct SLObjectItf_                   *const *SLObjectItf;
typedef const struct SLEngineItf_                   *const *SLEngineItf;
typedef const struct SLPlayItf_                     *const *SLPlayItf;
typedef const struct SLVolumeItf_                   *const *SLVolumeItf;
typedef const struct SLBufferQueueItf_              *const *SLBufferQueueItf;
typedef const struct SLAndroidSimpleBufferQueueItf_ *const *SLAndroidSimpleBufferQueueItf;
typedef const struct SLAndroidConfigurationItf_     *const *SLAndroidConfigurationItf;

typedef struct {
    SLuint32 locatorType;
    SLuint32 numBuffers;
} SLDataLocator_BufferQueue_t;

typedef struct {
    SLuint32 formatType;
    SLuint32 numChannels;
    SLuint32 samplesPerSec; /* milliHz */
    SLuint32 bitsPerSample;
    SLuint32 containerSize;
    SLuint32 channelMask;
    SLuint32 endianness;
} SLDataFormat_PCM_t;

typedef struct {
    void *pLocator;
    void *pFormat;
} SLDataSource_t;

typedef struct {
    void *pLocator;
    void *pFormat;
} SLDataSink_t;

typedef struct {
    SLuint32 feature;
    SLint32  data;
} SLEngineOption_t;

typedef struct {
    SLuint32 count;
    SLuint32 index;
} SLAndroidSimpleBufferQueueState_t;

typedef void (ABI_SOFTFP *slObjectCallback_fn)(SLObjectItf caller, const void *pContext,
                                               SLuint32 event, SLresult result,
                                               SLuint32 param, void *pInterface);
typedef void (ABI_SOFTFP *slPlayCallback_fn)(SLPlayItf caller, void *pContext, SLuint32 event);
typedef void (ABI_SOFTFP *slAndroidSimpleBufferQueueCallback_fn)(SLAndroidSimpleBufferQueueItf caller,
                                                               void *pContext);

/* Standard OpenSL ES 1.0.1 / Android vtables (32-bit ARM layout matched to Khronos/NDK) */
struct SLObjectItf_ {
    SLresult (ABI_SOFTFP *Realize)(SLObjectItf self, SLboolean async);
    SLresult (ABI_SOFTFP *Resume)(SLObjectItf self, SLboolean async);
    SLresult (ABI_SOFTFP *GetState)(SLObjectItf self, SLuint32 *pState);
    SLresult (ABI_SOFTFP *GetInterface)(SLObjectItf self, const SLInterfaceID iid, void *pInterface);
    SLresult (ABI_SOFTFP *RegisterCallback)(SLObjectItf self, slObjectCallback_fn cb, void *pContext);
    void     (ABI_SOFTFP *AbortAsyncOperation)(SLObjectItf self);
    void     (ABI_SOFTFP *Destroy)(SLObjectItf self);
    SLresult (ABI_SOFTFP *SetPriority)(SLObjectItf self, SLint32 priority, SLboolean preemptable);
    SLresult (ABI_SOFTFP *GetPriority)(SLObjectItf self, SLint32 *pPriority, SLboolean *pPreemptable);
    SLresult (ABI_SOFTFP *SetLossOfControlInterfaces)(SLObjectItf self, SLint16 numIfaces,
                                                      SLInterfaceID *pIfaces, SLboolean enabled);
};

struct SLEngineItf_ {
    SLresult (ABI_SOFTFP *CreateLEDDevice)(SLEngineItf self, SLObjectItf *pDevice, SLuint32 deviceID,
                                           SLuint32 numIfaces, const SLInterfaceID *pIds,
                                           const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateVibraDevice)(SLEngineItf self, SLObjectItf *pDevice, SLuint32 deviceID,
                                             SLuint32 numIfaces, const SLInterfaceID *pIds,
                                             const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateAudioPlayer)(SLEngineItf self, SLObjectItf *pPlayer,
                                             SLDataSource_t *pAudioSrc, SLDataSink_t *pAudioSnk,
                                             SLuint32 numIfaces, const SLInterfaceID *pIds,
                                             const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateAudioRecorder)(SLEngineItf self, SLObjectItf *pRecorder,
                                               SLDataSource_t *pAudioSrc, SLDataSink_t *pAudioSnk,
                                               SLuint32 numIfaces, const SLInterfaceID *pIds,
                                               const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateMidiPlayer)(SLEngineItf self, SLObjectItf *pPlayer,
                                            void *pBankSrc, void *pBankSnk, void *pAudioSnk,
                                            void *pLed, void *pVibra, SLuint32 numIfaces,
                                            const SLInterfaceID *pIds, const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateListener)(SLEngineItf self, SLObjectItf *pListener,
                                          SLuint32 numIfaces, const SLInterfaceID *pIds,
                                          const SLboolean *pReq);
    SLresult (ABI_SOFTFP *Create3DGroup)(SLEngineItf self, SLObjectItf *pGroup,
                                         SLuint32 numIfaces, const SLInterfaceID *pIds,
                                         const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateOutputMix)(SLEngineItf self, SLObjectItf *pMix,
                                           SLuint32 numIfaces, const SLInterfaceID *pIds,
                                           const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateMetadataExtractor)(SLEngineItf self, SLObjectItf *pExt,
                                                   SLDataSource_t *pSrc, SLuint32 numIfaces,
                                                   const SLInterfaceID *pIds, const SLboolean *pReq);
    SLresult (ABI_SOFTFP *CreateExtensionObject)(SLEngineItf self, SLObjectItf *pObj, void *pParams,
                                                 SLuint32 objID, SLuint32 numIfaces,
                                                 const SLInterfaceID *pIds, const SLboolean *pReq);
    SLresult (ABI_SOFTFP *QueryNumSupportedInterfaces)(SLEngineItf self, SLuint32 objID, SLuint32 *pNum);
    SLresult (ABI_SOFTFP *QuerySupportedInterfaces)(SLEngineItf self, SLuint32 objID, SLuint32 idx,
                                                    SLInterfaceID *pInterfaceId);
    SLresult (ABI_SOFTFP *QueryNumSupportedExtensions)(SLEngineItf self, SLuint32 *pNum);
    SLresult (ABI_SOFTFP *QuerySupportedExtension)(SLEngineItf self, SLuint32 idx,
                                                   SLchar *pName, SLint16 *pLen);
    SLresult (ABI_SOFTFP *IsExtensionSupported)(SLEngineItf self, const SLchar *pName, SLboolean *pSup);
};

struct SLPlayItf_ {
    SLresult (ABI_SOFTFP *SetPlayState)(SLPlayItf self, SLuint32 state);
    SLresult (ABI_SOFTFP *GetPlayState)(SLPlayItf self, SLuint32 *pState);
    SLresult (ABI_SOFTFP *GetDuration)(SLPlayItf self, SLmillisecond *pMsec);
    SLresult (ABI_SOFTFP *GetPosition)(SLPlayItf self, SLmillisecond *pMsec);
    SLresult (ABI_SOFTFP *RegisterCallback)(SLPlayItf self, slPlayCallback_fn cb, void *pContext);
    SLresult (ABI_SOFTFP *SetCallbackEventsMask)(SLPlayItf self, SLuint32 eventFlags);
    SLresult (ABI_SOFTFP *GetCallbackEventsMask)(SLPlayItf self, SLuint32 *pEventFlags);
    SLresult (ABI_SOFTFP *SetMarkerPosition)(SLPlayItf self, SLmillisecond mSec);
    SLresult (ABI_SOFTFP *ClearMarkerPosition)(SLPlayItf self);
    SLresult (ABI_SOFTFP *GetMarkerPosition)(SLPlayItf self, SLmillisecond *pMsec);
    SLresult (ABI_SOFTFP *SetPositionUpdatePeriod)(SLPlayItf self, SLmillisecond mSec);
    SLresult (ABI_SOFTFP *GetPositionUpdatePeriod)(SLPlayItf self, SLmillisecond *pMsec);
};

struct SLVolumeItf_ {
    SLresult (ABI_SOFTFP *SetVolumeLevel)(SLVolumeItf self, SLmillibel level);
    SLresult (ABI_SOFTFP *GetVolumeLevel)(SLVolumeItf self, SLmillibel *pLevel);
    SLresult (ABI_SOFTFP *GetMaxVolumeLevel)(SLVolumeItf self, SLmillibel *pMaxLevel);
    SLresult (ABI_SOFTFP *SetMute)(SLVolumeItf self, SLboolean mute);
    SLresult (ABI_SOFTFP *GetMute)(SLVolumeItf self, SLboolean *pMute);
    SLresult (ABI_SOFTFP *EnableStereoPosition)(SLVolumeItf self, SLboolean enable);
    SLresult (ABI_SOFTFP *IsEnabledStereoPosition)(SLVolumeItf self, SLboolean *pEnable);
    SLresult (ABI_SOFTFP *SetStereoPosition)(SLVolumeItf self, SLpermille stereoPosition);
    SLresult (ABI_SOFTFP *GetStereoPosition)(SLVolumeItf self, SLpermille *pStereoPosition);
};

struct SLAndroidSimpleBufferQueueItf_ {
    SLresult (ABI_SOFTFP *Enqueue)(SLAndroidSimpleBufferQueueItf self, const void *pBuffer, SLuint32 size);
    SLresult (ABI_SOFTFP *Clear)(SLAndroidSimpleBufferQueueItf self);
    SLresult (ABI_SOFTFP *GetState)(SLAndroidSimpleBufferQueueItf self, SLAndroidSimpleBufferQueueState_t *pState);
    SLresult (ABI_SOFTFP *RegisterCallback)(SLAndroidSimpleBufferQueueItf self,
                                            slAndroidSimpleBufferQueueCallback_fn cb, void *pContext);
};

struct SLAndroidConfigurationItf_ {
    SLresult (ABI_SOFTFP *SetConfiguration)(SLAndroidConfigurationItf self, const SLchar *configKey,
                                            const void *pConfigValue, SLuint32 valueSize);
    SLresult (ABI_SOFTFP *GetConfiguration)(SLAndroidConfigurationItf self, const SLchar *configKey,
                                            SLuint32 *pValueSize, void *pConfigValue);
};

/* --------------------------------------------------------------------------
 * Canonical OpenSL ES 1.0.1 / Android IID definitions
 * Note: libOpenSLES.so exports `extern const SLInterfaceID SL_IID_*` (pointer variables),
 * so callers dereference `*(SLInterfaceID*)dlsym(h, "SL_IID_*")`.
 * -------------------------------------------------------------------------- */
static const SLInterfaceID_struct k_iid_null      = {0x00000000u, 0x0000u, 0x0000u, 0x0000u, {0,0,0,0,0,0}};
static const SLInterfaceID_struct k_iid_object    = {0x79216360u, 0xddd7u, 0x11dbu, 0xac16u, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_engine    = {0x8d97c260u, 0xddd4u, 0x11dbu, 0x958fu, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_outputmix = {0x97750f60u, 0xddd7u, 0x11dbu, 0x92b1u, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_play      = {0xef0bd9c0u, 0xddd7u, 0x11dbu, 0xbf49u, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_volume    = {0x09e8fda0u, 0xdddfu, 0x11dbu, 0x978au, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_bq        = {0x2bc97f60u, 0xddd4u, 0x11dbu, 0x8d7cu, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_and_bq    = {0x198e4940u, 0xc5d7u, 0x11dfu, 0xa2a6u, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_and_cfg   = {0x89f6a7e0u, 0xbeacu, 0x11dfu, 0x8b5cu, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};
static const SLInterfaceID_struct k_iid_record    = {0xc5657aa0u, 0xdddbu, 0x11dbu, 0x82f7u, {0x00,0x02,0xa5,0xd5,0xc5,0x1b}};

static const SLInterfaceID g_SL_IID_NULL                     = &k_iid_null;
static const SLInterfaceID g_SL_IID_OBJECT                   = &k_iid_object;
static const SLInterfaceID g_SL_IID_ENGINE                   = &k_iid_engine;
static const SLInterfaceID g_SL_IID_OUTPUTMIX                = &k_iid_outputmix;
static const SLInterfaceID g_SL_IID_PLAY                     = &k_iid_play;
static const SLInterfaceID g_SL_IID_VOLUME                   = &k_iid_volume;
static const SLInterfaceID g_SL_IID_BUFFERQUEUE              = &k_iid_bq;
static const SLInterfaceID g_SL_IID_ANDROIDSIMPLEBUFFERQUEUE = &k_iid_and_bq;
static const SLInterfaceID g_SL_IID_ANDROIDCONFIGURATION     = &k_iid_and_cfg;
static const SLInterfaceID g_SL_IID_RECORD                   = &k_iid_record;

static int iid_match(SLInterfaceID a, SLInterfaceID b) {
    if (a == b) return 1;
    if (!a || !b) return 0;
    return memcmp(a, b, sizeof(SLInterfaceID_struct)) == 0;
}

/* --------------------------------------------------------------------------
 * Object structs & Ring-Buffer Audio Engine state
 * -------------------------------------------------------------------------- */
#define M4_PCM_RING_CAP   (512u * 1024u)
#define M4_MAX_QUEUE_SLOTS 128
#define M4_MAX_PLAYERS     8

typedef struct m4_sl_engine_s    m4_sl_engine_t;
typedef struct m4_sl_outputmix_s m4_sl_outputmix_t;
typedef struct m4_sl_player_s    m4_sl_player_t;

typedef struct {
    const struct SLObjectItf_ *obj_vptr;
    SLuint32                   state;
} m4_sl_obj_base_t;

typedef struct {
    const struct SLEngineItf_ *vptr;
    m4_sl_engine_t            *owner;
} m4_engine_iface_t;

struct m4_sl_engine_s {
    m4_sl_obj_base_t  base;
    m4_engine_iface_t engine_iface;
};

struct m4_sl_outputmix_s {
    m4_sl_obj_base_t base;
};

typedef struct {
    const struct SLPlayItf_ *vptr;
    m4_sl_player_t          *owner;
} m4_play_iface_t;

typedef struct {
    const struct SLVolumeItf_ *vptr;
    m4_sl_player_t            *owner;
} m4_volume_iface_t;

typedef struct {
    const struct SLAndroidSimpleBufferQueueItf_ *vptr;
    m4_sl_player_t                              *owner;
} m4_bq_iface_t;

typedef struct {
    const struct SLAndroidConfigurationItf_ *vptr;
    m4_sl_player_t                          *owner;
} m4_cfg_iface_t;

struct m4_sl_player_s {
    m4_sl_obj_base_t   base;
    m4_play_iface_t    play_iface;
    m4_volume_iface_t  vol_iface;
    m4_bq_iface_t      bq_iface;
    m4_cfg_iface_t     cfg_iface;

    SLuint32           play_state;
    SLint16                    volume_mb;
    SLboolean                  vol_mute;
    SLint32                    stream_type;

    int                        sample_rate;
    int                        channels;
    SDL_AudioDeviceID          sdl_dev;

    /* Audio callback & lock-safe buffer ring */
    slAndroidSimpleBufferQueueCallback_fn bq_cb;
    void                                 *bq_ctx;

    uint8_t                    ring[M4_PCM_RING_CAP];
    size_t                     ring_r;
    size_t                     ring_w;
    size_t                     ring_used;

    SLuint32                   slot_sizes[M4_MAX_QUEUE_SLOTS];
    size_t                     slot_head;
    size_t                     slot_tail;
    SLuint32                   queued_count;
    SLuint32                   completed_index;
    size_t                     consumed_bytes;
    uint32_t                   pending_cbs;

    int                        cb_thread_started;
    int                        cb_shutdown;
    pthread_t                  cb_thread;
};

static pthread_mutex_t  g_audio_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t   g_cb_cond   = PTHREAD_COND_INITIALIZER;
static int              g_initialized = 0;
static m4_audio_config_t g_cfg;
static char             g_driver_name[64] = "uninitialized";
static int              g_sdl_audio_owned = 0;
static int              g_muted = 0;
static m4_sl_player_t  *g_players[M4_MAX_PLAYERS];

static m4_audio_stats_t g_stats;

static int is_registered_player(const m4_sl_player_t *pl) {
    if (!pl) return 0;
    for (size_t i = 0; i < M4_MAX_PLAYERS; i++) {
        if (g_players[i] == pl) return 1;
    }
    return 0;
}

static void register_player(m4_sl_player_t *pl) {
    if (!pl || is_registered_player(pl)) return;
    for (size_t i = 0; i < M4_MAX_PLAYERS; i++) {
        if (!g_players[i]) {
            g_players[i] = pl;
            return;
        }
    }
}

static void unregister_player(const m4_sl_player_t *pl) {
    if (!pl) return;
    for (size_t i = 0; i < M4_MAX_PLAYERS; i++) {
        if (g_players[i] == pl) {
            g_players[i] = NULL;
        }
    }
}

/* --------------------------------------------------------------------------
 * SDL2 Audio driver initialization & callback pump
 * -------------------------------------------------------------------------- */
static void sdl_audio_callback(void *userdata, Uint8 *stream, int len) {
    m4_sl_player_t *pl = (m4_sl_player_t *)userdata;
    if (!stream || len <= 0) return;

    pthread_mutex_lock(&g_audio_mtx);
    if (!pl || !is_registered_player(pl) || pl->cb_shutdown ||
        pl->play_state != SL_PLAYSTATE_PLAYING) {
        memset(stream, 0, (size_t)len);
        pthread_mutex_unlock(&g_audio_mtx);
        return;
    }

    size_t want = (size_t)len;
    size_t take = pl->ring_used < want ? pl->ring_used : want;
    if (take > 0) {
        size_t first = M4_PCM_RING_CAP - pl->ring_r;
        if (first > take) first = take;
        memcpy(stream, pl->ring + pl->ring_r, first);
        if (take > first) {
            memcpy(stream + first, pl->ring, take - first);
        }
        pl->ring_r = (pl->ring_r + take) % M4_PCM_RING_CAP;
        pl->ring_used -= take;
    }
    if (take < want) {
        memset(stream + take, 0, want - take);
        if (pl->queued_count > 0) {
            g_stats.underrun_count++;
        }
    }

    g_stats.bytes_played += (uint64_t)want;

    /* Track peak non-zero PCM magnitude before applying mute */
    if (take >= 2) {
        const int16_t *samples = (const int16_t *)stream;
        size_t n_samp = take / 2;
        int peak = g_stats.peak_abs_sample;
        for (size_t i = 0; i < n_samp; i++) {
            int s = (int)samples[i];
            int a = s < 0 ? -s : s;
            if (a > peak) peak = a;
        }
        g_stats.peak_abs_sample = peak;
    }

    /* Apply mute/attenuation without suppressing callback timing or metrics */
    if (g_muted || pl->vol_mute) {
        memset(stream, 0, want);
    }

    /* Advance completed OpenSL queued buffers and trigger guest callback pump */
    if (take > 0 && pl->queued_count > 0) {
        pl->consumed_bytes += take;
        while (pl->queued_count > 0 &&
               pl->consumed_bytes >= (size_t)pl->slot_sizes[pl->slot_head]) {
            pl->consumed_bytes -= (size_t)pl->slot_sizes[pl->slot_head];
            pl->slot_head = (pl->slot_head + 1u) % M4_MAX_QUEUE_SLOTS;
            pl->queued_count--;
            pl->completed_index++;
            pl->pending_cbs++;
        }
        if (pl->pending_cbs > 0) {
            pthread_cond_signal(&g_cb_cond);
        }
    }
    pthread_mutex_unlock(&g_audio_mtx);
}

static void *opensl_cb_thread_main(void *arg) {
    m4_sl_player_t *pl = (m4_sl_player_t *)arg;
    for (;;) {
        pthread_mutex_lock(&g_audio_mtx);
        while (!pl->cb_shutdown &&
               (pl->pending_cbs == 0 || pl->play_state != SL_PLAYSTATE_PLAYING)) {
            pthread_cond_wait(&g_cb_cond, &g_audio_mtx);
        }
        if (pl->cb_shutdown) {
            pthread_mutex_unlock(&g_audio_mtx);
            break;
        }
        pl->pending_cbs--;
        slAndroidSimpleBufferQueueCallback_fn cb = pl->bq_cb;
        void *ctx = pl->bq_ctx;
        SLAndroidSimpleBufferQueueItf caller = &pl->bq_iface.vptr;
        if (cb) {
            g_stats.callback_count++;
        }
        pthread_mutex_unlock(&g_audio_mtx);

        /* Never hold g_audio_mtx while invoking guest FMOD callback (it calls Enqueue) */
        if (cb) {
            cb(caller, ctx);
        }
    }
    return NULL;
}

static int probe_open_audio_driver(const char *driver, int sample_rate, int channels, int frames) {
    if (driver) {
        setenv("SDL_AUDIODRIVER", driver, 1);
    }
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        return -1;
    }

    SDL_AudioSpec want;
    SDL_AudioSpec have;
    memset(&want, 0, sizeof(want));
    want.freq = sample_rate > 0 ? sample_rate : TALOS_DEFAULT_SAMPLE_RATE;
    want.format = AUDIO_S16LSB;
    want.channels = (Uint8)(channels > 0 ? channels : TALOS_DEFAULT_CHANNELS);
    want.samples = (Uint16)(frames > 0 ? frames : TALOS_DEFAULT_BUFFER_FRAMES);
    want.callback = sdl_audio_callback;
    want.userdata = NULL;

    SDL_AudioDeviceID probe = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (probe == 0) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return -1;
    }
    SDL_CloseAudioDevice(probe);
    return 0;
}

static int init_sdl_audio_subsystem(void) {
    const char *env_drv = getenv("SDL_AUDIODRIVER");
    const char *env_dummy = getenv("TALOS_AUDIO_DUMMY");
    char saved_env[64] = "";
    int had_env = (env_drv && *env_drv);
    if (had_env) {
        snprintf(saved_env, sizeof(saved_env), "%s", env_drv);
    }

    if (g_cfg.backend == M4_AUDIO_SDL2_DUMMY || (env_dummy && *env_dummy)) {
        int rc = probe_open_audio_driver("dummy", g_cfg.sample_rate_hz, g_cfg.channels, g_cfg.buffer_frames);
        if (had_env) setenv("SDL_AUDIODRIVER", saved_env, 1);
        else unsetenv("SDL_AUDIODRIVER");
        if (rc == 0) {
            g_sdl_audio_owned = 1;
            snprintf(g_driver_name, sizeof(g_driver_name), "%s",
                     SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "dummy");
            return 0;
        }
        fprintf(stderr, "[M4] SDL dummy audio driver init failed: %s\n", SDL_GetError());
        return -1;
    }

    if (had_env) {
        if (probe_open_audio_driver(saved_env, g_cfg.sample_rate_hz, g_cfg.channels, g_cfg.buffer_frames) == 0) {
            g_sdl_audio_owned = 1;
            snprintf(g_driver_name, sizeof(g_driver_name), "%s",
                     SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : saved_env);
            return 0;
        }
        if (g_cfg.backend == M4_AUDIO_SDL2_LIVE) {
            fprintf(stderr, "[M4] SDL audio driver \"%s\" failed: %s\n", saved_env, SDL_GetError());
            return -1;
        }
    } else {
        static const char *const k_live_drivers[] = {"pulseaudio", "alsa", "sndio", "dsp"};
        for (size_t i = 0; i < sizeof(k_live_drivers) / sizeof(k_live_drivers[0]); i++) {
            int rc = probe_open_audio_driver(k_live_drivers[i], g_cfg.sample_rate_hz,
                                             g_cfg.channels, g_cfg.buffer_frames);
            if (rc == 0) {
                unsetenv("SDL_AUDIODRIVER");
                g_sdl_audio_owned = 1;
                snprintf(g_driver_name, sizeof(g_driver_name), "%s",
                         SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : k_live_drivers[i]);
                return 0;
            }
        }
        unsetenv("SDL_AUDIODRIVER");
        if (g_cfg.backend == M4_AUDIO_SDL2_LIVE) {
            fprintf(stderr, "[M4] No live SDL2 audio device available (%s)\n", SDL_GetError());
            return -1;
        }
    }

    /* Fallback cleanly to SDL2 dummy driver when running headless (e.g. Docker/CI) */
    int rc = probe_open_audio_driver("dummy", g_cfg.sample_rate_hz, g_cfg.channels, g_cfg.buffer_frames);
    if (had_env) setenv("SDL_AUDIODRIVER", saved_env, 1);
    else unsetenv("SDL_AUDIODRIVER");
    if (rc == 0) {
        g_sdl_audio_owned = 1;
        snprintf(g_driver_name, sizeof(g_driver_name), "dummy");
        return 0;
    }
    return -1;
}

/* --------------------------------------------------------------------------
 * OpenSL ES Interface Vtable Methods (ABI_SOFTFP)
 * -------------------------------------------------------------------------- */
static ABI_SOFTFP SLresult sl_obj_realize(SLObjectItf self, SLboolean async) {
    (void)async;
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    ((m4_sl_obj_base_t *)self)->state = SL_OBJECT_STATE_REALIZED;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_obj_resume(SLObjectItf self, SLboolean async) {
    (void)self;
    (void)async;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_obj_get_state(SLObjectItf self, SLuint32 *pState) {
    if (!self || !pState) return SL_RESULT_PARAMETER_INVALID;
    *pState = ((m4_sl_obj_base_t *)self)->state;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_obj_reg_cb(SLObjectItf self, slObjectCallback_fn cb, void *pContext) {
    (void)self; (void)cb; (void)pContext;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP void sl_obj_abort_async(SLObjectItf self) { (void)self; }

static ABI_SOFTFP SLresult sl_obj_set_priority(SLObjectItf self, SLint32 p, SLboolean pre) {
    (void)self; (void)p; (void)pre;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_obj_get_priority(SLObjectItf self, SLint32 *p, SLboolean *pre) {
    (void)self;
    if (p) *p = 0;
    if (pre) *pre = SL_BOOLEAN_TRUE;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_obj_set_loss(SLObjectItf self, SLint16 n, SLInterfaceID *ids, SLboolean en) {
    (void)self; (void)n; (void)ids; (void)en;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_engine_obj_get_iface(SLObjectItf self, const SLInterfaceID iid, void *pInterface) {
    m4_sl_engine_t *eng = (m4_sl_engine_t *)self;
    if (!eng || !pInterface) return SL_RESULT_PARAMETER_INVALID;
    if (iid_match(iid, g_SL_IID_ENGINE)) {
        *(SLEngineItf *)pInterface = &eng->engine_iface.vptr;
        return SL_RESULT_SUCCESS;
    }
    if (iid_match(iid, g_SL_IID_OBJECT)) {
        *(SLObjectItf *)pInterface = self;
        return SL_RESULT_SUCCESS;
    }
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP void sl_engine_obj_destroy(SLObjectItf self) {
    free((m4_sl_engine_t *)self);
}

static ABI_SOFTFP SLresult sl_mix_obj_get_iface(SLObjectItf self, const SLInterfaceID iid, void *pInterface) {
    if (!self || !pInterface) return SL_RESULT_PARAMETER_INVALID;
    if (iid_match(iid, g_SL_IID_OBJECT) || iid_match(iid, g_SL_IID_OUTPUTMIX)) {
        *(SLObjectItf *)pInterface = self;
        return SL_RESULT_SUCCESS;
    }
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP void sl_mix_obj_destroy(SLObjectItf self) {
    free((m4_sl_outputmix_t *)self);
}

static void shutdown_player_resources(m4_sl_player_t *pl) {
    if (!pl) return;
    SDL_AudioDeviceID dev = 0;
    int need_join = 0;
    pthread_t tid;

    pthread_mutex_lock(&g_audio_mtx);
    pl->play_state = SL_PLAYSTATE_STOPPED;
    pl->cb_shutdown = 1;
    pl->queued_count = 0;
    pl->ring_used = 0;
    pl->pending_cbs = 0;
    dev = pl->sdl_dev;
    pl->sdl_dev = 0;
    if (pl->cb_thread_started) {
        need_join = 1;
        tid = pl->cb_thread;
        pl->cb_thread_started = 0;
    }
    unregister_player(pl);
    pthread_cond_broadcast(&g_cb_cond);
    pthread_mutex_unlock(&g_audio_mtx);

    if (dev) {
        SDL_PauseAudioDevice(dev, 1);
        SDL_CloseAudioDevice(dev);
    }
    if (need_join) {
        pthread_join(tid, NULL);
    }
}

static ABI_SOFTFP SLresult sl_player_obj_realize(SLObjectItf self, SLboolean async) {
    (void)async;
    m4_sl_player_t *pl = (m4_sl_player_t *)self;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;

    pthread_mutex_lock(&g_audio_mtx);
    if (pl->base.state == SL_OBJECT_STATE_REALIZED && pl->sdl_dev != 0) {
        pthread_mutex_unlock(&g_audio_mtx);
        return SL_RESULT_SUCCESS;
    }
    pthread_mutex_unlock(&g_audio_mtx);

    SDL_AudioSpec want;
    SDL_AudioSpec have;
    memset(&want, 0, sizeof(want));
    want.freq = pl->sample_rate > 0 ? pl->sample_rate : TALOS_DEFAULT_SAMPLE_RATE;
    want.format = AUDIO_S16LSB;
    want.channels = (Uint8)(pl->channels > 0 ? pl->channels : TALOS_DEFAULT_CHANNELS);
    want.samples = (Uint16)(g_cfg.buffer_frames > 0 ? g_cfg.buffer_frames : TALOS_DEFAULT_BUFFER_FRAMES);
    want.callback = sdl_audio_callback;
    want.userdata = pl;

    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (dev == 0) {
        fprintf(stderr, "[M4] SDL_OpenAudioDevice(%dHz, %dch) failed: %s\n",
                want.freq, want.channels, SDL_GetError());
        return SL_RESULT_RESOURCE_ERROR;
    }

    pthread_mutex_lock(&g_audio_mtx);
    if (!pl->cb_thread_started) {
        pl->cb_shutdown = 0;
        if (pthread_create(&pl->cb_thread, NULL, opensl_cb_thread_main, pl) != 0) {
            pthread_mutex_unlock(&g_audio_mtx);
            SDL_CloseAudioDevice(dev);
            return SL_RESULT_RESOURCE_ERROR;
        }
        pl->cb_thread_started = 1;
    }
    pl->sdl_dev = dev;
    pl->base.state = SL_OBJECT_STATE_REALIZED;
    register_player(pl);
    g_stats.sample_rate_hz = have.freq;
    g_stats.channels = have.channels;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_player_obj_get_iface(SLObjectItf self, const SLInterfaceID iid, void *pInterface) {
    m4_sl_player_t *pl = (m4_sl_player_t *)self;
    if (!pl || !pInterface) return SL_RESULT_PARAMETER_INVALID;
    if (iid_match(iid, g_SL_IID_PLAY)) {
        *(SLPlayItf *)pInterface = &pl->play_iface.vptr;
        return SL_RESULT_SUCCESS;
    }
    if (iid_match(iid, g_SL_IID_VOLUME)) {
        *(SLVolumeItf *)pInterface = &pl->vol_iface.vptr;
        return SL_RESULT_SUCCESS;
    }
    if (iid_match(iid, g_SL_IID_ANDROIDSIMPLEBUFFERQUEUE) || iid_match(iid, g_SL_IID_BUFFERQUEUE)) {
        *(SLAndroidSimpleBufferQueueItf *)pInterface = &pl->bq_iface.vptr;
        return SL_RESULT_SUCCESS;
    }
    if (iid_match(iid, g_SL_IID_ANDROIDCONFIGURATION)) {
        *(SLAndroidConfigurationItf *)pInterface = &pl->cfg_iface.vptr;
        return SL_RESULT_SUCCESS;
    }
    if (iid_match(iid, g_SL_IID_OBJECT)) {
        *(SLObjectItf *)pInterface = self;
        return SL_RESULT_SUCCESS;
    }
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP void sl_player_obj_destroy(SLObjectItf self) {
    m4_sl_player_t *pl = (m4_sl_player_t *)self;
    if (!pl) return;
    shutdown_player_resources(pl);
    free(pl);
}

/* SLPlayItf methods */
static ABI_SOFTFP SLresult sl_play_set_state(SLPlayItf self, SLuint32 state) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_play_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    if (state != SL_PLAYSTATE_STOPPED && state != SL_PLAYSTATE_PAUSED && state != SL_PLAYSTATE_PLAYING) {
        return SL_RESULT_PARAMETER_INVALID;
    }

    pthread_mutex_lock(&g_audio_mtx);
    pl->play_state = state;
    g_stats.play_state = (int)state;
    SDL_AudioDeviceID dev = pl->sdl_dev;
    if (state == SL_PLAYSTATE_STOPPED) {
        pl->pending_cbs = 0;
    } else if (state == SL_PLAYSTATE_PLAYING && pl->pending_cbs > 0) {
        pthread_cond_signal(&g_cb_cond);
    }
    pthread_mutex_unlock(&g_audio_mtx);

    if (dev) {
        SDL_PauseAudioDevice(dev, state == SL_PLAYSTATE_PLAYING ? 0 : 1);
    }
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_play_get_state(SLPlayItf self, SLuint32 *pState) {
    if (!self || !pState) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_play_iface_t *)self)->owner;
    pthread_mutex_lock(&g_audio_mtx);
    *pState = pl ? pl->play_state : SL_PLAYSTATE_STOPPED;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_play_get_duration(SLPlayItf self, SLmillisecond *pMsec) {
    (void)self;
    if (pMsec) *pMsec = 0xFFFFFFFFu;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_play_get_position(SLPlayItf self, SLmillisecond *pMsec) {
    if (!self || !pMsec) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_play_iface_t *)self)->owner;
    pthread_mutex_lock(&g_audio_mtx);
    uint64_t bps = (uint64_t)(pl ? pl->sample_rate : TALOS_DEFAULT_SAMPLE_RATE) * (uint64_t)(pl ? pl->channels : TALOS_DEFAULT_CHANNELS) * 2u;
    *pMsec = bps > 0 ? (SLmillisecond)((g_stats.bytes_played * 1000u) / bps) : 0u;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_play_reg_cb(SLPlayItf self, slPlayCallback_fn cb, void *ctx) {
    (void)self; (void)cb; (void)ctx;
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_play_set_mask(SLPlayItf self, SLuint32 m) { (void)self; (void)m; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_get_mask(SLPlayItf self, SLuint32 *m) { (void)self; if (m) *m = 0; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_set_marker(SLPlayItf self, SLmillisecond m) { (void)self; (void)m; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_clear_marker(SLPlayItf self) { (void)self; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_get_marker(SLPlayItf self, SLmillisecond *m) { (void)self; if (m) *m = 0; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_set_period(SLPlayItf self, SLmillisecond m) { (void)self; (void)m; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_play_get_period(SLPlayItf self, SLmillisecond *m) { (void)self; if (m) *m = 1000u; return SL_RESULT_SUCCESS; }

/* SLVolumeItf methods */
static ABI_SOFTFP SLresult sl_vol_set_level(SLVolumeItf self, SLmillibel level) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_volume_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    pthread_mutex_lock(&g_audio_mtx);
    pl->volume_mb = level;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_vol_get_level(SLVolumeItf self, SLmillibel *pLevel) {
    if (!self || !pLevel) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_volume_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    pthread_mutex_lock(&g_audio_mtx);
    *pLevel = pl->volume_mb;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_vol_get_max(SLVolumeItf self, SLmillibel *pMax) {
    (void)self;
    if (!pMax) return SL_RESULT_PARAMETER_INVALID;
    *pMax = 0;
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_vol_set_mute(SLVolumeItf self, SLboolean mute) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_volume_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    pthread_mutex_lock(&g_audio_mtx);
    pl->vol_mute = mute ? SL_BOOLEAN_TRUE : SL_BOOLEAN_FALSE;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_vol_get_mute(SLVolumeItf self, SLboolean *pMute) {
    if (!self || !pMute) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_volume_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    pthread_mutex_lock(&g_audio_mtx);
    *pMute = pl->vol_mute;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}
static ABI_SOFTFP SLresult sl_vol_en_stereo(SLVolumeItf self, SLboolean en) { (void)self; (void)en; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_vol_is_stereo(SLVolumeItf self, SLboolean *en) { (void)self; if (en) *en = SL_BOOLEAN_FALSE; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_vol_set_stereo(SLVolumeItf self, SLpermille p) { (void)self; (void)p; return SL_RESULT_SUCCESS; }
static ABI_SOFTFP SLresult sl_vol_get_stereo(SLVolumeItf self, SLpermille *p) { (void)self; if (p) *p = 0; return SL_RESULT_SUCCESS; }

/* SLAndroidSimpleBufferQueueItf methods */
static ABI_SOFTFP SLresult sl_bq_enqueue(SLAndroidSimpleBufferQueueItf self, const void *pBuffer, SLuint32 size) {
    if (!self || (!pBuffer && size > 0)) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_bq_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    if (size == 0) return SL_RESULT_SUCCESS;

    pthread_mutex_lock(&g_audio_mtx);
    if (pl->queued_count >= M4_MAX_QUEUE_SLOTS ||
        (size_t)size > (M4_PCM_RING_CAP - pl->ring_used)) {
        pthread_mutex_unlock(&g_audio_mtx);
        return SL_RESULT_BUFFER_INSUFFICIENT;
    }
    const uint8_t *src = (const uint8_t *)pBuffer;
    size_t first = M4_PCM_RING_CAP - pl->ring_w;
    if (first > (size_t)size) first = (size_t)size;
    memcpy(pl->ring + pl->ring_w, src, first);
    if ((size_t)size > first) {
        memcpy(pl->ring, src + first, (size_t)size - first);
    }
    pl->ring_w = (pl->ring_w + (size_t)size) % M4_PCM_RING_CAP;
    pl->ring_used += (size_t)size;

    pl->slot_sizes[pl->slot_tail] = size;
    pl->slot_tail = (pl->slot_tail + 1u) % M4_MAX_QUEUE_SLOTS;
    pl->queued_count++;

    g_stats.enqueue_count++;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_bq_clear(SLAndroidSimpleBufferQueueItf self) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_bq_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;

    pthread_mutex_lock(&g_audio_mtx);
    pl->ring_r = 0;
    pl->ring_w = 0;
    pl->ring_used = 0;
    pl->slot_head = 0;
    pl->slot_tail = 0;
    pl->queued_count = 0;
    pl->consumed_bytes = 0;
    pl->pending_cbs = 0;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_bq_get_state(SLAndroidSimpleBufferQueueItf self,
                                           SLAndroidSimpleBufferQueueState_t *pState) {
    if (!self || !pState) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_bq_iface_t *)self)->owner;
    pthread_mutex_lock(&g_audio_mtx);
    pState->count = pl ? pl->queued_count : 0u;
    pState->index = pl ? pl->completed_index : 0u;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_bq_reg_cb(SLAndroidSimpleBufferQueueItf self,
                                        slAndroidSimpleBufferQueueCallback_fn cb,
                                        void *pContext) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_bq_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;

    pthread_mutex_lock(&g_audio_mtx);
    pl->bq_cb = cb;
    pl->bq_ctx = pContext;
    pthread_mutex_unlock(&g_audio_mtx);
    return SL_RESULT_SUCCESS;
}

/* SLAndroidConfigurationItf methods */
static ABI_SOFTFP SLresult sl_and_set_cfg(SLAndroidConfigurationItf self, const SLchar *key,
                                          const void *val, SLuint32 val_sz) {
    if (!self) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_cfg_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    if (key && strcmp((const char *)key, "androidPlaybackStreamType") == 0 &&
        val && val_sz >= sizeof(SLint32)) {
        pthread_mutex_lock(&g_audio_mtx);
        pl->stream_type = *(const SLint32 *)val;
        pthread_mutex_unlock(&g_audio_mtx);
    }
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_and_get_cfg(SLAndroidConfigurationItf self, const SLchar *key,
                                          SLuint32 *pValSz, void *val) {
    if (!self || !pValSz) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_player_t *pl = ((m4_cfg_iface_t *)self)->owner;
    if (!pl) return SL_RESULT_PARAMETER_INVALID;
    if (key && strcmp((const char *)key, "androidPlaybackStreamType") == 0) {
        pthread_mutex_lock(&g_audio_mtx);
        SLint32 stype = pl->stream_type;
        pthread_mutex_unlock(&g_audio_mtx);
        if (val && *pValSz >= sizeof(SLint32)) {
            *(SLint32 *)val = stype;
        }
        *pValSz = sizeof(SLint32);
        return SL_RESULT_SUCCESS;
    }
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

/* --------------------------------------------------------------------------
 * Static Vtables & Engine Creation Methods
 * -------------------------------------------------------------------------- */
static const struct SLObjectItf_ k_engine_obj_vtable = {
    sl_obj_realize, sl_obj_resume, sl_obj_get_state, sl_engine_obj_get_iface,
    sl_obj_reg_cb, sl_obj_abort_async, sl_engine_obj_destroy,
    sl_obj_set_priority, sl_obj_get_priority, sl_obj_set_loss
};

static const struct SLObjectItf_ k_mix_obj_vtable = {
    sl_obj_realize, sl_obj_resume, sl_obj_get_state, sl_mix_obj_get_iface,
    sl_obj_reg_cb, sl_obj_abort_async, sl_mix_obj_destroy,
    sl_obj_set_priority, sl_obj_get_priority, sl_obj_set_loss
};

static const struct SLObjectItf_ k_player_obj_vtable = {
    sl_player_obj_realize, sl_obj_resume, sl_obj_get_state, sl_player_obj_get_iface,
    sl_obj_reg_cb, sl_obj_abort_async, sl_player_obj_destroy,
    sl_obj_set_priority, sl_obj_get_priority, sl_obj_set_loss
};

static const struct SLPlayItf_ k_play_vtable = {
    sl_play_set_state, sl_play_get_state, sl_play_get_duration, sl_play_get_position,
    sl_play_reg_cb, sl_play_set_mask, sl_play_get_mask, sl_play_set_marker,
    sl_play_clear_marker, sl_play_get_marker, sl_play_set_period, sl_play_get_period
};

static const struct SLVolumeItf_ k_volume_vtable = {
    sl_vol_set_level, sl_vol_get_level, sl_vol_get_max, sl_vol_set_mute,
    sl_vol_get_mute, sl_vol_en_stereo, sl_vol_is_stereo, sl_vol_set_stereo,
    sl_vol_get_stereo
};

static const struct SLAndroidSimpleBufferQueueItf_ k_bq_vtable = {
    sl_bq_enqueue, sl_bq_clear, sl_bq_get_state, sl_bq_reg_cb
};

static const struct SLAndroidConfigurationItf_ k_cfg_vtable = {
    sl_and_set_cfg, sl_and_get_cfg
};

static ABI_SOFTFP SLresult sl_eng_unsupported_create(SLEngineItf self, SLObjectItf *pDev,
                                                     SLuint32 a, SLuint32 b,
                                                     const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)pDev; (void)a; (void)b; (void)ids; (void)req;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_create_audio_player(SLEngineItf self, SLObjectItf *pPlayer,
                                                      SLDataSource_t *pAudioSrc, SLDataSink_t *pAudioSnk,
                                                      SLuint32 numIfaces, const SLInterfaceID *pIds,
                                                      const SLboolean *pReq) {
    (void)self; (void)pAudioSnk; (void)numIfaces; (void)pIds; (void)pReq;
    if (!pPlayer) return SL_RESULT_PARAMETER_INVALID;

    int rate = g_cfg.sample_rate_hz > 0 ? g_cfg.sample_rate_hz : TALOS_DEFAULT_SAMPLE_RATE;
    int ch = g_cfg.channels > 0 ? g_cfg.channels : TALOS_DEFAULT_CHANNELS;
    if (pAudioSrc && pAudioSrc->pFormat) {
        const SLDataFormat_PCM_t *pcm = (const SLDataFormat_PCM_t *)pAudioSrc->pFormat;
        if (pcm->formatType == SL_DATAFORMAT_PCM) {
            if (pcm->samplesPerSec >= 8000000u && pcm->samplesPerSec <= 96000000u) {
                rate = (int)(pcm->samplesPerSec / 1000u);
            }
            if (pcm->numChannels >= 1u && pcm->numChannels <= 2u) {
                ch = (int)pcm->numChannels;
            }
        }
    }

    m4_sl_player_t *pl = (m4_sl_player_t *)calloc(1, sizeof(*pl));
    if (!pl) return SL_RESULT_MEMORY_FAILURE;

    pl->base.obj_vptr = &k_player_obj_vtable;
    pl->base.state = SL_OBJECT_STATE_UNREALIZED;
    pl->play_iface.vptr = &k_play_vtable;
    pl->play_iface.owner = pl;
    pl->vol_iface.vptr = &k_volume_vtable;
    pl->vol_iface.owner = pl;
    pl->bq_iface.vptr = &k_bq_vtable;
    pl->bq_iface.owner = pl;
    pl->cfg_iface.vptr = &k_cfg_vtable;
    pl->cfg_iface.owner = pl;

    pl->play_state = SL_PLAYSTATE_STOPPED;
    pl->stream_type = 3; /* STREAM_MUSIC */
    pl->sample_rate = rate;
    pl->channels = ch;

    *pPlayer = &pl->base.obj_vptr;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_eng_create_audio_recorder(SLEngineItf self, SLObjectItf *pRecorder,
                                                        SLDataSource_t *pAudioSrc, SLDataSink_t *pAudioSnk,
                                                        SLuint32 numIfaces, const SLInterfaceID *pIds,
                                                        const SLboolean *pReq) {
    (void)self; (void)pAudioSrc; (void)pAudioSnk; (void)numIfaces; (void)pIds; (void)pReq;
    if (pRecorder) *pRecorder = NULL;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_create_midi(SLEngineItf self, SLObjectItf *pPlayer,
                                              void *a, void *b, void *c, void *d, void *e,
                                              SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)pPlayer; (void)a; (void)b; (void)c; (void)d; (void)e; (void)n; (void)ids; (void)req;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_create_simple(SLEngineItf self, SLObjectItf *pObj,
                                                SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)pObj; (void)n; (void)ids; (void)req;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_create_output_mix(SLEngineItf self, SLObjectItf *pMix,
                                                    SLuint32 n, const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)n; (void)ids; (void)req;
    if (!pMix) return SL_RESULT_PARAMETER_INVALID;
    m4_sl_outputmix_t *mix = (m4_sl_outputmix_t *)calloc(1, sizeof(*mix));
    if (!mix) return SL_RESULT_MEMORY_FAILURE;
    mix->base.obj_vptr = &k_mix_obj_vtable;
    mix->base.state = SL_OBJECT_STATE_UNREALIZED;
    *pMix = &mix->base.obj_vptr;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_eng_create_meta(SLEngineItf self, SLObjectItf *pExt,
                                              SLDataSource_t *src, SLuint32 n,
                                              const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)pExt; (void)src; (void)n; (void)ids; (void)req;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_create_ext(SLEngineItf self, SLObjectItf *pObj, void *params,
                                             SLuint32 oid, SLuint32 n,
                                             const SLInterfaceID *ids, const SLboolean *req) {
    (void)self; (void)pObj; (void)params; (void)oid; (void)n; (void)ids; (void)req;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_query_num_ifaces(SLEngineItf self, SLuint32 oid, SLuint32 *pNum) {
    (void)self; (void)oid;
    if (pNum) *pNum = 0;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_eng_query_iface(SLEngineItf self, SLuint32 oid, SLuint32 idx, SLInterfaceID *pId) {
    (void)self; (void)oid; (void)idx; (void)pId;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_query_num_ext(SLEngineItf self, SLuint32 *pNum) {
    (void)self;
    if (pNum) *pNum = 0;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult sl_eng_query_ext(SLEngineItf self, SLuint32 idx, SLchar *pName, SLint16 *pLen) {
    (void)self; (void)idx; (void)pName; (void)pLen;
    return SL_RESULT_FEATURE_UNSUPPORTED;
}

static ABI_SOFTFP SLresult sl_eng_is_ext_supported(SLEngineItf self, const SLchar *pName, SLboolean *pSup) {
    (void)self; (void)pName;
    if (pSup) *pSup = SL_BOOLEAN_FALSE;
    return SL_RESULT_SUCCESS;
}

static const struct SLEngineItf_ k_engine_vtable = {
    sl_eng_unsupported_create,
    sl_eng_unsupported_create,
    sl_eng_create_audio_player,
    sl_eng_create_audio_recorder,
    sl_eng_create_midi,
    sl_eng_create_simple,
    sl_eng_create_simple,
    sl_eng_create_output_mix,
    sl_eng_create_meta,
    sl_eng_create_ext,
    sl_eng_query_num_ifaces,
    sl_eng_query_iface,
    sl_eng_query_num_ext,
    sl_eng_query_ext,
    sl_eng_is_ext_supported
};

static ABI_SOFTFP SLresult m4_slCreateEngine(SLObjectItf *pEngine,
                                             SLuint32 numOptions,
                                             const SLEngineOption_t *pEngineOptions,
                                             SLuint32 numInterfaces,
                                             const SLInterfaceID *pInterfaceIds,
                                             const SLboolean *pInterfaceRequired) {
    (void)numOptions; (void)pEngineOptions; (void)numInterfaces;
    (void)pInterfaceIds; (void)pInterfaceRequired;
    if (!pEngine) return SL_RESULT_PARAMETER_INVALID;

    m4_sl_engine_t *eng = (m4_sl_engine_t *)calloc(1, sizeof(*eng));
    if (!eng) return SL_RESULT_MEMORY_FAILURE;
    eng->base.obj_vptr = &k_engine_obj_vtable;
    eng->base.state = SL_OBJECT_STATE_UNREALIZED;
    eng->engine_iface.vptr = &k_engine_vtable;
    eng->engine_iface.owner = eng;
    *pEngine = &eng->base.obj_vptr;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult m4_slQueryNumSupportedEngineInterfaces(SLuint32 *pNum) {
    if (!pNum) return SL_RESULT_PARAMETER_INVALID;
    *pNum = 2u;
    return SL_RESULT_SUCCESS;
}

static ABI_SOFTFP SLresult m4_slQuerySupportedEngineInterfaces(SLuint32 idx, SLInterfaceID *pId) {
    if (!pId) return SL_RESULT_PARAMETER_INVALID;
    if (idx == 0u) { *pId = g_SL_IID_OBJECT; return SL_RESULT_SUCCESS; }
    if (idx == 1u) { *pId = g_SL_IID_ENGINE; return SL_RESULT_SUCCESS; }
    return SL_RESULT_PARAMETER_INVALID;
}

/* --------------------------------------------------------------------------
 * Public M4 API
 * -------------------------------------------------------------------------- */
uintptr_t m4_audio_lookup_opensl(const char *symbol) {
    if (!symbol || !*symbol) return 0;

    static const so_default_dynlib k_opensl_syms[] = {
        {"slCreateEngine",                        (uintptr_t)m4_slCreateEngine},
        {"slQueryNumSupportedEngineInterfaces",   (uintptr_t)m4_slQueryNumSupportedEngineInterfaces},
        {"slQuerySupportedEngineInterfaces",      (uintptr_t)m4_slQuerySupportedEngineInterfaces},
        {"SL_IID_NULL",                           (uintptr_t)&g_SL_IID_NULL},
        {"SL_IID_OBJECT",                         (uintptr_t)&g_SL_IID_OBJECT},
        {"SL_IID_ENGINE",                         (uintptr_t)&g_SL_IID_ENGINE},
        {"SL_IID_OUTPUTMIX",                      (uintptr_t)&g_SL_IID_OUTPUTMIX},
        {"SL_IID_PLAY",                           (uintptr_t)&g_SL_IID_PLAY},
        {"SL_IID_VOLUME",                         (uintptr_t)&g_SL_IID_VOLUME},
        {"SL_IID_BUFFERQUEUE",                    (uintptr_t)&g_SL_IID_BUFFERQUEUE},
        {"SL_IID_ANDROIDSIMPLEBUFFERQUEUE",       (uintptr_t)&g_SL_IID_ANDROIDSIMPLEBUFFERQUEUE},
        {"SL_IID_ANDROIDCONFIGURATION",           (uintptr_t)&g_SL_IID_ANDROIDCONFIGURATION},
        {"SL_IID_RECORD",                         (uintptr_t)&g_SL_IID_RECORD},
    };

    for (size_t i = 0; i < sizeof(k_opensl_syms) / sizeof(k_opensl_syms[0]); i++) {
        if (strcmp(k_opensl_syms[i].symbol, symbol) == 0) {
            return k_opensl_syms[i].func;
        }
    }
    return 0;
}

int m4_audio_init(const m4_audio_config_t *cfg) {
    if (g_initialized) {
        m4_audio_shutdown();
    }
    memset(&g_cfg, 0, sizeof(g_cfg));
    g_cfg.backend = cfg ? cfg->backend : M4_AUDIO_AUTO;
    g_cfg.sample_rate_hz = (cfg && cfg->sample_rate_hz > 0) ? cfg->sample_rate_hz : TALOS_DEFAULT_SAMPLE_RATE;
    g_cfg.channels = (cfg && cfg->channels > 0) ? cfg->channels : TALOS_DEFAULT_CHANNELS;
    g_cfg.buffer_frames = (cfg && cfg->buffer_frames > 0) ? cfg->buffer_frames : TALOS_DEFAULT_BUFFER_FRAMES;
    g_cfg.muted = cfg ? cfg->muted : 0;

    m4_audio_reset_stats();
    pthread_mutex_lock(&g_audio_mtx);
    g_muted = g_cfg.muted ? 1 : 0;
    pthread_mutex_unlock(&g_audio_mtx);

    if (g_cfg.backend == M4_AUDIO_DISABLED) {
        abi_dlsym_set_opensl_resolver(NULL);
        snprintf(g_driver_name, sizeof(g_driver_name), "disabled");
        g_initialized = 0;
        return 0;
    }

    if (init_sdl_audio_subsystem() != 0) {
        abi_dlsym_set_opensl_resolver(NULL);
        return -1;
    }

    abi_dlsym_set_opensl_resolver(m4_audio_lookup_opensl);
    m4_sound_init();
    g_initialized = 1;
    return 0;
}

void m4_audio_shutdown(void) {
    abi_dlsym_set_opensl_resolver(NULL);

    for (;;) {
        m4_sl_player_t *pl = NULL;
        pthread_mutex_lock(&g_audio_mtx);
        for (size_t i = 0; i < M4_MAX_PLAYERS; i++) {
            if (g_players[i]) {
                pl = g_players[i];
                break;
            }
        }
        pthread_mutex_unlock(&g_audio_mtx);
        if (!pl) break;
        shutdown_player_resources(pl);
    }

    /* Close the host file mixer device before SDL tears down the audio subsystem. */
    m4_sound_shutdown();

    if (g_sdl_audio_owned) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        g_sdl_audio_owned = 0;
    }
    snprintf(g_driver_name, sizeof(g_driver_name), "uninitialized");
    g_initialized = 0;
}

int m4_audio_is_initialized(void) {
    return g_initialized;
}

void m4_audio_set_muted(int muted) {
    pthread_mutex_lock(&g_audio_mtx);
    g_muted = muted ? 1 : 0;
    pthread_mutex_unlock(&g_audio_mtx);
}

int m4_audio_is_muted(void) {
    pthread_mutex_lock(&g_audio_mtx);
    int m = g_muted;
    pthread_mutex_unlock(&g_audio_mtx);
    return m;
}

const char *m4_audio_get_driver_name(void) {
    return g_driver_name;
}

void m4_audio_get_stats(m4_audio_stats_t *out_stats) {
    if (!out_stats) return;
    pthread_mutex_lock(&g_audio_mtx);
    *out_stats = g_stats;
    pthread_mutex_unlock(&g_audio_mtx);
}

void m4_audio_reset_stats(void) {
    pthread_mutex_lock(&g_audio_mtx);
    memset(&g_stats, 0, sizeof(g_stats));
    g_stats.sample_rate_hz = g_cfg.sample_rate_hz > 0 ? g_cfg.sample_rate_hz : TALOS_DEFAULT_SAMPLE_RATE;
    g_stats.channels = g_cfg.channels > 0 ? g_cfg.channels : TALOS_DEFAULT_CHANNELS;
    g_stats.play_state = (int)SL_PLAYSTATE_STOPPED;
    pthread_mutex_unlock(&g_audio_mtx);
}

void m4_read_process_memory_kb(uint64_t *out_vm_rss_kb, uint64_t *out_vm_hwm_kb) {
    uint64_t rss = 0, hwm = 0;
    FILE *fp = fopen("/proc/self/status", "r");
    if (fp) {
        char line[256];
        while (fgets(line, sizeof(line), fp)) {
            unsigned long val = 0;
            if (sscanf(line, "VmRSS: %lu kB", &val) == 1) rss = (uint64_t)val;
            else if (sscanf(line, "VmHWM: %lu kB", &val) == 1) hwm = (uint64_t)val;
        }
        fclose(fp);
    }
    if (out_vm_rss_kb) *out_vm_rss_kb = rss;
    if (out_vm_hwm_kb) *out_vm_hwm_kb = hwm;
}
