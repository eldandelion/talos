#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/jni_and_stubs.h"
#include "loader/so_util.h"

#include <errno.h>
#include <locale.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_struct_layouts(void) {
#if defined(__arm__)
    assert(sizeof(bionic_FILE) == 84);
    assert(sizeof(bionic_stat64) == 104);
    assert(sizeof(bionic_statfs) == 88);
    assert(sizeof(bionic_dirent) == 280);
    assert(sizeof(bionic_addrinfo) == 32);
    assert(sizeof(bionic_sigset_t) == 4);
    assert(sizeof(bionic_sigaction) == 16);
    assert(sizeof(bionic_pthread_mutex_t) == 4);
    assert(sizeof(bionic_pthread_cond_t) == 4);
    assert(sizeof(bionic_sem_t) == 4);
    assert(sizeof(bionic_pthread_attr_t) == 24);
    assert(sizeof(bionic_jmp_buf) == 256);
    assert(sizeof(bionic_SHA1_CTX) == 92);
#endif
    printf("[PASS] test_struct_layouts\n");
}

static void test_errno_stdio_ctype_sha1(void) {
    *abi___errno() = 42;
    assert(errno == 42);

    /* Verify __sF stride 84B routes stdin/stdout/stderr safely */
    bionic_FILE *sF = abi_bionic_sF;
    assert((uintptr_t)&sF[1] - (uintptr_t)&sF[0] == 84);
    assert((uintptr_t)&sF[2] - (uintptr_t)&sF[0] == 168);
    assert(abi_fflush(&sF[1]) == 0);
    assert(abi_fflush(&sF[2]) == 0);

    /* Verify _ctype_, _tolower_tab_, _toupper_tab_ (including \t non-printable) */
    assert((abi__ctype_ + 1)['A'] & 0x01); /* _U */
    assert((abi__ctype_ + 1)['a'] & 0x02); /* _L */
    assert((abi__ctype_ + 1)['7'] & 0x04); /* _N */
    assert(((abi__ctype_ + 1)['\t'] & 0x80) == 0); /* \t must not have _B */
    assert(((abi__ctype_ + 1)[' '] & 0x80) != 0);
    assert((abi__tolower_tab_ + 1)['Z'] == 'z');
    assert((abi__toupper_tab_ + 1)['z'] == 'Z');
    assert((abi__tolower_tab_)[-1 + 1] == -1); /* EOF entry at index 0 */

    /* Verify wide stdio routing and 4-byte mbstate_t bridge without stack smash */
    FILE *tmpf = tmpfile();
    assert(tmpf != NULL);
    assert(abi_putwc(L'X', tmpf) == (wint_t)L'X');
    rewind(tmpf);
    assert(abi_getwc(tmpf) == (wint_t)L'X');
    assert(abi_ungetwc((wint_t)L'Y', tmpf) == (wint_t)L'Y');
    assert(abi_getwc(tmpf) == (wint_t)L'Y');
    fclose(tmpf);

    struct {
        uint32_t guard1;
        bionic_mbstate_t ps;
        uint32_t guard2;
    } mb_box = {0xDEAD1111u, {{0}}, 0xBEEF2222u};
    const char *prev_loc = setlocale(LC_CTYPE, NULL);
    char saved_loc[64] = {0};
    if (prev_loc) {
        snprintf(saved_loc, sizeof(saved_loc), "%s", prev_loc);
    }
    assert(setlocale(LC_CTYPE, "C.UTF-8") != NULL);
    wchar_t wc = 0;
    /* Partial 3-byte UTF-8 sequence for U+20AC ("€" = E2 82 AC) */
    assert(abi_mbrtowc(&wc, "\xE2\x82", 2, &mb_box.ps) == (size_t)-2);
    assert(abi_mbrtowc(&wc, "\xAC", 1, &mb_box.ps) == 1 && wc == 0x20AC);
    char mb_out[8] = {0};
    assert(abi_wcrtomb(mb_out, L'A', &mb_box.ps) == 1 && mb_out[0] == 'A');
    assert(abi_wcrtomb(mb_out, (wchar_t)0x20AC, &mb_box.ps) == 3 &&
           (uint8_t)mb_out[0] == 0xE2 && (uint8_t)mb_out[1] == 0x82 && (uint8_t)mb_out[2] == 0xAC);
    if (saved_loc[0]) {
        setlocale(LC_CTYPE, saved_loc);
    }
    assert(mb_box.guard1 == 0xDEAD1111u);
    assert(mb_box.guard2 == 0xBEEF2222u);

    /* RFC 3174 test vector: SHA1("abc") = a9993e36 4706816a ba3e2571 7850c26c 9cd0d89d */
    bionic_SHA1_CTX ctx;
    uint8_t digest[20];
    static const uint8_t expected[20] = {
        0xa9,0x99,0x3e,0x36, 0x47,0x06,0x81,0x6a,
        0xba,0x3e,0x25,0x71, 0x78,0x50,0xc2,0x6c,
        0x9c,0xd0,0xd8,0x9d
    };
    abi_SHA1Init(&ctx);
    abi_SHA1Update(&ctx, (const uint8_t *)"abc", 3);
    abi_SHA1Final(digest, &ctx);
    assert(memcmp(digest, expected, 20) == 0);
    printf("[PASS] test_errno_stdio_ctype_sha1\n");
}

