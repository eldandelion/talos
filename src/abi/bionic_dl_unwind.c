#include "loader/abi_functions.h"
#include "loader/so_util.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static __thread char g_last_dlerror[256];
static __thread char g_ret_dlerror[256];

static void set_dlerror(const char *msg) {
    snprintf(g_last_dlerror, sizeof(g_last_dlerror), "%s", msg ? msg : "");
}

/* Synthetic handles for virtualized Android system libraries */
#define HANDLE_RTLD_MAIN     ((void *)(uintptr_t)1)
#define HANDLE_LIBOPENSLES   ((void *)(uintptr_t)2)
#define HANDLE_LIBEGL        ((void *)(uintptr_t)3)
#define HANDLE_LIBGLESV2     ((void *)(uintptr_t)4)
#define HANDLE_LIBSYSTEM     ((void *)(uintptr_t)5)

#define MAX_DLSYM_INTERPOSERS 16

typedef struct {
    char                   symbol[128];
    so_dlsym_interposer_fn fn;
} dlsym_interposer_entry;

static dlsym_interposer_entry g_interposers[MAX_DLSYM_INTERPOSERS];
static size_t g_interposer_count = 0;
static so_gles_resolver_fn g_gles_resolver = NULL;
static so_gles_resolver_fn g_opensl_resolver = NULL;
static pthread_mutex_t g_interposer_mtx = PTHREAD_MUTEX_INITIALIZER;

ABI_HIDDEN int abi_dlsym_register_interposer(const char *symbol, so_dlsym_interposer_fn fn) {
    if (!symbol || !*symbol || !fn) return -1;
    pthread_mutex_lock(&g_interposer_mtx);
    for (size_t i = 0; i < g_interposer_count; i++) {
        if (strcmp(g_interposers[i].symbol, symbol) == 0) {
            g_interposers[i].fn = fn;
            pthread_mutex_unlock(&g_interposer_mtx);
            return 0;
        }
    }
    if (g_interposer_count >= MAX_DLSYM_INTERPOSERS) {
        pthread_mutex_unlock(&g_interposer_mtx);
        return -1;
    }
    snprintf(g_interposers[g_interposer_count].symbol,
             sizeof(g_interposers[g_interposer_count].symbol), "%s", symbol);
    g_interposers[g_interposer_count].fn = fn;
    g_interposer_count++;
    pthread_mutex_unlock(&g_interposer_mtx);
    return 0;
}

ABI_HIDDEN void abi_dlsym_clear_interposers(void) {
    pthread_mutex_lock(&g_interposer_mtx);
    g_interposer_count = 0;
    pthread_mutex_unlock(&g_interposer_mtx);
}

ABI_HIDDEN void abi_dlsym_set_gles_resolver(so_gles_resolver_fn fn) {
    pthread_mutex_lock(&g_interposer_mtx);
    g_gles_resolver = fn;
    pthread_mutex_unlock(&g_interposer_mtx);
}

ABI_HIDDEN void abi_dlsym_set_opensl_resolver(so_gles_resolver_fn fn) {
    pthread_mutex_lock(&g_interposer_mtx);
    g_opensl_resolver = fn;
    pthread_mutex_unlock(&g_interposer_mtx);
}

static uintptr_t apply_interposer(const char *symbol, uintptr_t real_addr) {
    if (!real_addr || !symbol) return real_addr;
    so_dlsym_interposer_fn hook = NULL;
    pthread_mutex_lock(&g_interposer_mtx);
    for (size_t i = 0; i < g_interposer_count; i++) {
        if (strcmp(g_interposers[i].symbol, symbol) == 0) {
            hook = g_interposers[i].fn;
            break;
        }
    }
    pthread_mutex_unlock(&g_interposer_mtx);
    return hook ? hook(real_addr) : real_addr;
}

