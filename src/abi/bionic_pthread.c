#include "loader/abi_functions.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * Guest Thread Registry (maps 32-bit Bionic pthread_t <-> host pthread_t + tid)
 * -------------------------------------------------------------------------- */
#define MAX_GUEST_THREADS 1024

typedef struct {
    int                         active;
    int                         detached;
    int                         exited;
    bionic_pthread_t            guest_id;
    pthread_t                   host_thread;
    pid_t                       tid;
    bionic_pthread_cleanup_t   *cleanup_head;
} guest_thread_slot;

static guest_thread_slot g_slots[MAX_GUEST_THREADS];
static pthread_mutex_t g_slots_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_key_t g_slot_tls_key;
static pthread_once_t g_slot_key_once = PTHREAD_ONCE_INIT;
static __thread guest_thread_slot *tls_current_slot = NULL;

static void run_cleanup_stack(guest_thread_slot *slot) {
    while (slot && slot->cleanup_head) {
        bionic_pthread_cleanup_t *c = slot->cleanup_head;
        slot->cleanup_head = c->__cleanup_prev;
        if (c->__cleanup_routine) {
            c->__cleanup_routine(c->__cleanup_arg);
        }
    }
}

static void on_thread_tls_destroy(void *raw) {
    guest_thread_slot *slot = (guest_thread_slot *)raw;
    if (!slot) return;
    run_cleanup_stack(slot);
    pthread_mutex_lock(&g_slots_mtx);
    slot->exited = 1;
    if (slot->detached) {
        slot->active = 0;
    }
    pthread_mutex_unlock(&g_slots_mtx);
}

static void init_slot_key(void) {
    pthread_key_create(&g_slot_tls_key, on_thread_tls_destroy);
}

static guest_thread_slot *alloc_slot_locked(void) {
    for (int i = 1; i < MAX_GUEST_THREADS; i++) {
        if (!g_slots[i].active) {
            memset(&g_slots[i], 0, sizeof(g_slots[i]));
            g_slots[i].active = 1;
            g_slots[i].guest_id = (bionic_pthread_t)i;
            return &g_slots[i];
        }
    }
    return NULL;
}

static guest_thread_slot *ensure_current_slot(void) {
    if (tls_current_slot) {
        return tls_current_slot;
    }
    pthread_once(&g_slot_key_once, init_slot_key);
    pthread_t self = pthread_self();
    pid_t tid = (pid_t)syscall(SYS_gettid);
    pthread_mutex_lock(&g_slots_mtx);
    for (int i = 1; i < MAX_GUEST_THREADS; i++) {
        if (g_slots[i].active && pthread_equal(g_slots[i].host_thread, self)) {
            if (g_slots[i].tid == 0) {
                g_slots[i].tid = tid;
            }
            tls_current_slot = &g_slots[i];
            pthread_mutex_unlock(&g_slots_mtx);
            pthread_setspecific(g_slot_tls_key, tls_current_slot);
            return tls_current_slot;
        }
    }
    guest_thread_slot *slot = alloc_slot_locked();
    if (slot) {
        slot->host_thread = self;
        slot->tid = tid;
        slot->detached = 1; /* external host threads are not joined via abi_pthread_join */
        tls_current_slot = slot;
    }
    pthread_mutex_unlock(&g_slots_mtx);
    if (slot) {
        pthread_setspecific(g_slot_tls_key, slot);
    }
    return tls_current_slot;
}

static int lookup_host_thread(bionic_pthread_t gid, pthread_t *out_host) {
    if (gid <= 0 || gid >= MAX_GUEST_THREADS) {
        return 0;
    }
    pthread_mutex_lock(&g_slots_mtx);
    int ok = g_slots[gid].active;
    if (ok && out_host) {
        *out_host = g_slots[gid].host_thread;
    }
    pthread_mutex_unlock(&g_slots_mtx);
    return ok;
}

