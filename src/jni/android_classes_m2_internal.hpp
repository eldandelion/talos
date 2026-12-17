#ifndef TALOS_ANDROID_CLASSES_M2_INTERNAL_HPP
#define TALOS_ANDROID_CLASSES_M2_INTERNAL_HPP

#include "jni/android_classes_m2.hpp"
#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"

#include <cstdio>
#include <cstring>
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

/* Shared-prefs persistence helpers (defined in android_framework_m2.cpp). */
std::string normalize_prefs_key(const std::string &name);
bool        save_shared_prefs_to_disk(M2RuntimeState &s, const std::string &prefs_key);
void        ensure_shared_prefs_loaded(M2RuntimeState &s, const std::string &prefs_key);

/* ---------------- C++ Proxy Java Hierarchy (android.*) ----------------
 * Shared with engine packs so instantiate/hook callbacks can construct the
 * activity proxies and bind UnityPlayer methods. */

struct JavaBundle : jnivm::Extends<jnivm::Object> {
    std::unordered_map<std::string, bool>        bools;
    std::unordered_map<std::string, jint>        ints;
    std::unordered_map<std::string, jfloat>      floats;
    std::unordered_map<std::string, std::string> strings;

    jboolean containsKey(std::shared_ptr<jnivm::String> key) const {
        if (!key) return JNI_FALSE;
        const std::string &k = *key;
        return (bools.count(k) || ints.count(k) || floats.count(k) || strings.count(k))
                   ? JNI_TRUE : JNI_FALSE;
    }
    jboolean getBoolean(std::shared_ptr<jnivm::String> k) const {
        return getBoolean2(std::move(k), JNI_FALSE);
    }
    jboolean getBoolean2(std::shared_ptr<jnivm::String> k, jboolean def) const {
        if (!k) return def;
        auto it = bools.find(*k);
        return it != bools.end() ? (it->second ? JNI_TRUE : JNI_FALSE) : def;
    }
    jint getInt(std::shared_ptr<jnivm::String> k) const { return getInt2(std::move(k), 0); }
    jint getInt2(std::shared_ptr<jnivm::String> k, jint def) const {
        if (!k) return def;
        auto it = ints.find(*k);
        return it != ints.end() ? it->second : def;
    }
    jfloat getFloat(std::shared_ptr<jnivm::String> k) const { return getFloat2(std::move(k), 0.0f); }
    jfloat getFloat2(std::shared_ptr<jnivm::String> k, jfloat def) const {
        if (!k) return def;
        auto it = floats.find(*k);
        return it != floats.end() ? it->second : def;
    }
    std::shared_ptr<jnivm::String> getString(jnivm::ENV *env, std::shared_ptr<jnivm::String> k) const {
        if (!k) return nullptr;
        auto it = strings.find(*k);
        return it != strings.end() ? make_jstr(env, it->second) : nullptr;
    }
    std::shared_ptr<jnivm::Object> get(jnivm::ENV *env, std::shared_ptr<jnivm::String> k) const {
        if (!k) return nullptr;
        auto si = strings.find(*k);
        if (si != strings.end()) return make_jstr(env, si->second);
        auto ii = ints.find(*k);
        if (ii != ints.end()) {
            return make_jobj<JavaInteger>(env, "java/lang/Integer", ii->second);
        }
        auto bi = bools.find(*k);
        if (bi != bools.end()) {
            return make_jobj<JavaBoolean>(env, "java/lang/Boolean", bi->second ? JNI_TRUE : JNI_FALSE);
        }
        return nullptr;
    }
    void putBoolean(std::shared_ptr<jnivm::String> k, jboolean v) {
        if (k) bools[*k] = (v != JNI_FALSE);
    }
    void putInt(std::shared_ptr<jnivm::String> k, jint v) {
        if (k) ints[*k] = v;
    }
    void putFloat(std::shared_ptr<jnivm::String> k, jfloat v) {
        if (k) floats[*k] = v;
    }
    void putString(std::shared_ptr<jnivm::String> k, std::shared_ptr<jnivm::String> v) {
        if (k && v) strings[*k] = *v;
    }
};

struct JavaComponentName : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getPackageName(jnivm::ENV *env) {
        return make_jstr(env, m2_runtime_state().package_name);
    }
    std::shared_ptr<jnivm::String> getClassName(jnivm::ENV *env) {
        std::string cls = m2_runtime_state().activity_class;
        for (char &ch : cls) {
            if (ch == '/') ch = '.';
        }
        return make_jstr(env, cls);
    }
};

struct JavaUri : jnivm::Extends<jnivm::Object> {
    std::string raw;
    JavaUri() = default;
    explicit JavaUri(std::string s) : raw(std::move(s)) {}
    jboolean isRelative() const { return raw.find("://") == std::string::npos ? JNI_TRUE : JNI_FALSE; }
    std::shared_ptr<jnivm::String> toString(jnivm::ENV *env) { return make_jstr(env, raw); }
};

struct JavaIntent : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaBundle> extras;
    std::shared_ptr<JavaBundle> getExtras(jnivm::ENV *env) {
        if (!extras) extras = make_jobj<JavaBundle>(env, "android/os/Bundle");
        return extras;
    }
    std::shared_ptr<JavaIntent> setPackage(jnivm::ENV *env, std::shared_ptr<jnivm::String>) {
        return make_jobj<JavaIntent>(env, "android/content/Intent");
    }
    std::shared_ptr<JavaIntent> setData(jnivm::ENV *env, std::shared_ptr<JavaUri>) {
        return make_jobj<JavaIntent>(env, "android/content/Intent");
    }
    std::shared_ptr<JavaIntent> setDataAndType(jnivm::ENV *env, std::shared_ptr<JavaUri>, std::shared_ptr<jnivm::String>) {
        return make_jobj<JavaIntent>(env, "android/content/Intent");
    }
};

