#include "jni/android_classes_m2.hpp"
#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/talos_jni_ext.hpp"

#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <jni.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {
void reset_m2_class_globals(void);

std::string normalize_prefs_key(const std::string &name) {
    if (name.empty()) return "playerprefs";
    std::string lower;
    lower.reserve(name.size());
    for (unsigned char c : name) {
        lower.push_back((char)std::tolower(c));
    }
    if (lower.find("playerprefs") != std::string::npos) {
        return "playerprefs";
    }
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (std::isalnum(c) || c == '.' || c == '_' || c == '-') {
            out.push_back((char)c);
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "playerprefs" : out;
}

std::string prefs_file_path(const M2RuntimeState &s, const std::string &prefs_key) {
    if (s.data_dir.empty()) return "";
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    return s.data_dir + "/shared_prefs/" + key + ".tsv";
}

std::string escape_pref_field(const std::string &in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        if (c == '\\') out += "\\\\";
        else if (c == '\t') out += "\\t";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else out.push_back((char)c);
    }
    return out;
}

std::string unescape_pref_field(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            char n = in[++i];
            if (n == '\\') out.push_back('\\');
            else if (n == 't') out.push_back('\t');
            else if (n == 'n') out.push_back('\n');
            else if (n == 'r') out.push_back('\r');
            else out.push_back(n);
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

bool save_shared_prefs_to_disk(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    std::string dst = prefs_file_path(s, key);
    if (dst.empty()) return false;
    std::string dir = s.data_dir + "/shared_prefs";
    if (abi_ensure_dir_recursive(dir.c_str()) != 0) return false;

    static std::atomic<uint64_t> tmp_seq{0};
    char tmp_buf[64];
    std::snprintf(tmp_buf, sizeof(tmp_buf), ".tmp.%ld.%llu",
                  (long)getpid(), (unsigned long long)tmp_seq.fetch_add(1));
    std::string tmp = dst + tmp_buf;
    FILE *fp = std::fopen(tmp.c_str(), "wb");
    if (!fp) return false;

    std::unordered_map<std::string, bool> bools_snap;
    std::unordered_map<std::string, int32_t> ints_snap;
    std::unordered_map<std::string, float> floats_snap;
    std::unordered_map<std::string, std::string> strings_snap;
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        const auto &b = s.prefs_buckets[key];
        bools_snap = b.bools;
        ints_snap = b.ints;
        floats_snap = b.floats;
        strings_snap = b.strings;
    }

    bool ok = true;
    for (const auto &kv : bools_snap) {
        if (std::fprintf(fp, "B\t%s\t%d\n", escape_pref_field(kv.first).c_str(), kv.second ? 1 : 0) < 0) {
            ok = false;
            break;
        }
    }
    if (ok) {
        for (const auto &kv : ints_snap) {
            if (std::fprintf(fp, "I\t%s\t%d\n", escape_pref_field(kv.first).c_str(), (int)kv.second) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok) {
        for (const auto &kv : floats_snap) {
            if (std::fprintf(fp, "F\t%s\t%.9g\n", escape_pref_field(kv.first).c_str(), (double)kv.second) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok) {
        for (const auto &kv : strings_snap) {
            if (std::fprintf(fp, "S\t%s\t%s\n",
                             escape_pref_field(kv.first).c_str(),
                             escape_pref_field(kv.second).c_str()) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok && (std::ferror(fp) || std::fflush(fp) != 0 || fsync(fileno(fp)) != 0)) {
        ok = false;
    }
    if (std::fclose(fp) != 0) {
        ok = false;
    }
    if (!ok || std::rename(tmp.c_str(), dst.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

void ensure_shared_prefs_loaded(M2RuntimeState &s, const std::string &prefs_key) {
    std::string key = prefs_key.empty() ? "playerprefs" : prefs_key;
    std::lock_guard<std::mutex> io_lock(s.prefs_io_mtx);
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        if (s.prefs_buckets[key].loaded_from_disk) return;
    }
    std::string src = prefs_file_path(s, key);
    if (src.empty()) {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        s.prefs_buckets[key].loaded_from_disk = true;
        return;
    }
    std::ifstream ifs(src, std::ios::binary);
    std::lock_guard<std::mutex> lock(s.prefs_mtx);
    M2SharedPrefsBucket &bucket = s.prefs_buckets[key];
    bucket.loaded_from_disk = true;
    if (!ifs.is_open()) return;
    std::string rec;
    while (std::getline(ifs, rec)) {
        if (!rec.empty() && rec.back() == '\r') rec.pop_back();
        size_t t1 = rec.find('\t');
        if (t1 == std::string::npos || t1 != 1) continue;
        size_t t2 = rec.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        char kind = rec[0];
        std::string k = unescape_pref_field(rec.substr(t1 + 1, t2 - (t1 + 1)));
        std::string val = unescape_pref_field(rec.substr(t2 + 1));
        if (kind == 'B') {
            bucket.bools[k] = (std::atoi(val.c_str()) != 0);
        } else if (kind == 'I') {
            bucket.ints[k] = (int32_t)std::strtol(val.c_str(), nullptr, 10);
        } else if (kind == 'F') {
            bucket.floats[k] = std::strtof(val.c_str(), nullptr);
        } else if (kind == 'S') {
            bucket.strings[k] = val;
        }
    }
}
} /* namespace */

M2RuntimeState &m2_runtime_state(void) {
    static M2RuntimeState s_state;
    return s_state;
}

void m2_runtime_reset_state(void) {
    M2RuntimeState &s = m2_runtime_state();
    s.package_name = "com.example.app";
    s.activity_class = "com/unity3d/player/UnityPlayerActivity";
    s.version_code = 1;
    s.version_name = "1.0";
    s.display_width = 480;
    s.display_height = 320;
    s.display_dpi = 160;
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

void m2_send_unity_message(jnivm::ENV *env, const char *go, const char *method, const char *arg) {
    if (!env) return;
    auto cl = env->GetClass("com/unity3d/player/UnityPlayer");
    auto m = m2_find_registered_native(
        cl, "nativeUnitySendMessage",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (!m) return;
    auto jgo = std::make_shared<jnivm::String>(go ? go : "");
    jgo->clazz = env->GetClass("java/lang/String");
    auto jmet = std::make_shared<jnivm::String>(method ? method : "");
    jmet->clazz = env->GetClass("java/lang/String");
    auto jarg = std::make_shared<jnivm::String>(arg ? arg : "");
    jarg->clazz = env->GetClass("java/lang/String");
    m->invoke(*env->GetJNIEnv(), cl.get(), jgo, jmet, jarg);
}

namespace {

template <typename T, typename... Args>
std::shared_ptr<T> make_jobj(jnivm::ENV *env, const char *cls_name, Args &&...args) {
    auto obj = std::make_shared<T>(std::forward<Args>(args)...);
    obj->clazz = env->GetClass(cls_name);
    return obj;
}

std::shared_ptr<jnivm::String> make_jstr(jnivm::ENV *env, const std::string &s) {
    auto js = std::make_shared<jnivm::String>(s);
    js->clazz = env->GetClass("java/lang/String");
    return js;
}

std::string str_or(const std::shared_ptr<jnivm::String> &s, const char *fallback = "") {
    return s ? std::string(*s) : std::string(fallback);
}

/* ---------------- C++ Proxy Java Hierarchy ---------------- */

struct JavaStackTraceElement : jnivm::Extends<jnivm::Object> {
    std::string decl_class, method_name, file_name;
    jint line_number = 0;
    JavaStackTraceElement() = default;
    JavaStackTraceElement(std::string c, std::string m, std::string f, jint l)
        : decl_class(std::move(c)), method_name(std::move(m)),
          file_name(std::move(f)), line_number(l) {}
};

struct JavaError : jnivm::Extends<jnivm::Throwable> {
    std::string msg;
};

struct JavaException : jnivm::Extends<jnivm::Throwable> {
    std::string msg;
};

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

struct JavaConstructor : jnivm::Extends<jnivm::Object> {};
struct JavaReflectField : jnivm::Extends<jnivm::Object> {};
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

struct JavaLong : jnivm::Extends<JavaNumber> {
    JavaLong() = default;
    explicit JavaLong(jlong v) { dval = (jdouble)v; }
};

struct JavaRunnable : jnivm::Extends<jnivm::Object> {
    void run() {}
};

struct JavaThread : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> tname;
    std::shared_ptr<jnivm::String> getName(jnivm::ENV *env) {
        return tname ? tname : make_jstr(env, "UnityMain");
    }
    std::shared_ptr<jnivm::Array<JavaStackTraceElement>> getStackTrace(jnivm::ENV *env) {
        auto arr = std::make_shared<jnivm::Array<JavaStackTraceElement>>(0);
        arr->clazz = env->GetClass("[Ljava/lang/StackTraceElement;");
        return arr;
    }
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

struct JavaLocale : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getLanguage(jnivm::ENV *env) { return make_jstr(env, "en"); }
    std::shared_ptr<jnivm::String> getCountry(jnivm::ENV *env) { return make_jstr(env, "US"); }
    std::shared_ptr<jnivm::String> toString(jnivm::ENV *env) { return make_jstr(env, "en_US"); }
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
        if (f == "android.hardware.touchscreen" || f == "android.hardware.gamepad") {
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

static const AxisRangeSpec k_gamepad_axis_ranges[] = {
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
    jint  pointer_ids[2] = {0, 1};
    jfloat x[2] = {0.0f, 0.0f};
    jfloat y[2] = {0.0f, 0.0f};
    jint  button_state = 0;
    jint  tool_type = 0;
    jlong event_time_ms = 0;
    jfloat axes[M2_INPUT_MAX_AXES] = {};

    jint   getAction() const { return action; }
    jint   getPointerCount() const { return pointer_count; }
    jint   getPointerId(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < 2) ? pointer_ids[idx] : 0;
    }
    jfloat getX(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < 2) ? x[idx] : x[0];
    }
    jfloat getY(jint idx) const {
        return (idx >= 0 && idx < pointer_count && idx < 2) ? y[idx] : y[0];
    }
    jfloat getAxisValue(jint axis) const {
        return (axis >= 0 && axis < M2_INPUT_MAX_AXES) ? axes[axis] : 0.0f;
    }
    jfloat getAxisValue2(jint axis, jint pointer_idx) const {
        if (axis == 0 && pointer_idx > 0 && pointer_idx < pointer_count && pointer_idx < 2) {
            return getX(pointer_idx);
        }
        if (axis == 1 && pointer_idx > 0 && pointer_idx < pointer_count && pointer_idx < 2) {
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
            dst->pointer_ids[0] = src->pointer_ids[0];
            dst->pointer_ids[1] = src->pointer_ids[1];
            dst->x[0] = src->x[0];
            dst->x[1] = src->x[1];
            dst->y[0] = src->y[0];
            dst->y[1] = src->y[1];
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

} /* namespace */

struct JavaUnityPlayerActivity : jnivm::Extends<JavaActivity> {
    std::shared_ptr<JavaUnityPlayer> mUnityPlayer;
};

struct JavaNativeActivity : jnivm::Extends<JavaActivity> {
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

namespace {

struct JavaNativeLoader : jnivm::Extends<jnivm::Object> {};
struct JavaReflectionHelper : jnivm::Extends<jnivm::Object> {};
struct JavaJNIBridge : jnivm::Extends<jnivm::Object> {};
struct JavaWWW : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::Array<jnivm::Object>> unused_guard;
    void start() {}
    void join() {}
    jboolean isAlive() const { return JNI_FALSE; }
};
struct JavaUnityWebRequest : jnivm::Extends<jnivm::Object> {
    void run() {}
};
struct JavaFMODAudioDevice : jnivm::Extends<jnivm::Object> {
    void start() {}
    void stop() {}
    void close() {}
    jboolean isRunning() const { return JNI_FALSE; }
    jint startAudioRecord(jint, jint, jint) { return 0; }
    void stopAudioRecord() {}
};

/* Global static field storage for Android constants */
static jint g_context_mode_private = 0;
static jint g_context_bind_auto_create = 1;
static std::shared_ptr<jnivm::String> g_ctx_window_svc;
static std::shared_ptr<jnivm::String> g_ctx_vibrator_svc;
static std::shared_ptr<jnivm::String> g_ctx_conn_svc;
static std::shared_ptr<jnivm::String> g_ctx_audio_svc;
static std::shared_ptr<jnivm::String> g_ctx_router_svc;
static std::shared_ptr<jnivm::String> g_ctx_tel_svc;
static std::shared_ptr<jnivm::String> g_ctx_disp_svc;

static jint g_pm_get_meta_data = 128;
static jint g_pm_permission_granted = 0;
static std::shared_ptr<jnivm::String> g_pm_feat_low_latency;

static jint g_am_stream_music = 3;
static jint g_am_focus_gain = 1;
static jint g_am_focus_granted = 1;
static std::shared_ptr<jnivm::String> g_am_prop_sample_rate;
static std::shared_ptr<jnivm::String> g_am_prop_frames;

static jint g_mr_route_live_video = 2;
static jint g_cm_type_mobile = 0;
static jint g_wmlp_keep_screen_on = 128;
static jint g_ai_orient_unspec = -1;
static jint g_ai_orient_landscape = 0;
static jint g_ai_orient_portrait = 1;
static jint g_ai_orient_sensor = 4;
static jint g_ai_orient_sensor_land = 6;
static jint g_ai_orient_sensor_port = 7;
static jint g_ai_orient_rev_land = 8;
static jint g_ai_orient_rev_port = 9;
static jint g_ai_orient_full_sensor = 10;

static jint g_ke_vol_up = 24;
static jint g_ke_vol_down = 25;
static jint g_ke_zoom_in = 168;
static jint g_ke_zoom_out = 169;

static jint g_build_sdk_int = 23;
static std::shared_ptr<jnivm::String> g_build_inc;
static std::shared_ptr<jnivm::String> g_build_rel;
static std::shared_ptr<jnivm::String> g_build_id;
static std::shared_ptr<jnivm::String> g_build_device;
static std::shared_ptr<jnivm::String> g_build_mfr;
static std::shared_ptr<jnivm::String> g_build_model;
static std::shared_ptr<jnivm::String> g_build_tags;
static std::shared_ptr<jnivm::String> g_build_hw;
static std::shared_ptr<jnivm::String> g_build_abi;
static std::shared_ptr<jnivm::String> g_env_media_mounted;
static std::shared_ptr<jnivm::String> g_set_android_id;
static std::shared_ptr<jnivm::String> g_set_screen_off;
static std::shared_ptr<jnivm::String> g_perm_read_phone;
static std::shared_ptr<jnivm::String> g_perm_vibrate;
static std::shared_ptr<jnivm::String> g_intent_action_view;
static std::shared_ptr<JavaActivity>  g_unity_current_activity;

void init_static_strings(jnivm::ENV *env) {
    const M2RuntimeState &s = m2_runtime_state();
    g_build_sdk_int     = (jint)s.build_sdk_int;
    g_ctx_window_svc    = make_jstr(env, "window");
    g_ctx_vibrator_svc  = make_jstr(env, "vibrator");
    g_ctx_conn_svc      = make_jstr(env, "connectivity");
    g_ctx_audio_svc     = make_jstr(env, "audio");
    g_ctx_router_svc    = make_jstr(env, "media_router");
    g_ctx_tel_svc       = make_jstr(env, "phone");
    g_ctx_disp_svc      = make_jstr(env, "display");
    g_pm_feat_low_latency = make_jstr(env, "android.hardware.audio.low_latency");
    g_am_prop_sample_rate = make_jstr(env, "android.media.property.OUTPUT_SAMPLE_RATE");
    g_am_prop_frames    = make_jstr(env, "android.media.property.OUTPUT_FRAMES_PER_BUFFER");
    g_build_inc         = make_jstr(env, s.build_incremental);
    g_build_rel         = make_jstr(env, s.build_release);
    g_build_id          = make_jstr(env, s.build_id);
    g_build_device      = make_jstr(env, s.device_name);
    g_build_mfr         = make_jstr(env, s.device_mfr);
    g_build_model       = make_jstr(env, s.device_model);
    g_build_tags        = make_jstr(env, "release-keys");
    g_build_hw          = make_jstr(env, s.device_hw);
    g_build_abi         = make_jstr(env, s.device_abi);
    g_env_media_mounted = make_jstr(env, "mounted");
    g_set_android_id    = make_jstr(env, "android_id");
    g_set_screen_off    = make_jstr(env, "screen_off_timeout");
    g_perm_read_phone   = make_jstr(env, "android.permission.READ_PHONE_STATE");
    g_perm_vibrate      = make_jstr(env, "android.permission.VIBRATE");
    g_intent_action_view= make_jstr(env, "android.intent.action.VIEW");
}

void reset_m2_class_globals(void) {
    g_ctx_window_svc.reset();
    g_ctx_vibrator_svc.reset();
    g_ctx_conn_svc.reset();
    g_ctx_audio_svc.reset();
    g_ctx_router_svc.reset();
    g_ctx_tel_svc.reset();
    g_ctx_disp_svc.reset();
    g_pm_feat_low_latency.reset();
    g_am_prop_sample_rate.reset();
    g_am_prop_frames.reset();
    g_build_inc.reset();
    g_build_rel.reset();
    g_build_id.reset();
    g_build_device.reset();
    g_build_mfr.reset();
    g_build_model.reset();
    g_build_tags.reset();
    g_build_hw.reset();
    g_build_abi.reset();
    g_env_media_mounted.reset();
    g_set_android_id.reset();
    g_set_screen_off.reset();
    g_perm_read_phone.reset();
    g_perm_vibrate.reset();
    g_intent_action_view.reset();
    g_unity_current_activity.reset();
}

void register_phase1_types(jnivm::ENV *env) {
    /* Base classes MUST precede derived classes in Extends registration order. */
    env->GetClass<JavaStackTraceElement>("java/lang/StackTraceElement");
    env->GetClass<JavaError>("java/lang/Error");
    env->GetClass<JavaException>("java/lang/Exception");
    env->GetClass<JavaClassLoader>("java/lang/ClassLoader");
    env->GetClass<JavaConstructor>("java/lang/reflect/Constructor");
    env->GetClass<JavaReflectField>("java/lang/reflect/Field");
    env->GetClass<JavaBoolean>("java/lang/Boolean");
    env->GetClass<JavaNumber>("java/lang/Number");
    env->GetClass<JavaInteger>("java/lang/Integer");
    env->GetClass<JavaFloat>("java/lang/Float");
    env->GetClass<JavaLong>("java/lang/Long");
    env->GetClass<JavaRunnable>("java/lang/Runnable");
    env->GetClass<JavaThread>("java/lang/Thread");
    env->GetClass<JavaFile>("java/io/File");
    env->GetClass<JavaLocale>("java/util/Locale");
    env->GetClass<JavaIterator>("java/util/Iterator");
    env->GetClass<JavaSet>("java/util/Set");
    env->GetClass<JavaList>("java/util/List");
    env->GetClass<JavaArrayList>("java/util/ArrayList");
    env->GetClass<JavaMapEntry>("java/util/Map$Entry");
    env->GetClass<JavaMap>("java/util/Map");
    env->GetClass<JavaHashMap>("java/util/HashMap");

    env->GetClass<JavaBundle>("android/os/Bundle");
    env->GetClass<JavaComponentName>("android/content/ComponentName");
    env->GetClass<JavaUri>("android/net/Uri");
    env->GetClass<JavaIntent>("android/content/Intent");
    env->GetClass<JavaContentResolver>("android/content/ContentResolver");
    env->GetClass<JavaSharedPreferencesEditor>("android/content/SharedPreferences$Editor");
    env->GetClass<JavaSharedPreferences>("android/content/SharedPreferences");
    env->GetClass<JavaPackageItemInfo>("android/content/pm/PackageItemInfo");
    env->GetClass<JavaApplicationInfo>("android/content/pm/ApplicationInfo");
    env->GetClass<JavaActivityInfo>("android/content/pm/ActivityInfo");
    env->GetClass<JavaResolveInfo>("android/content/pm/ResolveInfo");
    env->GetClass<JavaPackageInfo>("android/content/pm/PackageInfo");
    env->GetClass<JavaPackageManager>("android/content/pm/PackageManager");

    env->GetClass<JavaDisplayMetrics>("android/util/DisplayMetrics");
    env->GetClass<JavaDisplay>("android/view/Display");
    env->GetClass<JavaWindowManager>("android/view/WindowManager");
    env->GetClass<JavaWindowManagerLayoutParams>("android/view/WindowManager$LayoutParams");
    env->GetClass<JavaSurface>("android/view/Surface");
    env->GetClass<JavaView>("android/view/View");
    env->GetClass<JavaWindow>("android/view/Window");
    env->GetClass<JavaDisplayManager>("android/hardware/display/DisplayManager");
    env->GetClass<JavaAudioManager>("android/media/AudioManager");
    env->GetClass<JavaAudioSystem>("android/media/AudioSystem");
    env->GetClass<JavaMediaRouterRouteInfo>("android/media/MediaRouter$RouteInfo");
    env->GetClass<JavaMediaRouter>("android/media/MediaRouter");
    env->GetClass<JavaNetworkInfo>("android/net/NetworkInfo");
    env->GetClass<JavaConnectivityManager>("android/net/ConnectivityManager");
    env->GetClass<JavaTelephonyManager>("android/telephony/TelephonyManager");
    env->GetClass<JavaVibrator>("android/os/Vibrator");
    env->GetClass<JavaInputDeviceMotionRange>("android/view/InputDevice$MotionRange");
    env->GetClass<JavaInputDevice>("android/view/InputDevice");
    env->GetClass<JavaInputEvent>("android/view/InputEvent");
    env->GetClass<JavaKeyEvent>("android/view/KeyEvent");
    env->GetClass<JavaMotionEvent>("android/view/MotionEvent");
    env->GetClass<JavaKeyCharacterMap>("android/view/KeyCharacterMap");
    env->GetClass<JavaMimeTypeMap>("android/webkit/MimeTypeMap");

    env->GetClass<JavaServiceConnection>("android/content/ServiceConnection");
    env->GetClass<JavaLog>("android/util/Log");
    env->GetClass<JavaContext>("android/content/Context");
    env->GetClass<JavaActivity>("android/app/Activity");
    env->GetClass<JavaNativeActivity>("android/app/NativeActivity");
    env->GetClass<JavaApplicationErrorReport>("android/app/ApplicationErrorReport");
    env->GetClass<JavaUnityPlayer>("com/unity3d/player/UnityPlayer");
    env->GetClass<JavaUnityPlayerActivity>("com/unity3d/player/UnityPlayerActivity");

    env->GetClass<JavaNativeLoader>("com/unity3d/player/NativeLoader");
    env->GetClass<JavaReflectionHelper>("com/unity3d/player/ReflectionHelper");
    env->GetClass<JavaJNIBridge>("bitter/jnibridge/JNIBridge");
    env->GetClass<JavaWWW>("com/unity3d/player/WWW");
    env->GetClass<JavaUnityWebRequest>("com/unity3d/player/UnityWebRequest");
    env->GetClass<JavaFMODAudioDevice>("org/fmod/FMODAudioDevice");
}

void hook_java_lang_and_util(jnivm::ENV *env) {
    auto obj_cl = env->GetClass("java/lang/Object");
    obj_cl->Hook(env, "<init>", +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::Object> {
        return make_jobj<jnivm::Object>(e, "java/lang/Object");
    });
    obj_cl->HookInstanceFunction(env, "getClass", +[](jnivm::ENV *e, jnivm::Object *o) -> std::shared_ptr<jnivm::Class> {
        return o ? o->getClassInternal(e) : nullptr;
    });
    obj_cl->HookInstanceFunction(env, "hashCode", +[](jnivm::Object *o) -> jint {
        return (jint)(uintptr_t)o;
    });
    obj_cl->HookInstanceFunction(env, "equals", +[](jnivm::Object *a, std::shared_ptr<jnivm::Object> b) -> jboolean {
        return a == b.get() ? JNI_TRUE : JNI_FALSE;
    });
    obj_cl->HookInstanceFunction(env, "toString", +[](jnivm::ENV *e, jnivm::Object *o) -> std::shared_ptr<jnivm::String> {
        auto c = o ? o->getClassInternal(e) : nullptr;
        return make_jstr(e, c ? c->nativeprefix : "java/lang/Object");
    });

    auto cls_cl = env->GetClass("java/lang/Class");
    cls_cl->HookInstanceFunction(env, "getClassLoader", +[](jnivm::ENV *e) -> std::shared_ptr<JavaClassLoader> {
        return make_jobj<JavaClassLoader>(e, "java/lang/ClassLoader");
    });
    cls_cl->HookInstanceFunction(env, "getName", +[](jnivm::ENV *e, jnivm::Object *o) -> std::shared_ptr<jnivm::String> {
        auto *c = dynamic_cast<jnivm::Class *>(o);
        std::string s = c ? c->nativeprefix : "";
        for (char &ch : s) if (ch == '/') ch = '.';
        return make_jstr(e, s);
    });
    cls_cl->Hook(env, "forName", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> name) -> std::shared_ptr<jnivm::Class> {
        if (!name) return nullptr;
        std::string s = *name;
        for (char &ch : s) if (ch == '.') ch = '/';
        if (m2_is_denied_class_probe(s.c_str())) {
            m2_runtime_state().denied_probe_count.fetch_add(1);
            return nullptr;
        }
        return e->GetClass(s.c_str());
    });
    cls_cl->Hook(env, "forName", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> name) -> std::shared_ptr<jnivm::Object> {
        if (!name) return nullptr;
        std::string s = *name;
        for (char &ch : s) if (ch == '.') ch = '/';
        if (m2_is_denied_class_probe(s.c_str())) {
            m2_runtime_state().denied_probe_count.fetch_add(1);
            return nullptr;
        }
        return std::static_pointer_cast<jnivm::Object>(e->GetClass(s.c_str()));
    });

    auto loader_cl = env->GetClass("java/lang/ClassLoader");
    loader_cl->Hook(env, "findLibrary", &JavaClassLoader::findLibrary);
    loader_cl->Hook(env, "loadClass", &JavaClassLoader::loadClass);
    loader_cl->Hook(env, "getSystemClassLoader", +[](jnivm::ENV *e) -> std::shared_ptr<JavaClassLoader> {
        return make_jobj<JavaClassLoader>(e, "java/lang/ClassLoader");
    });

    auto str_cl = env->GetClass("java/lang/String");
    str_cl->Hook(env, "<init>", +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::String> {
        return make_jstr(e, "");
    });
    str_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Array<jbyte>> bytes,
                                     std::shared_ptr<jnivm::String>) -> std::shared_ptr<jnivm::String> {
        if (!bytes || bytes->getSize() <= 0 || !bytes->getArray()) return make_jstr(e, "");
        return make_jstr(e, std::string(reinterpret_cast<const char *>(bytes->getArray()),
                                        (size_t)bytes->getSize()));
    });
    str_cl->HookInstanceFunction(env, "getBytes", +[](jnivm::ENV *e, jnivm::String *s,
                                                      std::shared_ptr<jnivm::String>) -> std::shared_ptr<jnivm::Array<jbyte>> {
        if (!s) return std::make_shared<jnivm::Array<jbyte>>(0);
        auto arr = std::make_shared<jnivm::Array<jbyte>>((jsize)s->size());
        if (!s->empty()) std::memcpy(arr->getArray(), s->data(), s->size());
        arr->clazz = e->GetClass("[B");
        return arr;
    });
    str_cl->HookInstanceFunction(env, "length", +[](jnivm::String *s) -> jint {
        return s ? (jint)s->size() : 0;
    });
    str_cl->HookInstanceFunction(env, "toString", +[](jnivm::ENV *e, jnivm::String *s) -> std::shared_ptr<jnivm::String> {
        return make_jstr(e, s ? std::string(*s) : std::string(""));
    });
    str_cl->HookInstanceFunction(env, "equals", +[](jnivm::String *a, std::shared_ptr<jnivm::Object> b) -> jboolean {
        auto bs = std::dynamic_pointer_cast<jnivm::String>(b);
        return (a && bs && *a == *bs) ? JNI_TRUE : JNI_FALSE;
    });

    auto sys_cl = env->GetClass("java/lang/System");
    sys_cl->Hook(env, "identityHashCode", +[](std::shared_ptr<jnivm::Object> o) -> jint {
        return (jint)(uintptr_t)o.get();
    });
    sys_cl->Hook(env, "nanoTime", +[]() -> jlong {
        auto now = std::chrono::steady_clock::now().time_since_epoch();
        return (jlong)std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    });
    sys_cl->Hook(env, "currentTimeMillis", +[]() -> jlong {
        auto now = std::chrono::system_clock::now().time_since_epoch();
        return (jlong)std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    });
    sys_cl->Hook(env, "loadLibrary", +[](std::shared_ptr<jnivm::String>) {});
    sys_cl->Hook(env, "load", +[](std::shared_ptr<jnivm::String>) {});

    auto num_cl = env->GetClass("java/lang/Number");
    num_cl->Hook(env, "intValue", &JavaNumber::intValue);
    num_cl->Hook(env, "longValue", &JavaNumber::longValue);
    num_cl->Hook(env, "floatValue", &JavaNumber::floatValue);
    num_cl->Hook(env, "doubleValue", &JavaNumber::doubleValue);

    auto int_cl = env->GetClass("java/lang/Integer");
    int_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jint v) { return make_jobj<JavaInteger>(e, "java/lang/Integer", v); });
    int_cl->Hook(env, "parseInt", +[](std::shared_ptr<jnivm::String> s) -> jint {
        return s ? (jint)std::strtol(s->c_str(), nullptr, 10) : 0;
    });
    int_cl->Hook(env, "valueOf", +[](jnivm::ENV *e, jint v) { return make_jobj<JavaInteger>(e, "java/lang/Integer", v); });

    auto flt_cl = env->GetClass("java/lang/Float");
    flt_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jfloat v) { return make_jobj<JavaFloat>(e, "java/lang/Float", v); });
    flt_cl->Hook(env, "valueOf", +[](jnivm::ENV *e, jfloat v) { return make_jobj<JavaFloat>(e, "java/lang/Float", v); });

    auto bool_cl = env->GetClass("java/lang/Boolean");
    bool_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jboolean v) { return make_jobj<JavaBoolean>(e, "java/lang/Boolean", v); });
    bool_cl->Hook(env, "booleanValue", &JavaBoolean::booleanValue);
    bool_cl->Hook(env, "valueOf", +[](jnivm::ENV *e, jboolean v) { return make_jobj<JavaBoolean>(e, "java/lang/Boolean", v); });

    auto ste_cl = env->GetClass("java/lang/StackTraceElement");
    ste_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> c,
                                     std::shared_ptr<jnivm::String> m, std::shared_ptr<jnivm::String> f,
                                     jint l) -> std::shared_ptr<JavaStackTraceElement> {
        return make_jobj<JavaStackTraceElement>(e, "java/lang/StackTraceElement",
                                                str_or(c), str_or(m), str_or(f), l);
    });
    auto err_cl = env->GetClass("java/lang/Error");
    err_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> msg) -> std::shared_ptr<JavaError> {
        auto er = make_jobj<JavaError>(e, "java/lang/Error");
        if (msg) er->msg = *msg;
        return er;
    });
    auto th_cl = env->GetClass("java/lang/Throwable");
    th_cl->HookInstanceFunction(env, "setStackTrace", +[](std::shared_ptr<jnivm::Array<JavaStackTraceElement>>) {});
    th_cl->HookInstanceFunction(env, "getMessage", +[](jnivm::ENV *e, jnivm::Object *o) -> std::shared_ptr<jnivm::String> {
        if (auto *ee = dynamic_cast<JavaError *>(o)) return make_jstr(e, ee->msg);
        if (auto *ex = dynamic_cast<JavaException *>(o)) return make_jstr(e, ex->msg);
        return make_jstr(e, "");
    });
    th_cl->HookInstanceFunction(env, "toString", +[](jnivm::ENV *e, jnivm::Object *o) -> std::shared_ptr<jnivm::String> {
        auto c = o ? o->getClassInternal(e) : nullptr;
        std::string cls = c ? c->nativeprefix : "java/lang/Throwable";
        std::string msg;
        if (auto *ee = dynamic_cast<JavaError *>(o)) msg = ee->msg;
        else if (auto *ex = dynamic_cast<JavaException *>(o)) msg = ex->msg;
        return make_jstr(e, msg.empty() ? cls : (cls + ": " + msg));
    });

    auto thr_cl = env->GetClass("java/lang/Thread");
    thr_cl->Hook(env, "currentThread", +[](jnivm::ENV *e) { return make_jobj<JavaThread>(e, "java/lang/Thread"); });
    thr_cl->Hook(env, "getName", &JavaThread::getName);
    thr_cl->Hook(env, "getStackTrace", &JavaThread::getStackTrace);

    auto run_cl = env->GetClass("java/lang/Runnable");
    run_cl->Hook(env, "run", &JavaRunnable::run);

    auto file_cl = env->GetClass("java/io/File");
    file_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> p) -> std::shared_ptr<JavaFile> {
        return make_jobj<JavaFile>(e, "java/io/File", str_or(p));
    });
    file_cl->Hook(env, "getPath", &JavaFile::getPath);
    file_cl->Hook(env, "getAbsolutePath", &JavaFile::getAbsolutePath);
    file_cl->Hook(env, "getCanonicalPath", &JavaFile::getCanonicalPath);
    file_cl->Hook(env, "getParent", &JavaFile::getParent);
    file_cl->Hook(env, "toString", &JavaFile::toString);
    file_cl->Hook(env, "exists", &JavaFile::exists);
    file_cl->Hook(env, "isFile", &JavaFile::isFile);
    file_cl->Hook(env, "isDirectory", &JavaFile::isDirectory);
    file_cl->Hook(env, "mkdirs", &JavaFile::mkdirs);

    auto loc_cl = env->GetClass("java/util/Locale");
    loc_cl->Hook(env, "getDefault", +[](jnivm::ENV *e) { return make_jobj<JavaLocale>(e, "java/util/Locale"); });
    loc_cl->Hook(env, "getLanguage", &JavaLocale::getLanguage);
    loc_cl->Hook(env, "getCountry", &JavaLocale::getCountry);
    loc_cl->Hook(env, "toString", &JavaLocale::toString);

    auto it_cl = env->GetClass("java/util/Iterator");
    it_cl->Hook(env, "hasNext", &JavaIterator::hasNext);
    it_cl->Hook(env, "next", &JavaIterator::next);

    auto set_cl = env->GetClass("java/util/Set");
    set_cl->Hook(env, "size", &JavaSet::size);
    set_cl->Hook(env, "iterator", &JavaSet::iterator);

    auto list_cl = env->GetClass("java/util/List");
    list_cl->Hook(env, "size", &JavaList::size);
    list_cl->Hook(env, "add", &JavaList::add);
    list_cl->Hook(env, "get", &JavaList::get);
    list_cl->Hook(env, "iterator", &JavaList::iterator);

    auto al_cl = env->GetClass("java/util/ArrayList");
    al_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaArrayList>(e, "java/util/ArrayList"); });

    auto me_cl = env->GetClass("java/util/Map$Entry");
    me_cl->Hook(env, "getKey", &JavaMapEntry::getKey);
    me_cl->Hook(env, "getValue", &JavaMapEntry::getValue);

    auto map_cl = env->GetClass("java/util/Map");
    map_cl->Hook(env, "size", &JavaMap::size);
    map_cl->Hook(env, "containsKey", &JavaMap::containsKey);
    map_cl->Hook(env, "get", &JavaMap::get);
    map_cl->Hook(env, "put", &JavaMap::put);
    map_cl->Hook(env, "entrySet", &JavaMap::entrySet);

    auto hmap_cl = env->GetClass("java/util/HashMap");
    hmap_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaHashMap>(e, "java/util/HashMap"); });
    hmap_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jint) { return make_jobj<JavaHashMap>(e, "java/util/HashMap"); });
}

