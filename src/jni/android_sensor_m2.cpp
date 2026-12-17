#include "jni/android_classes_m2_internal.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr jint k_sensor_min_delay_us = 10000;
constexpr jint k_sensor_fifo_max_event_count = 64;
constexpr jint k_sensor_type_all = -1;

struct SensorInfo {
    const char *name;
    const char *string_type;
    jfloat resolution;
    jfloat max_range;
};

SensorInfo sensor_info_for_type(jint type) {
    switch (type) {
    case M2_SENSOR_ACCELEROMETER:
        return {"Accelerometer", "android.sensor.accelerometer", 0.01f, 19.6133f};
    case M2_SENSOR_GYROSCOPE:
        return {"Gyroscope", "android.sensor.gyroscope", 0.001f, 34.906586f};
    case M2_SENSOR_GRAVITY:
        return {"Gravity", "android.sensor.gravity", 0.01f, 19.6133f};
    default:
        return {"StubSensor", "android.sensor.unknown", 0.01f, 0.0f};
    }
}

bool sensor_type_supported(jint type) {
    return type == M2_SENSOR_ACCELEROMETER || type == M2_SENSOR_GYROSCOPE ||
           type == M2_SENSOR_GRAVITY;
}

bool sensors_available() {
    return m2_runtime_state().poll_sensor_sample != nullptr;
}

bool sensor_type_available(jint type) {
    return sensors_available() && sensor_type_supported(type);
}

std::shared_ptr<JavaSensor> create_sensor(jnivm::ENV *env, jint type) {
    const SensorInfo info = sensor_info_for_type(type);
    auto sensor = make_jobj<JavaSensor>(env, "android/hardware/Sensor");
    sensor->type = type;
    sensor->handle = type;
    sensor->version = 1;
    sensor->max_range = info.max_range;
    sensor->resolution = info.resolution;
    sensor->power = 0.0f;
    sensor->min_delay = k_sensor_min_delay_us;
    sensor->fifo_max_event_count = k_sensor_fifo_max_event_count;
    sensor->fifo_reserved_event_count = 0;
    sensor->reporting_mode = 0;
    sensor->wake_up = JNI_FALSE;
    sensor->name = make_jstr(env, info.name);
    sensor->vendor = make_jstr(env, "Talos");
    sensor->string_type = make_jstr(env, info.string_type);
    return sensor;
}

struct SensorListenerEntry {
    uint64_t id = 0;
    std::weak_ptr<jnivm::Object> listener;
    std::shared_ptr<JavaSensor> sensor;
    jint sensor_type = 0;
    jint delay_us = 0;
};

std::mutex g_sensor_mtx;
std::vector<SensorListenerEntry> g_sensor_listeners;
uint64_t g_sensor_next_listener_id = 1;

jint g_sensor_delay_fastest = 0;
jint g_sensor_delay_game = 1;
jint g_sensor_delay_ui = 2;
jint g_sensor_delay_normal = 3;

void clear_pending_jni_exception(JNIEnv *jenv, const char *step) {
    if (jenv && jenv->ExceptionCheck()) {
        std::fprintf(stderr, "[M2] Pending Java exception after %s:\n", step);
        jenv->ExceptionDescribe();
        jenv->ExceptionClear();
    }
}

/* Listener parameters are typed as jnivm::Object in the hook so any
 * SensorEventListener implementation unpacks; rewrite the registered
 * signature to the Android descriptor afterwards (same technique as
 * the UnityPlayer.RegisterNatives signature fixups). */
template <typename Fn>
void hook_with_signature(jnivm::ENV *env, jnivm::Class *cl, const char *name,
                         const char *loose_sig, const char *final_sig, Fn &&fn) {
    std::lock_guard<std::recursive_mutex> lock(cl->mtx);
    cl->Hook(env, name, std::forward<Fn>(fn));
    bool rewritten = false;
    for (auto &m : cl->methods) {
        if (m && m->name == name && m->signature == loose_sig) {
            m->signature = final_sig;
            rewritten = true;
        }
    }
    if (!rewritten) {
        std::fprintf(stderr, "[M2] WARN: sensor signature rewrite missed %s %s\n",
                     name, loose_sig);
    }
}

} /* namespace */

std::shared_ptr<JavaSensor> JavaSensorManager::getDefaultSensor(jnivm::ENV *env, jint type) {
    if (!sensor_type_available(type)) return nullptr;
    return create_sensor(env, type);
}

