#ifndef TALOS_ANDROID_CLASSES_M2_INTERNAL_HPP
#define TALOS_ANDROID_CLASSES_M2_INTERNAL_HPP

#include "jni/android_classes_m2.hpp"
#include "loader/abi_bionic.h"

#include <cstdio>
#include <jni.h>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

/* Shared helpers and proxy types for the split M2 Android class TUs. */

template <typename T, typename... Args>
std::shared_ptr<T> make_jobj(jnivm::ENV *env, const char *cls_name, Args &&...args) {
    auto obj = std::make_shared<T>(std::forward<Args>(args)...);
    obj->clazz = env->GetClass(cls_name);
    return obj;
}

inline std::shared_ptr<jnivm::String> make_jstr(jnivm::ENV *env, const std::string &s) {
    auto js = std::make_shared<jnivm::String>(s);
    js->clazz = env->GetClass("java/lang/String");
    return js;
}

inline std::string str_or(const std::shared_ptr<jnivm::String> &s, const char *fallback = "") {
    return s ? std::string(*s) : std::string(fallback);
}

/* ---------------- Shared C++ Proxy Java Types (java.lang/util foundations) ----------------
 * Defined at global scope (not an anonymous namespace) so framework and Unity
 * TUs share one type identity; framework structs reference these directly. */

struct JavaClassLoader : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> findLibrary(jnivm::ENV *env, std::shared_ptr<jnivm::String> libname) {
        if (!libname) return nullptr;
        const std::string &base = *libname;
        const std::string &ld = m2_runtime_state().lib_dir;
        if (ld.empty()) return nullptr;
        std::string candidate = ld + "/lib" + base + ".so";
        if (access(candidate.c_str(), R_OK) == 0) {
            return make_jstr(env, candidate);
        }
        return nullptr;
    }
    std::shared_ptr<jnivm::Class> loadClass(jnivm::ENV *env, std::shared_ptr<jnivm::String> name) {
        if (!name) return nullptr;
        std::string internal = *name;
        for (char &ch : internal) {
            if (ch == '.') ch = '/';
        }
        if (m2_is_denied_class_probe(internal.c_str())) {
            m2_runtime_state().denied_probe_count.fetch_add(1);
            return nullptr;
        }
        return env->GetClass(internal.c_str());
    }
};

struct JavaServiceConnection : jnivm::Extends<jnivm::Object> {};
struct JavaLog : jnivm::Extends<jnivm::Object> {
    static jint emit(std::shared_ptr<jnivm::String> tag, std::shared_ptr<jnivm::String> msg) {
        std::printf("[ANDROID-JAVA][%s] %s\n", str_or(tag).c_str(), str_or(msg).c_str());
        return 0;
    }
};

struct JavaBoolean : jnivm::Extends<jnivm::Object> {
    jboolean val = JNI_FALSE;
    JavaBoolean() = default;
    explicit JavaBoolean(jboolean v) : val(v) {}
    jboolean booleanValue() const { return val; }
};

struct JavaNumber : jnivm::Extends<jnivm::Object> {
    jdouble dval = 0.0;
    JavaNumber() = default;
    explicit JavaNumber(jdouble d) : dval(d) {}
    jint intValue() const { return (jint)dval; }
    jlong longValue() const { return (jlong)dval; }
    jfloat floatValue() const { return (jfloat)dval; }
    jdouble doubleValue() const { return dval; }
};

struct JavaInteger : jnivm::Extends<JavaNumber> {
    JavaInteger() = default;
    explicit JavaInteger(jint v) { dval = (jdouble)v; }
};

struct JavaFloat : jnivm::Extends<JavaNumber> {
    JavaFloat() = default;
    explicit JavaFloat(jfloat v) { dval = (jdouble)v; }
};

struct JavaRunnable : jnivm::Extends<jnivm::Object> {
    void run() {}
};

struct JavaFile : jnivm::Extends<jnivm::Object> {
    std::string path;
    JavaFile() = default;
    explicit JavaFile(std::string p) : path(std::move(p)) {}

    std::shared_ptr<jnivm::String> getPath(jnivm::ENV *env) { return make_jstr(env, path); }
    std::shared_ptr<jnivm::String> getAbsolutePath(jnivm::ENV *env) { return make_jstr(env, path); }
    std::shared_ptr<jnivm::String> getCanonicalPath(jnivm::ENV *env) { return make_jstr(env, path); }
    std::shared_ptr<jnivm::String> toString(jnivm::ENV *env) { return make_jstr(env, path); }
    std::shared_ptr<jnivm::String> getParent(jnivm::ENV *env) {
        size_t pos = path.find_last_of('/');
        if (pos == std::string::npos || pos == 0) return make_jstr(env, "/");
        return make_jstr(env, path.substr(0, pos));
    }
    jboolean exists() const {
        char buf[1024];
        const char *tp = abi_translate_path(path.c_str(), buf, sizeof(buf));
        return access(tp, F_OK) == 0 ? JNI_TRUE : JNI_FALSE;
    }
    jboolean isFile() const {
        char buf[1024];
        const char *tp = abi_translate_path(path.c_str(), buf, sizeof(buf));
        struct stat st;
        return (stat(tp, &st) == 0 && S_ISREG(st.st_mode)) ? JNI_TRUE : JNI_FALSE;
    }
    jboolean isDirectory() const {
        char buf[1024];
        const char *tp = abi_translate_path(path.c_str(), buf, sizeof(buf));
        struct stat st;
        return (stat(tp, &st) == 0 && S_ISDIR(st.st_mode)) ? JNI_TRUE : JNI_FALSE;
    }
    jboolean mkdirs() const {
        char buf[1024];
        const char *tp = abi_translate_path(path.c_str(), buf, sizeof(buf));
        return abi_ensure_dir_recursive(tp) == 0 ? JNI_TRUE : JNI_FALSE;
    }
};

