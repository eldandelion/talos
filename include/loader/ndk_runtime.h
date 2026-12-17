#ifndef LOADER_NDK_RUNTIME_H
#define LOADER_NDK_RUNTIME_H

#include "loader/m2_runtime.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Configure asset sources and window dimensions for Android NDK APIs. */
void ndk_asset_manager_set_sources(const char *assets_dir, const char *apk_path);
void *ndk_asset_manager_get_default(void);

void ndk_native_window_set_size(int32_t width, int32_t height);
void *ndk_native_window_get_default(void);

/* Host-side AInputQueue lifecycle & event push bridge (M5 -> NDK). */
void *ndk_input_queue_create(void);
void  ndk_input_queue_destroy(void *queue);
int   ndk_input_queue_push(void *queue, const m2_input_event_t *ev);

/* Synthetic sensor sample provider for the NDK ASensor* runtime (M5 -> NDK).
 * Returns non-zero when a sample for sensor_type was produced; out_xyz and
 * out_timestamp_ns are written only on success. */
typedef int (*ndk_sensor_provider_fn)(int sensor_type, float out_xyz[3], int64_t *out_timestamp_ns);
void ndk_sensor_set_provider(ndk_sensor_provider_fn fn);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_NDK_RUNTIME_H */
