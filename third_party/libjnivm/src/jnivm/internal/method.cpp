#include "method.h"
#include "log.h"
#include <jnivm/internal/jValuesfromValist.h>

using namespace jnivm;

template<bool isStatic, bool ReturnNull, bool AllowNative, bool trace>
jmethodID jnivm::GetMethodID(JNIEnv *env, jclass cl, const char *str0, const char *str1) {
    std::shared_ptr<Method> next;
    std::string sname = str0 ? str0 : "";
    std::string ssig = str1 ? str1 : "";
    auto cur = JNITypes<std::shared_ptr<Class>>::JNICast(ENV::FromJNIEnv(env), cl);
    std::unique_lock<std::recursive_mutex> cur_lock;
    if(cur) {
        cur_lock = std::unique_lock<std::recursive_mutex>(cur->mtx);
        // Rewrite init to Static external function
        if(!isStatic && sname == "<init>") {
            size_t rparen = ssig.find(')');
            size_t acbrack = (rparen == std::string::npos) ? ssig.size() : rparen + 1;
            ssig.erase(acbrack, std::string::npos);
            ssig.append("L");
            ssig.append(cur->nativeprefix);
            ssig.append(";");
            return GetMethodID<true, ReturnNull, AllowNative, trace>(env, cl, str0, ssig.data());
        }
        else {
            std::string &classname = cur->name;
            auto ccl =
                    std::find_if(cur->methods.begin(), cur->methods.end(),
                                            [&sname, &ssig](std::shared_ptr<Method> &namesp) {
                                                return namesp->_static == isStatic && AllowNative == (bool)namesp->native && namesp->name == sname && namesp->signature == ssig;
                                            });
            if (ccl != cur->methods.end()) {
                next = *ccl;
            }
        }
    } else {
#ifdef JNI_DEBUG
        LOG("JNIVM", "Get%sMethodID class is null %s, %s", AllowNative ? "Native" : isStatic ? "Static" : "", str0, str1);
#endif
    }
    if(!next) {
        if(cur && cur->baseclasses) {
            for(auto&& i : cur->baseclasses(ENV::FromJNIEnv(env))) {
                if(i) {
                    auto id = GetMethodID<isStatic, true, AllowNative, false>(env, (jclass)i.get(), str0, str1);
                    if(id) {
                        return id;
                    }
                }
            }
        }
        if(ReturnNull) {
#ifdef JNI_TRACE
            if(trace) {
                LOG("JNIVM", "Unresolved symbol, Class=`%s`, %sMethod=`%s`, Signature=`%s`", cur ? cur->nativeprefix.data() : nullptr, AllowNative ? "Native" : isStatic ? "Static" : "", str0, str1);
            }
#endif
            return nullptr;
        }
        next = std::make_shared<Method>();
        next->name = std::move(sname);
        next->signature = std::move(ssig);
        next->_static = isStatic;
        if(cur) {
            cur->methods.push_back(next);
        } else {
            // For Debugging purposes without valid parent class
            JNITypes<std::shared_ptr<Method>>::ToJNIType(ENV::FromJNIEnv(env), next);
        }
        if(cur_lock.owns_lock()) {
            cur_lock.unlock();
        }
#ifdef JNI_DEBUG
        Declare(env, next->signature.data());
#endif
#ifdef JNI_TRACE
        LOG("JNIVM", "Constructed Unresolved symbol, Class=`%s`, %sMethod=`%s`, Signature=`%s`", cur ? cur->nativeprefix.data() : nullptr, AllowNative ? "Native" : isStatic ? "Static" : "", str0, str1);
#endif
    } else {
#ifdef JNI_TRACE
        LOG("JNIVM", "Found symbol, Class=`%s`, %sMethod=`%s`, Signature=`%s`", cur ? cur->nativeprefix.data() : nullptr, AllowNative ? "Native" : isStatic ? "Static" : "", str0, str1);
#endif
    }
    return (jmethodID)next.get();
};

template<class T> T jnivm::defaultVal(ENV* env, std::string signature) {
    return {};
}
template<> void jnivm::defaultVal(ENV* env, std::string signature) {
}