void hook_android_framework(jnivm::ENV *env) {
    auto bnd_cl = env->GetClass("android/os/Bundle");
    bnd_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaBundle>(e, "android/os/Bundle"); });
    bnd_cl->Hook(env, "containsKey", &JavaBundle::containsKey);
    bnd_cl->Hook(env, "getBoolean", &JavaBundle::getBoolean);
    bnd_cl->Hook(env, "getBoolean", &JavaBundle::getBoolean2);
    bnd_cl->Hook(env, "getInt", &JavaBundle::getInt);
    bnd_cl->Hook(env, "getInt", &JavaBundle::getInt2);
    bnd_cl->Hook(env, "getFloat", &JavaBundle::getFloat);
    bnd_cl->Hook(env, "getFloat", &JavaBundle::getFloat2);
    bnd_cl->Hook(env, "getString", &JavaBundle::getString);
    bnd_cl->Hook(env, "get", &JavaBundle::get);
    bnd_cl->Hook(env, "putBoolean", &JavaBundle::putBoolean);
    bnd_cl->Hook(env, "putInt", &JavaBundle::putInt);
    bnd_cl->Hook(env, "putFloat", &JavaBundle::putFloat);
    bnd_cl->Hook(env, "putString", &JavaBundle::putString);

    auto bver_cl = env->GetClass("android/os/Build$VERSION");
    bver_cl->Hook(env, "SDK_INT", &g_build_sdk_int);
    bver_cl->Hook(env, "INCREMENTAL", &g_build_inc);
    bver_cl->Hook(env, "RELEASE", &g_build_rel);

    auto bld_cl = env->GetClass("android/os/Build");
    bld_cl->Hook(env, "ID", &g_build_id);
    bld_cl->Hook(env, "DEVICE", &g_build_device);
    bld_cl->Hook(env, "MANUFACTURER", &g_build_mfr);
    bld_cl->Hook(env, "MODEL", &g_build_model);
    bld_cl->Hook(env, "TAGS", &g_build_tags);
    bld_cl->Hook(env, "HARDWARE", &g_build_hw);
    bld_cl->Hook(env, "CPU_ABI", &g_build_abi);

    auto env_cl = env->GetClass("android/os/Environment");
    env_cl->Hook(env, "MEDIA_MOUNTED", &g_env_media_mounted);
    env_cl->Hook(env, "getExternalStorageState", +[](jnivm::ENV *e) { return make_jstr(e, "mounted"); });
    env_cl->Hook(env, "getExternalStorageDirectory", +[](jnivm::ENV *e) {
        return make_jobj<JavaFile>(e, "java/io/File", "/sdcard");
    });
    env_cl->Hook(env, "getDataDirectory", +[](jnivm::ENV *e) {
        return make_jobj<JavaFile>(e, "java/io/File", m2_runtime_state().data_dir);
    });

    auto vib_cl = env->GetClass("android/os/Vibrator");
    vib_cl->Hook(env, "hasVibrator", &JavaVibrator::hasVibrator);
    vib_cl->Hook(env, "vibrate", &JavaVibrator::vibrate1);
    vib_cl->Hook(env, "cancel", &JavaVibrator::cancel);

    auto ss_cl = env->GetClass("android/provider/Settings$Secure");
    ss_cl->Hook(env, "ANDROID_ID", &g_set_android_id);
    ss_cl->Hook(env, "getString", +[](jnivm::ENV *e, std::shared_ptr<JavaContentResolver>,
                                       std::shared_ptr<jnivm::String> name) -> std::shared_ptr<jnivm::String> {
        if (name && *name == "android_id") return make_jstr(e, "0000000000000000");
        return make_jstr(e, "");
    });

    auto ssys_cl = env->GetClass("android/provider/Settings$System");
    ssys_cl->Hook(env, "SCREEN_OFF_TIMEOUT", &g_set_screen_off);
    ssys_cl->Hook(env, "getInt", +[](std::shared_ptr<JavaContentResolver>,
                                      std::shared_ptr<jnivm::String>, jint def) -> jint {
        return def;
    });

    auto p_cl = env->GetClass("android/Manifest$permission");
    p_cl->Hook(env, "READ_PHONE_STATE", &g_perm_read_phone);
    p_cl->Hook(env, "VIBRATE", &g_perm_vibrate);

    auto uri_cl = env->GetClass("android/net/Uri");
    uri_cl->Hook(env, "encode", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) -> std::shared_ptr<jnivm::String> {
        if (!s) return nullptr;
        static const char hex[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(s->size());
        for (unsigned char c : *s) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '!' ||
                c == '.' || c == '~' || c == '\'' || c == '(' || c == ')' || c == '*') {
                out.push_back((char)c);
            } else {
                out.push_back('%');
                out.push_back(hex[(c >> 4) & 0xFu]);
                out.push_back(hex[c & 0xFu]);
            }
        }
        return make_jstr(e, out);
    });
    uri_cl->Hook(env, "decode", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) -> std::shared_ptr<jnivm::String> {
        if (!s) return nullptr;
        std::string out;
        out.reserve(s->size());
        for (size_t i = 0; i < s->size(); i++) {
            char c = (*s)[i];
            if (c == '%' && i + 2 < s->size()) {
                char hexbuf[3] = {(*s)[i + 1], (*s)[i + 2], 0};
                char *endp = nullptr;
                long v = std::strtol(hexbuf, &endp, 16);
                if (endp == hexbuf + 2) {
                    out.push_back((char)v);
                    i += 2;
                    continue;
                }
            }
            out.push_back(c);
        }
        return make_jstr(e, out);
    });
    uri_cl->Hook(env, "parse", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String> s) {
        return make_jobj<JavaUri>(e, "android/net/Uri", str_or(s));
    });
    uri_cl->Hook(env, "fromFile", +[](jnivm::ENV *e, std::shared_ptr<JavaFile> f) {
        return make_jobj<JavaUri>(e, "android/net/Uri", "file://" + (f ? f->path : ""));
    });
    uri_cl->Hook(env, "isRelative", &JavaUri::isRelative);
    uri_cl->Hook(env, "toString", &JavaUri::toString);

    auto int_cl = env->GetClass("android/content/Intent");
    int_cl->Hook(env, "ACTION_VIEW", &g_intent_action_view);
    int_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaIntent>(e, "android/content/Intent"); });
    int_cl->Hook(env, "<init>", +[](jnivm::ENV *e, std::shared_ptr<jnivm::String>) { return make_jobj<JavaIntent>(e, "android/content/Intent"); });
    int_cl->Hook(env, "getExtras", &JavaIntent::getExtras);
    int_cl->Hook(env, "setPackage", &JavaIntent::setPackage);
    int_cl->Hook(env, "setData", &JavaIntent::setData);
    int_cl->Hook(env, "setDataAndType", &JavaIntent::setDataAndType);

    auto cn_cl = env->GetClass("android/content/ComponentName");
    cn_cl->Hook(env, "getPackageName", &JavaComponentName::getPackageName);
    cn_cl->Hook(env, "getClassName", &JavaComponentName::getClassName);

    auto spe_cl = env->GetClass("android/content/SharedPreferences$Editor");
    spe_cl->Hook(env, "remove", &JavaSharedPreferencesEditor::remove);
    spe_cl->Hook(env, "putBoolean", &JavaSharedPreferencesEditor::putBoolean);
    spe_cl->Hook(env, "putInt", &JavaSharedPreferencesEditor::putInt);
    spe_cl->Hook(env, "putFloat", &JavaSharedPreferencesEditor::putFloat);
    spe_cl->Hook(env, "putString", &JavaSharedPreferencesEditor::putString);
    spe_cl->Hook(env, "clear", &JavaSharedPreferencesEditor::clear);
    spe_cl->Hook(env, "apply", &JavaSharedPreferencesEditor::apply);
    spe_cl->Hook(env, "commit", &JavaSharedPreferencesEditor::commit);

    auto sp_cl = env->GetClass("android/content/SharedPreferences");
    sp_cl->Hook(env, "contains", &JavaSharedPreferences::contains);
    sp_cl->Hook(env, "getBoolean", &JavaSharedPreferences::getBoolean);
    sp_cl->Hook(env, "getInt", &JavaSharedPreferences::getInt);
    sp_cl->Hook(env, "getFloat", &JavaSharedPreferences::getFloat);
    sp_cl->Hook(env, "getString", &JavaSharedPreferences::getString);
    sp_cl->Hook(env, "getAll", &JavaSharedPreferences::getAll);
    sp_cl->Hook(env, "edit", &JavaSharedPreferences::edit);

    auto pii_cl = env->GetClass("android/content/pm/PackageItemInfo");
    pii_cl->Hook(env, "metaData", &JavaPackageItemInfo::metaData);

    auto ai_cl = env->GetClass("android/content/pm/ApplicationInfo");
    ai_cl->Hook(env, "nativeLibraryDir", &JavaApplicationInfo::nativeLibraryDir);
    ai_cl->Hook(env, "sourceDir", &JavaApplicationInfo::sourceDir);
    ai_cl->Hook(env, "publicSourceDir", &JavaApplicationInfo::publicSourceDir);
    ai_cl->Hook(env, "dataDir", &JavaApplicationInfo::dataDir);

    auto acti_cl = env->GetClass("android/content/pm/ActivityInfo");
    acti_cl->Hook(env, "SCREEN_ORIENTATION_UNSPECIFIED", &g_ai_orient_unspec);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_LANDSCAPE", &g_ai_orient_landscape);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_PORTRAIT", &g_ai_orient_portrait);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR", &g_ai_orient_sensor);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR_LANDSCAPE", &g_ai_orient_sensor_land);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_SENSOR_PORTRAIT", &g_ai_orient_sensor_port);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_REVERSE_LANDSCAPE", &g_ai_orient_rev_land);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_REVERSE_PORTRAIT", &g_ai_orient_rev_port);
    acti_cl->Hook(env, "SCREEN_ORIENTATION_FULL_SENSOR", &g_ai_orient_full_sensor);
    acti_cl->Hook(env, "screenOrientation", &JavaActivityInfo::screenOrientation);

    auto ri_cl = env->GetClass("android/content/pm/ResolveInfo");
    ri_cl->Hook(env, "activityInfo", &JavaResolveInfo::activityInfo);

    auto pi_cl = env->GetClass("android/content/pm/PackageInfo");
    pi_cl->Hook(env, "packageName", &JavaPackageInfo::packageName);
    pi_cl->Hook(env, "versionCode", &JavaPackageInfo::versionCode);
    pi_cl->Hook(env, "versionName", &JavaPackageInfo::versionName);
    pi_cl->Hook(env, "applicationInfo", &JavaPackageInfo::applicationInfo);

    auto pm_cl = env->GetClass("android/content/pm/PackageManager");
    pm_cl->Hook(env, "GET_META_DATA", &g_pm_get_meta_data);
    pm_cl->Hook(env, "PERMISSION_GRANTED", &g_pm_permission_granted);
    pm_cl->Hook(env, "FEATURE_AUDIO_LOW_LATENCY", &g_pm_feat_low_latency);
    pm_cl->Hook(env, "getApplicationInfo", &JavaPackageManager::getApplicationInfo);
    pm_cl->Hook(env, "getPackageInfo", &JavaPackageManager::getPackageInfo);
    pm_cl->Hook(env, "getActivityInfo", &JavaPackageManager::getActivityInfo);
    pm_cl->Hook(env, "getInstallerPackageName", &JavaPackageManager::getInstallerPackageName);
    pm_cl->Hook(env, "hasSystemFeature", &JavaPackageManager::hasSystemFeature);
    pm_cl->Hook(env, "resolveActivity", &JavaPackageManager::resolveActivity);
    pm_cl->Hook(env, "checkPermission", &JavaPackageManager::checkPermission);

    auto dm_cl = env->GetClass("android/util/DisplayMetrics");
    dm_cl->Hook(env, "<init>", +[](jnivm::ENV *e) {
        auto dm = make_jobj<JavaDisplayMetrics>(e, "android/util/DisplayMetrics");
        JavaDisplay{}.fillMetrics(dm);
        return dm;
    });
    dm_cl->Hook(env, "widthPixels", &JavaDisplayMetrics::widthPixels);
    dm_cl->Hook(env, "heightPixels", &JavaDisplayMetrics::heightPixels);
    dm_cl->Hook(env, "density", &JavaDisplayMetrics::density);
    dm_cl->Hook(env, "densityDpi", &JavaDisplayMetrics::densityDpi);
    dm_cl->Hook(env, "scaledDensity", &JavaDisplayMetrics::scaledDensity);
    dm_cl->Hook(env, "xdpi", &JavaDisplayMetrics::xdpi);
    dm_cl->Hook(env, "ydpi", &JavaDisplayMetrics::ydpi);

    auto d_cl = env->GetClass("android/view/Display");
    d_cl->Hook(env, "getDisplayId", &JavaDisplay::getDisplayId);
    d_cl->Hook(env, "getWidth", &JavaDisplay::getWidth);
    d_cl->Hook(env, "getHeight", &JavaDisplay::getHeight);
    d_cl->Hook(env, "getRawWidth", &JavaDisplay::getRawWidth);
    d_cl->Hook(env, "getRawHeight", &JavaDisplay::getRawHeight);
    d_cl->Hook(env, "getRotation", &JavaDisplay::getRotation);
    d_cl->Hook(env, "getRefreshRate", &JavaDisplay::getRefreshRate);
    d_cl->Hook(env, "getMetrics", &JavaDisplay::fillMetrics);
    d_cl->Hook(env, "getRealMetrics", &JavaDisplay::fillMetrics);

    auto wm_cl = env->GetClass("android/view/WindowManager");
    wm_cl->Hook(env, "getDefaultDisplay", &JavaWindowManager::getDefaultDisplay);

    auto wlp_cl = env->GetClass("android/view/WindowManager$LayoutParams");
    wlp_cl->Hook(env, "FLAG_KEEP_SCREEN_ON", &g_wmlp_keep_screen_on);
    wlp_cl->Hook(env, "screenBrightness", &JavaWindowManagerLayoutParams::screenBrightness);

    auto win_cl = env->GetClass("android/view/Window");
    win_cl->Hook(env, "setFlags", &JavaWindow::setFlags);
    win_cl->Hook(env, "setFormat", &JavaWindow::setFormat);
    win_cl->Hook(env, "getDecorView", &JavaWindow::getDecorView);
    win_cl->Hook(env, "getAttributes", &JavaWindow::getAttributes);

    auto surf_cl = env->GetClass("android/view/Surface");
    surf_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaSurface>(e, "android/view/Surface"); });
    surf_cl->Hook(env, "isValid", &JavaSurface::isValid);
    surf_cl->Hook(env, "release", &JavaSurface::release);

    auto dispm_cl = env->GetClass("android/hardware/display/DisplayManager");
    dispm_cl->Hook(env, "getDisplay", &JavaDisplayManager::getDisplay);

    auto am_cl = env->GetClass("android/media/AudioManager");
    am_cl->Hook(env, "STREAM_MUSIC", &g_am_stream_music);
    am_cl->Hook(env, "AUDIOFOCUS_GAIN", &g_am_focus_gain);
    am_cl->Hook(env, "AUDIOFOCUS_REQUEST_GRANTED", &g_am_focus_granted);
    am_cl->Hook(env, "PROPERTY_OUTPUT_SAMPLE_RATE", &g_am_prop_sample_rate);
    am_cl->Hook(env, "PROPERTY_OUTPUT_FRAMES_PER_BUFFER", &g_am_prop_frames);
    am_cl->Hook(env, "getProperty", &JavaAudioManager::getProperty);
    am_cl->Hook(env, "requestAudioFocus", &JavaAudioManager::requestAudioFocus);
    am_cl->Hook(env, "abandonAudioFocus", &JavaAudioManager::abandonAudioFocus);
    am_cl->Hook(env, "isBluetoothA2dpOn", &JavaAudioManager::isBluetoothA2dpOn);
    am_cl->Hook(env, "getStreamVolume", &JavaAudioManager::getStreamVolume);
    am_cl->Hook(env, "getStreamMaxVolume", &JavaAudioManager::getStreamMaxVolume);
    am_cl->Hook(env, "isMusicActive", &JavaAudioManager::isMusicActive);

    auto asys_cl = env->GetClass("android/media/AudioSystem");
    asys_cl->Hook(env, "getPrimaryOutputSamplingRate", +[]() -> jint { return 44100; });
    asys_cl->Hook(env, "getPrimaryOutputFrameCount", +[]() -> jint { return 512; });

    auto mr_cl = env->GetClass("android/media/MediaRouter");
    mr_cl->Hook(env, "ROUTE_TYPE_LIVE_VIDEO", &g_mr_route_live_video);
    mr_cl->Hook(env, "getSelectedRoute", &JavaMediaRouter::getSelectedRoute);
    auto mrr_cl = env->GetClass("android/media/MediaRouter$RouteInfo");
    mrr_cl->Hook(env, "getPresentationDisplay", &JavaMediaRouterRouteInfo::getPresentationDisplay);

    auto cm_cl = env->GetClass("android/net/ConnectivityManager");
    cm_cl->Hook(env, "TYPE_MOBILE", &g_cm_type_mobile);
    cm_cl->Hook(env, "getActiveNetworkInfo", &JavaConnectivityManager::getActiveNetworkInfo);
    auto ni_cl = env->GetClass("android/net/NetworkInfo");
    ni_cl->Hook(env, "getType", &JavaNetworkInfo::getType);
    ni_cl->Hook(env, "isConnected", &JavaNetworkInfo::isConnected);

    auto tm_cl = env->GetClass("android/telephony/TelephonyManager");
    tm_cl->Hook(env, "getDeviceId", &JavaTelephonyManager::getDeviceId);
    tm_cl->Hook(env, "getNetworkCountryIso", &JavaTelephonyManager::getNetworkCountryIso);

    auto mrng_cl = env->GetClass("android/view/InputDevice$MotionRange");
    mrng_cl->Hook(env, "getSource", &JavaInputDeviceMotionRange::getSource);
    mrng_cl->Hook(env, "getAxis", &JavaInputDeviceMotionRange::getAxis);
    mrng_cl->Hook(env, "getRange", &JavaInputDeviceMotionRange::getRange);
    mrng_cl->Hook(env, "getMin", &JavaInputDeviceMotionRange::getMin);
    mrng_cl->Hook(env, "getMax", &JavaInputDeviceMotionRange::getMax);
    mrng_cl->Hook(env, "getFlat", &JavaInputDeviceMotionRange::getFlat);
    mrng_cl->Hook(env, "getFuzz", &JavaInputDeviceMotionRange::getFuzz);
    mrng_cl->Hook(env, "getResolution", &JavaInputDeviceMotionRange::getResolution);

    auto id_cl = env->GetClass("android/view/InputDevice");
    id_cl->Hook(env, "getDeviceIds", +[](jnivm::ENV *e) -> std::shared_ptr<jnivm::Array<jint>> {
        M2RuntimeState &s = m2_runtime_state();
        int has_pad = (s.is_gamepad_present && s.is_gamepad_present()) ? 1 : 0;
        auto arr = std::make_shared<jnivm::Array<jint>>(has_pad);
        if (has_pad && arr->getArray()) {
            ((jint *)arr->getArray())[0] = 1;
        }
        arr->clazz = e->GetClass("[I");
        return arr;
    });
    id_cl->Hook(env, "getDevice", +[](jnivm::ENV *e, jint dev_id) -> std::shared_ptr<JavaInputDevice> {
        M2RuntimeState &s = m2_runtime_state();
        if (dev_id != 1 || !s.is_gamepad_present || !s.is_gamepad_present()) {
            return nullptr;
        }
        auto dev = make_jobj<JavaInputDevice>(e, "android/view/InputDevice");
        dev->device_id = dev_id;
        if (s.get_gamepad_name) {
            const char *gn = s.get_gamepad_name(dev_id);
            if (gn && *gn) dev->dev_name = gn;
        }
        return dev;
    });
    id_cl->Hook(env, "getId", &JavaInputDevice::getId);
    id_cl->Hook(env, "getName", &JavaInputDevice::getName);
    id_cl->Hook(env, "getDescriptor", &JavaInputDevice::getDescriptor);
    id_cl->Hook(env, "getSources", &JavaInputDevice::getSources);
    id_cl->Hook(env, "getMotionRange", &JavaInputDevice::getMotionRange);
    id_cl->Hook(env, "getMotionRanges", &JavaInputDevice::getMotionRanges);

    auto ie_cl = env->GetClass("android/view/InputEvent");
    ie_cl->Hook(env, "getDeviceId", &JavaInputEvent::getDeviceId);
    ie_cl->Hook(env, "getSource", &JavaInputEvent::getSource);

    auto ke_cl = env->GetClass("android/view/KeyEvent");
    ke_cl->Hook(env, "KEYCODE_VOLUME_UP", &g_ke_vol_up);
    ke_cl->Hook(env, "KEYCODE_VOLUME_DOWN", &g_ke_vol_down);
    ke_cl->Hook(env, "KEYCODE_ZOOM_IN", &g_ke_zoom_in);
    ke_cl->Hook(env, "KEYCODE_ZOOM_OUT", &g_ke_zoom_out);
    ke_cl->Hook(env, "getAction", &JavaKeyEvent::getAction);
    ke_cl->Hook(env, "getKeyCode", &JavaKeyEvent::getKeyCode);
    ke_cl->Hook(env, "getMetaState", &JavaKeyEvent::getMetaState);
    ke_cl->Hook(env, "getRepeatCount", &JavaKeyEvent::getRepeatCount);
    ke_cl->Hook(env, "getCharacters", &JavaKeyEvent::getCharacters);

    auto me_cl = env->GetClass("android/view/MotionEvent");
    me_cl->Hook(env, "obtain", &JavaMotionEvent::obtainFrom);
    me_cl->Hook(env, "recycle", &JavaMotionEvent::recycle);
    me_cl->Hook(env, "getAction", &JavaMotionEvent::getAction);
    me_cl->Hook(env, "getPointerCount", &JavaMotionEvent::getPointerCount);
    me_cl->Hook(env, "getPointerId", &JavaMotionEvent::getPointerId);
    me_cl->Hook(env, "getX", &JavaMotionEvent::getX);
    me_cl->Hook(env, "getY", &JavaMotionEvent::getY);
    me_cl->Hook(env, "getAxisValue", &JavaMotionEvent::getAxisValue);
    me_cl->Hook(env, "getAxisValue", &JavaMotionEvent::getAxisValue2);
    me_cl->Hook(env, "getToolType", &JavaMotionEvent::getToolType);
    me_cl->Hook(env, "getButtonState", &JavaMotionEvent::getButtonState);
    me_cl->Hook(env, "getHistorySize", &JavaMotionEvent::getHistorySize);
    me_cl->Hook(env, "getEventTime", &JavaMotionEvent::getEventTime);
    me_cl->Hook(env, "getHistoricalEventTime", &JavaMotionEvent::getHistoricalEventTime);
    me_cl->Hook(env, "getHistoricalX", &JavaMotionEvent::getHistoricalX);
    me_cl->Hook(env, "getHistoricalY", &JavaMotionEvent::getHistoricalY);

    auto kcm_cl = env->GetClass("android/view/KeyCharacterMap");
    kcm_cl->Hook(env, "load", +[](jnivm::ENV *e, jint) {
        return make_jobj<JavaKeyCharacterMap>(e, "android/view/KeyCharacterMap");
    });
    kcm_cl->Hook(env, "get", &JavaKeyCharacterMap::get);

    auto mt_cl = env->GetClass("android/webkit/MimeTypeMap");
    mt_cl->Hook(env, "getSingleton", +[](jnivm::ENV *e) {
        return make_jobj<JavaMimeTypeMap>(e, "android/webkit/MimeTypeMap");
    });

    auto log_cl = env->GetClass("android/util/Log");
    log_cl->Hook(env, "getStackTraceString", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Throwable>) -> std::shared_ptr<jnivm::String> {
        return make_jstr(e, "");
    });
    log_cl->Hook(env, "v", &JavaLog::emit);
    log_cl->Hook(env, "d", &JavaLog::emit);
    log_cl->Hook(env, "i", &JavaLog::emit);
    log_cl->Hook(env, "w", &JavaLog::emit);
    log_cl->Hook(env, "e", &JavaLog::emit);

    auto ctx_cl = env->GetClass("android/content/Context");
    ctx_cl->Hook(env, "MODE_PRIVATE", &g_context_mode_private);
    ctx_cl->Hook(env, "BIND_AUTO_CREATE", &g_context_bind_auto_create);
    ctx_cl->Hook(env, "WINDOW_SERVICE", &g_ctx_window_svc);
    ctx_cl->Hook(env, "VIBRATOR_SERVICE", &g_ctx_vibrator_svc);
    ctx_cl->Hook(env, "CONNECTIVITY_SERVICE", &g_ctx_conn_svc);
    ctx_cl->Hook(env, "AUDIO_SERVICE", &g_ctx_audio_svc);
    ctx_cl->Hook(env, "MEDIA_ROUTER_SERVICE", &g_ctx_router_svc);
    ctx_cl->Hook(env, "TELEPHONY_SERVICE", &g_ctx_tel_svc);
    ctx_cl->Hook(env, "DISPLAY_SERVICE", &g_ctx_disp_svc);
    ctx_cl->Hook(env, "getPackageName", &JavaContext::getPackageName);
    ctx_cl->Hook(env, "getPackageCodePath", &JavaContext::getPackageCodePath);
    ctx_cl->Hook(env, "getPackageResourcePath", &JavaContext::getPackageResourcePath);
    ctx_cl->Hook(env, "getFilesDir", &JavaContext::getFilesDir);
    ctx_cl->Hook(env, "getCacheDir", &JavaContext::getCacheDir);
    ctx_cl->Hook(env, "getExternalFilesDir", &JavaContext::getExternalFilesDir);
    ctx_cl->Hook(env, "getExternalCacheDir", &JavaContext::getExternalCacheDir);
    ctx_cl->Hook(env, "getDir", &JavaContext::getDir);
    ctx_cl->Hook(env, "getPackageManager", &JavaContext::getPackageManager);
    ctx_cl->Hook(env, "getApplicationInfo", &JavaContext::getApplicationInfo);
    ctx_cl->Hook(env, "getContentResolver", &JavaContext::getContentResolver);
    ctx_cl->Hook(env, "getClassLoader", &JavaContext::getClassLoader);
    ctx_cl->Hook(env, "getApplicationContext", &JavaContext::getApplicationContext);
    ctx_cl->Hook(env, "getSharedPreferences", &JavaContext::getSharedPreferences);
    ctx_cl->Hook(env, "getSystemService", &JavaContext::getSystemService);
    ctx_cl->Hook(env, "checkCallingOrSelfPermission", &JavaContext::checkCallingOrSelfPermission);
    ctx_cl->Hook(env, "checkSelfPermission", &JavaContext::checkSelfPermission);
    ctx_cl->Hook(env, "checkPermission", &JavaContext::checkPermission);
    ctx_cl->Hook(env, "startActivity", &JavaContext::startActivity);
    ctx_cl->Hook(env, "bindService", &JavaContext::bindService);
    ctx_cl->Hook(env, "unbindService", &JavaContext::unbindService);

    auto act_cl = env->GetClass("android/app/Activity");
    act_cl->Hook(env, "getIntent", &JavaActivity::getIntent);
    act_cl->Hook(env, "getWindow", &JavaActivity::getWindow);
    act_cl->Hook(env, "getWindowManager", &JavaActivity::getWindowManager);
    act_cl->Hook(env, "getComponentName", &JavaActivity::getComponentName);
    act_cl->Hook(env, "getPreferences", &JavaActivity::getPreferences);
    act_cl->Hook(env, "setRequestedOrientation", &JavaActivity::setRequestedOrientation);
    act_cl->Hook(env, "getRequestedOrientation", &JavaActivity::getRequestedOrientation);
    act_cl->Hook(env, "runOnUiThread", &JavaActivity::runOnUiThread);
    act_cl->Hook(env, "isFinishing", &JavaActivity::isFinishing);
    act_cl->Hook(env, "finish", &JavaActivity::finish);

    auto aer_cl = env->GetClass("android/app/ApplicationErrorReport");
    aer_cl->Hook(env, "getErrorReportReceiver",
                 +[](std::shared_ptr<JavaContext>, std::shared_ptr<jnivm::String>, jint) -> std::shared_ptr<JavaComponentName> {
                     return nullptr;
                 });

    auto upa_cl = env->GetClass("com/unity3d/player/UnityPlayerActivity");
    upa_cl->Hook(env, "mUnityPlayer", &JavaUnityPlayerActivity::mUnityPlayer);
}