std::shared_ptr<JavaSensor> JavaSensorManager::getDefaultSensorWakeUp(jnivm::ENV *env, jint type,
                                                                     jboolean wake_up) {
    /* Emulated sensors are all non-wakeup (WAKE_UP = 0). */
    if (wake_up) return nullptr;
    return getDefaultSensor(env, type);
}

std::shared_ptr<JavaList> JavaSensorManager::getSensorList(jnivm::ENV *env, jint type) {
    auto list = make_jobj<JavaArrayList>(env, "java/util/ArrayList");
    if (!sensors_available()) return list;
    static const jint k_types[] = {
        M2_SENSOR_ACCELEROMETER,
        M2_SENSOR_GYROSCOPE,
        M2_SENSOR_GRAVITY,
    };
    if (type == k_sensor_type_all) {
        for (jint t : k_types) {
            list->add(create_sensor(env, t));
        }
    } else if (sensor_type_supported(type)) {
        list->add(create_sensor(env, type));
    }
    return list;
}

jboolean JavaSensorManager::registerListener(std::shared_ptr<jnivm::Object> listener,
                                             std::shared_ptr<JavaSensor> sensor,
                                             jint sampling_period_us) {
    if (!listener || !sensor || !sensor_type_available(sensor->type)) return JNI_FALSE;
    std::lock_guard<std::mutex> lock(g_sensor_mtx);
    for (auto &entry : g_sensor_listeners) {
        auto existing = entry.listener.lock();
        if (existing && existing.get() == listener.get() && entry.sensor_type == sensor->type) {
            entry.delay_us = sampling_period_us;
            return JNI_TRUE;
        }
    }
    SensorListenerEntry entry;
    entry.id = g_sensor_next_listener_id++;
    entry.listener = listener;
    entry.sensor_type = sensor->type;
    entry.sensor = std::move(sensor);
    entry.delay_us = sampling_period_us;
    g_sensor_listeners.push_back(std::move(entry));
    return JNI_TRUE;
}

jboolean JavaSensorManager::registerListenerWithLatency(std::shared_ptr<jnivm::Object> listener,
                                                        std::shared_ptr<JavaSensor> sensor,
                                                        jint sampling_period_us,
                                                        jint max_report_latency_us) {
    (void)max_report_latency_us;
    return registerListener(std::move(listener), std::move(sensor), sampling_period_us);
}

jboolean JavaSensorManager::registerListenerWithHandler(std::shared_ptr<jnivm::Object> listener,
                                                        std::shared_ptr<JavaSensor> sensor,
                                                        jint sampling_period_us,
                                                        std::shared_ptr<jnivm::Object> handler) {
    /* Delivery happens on the engine frame-loop thread; the handler is ignored. */
    (void)handler;
    return registerListener(std::move(listener), std::move(sensor), sampling_period_us);
}

void JavaSensorManager::unregisterListener(std::shared_ptr<jnivm::Object> listener) {
    if (!listener) return;
    std::lock_guard<std::mutex> lock(g_sensor_mtx);
    g_sensor_listeners.erase(
        std::remove_if(g_sensor_listeners.begin(), g_sensor_listeners.end(),
                       [&](const SensorListenerEntry &e) {
                           auto cur = e.listener.lock();
                           return cur && cur.get() == listener.get();
                       }),
        g_sensor_listeners.end());
}

void JavaSensorManager::unregisterListenerForSensor(std::shared_ptr<jnivm::Object> listener,
                                                    std::shared_ptr<JavaSensor> sensor) {
    if (!listener || !sensor) return;
    std::lock_guard<std::mutex> lock(g_sensor_mtx);
    g_sensor_listeners.erase(
        std::remove_if(g_sensor_listeners.begin(), g_sensor_listeners.end(),
                       [&](const SensorListenerEntry &e) {
                           auto cur = e.listener.lock();
                           return cur && cur.get() == listener.get() &&
                                  e.sensor_type == sensor->type;
                       }),
        g_sensor_listeners.end());
}

void register_sensor_types(jnivm::ENV *env) {
    if (!env) return;
    env->GetClass<JavaSensor>("android/hardware/Sensor");
    env->GetClass<JavaSensorEvent>("android/hardware/SensorEvent");
    env->GetClass<JavaSensorManager>("android/hardware/SensorManager");
}

