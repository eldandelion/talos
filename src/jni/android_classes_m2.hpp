#ifndef SHADOWGUN_ANDROID_CLASSES_M2_HPP
#define SHADOWGUN_ANDROID_CLASSES_M2_HPP

#include "loader/m2_runtime.h"
#include <jnivm.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

struct JavaUnityPlayer;
struct JavaMFUnityPlayerActivity;

struct M2RuntimeState {
    std::string lib_dir;
    std::string apk_path;
    std::string obb_path;
    std::string data_dir;
    std::string files_dir;
    std::string cache_dir;
    std::string ext_files_dir;
    std::string ext_cache_dir;

    std::atomic<bool> quit_requested{false};
    std::atomic<bool> finishing{false};
    std::atomic<int>  denied_probe_count{0};
    std::atomic<int>  orientation{0}; /* SCREEN_ORIENTATION_LANDSCAPE */

    std::shared_ptr<JavaMFUnityPlayerActivity> activity;
    std::shared_ptr<JavaUnityPlayer>           unity_player;

    std::mutex prefs_mtx;
    std::mutex prefs_io_mtx;
    std::unordered_map<std::string, bool>        pref_bools;
    std::unordered_map<std::string, int32_t>     pref_ints;
    std::unordered_map<std::string, float>       pref_floats;
    std::unordered_map<std::string, std::string> pref_strings;

    int         (*pop_input_event)(m2_input_event_t *out_ev) = nullptr;
    int         (*pop_focus_event)(int *out_has_focus) = nullptr;
    int         (*is_gamepad_present)(void) = nullptr;
    const char *(*get_gamepad_name)(int device_id) = nullptr;
    void        (*on_input_injected)(void) = nullptr;
};

M2RuntimeState &m2_runtime_state(void);
void m2_runtime_reset_state(void);

/* Phase 1 + Phase 2 registration (must run single-threaded during init). */
void m2_register_all_classes(jnivm::ENV *env);

/* Safe accessors returning polymorphic jnivm::Object references with exact derived .clazz. */
std::shared_ptr<jnivm::Object> m2_get_activity_obj(void);
std::shared_ptr<jnivm::Object> m2_get_unity_player_obj(void);
std::shared_ptr<jnivm::Object> m2_create_surface_obj(jnivm::ENV *env);

/* Check if a JNI class name belongs to absent optional 3rd-party SDKs. */
bool m2_is_denied_class_probe(const char *name);

/* Invoke nativeUnitySendMessage if libunity.so has registered it. */
void m2_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg);

/* Construct a polymorphic KeyEvent or MotionEvent Java object for UnityPlayer.nativeInjectEvent. */
std::shared_ptr<jnivm::Object> m2_create_input_event_obj(jnivm::ENV *env, const m2_input_event_t &ev);
jnivm::ENV *m2_get_cpp_env(void);

/* Look up a RegisterNatives-registered Method safely by name and signature. */
std::shared_ptr<jnivm::Method> m2_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                         const char *name,
                                                         const char *sig);

#endif /* SHADOWGUN_ANDROID_CLASSES_M2_HPP */