ABI_HIDDEN void *abi_dlopen(const char *filename, int flags) {
    (void)flags;
    if (!filename || !*filename) {
        return HANDLE_RTLD_MAIN;
    }
    so_module *m = so_find_module(filename);
    if (m) {
        return (void *)m;
    }
    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    if (strcmp(base, "libEGL.so") == 0) return HANDLE_LIBEGL;
    if (strcmp(base, "libGLESv2.so") == 0 || strcmp(base, "libGLESv3.so") == 0 ||
        strcmp(base, "libGLESv1_CM.so") == 0) {
        return HANDLE_LIBGLESV2;
    }
    if (strcmp(base, "libc.so") == 0 || strcmp(base, "libm.so") == 0 ||
        strcmp(base, "libdl.so") == 0 || strcmp(base, "liblog.so") == 0 ||
        strcmp(base, "libandroid.so") == 0 || strcmp(base, "libz.so") == 0 ||
        strcmp(base, "libstdc++.so") == 0) {
        return HANDLE_LIBSYSTEM;
    }
    if (strcmp(base, "libOpenSLES.so") == 0) {
        pthread_mutex_lock(&g_interposer_mtx);
        so_gles_resolver_fn osl_fn = g_opensl_resolver;
        pthread_mutex_unlock(&g_interposer_mtx);
        if (osl_fn) {
            return HANDLE_LIBOPENSLES;
        }
        set_dlerror("libOpenSLES.so disabled / not initialized");
        return NULL;
    }
    set_dlerror("dlopen target not loaded in so_util");
    fprintf(stderr, "[abi_dlopen] Unhandled dlopen(\"%s\", 0x%x)\n", filename, flags);
    return NULL;
}

ABI_HIDDEN uintptr_t abi_dlsym_lookup_external(const char *symbol) {
    if (!symbol || !*symbol) return 0;
    if (strncmp(symbol, "gl", 2) == 0 || strncmp(symbol, "egl", 3) == 0) {
        pthread_mutex_lock(&g_interposer_mtx);
        so_gles_resolver_fn gles_fn = g_gles_resolver;
        pthread_mutex_unlock(&g_interposer_mtx);
        if (gles_fn) {
            uintptr_t fn = gles_fn(symbol);
            if (fn) return apply_interposer(symbol, fn);
        }
    }
    if (strncmp(symbol, "sl", 2) == 0 || strncmp(symbol, "SL_IID_", 7) == 0) {
        pthread_mutex_lock(&g_interposer_mtx);
        so_gles_resolver_fn osl_fn = g_opensl_resolver;
        pthread_mutex_unlock(&g_interposer_mtx);
        if (osl_fn) {
            uintptr_t fn = osl_fn(symbol);
            if (fn) return apply_interposer(symbol, fn);
        }
    }
    return 0;
}

