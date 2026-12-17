#include "loader/m2_runtime.h"
#include "loader/abi_functions.h"
#include "loader/ndk_runtime.h"
#include "loader/talos_engine.h"
#include "jni/android_classes_m2.hpp"
#include "jni/android_classes_m2_internal.hpp"
#include "engines/talos_engine_packs.hpp"

#include <jni.h>
#include <pthread.h>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <ctime>
#include <unistd.h>

namespace {

struct TalosANativeActivity;

struct TalosANativeActivityCallbacks {
    void  (*onStart)(TalosANativeActivity *activity);
    void  (*onResume)(TalosANativeActivity *activity);
    void *(*onSaveInstanceState)(TalosANativeActivity *activity, size_t *outSize);
    void  (*onPause)(TalosANativeActivity *activity);
    void  (*onStop)(TalosANativeActivity *activity);
    void  (*onDestroy)(TalosANativeActivity *activity);
    void  (*onWindowFocusChanged)(TalosANativeActivity *activity, int hasFocus);
    void  (*onNativeWindowCreated)(TalosANativeActivity *activity, void *window);
    void  (*onNativeWindowResized)(TalosANativeActivity *activity, void *window);
    void  (*onNativeWindowRedrawNeeded)(TalosANativeActivity *activity, void *window);
    void  (*onNativeWindowDestroyed)(TalosANativeActivity *activity, void *window);
    void  (*onInputQueueCreated)(TalosANativeActivity *activity, void *queue);
    void  (*onInputQueueDestroyed)(TalosANativeActivity *activity, void *queue);
    void  (*onContentRectChanged)(TalosANativeActivity *activity, const void *rect);
    void  (*onConfigurationChanged)(TalosANativeActivity *activity);
    void  (*onLowMemory)(TalosANativeActivity *activity);
};

/* Standard Android NDK API >= 11 ANativeActivity struct (32-bit ARM ABI). */
struct TalosANativeActivity {
    TalosANativeActivityCallbacks *callbacks;
    JavaVM                        *vm;
    JNIEnv                        *env;
    jobject                        clazz;
    const char                    *internalDataPath;
    const char                    *externalDataPath;
    int32_t                        sdkVersion;
    void                          *instance;
    void                          *assetManager;
    const char                    *obbPath;
};

#if defined(__arm__)
static_assert(sizeof(TalosANativeActivityCallbacks) == 64, "ANativeActivityCallbacks size mismatch");
static_assert(offsetof(TalosANativeActivity, callbacks) == 0x00, "callbacks offset mismatch");
static_assert(offsetof(TalosANativeActivity, vm) == 0x04, "vm offset mismatch");
static_assert(offsetof(TalosANativeActivity, env) == 0x08, "env offset mismatch");
static_assert(offsetof(TalosANativeActivity, clazz) == 0x0c, "clazz offset mismatch");
static_assert(offsetof(TalosANativeActivity, internalDataPath) == 0x10, "internalDataPath offset mismatch");
static_assert(offsetof(TalosANativeActivity, externalDataPath) == 0x14, "externalDataPath offset mismatch");
static_assert(offsetof(TalosANativeActivity, sdkVersion) == 0x18, "sdkVersion offset mismatch");
static_assert(offsetof(TalosANativeActivity, instance) == 0x1c, "instance offset mismatch");
static_assert(offsetof(TalosANativeActivity, assetManager) == 0x20, "assetManager offset mismatch");
static_assert(offsetof(TalosANativeActivity, obbPath) == 0x24, "obbPath offset mismatch");
static_assert(sizeof(TalosANativeActivity) == 0x28, "ANativeActivity size mismatch");
#endif

typedef void (*native_activity_on_create_fn)(TalosANativeActivity *activity,
                                             void *savedState,
                                             size_t savedStateSize);

struct NativeActivityHolder {
    TalosANativeActivityCallbacks callbacks{};
    TalosANativeActivity          activity{};
};

struct DestroyWaitCtx {
    void (*fn)(TalosANativeActivity *);
    TalosANativeActivity *activity;
    pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t  cond = PTHREAD_COND_INITIALIZER;
    bool            done = false;
};

std::atomic<int> g_native_activity_exited{1};

void *destroy_helper_thread(void *arg) {
    auto *d = static_cast<DestroyWaitCtx *>(arg);
    if (d && d->fn && d->activity) {
        d->fn(d->activity);
    }
    if (d) {
        pthread_mutex_lock(&d->mtx);
        d->done = true;
        pthread_cond_signal(&d->cond);
        pthread_mutex_unlock(&d->mtx);
    }
    return nullptr;
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

} /* namespace */

int talos_native_activity_did_exit(void) {
    return g_native_activity_exited.load();
}

int talos_boot_native_activity(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                               void *jnivm_env, void *user_data) {
    if (!mods || mod_count == 0 || !cfg) return -1;
    jnivm::ENV *env = jnivm_env ? static_cast<jnivm::ENV *>(jnivm_env) : m2_get_cpp_env();

    native_activity_on_create_fn on_create = nullptr;
    const char *entry_mod_name = nullptr;
    for (size_t i = 0; i < mod_count; i++) {
        uintptr_t addr = so_symbol(&mods[i], "ANativeActivity_onCreate");
        if (addr != 0) {
            on_create = (native_activity_on_create_fn)addr;
            entry_mod_name = mods[i].name;
            break;
        }
    }
    if (!on_create) {
        std::fprintf(stderr, "[NativeActivity] FAIL: ANativeActivity_onCreate not found in %zu module(s)\n",
                     mod_count);
        return -1;
    }

    M2RuntimeState &s = m2_runtime_state();
    s.quit_requested.store(false);
    g_native_activity_exited.store(0);

    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    JavaVM *jvm = (JavaVM *)jni_m2_get_javavm_softfp();
    jobject act_gref = m2_get_activity_global_ref(jenv);

    auto *holder = new NativeActivityHolder();
    holder->activity.callbacks = &holder->callbacks;
    holder->activity.vm = jvm;
    holder->activity.env = jenv;
    holder->activity.clazz = act_gref;
    holder->activity.internalDataPath = s.data_dir.c_str();
    holder->activity.externalDataPath = s.ext_files_dir.c_str();
    holder->activity.sdkVersion = s.build_sdk_int;
    holder->activity.instance = nullptr;
    holder->activity.assetManager = ndk_asset_manager_get_default();
    holder->activity.obbPath = abi_get_obb_root();

    void *input_queue = ndk_input_queue_create();
    void *native_win = ndk_native_window_get_default();
    if (!input_queue || !native_win) {
        if (input_queue) ndk_input_queue_destroy(input_queue);
        if (jenv && act_gref) jenv->DeleteGlobalRef(act_gref);
        delete holder;
        g_native_activity_exited.store(1);
        return -1;
    }

    std::printf("[NativeActivity] Calling ANativeActivity_onCreate in %s (sdk=%d, %dx%d)...\n",
                entry_mod_name ? entry_mod_name : "?", holder->activity.sdkVersion,
                s.display_width, s.display_height);
    on_create(&holder->activity, nullptr, 0);

    if (holder->callbacks.onStart) holder->callbacks.onStart(&holder->activity);
    if (holder->callbacks.onResume) holder->callbacks.onResume(&holder->activity);
    if (holder->callbacks.onNativeWindowCreated) holder->callbacks.onNativeWindowCreated(&holder->activity, native_win);
    if (holder->callbacks.onInputQueueCreated) holder->callbacks.onInputQueueCreated(&holder->activity, input_queue);
    if (holder->callbacks.onWindowFocusChanged) holder->callbacks.onWindowFocusChanged(&holder->activity, 1);

    const int target_frames = (cfg->frames < 0) ? 5 : cfg->frames;
    const int64_t start_ms = monotonic_ms();
    const int64_t timeout_ms = 60000;
    uint32_t swaps = 0;
    bool timed_out = false;

    for (;;) {
        int poll_quit = 0;
        if (cfg->on_frame_poll) {
            cfg->on_frame_poll(&poll_quit);
        }
        if (poll_quit || jni_m2_is_quit_requested()) {
            break;
        }
        m2_dispatch_sensor_samples(env);

        if (cfg->pop_focus_event && holder->callbacks.onWindowFocusChanged) {
            int has_focus = 1;
            while (cfg->pop_focus_event(&has_focus)) {
                holder->callbacks.onWindowFocusChanged(&holder->activity, has_focus ? 1 : 0);
            }
        }

        if (cfg->pop_input_event) {
            m2_input_event_t ev;
            for (int n = 0; n < 64 && cfg->pop_input_event(&ev); n++) {
                if (cfg->on_filter_input) {
                    cfg->on_filter_input(&ev, user_data);
                }
                if (ev.type != M2_INPUT_NONE) {
                    ndk_input_queue_push(input_queue, &ev);
                    if (cfg->on_input_injected) {
                        cfg->on_input_injected();
                    }
                }
            }
        }

        swaps = cfg->get_swap_count ? cfg->get_swap_count() : egl_m2_get_swap_count();
        m2_set_rendered_frames((int)swaps);

        if (target_frames > 0) {
            if (swaps >= (uint32_t)target_frames) {
                break;
            }
            if ((monotonic_ms() - start_ms) >= timeout_ms) {
                std::fprintf(stderr, "[NativeActivity] Timeout waiting for %d frame(s) (swaps=%u)\n",
                             target_frames, swaps);
                timed_out = true;
                break;
            }
        }
        usleep(4000);
    }

    uint32_t draws = cfg->get_draw_count ? cfg->get_draw_count() : gl_m2_get_draw_count();
    m2_set_rendered_frames((int)swaps);
    std::printf("[NativeActivity] Loop finished (swaps=%u, draws=%u, timed_out=%d)\n",
                swaps, draws, timed_out ? 1 : 0);

    if (holder->callbacks.onWindowFocusChanged) holder->callbacks.onWindowFocusChanged(&holder->activity, 0);
    if (holder->callbacks.onPause) holder->callbacks.onPause(&holder->activity);
    if (holder->callbacks.onInputQueueDestroyed) holder->callbacks.onInputQueueDestroyed(&holder->activity, input_queue);
    if (holder->callbacks.onNativeWindowDestroyed) {
        holder->callbacks.onNativeWindowDestroyed(&holder->activity, native_win);
        usleep(100000);
    }
    if (holder->callbacks.onStop) holder->callbacks.onStop(&holder->activity);

    bool destroy_completed = true;
    if (holder->callbacks.onDestroy) {
        auto *dctx = new DestroyWaitCtx();
        dctx->fn = holder->callbacks.onDestroy;
        dctx->activity = &holder->activity;

        pthread_t th;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&th, &attr, destroy_helper_thread, dctx) == 0) {
            struct timespec abs_ts{};
            clock_gettime(CLOCK_REALTIME, &abs_ts);
            abs_ts.tv_nsec += 250L * 1000000L;
            if (abs_ts.tv_nsec >= 1000000000L) {
                abs_ts.tv_sec += 1;
                abs_ts.tv_nsec -= 1000000000L;
            }
            pthread_mutex_lock(&dctx->mtx);
            while (!dctx->done) {
                if (pthread_cond_timedwait(&dctx->cond, &dctx->mtx, &abs_ts) == ETIMEDOUT) {
                    break;
                }
            }
            destroy_completed = dctx->done;
            pthread_mutex_unlock(&dctx->mtx);
        }
        pthread_attr_destroy(&attr);
        if (destroy_completed) {
            pthread_cond_destroy(&dctx->cond);
            pthread_mutex_destroy(&dctx->mtx);
            delete dctx;
        } else {
            std::printf("[NativeActivity] Guest android_main did not exit within 250ms of APP_CMD_DESTROY; skipping module unload on shutdown\n");
        }
    }

    g_native_activity_exited.store(destroy_completed ? 1 : 0);
    if (destroy_completed) {
        ndk_input_queue_destroy(input_queue);
        if (jenv && act_gref) {
            jenv->DeleteGlobalRef(act_gref);
        }
        delete holder;
    }

    if (target_frames > 0 && swaps == 0) {
        std::fprintf(stderr, "[NativeActivity] FAIL: 0 swapped frames produced\n");
        return -1;
    }
    return 0;
}

static void m2_instantiate_native_activity(jnivm::ENV *env) {
    M2RuntimeState &s = m2_runtime_state();
    auto act_obj = m2_instantiate_activity<JavaNativeActivity>(
        env, g_native_activity_engine_desc.default_activity);
    s.native_activity = act_obj;
    s.activity.reset();
    s.unity_player.reset();
    g_unity_current_activity = act_obj;
}

static void native_activity_instantiate(void *env_raw) {
    jnivm::ENV *env = static_cast<jnivm::ENV *>(env_raw);
    if (env) m2_instantiate_native_activity(env);
}

extern const talos_engine_desc_t g_native_activity_engine_desc = {
    "native_activity",
    "NativeActivity",
    M2_RUNTIME_NATIVE_ACTIVITY,
    APK_ENGINE_NATIVE_ACTIVITY,
    1,
    "android/app/NativeActivity",
    nullptr,
    0,
    nullptr,
    nullptr,
    nullptr,
    native_activity_instantiate,
    talos_boot_native_activity,
    "[M2] PASS: NativeActivity boot and {frames} frame(s) succeeded!\n",
};