static std::shared_ptr<jnivm::Method> find_method_relaxed(jnivm::ENV *e,
                                                          const std::shared_ptr<jnivm::Class> &root,
                                                          const std::string &name,
                                                          const std::string &sig,
                                                          jboolean is_static) {
    if (!e || !root) return nullptr;
    const std::string obj_suffix = ")Ljava/lang/Object;";
    const bool allow_any_obj_ret =
        sig.size() >= obj_suffix.size() &&
        sig.compare(sig.size() - obj_suffix.size(), obj_suffix.size(), obj_suffix) == 0;
    const size_t rparen = sig.find(')');
    const std::string arg_prefix = (rparen != std::string::npos) ? sig.substr(0, rparen + 1) : "";

    std::vector<std::shared_ptr<jnivm::Class>> stack;
    std::vector<jnivm::Class *> visited;
    stack.push_back(root);
    while (!stack.empty()) {
        auto cur = stack.back();
        stack.pop_back();
        if (!cur) continue;
        bool seen = false;
        for (auto *v : visited) if (v == cur.get()) { seen = true; break; }
        if (seen) continue;
        visited.push_back(cur.get());

        {
            std::lock_guard<std::recursive_mutex> lock(cur->mtx);
            for (const auto &m : cur->methods) {
                if (m && m->nativehandle && m->name == name && m->_static == (bool)is_static &&
                    m->signature == sig) {
                    return m;
                }
            }
            if (allow_any_obj_ret && !arg_prefix.empty()) {
                for (const auto &m : cur->methods) {
                    if (m && m->nativehandle && m->name == name && m->_static == (bool)is_static &&
                        m->signature.size() > arg_prefix.size() &&
                        m->signature.compare(0, arg_prefix.size(), arg_prefix) == 0) {
                        char ret_c = m->signature[arg_prefix.size()];
                        if (ret_c == 'L' || ret_c == '[') {
                            return m;
                        }
                    }
                }
            }
        }
        if (cur->baseclasses) {
            for (const auto &b : cur->baseclasses(e)) {
                if (b) stack.push_back(b);
            }
        }
    }
    return nullptr;
}

