#ifndef TALOS_ANDROID_CLASSES_M2_HPP
#define TALOS_ANDROID_CLASSES_M2_HPP

#include "loader/m2_runtime.h"
#include "loader/talos_defaults.h"
#include <jnivm.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

struct JavaUnityPlayer;
struct JavaUnityPlayerActivity;

struct M2SharedPrefsBucket {
    std::unordered_map<std::string, bool>        bools;
    std::unordered_map<std::string, int32_t>     ints;
    std::unordered_map<std::string, float>       floats;
    std::unordered_map<std::string, std::string> strings;
    bool loaded_from_disk = false;
};

struct M2UnitySetting {
    std::string             key;
    m2_unity_setting_type_t type = M2_SETTING_BOOL;
    bool                    bool_val = false;
    int32_t                 int_val = 0;
    std::string             str_val;
};

struct M2RuntimeState {
    std::string lib_dir;
    std::string apk_path;
    std::string obb_path;
    std::string data_dir;
    std::string assets_dir;
    std::string files_dir;
    std::string cache_dir;
    std::string ext_files_dir;
    std::string ext_cache_dir;

    m2_runtime_mode_t runtime_mode = M2_RUNTIME_UNITY;

    std::string package_name = "com.example.app";
    std::string activity_class = "com/unity3d/player/UnityPlayerActivity";
    int32_t     version_code = 1;
    std::string version_name = "1.0";
    int32_t     display_width = TALOS_DEFAULT_WIDTH;
    int32_t     display_height = TALOS_DEFAULT_HEIGHT;
    int32_t     display_dpi = TALOS_DEFAULT_DPI;
    std::string default_gamepad_name = "Generic Gamepad";

    std::string device_model = "ARM Linux";
    std::string device_mfr = "Talos";
    std::string device_name = "armhf";
    std::string device_hw = "armhf";
    std::string device_abi = "armeabi-v7a";
    std::string build_id = "MRA58K";
    std::string build_release = "6.0";
    std::string build_incremental = "1.0";
    int32_t     build_sdk_int = 23;

    std::vector<M2UnitySetting> extra_settings;
    std::vector<std::string>    extra_denied_prefixes;

    std::atomic<bool> quit_requested{false};
    std::atomic<bool> finishing{false};
    std::atomic<int>  denied_probe_count{0};
    std::atomic<int>  orientation{0}; /* SCREEN_ORIENTATION_LANDSCAPE */

    std::shared_ptr<JavaUnityPlayerActivity> activity;
    std::shared_ptr<JavaUnityPlayer>           unity_player;
    std::shared_ptr<jnivm::Object>           native_activity;

    std::mutex prefs_mtx;
    std::mutex prefs_io_mtx;
    std::unordered_map<std::string, M2SharedPrefsBucket> prefs_buckets;

    int         (*pop_input_event)(m2_input_event_t *out_ev) = nullptr;
    int         (*pop_focus_event)(int *out_has_focus) = nullptr;
    int         (*is_gamepad_present)(void) = nullptr;
    const char *(*get_gamepad_name)(int device_id) = nullptr;
    void        (*on_input_injected)(void) = nullptr;
    int         (*poll_sensor_sample)(int sensor_type, float out_xyz[3],
                                      int64_t *out_timestamp_ns) = nullptr;
};

M2RuntimeState &m2_runtime_state(void);
void m2_runtime_reset_state(void);

/* Phase 1 + Phase 2 registration (must run single-threaded during init). */
void m2_register_all_classes(jnivm::ENV *env);

/* Safe accessors returning polymorphic jnivm::Object references with exact derived .clazz. */
std::shared_ptr<jnivm::Object> m2_get_activity_obj(void);
jobject m2_get_activity_global_ref(JNIEnv *jenv);
void m2_set_rendered_frames(int count);
std::shared_ptr<jnivm::Object> m2_get_unity_player_obj(void);
std::shared_ptr<jnivm::Object> m2_create_surface_obj(jnivm::ENV *env);

/* Check if a JNI class name belongs to absent optional 3rd-party SDKs. */
bool m2_is_denied_class_probe(const char *name);

/* Invoke nativeUnitySendMessage if libunity.so has registered it. */
void m2_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg);

/* Construct a polymorphic KeyEvent or MotionEvent Java object for UnityPlayer.nativeInjectEvent. */
std::shared_ptr<jnivm::Object> m2_create_input_event_obj(jnivm::ENV *env, const m2_input_event_t &ev);
jnivm::ENV *m2_get_cpp_env(void);

/* Poll the M5 sensor provider and dispatch SensorEvent callbacks to registered Java listeners. */
void m2_dispatch_sensor_samples(jnivm::ENV *env);

/* Look up a RegisterNatives-registered Method safely by name and signature. */
std::shared_ptr<jnivm::Method> m2_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                         const char *name,
                                                         const char *sig);

#endif /* TALOS_ANDROID_CLASSES_M2_HPP */