struct JavaContentResolver : jnivm::Extends<jnivm::Object> {};

struct JavaSharedPreferencesEditor : jnivm::Extends<jnivm::Object> {
    std::string prefs_key = "playerprefs";

    std::shared_ptr<JavaSharedPreferencesEditor> make_next(jnivm::ENV *env) const {
        auto ed = make_jobj<JavaSharedPreferencesEditor>(env, "android/content/SharedPreferences$Editor");
        ed->prefs_key = prefs_key;
        return ed;
    }
    std::shared_ptr<JavaSharedPreferencesEditor> remove(jnivm::ENV *env, std::shared_ptr<jnivm::String> k) {
        if (k) {
            M2RuntimeState &s = m2_runtime_state();
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            auto &b = s.prefs_buckets[prefs_key];
            b.bools.erase(*k);
            b.ints.erase(*k);
            b.floats.erase(*k);
            b.strings.erase(*k);
        }
        return make_next(env);
    }
    std::shared_ptr<JavaSharedPreferencesEditor> putBoolean(jnivm::ENV *env, std::shared_ptr<jnivm::String> k, jboolean v) {
        if (k) {
            M2RuntimeState &s = m2_runtime_state();
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            s.prefs_buckets[prefs_key].bools[*k] = (v != JNI_FALSE);
        }
        return make_next(env);
    }
    std::shared_ptr<JavaSharedPreferencesEditor> putInt(jnivm::ENV *env, std::shared_ptr<jnivm::String> k, jint v) {
        if (k) {
            M2RuntimeState &s = m2_runtime_state();
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            s.prefs_buckets[prefs_key].ints[*k] = v;
        }
        return make_next(env);
    }
    std::shared_ptr<JavaSharedPreferencesEditor> putFloat(jnivm::ENV *env, std::shared_ptr<jnivm::String> k, jfloat v) {
        if (k) {
            M2RuntimeState &s = m2_runtime_state();
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            s.prefs_buckets[prefs_key].floats[*k] = v;
        }
        return make_next(env);
    }
    std::shared_ptr<JavaSharedPreferencesEditor> putString(jnivm::ENV *env, std::shared_ptr<jnivm::String> k,
                                                           std::shared_ptr<jnivm::String> v) {
        if (k && v) {
            M2RuntimeState &s = m2_runtime_state();
            std::lock_guard<std::mutex> lock(s.prefs_mtx);
            s.prefs_buckets[prefs_key].strings[*k] = *v;
        }
        return make_next(env);
    }
    std::shared_ptr<JavaSharedPreferencesEditor> clear(jnivm::ENV *env) {
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto &b = s.prefs_buckets[prefs_key];
        b.bools.clear();
        b.ints.clear();
        b.floats.clear();
        b.strings.clear();
        return make_next(env);
    }
    void apply() {
        (void)save_shared_prefs_to_disk(m2_runtime_state(), prefs_key);
    }
    jboolean commit() const {
        return save_shared_prefs_to_disk(m2_runtime_state(), prefs_key) ? JNI_TRUE : JNI_FALSE;
    }
};

struct JavaSharedPreferences : jnivm::Extends<jnivm::Object> {
    std::string prefs_key = "playerprefs";

    jboolean contains(std::shared_ptr<jnivm::String> k) const {
        if (!k) return JNI_FALSE;
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto it = s.prefs_buckets.find(prefs_key);
        if (it == s.prefs_buckets.end()) return JNI_FALSE;
        const auto &b = it->second;
        return (b.bools.count(*k) || b.ints.count(*k) ||
                b.floats.count(*k) || b.strings.count(*k))
                   ? JNI_TRUE : JNI_FALSE;
    }
    jboolean getBoolean(std::shared_ptr<jnivm::String> k, jboolean def) const {
        if (!k) return def;
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto bit = s.prefs_buckets.find(prefs_key);
        if (bit == s.prefs_buckets.end()) return def;
        auto it = bit->second.bools.find(*k);
        return it != bit->second.bools.end() ? (it->second ? JNI_TRUE : JNI_FALSE) : def;
    }
    jint getInt(std::shared_ptr<jnivm::String> k, jint def) const {
        if (!k) return def;
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto bit = s.prefs_buckets.find(prefs_key);
        if (bit == s.prefs_buckets.end()) return def;
        auto it = bit->second.ints.find(*k);
        return it != bit->second.ints.end() ? it->second : def;
    }
    jfloat getFloat(std::shared_ptr<jnivm::String> k, jfloat def) const {
        if (!k) return def;
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto bit = s.prefs_buckets.find(prefs_key);
        if (bit == s.prefs_buckets.end()) return def;
        auto it = bit->second.floats.find(*k);
        return it != bit->second.floats.end() ? it->second : def;
    }
    std::shared_ptr<jnivm::String> getString(jnivm::ENV *env, std::shared_ptr<jnivm::String> k,
                                             std::shared_ptr<jnivm::String> def) const {
        if (!k) return def;
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto bit = s.prefs_buckets.find(prefs_key);
        if (bit == s.prefs_buckets.end()) return def;
        auto it = bit->second.strings.find(*k);
        return it != bit->second.strings.end() ? make_jstr(env, it->second) : def;
    }
    std::shared_ptr<JavaMap> getAll(jnivm::ENV *env) const {
        auto m = make_jobj<JavaHashMap>(env, "java/util/HashMap");
        M2RuntimeState &s = m2_runtime_state();
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto bit = s.prefs_buckets.find(prefs_key);
        if (bit == s.prefs_buckets.end()) return m;
        const auto &b = bit->second;
        for (const auto &p : b.strings) m->kv[p.first] = make_jstr(env, p.second);
        for (const auto &p : b.ints)    m->kv[p.first] = make_jobj<JavaInteger>(env, "java/lang/Integer", p.second);
        for (const auto &p : b.bools)   m->kv[p.first] = make_jobj<JavaBoolean>(env, "java/lang/Boolean", p.second ? JNI_TRUE : JNI_FALSE);
        for (const auto &p : b.floats)  m->kv[p.first] = make_jobj<JavaFloat>(env, "java/lang/Float", p.second);
        return m;
    }
    std::shared_ptr<JavaSharedPreferencesEditor> edit(jnivm::ENV *env) const {
        auto ed = make_jobj<JavaSharedPreferencesEditor>(env, "android/content/SharedPreferences$Editor");
        ed->prefs_key = prefs_key;
        return ed;
    }
};

