#include "loader/talos_engine.h"
#include "engines/talos_engine_packs.hpp"

#include <cstring>

static const talos_engine_desc_t *const k_engines[] = {
    &g_unity_engine_desc,
    &g_native_activity_engine_desc,
    &g_cocos2dx_engine_desc,
    &g_sdl_engine_desc,
};

const talos_engine_desc_t *talos_engine_find(const char *id) {
    if (!id) return nullptr;
    for (size_t i = 0; i < talos_engine_count(); i++) {
        const talos_engine_desc_t *e = k_engines[i];
        if (e && e->id && std::strcmp(e->id, id) == 0) return e;
    }
    return nullptr;
}

const talos_engine_desc_t *talos_engine_find_mode(m2_runtime_mode_t mode) {
    for (size_t i = 0; i < talos_engine_count(); i++) {
        const talos_engine_desc_t *e = k_engines[i];
        if (e && e->mode == mode) return e;
    }
    return nullptr;
}

const talos_engine_desc_t *talos_engine_find_apk_kind(apk_engine_kind_t kind) {
    if (kind == APK_ENGINE_UNKNOWN) return nullptr;
    for (size_t i = 0; i < talos_engine_count(); i++) {
        const talos_engine_desc_t *e = k_engines[i];
        if (e && e->apk_kind == kind) return e;
    }
    return nullptr;
}

const talos_engine_desc_t *talos_engine_default(void) { return &g_unity_engine_desc; }

size_t talos_engine_count(void) { return sizeof(k_engines) / sizeof(k_engines[0]); }

const talos_engine_desc_t *talos_engine_at(size_t index) {
    if (index >= talos_engine_count()) return nullptr;
    return k_engines[index];
}