static std::shared_ptr<jnivm::Field> find_field_relaxed(jnivm::ENV *e,
                                                        const std::shared_ptr<jnivm::Class> &root,
                                                        const std::string &name,
                                                        const std::string &sig,
                                                        jboolean is_static) {
    if (!e || !root) return nullptr;
    const bool allow_any_obj = (sig == "Ljava/lang/Object;");
    std::vector<std::shared_ptr<jnivm::Class>> stack;
    std::vector<jnivm::Class *> visited;
    stack.push_back(root);
    while (!stack.empty()) {
        auto cur = stack.back();
        stack.pop_back();
        if (!cur) continue;
        bool seen = false;
        for (auto *v : visited) if (v == cur.get()) { seen = true; break; }
        if (seen) continue;
        visited.push_back(cur.get());

        {
            std::lock_guard<std::recursive_mutex> lock(cur->mtx);
            for (const auto &f : cur->fields) {
                if (f && (f->getnativehandle || f->setnativehandle) &&
                    f->name == name && f->_static == (bool)is_static && f->type == sig) {
                    return f;
                }
            }
            if (allow_any_obj) {
                for (const auto &f : cur->fields) {
                    if (f && (f->getnativehandle || f->setnativehandle) &&
                        f->name == name && f->_static == (bool)is_static &&
                        !f->type.empty() && (f->type[0] == 'L' || f->type[0] == '[')) {
                        return f;
                    }
                }
            }
        }
        if (cur->baseclasses) {
            for (const auto &b : cur->baseclasses(e)) {
                if (b) stack.push_back(b);
            }
        }
    }
    return nullptr;
}