struct JavaPackageItemInfo : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaBundle> metaData;
};

struct JavaApplicationInfo : jnivm::Extends<JavaPackageItemInfo> {
    std::shared_ptr<jnivm::String> nativeLibraryDir;
    std::shared_ptr<jnivm::String> sourceDir;
    std::shared_ptr<jnivm::String> publicSourceDir;
    std::shared_ptr<jnivm::String> dataDir;
};

struct JavaActivityInfo : jnivm::Extends<JavaPackageItemInfo> {
    jint screenOrientation = 0;
};

struct JavaResolveInfo : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaActivityInfo> activityInfo;
};

struct JavaPackageInfo : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> packageName;
    jint versionCode = 170000014;
    std::shared_ptr<jnivm::String> versionName;
    std::shared_ptr<JavaApplicationInfo> applicationInfo;
};

struct JavaPackageManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaApplicationInfo> getApplicationInfo(jnivm::ENV *env,
                                                              std::shared_ptr<jnivm::String>, jint) {
        const M2RuntimeState &s = m2_runtime_state();
        auto ai = make_jobj<JavaApplicationInfo>(env, "android/content/pm/ApplicationInfo");
        ai->metaData = make_jobj<JavaBundle>(env, "android/os/Bundle");
        ai->metaData->bools["unityplayer.ForwardNativeEventsToDalvik"] = true;
        ai->metaData->bools["unityplayer.SkipPermissionsDialog"] = true;
        ai->nativeLibraryDir = make_jstr(env, s.lib_dir);
        ai->sourceDir = make_jstr(env, s.apk_path);
        ai->publicSourceDir = make_jstr(env, s.apk_path);
        ai->dataDir = make_jstr(env, s.data_dir);
        return ai;
    }
    std::shared_ptr<JavaPackageInfo> getPackageInfo(jnivm::ENV *env,
                                                      std::shared_ptr<jnivm::String> pkg, jint flags) {
        const M2RuntimeState &s = m2_runtime_state();
        auto pi = make_jobj<JavaPackageInfo>(env, "android/content/pm/PackageInfo");
        pi->packageName = make_jstr(env, s.package_name);
        pi->versionCode = (jint)s.version_code;
        pi->versionName = make_jstr(env, s.version_name);
        pi->applicationInfo = getApplicationInfo(env, std::move(pkg), flags);
        return pi;
    }
    std::shared_ptr<JavaActivityInfo> getActivityInfo(jnivm::ENV *env,
                                                        std::shared_ptr<JavaComponentName>, jint) {
        auto acti = make_jobj<JavaActivityInfo>(env, "android/content/pm/ActivityInfo");
        acti->metaData = make_jobj<JavaBundle>(env, "android/os/Bundle");
        acti->metaData->bools["unityplayer.ForwardNativeEventsToDalvik"] = true;
        acti->metaData->bools["unityplayer.SkipPermissionsDialog"] = true;
        acti->screenOrientation = 0;
        return acti;
    }
    std::shared_ptr<jnivm::String> getInstallerPackageName(jnivm::ENV *env,
                                                           std::shared_ptr<jnivm::String>) {
        return make_jstr(env, "");
    }
    jboolean hasSystemFeature(std::shared_ptr<jnivm::String> feat) const {
        if (!feat) return JNI_FALSE;
        const std::string &f = *feat;
        if (f == "android.hardware.touchscreen" || f == "android.hardware.gamepad" ||
            f == "android.hardware.sensor.accelerometer" ||
            f == "android.hardware.sensor.gyroscope") {
            return JNI_TRUE;
        }
        if (f == "android.hardware.audio.low_latency") {
            if (void *h = abi_dlopen("libOpenSLES.so", 0)) {
                abi_dlclose(h);
                return JNI_TRUE;
            }
            (void)abi_dlerror();
            return JNI_FALSE;
        }
        return JNI_FALSE;
    }
    std::shared_ptr<JavaResolveInfo> resolveActivity(std::shared_ptr<JavaIntent>, jint) {
        return nullptr;
    }
    jint checkPermission(std::shared_ptr<jnivm::String>, std::shared_ptr<jnivm::String>) {
        return 0; /* PERMISSION_GRANTED */
    }
};

struct JavaDisplayMetrics : jnivm::Extends<jnivm::Object> {
    jint   widthPixels = 480;
    jint   heightPixels = 320;
    jfloat density = 1.0f;
    jint   densityDpi = 160;
    jfloat scaledDensity = 1.0f;
    jfloat xdpi = 160.0f;
    jfloat ydpi = 160.0f;
};