ABI_HIDDEN void *abi_dlsym(void *handle, const char *symbol) {
    if (!symbol) {
        set_dlerror("dlsym NULL symbol");
        return NULL;
    }

    if (handle == BIONIC_RTLD_DEFAULT || handle == HANDLE_RTLD_MAIN || handle == NULL) {
        if (strncmp(symbol, "gl", 2) == 0) {
            pthread_mutex_lock(&g_interposer_mtx);
            so_gles_resolver_fn gles_fn = g_gles_resolver;
            pthread_mutex_unlock(&g_interposer_mtx);
            if (gles_fn) {
                uintptr_t fn = gles_fn(symbol);
                if (fn) return (void *)apply_interposer(symbol, fn);
            }
        } else if (strncmp(symbol, "sl", 2) == 0 || strncmp(symbol, "SL_IID_", 7) == 0) {
            pthread_mutex_lock(&g_interposer_mtx);
            so_gles_resolver_fn osl_fn = g_opensl_resolver;
            pthread_mutex_unlock(&g_interposer_mtx);
            if (osl_fn) {
                uintptr_t fn = osl_fn(symbol);
                if (fn) return (void *)apply_interposer(symbol, fn);
            }
        }
        uintptr_t fn = talos_lookup_dynlib(symbol);
        if (fn) return (void *)apply_interposer(symbol, fn);
        fn = so_symbol_global(symbol);
        if (fn) return (void *)apply_interposer(symbol, fn);
        set_dlerror("symbol not found in RTLD_DEFAULT");
        return NULL;
    }

    if (handle == BIONIC_RTLD_NEXT) {
        uintptr_t fn = so_symbol_global(symbol);
        if (fn) return (void *)apply_interposer(symbol, fn);
        fn = talos_lookup_dynlib(symbol);
        if (fn) return (void *)apply_interposer(symbol, fn);
        set_dlerror("symbol not found in RTLD_NEXT");
        return NULL;
    }

    if (handle == HANDLE_LIBEGL) {
        if (strncmp(symbol, "egl", 3) == 0) {
            uintptr_t fn = talos_lookup_dynlib(symbol);
            if (fn) return (void *)fn;
        }
        set_dlerror("symbol not found in virtualized libEGL");
        return NULL;
    }

    if (handle == HANDLE_LIBGLESV2) {
        if (strncmp(symbol, "gl", 2) == 0) {
            pthread_mutex_lock(&g_interposer_mtx);
            so_gles_resolver_fn gles_fn = g_gles_resolver;
            pthread_mutex_unlock(&g_interposer_mtx);
            uintptr_t fn = gles_fn ? gles_fn(symbol) : talos_lookup_dynlib(symbol);
            if (fn) return (void *)fn;
        }
        set_dlerror("symbol not found in virtualized libGLESv2");
        return NULL;
    }

    if (handle == HANDLE_LIBOPENSLES) {
        pthread_mutex_lock(&g_interposer_mtx);
        so_gles_resolver_fn osl_fn = g_opensl_resolver;
        pthread_mutex_unlock(&g_interposer_mtx);
        uintptr_t fn = osl_fn ? osl_fn(symbol) : 0;
        if (fn) return (void *)apply_interposer(symbol, fn);
        set_dlerror("symbol not found in virtualized libOpenSLES");
        return NULL;
    }

    if (handle == HANDLE_LIBSYSTEM) {
        uintptr_t fn = talos_lookup_dynlib(symbol);
        if (fn) return (void *)fn;
        set_dlerror("symbol not found in virtualized system handle");
        return NULL;
    }

    if (!so_is_loaded_module(handle)) {
        set_dlerror("invalid dlopen handle");
        return NULL;
    }
    uintptr_t addr = so_symbol((const so_module *)handle, symbol);
    if (!addr) {
        set_dlerror("symbol not found in module");
        return NULL;
    }
    return (void *)apply_interposer(symbol, addr);
}

ABI_HIDDEN int abi_dlclose(void *handle) {
    (void)handle;
    return 0;
}

ABI_HIDDEN const char *abi_dlerror(void) {
    if (g_last_dlerror[0] == '\0') {
        return NULL;
    }
    snprintf(g_ret_dlerror, sizeof(g_ret_dlerror), "%s", g_last_dlerror);
    g_last_dlerror[0] = '\0';
    return g_ret_dlerror;
}

/* Public interposer for ARM32 C++ exception unwinding (host libgcc_s + guest .so) */
__attribute__((visibility("default")))
uintptr_t __gnu_Unwind_Find_exidx(uintptr_t pc, int *pcount) {
    uintptr_t ex = so_find_exidx(pc, pcount);
    if (ex != 0) {
        return ex;
    }
    typedef uintptr_t (*next_fn_t)(uintptr_t, int *);
    next_fn_t next_fn = (next_fn_t)dlsym(RTLD_NEXT, "__gnu_Unwind_Find_exidx");
    if (next_fn) {
        return next_fn(pc, pcount);
    }
    if (pcount) {
        *pcount = 0;
    }
    return 0;
}

ABI_HIDDEN uintptr_t abi___gnu_Unwind_Find_exidx(uintptr_t pc, int *pcount) {
    return __gnu_Unwind_Find_exidx(pc, pcount);
}