void hook_unity_core(jnivm::ENV *env) {
    auto up_cl = env->GetClass("com/unity3d/player/UnityPlayer");
    up_cl->Hook(env, "currentActivity", &g_unity_current_activity);
    up_cl->Hook(env, "getSettings", &JavaUnityPlayer::getSettings);
    up_cl->Hook(env, "getSplashMode", &JavaUnityPlayer::getSplashMode);
    up_cl->Hook(env, "getView", &JavaUnityPlayer::getView);
    up_cl->Hook(env, "executeGLThreadJobs", &JavaUnityPlayer::executeGLThreadJobs);
    up_cl->Hook(env, "displayChanged", &JavaUnityPlayer::displayChanged);
    up_cl->Hook(env, "installPresentationDisplay", &JavaUnityPlayer::installPresentationDisplay);
    up_cl->Hook(env, "disableLogger", &JavaUnityPlayer::disableLogger);
    up_cl->Hook(env, "loadLibrary", &JavaUnityPlayer::loadLibrary);
    up_cl->Hook(env, "kill", &JavaUnityPlayer::kill);
    up_cl->Hook(env, "isFinishing", &JavaUnityPlayer::isFinishing);
    up_cl->Hook(env, "setFullscreen", &JavaUnityPlayer::setFullscreen);
    up_cl->Hook(env, "startActivityIndicator", &JavaUnityPlayer::startActivityIndicator);
    up_cl->Hook(env, "stopActivityIndicator", &JavaUnityPlayer::stopActivityIndicator);
    up_cl->Hook(env, "showSoftInput", &JavaUnityPlayer::showSoftInput);
    up_cl->Hook(env, "setSoftInputStr", &JavaUnityPlayer::setSoftInputStr);
    up_cl->Hook(env, "hideSoftInput", &JavaUnityPlayer::hideSoftInput);
    up_cl->Hook(env, "showVideoPlayer", &JavaUnityPlayer::showVideoPlayer);
    up_cl->Hook(env, "hideVideoPlayer", &JavaUnityPlayer::hideVideoPlayer);
    up_cl->Hook(env, "initCamera", &JavaUnityPlayer::initCamera);
    up_cl->Hook(env, "getNumCameras", &JavaUnityPlayer::getNumCameras);
    up_cl->Hook(env, "closeCamera", &JavaUnityPlayer::closeCamera);
    up_cl->Hook(env, "isCameraFrontFacing", &JavaUnityPlayer::isCameraFrontFacing);
    up_cl->Hook(env, "getCameraOrientation", &JavaUnityPlayer::getCameraOrientation);
    up_cl->Hook(env, "addPhoneCallListener", &JavaUnityPlayer::addPhoneCallListener);
    up_cl->Hook(env, "Location_IsServiceEnabledByUser", &JavaUnityPlayer::Location_IsServiceEnabledByUser);
    up_cl->Hook(env, "Location_SetDesiredAccuracy", &JavaUnityPlayer::Location_SetDesiredAccuracy);
    up_cl->Hook(env, "Location_SetDistanceFilter", &JavaUnityPlayer::Location_SetDistanceFilter);
    up_cl->Hook(env, "Location_StartUpdatingLocation", &JavaUnityPlayer::Location_StartUpdatingLocation);
    up_cl->Hook(env, "Location_StopUpdatingLocation", &JavaUnityPlayer::Location_StopUpdatingLocation);

    auto rh_cl = env->GetClass("com/unity3d/player/ReflectionHelper");
    rh_cl->Hook(env, "getConstructorID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                            std::shared_ptr<jnivm::String> sig) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !sig) return nullptr;
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = je->GetMethodID(jc, "<init>", sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, JNI_FALSE);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    {
        std::lock_guard<std::recursive_mutex> lock(rh_cl->mtx);
        for (auto &m : rh_cl->methods) {
            if (m && m->name == "getConstructorID" &&
                m->signature == "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Method;") {
                m->signature = "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Constructor;";
            }
        }
    }
    rh_cl->Hook(env, "getMethodID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                       std::shared_ptr<jnivm::String> name,
                                       std::shared_ptr<jnivm::String> sig,
                                       jboolean is_static) -> std::shared_ptr<jnivm::Method> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_method_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jmethodID mid = is_static ? je->GetStaticMethodID(jc, name->c_str(), sig->c_str())
                                  : je->GetMethodID(jc, name->c_str(), sig->c_str());
        if (!mid) return nullptr;
        jobject ref = je->ToReflectedMethod(jc, mid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Method>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "getFieldID", +[](jnivm::ENV *e, std::shared_ptr<jnivm::Class> cl,
                                      std::shared_ptr<jnivm::String> name,
                                      std::shared_ptr<jnivm::String> sig,
                                      jboolean is_static) -> std::shared_ptr<jnivm::Field> {
        if (!cl || !name || !sig) return nullptr;
        if (auto found = find_field_relaxed(e, cl, *name, *sig, is_static)) {
            return found;
        }
        JNIEnv *je = e->GetJNIEnv();
        jclass jc = (jclass)cl.get();
        jfieldID fid = is_static ? je->GetStaticFieldID(jc, name->c_str(), sig->c_str())
                                 : je->GetFieldID(jc, name->c_str(), sig->c_str());
        if (!fid) return nullptr;
        jobject ref = je->ToReflectedField(jc, fid, is_static);
        return ref ? jnivm::JNITypes<std::shared_ptr<jnivm::Field>>::JNICast(e, ref) : nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Class>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    rh_cl->Hook(env, "newProxyInstance", +[](jint, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });

    auto jb_cl = env->GetClass("bitter/jnibridge/JNIBridge");
    jb_cl->Hook(env, "newInterfaceProxy", +[](jlong, std::shared_ptr<jnivm::Array<jnivm::Class>>) -> std::shared_ptr<jnivm::Object> {
        return nullptr;
    });
    jb_cl->Hook(env, "disableInterfaceProxy", +[](std::shared_ptr<jnivm::Object>) {});

    auto www_cl = env->GetClass("com/unity3d/player/WWW");
    www_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jint, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<jnivm::Array<jbyte>>,
                                     std::shared_ptr<JavaMap>) -> std::shared_ptr<JavaWWW> {
        return make_jobj<JavaWWW>(e, "com/unity3d/player/WWW");
    });
    www_cl->Hook(env, "start", &JavaWWW::start);
    www_cl->Hook(env, "join", &JavaWWW::join);
    www_cl->Hook(env, "isAlive", &JavaWWW::isAlive);

    auto uwr_cl = env->GetClass("com/unity3d/player/UnityWebRequest");
    uwr_cl->Hook(env, "<init>", +[](jnivm::ENV *e, jlong, std::shared_ptr<jnivm::String>,
                                     std::shared_ptr<JavaMap>,
                                     std::shared_ptr<jnivm::String>) -> std::shared_ptr<JavaUnityWebRequest> {
        return make_jobj<JavaUnityWebRequest>(e, "com/unity3d/player/UnityWebRequest");
    });
    uwr_cl->Hook(env, "run", &JavaUnityWebRequest::run);

    auto fmod_cl = env->GetClass("org/fmod/FMODAudioDevice");
    fmod_cl->Hook(env, "<init>", +[](jnivm::ENV *e) { return make_jobj<JavaFMODAudioDevice>(e, "org/fmod/FMODAudioDevice"); });
    fmod_cl->Hook(env, "start", &JavaFMODAudioDevice::start);
    fmod_cl->Hook(env, "stop", &JavaFMODAudioDevice::stop);
    fmod_cl->Hook(env, "close", &JavaFMODAudioDevice::close);
    fmod_cl->Hook(env, "isRunning", &JavaFMODAudioDevice::isRunning);
    fmod_cl->Hook(env, "startAudioRecord", &JavaFMODAudioDevice::startAudioRecord);
    fmod_cl->Hook(env, "stopAudioRecord", &JavaFMODAudioDevice::stopAudioRecord);
}

} /* namespace */