struct JavaIterator : jnivm::Extends<jnivm::Object> {
    std::vector<std::shared_ptr<jnivm::Object>> items;
    size_t idx = 0;
    jboolean hasNext() const { return idx < items.size() ? JNI_TRUE : JNI_FALSE; }
    std::shared_ptr<jnivm::Object> next() {
        return idx < items.size() ? items[idx++] : nullptr;
    }
};

struct JavaSet : jnivm::Extends<jnivm::Object> {
    std::vector<std::shared_ptr<jnivm::Object>> items;
    jint size() const { return (jint)items.size(); }
    std::shared_ptr<JavaIterator> iterator(jnivm::ENV *env) {
        auto it = make_jobj<JavaIterator>(env, "java/util/Iterator");
        it->items = items;
        return it;
    }
};

struct JavaList : jnivm::Extends<jnivm::Object> {
    std::vector<std::shared_ptr<jnivm::Object>> items;
    jint size() const { return (jint)items.size(); }
    jboolean add(std::shared_ptr<jnivm::Object> o) {
        items.push_back(std::move(o));
        return JNI_TRUE;
    }
    std::shared_ptr<jnivm::Object> get(jint i) const {
        return (i >= 0 && (size_t)i < items.size()) ? items[(size_t)i] : nullptr;
    }
    std::shared_ptr<JavaIterator> iterator(jnivm::ENV *env) {
        auto it = make_jobj<JavaIterator>(env, "java/util/Iterator");
        it->items = items;
        return it;
    }
};

struct JavaArrayList : jnivm::Extends<JavaList> {};

struct JavaMapEntry : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::Object> k, v;
    std::shared_ptr<jnivm::Object> getKey() const { return k; }
    std::shared_ptr<jnivm::Object> getValue() const { return v; }
};

struct JavaMap : jnivm::Extends<jnivm::Object> {
    std::unordered_map<std::string, std::shared_ptr<jnivm::Object>> kv;
    jint size() const { return (jint)kv.size(); }
    jboolean containsKey(std::shared_ptr<jnivm::Object> key) const {
        auto s = std::dynamic_pointer_cast<jnivm::String>(key);
        return (s && kv.find(*s) != kv.end()) ? JNI_TRUE : JNI_FALSE;
    }
    std::shared_ptr<jnivm::Object> get(std::shared_ptr<jnivm::Object> key) const {
        auto s = std::dynamic_pointer_cast<jnivm::String>(key);
        if (!s) return nullptr;
        auto it = kv.find(*s);
        return it != kv.end() ? it->second : nullptr;
    }
    std::shared_ptr<jnivm::Object> put(std::shared_ptr<jnivm::Object> key,
                                       std::shared_ptr<jnivm::Object> val) {
        auto s = std::dynamic_pointer_cast<jnivm::String>(key);
        if (!s) return nullptr;
        auto prev = kv[*s];
        kv[*s] = std::move(val);
        return prev;
    }
    std::shared_ptr<JavaSet> entrySet(jnivm::ENV *env) const {
        auto s = make_jobj<JavaSet>(env, "java/util/Set");
        for (const auto &e : kv) {
            auto entry = make_jobj<JavaMapEntry>(env, "java/util/Map$Entry");
            entry->k = make_jstr(env, e.first);
            entry->v = e.second;
            s->items.push_back(entry);
        }
        return s;
    }
};

struct JavaHashMap : jnivm::Extends<JavaMap> {};

/* ---------------- Shared Android constant field storage ----------------
 * Defined in android_framework_m2.cpp; reset by reset_m2_class_globals(). */

struct JavaActivity;

extern jint g_context_mode_private;
extern jint g_context_bind_auto_create;
extern std::shared_ptr<jnivm::String> g_ctx_window_svc;
extern std::shared_ptr<jnivm::String> g_ctx_vibrator_svc;
extern std::shared_ptr<jnivm::String> g_ctx_conn_svc;
extern std::shared_ptr<jnivm::String> g_ctx_audio_svc;
extern std::shared_ptr<jnivm::String> g_ctx_router_svc;
extern std::shared_ptr<jnivm::String> g_ctx_tel_svc;
extern std::shared_ptr<jnivm::String> g_ctx_disp_svc;