struct JavaDisplay : jnivm::Extends<jnivm::Object> {
    jint   getDisplayId() const { return 0; }
    jint   getWidth() const { return (jint)m2_runtime_state().display_width; }
    jint   getHeight() const { return (jint)m2_runtime_state().display_height; }
    jint   getRawWidth() const { return (jint)m2_runtime_state().display_width; }
    jint   getRawHeight() const { return (jint)m2_runtime_state().display_height; }
    jint   getRotation() const { return 0; }
    jfloat getRefreshRate() const { return 60.0f; }
    void   fillMetrics(std::shared_ptr<JavaDisplayMetrics> dm) const {
        if (!dm) return;
        const M2RuntimeState &s = m2_runtime_state();
        jfloat dens = (s.display_dpi > 0) ? ((jfloat)s.display_dpi / 160.0f) : 1.0f;
        jfloat dpi_f = (s.display_dpi > 0) ? (jfloat)s.display_dpi : 160.0f;
        dm->widthPixels = (jint)s.display_width;
        dm->heightPixels = (jint)s.display_height;
        dm->density = dens;
        dm->densityDpi = (jint)(s.display_dpi > 0 ? s.display_dpi : 160);
        dm->scaledDensity = dens;
        dm->xdpi = dpi_f;
        dm->ydpi = dpi_f;
    }
};

struct JavaWindowManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaDisplay> getDefaultDisplay(jnivm::ENV *env) {
        return make_jobj<JavaDisplay>(env, "android/view/Display");
    }
};

struct JavaWindowManagerLayoutParams : jnivm::Extends<jnivm::Object> {
    jfloat screenBrightness = 1.0f;
};

struct JavaSurface : jnivm::Extends<jnivm::Object> {
    jboolean isValid() const { return JNI_TRUE; }
    void     release() {}
};

struct JavaView : jnivm::Extends<jnivm::Object> {};

struct JavaWindow : jnivm::Extends<jnivm::Object> {
    void setFlags(jint, jint) {}
    void setFormat(jint) {}
    std::shared_ptr<JavaView> getDecorView(jnivm::ENV *env) {
        return make_jobj<JavaView>(env, "android/view/View");
    }
    std::shared_ptr<JavaWindowManagerLayoutParams> getAttributes(jnivm::ENV *env) {
        return make_jobj<JavaWindowManagerLayoutParams>(env, "android/view/WindowManager$LayoutParams");
    }
};

struct JavaDisplayManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaDisplay> getDisplay(jnivm::ENV *env, jint) {
        return make_jobj<JavaDisplay>(env, "android/view/Display");
    }
};

struct JavaAudioManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getProperty(jnivm::ENV *env, std::shared_ptr<jnivm::String> k) {
        if (k && *k == "android.media.property.OUTPUT_SAMPLE_RATE") return make_jstr(env, "44100");
        if (k && *k == "android.media.property.OUTPUT_FRAMES_PER_BUFFER") return make_jstr(env, "512");
        return nullptr;
    }
    jint requestAudioFocus(std::shared_ptr<jnivm::Object>, jint, jint) { return 1; }
    jint abandonAudioFocus(std::shared_ptr<jnivm::Object>) { return 1; }
    jboolean isBluetoothA2dpOn() { return JNI_FALSE; }
    jint getStreamVolume(jint) { return 15; }
    jint getStreamMaxVolume(jint) { return 15; }
    jboolean isMusicActive() { return JNI_FALSE; }
};

struct JavaAudioSystem : jnivm::Extends<jnivm::Object> {};

struct JavaMediaRouterRouteInfo : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaDisplay> getPresentationDisplay() { return nullptr; }
};

struct JavaMediaRouter : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaMediaRouterRouteInfo> getSelectedRoute(jint) { return nullptr; }
};

struct JavaNetworkInfo : jnivm::Extends<jnivm::Object> {
    jint     getType() const { return 1; /* TYPE_WIFI */ }
    jboolean isConnected() const { return JNI_FALSE; }
};

struct JavaConnectivityManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaNetworkInfo> getActiveNetworkInfo(jnivm::ENV *env) {
        return make_jobj<JavaNetworkInfo>(env, "android/net/NetworkInfo");
    }
};

struct JavaTelephonyManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getDeviceId(jnivm::ENV *env) { return make_jstr(env, ""); }
    std::shared_ptr<jnivm::String> getNetworkCountryIso(jnivm::ENV *env) { return make_jstr(env, "us"); }
};

struct JavaVibrator : jnivm::Extends<jnivm::Object> {
    jboolean hasVibrator() const { return JNI_FALSE; }
    void     vibrate1(jlong) {}
    void     cancel() {}
};

struct JavaInputDeviceMotionRange : jnivm::Extends<jnivm::Object> {
    jint   source = 0x01000010; /* SOURCE_JOYSTICK */
    jint   axis = 0;
    jfloat min_val = -1.0f;
    jfloat max_val = 1.0f;
    jfloat range_val = 2.0f;

    jint   getSource() const { return source; }
    jint   getAxis() const { return axis; }
    jfloat getRange() const { return range_val; }
    jfloat getMin() const { return min_val; }
    jfloat getMax() const { return max_val; }
    jfloat getFlat() const { return 0.04f; }
    jfloat getFuzz() const { return 0.01f; }
    jfloat getResolution() const { return 0.01f; }
};

struct AxisRangeSpec {
    jint   axis;
    jfloat min_v;
    jfloat max_v;
    jfloat rng_v;
};

inline const AxisRangeSpec k_gamepad_axis_ranges[] = {
    {0,  -1.0f, 1.0f, 2.0f}, /* AXIS_X */
    {1,  -1.0f, 1.0f, 2.0f}, /* AXIS_Y */
    {11, -1.0f, 1.0f, 2.0f}, /* AXIS_Z */
    {12, -1.0f, 1.0f, 2.0f}, /* AXIS_RX */
    {13, -1.0f, 1.0f, 2.0f}, /* AXIS_RY */
    {14, -1.0f, 1.0f, 2.0f}, /* AXIS_RZ */
    {15, -1.0f, 1.0f, 2.0f}, /* AXIS_HAT_X */
    {16, -1.0f, 1.0f, 2.0f}, /* AXIS_HAT_Y */
    {17,  0.0f, 1.0f, 1.0f}, /* AXIS_LTRIGGER */
    {18,  0.0f, 1.0f, 1.0f}, /* AXIS_RTRIGGER */
    {22,  0.0f, 1.0f, 1.0f}, /* AXIS_GAS */
    {23,  0.0f, 1.0f, 1.0f}, /* AXIS_BRAKE */
};