void m2_register_all_classes(jnivm::ENV *env) {
    if (!env) return;
    init_static_strings(env);
    register_phase1_types(env);
    hook_java_lang_and_util(env);
    hook_android_framework(env);
    hook_unity_core(env);

    /* Instantiate singleton Activity (+ UnityPlayer in Unity mode) */
    M2RuntimeState &s = m2_runtime_state();
    if (s.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY) {
        std::string act_cls = s.activity_class.empty()
                                  ? std::string("android/app/NativeActivity")
                                  : s.activity_class;
        auto act_obj = make_jobj<JavaNativeActivity>(env, act_cls.c_str());
        if (act_cls != "android/app/NativeActivity") {
            auto act_cl = env->GetClass(act_cls.c_str());
            if (!act_cl->baseclasses) {
                act_cl->baseclasses = [](jnivm::ENV *e) -> std::vector<std::shared_ptr<jnivm::Class>> {
                    return {e->GetClass("android/app/NativeActivity")};
                };
            }
            if (!act_cl->Instantiate) {
                act_cl->Instantiate = [](jnivm::ENV *) -> std::shared_ptr<jnivm::Object> {
                    return std::make_shared<JavaNativeActivity>();
                };
            }
        }
        s.native_activity = act_obj;
        s.activity.reset();
        s.unity_player.reset();
        g_unity_current_activity = act_obj;
        return;
    }

    std::string act_cls = s.activity_class.empty()
                              ? std::string("com/unity3d/player/UnityPlayerActivity")
                              : s.activity_class;
    auto act_obj = make_jobj<JavaUnityPlayerActivity>(env, act_cls.c_str());
    if (act_cls != "com/unity3d/player/UnityPlayerActivity") {
        auto act_cl = env->GetClass(act_cls.c_str());
        if (!act_cl->baseclasses) {
            act_cl->baseclasses = [](jnivm::ENV *e) -> std::vector<std::shared_ptr<jnivm::Class>> {
                return {e->GetClass("com/unity3d/player/UnityPlayerActivity")};
            };
        }
        if (!act_cl->Instantiate) {
            act_cl->Instantiate = [](jnivm::ENV *) -> std::shared_ptr<jnivm::Object> {
                return std::make_shared<JavaUnityPlayerActivity>();
            };
        }
    }
    s.activity = act_obj;
    s.native_activity.reset();
    s.unity_player = make_jobj<JavaUnityPlayer>(
        env, "com/unity3d/player/UnityPlayer");
    s.activity->mUnityPlayer = s.unity_player;
    g_unity_current_activity = s.activity;

    ensure_shared_prefs_loaded(s, "playerprefs");
    {
        std::lock_guard<std::mutex> lock(s.prefs_mtx);
        auto &b = s.prefs_buckets["playerprefs"];
        b.ints["Screenmanager%20Resolution%20Width"] = s.display_width;
        b.ints["Screenmanager%20Resolution%20Height"] = s.display_height;
        b.ints["Screenmanager%20Is%20Fullscreen%20mode"] = 0;
        b.ints["Screenmanager Resolution Width"] = s.display_width;
        b.ints["Screenmanager Resolution Height"] = s.display_height;
        b.ints["Screenmanager Is Fullscreen mode"] = 1;
    }
}

