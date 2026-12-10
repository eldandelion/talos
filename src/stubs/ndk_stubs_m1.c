#include "loader/abi_bionic.h"
#include "loader/jni_and_stubs.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Milestone 1 stubs for all 66 Android NDK UND symbols observed across
 * libmain.so and libunity.so. Note float-returning helpers use ABI_SOFTFP! */

static int g_dummy_looper = 1;
static int g_dummy_window = 1;
static int g_dummy_sensor_mgr = 1;

static void *stub_AConfiguration_new(void) { return calloc(1, 64); }
static void stub_AConfiguration_delete(void *cfg) { free(cfg); }
static void stub_AConfiguration_fromAssetManager(void *out, void *am) { (void)out; (void)am; }

static int32_t stub_AInputEvent_getType(const void *e) { (void)e; return 0; }
static int32_t stub_AInputEvent_getDeviceId(const void *e) { (void)e; return 0; }
static int32_t stub_AInputEvent_getSource(const void *e) { (void)e; return 0; }

static void stub_AInputQueue_attachLooper(void *q, void *looper, int ident, void *cb, void *data) {
    (void)q; (void)looper; (void)ident; (void)cb; (void)data;
}
static void stub_AInputQueue_detachLooper(void *q) { (void)q; }
static int32_t stub_AInputQueue_getEvent(void *q, void **outEvent) { (void)q; (void)outEvent; return -1; }
static int32_t stub_AInputQueue_preDispatchEvent(void *q, void *event) { (void)q; (void)event; return 0; }
static void stub_AInputQueue_finishEvent(void *q, void *event, int handled) { (void)q; (void)event; (void)handled; }

static int32_t stub_AKeyEvent_getAction(const void *e) { (void)e; return 0; }
static int32_t stub_AKeyEvent_getKeyCode(const void *e) { (void)e; return 0; }
static int32_t stub_AKeyEvent_getMetaState(const void *e) { (void)e; return 0; }

static void *stub_ALooper_prepare(int opts) { (void)opts; return &g_dummy_looper; }
static void *stub_ALooper_forThread(void) { return &g_dummy_looper; }
static int stub_ALooper_pollAll(int timeoutMs, int *outFd, int *outEvents, void **outData) {
    (void)timeoutMs; (void)outFd; (void)outEvents; (void)outData;
    return -3; /* ALOOPER_POLL_TIMEOUT */
}
static void stub_ALooper_wake(void *looper) { (void)looper; }

static int32_t stub_AMotionEvent_getAction(const void *e) { (void)e; return 0; }
static int32_t stub_AMotionEvent_getFlags(const void *e) { (void)e; return 0; }
static int32_t stub_AMotionEvent_getMetaState(const void *e) { (void)e; return 0; }
static int32_t stub_AMotionEvent_getEdgeFlags(const void *e) { (void)e; return 0; }
static int64_t stub_AMotionEvent_getDownTime(const void *e) { (void)e; return 0; }
static int64_t stub_AMotionEvent_getEventTime(const void *e) { (void)e; return 0; }
static size_t  stub_AMotionEvent_getPointerCount(const void *e) { (void)e; return 0; }
static int32_t stub_AMotionEvent_getPointerId(const void *e, size_t idx) { (void)e; (void)idx; return 0; }
static size_t  stub_AMotionEvent_getHistorySize(const void *e) { (void)e; return 0; }
static int64_t stub_AMotionEvent_getHistoricalEventTime(const void *e, size_t h) { (void)e; (void)h; return 0; }