static void test_stat_dirent_sysconf_addrinfo(void) {
    bionic_stat64 st;
    assert(abi_stat("/etc/passwd", &st) == 0);
    assert(st.st_size > 0);

    bionic_statfs sf;
    assert(abi_statfs("/", &sf) == 0);
    assert(sf.f_bsize > 0);

    void *d = abi_opendir("/tmp");
    assert(d != NULL);
    bionic_dirent *de = abi_readdir(d);
    assert(de != NULL);
    assert(de->d_name[0] != '\0');
    assert(abi_closedir(d) == 0);

    assert(abi_sysconf(BIONIC_SC_PAGESIZE) == sysconf(_SC_PAGESIZE));
    assert(abi_sysconf(BIONIC_SC_PAGE_SIZE) == sysconf(_SC_PAGESIZE));
    assert(abi_sysconf(BIONIC_SC_NPROCESSORS_ONLN) == sysconf(_SC_NPROCESSORS_ONLN));
    assert(abi_sysconf(BIONIC_SC_PHYS_PAGES) == sysconf(_SC_PHYS_PAGES));

    /* Verify Bionic AI_*, NI_*, and EAI_* translations */
    bionic_addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = 2;    /* AF_INET */
    hints.ai_socktype = 1;  /* SOCK_STREAM */
    hints.ai_flags = BIONIC_AI_NUMERICHOST | BIONIC_AI_NUMERICSERV | BIONIC_AI_ADDRCONFIG;
    assert(abi_getaddrinfo("127.0.0.1", "80", &hints, &res) == 0);
    assert(res != NULL);
    assert(res->ai_addr != NULL);
    assert(res->ai_addrlen > 0);

    char hbuf[64] = {0}, sbuf[32] = {0};
    assert(abi_getnameinfo(res->ai_addr, (uint32_t)res->ai_addrlen,
                           hbuf, sizeof(hbuf), sbuf, sizeof(sbuf),
                           BIONIC_NI_NUMERICHOST | BIONIC_NI_NUMERICSERV) == 0);
    assert(strcmp(hbuf, "127.0.0.1") == 0);
    assert(strcmp(sbuf, "80") == 0);
    abi_freeaddrinfo(res);

    /* Non-numeric service with BIONIC_AI_NUMERICSERV should yield positive Bionic EAI_* */
    int eai = abi_getaddrinfo("127.0.0.1", "http", &hints, &res);
    assert(eai > 0);
    assert(abi_gai_strerror(eai) != NULL);
    printf("[PASS] test_stat_dirent_sysconf_addrinfo\n");
}

/* Multithreaded stress test for CAS lazy-init on static 4B Bionic mutex */
static bionic_pthread_mutex_t g_cas_mutex = {BIONIC_MUTEX_INIT_NORMAL};
static bionic_pthread_mutex_t g_rec_mutex = {BIONIC_MUTEX_INIT_RECURSIVE};
static bionic_pthread_cond_t  g_cas_cond  = {0};
static int g_shared_counter = 0;

