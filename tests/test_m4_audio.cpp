#include "jni/android_classes_m2.hpp"
#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/m2_runtime.h"
#include "loader/m3_graphics.h"
#include "loader/m4_audio.h"
#include "loader/m4_sound.h"
#include "loader/so_util.h"
#include "test_util.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <jni.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <zlib.h>

namespace {

/* Minimal C ABI mirrors matching guest OpenSL ES 1.0.1 callers */
typedef uint32_t sl_uint32;
typedef int32_t  sl_int32;
typedef int16_t  sl_int16;
typedef sl_uint32 sl_bool;
typedef sl_uint32 sl_res;
typedef const void *sl_iid;

struct SLDataLocBQ {
    sl_uint32 locatorType;
    sl_uint32 numBuffers;
};
struct SLDataFmtPCM {
    sl_uint32 formatType;
    sl_uint32 numChannels;
    sl_uint32 samplesPerSec;
    sl_uint32 bitsPerSample;
    sl_uint32 containerSize;
    sl_uint32 channelMask;
    sl_uint32 endianness;
};
struct SLDataSrc {
    void *pLocator;
    void *pFormat;
};
struct SLDataSnk {
    void *pLocator;
    void *pFormat;
};

struct SLObjectVtbl {
    sl_res (ABI_SOFTFP *Realize)(void *self, sl_bool async);
    sl_res (ABI_SOFTFP *Resume)(void *self, sl_bool async);
    sl_res (ABI_SOFTFP *GetState)(void *self, sl_uint32 *state);
    sl_res (ABI_SOFTFP *GetInterface)(void *self, sl_iid iid, void *iface);
    sl_res (ABI_SOFTFP *RegisterCallback)(void *self, void *cb, void *ctx);
    void   (ABI_SOFTFP *AbortAsyncOperation)(void *self);
    void   (ABI_SOFTFP *Destroy)(void *self);
};

struct SLEngineVtbl {
    void *pad0;
    void *pad1;
    sl_res (ABI_SOFTFP *CreateAudioPlayer)(void *self, void **pPlayer, void *src, void *snk,
                                           sl_uint32 n, const sl_iid *ids, const sl_bool *req);
    void *pad3;
    void *pad4;
    void *pad5;
    void *pad6;
    sl_res (ABI_SOFTFP *CreateOutputMix)(void *self, void **pMix, sl_uint32 n,
                                         const sl_iid *ids, const sl_bool *req);
};

struct SLPlayVtbl {
    sl_res (ABI_SOFTFP *SetPlayState)(void *self, sl_uint32 state);
    sl_res (ABI_SOFTFP *GetPlayState)(void *self, sl_uint32 *state);
    sl_res (ABI_SOFTFP *GetDuration)(void *self, sl_uint32 *ms);
    sl_res (ABI_SOFTFP *GetPosition)(void *self, sl_uint32 *ms);
};

struct SLVolVtbl {
    sl_res (ABI_SOFTFP *SetVolumeLevel)(void *self, sl_int16 level);
    sl_res (ABI_SOFTFP *GetVolumeLevel)(void *self, sl_int16 *level);
    sl_res (ABI_SOFTFP *GetMaxVolumeLevel)(void *self, sl_int16 *maxLevel);
    sl_res (ABI_SOFTFP *SetMute)(void *self, sl_bool mute);
    sl_res (ABI_SOFTFP *GetMute)(void *self, sl_bool *mute);
};

struct SLBQVtbl {
    sl_res (ABI_SOFTFP *Enqueue)(void *self, const void *buf, sl_uint32 size);
    sl_res (ABI_SOFTFP *Clear)(void *self);
    sl_res (ABI_SOFTFP *GetState)(void *self, sl_uint32 out[2]);
    sl_res (ABI_SOFTFP *RegisterCallback)(void *self, void *cb, void *ctx);
};

struct SLCfgVtbl {
    sl_res (ABI_SOFTFP *SetConfiguration)(void *self, const char *key, const void *val, sl_uint32 sz);
    sl_res (ABI_SOFTFP *GetConfiguration)(void *self, const char *key, sl_uint32 *sz, void *val);
};

struct ToneContext {
    int16_t           bufs[2][1024]; /* 512 stereo frames per buffer = 2048 bytes */
    int               cur_buf = 0;
    uint32_t          phase = 0;
    std::atomic<int>  cb_hits{0};
};

void ABI_SOFTFP test_bq_callback(void *caller, void *pctx) {
    auto *ctx = (ToneContext *)pctx;
    int idx = ctx->cur_buf & 1;
    ctx->cur_buf++;

    int16_t *pcm = ctx->bufs[idx];
    for (int i = 0; i < 512; i++) {
        double t = (double)(ctx->phase + (uint32_t)i) / 44100.0;
        int16_t v = (int16_t)(std::sin(2.0 * 3.141592653589793 * 440.0 * t) * 12000.0);
        pcm[i * 2 + 0] = v;
        pcm[i * 2 + 1] = v;
    }
    ctx->phase += 512u;
    ctx->cb_hits.fetch_add(1);

    const auto *vt = *(const SLBQVtbl *const *)caller;
    TEST_CHECK(vt->Enqueue(caller, pcm, sizeof(ctx->bufs[idx])) == 0);
}

void test_opensl_abi_and_sdl2_streaming(void) {
    /* Inactive before m4_audio_init */
    TEST_CHECK(abi_dlopen("libOpenSLES.so", 0) == nullptr);

    m4_audio_config_t acfg{};
    acfg.backend = M4_AUDIO_SDL2_DUMMY;
    acfg.sample_rate_hz = 44100;
    acfg.channels = 2;
    acfg.buffer_frames = 512;
    acfg.muted = 0;
    TEST_CHECK(m4_audio_init(&acfg) == 0);
    TEST_CHECK(m4_audio_is_initialized() == 1);
    TEST_CHECK(std::strcmp(m4_audio_get_driver_name(), "dummy") == 0);

    void *hsl = abi_dlopen("libOpenSLES.so", 0);
    TEST_CHECK(hsl != nullptr);

    typedef sl_res (ABI_SOFTFP *pfn_slCreateEngine)(void **, sl_uint32, const void *,
                                                    sl_uint32, const sl_iid *, const sl_bool *);
    auto fn_create = (pfn_slCreateEngine)abi_dlsym(hsl, "slCreateEngine");
    auto *p_iid_engine = (const sl_iid *)abi_dlsym(hsl, "SL_IID_ENGINE");
    auto *p_iid_play = (const sl_iid *)abi_dlsym(hsl, "SL_IID_PLAY");
    auto *p_iid_vol = (const sl_iid *)abi_dlsym(hsl, "SL_IID_VOLUME");
    auto *p_iid_bq = (const sl_iid *)abi_dlsym(hsl, "SL_IID_ANDROIDSIMPLEBUFFERQUEUE");
    auto *p_iid_cfg = (const sl_iid *)abi_dlsym(hsl, "SL_IID_ANDROIDCONFIGURATION");
    TEST_CHECK(fn_create && p_iid_engine && p_iid_play && p_iid_vol && p_iid_bq && p_iid_cfg);
    TEST_CHECK(*p_iid_engine != nullptr && *p_iid_play != nullptr && *p_iid_bq != nullptr);
    /* Non-OpenSL symbols must not leak through HANDLE_LIBOPENSLES */
    TEST_CHECK(abi_dlsym(hsl, "eglGetDisplay") == nullptr);
    TEST_CHECK(abi_dlsym(hsl, "printf") == nullptr);

    void *eng_obj = nullptr;
    TEST_CHECK(fn_create(&eng_obj, 0, nullptr, 0, nullptr, nullptr) == 0 && eng_obj != nullptr);
    const auto *eng_obj_vt = *(const SLObjectVtbl *const *)eng_obj;
    TEST_CHECK(eng_obj_vt->Realize(eng_obj, 0) == 0);

    void *eng_itf = nullptr;
    TEST_CHECK(eng_obj_vt->GetInterface(eng_obj, *p_iid_engine, &eng_itf) == 0 && eng_itf != nullptr);
    const auto *eng_vt = *(const SLEngineVtbl *const *)eng_itf;

    void *mix_obj = nullptr;
    TEST_CHECK(eng_vt->CreateOutputMix(eng_itf, &mix_obj, 0, nullptr, nullptr) == 0 && mix_obj != nullptr);
    const auto *mix_obj_vt = *(const SLObjectVtbl *const *)mix_obj;
    TEST_CHECK(mix_obj_vt->Realize(mix_obj, 0) == 0);

    SLDataLocBQ loc{0x800007BDu, 2};
    SLDataFmtPCM fmt{2, 2, 44100000u, 16, 16, 0x3u, 2};
    SLDataSrc src{&loc, &fmt};
    SLDataLocBQ snk_loc{4, 0};
    SLDataSnk snk{&snk_loc, nullptr};
    sl_iid ifaces[3] = {*p_iid_bq, *p_iid_cfg, *p_iid_vol};
    sl_bool req[3] = {1, 0, 0};

    void *pl_obj = nullptr;
    TEST_CHECK(eng_vt->CreateAudioPlayer(eng_itf, &pl_obj, &src, &snk, 3, ifaces, req) == 0 && pl_obj != nullptr);
    const auto *pl_obj_vt = *(const SLObjectVtbl *const *)pl_obj;

    void *cfg_itf = nullptr;
    TEST_CHECK(pl_obj_vt->GetInterface(pl_obj, *p_iid_cfg, &cfg_itf) == 0 && cfg_itf != nullptr);
    const auto *cfg_vt = *(const SLCfgVtbl *const *)cfg_itf;
    sl_int32 stype = 3;
    TEST_CHECK(cfg_vt->SetConfiguration(cfg_itf, "androidPlaybackStreamType", &stype, sizeof(stype)) == 0);

    TEST_CHECK(pl_obj_vt->Realize(pl_obj, 0) == 0);

    void *play_itf = nullptr;
    void *vol_itf = nullptr;
    void *bq_itf = nullptr;
    TEST_CHECK(pl_obj_vt->GetInterface(pl_obj, *p_iid_play, &play_itf) == 0 && play_itf != nullptr);
    TEST_CHECK(pl_obj_vt->GetInterface(pl_obj, *p_iid_vol, &vol_itf) == 0 && vol_itf != nullptr);
    TEST_CHECK(pl_obj_vt->GetInterface(pl_obj, *p_iid_bq, &bq_itf) == 0 && bq_itf != nullptr);

    const auto *play_vt = *(const SLPlayVtbl *const *)play_itf;
    const auto *vol_vt = *(const SLVolVtbl *const *)vol_itf;
    const auto *bq_vt = *(const SLBQVtbl *const *)bq_itf;

    ToneContext tctx;
    TEST_CHECK(bq_vt->RegisterCallback(bq_itf, (void *)test_bq_callback, &tctx) == 0);

    /* Enqueue two initial sine buffers cleanly before starting playback */
    test_bq_callback(bq_itf, &tctx);
    test_bq_callback(bq_itf, &tctx);
    tctx.cb_hits.store(0);

    /* SL_IID_BUFFERQUEUE alias must also resolve buffer queue interface */
    auto *p_iid_bq_std = (const sl_iid *)abi_dlsym(hsl, "SL_IID_BUFFERQUEUE");
    void *bq_itf2 = nullptr;
    TEST_CHECK(p_iid_bq_std && *p_iid_bq_std);
    TEST_CHECK(pl_obj_vt->GetInterface(pl_obj, *p_iid_bq_std, &bq_itf2) == 0 && bq_itf2 == bq_itf);

    TEST_CHECK(play_vt->SetPlayState(play_itf, 3 /* SL_PLAYSTATE_PLAYING */) == 0);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    m4_audio_stats_t ast{};
    while (std::chrono::steady_clock::now() < deadline) {
        m4_audio_get_stats(&ast);
        if (tctx.cb_hits.load() >= 4 && ast.bytes_played >= 8192) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    m4_audio_get_stats(&ast);
    TEST_CHECK(tctx.cb_hits.load() >= 4);
    TEST_CHECK(ast.enqueue_count >= 6);
    TEST_CHECK(ast.callback_count >= 4);
    TEST_CHECK(ast.bytes_played >= 8192);
    TEST_CHECK(ast.peak_abs_sample >= 10000);
    TEST_CHECK(ast.underrun_count == 0);

    /* Verify PAUSED -> PLAYING resumes pending callbacks without stalling */
    TEST_CHECK(play_vt->SetPlayState(play_itf, 2 /* PAUSED */) == 0);
    int cbs_at_pause = tctx.cb_hits.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    TEST_CHECK(play_vt->SetPlayState(play_itf, 3 /* PLAYING */) == 0);
    auto resume_dl = std::chrono::steady_clock::now() + std::chrono::milliseconds(800);
    while (std::chrono::steady_clock::now() < resume_dl) {
        if (tctx.cb_hits.load() >= cbs_at_pause + 2) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    TEST_CHECK(tctx.cb_hits.load() >= cbs_at_pause + 2);

    /* Verify mute toggle API and SLVolumeItf mute state */
    m4_audio_set_muted(1);
    TEST_CHECK(m4_audio_is_muted() == 1);
    m4_audio_set_muted(0);
    TEST_CHECK(m4_audio_is_muted() == 0);

    sl_uint32 pos_ms = 0;
    TEST_CHECK(play_vt->GetPosition(play_itf, &pos_ms) == 0 && pos_ms > 0);

    TEST_CHECK(vol_vt->SetMute(vol_itf, 1) == 0);
    sl_bool muted = 0;
    TEST_CHECK(vol_vt->GetMute(vol_itf, &muted) == 0 && muted == 1);
    TEST_CHECK(play_vt->SetPlayState(play_itf, 1 /* STOPPED */) == 0);
    TEST_CHECK(bq_vt->Clear(bq_itf) == 0);

    sl_uint32 qstate[2] = {99, 99};
    TEST_CHECK(bq_vt->GetState(bq_itf, qstate) == 0 && qstate[0] == 0);

    pl_obj_vt->Destroy(pl_obj);
    mix_obj_vt->Destroy(mix_obj);
    eng_obj_vt->Destroy(eng_obj);

    abi_dlclose(hsl);
    m4_audio_shutdown();
    TEST_CHECK(m4_audio_is_initialized() == 0);
    TEST_CHECK(abi_dlopen("libOpenSLES.so", 0) == nullptr);

    /* Verify M4_AUDIO_DISABLED leaves OpenSL disabled cleanly */
    m4_audio_config_t disabled{};
    disabled.backend = M4_AUDIO_DISABLED;
    TEST_CHECK(m4_audio_init(&disabled) == 0);
    TEST_CHECK(m4_audio_is_initialized() == 0);
    TEST_CHECK(abi_dlopen("libOpenSLES.so", 0) == nullptr);
    (void)abi_dlerror();

    std::printf("[PASS] test_opensl_abi_and_sdl2_streaming (cbs=%u played=%lluB peak=%d)\n",
                ast.callback_count, (unsigned long long)ast.bytes_played, ast.peak_abs_sample);
}

void test_storage_redirection_and_shared_prefs_persistence(void) {
    char root_tpl[] = "/tmp/talos_m4_store_XXXXXX";
    char *mk = mkdtemp(root_tpl);
    TEST_CHECK(mk != nullptr);
    const std::string root(mk);
    const std::string data_dir = root + "/savedata";
    const std::string obb_dir = root + "/obb";

    abi_ensure_dir_recursive(data_dir.c_str());
    abi_ensure_dir_recursive(obb_dir.c_str());
    abi_set_package_name("com.example.testapp");
    abi_set_data_root(data_dir.c_str());
    abi_set_obb_root(obb_dir.c_str());
    abi_reset_storage_stats();

    /* Verify path redirection telemetry & actual file isolation */
    const std::string dummy_obb = obb_dir + "/main.test.obb";
    FILE *obbfp = std::fopen(dummy_obb.c_str(), "wb");
    TEST_CHECK(obbfp != nullptr);
    const char *magic = "TALOS-OBB-TEST";
    std::fwrite(magic, 1, std::strlen(magic), obbfp);
    std::fclose(obbfp);

    int obbfd = abi_open("/sdcard/Android/obb/com.example.testapp/main.test.obb", O_RDONLY);
    TEST_CHECK(obbfd >= 0);
    char rbuf[32]{};
    TEST_CHECK(read(obbfd, rbuf, std::strlen(magic)) == (ssize_t)std::strlen(magic));
    close(obbfd);
    TEST_CHECK(std::strcmp(rbuf, magic) == 0);

    void *savefp = abi_fopen("/data/data/com.example.testapp/profile.dat", "wb");
    TEST_CHECK(savefp != nullptr);
    const char *smsg = "player=john";
    TEST_CHECK(abi_fwrite(smsg, 1, std::strlen(smsg), savefp) == std::strlen(smsg));
    TEST_CHECK(abi_fclose(savefp) == 0);

    struct stat host_st{};
    const std::string expected_save = data_dir + "/profile.dat";
    TEST_CHECK(stat(expected_save.c_str(), &host_st) == 0 && host_st.st_size == (off_t)std::strlen(smsg));

    uint64_t obb_ops = 0, data_ops = 0, xlat = 0;
    abi_get_storage_stats(&obb_ops, &data_ops, &xlat);
    TEST_CHECK(obb_ops == 1 && data_ops == 1 && xlat >= 2);

    /* SharedPreferences write -> commit -> shutdown -> re-init -> read back from disk */
    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.example.testapp";
    cfg.activity_class = "com/example/testapp/TestActivity";
    TEST_CHECK(jni_m2_init(&cfg) == 0);

    void *jenv_raw = jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv_raw != nullptr);
    JNIEnv *jenv = (JNIEnv *)jenv_raw;

    jclass cls_prefs = jenv->FindClass("android/content/SharedPreferences");
    jclass cls_ed = jenv->FindClass("android/content/SharedPreferences$Editor");
    TEST_CHECK(cls_prefs && cls_ed);
    jmethodID m_edit = jenv->GetMethodID(cls_prefs, "edit", "()Landroid/content/SharedPreferences$Editor;");
    jmethodID m_putb = jenv->GetMethodID(cls_ed, "putBoolean", "(Ljava/lang/String;Z)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_puti = jenv->GetMethodID(cls_ed, "putInt", "(Ljava/lang/String;I)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_putf = jenv->GetMethodID(cls_ed, "putFloat", "(Ljava/lang/String;F)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_puts = jenv->GetMethodID(cls_ed, "putString", "(Ljava/lang/String;Ljava/lang/String;)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_rem  = jenv->GetMethodID(cls_ed, "remove", "(Ljava/lang/String;)Landroid/content/SharedPreferences$Editor;");
    jmethodID m_clr  = jenv->GetMethodID(cls_ed, "clear", "()Landroid/content/SharedPreferences$Editor;");
    jmethodID m_apply = jenv->GetMethodID(cls_ed, "apply", "()V");
    jmethodID m_commit = jenv->GetMethodID(cls_ed, "commit", "()Z");
    jmethodID m_getb = jenv->GetMethodID(cls_prefs, "getBoolean", "(Ljava/lang/String;Z)Z");
    jmethodID m_geti = jenv->GetMethodID(cls_prefs, "getInt", "(Ljava/lang/String;I)I");
    jmethodID m_getf = jenv->GetMethodID(cls_prefs, "getFloat", "(Ljava/lang/String;F)F");
    jmethodID m_gets = jenv->GetMethodID(cls_prefs, "getString", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
    TEST_CHECK(m_edit && m_putb && m_puti && m_putf && m_puts && m_rem && m_clr && m_apply &&
               m_commit && m_getb && m_geti && m_getf && m_gets);

    /* Verify AudioSystem + FEATURE_AUDIO_LOW_LATENCY JNI routing */
    jclass cls_asys = jenv->FindClass("android/media/AudioSystem");
    jmethodID m_sr = jenv->GetStaticMethodID(cls_asys, "getPrimaryOutputSamplingRate", "()I");
    jmethodID m_fc = jenv->GetStaticMethodID(cls_asys, "getPrimaryOutputFrameCount", "()I");
    TEST_CHECK(cls_asys && m_sr && m_fc);
    TEST_CHECK(jenv->CallStaticIntMethod(cls_asys, m_sr) == 44100);
    TEST_CHECK(jenv->CallStaticIntMethod(cls_asys, m_fc) == 512);

    jclass cls_act = jenv->FindClass("com/example/testapp/TestActivity");
    jmethodID m_getpm = jenv->GetMethodID(cls_act, "getPackageManager", "()Landroid/content/pm/PackageManager;");
    jmethodID m_getprefs = jenv->GetMethodID(cls_act, "getSharedPreferences", "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
    TEST_CHECK(m_getpm && m_getprefs);
    jobject act_obj = (jobject)m2_get_activity_obj().get();

    jobject pm_obj = jenv->CallObjectMethod(act_obj, m_getpm);
    jclass cls_pm = jenv->FindClass("android/content/pm/PackageManager");
    jmethodID m_hasfeat = jenv->GetMethodID(cls_pm, "hasSystemFeature", "(Ljava/lang/String;)Z");
    TEST_CHECK(pm_obj && m_hasfeat);
    TEST_CHECK(jenv->CallBooleanMethod(pm_obj, m_hasfeat, jenv->NewStringUTF("android.hardware.audio.low_latency")) == JNI_FALSE);
    m4_audio_config_t acfg_ll{};
    acfg_ll.backend = M4_AUDIO_SDL2_DUMMY;
    TEST_CHECK(m4_audio_init(&acfg_ll) == 0);
    TEST_CHECK(jenv->CallBooleanMethod(pm_obj, m_hasfeat, jenv->NewStringUTF("android.hardware.audio.low_latency")) == JNI_TRUE);
    m4_audio_shutdown();

    jstring pname = jenv->NewStringUTF("com.example.testapp.v2.playerprefs");
    jobject prefs = jenv->CallObjectMethod(act_obj, m_getprefs, pname, 0);
    TEST_CHECK(prefs != nullptr);

    jobject cust_prefs = jenv->CallObjectMethod(act_obj, m_getprefs, jenv->NewStringUTF("custom_prefs"), 0);
    TEST_CHECK(cust_prefs != nullptr);
    jobject cust_ed = jenv->CallObjectMethod(cust_prefs, m_edit);
    jenv->CallObjectMethod(cust_ed, m_puti, jenv->NewStringUTF("slot"), (jint)7);
    TEST_CHECK(jenv->CallBooleanMethod(cust_ed, m_commit) == JNI_TRUE);

    jobject ed = jenv->CallObjectMethod(prefs, m_edit);
    jstring k_bool = jenv->NewStringUTF("m4_invert_y");
    jstring k_int  = jenv->NewStringUTF("m4_quality");
    jstring k_flt  = jenv->NewStringUTF("m4_sens");
    jstring k_str  = jenv->NewStringUTF("m4_profile");
    jstring k_tmp  = jenv->NewStringUTF("m4_ephemeral");
    jstring v_str  = jenv->NewStringUTF("line1\nline2\t\\ok");
    jenv->CallObjectMethod(ed, m_putb, k_bool, JNI_TRUE);
    jenv->CallObjectMethod(ed, m_puti, k_int, (jint)42);
    jenv->CallObjectMethod(ed, m_putf, k_flt, 0.75f);
    jenv->CallObjectMethod(ed, m_puts, k_str, v_str);
    jenv->CallObjectMethod(ed, m_puti, k_tmp, (jint)99);
    jenv->CallObjectMethod(ed, m_rem, k_tmp);
    TEST_CHECK(jenv->CallBooleanMethod(ed, m_commit) == JNI_TRUE);

    jni_m2_shutdown();
    TEST_CHECK(jni_m2_init(&cfg) == 0);

    jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    cls_act = jenv->FindClass("com/example/testapp/TestActivity");
    m_getprefs = jenv->GetMethodID(cls_act, "getSharedPreferences", "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
    cls_prefs = jenv->FindClass("android/content/SharedPreferences");
    cls_ed = jenv->FindClass("android/content/SharedPreferences$Editor");
    m_edit = jenv->GetMethodID(cls_prefs, "edit", "()Landroid/content/SharedPreferences$Editor;");
    m_clr = jenv->GetMethodID(cls_ed, "clear", "()Landroid/content/SharedPreferences$Editor;");
    m_apply = jenv->GetMethodID(cls_ed, "apply", "()V");
    m_getb = jenv->GetMethodID(cls_prefs, "getBoolean", "(Ljava/lang/String;Z)Z");
    m_geti = jenv->GetMethodID(cls_prefs, "getInt", "(Ljava/lang/String;I)I");
    m_getf = jenv->GetMethodID(cls_prefs, "getFloat", "(Ljava/lang/String;F)F");
    m_gets = jenv->GetMethodID(cls_prefs, "getString", "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");

    act_obj = (jobject)m2_get_activity_obj().get();
    prefs = jenv->CallObjectMethod(act_obj, m_getprefs, jenv->NewStringUTF("com.example.testapp.v2.playerprefs"), 0);
    TEST_CHECK(jenv->CallBooleanMethod(prefs, m_getb, jenv->NewStringUTF("m4_invert_y"), JNI_FALSE) == JNI_TRUE);
    TEST_CHECK(jenv->CallIntMethod(prefs, m_geti, jenv->NewStringUTF("m4_quality"), -1) == 42);
    TEST_CHECK(jenv->CallIntMethod(prefs, m_geti, jenv->NewStringUTF("m4_ephemeral"), -1) == -1);
    TEST_CHECK(jenv->CallIntMethod(prefs, m_geti, jenv->NewStringUTF("slot"), -1) == -1);
    TEST_CHECK(std::fabs(jenv->CallFloatMethod(prefs, m_getf, jenv->NewStringUTF("m4_sens"), 0.0f) - 0.75f) < 1e-4f);
    auto rstr = (jstring)jenv->CallObjectMethod(prefs, m_gets, jenv->NewStringUTF("m4_profile"), jenv->NewStringUTF(""));
    const char *utf = rstr ? jenv->GetStringUTFChars(rstr, nullptr) : nullptr;
    TEST_CHECK(utf != nullptr && std::strcmp(utf, "line1\nline2\t\\ok") == 0);
    if (utf) jenv->ReleaseStringUTFChars(rstr, utf);

    cust_prefs = jenv->CallObjectMethod(act_obj, m_getprefs, jenv->NewStringUTF("custom_prefs"), 0);
    TEST_CHECK(jenv->CallIntMethod(cust_prefs, m_geti, jenv->NewStringUTF("slot"), -1) == 7);
    TEST_CHECK(jenv->CallIntMethod(cust_prefs, m_geti, jenv->NewStringUTF("m4_quality"), -1) == -1);

    /* Verify clear() + apply() removes persisted values across restart */
    ed = jenv->CallObjectMethod(prefs, m_edit);
    jenv->CallObjectMethod(ed, m_clr);
    jenv->CallVoidMethod(ed, m_apply);
    jni_m2_shutdown();
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    cls_act = jenv->FindClass("com/example/testapp/TestActivity");
    m_getprefs = jenv->GetMethodID(cls_act, "getSharedPreferences", "(Ljava/lang/String;I)Landroid/content/SharedPreferences;");
    cls_prefs = jenv->FindClass("android/content/SharedPreferences");
    m_geti = jenv->GetMethodID(cls_prefs, "getInt", "(Ljava/lang/String;I)I");
    prefs = jenv->CallObjectMethod((jobject)m2_get_activity_obj().get(), m_getprefs, jenv->NewStringUTF("com.example.testapp.v2.playerprefs"), 0);
    TEST_CHECK(jenv->CallIntMethod(prefs, m_geti, jenv->NewStringUTF("m4_quality"), -1) == -1);

    jni_m2_shutdown();
    rm_rf_dir(root.c_str());
    std::printf("[PASS] test_storage_redirection_and_shared_prefs_persistence\n");
}

static void append_le16(std::vector<uint8_t> &v, uint16_t x) {
    v.push_back((uint8_t)(x & 0xffu));
    v.push_back((uint8_t)((x >> 8) & 0xffu));
}

static void append_le32(std::vector<uint8_t> &v, uint32_t x) {
    v.push_back((uint8_t)(x & 0xffu));
    v.push_back((uint8_t)((x >> 8) & 0xffu));
    v.push_back((uint8_t)((x >> 16) & 0xffu));
    v.push_back((uint8_t)((x >> 24) & 0xffu));
}

/* Minimal single-entry STORE zip (LFH + CDH + EOCD) for APK asset lookup tests. */
static void make_store_zip(const std::string &zip_path, const std::string &entry_name,
                           const std::vector<uint8_t> &data) {
    const uint16_t name_len = (uint16_t)entry_name.size();
    const uint32_t data_size = (uint32_t)data.size();
    const uint32_t crc = (uint32_t)crc32(0L, data.empty() ? Z_NULL : data.data(), data_size);

    std::vector<uint8_t> zip;
    const uint32_t lfh_off = (uint32_t)zip.size();
    append_le32(zip, 0x04034b50u);
    append_le16(zip, 20);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le32(zip, crc);
    append_le32(zip, data_size);
    append_le32(zip, data_size);
    append_le16(zip, name_len);
    append_le16(zip, 0);
    zip.insert(zip.end(), entry_name.begin(), entry_name.end());
    zip.insert(zip.end(), data.begin(), data.end());

    const uint32_t cd_off = (uint32_t)zip.size();
    append_le32(zip, 0x02014b50u);
    append_le16(zip, 20);
    append_le16(zip, 20);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le32(zip, crc);
    append_le32(zip, data_size);
    append_le32(zip, data_size);
    append_le16(zip, name_len);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le32(zip, 0);
    append_le32(zip, lfh_off);
    zip.insert(zip.end(), entry_name.begin(), entry_name.end());
    const uint32_t cd_size = (uint32_t)zip.size() - cd_off;

    append_le32(zip, 0x06054b50u);
    append_le16(zip, 0);
    append_le16(zip, 0);
    append_le16(zip, 1);
    append_le16(zip, 1);
    append_le32(zip, cd_size);
    append_le32(zip, cd_off);
    append_le16(zip, 0);

    FILE *fp = std::fopen(zip_path.c_str(), "wb");
    TEST_CHECK(fp != nullptr);
    TEST_CHECK(std::fwrite(zip.data(), 1, zip.size(), fp) == zip.size());
    std::fclose(fp);
}

static std::vector<uint8_t> read_file_bytes(const std::string &path) {
    FILE *fp = std::fopen(path.c_str(), "rb");
    TEST_CHECK(fp != nullptr);
    TEST_CHECK(std::fseek(fp, 0, SEEK_END) == 0);
    long sz = std::ftell(fp);
    TEST_CHECK(sz > 0);
    std::rewind(fp);
    std::vector<uint8_t> bytes((size_t)sz);
    TEST_CHECK(std::fread(bytes.data(), 1, bytes.size(), fp) == bytes.size());
    std::fclose(fp);
    return bytes;
}

static void write_file_bytes(const std::string &path, const std::vector<uint8_t> &data) {
    FILE *fp = std::fopen(path.c_str(), "wb");
    TEST_CHECK(fp != nullptr);
    TEST_CHECK(std::fwrite(data.data(), 1, data.size(), fp) == data.size());
    std::fclose(fp);
}

static bool wait_sound_frames_at_least(uint64_t target_frames, int timeout_ms) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    m4_sound_stats_t st{};
    while (std::chrono::steady_clock::now() < deadline) {
        m4_sound_get_stats(&st);
        if (st.mixed_frames >= target_frames) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    m4_sound_get_stats(&st);
    return st.mixed_frames >= target_frames;
}

void test_host_sound_file_mixer(void) {
    m4_sound_stats_t st{};

    /* Pre-init defaults and rejected playback */
    TEST_CHECK(m4_sound_is_initialized() == 0);
    TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 0.5f) < 1e-6f);
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.5f) < 1e-6f);
    TEST_CHECK(m4_sound_bgm_is_playing() == 0);
    TEST_CHECK(m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f) == -1);

    m4_audio_config_t acfg{};
    acfg.backend = M4_AUDIO_SDL2_DUMMY;
    acfg.sample_rate_hz = 44100;
    acfg.channels = 2;
    acfg.buffer_frames = 512;
    acfg.muted = 0;
    TEST_CHECK(m4_audio_init(&acfg) == 0);
    m4_sound_set_sources("tests/fixtures", nullptr);
    TEST_CHECK(m4_sound_is_initialized() == 1);

    /* BGM volume clamping */
    m4_sound_bgm_set_volume(2.0f);
    TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 1.0f) < 1e-6f);
    m4_sound_bgm_set_volume(-1.0f);
    TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 0.0f) < 1e-6f);
    m4_sound_bgm_set_volume(0.5f);
    TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 0.5f) < 1e-6f);

    /* BGM preload/play and callback mixing progress */
    m4_sound_bgm_preload("tone_440.ogg");
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_loaded == 1);
    TEST_CHECK(st.bgm_frames > 2000);

    m4_sound_bgm_play("tone_440.ogg", 1);
    TEST_CHECK(m4_sound_bgm_is_playing() == 1);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < deadline) {
        m4_sound_get_stats(&st);
        if (st.mixed_frames > 0 && st.bgm_position > 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    m4_sound_get_stats(&st);
    TEST_CHECK(st.mixed_frames > 0);
    TEST_CHECK(st.bgm_position > 0);
    TEST_CHECK(st.bgm_playing == 1);
    TEST_CHECK(st.bgm_looping == 1);

    /* Pause halts BGM position advancement; rewind resets while paused */
    m4_sound_bgm_pause();
    TEST_CHECK(m4_sound_bgm_is_playing() == 0);
    m4_sound_get_stats(&st);
    const uint64_t paused_pos = st.bgm_position;
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_position == paused_pos);
    TEST_CHECK(st.bgm_paused == 1);

    m4_sound_bgm_resume();
    TEST_CHECK(m4_sound_bgm_is_playing() == 1);

    m4_sound_bgm_pause();
    m4_sound_bgm_rewind();
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_position == 0);
    m4_sound_bgm_resume();
    TEST_CHECK(m4_sound_bgm_is_playing() == 1);

    m4_sound_bgm_stop();
    TEST_CHECK(m4_sound_bgm_is_playing() == 0);

    /* One-shot effect voice lifecycle */
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.5f) < 1e-6f);
    const int h1 = m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f);
    TEST_CHECK(h1 > 0);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 1);
    TEST_CHECK(st.total_effect_plays == 1);
    m4_sound_effect_pause(h1);
    m4_sound_effect_resume(h1);
    m4_sound_effect_set_voice_volume(h1, 0.25f);
    m4_sound_effect_set_voice_rate(h1, 5.0f);
    m4_sound_effect_stop(h1);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 0);
    /* Stale handles are safe no-ops */
    m4_sound_effect_stop(h1);
    m4_sound_effect_pause(h1);
    m4_sound_effect_resume(h1);

    /* Looping effect with clamped volume/rate + global effect volume */
    m4_sound_get_stats(&st);
    const uint64_t frames_before_loop = st.mixed_frames;
    const int h2 = m4_sound_effect_play("tone_440.ogg", 1, 2.0f, 0.0f);
    TEST_CHECK(h2 > 0);
    TEST_CHECK(wait_sound_frames_at_least(frames_before_loop + 1024, 1500));
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 1);

    m4_sound_effect_set_volume(2.0f);
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 1.0f) < 1e-6f);
    m4_sound_effect_set_volume(-0.5f);
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.0f) < 1e-6f);
    m4_sound_effect_set_volume(0.25f);
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.25f) < 1e-6f);
    m4_sound_effect_pause_all();
    m4_sound_effect_resume_all();
    m4_sound_effect_stop_all();
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 0);

    /* Missing assets are rejected cleanly */
    TEST_CHECK(m4_sound_effect_play("does_not_exist.ogg", 0, 1.0f, 1.0f) == -1);
    m4_sound_bgm_preload("does_not_exist.ogg");
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_loaded == 0);

    /* Effect cache preload/unload */
    m4_sound_effect_preload("tone_440.ogg");
    m4_sound_get_stats(&st);
    TEST_CHECK(st.effect_cache_entries >= 1);
    const int h3 = m4_sound_effect_play("tone_440.ogg", 1, 1.0f, 1.0f);
    TEST_CHECK(h3 > 0);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 1);
    m4_sound_effect_unload("tone_440.ogg");
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 0);
    TEST_CHECK(st.effect_cache_entries == 0);

    /* Sources: host assets directory */
    const std::string tmp = make_temp_dir("talos_m4_sound");
    const std::vector<uint8_t> ogg_bytes = read_file_bytes("tests/fixtures/tone_440.ogg");
    TEST_CHECK(mkdir((tmp + "/assets").c_str(), 0755) == 0);
    TEST_CHECK(mkdir((tmp + "/assets/audio").c_str(), 0755) == 0);
    write_file_bytes(tmp + "/assets/audio/tone_440.ogg", ogg_bytes);
    const std::string assets_dir = tmp + "/assets";
    m4_sound_set_sources(assets_dir.c_str(), nullptr);
    const int h4 = m4_sound_effect_play("audio/tone_440.ogg", 0, 1.0f, 1.0f);
    TEST_CHECK(h4 > 0);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.active_effects == 1);
    m4_sound_effect_stop(h4);

    /* Sources: APK zip assets/ lookup */
    const std::string zip_path = tmp + "/apk.zip";
    make_store_zip(zip_path, "assets/audio/tone_440.ogg", ogg_bytes);
    m4_sound_set_sources(nullptr, zip_path.c_str());
    m4_sound_bgm_preload("audio/tone_440.ogg");
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_loaded == 1);
    m4_sound_bgm_play("audio/tone_440.ogg", 0);
    TEST_CHECK(m4_sound_bgm_is_playing() == 1);
    m4_sound_bgm_stop();
    TEST_CHECK(m4_sound_bgm_is_playing() == 0);

    /* Mute suppresses output/peak updates while the mix pipeline advances */
    m4_sound_set_sources("tests/fixtures", nullptr);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.peak_abs_sample > 0);
    m4_audio_set_muted(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    m4_sound_get_stats(&st);
    const int peak_at_mute = st.peak_abs_sample;
    const uint64_t frames_at_mute = st.mixed_frames;
    const int h5 = m4_sound_effect_play("tone_440.ogg", 1, 1.0f, 1.0f);
    TEST_CHECK(h5 > 0);
    TEST_CHECK(wait_sound_frames_at_least(frames_at_mute + 1024, 1500));
    m4_sound_get_stats(&st);
    TEST_CHECK(st.peak_abs_sample == peak_at_mute);
    m4_sound_effect_stop(h5);
    m4_audio_set_muted(0);

    /* Shutdown clears state and rejects playback until re-init */
    m4_audio_shutdown();
    TEST_CHECK(m4_audio_is_initialized() == 0);
    TEST_CHECK(m4_sound_is_initialized() == 0);
    TEST_CHECK(m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f) == -1);
    m4_sound_get_stats(&st);
    TEST_CHECK(st.bgm_loaded == 0);
    TEST_CHECK(st.active_effects == 0);
    TEST_CHECK(st.effect_cache_entries == 0);
    TEST_CHECK(std::fabs(m4_sound_bgm_get_volume() - 0.5f) < 1e-6f);
    TEST_CHECK(std::fabs(m4_sound_effect_get_volume() - 0.5f) < 1e-6f);

    /* Repeated init/shutdown cycle */
    TEST_CHECK(m4_audio_init(&acfg) == 0);
    m4_sound_set_sources("tests/fixtures", nullptr);
    TEST_CHECK(m4_sound_is_initialized() == 1);
    const int h6 = m4_sound_effect_play("tone_440.ogg", 0, 1.0f, 1.0f);
    TEST_CHECK(h6 > 0);
    m4_audio_shutdown();
    TEST_CHECK(m4_sound_is_initialized() == 0);
    TEST_CHECK(m4_audio_is_initialized() == 0);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_host_sound_file_mixer\n");
}

} /* namespace */

int main(void) {
    test_opensl_abi_and_sdl2_streaming();
    test_storage_redirection_and_shared_prefs_persistence();
    test_host_sound_file_mixer();
    std::printf("ALL TALOS AUDIO & STREAMING TESTS PASSED\n");
    return 0;
}