static ABI_SOFTFP float stub_AMotionEvent_getX(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getY(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getPressure(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getSize(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getTouchMajor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getTouchMinor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getToolMajor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getToolMinor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getOrientation(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getXPrecision(const void *e) { (void)e; return 1.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getYPrecision(const void *e) { (void)e; return 1.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getHistoricalX(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getHistoricalY(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getHistoricalPressure(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float stub_AMotionEvent_getHistoricalSize(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }

static void *stub_ANativeWindow_fromSurface(void *env, void *surf) { (void)env; (void)surf; return &g_dummy_window; }
static void stub_ANativeWindow_acquire(void *win) { (void)win; }
static void stub_ANativeWindow_release(void *win) { (void)win; }
static int32_t stub_ANativeWindow_getWidth(void *win) { (void)win; return 480; }
static int32_t stub_ANativeWindow_getHeight(void *win) { (void)win; return 320; }
static int32_t stub_ANativeWindow_setBuffersGeometry(void *win, int32_t w, int32_t h, int32_t fmt) {
    (void)win; (void)w; (void)h; (void)fmt;
    return 0;
}
static int32_t stub_ANativeWindow_lock(void *win, void *outBuffer, void *inOutDirtyBounds) {
    (void)win; (void)outBuffer; (void)inOutDirtyBounds;
    return -1;
}
static int32_t stub_ANativeWindow_unlockAndPost(void *win) { (void)win; return 0; }

static void *stub_ASensorManager_getInstance(void) { return &g_dummy_sensor_mgr; }
static int stub_ASensorManager_getSensorList(void *mgr, void *list) { (void)mgr; (void)list; return 0; }
static const void *stub_ASensorManager_getDefaultSensor(void *mgr, int type) { (void)mgr; (void)type; return NULL; }
static void *stub_ASensorManager_createEventQueue(void *mgr, void *looper, int ident, void *cb, void *data) {
    (void)mgr; (void)looper; (void)ident; (void)cb; (void)data;
    return NULL;
}
static int stub_ASensorManager_destroyEventQueue(void *mgr, void *queue) { (void)mgr; (void)queue; return 0; }
static int stub_ASensorEventQueue_enableSensor(void *q, const void *s) { (void)q; (void)s; return -1; }
static int stub_ASensorEventQueue_disableSensor(void *q, const void *s) { (void)q; (void)s; return 0; }
static int stub_ASensorEventQueue_setEventRate(void *q, const void *s, int32_t usec) { (void)q; (void)s; (void)usec; return 0; }
static int stub_ASensorEventQueue_hasEvents(void *q) { (void)q; return 0; }
static ssize_t stub_ASensorEventQueue_getEvents(void *q, void *events, size_t count) { (void)q; (void)events; (void)count; return 0; }
static const char *stub_ASensor_getName(const void *s) { (void)s; return "StubSensor"; }
static const char *stub_ASensor_getVendor(const void *s) { (void)s; return "ArkOS"; }
static int stub_ASensor_getType(const void *s) { (void)s; return 0; }
static ABI_SOFTFP float stub_ASensor_getResolution(const void *s) { (void)s; return 0.01f; }
static int stub_ASensor_getMinDelay(const void *s) { (void)s; return 10000; }

static const so_default_dynlib k_ndk_m1[] = {
    {"AConfiguration_delete",                    (uintptr_t)stub_AConfiguration_delete},
    {"AConfiguration_fromAssetManager",          (uintptr_t)stub_AConfiguration_fromAssetManager},
    {"AConfiguration_new",                       (uintptr_t)stub_AConfiguration_new},
    {"AInputEvent_getDeviceId",                  (uintptr_t)stub_AInputEvent_getDeviceId},
    {"AInputEvent_getSource",                    (uintptr_t)stub_AInputEvent_getSource},
    {"AInputEvent_getType",                      (uintptr_t)stub_AInputEvent_getType},
    {"AInputQueue_attachLooper",                 (uintptr_t)stub_AInputQueue_attachLooper},
    {"AInputQueue_detachLooper",                 (uintptr_t)stub_AInputQueue_detachLooper},
    {"AInputQueue_finishEvent",                  (uintptr_t)stub_AInputQueue_finishEvent},
    {"AInputQueue_getEvent",                     (uintptr_t)stub_AInputQueue_getEvent},
    {"AInputQueue_preDispatchEvent",             (uintptr_t)stub_AInputQueue_preDispatchEvent},
    {"AKeyEvent_getAction",                      (uintptr_t)stub_AKeyEvent_getAction},
    {"AKeyEvent_getKeyCode",                     (uintptr_t)stub_AKeyEvent_getKeyCode},
    {"AKeyEvent_getMetaState",                   (uintptr_t)stub_AKeyEvent_getMetaState},
    {"ALooper_forThread",                        (uintptr_t)stub_ALooper_forThread},
    {"ALooper_pollAll",                          (uintptr_t)stub_ALooper_pollAll},
    {"ALooper_prepare",                          (uintptr_t)stub_ALooper_prepare},
    {"ALooper_wake",                             (uintptr_t)stub_ALooper_wake},
    {"AMotionEvent_getAction",                   (uintptr_t)stub_AMotionEvent_getAction},
    {"AMotionEvent_getDownTime",                 (uintptr_t)stub_AMotionEvent_getDownTime},
    {"AMotionEvent_getEdgeFlags",                (uintptr_t)stub_AMotionEvent_getEdgeFlags},
    {"AMotionEvent_getEventTime",                (uintptr_t)stub_AMotionEvent_getEventTime},
    {"AMotionEvent_getFlags",                    (uintptr_t)stub_AMotionEvent_getFlags},
    {"AMotionEvent_getHistoricalEventTime",      (uintptr_t)stub_AMotionEvent_getHistoricalEventTime},
    {"AMotionEvent_getHistoricalPressure",       (uintptr_t)stub_AMotionEvent_getHistoricalPressure},
    {"AMotionEvent_getHistoricalSize",           (uintptr_t)stub_AMotionEvent_getHistoricalSize},
    {"AMotionEvent_getHistoricalX",              (uintptr_t)stub_AMotionEvent_getHistoricalX},
    {"AMotionEvent_getHistoricalY",              (uintptr_t)stub_AMotionEvent_getHistoricalY},
    {"AMotionEvent_getHistorySize",              (uintptr_t)stub_AMotionEvent_getHistorySize},
    {"AMotionEvent_getMetaState",                (uintptr_t)stub_AMotionEvent_getMetaState},
    {"AMotionEvent_getOrientation",              (uintptr_t)stub_AMotionEvent_getOrientation},
    {"AMotionEvent_getPointerCount",             (uintptr_t)stub_AMotionEvent_getPointerCount},
    {"AMotionEvent_getPointerId",                (uintptr_t)stub_AMotionEvent_getPointerId},
    {"AMotionEvent_getPressure",                 (uintptr_t)stub_AMotionEvent_getPressure},
    {"AMotionEvent_getSize",                     (uintptr_t)stub_AMotionEvent_getSize},
    {"AMotionEvent_getToolMajor",                (uintptr_t)stub_AMotionEvent_getToolMajor},
    {"AMotionEvent_getToolMinor",                (uintptr_t)stub_AMotionEvent_getToolMinor},
    {"AMotionEvent_getTouchMajor",               (uintptr_t)stub_AMotionEvent_getTouchMajor},
    {"AMotionEvent_getTouchMinor",               (uintptr_t)stub_AMotionEvent_getTouchMinor},
    {"AMotionEvent_getX",                        (uintptr_t)stub_AMotionEvent_getX},
    {"AMotionEvent_getXPrecision",               (uintptr_t)stub_AMotionEvent_getXPrecision},
    {"AMotionEvent_getY",                        (uintptr_t)stub_AMotionEvent_getY},
    {"AMotionEvent_getYPrecision",               (uintptr_t)stub_AMotionEvent_getYPrecision},
    {"ANativeWindow_acquire",                    (uintptr_t)stub_ANativeWindow_acquire},
    {"ANativeWindow_fromSurface",                (uintptr_t)stub_ANativeWindow_fromSurface},
    {"ANativeWindow_getHeight",                  (uintptr_t)stub_ANativeWindow_getHeight},
    {"ANativeWindow_getWidth",                   (uintptr_t)stub_ANativeWindow_getWidth},
    {"ANativeWindow_lock",                       (uintptr_t)stub_ANativeWindow_lock},
    {"ANativeWindow_release",                    (uintptr_t)stub_ANativeWindow_release},
    {"ANativeWindow_setBuffersGeometry",         (uintptr_t)stub_ANativeWindow_setBuffersGeometry},
    {"ANativeWindow_unlockAndPost",              (uintptr_t)stub_ANativeWindow_unlockAndPost},
    {"ASensorEventQueue_disableSensor",          (uintptr_t)stub_ASensorEventQueue_disableSensor},
    {"ASensorEventQueue_enableSensor",           (uintptr_t)stub_ASensorEventQueue_enableSensor},
    {"ASensorEventQueue_getEvents",              (uintptr_t)stub_ASensorEventQueue_getEvents},
    {"ASensorEventQueue_hasEvents",              (uintptr_t)stub_ASensorEventQueue_hasEvents},
    {"ASensorEventQueue_setEventRate",           (uintptr_t)stub_ASensorEventQueue_setEventRate},
    {"ASensorManager_createEventQueue",          (uintptr_t)stub_ASensorManager_createEventQueue},
    {"ASensorManager_destroyEventQueue",         (uintptr_t)stub_ASensorManager_destroyEventQueue},
    {"ASensorManager_getDefaultSensor",          (uintptr_t)stub_ASensorManager_getDefaultSensor},
    {"ASensorManager_getInstance",               (uintptr_t)stub_ASensorManager_getInstance},
    {"ASensorManager_getSensorList",             (uintptr_t)stub_ASensorManager_getSensorList},
    {"ASensor_getMinDelay",                      (uintptr_t)stub_ASensor_getMinDelay},
    {"ASensor_getName",                          (uintptr_t)stub_ASensor_getName},
    {"ASensor_getResolution",                    (uintptr_t)stub_ASensor_getResolution},
    {"ASensor_getType",                          (uintptr_t)stub_ASensor_getType},
    {"ASensor_getVendor",                        (uintptr_t)stub_ASensor_getVendor},
};

const so_default_dynlib *ndk_m1_get_entries(size_t *out_count) {
    if (out_count) {
        *out_count = sizeof(k_ndk_m1) / sizeof(k_ndk_m1[0]);
    }
    return k_ndk_m1;
}

uintptr_t ndk_m1_lookup(const char *name) {
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(k_ndk_m1) / sizeof(k_ndk_m1[0]); i++) {
        if (strcmp(k_ndk_m1[i].symbol, name) == 0) {
            return k_ndk_m1[i].func;
        }
    }
    return 0;
}