struct JavaInputDevice : jnivm::Extends<jnivm::Object> {
    jint        device_id = 1;
    jint        sources = 0x01000711; /* KEYBOARD | DPAD | GAMEPAD | JOYSTICK */
    std::string dev_name = "Generic Gamepad";
    std::string dev_desc = "talos-gamepad";

    jint getId() const { return device_id; }
    std::shared_ptr<jnivm::String> getName(jnivm::ENV *env) { return make_jstr(env, dev_name); }
    std::shared_ptr<jnivm::String> getDescriptor(jnivm::ENV *env) { return make_jstr(env, dev_desc); }
    jint getSources() const { return sources; }
    std::shared_ptr<JavaInputDeviceMotionRange> getMotionRange(jnivm::ENV *env, jint axis) {
        for (const auto &sp : k_gamepad_axis_ranges) {
            if (sp.axis == axis) {
                auto mr = make_jobj<JavaInputDeviceMotionRange>(env, "android/view/InputDevice$MotionRange");
                mr->source = 0x01000010;
                mr->axis = sp.axis;
                mr->min_val = sp.min_v;
                mr->max_val = sp.max_v;
                mr->range_val = sp.rng_v;
                return mr;
            }
        }
        return nullptr;
    }
    std::shared_ptr<JavaList> getMotionRanges(jnivm::ENV *env) {
        auto lst = make_jobj<JavaArrayList>(env, "java/util/ArrayList");
        for (const auto &sp : k_gamepad_axis_ranges) {
            auto mr = make_jobj<JavaInputDeviceMotionRange>(env, "android/view/InputDevice$MotionRange");
            mr->source = 0x01000010;
            mr->axis = sp.axis;
            mr->min_val = sp.min_v;
            mr->max_val = sp.max_v;
            mr->range_val = sp.rng_v;
            lst->items.push_back(mr);
        }
        return lst;
    }
};

struct JavaInputEvent : jnivm::Extends<jnivm::Object> {
    jint device_id = 0;
    jint source = 0;

    jint getDeviceId() const { return device_id; }
    jint getSource() const { return source; }
};

struct JavaKeyEvent : jnivm::Extends<JavaInputEvent> {
    jint action = 0;
    jint keycode = 0;
    jint meta_state = 0;
    jint repeat_count = 0;

    jint getAction() const { return action; }
    jint getKeyCode() const { return keycode; }
    jint getMetaState() const { return meta_state; }
    jint getRepeatCount() const { return repeat_count; }
    std::shared_ptr<jnivm::String> getCharacters(jnivm::ENV *env) { return make_jstr(env, ""); }
};

struct JavaMotionEvent : jnivm::Extends<JavaInputEvent> {
    jint  action = 0;
    jint  pointer_count = 1;
    jint  pointer_ids[M2_INPUT_MAX_POINTERS] = {0, 1};
    jfloat x[M2_INPUT_MAX_POINTERS] = {};
    jfloat y[M2_INPUT_MAX_POINTERS] = {};
    jint  button_state = 0;
    jint  tool_type = 0;
    jlong event_time_ms = 0;
    jfloat axes[M2_INPUT_MAX_AXES] = {};

    jint   getAction() const { return action; }
    jint   getActionMasked() const { return action & 0xFF; }
    jint   getActionIndex() const { return (action & 0xFF00) >> 8; }
    jint   getPointerCount() const { return pointer_count; }
    jint   getPointerId(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < M2_INPUT_MAX_POINTERS)
                   ? pointer_ids[idx] : 0;
    }
    jfloat getX(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < M2_INPUT_MAX_POINTERS)
                   ? x[idx] : x[0];
    }
    jfloat getY(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < M2_INPUT_MAX_POINTERS)
                   ? y[idx] : y[0];
    }
    jfloat getAxisValue(jint axis) const {
        return (axis >= 0 && axis < M2_INPUT_MAX_AXES) ? axes[axis] : 0.0f;
    }
    jfloat getAxisValue2(jint axis, jint pointer_idx) const {
        if (axis == 0 && pointer_idx > 0 && pointer_idx < pointer_count &&
            pointer_idx < M2_INPUT_MAX_POINTERS) {
            return getX(pointer_idx);
        }
        if (axis == 1 && pointer_idx > 0 && pointer_idx < pointer_count &&
            pointer_idx < M2_INPUT_MAX_POINTERS) {
            return getY(pointer_idx);
        }
        return getAxisValue(axis);
    }
    jint   getToolType(jint idx) const { (void)idx; return tool_type; }
    jint   getButtonState() const { return button_state; }
    jint   getHistorySize() const { return 0; }
    jlong  getEventTime() const { return event_time_ms; }
    jlong  getHistoricalEventTime(jint) const { return event_time_ms; }
    jfloat getHistoricalX(jint, jint p) const { return getX(p); }
    jfloat getHistoricalY(jint, jint p) const { return getY(p); }

    static std::shared_ptr<JavaMotionEvent> obtainFrom(jnivm::ENV *env,
                                                       std::shared_ptr<JavaMotionEvent> src) {
        auto dst = make_jobj<JavaMotionEvent>(env, "android/view/MotionEvent");
        if (src) {
            dst->device_id = src->device_id;
            dst->source = src->source;
            dst->action = src->action;
            dst->pointer_count = src->pointer_count;
            std::memcpy(dst->pointer_ids, src->pointer_ids, sizeof(dst->pointer_ids));
            std::memcpy(dst->x, src->x, sizeof(dst->x));
            std::memcpy(dst->y, src->y, sizeof(dst->y));
            dst->button_state = src->button_state;
            dst->tool_type = src->tool_type;
            dst->event_time_ms = src->event_time_ms;
            std::memcpy(dst->axes, src->axes, sizeof(dst->axes));
        }
        return dst;
    }
    void recycle() {}
};