ABI_HIDDEN size_t abi_pthread_active_guest_count(void) {
    size_t count = 0;
    /* Compare slot addresses rather than host_thread: a freshly allocated slot
     * is marked active before its trampoline publishes host_thread, so reading
     * host_thread here could compare an uninitialized pthread_t. */
    guest_thread_slot *self_slot = tls_current_slot;
    pthread_mutex_lock(&g_slots_mtx);
    for (int i = 1; i < MAX_GUEST_THREADS; i++) {
        /* Skip the calling thread's own slot: it is the one running this check. */
        if (g_slots[i].active && &g_slots[i] != self_slot) {
            count++;
        }
    }
    pthread_mutex_unlock(&g_slots_mtx);
    return count;
}

ABI_HIDDEN void abi_pthread_reset_registry(void) {
    pthread_once(&g_slot_key_once, init_slot_key);
    pthread_setspecific(g_slot_tls_key, NULL);
    pthread_mutex_lock(&g_slots_mtx);
    memset(g_slots, 0, sizeof(g_slots));
    pthread_mutex_unlock(&g_slots_mtx);
    tls_current_slot = NULL;
}

typedef struct {
    void *(*start_routine)(void *);
    void               *arg;
    guest_thread_slot  *slot;
    sem_t               ready_sem;
} thread_trampoline_ctx;

static void *guest_thread_trampoline(void *raw) {
    thread_trampoline_ctx *ctx = (thread_trampoline_ctx *)raw;
    void *(*fn)(void *) = ctx->start_routine;
    void *arg = ctx->arg;
    guest_thread_slot *slot = ctx->slot;

    pthread_once(&g_slot_key_once, init_slot_key);
    pthread_mutex_lock(&g_slots_mtx);
    slot->host_thread = pthread_self();
    slot->tid = (pid_t)syscall(SYS_gettid);
    pthread_mutex_unlock(&g_slots_mtx);

    tls_current_slot = slot;
    pthread_setspecific(g_slot_tls_key, slot);
    sem_post(&ctx->ready_sem);

    void *ret = fn(arg);
    /* TLS destructor on_thread_tls_destroy runs cleanup stack & frees detached slots */
    return ret;
}

ABI_HIDDEN int abi_pthread_create(bionic_pthread_t *thread, const bionic_pthread_attr_t *attr,
                                  void *(*start_routine)(void *), void *arg) {
    if (!thread || !start_routine) {
        return EINVAL;
    }

    pthread_attr_t host_attr;
    pthread_attr_init(&host_attr);
    int detached = 0;
    if (attr) {
        if (attr->flags & 1u) {
            detached = 1;
            pthread_attr_setdetachstate(&host_attr, PTHREAD_CREATE_DETACHED);
        }
        if (attr->stack_size >= 16384u) {
            pthread_attr_setstacksize(&host_attr, attr->stack_size);
        }
    }

    bionic_pthread_t gid = 0;
    pthread_mutex_lock(&g_slots_mtx);
    guest_thread_slot *slot = alloc_slot_locked();
    if (slot) {
        slot->detached = detached;
        gid = slot->guest_id;
    }
    pthread_mutex_unlock(&g_slots_mtx);
    if (!slot) {
        pthread_attr_destroy(&host_attr);
        return EAGAIN;
    }

    thread_trampoline_ctx ctx;
    ctx.start_routine = start_routine;
    ctx.arg = arg;
    ctx.slot = slot;
    sem_init(&ctx.ready_sem, 0, 0);

    pthread_t host_th;
    int err = pthread_create(&host_th, &host_attr, guest_thread_trampoline, &ctx);
    pthread_attr_destroy(&host_attr);
    if (err != 0) {
        sem_destroy(&ctx.ready_sem);
        pthread_mutex_lock(&g_slots_mtx);
        slot->active = 0;
        pthread_mutex_unlock(&g_slots_mtx);
        return err;
    }

    while (sem_wait(&ctx.ready_sem) != 0 && errno == EINTR) {}
    sem_destroy(&ctx.ready_sem);
    *thread = gid;
    return 0;
}

ABI_HIDDEN bionic_pthread_t abi_pthread_self(void) {
    guest_thread_slot *s = ensure_current_slot();
    return s ? s->guest_id : 0;
}

