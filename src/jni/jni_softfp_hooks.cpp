#include "jni/jni_softfp_hooks.h"
#include "loader/abi_bionic.h"

#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <mutex>

static JNINativeInterface g_orig_jni;
static std::once_flag g_orig_jni_once;

static uint32_t float_to_u32(jfloat f) {
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

static uint64_t double_to_u64(jdouble d) {
    uint64_t u = 0;
    std::memcpy(&u, &d, sizeof(u));
    return u;
}

/* Non-variadic softfp ABI shims */
static ABI_SOFTFP jfloat s_CallFloatMethodV(JNIEnv *e, jobject o, jmethodID m, va_list a) {
    return g_orig_jni.CallFloatMethodV(e, o, m, a);
}
static ABI_SOFTFP jfloat s_CallFloatMethodA(JNIEnv *e, jobject o, jmethodID m, jvalue *a) {
    return g_orig_jni.CallFloatMethodA(e, o, m, a);
}
static ABI_SOFTFP jdouble s_CallDoubleMethodV(JNIEnv *e, jobject o, jmethodID m, va_list a) {
    return g_orig_jni.CallDoubleMethodV(e, o, m, a);
}
static ABI_SOFTFP jdouble s_CallDoubleMethodA(JNIEnv *e, jobject o, jmethodID m, jvalue *a) {
    return g_orig_jni.CallDoubleMethodA(e, o, m, a);
}
static ABI_SOFTFP jfloat s_CallNonvirtualFloatMethodV(JNIEnv *e, jobject o, jclass c, jmethodID m, va_list a) {
    return g_orig_jni.CallNonvirtualFloatMethodV(e, o, c, m, a);
}
static ABI_SOFTFP jfloat s_CallNonvirtualFloatMethodA(JNIEnv *e, jobject o, jclass c, jmethodID m, jvalue *a) {
    return g_orig_jni.CallNonvirtualFloatMethodA(e, o, c, m, a);
}
static ABI_SOFTFP jdouble s_CallNonvirtualDoubleMethodV(JNIEnv *e, jobject o, jclass c, jmethodID m, va_list a) {
    return g_orig_jni.CallNonvirtualDoubleMethodV(e, o, c, m, a);
}
static ABI_SOFTFP jdouble s_CallNonvirtualDoubleMethodA(JNIEnv *e, jobject o, jclass c, jmethodID m, jvalue *a) {
    return g_orig_jni.CallNonvirtualDoubleMethodA(e, o, c, m, a);
}
static ABI_SOFTFP jfloat s_CallStaticFloatMethodV(JNIEnv *e, jclass c, jmethodID m, va_list a) {
    return g_orig_jni.CallStaticFloatMethodV(e, c, m, a);
}
static ABI_SOFTFP jfloat s_CallStaticFloatMethodA(JNIEnv *e, jclass c, jmethodID m, jvalue *a) {
    return g_orig_jni.CallStaticFloatMethodA(e, c, m, a);
}
static ABI_SOFTFP jdouble s_CallStaticDoubleMethodV(JNIEnv *e, jclass c, jmethodID m, va_list a) {
    return g_orig_jni.CallStaticDoubleMethodV(e, c, m, a);
}
static ABI_SOFTFP jdouble s_CallStaticDoubleMethodA(JNIEnv *e, jclass c, jmethodID m, jvalue *a) {
    return g_orig_jni.CallStaticDoubleMethodA(e, c, m, a);
}

/* Variadic float/double-returning shims: return raw IEEE-754 bits in r0 / r0:r1
 * so softfp callers receive exact register values regardless of compiler flags. */
static uint32_t s_CallFloatMethod(JNIEnv *e, jobject o, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jfloat r = g_orig_jni.CallFloatMethodV(e, o, m, a);
    va_end(a);
    return float_to_u32(r);
}
static uint64_t s_CallDoubleMethod(JNIEnv *e, jobject o, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jdouble r = g_orig_jni.CallDoubleMethodV(e, o, m, a);
    va_end(a);
    return double_to_u64(r);
}
static uint32_t s_CallNonvirtualFloatMethod(JNIEnv *e, jobject o, jclass c, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jfloat r = g_orig_jni.CallNonvirtualFloatMethodV(e, o, c, m, a);
    va_end(a);
    return float_to_u32(r);
}
static uint64_t s_CallNonvirtualDoubleMethod(JNIEnv *e, jobject o, jclass c, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jdouble r = g_orig_jni.CallNonvirtualDoubleMethodV(e, o, c, m, a);
    va_end(a);
    return double_to_u64(r);
}
static uint32_t s_CallStaticFloatMethod(JNIEnv *e, jclass c, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jfloat r = g_orig_jni.CallStaticFloatMethodV(e, c, m, a);
    va_end(a);
    return float_to_u32(r);
}
static uint64_t s_CallStaticDoubleMethod(JNIEnv *e, jclass c, jmethodID m, ...) {
    va_list a; va_start(a, m);
    jdouble r = g_orig_jni.CallStaticDoubleMethodV(e, c, m, a);
    va_end(a);
    return double_to_u64(r);
}

static ABI_SOFTFP jfloat s_GetFloatField(JNIEnv *e, jobject o, jfieldID f) {
    return g_orig_jni.GetFloatField(e, o, f);
}
static ABI_SOFTFP jdouble s_GetDoubleField(JNIEnv *e, jobject o, jfieldID f) {
    return g_orig_jni.GetDoubleField(e, o, f);
}
static ABI_SOFTFP void s_SetFloatField(JNIEnv *e, jobject o, jfieldID f, jfloat v) {
    g_orig_jni.SetFloatField(e, o, f, v);
}
static ABI_SOFTFP void s_SetDoubleField(JNIEnv *e, jobject o, jfieldID f, jdouble v) {
    g_orig_jni.SetDoubleField(e, o, f, v);
}
static ABI_SOFTFP jfloat s_GetStaticFloatField(JNIEnv *e, jclass c, jfieldID f) {
    return g_orig_jni.GetStaticFloatField(e, c, f);
}
static ABI_SOFTFP jdouble s_GetStaticDoubleField(JNIEnv *e, jclass c, jfieldID f) {
    return g_orig_jni.GetStaticDoubleField(e, c, f);
}
static ABI_SOFTFP void s_SetStaticFloatField(JNIEnv *e, jclass c, jfieldID f, jfloat v) {
    g_orig_jni.SetStaticFloatField(e, c, f, v);
}
static ABI_SOFTFP void s_SetStaticDoubleField(JNIEnv *e, jclass c, jfieldID f, jdouble v) {
    g_orig_jni.SetStaticDoubleField(e, c, f, v);
}

void jni_install_softfp_hooks(JNINativeInterface &iface) {
    std::call_once(g_orig_jni_once, [&iface]() {
        g_orig_jni = iface;
    });
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
    iface.CallFloatMethod = reinterpret_cast<decltype(iface.CallFloatMethod)>(&s_CallFloatMethod);
    iface.CallFloatMethodV = s_CallFloatMethodV;
    iface.CallFloatMethodA = s_CallFloatMethodA;
    iface.CallDoubleMethod = reinterpret_cast<decltype(iface.CallDoubleMethod)>(&s_CallDoubleMethod);
    iface.CallDoubleMethodV = s_CallDoubleMethodV;
    iface.CallDoubleMethodA = s_CallDoubleMethodA;
    iface.CallNonvirtualFloatMethod = reinterpret_cast<decltype(iface.CallNonvirtualFloatMethod)>(&s_CallNonvirtualFloatMethod);
    iface.CallNonvirtualFloatMethodV = s_CallNonvirtualFloatMethodV;
    iface.CallNonvirtualFloatMethodA = s_CallNonvirtualFloatMethodA;
    iface.CallNonvirtualDoubleMethod = reinterpret_cast<decltype(iface.CallNonvirtualDoubleMethod)>(&s_CallNonvirtualDoubleMethod);
    iface.CallNonvirtualDoubleMethodV = s_CallNonvirtualDoubleMethodV;
    iface.CallNonvirtualDoubleMethodA = s_CallNonvirtualDoubleMethodA;
    iface.CallStaticFloatMethod = reinterpret_cast<decltype(iface.CallStaticFloatMethod)>(&s_CallStaticFloatMethod);
    iface.CallStaticFloatMethodV = s_CallStaticFloatMethodV;
    iface.CallStaticFloatMethodA = s_CallStaticFloatMethodA;
    iface.CallStaticDoubleMethod = reinterpret_cast<decltype(iface.CallStaticDoubleMethod)>(&s_CallStaticDoubleMethod);
#pragma GCC diagnostic pop
    iface.CallStaticDoubleMethodV = s_CallStaticDoubleMethodV;
    iface.CallStaticDoubleMethodA = s_CallStaticDoubleMethodA;
    iface.GetFloatField = s_GetFloatField;
    iface.GetDoubleField = s_GetDoubleField;
    iface.SetFloatField = s_SetFloatField;
    iface.SetDoubleField = s_SetDoubleField;
    iface.GetStaticFloatField = s_GetStaticFloatField;
    iface.GetStaticDoubleField = s_GetStaticDoubleField;
    iface.SetStaticFloatField = s_SetStaticFloatField;
    iface.SetStaticDoubleField = s_SetStaticDoubleField;
}

const JNINativeInterface *jni_get_orig_hardfp_interface(void) {
    return &g_orig_jni;
}