template<> jobject jnivm::defaultVal(ENV* env, std::string signature) {
#ifdef JNI_RETURN_NON_ZERO
    if(!signature.empty()) {
        size_t off = signature.find_last_of(")");
        size_t rpos = (off == std::string::npos) ? 0 : (off + 1);
        if(rpos < signature.size() && signature[rpos] == '['){
#ifdef JNI_TRACE
            LOG("JNIVM", "Construct array=`%s` via New*Array", &signature.data()[rpos]);
#endif
            if(rpos + 1 < signature.size()) {
                switch (signature[rpos + 1])
                {
                case 'Z':
                    return env->GetJNIEnv()->NewBooleanArray(0);
                case 'B':
                    return env->GetJNIEnv()->NewByteArray(0);
                case 'S':
                    return env->GetJNIEnv()->NewShortArray(0);
                case 'C':
                    return env->GetJNIEnv()->NewCharArray(0);
                case 'I':
                    return env->GetJNIEnv()->NewIntArray(0);
                case 'J':
                    return env->GetJNIEnv()->NewLongArray(0);
                case 'F':
                    return env->GetJNIEnv()->NewFloatArray(0);
                case 'D':
                    return env->GetJNIEnv()->NewDoubleArray(0);
                case 'L':
                case '[':
                    return env->GetJNIEnv()->NewObjectArray(0, env->GetJNIEnv()->FindClass(signature[rpos + 1] == 'L' && signature[signature.size() - 1] == ';' ? signature.substr(rpos + 2, signature.size() - (rpos + 3)).data() : &signature.data()[rpos + 1]), nullptr);
                default:
#ifdef JNI_TRACE
                LOG("JNIVM", "Constructing array=`%s` failed unknown type", &signature.data()[rpos]);
#endif
                    break;
                }
            }
            
        } else if(rpos + 2 < signature.size() && signature[rpos] == 'L' && signature[signature.size() - 1] == ';'){
            auto c = env->GetClass(signature.substr(rpos + 1, signature.size() - (rpos + 2)).data());
            if(c->Instantiate) {
#ifdef JNI_TRACE
                LOG("JNIVM", "Construct object=`%s` via default constructor", &signature.data()[rpos]);
#endif
                return JNITypes<std::shared_ptr<Object>>::ToJNIReturnType(env, c->Instantiate(env));
            } else {
                std::lock_guard<std::recursive_mutex> guard(env->GetVM()->mtx);
                bool safetocreatedummy = true;
                for(auto&& ty : env->GetVM()->typecheck) {
                    if(ty.second == c) {
                        safetocreatedummy = false;
                        break;
                    }
                }
                if(safetocreatedummy) {
#ifdef JNI_TRACE
                    LOG("JNIVM", "Construct dummy object=`%s`, no native type attached to this Class", &signature.data()[rpos]);
#endif
                    auto dummy = std::make_shared<Object>();
                    dummy->clazz = c;
                    return JNITypes<std::shared_ptr<Object>>::ToJNIReturnType(env, dummy);
                } else {
#ifdef JNI_TRACE
                    LOG("JNIVM", "You have to create a default constructor for object=`%s` to get a non zero return value", &signature.data()[rpos]);
#endif
                }
            }
        }
#ifdef JNI_TRACE
        LOG("JNIVM", "Failed to construct return value of signature=`%s`", signature.data());
#endif
    } else {
#ifdef JNI_TRACE
        LOG("JNIVM", "Failed to guess return value of empty signature");
#endif
    }
#endif
    return nullptr;
}

static Method* findNonVirtualOverload(Class*cl, Method*mid) {
    if(!cl) {
        return mid;
    }
    std::lock_guard<std::recursive_mutex> lock(cl->mtx);
    auto res = std::find_if(cl->methods.begin(), cl->methods.end(), [mid](auto&& m) {
        return !m->_static && mid->name == m->name && mid->signature == m->signature && m->nativehandle;
    });
    if(res != cl->methods.end()) {
        return res->get();
    } else {
        return nullptr;
    }
}

static Method* findVirtualOverload(jnivm::ENV *env, Class*cl, Method*mid) {
    if(!cl) {
        return mid;
    }
    auto r = findNonVirtualOverload(cl, mid);
    if(r != nullptr) {
        return r;
    } else if(cl->baseclasses) {
        for(auto&& base : cl->baseclasses(env)) {
            if(base) {
                auto found = findVirtualOverload(env, base.get(), mid);
                if(found && found->nativehandle) {
                    return found;
                }
            }
        }
    }
    return mid;
}

