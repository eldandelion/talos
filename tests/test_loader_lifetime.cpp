#include "loader/abi_functions.h"
#include "loader/m2_runtime.h"
#include "loader/so_util.h"
#include "test_util.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static int g_fini_order[8];
static int g_fini_count = 0;

static void rec_fini(int id) {
    if (g_fini_count < 8) {
        g_fini_order[g_fini_count++] = id;
    }
}

static void fini_one(void) { rec_fini(1); }
static void fini_two(void) { rec_fini(2); }
static void fini_three(void) { rec_fini(3); }
static void fini_dt(void) { rec_fini(4); }

static int g_in_range_runs = 0;
static int g_out_of_range_runs = 0;
static int g_by_func_runs = 0;
static int g_null_handle_runs = 0;
static int g_bulk_runs = 0;

static void dtor_in_range(void *arg) {
    (void)arg;
    g_in_range_runs++;
}

static void dtor_out_of_range(void *arg) {
    (void)arg;
    g_out_of_range_runs++;
}

static void dtor_by_func(void *arg) {
    (void)arg;
    g_by_func_runs++;
}

static void dtor_null_handle(void *arg) {
    (void)arg;
    g_null_handle_runs++;
}

static void dtor_bulk(void *arg) {
    (void)arg;
    g_bulk_runs++;
}

static int g_purge_order[8];
static int g_purge_count = 0;
static int g_reregistered_runs = 0;
static int g_selfreregister_runs = 0;

static void purge_first(void *arg) {
    (void)arg;
    if (g_purge_count < 8) g_purge_order[g_purge_count++] = 1;
}

static void purge_second(void *arg) {
    (void)arg;
    if (g_purge_count < 8) g_purge_order[g_purge_count++] = 2;
}

static void dtor_reregister_inner(void *arg) {
    (void)arg;
    g_reregistered_runs++;
}

static void dtor_reregister_outer(void *arg) {
    (void)arg;
    /* Registering an in-range destructor from a destructor must not leave a
     * stale entry behind after the purge completes. */
    abi___cxa_atexit(dtor_reregister_inner, nullptr, (void *)(uintptr_t)0x5500);
}

static void dtor_selfreregister(void *arg) {
    (void)arg;
    g_selfreregister_runs++;
    abi___cxa_atexit(dtor_selfreregister, nullptr, (void *)(uintptr_t)0x6500);
}

static void *guest_thread_noop(void *arg) {
    (void)arg;
    return nullptr;
}

static uintptr_t noop_interposer(uintptr_t real_addr) {
    return real_addr;
}