struct JavaKeyCharacterMap : jnivm::Extends<jnivm::Object> {
    jint get(jint, jint) const { return 0; }
};

struct JavaMimeTypeMap : jnivm::Extends<jnivm::Object> {};

struct JavaAssetManager : jnivm::Extends<jnivm::Object> {};

/* ---------------- Android sensor proxies (android_sensor_m2.cpp) ---------------- */

struct JavaSensor : jnivm::Extends<jnivm::Object> {
    jint type = 0;
    jint handle = 0;
    jint version = 1;
    jfloat max_range = 0.0f;
    jfloat resolution = 0.0f;
    jfloat power = 0.0f;
    jint min_delay = 0;
    jint fifo_max_event_count = 0;
    jint fifo_reserved_event_count = 0;
    jint reporting_mode = 0;
    jboolean wake_up = JNI_FALSE;
    std::shared_ptr<jnivm::String> name;
    std::shared_ptr<jnivm::String> vendor;
    std::shared_ptr<jnivm::String> string_type;

    jint getType() const { return type; }
    jint getHandle() const { return handle; }
    jint getVersion() const { return version; }
    jfloat getMaximumRange() const { return max_range; }
    jfloat getResolution() const { return resolution; }
    jfloat getPower() const { return power; }
    jint getMinDelay() const { return min_delay; }
    jint getFifoMaxEventCount() const { return fifo_max_event_count; }
    jint getFifoReservedEventCount() const { return fifo_reserved_event_count; }
    jint getReportingMode() const { return reporting_mode; }
    jboolean isWakeUpSensor() const { return wake_up; }
    std::shared_ptr<jnivm::String> getName() const { return name; }
    std::shared_ptr<jnivm::String> getVendor() const { return vendor; }
    std::shared_ptr<jnivm::String> getStringType() const { return string_type; }
};

struct JavaSensorEvent : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaSensor> sensor;
    jint accuracy = 0;
    jlong timestamp = 0;
    std::shared_ptr<jnivm::Array<jfloat>> values;
};

struct JavaSensorManager : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<JavaSensor> getDefaultSensor(jnivm::ENV *env, jint type);
    std::shared_ptr<JavaSensor> getDefaultSensorWakeUp(jnivm::ENV *env, jint type,
                                                        jboolean wake_up);
    std::shared_ptr<JavaList> getSensorList(jnivm::ENV *env, jint type);
    jboolean registerListener(std::shared_ptr<jnivm::Object> listener,
                              std::shared_ptr<JavaSensor> sensor, jint sampling_period_us);
    jboolean registerListenerWithLatency(std::shared_ptr<jnivm::Object> listener,
                                         std::shared_ptr<JavaSensor> sensor,
                                         jint sampling_period_us,
                                         jint max_report_latency_us);
    jboolean registerListenerWithHandler(std::shared_ptr<jnivm::Object> listener,
                                         std::shared_ptr<JavaSensor> sensor,
                                         jint sampling_period_us,
                                         std::shared_ptr<jnivm::Object> handler);
    void unregisterListener(std::shared_ptr<jnivm::Object> listener);
    void unregisterListenerForSensor(std::shared_ptr<jnivm::Object> listener,
                                     std::shared_ptr<JavaSensor> sensor);
};