ABI_HIDDEN long abi_sysconf(int name) {
    switch (name) {
        case BIONIC_SC_ARG_MAX:          return sysconf(_SC_ARG_MAX);
        case BIONIC_SC_CHILD_MAX:        return sysconf(_SC_CHILD_MAX);
        case BIONIC_SC_CLK_TCK:          return sysconf(_SC_CLK_TCK);
        case BIONIC_SC_OPEN_MAX:         return sysconf(_SC_OPEN_MAX);
        case BIONIC_SC_PAGESIZE:
        case BIONIC_SC_PAGE_SIZE:        return sysconf(_SC_PAGESIZE);
        case BIONIC_SC_TIMERS:           return sysconf(_SC_TIMERS);
        case BIONIC_SC_GETGR_R_SIZE_MAX: return sysconf(_SC_GETGR_R_SIZE_MAX);
        case BIONIC_SC_GETPW_R_SIZE_MAX: return sysconf(_SC_GETPW_R_SIZE_MAX);
        case BIONIC_SC_NPROCESSORS_CONF: return sysconf(_SC_NPROCESSORS_CONF);
        case BIONIC_SC_NPROCESSORS_ONLN: return sysconf(_SC_NPROCESSORS_ONLN);
        case BIONIC_SC_PHYS_PAGES:       return sysconf(_SC_PHYS_PAGES);
        case BIONIC_SC_AVPHYS_PAGES:     return sysconf(_SC_AVPHYS_PAGES);
        case BIONIC_SC_MONOTONIC_CLOCK:  return sysconf(_SC_MONOTONIC_CLOCK);
        default:
            fprintf(stderr, "[abi_sysconf] Unmapped Bionic sysconf(%d)\n", name);
            errno = EINVAL;
            return -1;
    }
}

/* --------------------------------------------------------------------------
 * Per-DSO __cxa_atexit / __aeabi_atexit / __cxa_finalize
 * -------------------------------------------------------------------------- */
#define MAX_CXA_ATEXIT 2048

typedef struct {
    void (*func)(void *);
    void *arg;
    void *dso_handle;
    int   active;
} cxa_dtor_entry;

static cxa_dtor_entry g_cxa_dtors[MAX_CXA_ATEXIT];
static size_t g_cxa_dtor_count = 0;
static pthread_mutex_t g_cxa_mtx = PTHREAD_MUTEX_INITIALIZER;

ABI_HIDDEN int abi___cxa_atexit(void (*func)(void *), void *arg, void *dso_handle) {
    if (!func) return -1;
    pthread_mutex_lock(&g_cxa_mtx);
    if (g_cxa_dtor_count >= MAX_CXA_ATEXIT) {
        pthread_mutex_unlock(&g_cxa_mtx);
        return -1;
    }
    g_cxa_dtors[g_cxa_dtor_count++] = (cxa_dtor_entry){func, arg, dso_handle, 1};
    pthread_mutex_unlock(&g_cxa_mtx);
    return 0;
}

ABI_HIDDEN int abi___aeabi_atexit(void *arg, void (*func)(void *), void *dso_handle) {
    return abi___cxa_atexit(func, arg, dso_handle);
}

ABI_HIDDEN void abi___cxa_finalize(void *dso_handle) {
    pthread_mutex_lock(&g_cxa_mtx);
    for (size_t i = g_cxa_dtor_count; i > 0; i--) {
        cxa_dtor_entry *e = &g_cxa_dtors[i - 1];
        if (e->active && (!dso_handle || e->dso_handle == dso_handle)) {
            void (*fn)(void *) = e->func;
            void *arg = e->arg;
            e->active = 0;
            pthread_mutex_unlock(&g_cxa_mtx);
            fn(arg);
            pthread_mutex_lock(&g_cxa_mtx);
        }
    }
    pthread_mutex_unlock(&g_cxa_mtx);
}

#define CXA_PURGE_BATCH 32
#define CXA_PURGE_MAX_PASSES 4

typedef struct {
    void (*func)(void *);
    void *arg;
} cxa_dtor_call;