static void *mutex_stress_worker(void *arg) {
    (void)arg;
    bionic_pthread_attr_t uninit_attr;
    /* Fill attr with poison bytes to confirm abi_pthread_getattr_np ignores prior contents */
    memset(&uninit_attr, 0xAA, sizeof(uninit_attr));
    assert(abi_pthread_getattr_np(abi_pthread_self(), &uninit_attr) == 0);
    void *sbase = NULL;
    size_t ssz = 0;
    assert(abi_pthread_attr_getstack(&uninit_attr, &sbase, &ssz) == 0);
    assert(sbase != NULL && ssz >= 16384);

    for (int i = 0; i < 25000; i++) {
        assert(abi_pthread_mutex_lock(&g_cas_mutex) == 0);
        g_shared_counter++;
        assert(abi_pthread_mutex_unlock(&g_cas_mutex) == 0);
    }
    return (void *)(uintptr_t)abi_gettid();
}

static volatile int g_once_outer = 0;
static volatile int g_once_inner = 0;
static int g_once_inner_count = 0;

static void once_inner_fn(void) {
    g_once_inner_count++;
}

static void once_outer_fn(void) {
    assert(abi_pthread_once(&g_once_inner, once_inner_fn) == 0);
}

static void *detached_exit_worker(void *arg) {
    (void)arg;
    abi_pthread_exit(NULL);
    return NULL;
}

static void test_pthread_cas_sem_cond(void) {
    assert(abi_pthread_once(&g_once_outer, once_outer_fn) == 0);
    assert(abi_pthread_once(&g_once_outer, once_outer_fn) == 0);
    assert(g_once_inner_count == 1);

    /* Detached thread & abi_pthread_detach slot-reclaim stress (> 1024 threads total!) */
    bionic_pthread_attr_t det_attr;
    abi_pthread_attr_init(&det_attr);
    abi_pthread_attr_setdetachstate(&det_attr, 1);
    for (int i = 0; i < 600; i++) {
        bionic_pthread_t th = 0;
        assert(abi_pthread_create(&th, &det_attr, detached_exit_worker, NULL) == 0);
    }
    abi_pthread_attr_destroy(&det_attr);
    for (int i = 0; i < 600; i++) {
        bionic_pthread_t th = 0;
        assert(abi_pthread_create(&th, NULL, detached_exit_worker, NULL) == 0);
        assert(abi_pthread_detach(th) == 0);
    }
    /* Brief yield so detached threads finish reclaiming slots before next batch */
    usleep(50000);

    bionic_pthread_t threads[8];
    for (int i = 0; i < 8; i++) {
        assert(abi_pthread_create(&threads[i], NULL, mutex_stress_worker, NULL) == 0);
    }
    for (int i = 0; i < 8; i++) {
        void *ret = NULL;
        assert(abi_pthread_join(threads[i], &ret) == 0);
        assert((uintptr_t)ret > 0);
    }
    assert(g_shared_counter == 8 * 25000);
    assert(abi_pthread_mutex_destroy(&g_cas_mutex) == 0);

    /* Recursive mutex check */
    assert(abi_pthread_mutex_lock(&g_rec_mutex) == 0);
    assert(abi_pthread_mutex_lock(&g_rec_mutex) == 0);
    assert(abi_pthread_mutex_unlock(&g_rec_mutex) == 0);
    assert(abi_pthread_mutex_unlock(&g_rec_mutex) == 0);
    assert(abi_pthread_mutex_destroy(&g_rec_mutex) == 0);

    /* Relative cond timedwait ETIMEDOUT check */
    bionic_pthread_mutex_t m = {0};
    struct timespec rel = {0, 2000000L}; /* 2ms */
    assert(abi_pthread_mutex_lock(&m) == 0);
    int tw = abi_pthread_cond_timedwait_relative_np(&g_cas_cond, &m, &rel);
    assert(tw == ETIMEDOUT);
    assert(abi_pthread_mutex_unlock(&m) == 0);
    assert(abi_pthread_mutex_destroy(&m) == 0);
    assert(abi_pthread_cond_destroy(&g_cas_cond) == 0);

    /* 4B sem_t wrapper flanked by guard words */
    struct {
        uint32_t guard_before;
        bionic_sem_t sem;
        uint32_t guard_after;
    } sem_box = {0xCAFEBABEu, {0}, 0xDEADBEEFu};
    assert(abi_sem_init(&sem_box.sem, 0, 1) == 0);
    assert(abi_sem_wait(&sem_box.sem) == 0);
    assert(abi_sem_post(&sem_box.sem) == 0);
    int sval = -1;
    assert(abi_sem_getvalue(&sem_box.sem, &sval) == 0 && sval == 1);
    assert(abi_sem_destroy(&sem_box.sem) == 0);
    assert(sem_box.guard_before == 0xCAFEBABEu);
    assert(sem_box.guard_after == 0xDEADBEEFu);

    printf("[PASS] test_pthread_cas_sem_cond\n");
}