struct JavaContext : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getPackageName(jnivm::ENV *env) {
        return make_jstr(env, m2_runtime_state().package_name);
    }
    std::shared_ptr<jnivm::String> getPackageCodePath(jnivm::ENV *env) {
        return make_jstr(env, m2_runtime_state().apk_path);
    }
    std::shared_ptr<jnivm::String> getPackageResourcePath(jnivm::ENV *env) {
        return make_jstr(env, m2_runtime_state().apk_path);
    }
    std::shared_ptr<JavaFile> getFilesDir(jnivm::ENV *env) {
        return make_jobj<JavaFile>(env, "java/io/File", m2_runtime_state().files_dir);
    }
    std::shared_ptr<JavaFile> getCacheDir(jnivm::ENV *env) {
        return make_jobj<JavaFile>(env, "java/io/File", m2_runtime_state().cache_dir);
    }
    std::shared_ptr<JavaFile> getExternalFilesDir(jnivm::ENV *env, std::shared_ptr<jnivm::String> sub) {
        std::string p = m2_runtime_state().ext_files_dir;
        if (sub && !sub->empty()) {
            p += "/" + *sub;
            abi_ensure_dir_recursive(p.c_str());
        }
        return make_jobj<JavaFile>(env, "java/io/File", p);
    }
    std::shared_ptr<JavaFile> getExternalCacheDir(jnivm::ENV *env) {
        return make_jobj<JavaFile>(env, "java/io/File", m2_runtime_state().ext_cache_dir);
    }
    std::shared_ptr<JavaFile> getDir(jnivm::ENV *env, std::shared_ptr<jnivm::String> name, jint) {
        std::string p = m2_runtime_state().data_dir + "/" + str_or(name, "dir");
        abi_ensure_dir_recursive(p.c_str());
        return make_jobj<JavaFile>(env, "java/io/File", p);
    }
    std::shared_ptr<JavaPackageManager> getPackageManager(jnivm::ENV *env) {
        return make_jobj<JavaPackageManager>(env, "android/content/pm/PackageManager");
    }
    std::shared_ptr<JavaApplicationInfo> getApplicationInfo(jnivm::ENV *env) {
        return getPackageManager(env)->getApplicationInfo(env, getPackageName(env), 128);
    }
    std::shared_ptr<JavaContentResolver> getContentResolver(jnivm::ENV *env) {
        return make_jobj<JavaContentResolver>(env, "android/content/ContentResolver");
    }
    std::shared_ptr<JavaClassLoader> getClassLoader(jnivm::ENV *env) {
        return make_jobj<JavaClassLoader>(env, "java/lang/ClassLoader");
    }
    std::shared_ptr<JavaAssetManager> getAssets(jnivm::ENV *env) {
        return make_jobj<JavaAssetManager>(env, "android/content/res/AssetManager");
    }
    std::shared_ptr<JavaContext> getApplicationContext(jnivm::ENV *) {
        return std::dynamic_pointer_cast<JavaContext>(shared_from_this());
    }
    std::shared_ptr<JavaSharedPreferences> getSharedPreferences(jnivm::ENV *env,
                                                                std::shared_ptr<jnivm::String> name, jint) {
        std::string key = normalize_prefs_key(str_or(name));
        ensure_shared_prefs_loaded(m2_runtime_state(), key);
        auto sp = make_jobj<JavaSharedPreferences>(env, "android/content/SharedPreferences");
        sp->prefs_key = std::move(key);
        return sp;
    }
    std::shared_ptr<jnivm::Object> getSystemService(jnivm::ENV *env, std::shared_ptr<jnivm::String> name) {
        if (!name) return nullptr;
        const std::string &n = *name;
        if (n == "window")       return make_jobj<JavaWindowManager>(env, "android/view/WindowManager");
        if (n == "audio")        return make_jobj<JavaAudioManager>(env, "android/media/AudioManager");
        if (n == "connectivity") return make_jobj<JavaConnectivityManager>(env, "android/net/ConnectivityManager");
        if (n == "phone")        return make_jobj<JavaTelephonyManager>(env, "android/telephony/TelephonyManager");
        if (n == "vibrator")     return make_jobj<JavaVibrator>(env, "android/os/Vibrator");
        if (n == "display")      return make_jobj<JavaDisplayManager>(env, "android/hardware/display/DisplayManager");
        if (n == "sensor")       return make_jobj<JavaSensorManager>(env, "android/hardware/SensorManager");
        return nullptr;
    }
    jint checkCallingOrSelfPermission(std::shared_ptr<jnivm::String>) { return 0; }
    jint checkSelfPermission(std::shared_ptr<jnivm::String>) { return 0; }
    jint checkPermission(std::shared_ptr<jnivm::String>, jint, jint) { return 0; }
    void startActivity(std::shared_ptr<JavaIntent>) {}
    jboolean bindService(std::shared_ptr<JavaIntent>, std::shared_ptr<JavaServiceConnection>, jint) { return JNI_FALSE; }
    void unbindService(std::shared_ptr<JavaServiceConnection>) {}
};

struct JavaActivity : jnivm::Extends<JavaContext> {
    std::shared_ptr<JavaIntent> getIntent(jnivm::ENV *env) {
        return make_jobj<JavaIntent>(env, "android/content/Intent");
    }
    std::shared_ptr<JavaWindow> getWindow(jnivm::ENV *env) {
        return make_jobj<JavaWindow>(env, "android/view/Window");
    }
    std::shared_ptr<JavaWindowManager> getWindowManager(jnivm::ENV *env) {
        return make_jobj<JavaWindowManager>(env, "android/view/WindowManager");
    }
    std::shared_ptr<JavaComponentName> getComponentName(jnivm::ENV *env) {
        return make_jobj<JavaComponentName>(env, "android/content/ComponentName");
    }
    std::shared_ptr<JavaSharedPreferences> getPreferences(jnivm::ENV *env, jint) {
        ensure_shared_prefs_loaded(m2_runtime_state(), "playerprefs");
        auto sp = make_jobj<JavaSharedPreferences>(env, "android/content/SharedPreferences");
        sp->prefs_key = "playerprefs";
        return sp;
    }
    void setRequestedOrientation(jint o) { m2_runtime_state().orientation.store(o); }
    jint getRequestedOrientation() const { return m2_runtime_state().orientation.load(); }
    void runOnUiThread(jnivm::ENV *env, std::shared_ptr<JavaRunnable> r) {
        if (!r || !env) return;
        auto cl = r->getClassInternal(env);
        if (!cl) return;
        std::shared_ptr<jnivm::Method> run_m;
        {
            std::lock_guard<std::recursive_mutex> lock(cl->mtx);
            for (auto &m : cl->methods) {
                if (m && m->nativehandle && m->name == "run" && m->signature == "()V") {
                    run_m = m;
                    break;
                }
            }
        }
        if (run_m) {
            run_m->invoke(*env->GetJNIEnv(), r.get());
        }
    }
    jboolean isFinishing() const { return m2_runtime_state().finishing.load() ? JNI_TRUE : JNI_FALSE; }
    void finish() { m2_runtime_state().finishing.store(true); }
};

struct JavaApplicationErrorReport : jnivm::Extends<jnivm::Object> {};

struct JavaUnityPlayerActivity : jnivm::Extends<JavaActivity> {
    std::shared_ptr<JavaUnityPlayer> mUnityPlayer;
};

struct JavaNativeActivity : jnivm::Extends<JavaActivity> {
};

struct JavaCocos2dxActivity : jnivm::Extends<JavaActivity> {
};

struct JavaUnityPlayer : jnivm::Extends<JavaView> {
    std::shared_ptr<JavaBundle> settings;

