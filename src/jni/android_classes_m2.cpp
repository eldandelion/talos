#include "jni/android_classes_m2_internal.hpp"
#include "loader/talos_engine.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <string>

M2RuntimeState &m2_runtime_state(void) {
    static M2RuntimeState s_state;
    return s_state;
}

void m2_runtime_reset_state(void) {
    M2RuntimeState &s = m2_runtime_state();
    /* Drop sensor listeners before taking the prefs I/O lock so we never nest
     * io_mtx -> sensor mutex and listener destructors run unlocked. */
    m2_sensor_reset();
    /* Match the io -> prefs lock order used by the prefs load/save helpers. */
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    s.lib_dir.clear();
    s.apk_path.clear();
    s.obb_path.clear();
    s.data_dir.clear();
    s.assets_dir.clear();
    s.files_dir.clear();
    s.cache_dir.clear();
    s.ext_files_dir.clear();
    s.ext_cache_dir.clear();
    s.runtime_mode = M2_RUNTIME_UNITY;
    s.package_name = "com.example.app";
    s.activity_class = "com/unity3d/player/UnityPlayerActivity";
    s.version_code = 1;
    s.version_name = "1.0";
    s.display_width = TALOS_DEFAULT_WIDTH;
    s.display_height = TALOS_DEFAULT_HEIGHT;
    s.display_dpi = TALOS_DEFAULT_DPI;
    s.default_gamepad_name = "Generic Gamepad";
    s.device_model = "ARM Linux";
    s.device_mfr = "Talos";
    s.device_name = "armhf";
    s.device_hw = "armhf";
    s.device_abi = "armeabi-v7a";
    s.build_id = "MRA58K";
    s.build_release = "6.0";
    s.build_incremental = "1.0";
    s.build_sdk_int = 23;
    s.extra_settings.clear();
    s.extra_denied_prefixes.clear();

    s.quit_requested.store(false);
    s.finishing.store(false);
    s.denied_probe_count.store(0);
    s.orientation.store(0);
    s.activity.reset();
    s.unity_player.reset();
    s.native_activity.reset();
    s.pop_input_event = nullptr;
    s.pop_focus_event = nullptr;
    s.is_gamepad_present = nullptr;
    s.get_gamepad_name = nullptr;
    s.on_input_injected = nullptr;
    s.poll_sensor_sample = nullptr;
    reset_m2_class_globals();
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    s.prefs_buckets.clear();
}

bool m2_is_denied_class_probe(const char *name) {
    if (!name || !*name) return false;
    static const char *const k_denied_prefixes[] = {
        "com/unity3d/ads/",
        "com/google/android/gms/ads/",
        "com/bda/controller/",
        "tv/ouya/",
        "com/nvidia/",
        "com/sony/snei/",
        "com/sonyericsson/",
        "com/tapjoy/",
        "com/flurry/",
        "com/chartboost/",
    };
    for (size_t i = 0; i < sizeof(k_denied_prefixes) / sizeof(k_denied_prefixes[0]); i++) {
        size_t plen = std::strlen(k_denied_prefixes[i]);
        if (std::strncmp(name, k_denied_prefixes[i], plen) == 0) {
            return true;
        }
    }
    const M2RuntimeState &s = m2_runtime_state();
    for (const std::string &pref : s.extra_denied_prefixes) {
        if (!pref.empty() && std::strncmp(name, pref.c_str(), pref.size()) == 0) {
            return true;
        }
    }
    return false;
}

std::shared_ptr<jnivm::Method> m2_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                         const char *name,
                                                         const char *sig) {
    if (!cl || !name || !sig) return nullptr;
    std::lock_guard<std::recursive_mutex> lock(cl->mtx);
    for (auto &m : cl->methods) {
        if (m && m->native && m->name == name && m->signature == sig) {
            return m;
        }
    }
    return nullptr;
}

/* Public wrapper-facing bridges (see include/loader/talos_jni_ext.hpp); game
 * ports call these from their on_register_jni hooks. */
void talos_jni_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg) {
    m2_send_unity_message(env, go, method, arg);
}

std::shared_ptr<jnivm::Method> talos_jni_find_registered_native(const std::shared_ptr<jnivm::Class> &cl,
                                                                const char *name,
                                                                const char *sig) {
    return m2_find_registered_native(cl, name, sig);
}

std::shared_ptr<jnivm::Object> talos_jni_get_activity(void) {
    return m2_get_activity_obj();
}

void m2_register_all_classes(jnivm::ENV *env) {
    if (!env) return;
    init_static_strings(env);
    register_java_lang_types(env);
    register_framework_types(env);
    register_sensor_types(env);
    const talos_engine_desc_t *engine = talos_engine_find_mode(m2_runtime_state().runtime_mode);
    if (engine && engine->register_classes) engine->register_classes(env);
    hook_java_lang_and_util(env);
    hook_android_framework(env);
    hook_sensor_classes(env);
    if (engine && engine->hook_classes) engine->hook_classes(env);
    m2_instantiate_runtime_objects(env);
}

void m2_instantiate_runtime_objects(jnivm::ENV *env) {
    if (!env) return;
    const talos_engine_desc_t *engine = talos_engine_find_mode(m2_runtime_state().runtime_mode);
    if (engine && engine->instantiate) engine->instantiate(env);
}
