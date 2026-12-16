#ifndef TALOS_EGL_COMMON_H
#define TALOS_EGL_COMMON_H

#include "loader/so_util.h"

#include <stddef.h>
#include <stdint.h>

/*
 * EGL backend seam shared by the M1 stub, M2 headless and M3 live tables.
 * Numeric defaults and EGL sentinels live in loader/talos_defaults.h; this
 * header only describes how a backend exposes its symbol table.
 */
typedef struct {
    const char *name;
    const so_default_dynlib *(*get_entries)(size_t *out_count);
    uintptr_t (*lookup)(const char *name);
    void (*reset_counters)(void);
} egl_backend_desc_t;

#endif /* TALOS_EGL_COMMON_H */
