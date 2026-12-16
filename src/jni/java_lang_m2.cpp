#include "jni/android_classes_m2_internal.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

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

struct JavaConstructor : jnivm::Extends<jnivm::Object> {};
struct JavaReflectField : jnivm::Extends<jnivm::Object> {};

struct JavaLong : jnivm::Extends<JavaNumber> {
    JavaLong() = default;
    explicit JavaLong(jlong v) { dval = (jdouble)v; }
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

struct JavaLocale : jnivm::Extends<jnivm::Object> {
    std::shared_ptr<jnivm::String> getLanguage(jnivm::ENV *env) { return make_jstr(env, "en"); }
    std::shared_ptr<jnivm::String> getCountry(jnivm::ENV *env) { return make_jstr(env, "US"); }
    std::shared_ptr<jnivm::String> toString(jnivm::ENV *env) { return make_jstr(env, "en_US"); }
};
} /* namespace */

void register_java_lang_types(jnivm::ENV *env) {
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