static void test_sigset_sigaction_setjmp_guards(void) {
    /* Verify sigset_t (4B) and sigaction (16B) never smash adjacent stack bytes */
    struct {
        uint32_t guard1;
        bionic_sigset_t set;
        bionic_sigaction act;
        bionic_sigaction old;
        uint32_t guard2;
    } sig_box;
    sig_box.guard1 = 0x11223344u;
    sig_box.guard2 = 0x55667788u;
    sig_box.set = (1u << (SIGUSR1 - 1));
    memset(&sig_box.act, 0, sizeof(sig_box.act));
    sig_box.act._u._sa_handler = SIG_IGN;
    sig_box.act.sa_mask = sig_box.set;
    sig_box.act.sa_flags = BIONIC_SA_RESTART;

    assert(abi_sigaction(SIGUSR1, &sig_box.act, &sig_box.old) == 0);
    assert(abi_pthread_sigmask(SIG_BLOCK, &sig_box.set, NULL) == 0);
    assert(abi_pthread_sigmask(SIG_UNBLOCK, &sig_box.set, NULL) == 0);
    assert(abi_sigaction(SIGUSR1, &sig_box.old, NULL) == 0);
    assert(sig_box.guard1 == 0x11223344u);
    assert(sig_box.guard2 == 0x55667788u);

#if defined(__arm__)
    struct {
        uint32_t guard1;
        bionic_jmp_buf env;
        uint32_t guard2;
    } jmp_box;
    jmp_box.guard1 = 0xA1B2C3D4u;
    jmp_box.guard2 = 0xE5F60718u;
    volatile int jumped = 0;
    int r = abi_sigsetjmp(jmp_box.env, 1);
    if (r == 0) {
        jumped = 1;
        abi_siglongjmp(jmp_box.env, 77);
    }
    assert(r == 77 && jumped == 1);
    assert(jmp_box.guard1 == 0xA1B2C3D4u);
    assert(jmp_box.guard2 == 0xE5F60718u);
#endif
    printf("[PASS] test_sigset_sigaction_setjmp_guards\n");
}

static void test_jnivm_and_dynlib_completeness(void) {
    assert(jni_bridge_init() == 0);
    assert(jni_bridge_get_javavm_softfp() != NULL);
    assert(jni_bridge_get_jnienv_softfp() != NULL);
    assert(talos_lookup_dynlib("__sF") == (uintptr_t)abi_bionic_sF);
    assert(talos_lookup_dynlib("sinf") != 0);
    assert(talos_lookup_dynlib("eglSwapBuffers") != 0);
    assert(talos_lookup_dynlib("ANativeWindow_getWidth") != 0);
    assert(talos_lookup_dynlib("mbrtowc") == (uintptr_t)abi_mbrtowc);
    assert(talos_lookup_dynlib("getnameinfo") == (uintptr_t)abi_getnameinfo);

    /* Verify dlerror() clears after being read and invalid handle returns NULL */
    assert(abi_dlerror() == NULL);
    assert(abi_dlsym((void *)0x12345678u, "foo") == NULL);
    assert(abi_dlerror() != NULL);
    assert(abi_dlerror() == NULL);

    /* M1 EGL backend descriptor exposes the minimal stub table only. */
    const egl_backend_desc_t *egl_desc = egl_m1_get_backend();
    size_t egl_count = 0;
    assert(egl_desc != NULL && egl_desc->name != NULL);
    assert(egl_desc->get_entries != NULL);
    assert(egl_desc->get_entries(&egl_count) == egl_m1_get_entries(NULL));
    assert(egl_count == 19);
    assert(egl_desc->lookup == NULL);
    assert(egl_desc->reset_counters == NULL);

    jni_bridge_shutdown();
    printf("[PASS] test_jnivm_and_dynlib_completeness\n");
}

int main(void) {
    test_struct_layouts();
    test_errno_stdio_ctype_sha1();
    test_stat_dirent_sysconf_addrinfo();
    test_pthread_cas_sem_cond();
    test_sigset_sigaction_setjmp_guards();
    test_jnivm_and_dynlib_completeness();
    printf("ALL M1 ABI UNIT TESTS PASSED\n");
    return 0;
}