static int cxa_dtor_in_range(const cxa_dtor_entry *e, uintptr_t lo, uintptr_t hi) {
    uintptr_t handle = (uintptr_t)e->dso_handle;
    uintptr_t func = (uintptr_t)e->func;
    return (handle >= lo && handle < hi) || (func >= lo && func < hi);
}

/* Compact active entries toward the front and clear the vacated tail so
 * concurrent or reentrant readers never see stale copies of retired entries.
 * Caller holds g_cxa_mtx. */
static void cxa_atexit_compact_locked(void) {
    size_t old_count = g_cxa_dtor_count;
    size_t live = 0;
    for (size_t i = 0; i < old_count; i++) {
        if (g_cxa_dtors[i].active) {
            if (live != i) {
                g_cxa_dtors[live] = g_cxa_dtors[i];
            }
            live++;
        }
    }
    if (live < old_count) {
        memset(&g_cxa_dtors[live], 0, (old_count - live) * sizeof(g_cxa_dtors[0]));
    }
    g_cxa_dtor_count = live;
}

/* One drain pass: snapshot matching entries in small batches under g_cxa_mtx
 * and invoke them outside the lock in reverse registration order. The per-pass
 * budget (registry size at pass start) bounds invocations even if a destructor
 * keeps re-registering new in-range entries. Returns the number of destructors
 * invoked. */
static int cxa_atexit_purge_pass(uintptr_t lo, uintptr_t hi) {
    pthread_mutex_lock(&g_cxa_mtx);
    size_t budget = g_cxa_dtor_count;
    pthread_mutex_unlock(&g_cxa_mtx);

    int invoked = 0;
    while ((size_t)invoked < budget) {
        cxa_dtor_call calls[CXA_PURGE_BATCH];
        size_t want = budget - (size_t)invoked;
        if (want > CXA_PURGE_BATCH) {
            want = CXA_PURGE_BATCH;
        }
        size_t call_count = 0;

        pthread_mutex_lock(&g_cxa_mtx);
        for (size_t i = g_cxa_dtor_count; i > 0 && call_count < want; i--) {
            cxa_dtor_entry *e = &g_cxa_dtors[i - 1];
            if (!e->active || !cxa_dtor_in_range(e, lo, hi)) {
                continue;
            }
            calls[call_count].func = e->func;
            calls[call_count].arg = e->arg;
            call_count++;
            e->active = 0;
        }
        if (call_count > 0) {
            cxa_atexit_compact_locked();
        }
        pthread_mutex_unlock(&g_cxa_mtx);

        if (call_count == 0) {
            break;
        }
        /* Guest destructors run outside the lock, in reverse registration order. */
        for (size_t i = 0; i < call_count; i++) {
            calls[i].func(calls[i].arg);
        }
        invoked += (int)call_count;
    }
    return invoked;
}

/* Run and retire every active destructor whose handle or function pointer lies
 * in [lo, hi); used by so_unload() before a module's pages are unmapped.
 * Destructors run outside the lock; the registry is re-scanned after them so
 * entries registered during a callback are also retired before unmapping.
 * Returns the number of destructors invoked. */
ABI_HIDDEN int abi_cxa_atexit_purge_range(uintptr_t lo, uintptr_t hi) {
    if (lo >= hi) return 0;

    int total = 0;
    for (int pass = 0; pass < CXA_PURGE_MAX_PASSES; pass++) {
        int n = cxa_atexit_purge_pass(lo, hi);
        total += n;
        if (n == 0) {
            return total;
        }
    }

    /* A destructor kept re-registering in-range entries: retire the rest
     * without invoking them so no stale entry survives into unmapped pages. */
    pthread_mutex_lock(&g_cxa_mtx);
    for (size_t i = g_cxa_dtor_count; i > 0; i--) {
        cxa_dtor_entry *e = &g_cxa_dtors[i - 1];
        if (e->active && cxa_dtor_in_range(e, lo, hi)) {
            e->active = 0;
        }
    }
    cxa_atexit_compact_locked();
    pthread_mutex_unlock(&g_cxa_mtx);
    return total;
}