template<class T> T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jobject obj, jmethodID id, jvalue *param) {
    auto mid = ((Method *)id);
#ifdef JNI_DEBUG
    if(!obj)
        LOG("JNIVM", "CallMethod object is null");
    if(!id)
        LOG("JNIVM", "CallMethod field is null");
#endif
    if (mid && mid->nativehandle) {
        auto nenv = ENV::FromJNIEnv(env);
        auto j_obj = obj ? JNITypes<std::shared_ptr<Object>>::JNICast(nenv, obj) : nullptr;
        auto cl = j_obj ? j_obj->getClassInternal(nenv) : nullptr;
        mid = findVirtualOverload(nenv, cl.get(), mid);
#ifdef JNI_TRACE
        LOG("JNIVM", "Call Member Function Class=`%s` Method=`%s` Signature=`%s`", cl ? cl->nativeprefix.data() : "???", mid->name.data(), mid->signature.data());
#endif
        try {
            return static_cast<jnivm::impl::MethodHandleBase<T>*>(mid->nativehandle.get())->InstanceInvoke(nenv, obj, param, jnivm::impl::MethodHandleBase<T>{});
        } catch (...) {
            auto cur = std::make_shared<Throwable>();
            cur->except = std::current_exception();
            nenv->current_exception = cur;
#ifdef JNI_TRACE
            env->ExceptionDescribe();
#endif
            return defaultVal<T>(nenv, mid ? mid->signature : "");
        }
    } else {
#ifdef JNI_TRACE
        auto nenv = ENV::FromJNIEnv(env);
        auto j_obj = obj ? JNITypes<std::shared_ptr<Object>>::JNICast(nenv, obj) : nullptr;
        auto cl = j_obj ? j_obj->getClassInternal(nenv) : nullptr;
        LOG("JNIVM", "Call Unknown Member Function Class=`%s` Method=`%s` Signature=`%s`", cl ? cl->nativeprefix.data() : "???", mid ? mid->name.data() : "???", mid ? mid->signature.data() : "???");
#endif
        return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
    }
};

template<class T, class... Y> T jnivm::MDispatchBase<T, Y...>::CallMethod(JNIEnv *env, Y ...p, jmethodID id, va_list param) {
    if(id) {
        return MDispatch<T, Y...>::CallMethod(env, p..., id, JValuesfromValist(param, ((Method *)id)->signature.data()).data());
    } else {
#ifdef JNI_TRACE
        LOG("JNIVM", "CallMethod Method ID is null");
#endif
        return defaultVal<T>(ENV::FromJNIEnv(env), "");
    }
};

template<class T, class... Y> T jnivm::MDispatch<T, Y...>::CallMethod(JNIEnv *env, Y ...p, jmethodID id, ...) {
    va_list l;
    va_start(l, id);
    T ret = MDispatch<T, Y...>::CallMethod(env, p..., id, l);
    va_end(l);
    return ret;
};

template<class... Y> void jnivm::MDispatch<void, Y...>::CallMethod(JNIEnv *env, Y ...p, jmethodID id, ...) {
    va_list l;
    va_start(l, id);
    MDispatch<void, Y...>::CallMethod(env, p..., id, l);
    va_end(l);
};

template<class T> T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jobject obj, jclass cl, jmethodID id, jvalue *param) {
    auto mid = ((Method *)id);
#ifdef JNI_DEBUG
    if(!obj)
        LOG("JNIVM", "CallMethod object is null");
    if(!cl)
        LOG("JNIVM", "CallMethod class is null");
    if(!id)
        LOG("JNIVM", "CallMethod field is null");
#endif
    if (mid && mid->nativehandle) {
        auto clz = JNITypes<std::shared_ptr<Class>>::JNICast(ENV::FromJNIEnv(env), cl); 
#ifdef JNI_TRACE
        LOG("JNIVM", "Call NonVirtual Member Function Class=`%s` Method=`%s` Signature=`%s`", clz ? clz->nativeprefix.data() : "???", mid->name.data(), mid ? mid->signature.data() : "???");
#endif
        auto resolved = findNonVirtualOverload(clz.get(), mid);
        if(!resolved || !resolved->nativehandle) {
            resolved = findVirtualOverload(ENV::FromJNIEnv(env), clz.get(), mid);
        }
        if(!resolved || !resolved->nativehandle) {
            return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
        }
        mid = resolved;
        try {
            return static_cast<jnivm::impl::MethodHandleBase<T>*>(mid->nativehandle.get())->NonVirtualInstanceInvoke(ENV::FromJNIEnv(env), obj, param, jnivm::impl::MethodHandleBase<T>{});
        } catch (...) {
            auto cur = std::make_shared<Throwable>();
            cur->except = std::current_exception();
            (ENV::FromJNIEnv(env))->current_exception = cur;
#ifdef JNI_TRACE
            env->ExceptionDescribe();
#endif
            return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
        }
    } else {
#ifdef JNI_TRACE
        auto clz = JNITypes<std::shared_ptr<Class>>::JNICast(ENV::FromJNIEnv(env), cl);
        LOG("JNIVM", "Call Unknown NonVirtual Member Function Class=`%s` Method=`%s` Signature=`%s`", clz ? clz->nativeprefix.data() : "???", mid ? mid->name.data() : "???", mid ? mid->signature.data() : "???");
#endif
        return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
    }
};