std::shared_ptr<jnivm::Object> m2_get_activity_obj(void) {
    M2RuntimeState &s = m2_runtime_state();
    if (s.native_activity) return s.native_activity;
    return std::static_pointer_cast<jnivm::Object>(s.activity);
}

jobject m2_get_activity_global_ref(JNIEnv *jenv) {
    if (!jenv) return nullptr;
    auto obj = m2_get_activity_obj();
    if (!obj) return nullptr;
    return jenv->NewGlobalRef(reinterpret_cast<jobject>(obj.get()));
}

std::shared_ptr<jnivm::Object> m2_get_unity_player_obj(void) {
    return m2_runtime_state().unity_player;
}

std::shared_ptr<jnivm::Object> m2_create_surface_obj(jnivm::ENV *env) {
    return env ? make_jobj<JavaSurface>(env, "android/view/Surface") : nullptr;
}

std::shared_ptr<jnivm::Object> m2_create_input_event_obj(jnivm::ENV *env, const m2_input_event_t &ev) {
    if (!env) return nullptr;
    if (ev.type == M2_INPUT_KEY) {
        auto ke = make_jobj<JavaKeyEvent>(env, "android/view/KeyEvent");
        ke->device_id = ev.device_id;
        ke->source = ev.source;
        ke->action = ev.action;
        ke->keycode = ev.keycode;
        ke->meta_state = ev.meta_state;
        ke->repeat_count = ev.repeat_count;
        return ke;
    }
    if (ev.type == M2_INPUT_MOTION) {
        auto me = make_jobj<JavaMotionEvent>(env, "android/view/MotionEvent");
        me->device_id = ev.device_id;
        me->source = ev.source;
        me->action = ev.action;
        int pc = ev.pointer_count;
        if (pc < 1) pc = 1;
        if (pc > 2) pc = 2;
        me->pointer_count = pc;
        me->pointer_ids[0] = ev.pointer_ids[0];
        me->pointer_ids[1] = ev.pointer_ids[1];
        me->x[0] = ev.x[0];
        me->x[1] = ev.x[1];
        me->y[0] = ev.y[0];
        me->y[1] = ev.y[1];
        me->button_state = ev.button_state;
        me->tool_type = ev.tool_type;
        me->event_time_ms = (jlong)ev.event_time_ms;
        std::memcpy(me->axes, ev.axes, sizeof(me->axes));
        return me;
    }
    return nullptr;
}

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

std::shared_ptr<jnivm::Object> talos_jni_get_unity_player(void) {
    return m2_get_unity_player_obj();
}