void hook_sensor_classes(jnivm::ENV *env) {
    if (!env) return;
    auto sensor_cl = env->GetClass("android/hardware/Sensor");
    sensor_cl->Hook(env, "getType", &JavaSensor::getType);
    sensor_cl->Hook(env, "getHandle", &JavaSensor::getHandle);
    sensor_cl->Hook(env, "getVersion", &JavaSensor::getVersion);
    sensor_cl->Hook(env, "getMaximumRange", &JavaSensor::getMaximumRange);
    sensor_cl->Hook(env, "getResolution", &JavaSensor::getResolution);
    sensor_cl->Hook(env, "getPower", &JavaSensor::getPower);
    sensor_cl->Hook(env, "getMinDelay", &JavaSensor::getMinDelay);
    sensor_cl->Hook(env, "getFifoMaxEventCount", &JavaSensor::getFifoMaxEventCount);
    sensor_cl->Hook(env, "getFifoReservedEventCount", &JavaSensor::getFifoReservedEventCount);
    sensor_cl->Hook(env, "getReportingMode", &JavaSensor::getReportingMode);
    sensor_cl->Hook(env, "isWakeUpSensor", &JavaSensor::isWakeUpSensor);
    sensor_cl->Hook(env, "getName", &JavaSensor::getName);
    sensor_cl->Hook(env, "getVendor", &JavaSensor::getVendor);
    sensor_cl->Hook(env, "getStringType", &JavaSensor::getStringType);

    auto event_cl = env->GetClass("android/hardware/SensorEvent");
    event_cl->Hook(env, "sensor", &JavaSensorEvent::sensor);
    event_cl->Hook(env, "accuracy", &JavaSensorEvent::accuracy);
    event_cl->Hook(env, "timestamp", &JavaSensorEvent::timestamp);
    event_cl->Hook(env, "values", &JavaSensorEvent::values);

    auto sm_cl = env->GetClass("android/hardware/SensorManager");
    sm_cl->Hook(env, "SENSOR_DELAY_FASTEST", &g_sensor_delay_fastest);
    sm_cl->Hook(env, "SENSOR_DELAY_GAME", &g_sensor_delay_game);
    sm_cl->Hook(env, "SENSOR_DELAY_UI", &g_sensor_delay_ui);
    sm_cl->Hook(env, "SENSOR_DELAY_NORMAL", &g_sensor_delay_normal);
    sm_cl->Hook(env, "getDefaultSensor", &JavaSensorManager::getDefaultSensor);
    sm_cl->Hook(env, "getDefaultSensor", &JavaSensorManager::getDefaultSensorWakeUp);
    sm_cl->Hook(env, "getSensorList", &JavaSensorManager::getSensorList);
    hook_with_signature(env, sm_cl.get(), "registerListener",
                        "(Ljava/lang/Object;Landroid/hardware/Sensor;I)Z",
                        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;I)Z",
                        &JavaSensorManager::registerListener);
    hook_with_signature(env, sm_cl.get(), "registerListener",
                        "(Ljava/lang/Object;Landroid/hardware/Sensor;II)Z",
                        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;II)Z",
                        &JavaSensorManager::registerListenerWithLatency);
    hook_with_signature(env, sm_cl.get(), "registerListener",
                        "(Ljava/lang/Object;Landroid/hardware/Sensor;ILjava/lang/Object;)Z",
                        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;ILandroid/os/Handler;)Z",
                        &JavaSensorManager::registerListenerWithHandler);
    hook_with_signature(env, sm_cl.get(), "unregisterListener",
                        "(Ljava/lang/Object;)V",
                        "(Landroid/hardware/SensorEventListener;)V",
                        &JavaSensorManager::unregisterListener);
    hook_with_signature(env, sm_cl.get(), "unregisterListener",
                        "(Ljava/lang/Object;Landroid/hardware/Sensor;)V",
                        "(Landroid/hardware/SensorEventListener;Landroid/hardware/Sensor;)V",
                        &JavaSensorManager::unregisterListenerForSensor);
}

void m2_sensor_reset(void) {
    std::lock_guard<std::mutex> lock(g_sensor_mtx);
    g_sensor_listeners.clear();
    g_sensor_delay_fastest = 0;
    g_sensor_delay_game = 1;
    g_sensor_delay_ui = 2;
    g_sensor_delay_normal = 3;
}

