#include "loader/abi_bionic.h"
#include "loader/m2_runtime.h"

#include <pthread.h>
#include <stdio.h>

typedef uintptr_t (ABI_SOFTFP *il2cpp_init_fn)(const char *domain_name);
typedef void (ABI_SOFTFP *gc_add_roots_fn)(void *low, void *high);
typedef int (ABI_SOFTFP *gc_roots_present_fn)(void *addr);
typedef size_t (ABI_SOFTFP *gc_get_heap_size_fn)(void);
typedef void (ABI_SOFTFP *il2cpp_gc_collect_fn)(int max_generations);

static il2cpp_init_fn      g_real_il2cpp_init = NULL;
static gc_add_roots_fn     g_gc_add_roots = NULL;
static gc_roots_present_fn g_gc_roots_present = NULL;
static gc_get_heap_size_fn g_gc_get_heap_size = NULL;
static il2cpp_gc_collect_fn g_il2cpp_gc_collect = NULL;

static volatile int g_gc_initialized = 0;
static volatile int g_roots_registered = 0;
static pthread_mutex_t g_gc_mtx = PTHREAD_MUTEX_INITIALIZER;

static void register_all_module_rw_roots(void) {
    if (!g_gc_add_roots) {
        return;
    }
    int count = 0;
    for (so_module *m = so_first_module(); m != NULL; m = m->next) {
        for (size_t i = 0; i < m->rw_region_count; i++) {
            uintptr_t start = m->rw_regions[i].start;
            uintptr_t end = m->rw_regions[i].end;
            if (start < end) {
                if (!g_gc_roots_present || g_gc_roots_present((void *)start) == 0) {
                    g_gc_add_roots((void *)start, (void *)end);
                    count++;
                }
            }
        }
    }
    printf("[GC] Registered %d module RW static root range(s) with Boehm GC\n", count);
    __sync_synchronize();
    g_roots_registered = 1;
}

static ABI_SOFTFP uintptr_t gc_hook_il2cpp_init(const char *domain_name) {
    printf("[GC] Intercepted il2cpp_init(\"%s\")\n", domain_name ? domain_name : "(null)");
    uintptr_t ret = 0;
    if (g_real_il2cpp_init) {
        ret = g_real_il2cpp_init(domain_name);
    }
    pthread_mutex_lock(&g_gc_mtx);
    if (!g_roots_registered) {
        register_all_module_rw_roots();
    }
    __sync_synchronize();
    g_gc_initialized = 1;
    pthread_mutex_unlock(&g_gc_mtx);
    return ret;
}

static uintptr_t il2cpp_init_interposer(uintptr_t real_addr) {
    pthread_mutex_lock(&g_gc_mtx);
    if (!g_real_il2cpp_init && real_addr != 0) {
        g_real_il2cpp_init = (il2cpp_init_fn)real_addr;
    }
    pthread_mutex_unlock(&g_gc_mtx);
    return (uintptr_t)gc_hook_il2cpp_init;
}

int gc_bridge_init(so_module *il2cpp_mod) {
    if (!il2cpp_mod) {
        return -1;
    }
    pthread_mutex_lock(&g_gc_mtx);
    g_gc_initialized = 0;
    g_roots_registered = 0;
    g_real_il2cpp_init = (il2cpp_init_fn)so_symbol(il2cpp_mod, "il2cpp_init");
    g_gc_add_roots = (gc_add_roots_fn)so_symbol(il2cpp_mod, "GC_add_roots");
    g_gc_roots_present = (gc_roots_present_fn)so_symbol(il2cpp_mod, "GC_roots_present");
    g_gc_get_heap_size = (gc_get_heap_size_fn)so_symbol(il2cpp_mod, "GC_get_heap_size");
    g_il2cpp_gc_collect = (il2cpp_gc_collect_fn)so_symbol(il2cpp_mod, "il2cpp_gc_collect");
    pthread_mutex_unlock(&g_gc_mtx);

    if (!g_real_il2cpp_init || !g_gc_add_roots || !g_gc_roots_present ||
        !g_gc_get_heap_size || !g_il2cpp_gc_collect) {
        fprintf(stderr, "[GC] FAIL: missing required IL2CPP/Boehm GC exports\n");
        return -1;
    }
    if (abi_dlsym_register_interposer("il2cpp_init", il2cpp_init_interposer) != 0) {
        fprintf(stderr, "[GC] FAIL: unable to register dlsym interposer for il2cpp_init\n");
        return -1;
    }
    return 0;
}

void gc_bridge_shutdown(void) {
    pthread_mutex_lock(&g_gc_mtx);
    g_real_il2cpp_init = NULL;
    g_gc_add_roots = NULL;
    g_gc_roots_present = NULL;
    g_gc_get_heap_size = NULL;
    g_il2cpp_gc_collect = NULL;
    g_gc_initialized = 0;
    g_roots_registered = 0;
    /* Drop interposer hooks that point into guest code; cxa atexit entries are
     * purged separately by the loader on module unload. */
    abi_dlsym_clear_interposers();
    pthread_mutex_unlock(&g_gc_mtx);
    __sync_synchronize();
}

int gc_bridge_is_initialized(void) {
    __sync_synchronize();
    return g_gc_initialized;
}

int gc_bridge_verify_roots_and_collect(void) {
    if (!gc_bridge_is_initialized()) {
        fprintf(stderr, "[GC] FAIL: il2cpp_init has not executed\n");
        return -1;
    }

    int checked = 0;
    for (so_module *m = so_first_module(); m != NULL; m = m->next) {
        for (size_t i = 0; i < m->rw_region_count; i++) {
            uintptr_t start = m->rw_regions[i].start;
            uintptr_t end = m->rw_regions[i].end;
            if (start < end) {
                if (g_gc_roots_present((void *)start) == 0) {
                    fprintf(stderr, "[GC] FAIL: RW root missing for %s [0x%lx..0x%lx)\n",
                            m->name, (unsigned long)start, (unsigned long)end);
                    return -1;
                }
                checked++;
            }
        }
    }

    size_t heap_before = g_gc_get_heap_size();
    printf("[GC] Running full Boehm GC stop-the-world cycle (checked=%d roots, heap=%zu bytes)...\n",
           checked, heap_before);
    g_il2cpp_gc_collect(0);
    size_t heap_after = g_gc_get_heap_size();
    printf("[GC] Boehm GC stop-the-world cycle completed cleanly (heap_after=%zu bytes)\n",
           heap_after);
    if (checked <= 0 || heap_after == 0) {
        return -1;
    }
    return 0;
}