ABI_HIDDEN int abi_pthread_equal(bionic_pthread_t t1, bionic_pthread_t t2) {
    return t1 == t2;
}

ABI_HIDDEN int abi_pthread_join(bionic_pthread_t thread, void **retval) {
    pthread_t host_th;
    if (!lookup_host_thread(thread, &host_th)) {
        return ESRCH;
    }
    int r = pthread_join(host_th, retval);
    if (r == 0) {
        pthread_mutex_lock(&g_slots_mtx);
        g_slots[thread].active = 0;
        pthread_mutex_unlock(&g_slots_mtx);
    }
    return r;
}

ABI_HIDDEN int abi_pthread_detach(bionic_pthread_t thread) {
    if (thread <= 0 || thread >= MAX_GUEST_THREADS) {
        return ESRCH;
    }
    pthread_mutex_lock(&g_slots_mtx);
    if (!g_slots[thread].active) {
        pthread_mutex_unlock(&g_slots_mtx);
        return ESRCH;
    }
    if (g_slots[thread].detached) {
        pthread_mutex_unlock(&g_slots_mtx);
        return EINVAL;
    }
    pthread_t host_th = g_slots[thread].host_thread;
    g_slots[thread].detached = 1;
    int already_exited = g_slots[thread].exited;
    if (already_exited) {
        g_slots[thread].active = 0;
    }
    pthread_mutex_unlock(&g_slots_mtx);
    return pthread_detach(host_th);
}

ABI_HIDDEN void abi_pthread_exit(void *retval) {
    guest_thread_slot *s = ensure_current_slot();
    run_cleanup_stack(s);
    pthread_exit(retval);
}

ABI_HIDDEN void abi___pthread_cleanup_push(bionic_pthread_cleanup_t *c,
                                           void (*routine)(void *), void *arg) {
    guest_thread_slot *s = ensure_current_slot();
    if (!s || !c) return;
    c->__cleanup_routine = routine;
    c->__cleanup_arg = arg;
    c->__cleanup_prev = s->cleanup_head;
    s->cleanup_head = c;
}

ABI_HIDDEN void abi___pthread_cleanup_pop(bionic_pthread_cleanup_t *c, int execute) {
    guest_thread_slot *s = ensure_current_slot();
    if (!s || !c) return;
    if (s->cleanup_head == c) {
        s->cleanup_head = c->__cleanup_prev;
    }
    if (execute && c->__cleanup_routine) {
        c->__cleanup_routine(c->__cleanup_arg);
    }
}

ABI_HIDDEN int abi_tkill(int tid, int sig) {
    return (int)syscall(SYS_tkill, tid, sig);
}

ABI_HIDDEN int abi_gettid(void) {
    return (int)syscall(SYS_gettid);
}

/* --------------------------------------------------------------------------
 * pthread_attr_t (24B transparent struct in Bionic)
 * -------------------------------------------------------------------------- */
