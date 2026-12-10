#include <jnivm/class.h>
#include <jnivm/method.h>
#include "internal/method.h"
#include <stdexcept>

using namespace jnivm;

template<class T> jvalue toJValue(T val) {
	jvalue ret;
	static_assert(sizeof(T) <= sizeof(jvalue), "jvalue cannot hold the specified type!");
	memset(&ret, 0, sizeof(ret));
	memcpy(&ret, &val, sizeof(val));
	return ret;
}

jvalue Method::jinvoke(jnivm::ENV &env, jclass cl, jvalue* l) {
	if(signature.empty()) {
		throw std::runtime_error("jni signature is empty");
	}
	size_t rparen = signature.find_last_of(')');
	if(rparen == std::string::npos || rparen + 1 >= signature.size()) {
		throw std::runtime_error("Unsupported signature");
	}
	jvalue ret;
	auto type = signature[rparen + 1];
	switch (type) {
	case 'V':
		MDispatchBase2<void>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l);
		ret = {};
		break;
	case 'Z':
		ret = toJValue(MDispatchBase2<jboolean>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'B':
		ret = toJValue(MDispatchBase2<jbyte>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'S':
		ret = toJValue(MDispatchBase2<jshort>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
    case 'C':
		ret = toJValue(MDispatchBase2<jchar>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'I':
		ret = toJValue(MDispatchBase2<jint>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'J':
		ret = toJValue(MDispatchBase2<jlong>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'F':
		ret = toJValue(MDispatchBase2<jfloat>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case 'D':
		ret = toJValue(MDispatchBase2<jdouble>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	case '[':
	case 'L':
		ret = toJValue(MDispatchBase2<jobject>::CallMethod(env.GetJNIEnv(), cl, (jmethodID)this, l));
		break;
	default:
		throw std::runtime_error("Unsupported signature");
	}
	return ret;
}

jvalue Method::jinvoke(jnivm::ENV &env, jobject obj, jvalue* l) {
	if(signature.empty()) {
		throw std::runtime_error("jni signature is empty");
	}
	size_t rparen = signature.find_last_of(')');
	if(rparen == std::string::npos || rparen + 1 >= signature.size()) {
		throw std::runtime_error("Unsupported signature");
	}
	jvalue ret;
	auto type = signature[rparen + 1];
	switch (type) {
	case 'V':
		MDispatchBase2<void>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l);
		ret = {};
		break;
	case 'Z':
		ret = toJValue(MDispatchBase2<jboolean>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'B':
		ret = toJValue(MDispatchBase2<jbyte>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'S':
		ret = toJValue(MDispatchBase2<jshort>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'C':
		ret = toJValue(MDispatchBase2<jchar>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'I':
		ret = toJValue(MDispatchBase2<jint>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'J':
		ret = toJValue(MDispatchBase2<jlong>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'F':
		ret = toJValue(MDispatchBase2<jfloat>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case 'D':
		ret = toJValue(MDispatchBase2<jdouble>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	case '[':
	case 'L':
		ret = toJValue(MDispatchBase2<jobject>::CallMethod(env.GetJNIEnv(), obj, (jmethodID)this, l));
		break;
	default:
		throw std::runtime_error("Unsupported signature");
	}
	return ret;
}

#define DeclareTemplate(T) template jvalue toJValue(T val);
DeclareTemplate(jboolean);
DeclareTemplate(jbyte);
DeclareTemplate(jshort);
DeclareTemplate(jint);
DeclareTemplate(jlong);
DeclareTemplate(jfloat);
DeclareTemplate(jdouble);
DeclareTemplate(jchar);
DeclareTemplate(jobject);
#undef DeclareTemplate