void m2_dispatch_sensor_samples(jnivm::ENV *env) {
    if (!env) return;
    auto provider = m2_runtime_state().poll_sensor_sample;
    if (!provider) return;

    std::vector<SensorListenerEntry> snapshot;
    {
        std::lock_guard<std::mutex> lock(g_sensor_mtx);
        if (g_sensor_listeners.empty()) return;
        /* Drop listeners whose Java-side references are gone (Android holds
         * listeners weakly via WeakReference). */
        g_sensor_listeners.erase(
            std::remove_if(g_sensor_listeners.begin(), g_sensor_listeners.end(),
                           [](const SensorListenerEntry &e) { return e.listener.expired(); }),
            g_sensor_listeners.end());
        if (g_sensor_listeners.empty()) return;
        snapshot = g_sensor_listeners;
    }
    JNIEnv *jenv = env->GetJNIEnv();
    if (!jenv) return;

    for (size_t i = 0; i < snapshot.size(); i++) {
        const jint sensor_type = snapshot[i].sensor_type;
        bool seen = false;
        for (size_t j = 0; j < i; j++) {
            if (snapshot[j].sensor_type == sensor_type) {
                seen = true;
                break;
            }
        }
        if (seen) continue;

        /* Skip polling when every listener for this type has already been
         * unregistered earlier in this pass. */
        bool any_registered = false;
        {
            std::lock_guard<std::mutex> lock(g_sensor_mtx);
            for (const SensorListenerEntry &entry : snapshot) {
                if (entry.sensor_type != sensor_type) continue;
                for (const SensorListenerEntry &cur : g_sensor_listeners) {
                    if (cur.id == entry.id) {
                        any_registered = true;
                        break;
                    }
                }
                if (any_registered) break;
            }
        }
        if (!any_registered) continue;

        float xyz[3] = {0.0f, 0.0f, 0.0f};
        int64_t ts_ns = 0;
        if (!provider(sensor_type, xyz, &ts_ns)) continue;

        std::shared_ptr<JavaSensorEvent> event;
        try {
            auto sensor = snapshot[i].sensor;
            if (!sensor) sensor = create_sensor(env, sensor_type);
            event = make_jobj<JavaSensorEvent>(env, "android/hardware/SensorEvent");
            event->sensor = std::move(sensor);
            event->accuracy = 3; /* SENSOR_STATUS_ACCURACY_HIGH */
            event->timestamp = (jlong)ts_ns;
            event->values = std::make_shared<jnivm::Array<jfloat>>(3);
            event->values->clazz = env->GetClass("[F");
            jfloat *vals = event->values->getArray();
            if (vals) {
                vals[0] = xyz[0];
                vals[1] = xyz[1];
                vals[2] = xyz[2];
            }
        } catch (const std::exception &ex) {
            std::fprintf(stderr, "[M2] Failed to build SensorEvent: %s\n", ex.what());
            clear_pending_jni_exception(jenv, "sensorEvent");
            continue;
        } catch (...) {
            std::fprintf(stderr, "[M2] Failed to build SensorEvent: unknown exception\n");
            clear_pending_jni_exception(jenv, "sensorEvent");
            continue;
        }

        for (const SensorListenerEntry &entry : snapshot) {
            if (entry.sensor_type != sensor_type) continue;
            auto listener = entry.listener.lock();
            if (!listener) continue;
            {
                /* An earlier callback in this pass may have unregistered this
                 * listener; re-check the live registry before invoking. */
                std::lock_guard<std::mutex> lock(g_sensor_mtx);
                bool still_registered = false;
                for (const SensorListenerEntry &cur : g_sensor_listeners) {
                    if (cur.id == entry.id) {
                        still_registered = true;
                        break;
                    }
                }
                if (!still_registered) continue;
            }
            jenv->PushLocalFrame(16);
            try {
                auto cl = listener->getClassInternal(env);
                auto m = find_method_relaxed(env, cl, "onSensorChanged",
                                             "(Landroid/hardware/SensorEvent;)V", JNI_FALSE);
                if (m) {
                    (void)m->invoke(*jenv, listener.get(), event);
                }
            } catch (const std::exception &ex) {
                std::fprintf(stderr, "[M2] Sensor listener threw: %s\n", ex.what());
            } catch (...) {
                std::fprintf(stderr, "[M2] Sensor listener threw unknown exception\n");
            }
            clear_pending_jni_exception(jenv, "onSensorChanged");
            jenv->PopLocalFrame(nullptr);
        }
    }
}