    std::shared_ptr<JavaBundle> getSettings(jnivm::ENV *env) {
        if (!settings) {
            const M2RuntimeState &s = m2_runtime_state();
            settings = make_jobj<JavaBundle>(env, "android/os/Bundle");
            settings->ints["splash_mode"] = 1;
            settings->bools["useObb"] = !s.obb_path.empty();
            for (const auto &es : s.extra_settings) {
                if (es.key.empty()) continue;
                if (es.type == M2_SETTING_BOOL) {
                    settings->bools[es.key] = es.bool_val;
                } else if (es.type == M2_SETTING_INT) {
                    settings->ints[es.key] = es.int_val;
                } else if (es.type == M2_SETTING_STRING) {
                    settings->strings[es.key] = es.str_val;
                }
            }
        }
        return settings;
    }
    jint getSplashMode() const { return 1; }
    std::shared_ptr<JavaView> getView() {
        return std::dynamic_pointer_cast<JavaView>(shared_from_this());
    }
    void executeGLThreadJobs() {}
    jboolean displayChanged(jint, std::shared_ptr<JavaSurface>) { return JNI_TRUE; }
    jboolean installPresentationDisplay(jint) { return JNI_FALSE; }
    void disableLogger() {}
    jboolean loadLibrary(std::shared_ptr<jnivm::String> lib) {
        if (!lib) return JNI_FALSE;
        return (*lib == "unity" || *lib == "main" || *lib == "il2cpp") ? JNI_TRUE : JNI_FALSE;
    }
    void kill() { m2_runtime_state().quit_requested.store(true); }
    jboolean isFinishing() const { return m2_runtime_state().finishing.load() ? JNI_TRUE : JNI_FALSE; }
    void setFullscreen(jboolean) {}
    void startActivityIndicator() {}
    void stopActivityIndicator() {}
    void showSoftInput(std::shared_ptr<jnivm::String>, jint, jboolean, jboolean, jboolean, jboolean,
                       std::shared_ptr<jnivm::String>) {}
    void setSoftInputStr(std::shared_ptr<jnivm::String>) {}
    void hideSoftInput() {}
    void showVideoPlayer(std::shared_ptr<jnivm::String> file, jint, jint, jint, jboolean, jint, jint) {
        printf("[M2] UnityPlayer.showVideoPlayer(\"%s\") skipped in headless M2\n",
               file ? file->c_str() : "(null)");
    }
    void hideVideoPlayer() {}
    std::shared_ptr<jnivm::Array<jint>> initCamera(jint, jint, jint, jint) { return nullptr; }
    jint getNumCameras() { return 0; }
    void closeCamera(jint) {}
    jboolean isCameraFrontFacing(jint) { return JNI_FALSE; }
    jint getCameraOrientation(jint) { return 0; }
    void addPhoneCallListener() {}
    jboolean Location_IsServiceEnabledByUser() { return JNI_FALSE; }
    void Location_SetDesiredAccuracy(jfloat) {}
    void Location_SetDistanceFilter(jfloat) {}
    void Location_StartUpdatingLocation() {}
    void Location_StopUpdatingLocation() {}
};

/* Instantiate an engine activity proxy: honors an explicit activity_class
 * override, else falls back to the engine descriptor's default_activity. For
 * overrides, install base-class and Instantiate shims so JNI lookups resolve
 * the engine's proxy base type. */
template <typename T>
std::shared_ptr<T> m2_instantiate_activity(jnivm::ENV *env, const char *default_activity) {
    M2RuntimeState &s = m2_runtime_state();
    const char *base_cls = default_activity ? default_activity : "";
    std::string act_cls = s.activity_class.empty() ? std::string(base_cls) : s.activity_class;
    auto act_obj = make_jobj<T>(env, act_cls.c_str());
    if (act_cls != base_cls) {
        auto act_cl = env->GetClass(act_cls.c_str());
        if (!act_cl->baseclasses) {
            act_cl->baseclasses = [base_cls](jnivm::ENV *e) -> std::vector<std::shared_ptr<jnivm::Class>> {
                return {e->GetClass(base_cls)};
            };
        }
        if (!act_cl->Instantiate) {
            act_cl->Instantiate = [](jnivm::ENV *) -> std::shared_ptr<jnivm::Object> {
                return std::make_shared<T>();
            };
        }
    }
    return act_obj;
}

/* ---------------- Shared Android constant field storage ----------------
 * Defined in android_framework_m2.cpp; reset by reset_m2_class_globals(). */

extern jint g_context_mode_private;
extern jint g_context_bind_auto_create;
extern std::shared_ptr<jnivm::String> g_ctx_window_svc;
extern std::shared_ptr<jnivm::String> g_ctx_vibrator_svc;
extern std::shared_ptr<jnivm::String> g_ctx_conn_svc;
extern std::shared_ptr<jnivm::String> g_ctx_audio_svc;
extern std::shared_ptr<jnivm::String> g_ctx_router_svc;
extern std::shared_ptr<jnivm::String> g_ctx_tel_svc;
extern std::shared_ptr<jnivm::String> g_ctx_disp_svc;
extern std::shared_ptr<jnivm::String> g_ctx_sensor_svc;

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
void register_sensor_types(jnivm::ENV *env);
void register_unity_framework_types(jnivm::ENV *env);
void register_cocos2dx_framework_types(jnivm::ENV *env);
void register_unity_core_types(jnivm::ENV *env);
void hook_java_lang_and_util(jnivm::ENV *env);
void hook_android_framework(jnivm::ENV *env);
void hook_sensor_classes(jnivm::ENV *env);
void hook_unity_core(jnivm::ENV *env);
void m2_instantiate_runtime_objects(jnivm::ENV *env);
void m2_sensor_reset(void);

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