ABI_HIDDEN int abi_pthread_attr_init(bionic_pthread_attr_t *attr) {
    if (!attr) return EINVAL;
    memset(attr, 0, sizeof(*attr));
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_destroy(bionic_pthread_attr_t *attr) {
    if (!attr) return EINVAL;
    memset(attr, 0, sizeof(*attr));
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_setdetachstate(bionic_pthread_attr_t *attr, int detachstate) {
    if (!attr) return EINVAL;
    if (detachstate) attr->flags |= 1u;
    else attr->flags &= ~1u;
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_getdetachstate(const bionic_pthread_attr_t *attr, int *detachstate) {
    if (!attr || !detachstate) return EINVAL;
    *detachstate = (attr->flags & 1u) ? 1 : 0;
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_setstacksize(bionic_pthread_attr_t *attr, size_t stacksize) {
    if (!attr) return EINVAL;
    attr->stack_size = (uint32_t)stacksize;
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_getstack(const bionic_pthread_attr_t *attr, void **stackaddr, size_t *stacksize) {
    if (!attr || !stackaddr || !stacksize) return EINVAL;
    *stackaddr = attr->stack_base;
    *stacksize = (size_t)attr->stack_size;
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_setschedparam(bionic_pthread_attr_t *attr, const void *param) {
    if (!attr || !param) return EINVAL;
    attr->sched_priority = ((const struct sched_param *)param)->sched_priority;
    return 0;
}

ABI_HIDDEN int abi_pthread_attr_setschedpolicy(bionic_pthread_attr_t *attr, int policy) {
    if (!attr) return EINVAL;
    attr->sched_policy = policy;
    return 0;
}

ABI_HIDDEN int abi_pthread_getattr_np(bionic_pthread_t thread, bionic_pthread_attr_t *attr) {
    if (!attr) return EINVAL;
    pthread_t host_th;
    if (!lookup_host_thread(thread, &host_th)) {
        return ESRCH;
    }
    /* Never read uninitialized bytes from guest attr */
    memset(attr, 0, sizeof(*attr));
    pthread_attr_t host_attr;
    int err = pthread_getattr_np(host_th, &host_attr);
    if (err != 0) {
        return err;
    }
    void *saddr = NULL;
    size_t ssz = 0;
    int ds = 0;
    size_t gsz = 0;
    pthread_attr_getstack(&host_attr, &saddr, &ssz);
    pthread_attr_getdetachstate(&host_attr, &ds);
    pthread_attr_getguardsize(&host_attr, &gsz);
    attr->stack_base = saddr;
    attr->stack_size = (uint32_t)ssz;
    attr->guard_size = (uint32_t)gsz;
    if (ds == PTHREAD_CREATE_DETACHED) {
        attr->flags |= 1u;
    }
    pthread_attr_destroy(&host_attr);
    return 0;
}

ABI_HIDDEN int abi_pthread_getschedparam(bionic_pthread_t thread, int *policy, void *param) {
    pthread_t host_th;
    if (!lookup_host_thread(thread, &host_th)) return ESRCH;
    return pthread_getschedparam(host_th, policy, (struct sched_param *)param);
}

ABI_HIDDEN int abi_pthread_setschedparam(bionic_pthread_t thread, int policy, const void *param) {
    pthread_t host_th;
    if (!lookup_host_thread(thread, &host_th)) return ESRCH;
    return pthread_setschedparam(host_th, policy, (const struct sched_param *)param);
}

ABI_HIDDEN int abi_pthread_setname_np(bionic_pthread_t thread, const char *name) {
    pthread_t host_th;
    if (!lookup_host_thread(thread, &host_th)) return ESRCH;
    return pthread_setname_np(host_th, name);
}

/* --------------------------------------------------------------------------
 * Lock-Free CAS Init-Before-Publish for Bionic 4B Mutex & Condvar
 * -------------------------------------------------------------------------- */
ABI_HIDDEN int abi_pthread_mutexattr_init(int *attr) {
    if (!attr) return EINVAL;
    *attr = 0;
    return 0;
}

ABI_HIDDEN int abi_pthread_mutexattr_destroy(int *attr) {
    if (!attr) return EINVAL;
    *attr = 0;
    return 0;
}

ABI_HIDDEN int abi_pthread_mutexattr_settype(int *attr, int type) {
    if (!attr) return EINVAL;
    *attr = type;
    return 0;
}

static pthread_mutex_t *alloc_host_mutex(int b_type) {
    pthread_mutex_t *hm = (pthread_mutex_t *)malloc(sizeof(pthread_mutex_t));
    if (!hm) return NULL;
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    if (b_type == 1 || b_type == BIONIC_MUTEX_INIT_RECURSIVE) {
        pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    } else if (b_type == 2 || b_type == BIONIC_MUTEX_INIT_ERRORCHECK) {
        pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK);
    }
    pthread_mutex_init(hm, &ma);
    pthread_mutexattr_destroy(&ma);
    return hm;
}

static pthread_mutex_t *get_or_init_mutex(bionic_pthread_mutex_t *m) {
    if (!m) return NULL;
    int32_t val = __atomic_load_n(&m->value, __ATOMIC_ACQUIRE);
    if ((uint32_t)val > 0xFFFFu) {
        return (pthread_mutex_t *)(uintptr_t)val;
    }
    pthread_mutex_t *hm = alloc_host_mutex(val);
    if (!hm) return NULL;
    int32_t expected = val;
    if (__atomic_compare_exchange_n(&m->value, &expected, (int32_t)(uintptr_t)hm,
                                    0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        return hm;
    }
    pthread_mutex_destroy(hm);
    free(hm);
    return (pthread_mutex_t *)(uintptr_t)expected;
}

ABI_HIDDEN int abi_pthread_mutex_init(bionic_pthread_mutex_t *mutex, const int *attr) {
    if (!mutex) return EINVAL;
    pthread_mutex_t *hm = alloc_host_mutex(attr ? *attr : 0);
    if (!hm) return ENOMEM;
    __atomic_store_n(&mutex->value, (int32_t)(uintptr_t)hm, __ATOMIC_RELEASE);
    return 0;
}

ABI_HIDDEN int abi_pthread_mutex_destroy(bionic_pthread_mutex_t *mutex) {
    if (!mutex) return EINVAL;
    int32_t val = __atomic_exchange_n(&mutex->value, 0, __ATOMIC_ACQ_REL);
    if ((uint32_t)val > 0xFFFFu) {
        pthread_mutex_t *hm = (pthread_mutex_t *)(uintptr_t)val;
        int r = pthread_mutex_destroy(hm);
        free(hm);
        return r;
    }
    return 0;
}

ABI_HIDDEN int abi_pthread_mutex_lock(bionic_pthread_mutex_t *mutex) {
    pthread_mutex_t *hm = get_or_init_mutex(mutex);
    return hm ? pthread_mutex_lock(hm) : EINVAL;
}

ABI_HIDDEN int abi_pthread_mutex_trylock(bionic_pthread_mutex_t *mutex) {
    pthread_mutex_t *hm = get_or_init_mutex(mutex);
    return hm ? pthread_mutex_trylock(hm) : EINVAL;
}

ABI_HIDDEN int abi_pthread_mutex_unlock(bionic_pthread_mutex_t *mutex) {
    pthread_mutex_t *hm = get_or_init_mutex(mutex);
    return hm ? pthread_mutex_unlock(hm) : EINVAL;
}

static pthread_cond_t *get_or_init_cond(bionic_pthread_cond_t *c) {
    if (!c) return NULL;
    int32_t val = __atomic_load_n(&c->value, __ATOMIC_ACQUIRE);
    if ((uint32_t)val > 0xFFFFu) {
        return (pthread_cond_t *)(uintptr_t)val;
    }
    pthread_cond_t *hc = (pthread_cond_t *)malloc(sizeof(pthread_cond_t));
    if (!hc) return NULL;
    pthread_cond_init(hc, NULL);
    int32_t expected = val;
    if (__atomic_compare_exchange_n(&c->value, &expected, (int32_t)(uintptr_t)hc,
                                    0, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
        return hc;
    }
    pthread_cond_destroy(hc);
    free(hc);
    return (pthread_cond_t *)(uintptr_t)expected;
}

ABI_HIDDEN int abi_pthread_cond_init(bionic_pthread_cond_t *cond, const void *attr) {
    (void)attr;
    if (!cond) return EINVAL;
    pthread_cond_t *hc = (pthread_cond_t *)malloc(sizeof(pthread_cond_t));
    if (!hc) return ENOMEM;
    pthread_cond_init(hc, NULL);
    __atomic_store_n(&cond->value, (int32_t)(uintptr_t)hc, __ATOMIC_RELEASE);
    return 0;
}

ABI_HIDDEN int abi_pthread_cond_destroy(bionic_pthread_cond_t *cond) {
    if (!cond) return EINVAL;
    int32_t val = __atomic_exchange_n(&cond->value, 0, __ATOMIC_ACQ_REL);
    if ((uint32_t)val > 0xFFFFu) {
        pthread_cond_t *hc = (pthread_cond_t *)(uintptr_t)val;
        int r = pthread_cond_destroy(hc);
        free(hc);
        return r;
    }
    return 0;
}

ABI_HIDDEN int abi_pthread_cond_wait(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex) {
    pthread_cond_t *hc = get_or_init_cond(cond);
    pthread_mutex_t *hm = get_or_init_mutex(mutex);
    return (hc && hm) ? pthread_cond_wait(hc, hm) : EINVAL;
}

ABI_HIDDEN int abi_pthread_cond_timedwait(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex,
                                          const struct timespec *abstime) {
    pthread_cond_t *hc = get_or_init_cond(cond);
    pthread_mutex_t *hm = get_or_init_mutex(mutex);
    return (hc && hm && abstime) ? pthread_cond_timedwait(hc, hm, abstime) : EINVAL;
}

static void normalize_and_clamp_timespec(int64_t sec, int64_t nsec, struct timespec *out) {
    if (nsec >= 1000000000LL || nsec < 0) {
        int64_t carry = nsec / 1000000000LL;
        nsec %= 1000000000LL;
        if (nsec < 0) {
            nsec += 1000000000LL;
            carry -= 1;
        }
        sec += carry;
    }
    if (sec < 0) {
        sec = 0;
        nsec = 0;
    } else if (sec > (int64_t)LONG_MAX) {
        sec = (int64_t)LONG_MAX;
    }
    out->tv_sec = (time_t)sec;
    out->tv_nsec = (long)nsec;
}

ABI_HIDDEN int abi_pthread_cond_timedwait_relative_np(bionic_pthread_cond_t *cond,
                                                      bionic_pthread_mutex_t *mutex,
                                                      const struct timespec *reltime) {
    if (!reltime || reltime->tv_nsec < 0 || reltime->tv_nsec >= 1000000000L) return EINVAL;
    struct timespec now_rt, abs_rt;
    clock_gettime(CLOCK_REALTIME, &now_rt);
    normalize_and_clamp_timespec((int64_t)now_rt.tv_sec + (int64_t)reltime->tv_sec,
                                 (int64_t)now_rt.tv_nsec + (int64_t)reltime->tv_nsec, &abs_rt);
    return abi_pthread_cond_timedwait(cond, mutex, &abs_rt);
}

ABI_HIDDEN int abi_pthread_cond_timedwait_monotonic_np(bionic_pthread_cond_t *cond,
                                                       bionic_pthread_mutex_t *mutex,
                                                       const struct timespec *abstime) {
    if (!abstime || abstime->tv_nsec < 0 || abstime->tv_nsec >= 1000000000L) return EINVAL;
    struct timespec now_mono, now_rt, abs_rt;
    clock_gettime(CLOCK_MONOTONIC, &now_mono);
    clock_gettime(CLOCK_REALTIME, &now_rt);

    int64_t sec = (int64_t)now_rt.tv_sec + ((int64_t)abstime->tv_sec - (int64_t)now_mono.tv_sec);
    int64_t nsec = (int64_t)now_rt.tv_nsec + ((int64_t)abstime->tv_nsec - (int64_t)now_mono.tv_nsec);
    normalize_and_clamp_timespec(sec, nsec, &abs_rt);
    return abi_pthread_cond_timedwait(cond, mutex, &abs_rt);
}

ABI_HIDDEN int abi_pthread_cond_signal(bionic_pthread_cond_t *cond) {
    pthread_cond_t *hc = get_or_init_cond(cond);
    return hc ? pthread_cond_signal(hc) : EINVAL;
}

ABI_HIDDEN int abi_pthread_cond_broadcast(bionic_pthread_cond_t *cond) {
    pthread_cond_t *hc = get_or_init_cond(cond);
    return hc ? pthread_cond_broadcast(hc) : EINVAL;
}

/* --------------------------------------------------------------------------
 * pthread_once, TLS keys, and 4B->16B sem_t wrapper
 * -------------------------------------------------------------------------- */
ABI_HIDDEN int abi_pthread_once(volatile int *once_control, void (*init_routine)(void)) {
    static pthread_mutex_t once_mtx = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t  once_cond = PTHREAD_COND_INITIALIZER;
    if (!once_control || !init_routine) return EINVAL;

    int state = __atomic_load_n(once_control, __ATOMIC_ACQUIRE);
    if (state == 1) {
        return 0;
    }

    pthread_mutex_lock(&once_mtx);
    while ((state = __atomic_load_n(once_control, __ATOMIC_ACQUIRE)) == 2) {
        pthread_cond_wait(&once_cond, &once_mtx);
    }
    if (state == 0) {
        __atomic_store_n(once_control, 2, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&once_mtx);
        init_routine();
        pthread_mutex_lock(&once_mtx);
        __atomic_store_n(once_control, 1, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&once_cond);
    }
    pthread_mutex_unlock(&once_mtx);
    return 0;
}

ABI_HIDDEN int abi_pthread_key_create(unsigned int *key, void (*destructor)(void *)) {
    pthread_key_t hk;
    int r = pthread_key_create(&hk, destructor);
    if (r == 0 && key) {
        *key = (unsigned int)hk;
    }
    return r;
}

ABI_HIDDEN int abi_pthread_key_delete(unsigned int key) {
    return pthread_key_delete((pthread_key_t)key);
}

ABI_HIDDEN void *abi_pthread_getspecific(unsigned int key) {
    return pthread_getspecific((pthread_key_t)key);
}

ABI_HIDDEN int abi_pthread_setspecific(unsigned int key, const void *value) {
    return pthread_setspecific((pthread_key_t)key, value);
}

ABI_HIDDEN int abi_sem_init(bionic_sem_t *sem, int pshared, unsigned int value) {
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    sem_t *hs = (sem_t *)malloc(sizeof(sem_t));
    if (!hs) {
        errno = ENOMEM;
        return -1;
    }
    if (sem_init(hs, pshared, value) != 0) {
        int e = errno;
        free(hs);
        errno = e;
        return -1;
    }
    __atomic_store_n(&sem->count, (uint32_t)(uintptr_t)hs, __ATOMIC_RELEASE);
    return 0;
}

ABI_HIDDEN int abi_sem_destroy(bionic_sem_t *sem) {
    if (!sem) {
        errno = EINVAL;
        return -1;
    }
    uint32_t raw = __atomic_exchange_n(&sem->count, 0u, __ATOMIC_ACQ_REL);
    if (raw > 0xFFFFu) {
        sem_t *hs = (sem_t *)(uintptr_t)raw;
        int r = sem_destroy(hs);
        free(hs);
        return r;
    }
    return 0;
}

static sem_t *get_host_sem(bionic_sem_t *sem) {
    if (!sem) return NULL;
    uint32_t raw = __atomic_load_n(&sem->count, __ATOMIC_ACQUIRE);
    return (raw > 0xFFFFu) ? (sem_t *)(uintptr_t)raw : NULL;
}

ABI_HIDDEN int abi_sem_wait(bionic_sem_t *sem) {
    sem_t *hs = get_host_sem(sem);
    if (!hs) { errno = EINVAL; return -1; }
    return sem_wait(hs);
}

ABI_HIDDEN int abi_sem_trywait(bionic_sem_t *sem) {
    sem_t *hs = get_host_sem(sem);
    if (!hs) { errno = EINVAL; return -1; }
    return sem_trywait(hs);
}

ABI_HIDDEN int abi_sem_timedwait(bionic_sem_t *sem, const bionic_timespec *abstime) {
    sem_t *hs = get_host_sem(sem);
    if (!hs || !abstime) { errno = EINVAL; return -1; }
    struct timespec ts;
    ts.tv_sec = (time_t)abstime->tv_sec;
    ts.tv_nsec = (long)abstime->tv_nsec;
    return sem_timedwait(hs, &ts);
}

ABI_HIDDEN int abi_sem_post(bionic_sem_t *sem) {
    sem_t *hs = get_host_sem(sem);
    if (!hs) { errno = EINVAL; return -1; }
    return sem_post(hs);
}

ABI_HIDDEN int abi_sem_getvalue(bionic_sem_t *sem, int *sval) {
    sem_t *hs = get_host_sem(sem);
    if (!hs) { errno = EINVAL; return -1; }
    return sem_getvalue(hs, sval);
}