static uintptr_t fake_interposer(uintptr_t real_addr) {
    (void)real_addr;
    return (uintptr_t)0x1234;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

static void test_so_unload_runs_finalizers_in_reverse(void) {
    uintptr_t fini[3] = {
        reinterpret_cast<uintptr_t>(&fini_one),
        reinterpret_cast<uintptr_t>(&fini_two),
        reinterpret_cast<uintptr_t>(&fini_three),
    };
    so_module m;
    std::memset(&m, 0, sizeof(m));
    m.fini_array = fini;
    m.fini_array_count = 3;
    m.fini_func = fini_dt;
    m.initialized = 1;

    g_fini_count = 0;
    so_unload(&m);

    /* DT_FINI_ARRAY runs in reverse, then DT_FINI; no mapping to unmap here. */
    TEST_CHECK(g_fini_count == 4);
    TEST_CHECK(g_fini_order[0] == 3);
    TEST_CHECK(g_fini_order[1] == 2);
    TEST_CHECK(g_fini_order[2] == 1);
    TEST_CHECK(g_fini_order[3] == 4);

    /* so_unload() zeroes the module, so a second call runs nothing. */
    so_unload(&m);
    TEST_CHECK(g_fini_count == 4);
    TEST_CHECK(m.fini_array == nullptr);
    TEST_CHECK(m.fini_func == nullptr);

    /* NULL arguments are no-ops. */
    so_run_fini(nullptr);
    so_unload(nullptr);
}

static void test_so_run_fini_skips_invalid_slots(void) {
    uintptr_t fini[4] = {
        reinterpret_cast<uintptr_t>(&fini_one),
        0,
        (uintptr_t)-1,
        reinterpret_cast<uintptr_t>(&fini_two),
    };
    so_module m;
    std::memset(&m, 0, sizeof(m));
    m.fini_array = fini;
    m.fini_array_count = 4;
    m.initialized = 1;

    g_fini_count = 0;
    so_run_fini(&m);
    TEST_CHECK(g_fini_count == 2);
    TEST_CHECK(g_fini_order[0] == 2);
    TEST_CHECK(g_fini_order[1] == 1);

    /* A finalized module does not run its finalizers again. */
    so_run_fini(&m);
    TEST_CHECK(g_fini_count == 2);
}

static void test_so_run_fini_requires_initialized(void) {
    uintptr_t fini[1] = { reinterpret_cast<uintptr_t>(&fini_one) };
    so_module m;
    std::memset(&m, 0, sizeof(m));
    m.fini_array = fini;
    m.fini_array_count = 1;
    m.fini_func = fini_dt;

    /* Never reached so_initialize(): DT_FINI/DT_FINI_ARRAY must not run. */
    g_fini_count = 0;
    so_unload(&m);
    TEST_CHECK(g_fini_count == 0);
    TEST_CHECK(m.initialized == 0);
}

static void test_cxa_atexit_purge_range(void) {
    g_in_range_runs = 0;
    g_out_of_range_runs = 0;
    g_by_func_runs = 0;
    g_null_handle_runs = 0;

    /* Handle inside the purged range. */
    TEST_CHECK(abi___cxa_atexit(dtor_in_range, nullptr, (void *)(uintptr_t)0x1500) == 0);
    /* Handle outside the purged range. */
    TEST_CHECK(abi___cxa_atexit(dtor_out_of_range, nullptr, (void *)(uintptr_t)0x3500) == 0);
    /* NULL handle, matched only via its in-range function pointer. */
    TEST_CHECK(abi___cxa_atexit(dtor_by_func, nullptr, nullptr) == 0);
    /* NULL handle, outside every fake range: must not run. */
    TEST_CHECK(abi___cxa_atexit(dtor_null_handle, nullptr, nullptr) == 0);

    TEST_CHECK(abi_cxa_atexit_purge_range(0x2000, 0x1000) == 0); /* degenerate */

    int purged = abi_cxa_atexit_purge_range(0x1000, 0x2000);
    TEST_CHECK(purged == 1);
    TEST_CHECK(g_in_range_runs == 1);
    TEST_CHECK(g_out_of_range_runs == 0);
    TEST_CHECK(g_by_func_runs == 0);
    TEST_CHECK(g_null_handle_runs == 0);

    /* A second purge over the same range runs nothing. */
    TEST_CHECK(abi_cxa_atexit_purge_range(0x1000, 0x2000) == 0);
    TEST_CHECK(g_in_range_runs == 1);

    /* Function-pointer match retires the NULL-handle entry. */
    uintptr_t fn_lo = reinterpret_cast<uintptr_t>(&dtor_by_func);
    TEST_CHECK(abi_cxa_atexit_purge_range(fn_lo, fn_lo + 1) == 1);
    TEST_CHECK(g_by_func_runs == 1);
    TEST_CHECK(abi_cxa_atexit_purge_range(fn_lo, fn_lo + 1) == 0);

    /* The out-of-range handle entry is still live and runs once when matched. */
    TEST_CHECK(abi_cxa_atexit_purge_range(0x3000, 0x4000) == 1);
    TEST_CHECK(g_out_of_range_runs == 1);
    TEST_CHECK(abi_cxa_atexit_purge_range(0x3000, 0x4000) == 0);

    /* Clean up the remaining NULL-handle entry. */
    uintptr_t null_lo = reinterpret_cast<uintptr_t>(&dtor_null_handle);
    TEST_CHECK(abi_cxa_atexit_purge_range(null_lo, null_lo + 1) == 1);
    TEST_CHECK(g_null_handle_runs == 1);
}

static void test_cxa_atexit_purge_range_reverse_order(void) {
    g_purge_count = 0;
    TEST_CHECK(abi___cxa_atexit(purge_first, nullptr, (void *)(uintptr_t)0x4100) == 0);
    TEST_CHECK(abi___cxa_atexit(purge_second, nullptr, (void *)(uintptr_t)0x4100) == 0);

    TEST_CHECK(abi_cxa_atexit_purge_range(0x4000, 0x5000) == 2);
    TEST_CHECK(g_purge_count == 2);
    TEST_CHECK(g_purge_order[0] == 2);
    TEST_CHECK(g_purge_order[1] == 1);
    TEST_CHECK(abi_cxa_atexit_purge_range(0x4000, 0x5000) == 0);
}

static void test_cxa_atexit_purge_range_reregister(void) {
    g_reregistered_runs = 0;
    TEST_CHECK(abi___cxa_atexit(dtor_reregister_outer, nullptr, (void *)(uintptr_t)0x5500) == 0);

    /* The destructor registered by the callback must run and be retired too. */
    TEST_CHECK(abi_cxa_atexit_purge_range(0x5000, 0x6000) == 2);
    TEST_CHECK(g_reregistered_runs == 1);
    TEST_CHECK(abi_cxa_atexit_purge_range(0x5000, 0x6000) == 0);
}

static void test_cxa_atexit_purge_range_bounded_reregister(void) {
    g_selfreregister_runs = 0;
    TEST_CHECK(abi___cxa_atexit(dtor_selfreregister, nullptr, (void *)(uintptr_t)0x6500) == 0);

    /* A destructor that always re-registers itself must not loop forever. */
    int purged = abi_cxa_atexit_purge_range(0x6000, 0x7000);
    TEST_CHECK(purged >= 1 && purged <= 8);
    TEST_CHECK(g_selfreregister_runs == purged);
    /* The leftover re-registered entry was retired without being invoked. */
    TEST_CHECK(abi_cxa_atexit_purge_range(0x6000, 0x7000) == 0);
    TEST_CHECK(g_selfreregister_runs == purged);
}

static void test_cxa_atexit_purge_range_compacts(void) {
    /* Fill the fixed registry to capacity with in-range entries. */
    size_t registered = 0;
    while (abi___cxa_atexit(dtor_bulk, nullptr, (void *)(uintptr_t)0x1800) == 0) {
        if (++registered > 8192) {
            TEST_CHECK(!"registry never reported full");
            break;
        }
    }
    TEST_CHECK(registered > 0);

    g_bulk_runs = 0;
    int purged = abi_cxa_atexit_purge_range(0x1000, 0x2000);
    TEST_CHECK(purged == (int)registered);
    TEST_CHECK(g_bulk_runs == (int)registered);

    /* Inactive slots must be reclaimed, otherwise registration stays full. */
    TEST_CHECK(abi___cxa_atexit(dtor_out_of_range, nullptr, (void *)(uintptr_t)0x3500) == 0);

    /* Clean up every entry left in the registry. */
    g_out_of_range_runs = 0;
    TEST_CHECK(abi_cxa_atexit_purge_range(0x3000, 0x4000) >= 1);
    TEST_CHECK(g_out_of_range_runs >= 1);
}

static void test_gc_bridge_shutdown_without_init(void) {
    TEST_CHECK(abi_dlsym_register_interposer("talos_lifetime_probe", noop_interposer) == 0);
    gc_bridge_shutdown();
    gc_bridge_shutdown();
    TEST_CHECK(gc_bridge_is_initialized() == 0);
}

static void test_gc_bridge_shutdown_clears_interposers(void) {
    /* gc_bridge_shutdown() must also drop the dlsym interposer registry. */
    TEST_CHECK(abi_dlsym_register_interposer("pthread_create", fake_interposer) == 0);
    void *hooked = abi_dlsym(BIONIC_RTLD_DEFAULT, "pthread_create");
    TEST_CHECK(reinterpret_cast<uintptr_t>(hooked) == (uintptr_t)0x1234);

    gc_bridge_shutdown();

    void *plain = abi_dlsym(BIONIC_RTLD_DEFAULT, "pthread_create");
    TEST_CHECK(plain != nullptr);
    TEST_CHECK(reinterpret_cast<uintptr_t>(plain) != (uintptr_t)0x1234);
    TEST_CHECK(abi_dlsym(BIONIC_RTLD_DEFAULT, "pthread_create") == plain);
}

static void test_pthread_active_guest_count_and_reset(void) {
    abi_pthread_reset_registry();
    TEST_CHECK(abi_pthread_active_guest_count() == 0);

    /* abi_pthread_self() creates a detached slot for the calling thread; the
     * count must not include the caller's own slot. */
    TEST_CHECK(abi_pthread_self() != 0);
    TEST_CHECK(abi_pthread_active_guest_count() == 0);

    bionic_pthread_t thread = 0;
    TEST_CHECK(abi_pthread_create(&thread, nullptr, guest_thread_noop, nullptr) == 0);
    TEST_CHECK(thread != 0);
    TEST_CHECK(abi_pthread_active_guest_count() == 1);

    void *retval = nullptr;
    TEST_CHECK(abi_pthread_join(thread, &retval) == 0);
    TEST_CHECK(abi_pthread_active_guest_count() == 0);

    abi_pthread_reset_registry();
    TEST_CHECK(abi_pthread_active_guest_count() == 0);
}

int main(void) {
    test_so_unload_runs_finalizers_in_reverse();
    test_so_run_fini_skips_invalid_slots();
    test_so_run_fini_requires_initialized();
    test_cxa_atexit_purge_range();
    test_cxa_atexit_purge_range_reverse_order();
    test_cxa_atexit_purge_range_reregister();
    test_cxa_atexit_purge_range_bounded_reregister();
    test_cxa_atexit_purge_range_compacts();
    test_gc_bridge_shutdown_without_init();
    test_gc_bridge_shutdown_clears_interposers();
    test_pthread_active_guest_count_and_reset();
    std::printf("ALL TALOS LOADER LIFETIME TESTS PASSED\n");
    return 0;
}
