/* talos_jni_runtime.cpp - Runtime JNI hook engine + --generate-config probe tracer.
 *
 * Installs config-driven ([jni.hooks]) stubs onto the libjnivm ENV via a
 * dynamic jnivm::MethodHandle, and collects probes of unimplemented JNI
 * members so `talos-loader --generate-config <out.ini>` can emit a starter
 * talos.ini. Never modifies third_party/libjnivm. */

#include "loader/talos_jni_runtime.hpp"
#include "loader/talos_config.h"

#include <jnivm.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <type_traits>
#include <vector>

namespace {

/* ------------------------------------------------------------------ */
/* return_spec parsing                                                 */
/* ------------------------------------------------------------------ */

enum class TalosSpecKind {
    kVoid,    /* "void"  -> no-op                     */
    kNull,    /* "null"  -> nullptr                   */
    kBool,    /* "true" / "false"                     */
    kInt,     /* integer literal (base 0, so 0x.. ok) */
    kFloat,   /* literal ending in 'f' e.g. "1.5f"    */
    kDouble,  /* floating literal e.g. "1.5"          */
    kString,  /* quoted literal e.g. "\"hello\""      */
    kLog,     /* "log"   -> log call, return default  */
    kArg,     /* "argN"  -> return the N-th parameter */
};

struct TalosReturnSpec {
    TalosSpecKind kind = TalosSpecKind::kLog;
    bool bool_value = false;
    long long int_value = 0;
    double real_value = 0.0;
    std::string string_value;
    int arg_index = 0; /* 1-based parameter index for kArg */
    std::string text; /* original spec, for logging */
};

std::string talos_trim(const std::string &in) {
    size_t b = in.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return std::string();
    size_t e = in.find_last_not_of(" \t\r\n");
    return in.substr(b, e - b + 1);
}

std::string talos_unquote(const std::string &in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            char n = in[++i];
            switch (n) {
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'r': out.push_back('\r'); break;
            default: out.push_back(n); break;
            }
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

TalosReturnSpec talos_parse_return_spec(const char *spec) {
    TalosReturnSpec r;
    r.text = spec ? spec : "";
    std::string s = talos_trim(r.text);
    if (s.empty() || s == "log") {
        r.kind = TalosSpecKind::kLog;
        return r;
    }
    if (s == "void") { r.kind = TalosSpecKind::kVoid; return r; }
    if (s == "null") { r.kind = TalosSpecKind::kNull; return r; }
    if (s == "true")  { r.kind = TalosSpecKind::kBool; r.bool_value = true;  return r; }
    if (s == "false") { r.kind = TalosSpecKind::kBool; r.bool_value = false; return r; }
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
        r.kind = TalosSpecKind::kString;
        r.string_value = talos_unquote(s.substr(1, s.size() - 2));
        return r;
    }
    if (s.size() > 3 && s.compare(0, 3, "arg") == 0) {
        bool digits = true;
        for (size_t i = 3; i < s.size(); ++i) {
            if (s[i] < '0' || s[i] > '9') { digits = false; break; }
        }
        if (digits) {
            r.kind = TalosSpecKind::kArg;
            errno = 0;
            long v = std::strtol(s.c_str() + 3, nullptr, 10);
            if (errno == ERANGE || v > (long)INT_MAX) v = INT_MAX;
            r.arg_index = (int)v;
            return r;
        }
    }
    if (s.back() == 'f' || s.back() == 'F') {
        r.kind = TalosSpecKind::kFloat;
        r.real_value = std::strtod(s.substr(0, s.size() - 1).c_str(), nullptr);
        return r;
    }
    if (s.find_first_of(".eE") != std::string::npos) {
        r.kind = TalosSpecKind::kDouble;
        r.real_value = std::strtod(s.c_str(), nullptr);
        return r;
    }
    r.kind = TalosSpecKind::kInt;
    r.int_value = std::strtoll(s.c_str(), nullptr, 0);
    return r;
}

/* JNI return type char: methods -> char after last ')', fields -> first char
 * of the type string. '[' (arrays) are normalized to 'L' (object). */
char talos_method_return_char(const std::string &sig) {
    size_t rp = sig.find_last_of(')');
    char c = 'V';
    if (rp != std::string::npos && rp + 1 < sig.size()) {
        c = sig[rp + 1];
    } else if (!sig.empty()) {
        c = sig[0];
    }
    return (c == '[') ? 'L' : c;
}

char talos_field_return_char(const std::string &type) {
    if (type.empty()) return 'V';
    return (type[0] == '[') ? 'L' : type[0];
}

/* Count declared parameters in a JNI method signature: "(...)ret" -> N.
 * Arrays ('['* then element) count as one parameter; objects are "L...;" */
int talos_count_method_params(const std::string &sig) {
    size_t lp = sig.find('(');
    size_t rp = (lp == std::string::npos) ? std::string::npos : sig.find(')', lp);
    if (lp == std::string::npos || rp == std::string::npos || rp <= lp) return 0;
    int count = 0;
    size_t i = lp + 1;
    while (i < rp) {
        while (i < rp && sig[i] == '[') ++i;
        if (i >= rp) break;
        if (sig[i] == 'L') {
            size_t semi = sig.find(';', i);
            if (semi == std::string::npos || semi >= rp) return count;
            i = semi + 1;
        } else {
            ++i;
        }
        ++count;
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* TalosDynamicMethodHandle                                            */
/* ------------------------------------------------------------------ */

/* A jnivm::MethodHandle whose every typed entry point returns the configured
 * constant (or logs and returns the type default). Field setters store the
 * written value so subsequent gets observe it (mutable field emulation). */
class TalosDynamicMethodHandle : public jnivm::MethodHandle {
public:
    TalosDynamicMethodHandle(std::string class_name, std::string member_name,
                             std::string signature, TalosReturnSpec spec)
        : class_name_(std::move(class_name)),
          member_name_(std::move(member_name)),
          signature_(std::move(signature)),
          spec_(std::move(spec)) {
        param_count_ = talos_count_method_params(signature_);
    }

    virtual ~TalosDynamicMethodHandle() = default;

    void LogInvocation(const char *op) const {
        std::printf("[JNI-HOOK] %s#%s%s %s => %s\n",
                    class_name_.c_str(), member_name_.c_str(), signature_.c_str(),
                    op, spec_.text.empty() ? "log" : spec_.text.c_str());
    }

    bool TryGetArg(const jvalue *values, jvalue &out) const {
        if (!values || spec_.arg_index < 1 || spec_.arg_index > param_count_) {
            std::fprintf(stderr,
                         "[JNI-HOOK] WARN: %s#%s%s = arg%d out of range (params=%d); returning default\n",
                         class_name_.c_str(), member_name_.c_str(), signature_.c_str(),
                         spec_.arg_index, param_count_);
            return false;
        }
        out = values[spec_.arg_index - 1];
        return true;
    }

    void StoreValue(const jvalue &v) {
        std::lock_guard<std::mutex> lock(store_mtx_);
        stored_ = v;
        has_stored_ = true;
    }

    template <class T>
    T GetStoredPrimitive() const {
        std::lock_guard<std::mutex> lock(store_mtx_);
        if constexpr (std::is_same<T, jboolean>::value) {
            return static_cast<T>(stored_.z ? 1 : 0);
        } else if constexpr (std::is_same<T, jbyte>::value) {
            return static_cast<T>(stored_.b);
        } else if constexpr (std::is_same<T, jchar>::value) {
            return static_cast<T>(stored_.c);
        } else if constexpr (std::is_same<T, jshort>::value) {
            return static_cast<T>(stored_.s);
        } else if constexpr (std::is_same<T, jint>::value) {
            return static_cast<T>(stored_.i);
        } else if constexpr (std::is_same<T, jlong>::value) {
            return static_cast<T>(stored_.j);
        } else if constexpr (std::is_same<T, jfloat>::value) {
            return static_cast<T>(stored_.f);
        } else if constexpr (std::is_same<T, jdouble>::value) {
            return static_cast<T>(stored_.d);
        } else {
            return static_cast<T>(stored_.j);
        }
    }

    jobject GetStoredObject() const {
        std::lock_guard<std::mutex> lock(store_mtx_);
        return stored_.l;
    }

    template <class T>
    T ComputeResult(jnivm::ENV *env, const jvalue *values, const char *op) {
        LogInvocation(op);
        if constexpr (std::is_same<T, void>::value) {
            (void)env;
            (void)values;
            return;
        } else if constexpr (std::is_same<T, jobject>::value) {
            if (spec_.kind == TalosSpecKind::kArg) {
                jvalue arg{};
                if (!TryGetArg(values, arg)) return nullptr;
                return arg.l;
            }
            if (has_stored_raw()) return GetStoredObject();
            if (spec_.kind == TalosSpecKind::kString) {
                JNIEnv *je = env ? env->GetJNIEnv() : nullptr;
                if (je) return je->NewStringUTF(spec_.string_value.c_str());
            }
            if (spec_.kind != TalosSpecKind::kNull && spec_.kind != TalosSpecKind::kLog &&
                spec_.kind != TalosSpecKind::kVoid && spec_.kind != TalosSpecKind::kString) {
                std::fprintf(stderr,
                             "[JNI-HOOK] WARN: %s#%s%s returns object but spec \"%s\" is not a string/null\n",
                             class_name_.c_str(), member_name_.c_str(), signature_.c_str(),
                             spec_.text.c_str());
            }
            return nullptr;
        } else {
            if (has_stored_raw()) return GetStoredPrimitive<T>();
            if (spec_.kind == TalosSpecKind::kArg) {
                jvalue arg{};
                if (!TryGetArg(values, arg)) return static_cast<T>(0);
                if constexpr (std::is_same<T, jboolean>::value) return static_cast<T>(arg.z);
                else if constexpr (std::is_same<T, jbyte>::value) return static_cast<T>(arg.b);
                else if constexpr (std::is_same<T, jchar>::value) return static_cast<T>(arg.c);
                else if constexpr (std::is_same<T, jshort>::value) return static_cast<T>(arg.s);
                else if constexpr (std::is_same<T, jint>::value) return static_cast<T>(arg.i);
                else if constexpr (std::is_same<T, jlong>::value) return static_cast<T>(arg.j);
                else if constexpr (std::is_same<T, jfloat>::value) return static_cast<T>(arg.f);
                else if constexpr (std::is_same<T, jdouble>::value) return static_cast<T>(arg.d);
                else return static_cast<T>(0);
            }
            switch (spec_.kind) {
            case TalosSpecKind::kBool:
                return static_cast<T>(spec_.bool_value ? 1 : 0);
            case TalosSpecKind::kInt:
                return static_cast<T>(spec_.int_value);
            case TalosSpecKind::kFloat:
            case TalosSpecKind::kDouble:
                return static_cast<T>(spec_.real_value);
            case TalosSpecKind::kString:
                std::fprintf(stderr,
                             "[JNI-HOOK] WARN: %s#%s%s returns primitive but spec is string \"%s\"\n",
                             class_name_.c_str(), member_name_.c_str(), signature_.c_str(),
                             spec_.string_value.c_str());
                return static_cast<T>(0);
            case TalosSpecKind::kVoid:
            case TalosSpecKind::kNull:
            case TalosSpecKind::kLog:
            default:
                return static_cast<T>(0);
            }
        }
    }

    template <class T>
    void HandleSet(jnivm::ENV *env, const jvalue *values, const char *op) {
        (void)env;
        LogInvocation(op);
        if (values) StoreValue(*values);
    }

    /* Per-type overrides. The trailing MethodHandleBase<T> parameter is the
     * dispatch tag libjnivm passes by value. */
#define TALOS_DECL_TYPED_OPS(T)                                                                       \
    T InstanceInvoke(jnivm::ENV *env, jobject obj, const jvalue *values,                              \
                     jnivm::impl::MethodHandleBase<T>) override {                                     \
        (void)obj;                                                                                    \
        return ComputeResult<T>(env, values, "InstanceInvoke");                                       \
    }                                                                                                 \
    T NonVirtualInstanceInvoke(jnivm::ENV *env, jobject obj, const jvalue *values,                    \
                               jnivm::impl::MethodHandleBase<T>) override {                           \
        (void)obj;                                                                                    \
        return ComputeResult<T>(env, values, "NonVirtualInstanceInvoke");                             \
    }                                                                                                 \
    T InstanceGet(jnivm::ENV *env, jobject obj, const jvalue *values,                                 \
                  jnivm::impl::MethodHandleBase<T>) override {                                        \
        (void)obj;                                                                                    \
        return ComputeResult<T>(env, values, "InstanceGet");                                          \
    }                                                                                                 \
    T NonVirtualInstanceGet(jnivm::ENV *env, jobject obj, const jvalue *values,                       \
                            jnivm::impl::MethodHandleBase<T>) override {                              \
        (void)obj;                                                                                    \
        return ComputeResult<T>(env, values, "NonVirtualInstanceGet");                                \
    }                                                                                                 \
    T StaticInvoke(jnivm::ENV *env, jnivm::Class *clazz, const jvalue *values,                        \
                   jnivm::impl::MethodHandleBase<T>) override {                                       \
        (void)clazz;                                                                                  \
        return ComputeResult<T>(env, values, "StaticInvoke");                                         \
    }                                                                                                 \
    T StaticGet(jnivm::ENV *env, jnivm::Class *clazz, const jvalue *values,                           \
                jnivm::impl::MethodHandleBase<T>) override {                                          \
        (void)clazz;                                                                                  \
        return ComputeResult<T>(env, values, "StaticGet");                                            \
    }                                                                                                 \
    void InstanceSet(jnivm::ENV *env, jobject obj, const jvalue *values,                              \
                     jnivm::impl::MethodHandleBase<T>) override {                                     \
        (void)obj;                                                                                    \
        HandleSet<T>(env, values, "InstanceSet");                                                     \
    }                                                                                                 \
    void StaticSet(jnivm::ENV *env, jnivm::Class *clazz, const jvalue *values,                        \
                   jnivm::impl::MethodHandleBase<T>) override {                                       \
        (void)clazz;                                                                                  \
        HandleSet<T>(env, values, "StaticSet");                                                       \
    }

    TALOS_DECL_TYPED_OPS(jobject)
    TALOS_DECL_TYPED_OPS(jboolean)
    TALOS_DECL_TYPED_OPS(jbyte)
    TALOS_DECL_TYPED_OPS(jchar)
    TALOS_DECL_TYPED_OPS(jshort)
    TALOS_DECL_TYPED_OPS(jint)
    TALOS_DECL_TYPED_OPS(jlong)
    TALOS_DECL_TYPED_OPS(jfloat)
    TALOS_DECL_TYPED_OPS(jdouble)
    TALOS_DECL_TYPED_OPS(void)

#undef TALOS_DECL_TYPED_OPS

private:
    bool has_stored_raw() const {
        std::lock_guard<std::mutex> lock(store_mtx_);
        return has_stored_;
    }

    std::string class_name_;
    std::string member_name_;
    std::string signature_;
    TalosReturnSpec spec_;
    int param_count_ = 0;
    mutable std::mutex store_mtx_;
    jvalue stored_ = {};
    bool has_stored_ = false;
};

/* ------------------------------------------------------------------ */
/* Probe trace collector state                                         */
/* ------------------------------------------------------------------ */

struct TalosProbe {
    talos_jni_hook_kind_t kind = TALOS_HOOK_METHOD;
    std::string class_name;
    std::string member_name;
    std::string signature;
};

std::mutex g_trace_mtx;
std::vector<TalosProbe> g_trace_probes;
std::set<std::string> g_trace_seen;
std::atomic<bool> g_trace_enabled{false};
std::string g_trace_output_path;
std::string g_trace_apk_path;
std::string g_trace_package;
std::string g_trace_activity;

void talos_ini_write_quoted(FILE *f, const char *key, const std::string &value) {
    std::fprintf(f, "%s = \"%s\"\n", key, value.c_str());
}

} /* namespace */

/* ------------------------------------------------------------------ */
/* Hook registration                                                   */
/* ------------------------------------------------------------------ */

int talos_jni_runtime_register_hooks(void *jnivm_env, const talos_jni_hook_entry_t *hooks, size_t count) {
    auto *env = static_cast<jnivm::ENV *>(jnivm_env);
    if (!env) {
        std::fprintf(stderr, "[JNI-HOOK] FAIL: register_hooks called with null ENV\n");
        return -1;
    }
    if (!hooks || count == 0) return 0;

    size_t installed = 0;
    for (size_t i = 0; i < count; ++i) {
        const talos_jni_hook_entry_t &h = hooks[i];
        if (!h.class_name || !h.class_name[0] || !h.member_name || !h.member_name[0]) {
            std::fprintf(stderr, "[JNI-HOOK] WARN: skipping hook #%zu with missing class/member\n", i);
            continue;
        }
        auto cl = env->GetClass(h.class_name);
        if (!cl) {
            std::fprintf(stderr, "[JNI-HOOK] WARN: cannot resolve class \"%s\" for hook #%zu\n",
                         h.class_name, i);
            continue;
        }

        const bool is_static = (h.kind == TALOS_HOOK_STATIC_METHOD || h.kind == TALOS_HOOK_STATIC_FIELD);
        const bool is_field = (h.kind == TALOS_HOOK_FIELD || h.kind == TALOS_HOOK_STATIC_FIELD);
        const std::string member = h.member_name;
        const std::string sig = h.signature ? h.signature : "";
        const char ret_type = is_field ? talos_field_return_char(sig) : talos_method_return_char(sig);
        auto spec = talos_parse_return_spec(h.return_spec);
        auto handle = std::make_shared<TalosDynamicMethodHandle>(
            std::string(h.class_name), member, sig, spec);

        std::lock_guard<std::recursive_mutex> lock(cl->mtx);
        if (!is_field) {
            std::shared_ptr<jnivm::Method> target;
            for (auto &m : cl->methods) {
                if (m && m->name == member && m->signature == sig && m->_static == is_static) {
                    target = m;
                    break;
                }
            }
            if (!target) {
                target = std::make_shared<jnivm::Method>();
                target->name = member;
                target->signature = sig;
                target->_static = is_static;
                cl->methods.push_back(target);
            }
            if (target->native != nullptr) {
                std::fprintf(stderr,
                             "[JNI-HOOK] WARN: replacing existing native %s#%s%s with hook\n",
                             h.class_name, member.c_str(), sig.c_str());
            }
            /* Clearing `native` guarantees the dynamic handle wins even over
             * methods previously bound via RegisterNatives. */
            target->native = nullptr;
            target->nativehandle = handle;
            ++installed;
            std::printf("[JNI-HOOK] registered %s method %s#%s%s (ret '%c') = %s\n",
                        is_static ? "static" : "instance", h.class_name, member.c_str(), sig.c_str(),
                        ret_type, spec.text.empty() ? "log" : spec.text.c_str());
        } else {
            std::shared_ptr<jnivm::Field> target;
            for (auto &f : cl->fields) {
                if (f && f->name == member && f->type == sig && f->_static == is_static) {
                    target = f;
                    break;
                }
            }
            if (!target) {
                target = std::make_shared<jnivm::Field>();
                target->name = member;
                target->type = sig;
                target->_static = is_static;
                cl->fields.push_back(target);
            }
            target->getnativehandle = handle;
            target->setnativehandle = handle;
            ++installed;
            std::printf("[JNI-HOOK] registered %s field %s#%s:%s (type '%c') = %s\n",
                        is_static ? "static" : "instance", h.class_name, member.c_str(), sig.c_str(),
                        ret_type, spec.text.empty() ? "log" : spec.text.c_str());
        }
    }

    std::printf("[JNI-HOOK] installed %zu of %zu hook(s)\n", installed, count);
    return static_cast<int>(installed);
}

/* ------------------------------------------------------------------ */
/* Probe trace collector (--generate-config)                           */
/* ------------------------------------------------------------------ */

void talos_jni_trace_enable(const char *output_ini_path, const char *apk_path,
                            const char *package_name, const char *activity_class) {
    std::lock_guard<std::mutex> lock(g_trace_mtx);
    g_trace_enabled.store(true, std::memory_order_release);
    g_trace_output_path = (output_ini_path && output_ini_path[0]) ? output_ini_path : "talos.ini";
    g_trace_apk_path = apk_path ? apk_path : "";
    g_trace_package = package_name ? package_name : "";
    g_trace_activity = activity_class ? activity_class : "";
    std::printf("[JNI-GEN] probe tracing enabled -> %s\n", g_trace_output_path.c_str());
}

void talos_jni_trace_record_probe(talos_jni_hook_kind_t kind, const char *class_name,
                                  const char *member_name, const char *signature) {
    if (!class_name || !class_name[0] || !member_name || !member_name[0]) return;
    if (!g_trace_enabled.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(g_trace_mtx);
    if (!g_trace_enabled.load(std::memory_order_acquire)) return;

    const std::string sig = signature ? signature : "";
    std::string key = std::to_string(static_cast<int>(kind));
    key += '|';
    key += class_name;
    key += '|';
    key += member_name;
    key += '|';
    key += sig;
    if (!g_trace_seen.insert(key).second) return; /* dedup */

    TalosProbe p;
    p.kind = kind;
    p.class_name = class_name;
    p.member_name = member_name;
    p.signature = sig;
    g_trace_probes.push_back(p);
    std::printf("[JNI-GEN] probe %s%s#%s%s\n",
                kind == TALOS_HOOK_STATIC_METHOD ? "static " :
                kind == TALOS_HOOK_FIELD ? "field " :
                kind == TALOS_HOOK_STATIC_FIELD ? "static_field " : "",
                class_name, member_name, sig.c_str());
}

int talos_jni_trace_is_enabled(void) {
    return g_trace_enabled.load(std::memory_order_acquire) ? 1 : 0;
}

/*
 * When a method's return type equals one of its parameter types, argN is a
 * valid pass-through return spec. Return a trailing comment hint naming the
 * matching parameter positions, e.g. " ; return matches param 2 (arg2)".
 */
static std::string talos_jni_return_arg_hint(const std::string &sig) {
    if (sig.empty() || sig[0] != '(') return "";
    const char *s = sig.c_str();
    const char *p = s + 1;
    const char *close = std::strchr(p, ')');
    if (!close) return "";
    const char *ret = close + 1;
    size_t ret_len = sig.size() - static_cast<size_t>(ret - s);
    if (ret_len == 0 || (ret_len == 1 && ret[0] == 'V')) return "";

    std::string matches;
    int arg_index = 0;
    while (p < close) {
        const char *start = p;
        while (p < close && *p == '[') p++;
        if (p >= close) return "";
        if (*p == 'L') {
            const char *semi = static_cast<const char *>(
                std::memchr(p, ';', static_cast<size_t>(close - p)));
            if (!semi) return "";
            p = semi + 1;
        } else {
            p++;
        }
        arg_index++;
        size_t len = static_cast<size_t>(p - start);
        if (len == ret_len && std::memcmp(start, ret, len) == 0) {
            if (!matches.empty()) matches += ", ";
            matches += "param " + std::to_string(arg_index) + " (arg" +
                       std::to_string(arg_index) + ")";
        }
    }
    if (matches.empty()) return "";
    return " ; return matches " + matches;
}

int talos_jni_trace_flush_to_file(void) {
    std::lock_guard<std::mutex> lock(g_trace_mtx);
    if (!g_trace_enabled.load(std::memory_order_acquire) || g_trace_output_path.empty()) return 0;

    FILE *f = std::fopen(g_trace_output_path.c_str(), "w");
    if (!f) {
        std::fprintf(stderr, "[JNI-GEN] FAIL: cannot write \"%s\": %s\n",
                     g_trace_output_path.c_str(), std::strerror(errno));
        return -1;
    }

    std::fprintf(f, "# talos.ini - starter config generated by talos-loader --generate-config\n");
    std::fprintf(f, "# Probes below are JNI members with no native implementation; uncomment\n");
    std::fprintf(f, "# and edit the right-hand side to stub them (void, null, true/false,\n");
    std::fprintf(f, "# 123, 1.5f, 1.5, \"string\", argN, or log).\n\n");

    std::fprintf(f, "[app]\n");
    if (!g_trace_package.empty()) talos_ini_write_quoted(f, "package", g_trace_package);
    if (!g_trace_activity.empty()) talos_ini_write_quoted(f, "activity", g_trace_activity);
    std::fprintf(f, "\n");

    std::fprintf(f, "[paths]\n");
    if (!g_trace_apk_path.empty()) talos_ini_write_quoted(f, "apk", g_trace_apk_path);
    std::fprintf(f, "\n");

    std::fprintf(f, "[jni.deny]\n");
    std::fprintf(f, "# com/google/android/gms/ = true\n\n");

    std::fprintf(f, "[jni.hooks]\n");
    if (g_trace_probes.empty()) {
        std::fprintf(f, "# no unimplemented JNI members were probed\n");
    }
    for (const auto &p : g_trace_probes) {
        switch (p.kind) {
        case TALOS_HOOK_STATIC_METHOD: {
            std::string hint = talos_jni_return_arg_hint(p.signature);
            std::fprintf(f, "# static %s#%s%s = log%s\n",
                         p.class_name.c_str(), p.member_name.c_str(), p.signature.c_str(),
                         hint.c_str());
            break;
        }
        case TALOS_HOOK_FIELD:
            std::fprintf(f, "# field %s#%s:%s = log\n",
                         p.class_name.c_str(), p.member_name.c_str(), p.signature.c_str());
            break;
        case TALOS_HOOK_STATIC_FIELD:
            std::fprintf(f, "# static_field %s#%s:%s = log\n",
                         p.class_name.c_str(), p.member_name.c_str(), p.signature.c_str());
            break;
        case TALOS_HOOK_METHOD:
        default: {
            std::string hint = talos_jni_return_arg_hint(p.signature);
            std::fprintf(f, "# %s#%s%s = log%s\n",
                         p.class_name.c_str(), p.member_name.c_str(), p.signature.c_str(),
                         hint.c_str());
            break;
        }
        }
    }

    bool failed = std::ferror(f) != 0;
    errno = 0;
    if (std::fclose(f) != 0) failed = true;
    if (failed) {
        std::fprintf(stderr, "[JNI-GEN] FAIL: error writing \"%s\": %s\n",
                     g_trace_output_path.c_str(),
                     std::strerror(errno ? errno : EIO));
        return -1;
    }
    std::printf("[JNI-GEN] wrote %zu probe(s) to %s\n",
                g_trace_probes.size(), g_trace_output_path.c_str());
    return 0;
}

void talos_jni_trace_reset(void) {
    std::lock_guard<std::mutex> lock(g_trace_mtx);
    g_trace_enabled.store(false, std::memory_order_release);
    g_trace_output_path.clear();
    g_trace_apk_path.clear();
    g_trace_package.clear();
    g_trace_activity.clear();
    g_trace_probes.clear();
    g_trace_seen.clear();
}