template<class T> T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jclass _cl, jmethodID id, jvalue *param) {
    auto cl = JNITypes<std::shared_ptr<Class>>::JNICast(ENV::FromJNIEnv(env), _cl);
    auto mid = ((Method *)id);
#ifdef JNI_DEBUG
    if(!cl)
        LOG("JNIVM", "CallMethod class is null");
    if(!id)
        LOG("JNIVM", "CallMethod method is null");
#endif
    if (mid && mid->nativehandle) {
#ifdef JNI_TRACE
        LOG("JNIVM", "Call Static Function Class=`%s` Method=`%s` Signature=`%s`", cl ? cl->nativeprefix.data() : "???", mid->name.data(), mid ? mid->signature.data() : "???");
#endif
        try {
             return static_cast<jnivm::impl::MethodHandleBase<T>*>(mid->nativehandle.get())->StaticInvoke(ENV::FromJNIEnv(env), cl.get(), param, jnivm::impl::MethodHandleBase<T>{});
        } catch (...) {
            auto cur = std::make_shared<Throwable>();
            cur->except = std::current_exception();
            (ENV::FromJNIEnv(env))->current_exception = cur;
#ifdef JNI_TRACE
            env->ExceptionDescribe();
#endif
            return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
        }
    } else {
#ifdef JNI_TRACE
        LOG("JNIVM", "Call Unknown Static Function Class=`%s` Method=`%s` Signature=`%s`", cl ? cl->nativeprefix.data() : "???", mid ? mid->name.data() : "???", mid ? mid->signature.data() : "???");
#endif
        return defaultVal<T>(ENV::FromJNIEnv(env), mid ? mid->signature : "");
    }
};

template jmethodID jnivm::GetMethodID<true>(JNIEnv *env, jclass cl, const char *str0, const char *str1);
template jmethodID jnivm::GetMethodID<false>(JNIEnv *env, jclass cl, const char *str0, const char *str1);
template jmethodID jnivm::GetMethodID<false, true, true>(JNIEnv *env, jclass cl, const char *str0, const char *str1);
template jmethodID jnivm::GetMethodID<false, true, false, false>(JNIEnv *env, jclass cl, const char *str0, const char *str1);
template jmethodID jnivm::GetMethodID<true, true, false, true>(JNIEnv *env, jclass cl, const char *str0, const char *str1);
template jmethodID jnivm::GetMethodID<false, true, false, true>(JNIEnv *env, jclass cl, const char *str0, const char *str1);

#define DeclareTemplate(T) template T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jobject obj, jmethodID id, jvalue *param);\
                           template T jnivm::MDispatchBase<T, jobject>::CallMethod(JNIEnv *env, jobject obj, jmethodID id, va_list param);\
                           template T jnivm::MDispatch<T, jobject>::CallMethod(JNIEnv *env, jobject obj, jmethodID id, ...);\
                           template T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jclass obj, jmethodID id, jvalue *param);\
                           template T jnivm::MDispatchBase<T, jclass>::CallMethod(JNIEnv *env, jclass obj, jmethodID id, va_list param);\
                           template T jnivm::MDispatch<T, jclass>::CallMethod(JNIEnv *env, jclass obj, jmethodID id, ...);\
                           template T jnivm::MDispatchBase2<T>::CallMethod(JNIEnv *env, jobject obj, jclass c, jmethodID id, jvalue *param);\
                           template T jnivm::MDispatchBase<T, jobject, jclass>::CallMethod(JNIEnv *env, jobject obj, jclass c, jmethodID id, va_list param);\
                           template T jnivm::MDispatch<T, jobject, jclass>::CallMethod(JNIEnv *env, jobject obj, jclass c, jmethodID id, ...)
DeclareTemplate(jboolean);
DeclareTemplate(jbyte);
DeclareTemplate(jshort);
DeclareTemplate(jint);
DeclareTemplate(jlong);
DeclareTemplate(jfloat);
DeclareTemplate(jdouble);
DeclareTemplate(jchar);
DeclareTemplate(jobject);
DeclareTemplate(void);
#undef DeclareTemplate

#define DeclareTemplate(T) template T jnivm::defaultVal(ENV* env, std::string signature)
DeclareTemplate(jboolean);
DeclareTemplate(jbyte);
DeclareTemplate(jshort);
DeclareTemplate(jint);
DeclareTemplate(jlong);
DeclareTemplate(jfloat);
DeclareTemplate(jdouble);
DeclareTemplate(jchar);
#undef DeclareTemplate