extern jint g_pm_get_meta_data;
extern jint g_pm_permission_granted;
extern std::shared_ptr<jnivm::String> g_pm_feat_low_latency;

extern jint g_am_stream_music;
extern jint g_am_focus_gain;
extern jint g_am_focus_granted;
extern std::shared_ptr<jnivm::String> g_am_prop_sample_rate;
extern std::shared_ptr<jnivm::String> g_am_prop_frames;

extern jint g_mr_route_live_video;
extern jint g_cm_type_mobile;
extern jint g_wmlp_keep_screen_on;
extern jint g_ai_orient_unspec;
extern jint g_ai_orient_landscape;
extern jint g_ai_orient_portrait;
extern jint g_ai_orient_sensor;
extern jint g_ai_orient_sensor_land;
extern jint g_ai_orient_sensor_port;
extern jint g_ai_orient_rev_land;
extern jint g_ai_orient_rev_port;
extern jint g_ai_orient_full_sensor;

extern jint g_ke_vol_up;
extern jint g_ke_vol_down;
extern jint g_ke_zoom_in;
extern jint g_ke_zoom_out;

extern std::shared_ptr<jnivm::String> g_build_inc;
extern std::shared_ptr<jnivm::String> g_build_rel;
extern std::shared_ptr<jnivm::String> g_build_id;
extern std::shared_ptr<jnivm::String> g_build_device;
extern std::shared_ptr<jnivm::String> g_build_mfr;
extern std::shared_ptr<jnivm::String> g_build_model;
extern std::shared_ptr<jnivm::String> g_build_tags;
extern std::shared_ptr<jnivm::String> g_build_hw;
extern std::shared_ptr<jnivm::String> g_build_abi;
extern std::shared_ptr<jnivm::String> g_env_media_mounted;
extern std::shared_ptr<jnivm::String> g_set_android_id;
extern std::shared_ptr<jnivm::String> g_set_screen_off;
extern std::shared_ptr<jnivm::String> g_perm_read_phone;
extern std::shared_ptr<jnivm::String> g_perm_vibrate;
extern std::shared_ptr<jnivm::String> g_intent_action_view;
extern std::shared_ptr<JavaActivity> g_unity_current_activity;

/* Registration / hook phases (called in this order by m2_register_all_classes). */
void init_static_strings(jnivm::ENV *env);
void reset_m2_class_globals(void);
void register_java_lang_types(jnivm::ENV *env);
void register_framework_types(jnivm::ENV *env);
void register_unity_framework_types(jnivm::ENV *env);
void register_cocos2dx_framework_types(jnivm::ENV *env);
void register_unity_core_types(jnivm::ENV *env);
void hook_java_lang_and_util(jnivm::ENV *env);
void hook_android_framework(jnivm::ENV *env);
void hook_unity_player(jnivm::ENV *env);
void hook_unity_core(jnivm::ENV *env);
void m2_instantiate_unity(jnivm::ENV *env);
void m2_instantiate_cocos2dx(jnivm::ENV *env);
void m2_instantiate_native_activity(jnivm::ENV *env);
void m2_instantiate_runtime_objects(jnivm::ENV *env);

/* Shared-prefs accessors shared with the Cocos2d-x runtime TU. */
bool        m2_prefs_contains(const char *prefs_key, const char *key);
int32_t     m2_prefs_get_int(const char *prefs_key, const char *key, int32_t def);
float       m2_prefs_get_float(const char *prefs_key, const char *key, float def);
std::string m2_prefs_get_string(const char *prefs_key, const char *key, const char *def);
void        m2_prefs_set_int(const char *prefs_key, const char *key, int32_t value);
void        m2_prefs_set_float(const char *prefs_key, const char *key, float value);
void        m2_prefs_set_string(const char *prefs_key, const char *key, const char *value);
bool        m2_prefs_flush(const char *prefs_key);

/* Cocos2d-x JNI bridge (android_cocos2dx_m2.cpp). */
void register_cocos2dx_types(jnivm::ENV *env);
void hook_cocos2dx(jnivm::ENV *env);
void hook_cocos2dx_framework(jnivm::ENV *env);
int  talos_boot_cocos2dx(so_module *mods, size_t mod_count, const m2_config_t *cfg,
                         void *jnivm_env, void *user_data);

/* Relaxed reflection lookup helpers (defined in android_framework_m2.cpp). */
std::shared_ptr<jnivm::Method> find_method_relaxed(jnivm::ENV *e,
                                                   const std::shared_ptr<jnivm::Class> &root,
                                                   const std::string &name,
                                                   const std::string &sig,
                                                   jboolean is_static);
std::shared_ptr<jnivm::Field> find_field_relaxed(jnivm::ENV *e,
                                                 const std::shared_ptr<jnivm::Class> &root,
                                                 const std::string &name,
                                                 const std::string &sig,
                                                 jboolean is_static);

#endif /* TALOS_ANDROID_CLASSES_M2_INTERNAL_HPP */
