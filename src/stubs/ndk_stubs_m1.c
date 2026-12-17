#include "loader/abi_bionic.h"
#include "loader/jni_and_stubs.h"
#include "loader/ndk_runtime.h"
#include "loader/talos_defaults.h"
#include "loader/talos_zip.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Android NDK runtime implementations + stubs for ALooper, AInputQueue,
 * AInputEvent/AKeyEvent/AMotionEvent, AAssetManager/AAsset, AConfiguration,
 * ANativeWindow, and ASensor*. Float-returning getters use ABI_SOFTFP! */

enum {
    TALOS_ALOOPER_POLL_WAKE     = -1,
    TALOS_ALOOPER_POLL_CALLBACK = -2,
    TALOS_ALOOPER_POLL_TIMEOUT  = -3,
    TALOS_ALOOPER_POLL_ERROR    = -4
};

enum {
    TALOS_ALOOPER_EVENT_INPUT   = 1,
    TALOS_ALOOPER_EVENT_OUTPUT  = 2,
    TALOS_ALOOPER_EVENT_ERROR   = 4,
    TALOS_ALOOPER_EVENT_HANGUP  = 8,
    TALOS_ALOOPER_EVENT_INVALID = 16
};

#define MAX_LOOPER_FDS 32
#define INPUT_QUEUE_CAP 128

typedef int (*talos_looper_cb)(int fd, int events, void *data);

typedef struct {
    int             active;
    int             fd;
    int             ident;
    int             events;
    talos_looper_cb callback;
    void           *data;
} looper_fd_entry_t;

typedef struct talos_looper_s {
    pthread_mutex_t   mtx;
    int               refcount;
    int               wake_pipe[2];
    looper_fd_entry_t fds[MAX_LOOPER_FDS];
} talos_looper_t;

static __thread talos_looper_t *tls_looper = NULL;

static void set_nonblock_cloexec(int fd) {
    if (fd < 0) return;
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
    int fdfl = fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0) {
        (void)fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
    }
}

static void drain_pipe_fd(int fd) {
    if (fd < 0) return;
    char buf[64];
    while (read(fd, buf, sizeof(buf)) > 0) {
    }
}

static int64_t monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

static void looper_destroy(talos_looper_t *l) {
    if (!l) return;
    if (tls_looper == l) {
        tls_looper = NULL;
    }
    if (l->wake_pipe[0] >= 0) close(l->wake_pipe[0]);
    if (l->wake_pipe[1] >= 0) close(l->wake_pipe[1]);
    pthread_mutex_destroy(&l->mtx);
    free(l);
}

static void *ndk_ALooper_prepare(int opts) {
    (void)opts;
    if (tls_looper) {
        return tls_looper;
    }
    talos_looper_t *l = (talos_looper_t *)calloc(1, sizeof(*l));
    if (!l) return NULL;
    pthread_mutex_init(&l->mtx, NULL);
    l->refcount = 1;
    l->wake_pipe[0] = -1;
    l->wake_pipe[1] = -1;
    if (pipe(l->wake_pipe) != 0) {
        pthread_mutex_destroy(&l->mtx);
        free(l);
        return NULL;
    }
    set_nonblock_cloexec(l->wake_pipe[0]);
    set_nonblock_cloexec(l->wake_pipe[1]);
    tls_looper = l;
    return l;
}

static void *ndk_ALooper_forThread(void) {
    return tls_looper;
}

static void ndk_ALooper_acquire(void *looper) {
    talos_looper_t *l = (talos_looper_t *)looper;
    if (!l) return;
    pthread_mutex_lock(&l->mtx);
    l->refcount++;
    pthread_mutex_unlock(&l->mtx);
}

static void ndk_ALooper_release(void *looper) {
    talos_looper_t *l = (talos_looper_t *)looper;
    if (!l) return;
    pthread_mutex_lock(&l->mtx);
    int rem = --l->refcount;
    pthread_mutex_unlock(&l->mtx);
    if (rem <= 0) {
        looper_destroy(l);
    }
}

static void ndk_ALooper_wake(void *looper) {
    talos_looper_t *l = (talos_looper_t *)looper;
    if (!l || l->wake_pipe[1] < 0) return;
    char ch = 'W';
    ssize_t r;
    do {
        r = write(l->wake_pipe[1], &ch, 1);
    } while (r < 0 && errno == EINTR);
}

static int ndk_ALooper_addFd(void *looper, int fd, int ident, int events,
                             talos_looper_cb callback, void *data) {
    talos_looper_t *l = (talos_looper_t *)looper;
    if (!l || fd < 0) return -1;
    pthread_mutex_lock(&l->mtx);
    int empty_idx = -1;
    for (int i = 0; i < MAX_LOOPER_FDS; i++) {
        if (l->fds[i].active && l->fds[i].fd == fd) {
            l->fds[i].ident = ident;
            l->fds[i].events = events;
            l->fds[i].callback = callback;
            l->fds[i].data = data;
            pthread_mutex_unlock(&l->mtx);
            return 1;
        }
        if (!l->fds[i].active && empty_idx < 0) {
            empty_idx = i;
        }
    }
    if (empty_idx < 0) {
        pthread_mutex_unlock(&l->mtx);
        return -1;
    }
    l->fds[empty_idx].active = 1;
    l->fds[empty_idx].fd = fd;
    l->fds[empty_idx].ident = ident;
    l->fds[empty_idx].events = events;
    l->fds[empty_idx].callback = callback;
    l->fds[empty_idx].data = data;
    pthread_mutex_unlock(&l->mtx);
    ndk_ALooper_wake(l);
    return 1;
}

static int ndk_ALooper_removeFd(void *looper, int fd) {
    talos_looper_t *l = (talos_looper_t *)looper;
    if (!l || fd < 0) return -1;
    pthread_mutex_lock(&l->mtx);
    int found = 0;
    for (int i = 0; i < MAX_LOOPER_FDS; i++) {
        if (l->fds[i].active && l->fds[i].fd == fd) {
            memset(&l->fds[i], 0, sizeof(l->fds[i]));
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&l->mtx);
    return found;
}

static int ndk_ALooper_pollOnce(int timeoutMillis, int *outFd, int *outEvents, void **outData) {
    talos_looper_t *l = tls_looper;
    if (!l) {
        l = (talos_looper_t *)ndk_ALooper_prepare(0);
        if (!l) return TALOS_ALOOPER_POLL_ERROR;
    }
    if (outFd) *outFd = -1;
    if (outEvents) *outEvents = 0;
    if (outData) *outData = NULL;

    int64_t deadline = (timeoutMillis > 0) ? (monotonic_ms() + timeoutMillis) : 0;

    for (;;) {
        struct pollfd pfds[1 + MAX_LOOPER_FDS];
        looper_fd_entry_t snapshot[MAX_LOOPER_FDS];
        nfds_t nfds = 0;

        pfds[nfds].fd = l->wake_pipe[0];
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        pthread_mutex_lock(&l->mtx);
        int snap_count = 0;
        for (int i = 0; i < MAX_LOOPER_FDS; i++) {
            if (!l->fds[i].active) continue;
            snapshot[snap_count] = l->fds[i];
            pfds[nfds].fd = l->fds[i].fd;
            short ev = 0;
            if (l->fds[i].events & TALOS_ALOOPER_EVENT_INPUT) ev |= POLLIN;
            if (l->fds[i].events & TALOS_ALOOPER_EVENT_OUTPUT) ev |= POLLOUT;
            pfds[nfds].events = ev;
            pfds[nfds].revents = 0;
            nfds++;
            snap_count++;
        }
        pthread_mutex_unlock(&l->mtx);

        int wait_ms = timeoutMillis;
        if (timeoutMillis > 0) {
            int64_t rem = deadline - monotonic_ms();
            if (rem <= 0) return TALOS_ALOOPER_POLL_TIMEOUT;
            wait_ms = (int)rem;
        }

        int pr = poll(pfds, nfds, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return TALOS_ALOOPER_POLL_ERROR;
        }
        if (pr == 0) {
            return TALOS_ALOOPER_POLL_TIMEOUT;
        }

        int woken = 0;
        if (pfds[0].revents & POLLIN) {
            drain_pipe_fd(l->wake_pipe[0]);
            woken = 1;
        }

        int saw_callback = 0;
        for (int i = 0; i < snap_count; i++) {
            short rev = pfds[1 + i].revents;
            if (!rev) continue;

            int ev_mask = 0;
            if (rev & POLLIN)  ev_mask |= TALOS_ALOOPER_EVENT_INPUT;
            if (rev & POLLOUT) ev_mask |= TALOS_ALOOPER_EVENT_OUTPUT;
            if (rev & POLLERR) ev_mask |= TALOS_ALOOPER_EVENT_ERROR;
            if (rev & POLLHUP) ev_mask |= TALOS_ALOOPER_EVENT_HANGUP;
            if (rev & POLLNVAL) ev_mask |= TALOS_ALOOPER_EVENT_INVALID;

            if (snapshot[i].callback) {
                saw_callback = 1;
                int keep = snapshot[i].callback(snapshot[i].fd, ev_mask, snapshot[i].data);
                if (keep == 0) {
                    ndk_ALooper_removeFd(l, snapshot[i].fd);
                }
            } else {
                if (outFd) *outFd = snapshot[i].fd;
                if (outEvents) *outEvents = ev_mask;
                if (outData) *outData = snapshot[i].data;
                return snapshot[i].ident;
            }
        }

        if (saw_callback) {
            return TALOS_ALOOPER_POLL_CALLBACK;
        }
        if (woken) {
            return TALOS_ALOOPER_POLL_WAKE;
        }
    }
}

static int ndk_ALooper_pollAll(int timeoutMillis, int *outFd, int *outEvents, void **outData) {
    int64_t deadline = (timeoutMillis > 0) ? (monotonic_ms() + timeoutMillis) : 0;
    int cur_timeout = timeoutMillis;
    for (;;) {
        int res = ndk_ALooper_pollOnce(cur_timeout, outFd, outEvents, outData);
        if (res != TALOS_ALOOPER_POLL_CALLBACK) {
            return res;
        }
        if (timeoutMillis == 0) {
            return TALOS_ALOOPER_POLL_CALLBACK;
        }
        if (timeoutMillis > 0) {
            int64_t rem = deadline - monotonic_ms();
            if (rem <= 0) {
                return TALOS_ALOOPER_POLL_TIMEOUT;
            }
            cur_timeout = (int)rem;
        }
    }
}

/* --------------------------------------------------------------------------
 * AInputQueue + AInputEvent + AKeyEvent + AMotionEvent
 * -------------------------------------------------------------------------- */
typedef struct {
    pthread_mutex_t  mtx;
    m2_input_event_t ring[INPUT_QUEUE_CAP];
    size_t           head;
    size_t           tail;
    size_t           count;
    int              pipe_fd[2];
    int              notified;
    void            *attached_looper;
} talos_input_queue_t;

void *ndk_input_queue_create(void) {
    talos_input_queue_t *q = (talos_input_queue_t *)calloc(1, sizeof(*q));
    if (!q) return NULL;
    pthread_mutex_init(&q->mtx, NULL);
    q->pipe_fd[0] = -1;
    q->pipe_fd[1] = -1;
    if (pipe(q->pipe_fd) != 0) {
        pthread_mutex_destroy(&q->mtx);
        free(q);
        return NULL;
    }
    set_nonblock_cloexec(q->pipe_fd[0]);
    set_nonblock_cloexec(q->pipe_fd[1]);
    return q;
}

void ndk_input_queue_destroy(void *queue) {
    talos_input_queue_t *q = (talos_input_queue_t *)queue;
    if (!q) return;
    if (q->attached_looper) {
        ndk_ALooper_removeFd(q->attached_looper, q->pipe_fd[0]);
        q->attached_looper = NULL;
    }
    if (q->pipe_fd[0] >= 0) close(q->pipe_fd[0]);
    if (q->pipe_fd[1] >= 0) close(q->pipe_fd[1]);
    pthread_mutex_destroy(&q->mtx);
    free(q);
}

int ndk_input_queue_push(void *queue, const m2_input_event_t *ev) {
    talos_input_queue_t *q = (talos_input_queue_t *)queue;
    if (!q || !ev) return -1;
    pthread_mutex_lock(&q->mtx);
    if (q->count == INPUT_QUEUE_CAP) {
        q->head = (q->head + 1u) % INPUT_QUEUE_CAP;
        q->count--;
    }
    q->ring[q->tail] = *ev;
    q->tail = (q->tail + 1u) % INPUT_QUEUE_CAP;
    q->count++;
    int need_notify = !q->notified;
    q->notified = 1;
    pthread_mutex_unlock(&q->mtx);

    if (need_notify && q->pipe_fd[1] >= 0) {
        char ch = 'I';
        ssize_t r;
        do {
            r = write(q->pipe_fd[1], &ch, 1);
        } while (r < 0 && errno == EINTR);
    }
    return 0;
}

static void ndk_AInputQueue_attachLooper(void *queue, void *looper, int ident,
                                         talos_looper_cb cb, void *data) {
    talos_input_queue_t *q = (talos_input_queue_t *)queue;
    if (!q || !looper) return;
    pthread_mutex_lock(&q->mtx);
    q->attached_looper = looper;
    int fd = q->pipe_fd[0];
    pthread_mutex_unlock(&q->mtx);
    ndk_ALooper_addFd(looper, fd, ident, TALOS_ALOOPER_EVENT_INPUT, cb, data);
}

static void ndk_AInputQueue_detachLooper(void *queue) {
    talos_input_queue_t *q = (talos_input_queue_t *)queue;
    if (!q) return;
    pthread_mutex_lock(&q->mtx);
    void *looper = q->attached_looper;
    int fd = q->pipe_fd[0];
    q->attached_looper = NULL;
    pthread_mutex_unlock(&q->mtx);
    if (looper) {
        ndk_ALooper_removeFd(looper, fd);
    }
}

static int32_t ndk_AInputQueue_getEvent(void *queue, void **outEvent) {
    talos_input_queue_t *q = (talos_input_queue_t *)queue;
    if (!q || !outEvent) return -EINVAL;
    *outEvent = NULL;

    pthread_mutex_lock(&q->mtx);
    if (q->count == 0) {
        drain_pipe_fd(q->pipe_fd[0]);
        q->notified = 0;
        pthread_mutex_unlock(&q->mtx);
        return -EAGAIN;
    }
    m2_input_event_t *ev = (m2_input_event_t *)malloc(sizeof(m2_input_event_t));
    if (!ev) {
        pthread_mutex_unlock(&q->mtx);
        return -ENOMEM;
    }
    *ev = q->ring[q->head];
    q->head = (q->head + 1u) % INPUT_QUEUE_CAP;
    q->count--;
    if (q->count == 0) {
        drain_pipe_fd(q->pipe_fd[0]);
        q->notified = 0;
    }
    pthread_mutex_unlock(&q->mtx);

    *outEvent = ev;
    return 0;
}

static int32_t ndk_AInputQueue_preDispatchEvent(void *queue, void *event) {
    (void)queue; (void)event;
    return 0;
}

static void ndk_AInputQueue_finishEvent(void *queue, void *event, int handled) {
    (void)queue; (void)handled;
    free(event);
}

static int32_t ndk_AInputEvent_getType(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    if (!ev) return 0;
    if (ev->type == M2_INPUT_KEY) return 1;    /* AINPUT_EVENT_TYPE_KEY */
    if (ev->type == M2_INPUT_MOTION) return 2; /* AINPUT_EVENT_TYPE_MOTION */
    return 0;
}

static int32_t ndk_AInputEvent_getDeviceId(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->device_id : 0;
}

static int32_t ndk_AInputEvent_getSource(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->source : 0;
}

static int32_t ndk_AKeyEvent_getAction(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->action : 0;
}

static int32_t ndk_AKeyEvent_getKeyCode(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->keycode : 0;
}

static int32_t ndk_AKeyEvent_getMetaState(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->meta_state : 0;
}

static int32_t ndk_AMotionEvent_getAction(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->action : 0;
}
static int32_t ndk_AMotionEvent_getFlags(const void *e) { (void)e; return 0; }
static int32_t ndk_AMotionEvent_getMetaState(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->meta_state : 0;
}
static int32_t ndk_AMotionEvent_getEdgeFlags(const void *e) { (void)e; return 0; }
static int64_t ndk_AMotionEvent_getDownTime(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->event_time_ms * 1000000LL : 0;
}
static int64_t ndk_AMotionEvent_getEventTime(const void *e) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return ev ? ev->event_time_ms * 1000000LL : 0;
}
static size_t ndk_motion_pointer_count(const m2_input_event_t *ev) {
    if (!ev) return 0;
    int pc = ev->pointer_count > 0 ? ev->pointer_count : 1;
    if (pc > M2_INPUT_MAX_POINTERS) pc = M2_INPUT_MAX_POINTERS;
    return (size_t)pc;
}
static size_t ndk_AMotionEvent_getPointerCount(const void *e) {
    return ndk_motion_pointer_count((const m2_input_event_t *)e);
}
static int32_t ndk_AMotionEvent_getPointerId(const void *e, size_t idx) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    if (!ev || idx >= ndk_motion_pointer_count(ev)) return 0;
    return ev->pointer_ids[idx];
}
static size_t  ndk_AMotionEvent_getHistorySize(const void *e) { (void)e; return 0; }
static int64_t ndk_AMotionEvent_getHistoricalEventTime(const void *e, size_t h) { (void)e; (void)h; return 0; }

static ABI_SOFTFP float ndk_AMotionEvent_getX(const void *e, size_t p) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return (ev && p < ndk_motion_pointer_count(ev)) ? ev->x[p] : 0.0f;
}
static ABI_SOFTFP float ndk_AMotionEvent_getY(const void *e, size_t p) {
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    return (ev && p < ndk_motion_pointer_count(ev)) ? ev->y[p] : 0.0f;
}
static ABI_SOFTFP float ndk_AMotionEvent_getAxisValue(const void *e, int32_t axis, size_t p) {
    (void)p;
    const m2_input_event_t *ev = (const m2_input_event_t *)e;
    if (!ev || axis < 0 || axis >= M2_INPUT_MAX_AXES) return 0.0f;
    return ev->axes[axis];
}
static ABI_SOFTFP float ndk_AMotionEvent_getPressure(const void *e, size_t p) { (void)e; (void)p; return 1.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getSize(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getTouchMajor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getTouchMinor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getToolMajor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getToolMinor(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getOrientation(const void *e, size_t p) { (void)e; (void)p; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getXPrecision(const void *e) { (void)e; return 1.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getYPrecision(const void *e) { (void)e; return 1.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getHistoricalX(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getHistoricalY(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getHistoricalPressure(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }
static ABI_SOFTFP float ndk_AMotionEvent_getHistoricalSize(const void *e, size_t p, size_t h) { (void)e; (void)p; (void)h; return 0.0f; }

/* --------------------------------------------------------------------------
 * AAssetManager + AAsset + AConfiguration
 * -------------------------------------------------------------------------- */
static pthread_mutex_t g_asset_mtx = PTHREAD_MUTEX_INITIALIZER;
static char g_assets_dir[512] = "";
static char g_apk_path[512] = "";
static int  g_dummy_asset_mgr = 1;

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   pos;
} talos_asset_t;

void ndk_asset_manager_set_sources(const char *assets_dir, const char *apk_path) {
    pthread_mutex_lock(&g_asset_mtx);
    snprintf(g_assets_dir, sizeof(g_assets_dir), "%s", assets_dir ? assets_dir : "");
    snprintf(g_apk_path, sizeof(g_apk_path), "%s", apk_path ? apk_path : "");
    pthread_mutex_unlock(&g_asset_mtx);
}

void *ndk_asset_manager_get_default(void) {
    return &g_dummy_asset_mgr;
}

static talos_asset_t *load_asset_from_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    size_t u_sz = (size_t)sz;
    uint8_t *buf = (uint8_t *)malloc(u_sz > 0 ? u_sz : 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (u_sz > 0 && fread(buf, 1, u_sz, f) != u_sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    talos_asset_t *a = (talos_asset_t *)calloc(1, sizeof(*a));
    if (!a) {
        free(buf);
        return NULL;
    }
    a->data = buf;
    a->len = u_sz;
    a->pos = 0;
    return a;
}

static talos_asset_t *load_asset_from_apk(const char *apk_path, const char *rel_name) {
    if (!apk_path || !*apk_path || !rel_name || !*rel_name) return NULL;

    char target[1024];
    snprintf(target, sizeof(target), "assets/%s", rel_name);

    talos_zip_t *zip = talos_zip_open(apk_path);
    if (!zip) return NULL;

    const talos_zip_entry_t *entry = talos_zip_find(zip, target);
    if (!entry) {
        talos_zip_close(zip);
        return NULL;
    }

    uint8_t *buf = NULL;
    size_t len = 0;
    if (talos_zip_read_entry(zip, entry, &buf, &len) != 0) {
        talos_zip_close(zip);
        return NULL;
    }
    talos_zip_close(zip);

    talos_asset_t *out = (talos_asset_t *)calloc(1, sizeof(*out));
    if (!out) {
        free(buf);
        return NULL;
    }
    out->data = buf;
    out->len = len;
    out->pos = 0;
    return out;
}

static void *ndk_AAssetManager_open(void *mgr, const char *filename, int mode) {
    (void)mgr; (void)mode;
    if (!filename || !*filename) return NULL;
    while (filename[0] == '.' && filename[1] == '/') filename += 2;
    while (filename[0] == '/') filename++;

    char assets_dir[512];
    char apk_path[512];
    pthread_mutex_lock(&g_asset_mtx);
    snprintf(assets_dir, sizeof(assets_dir), "%s", g_assets_dir);
    snprintf(apk_path, sizeof(apk_path), "%s", g_apk_path);
    pthread_mutex_unlock(&g_asset_mtx);

    if (assets_dir[0] != '\0') {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", assets_dir, filename);
        talos_asset_t *a = load_asset_from_file(path);
        if (a) return a;
    }
    if (apk_path[0] != '\0') {
        talos_asset_t *a = load_asset_from_apk(apk_path, filename);
        if (a) return a;
    }
    return NULL;
}

static int ndk_AAsset_read(void *asset, void *buf, size_t count) {
    talos_asset_t *a = (talos_asset_t *)asset;
    if (!a || !buf) return -1;
    if (a->pos >= a->len) return 0;
    size_t avail = a->len - a->pos;
    size_t n = count < avail ? count : avail;
    if (n > 0) {
        memcpy(buf, a->data + a->pos, n);
        a->pos += n;
    }
    return (int)n;
}

static long ndk_AAsset_seek(void *asset, long offset, int whence) {
    talos_asset_t *a = (talos_asset_t *)asset;
    if (!a) return -1;
    long base = 0;
    if (whence == SEEK_SET) base = 0;
    else if (whence == SEEK_CUR) base = (long)a->pos;
    else if (whence == SEEK_END) base = (long)a->len;
    else return -1;
    long np = base + offset;
    if (np < 0 || (size_t)np > a->len) return -1;
    a->pos = (size_t)np;
    return np;
}

static long ndk_AAsset_getLength(void *asset) {
    talos_asset_t *a = (talos_asset_t *)asset;
    return a ? (long)a->len : 0;
}

static long ndk_AAsset_getRemainingLength(void *asset) {
    talos_asset_t *a = (talos_asset_t *)asset;
    return (a && a->pos <= a->len) ? (long)(a->len - a->pos) : 0;
}

static const void *ndk_AAsset_getBuffer(void *asset) {
    talos_asset_t *a = (talos_asset_t *)asset;
    return a ? (const void *)a->data : NULL;
}

static void ndk_AAsset_close(void *asset) {
    talos_asset_t *a = (talos_asset_t *)asset;
    if (!a) return;
    free(a->data);
    free(a);
}

static void *ndk_AAssetManager_fromJava(void *env, void *mgr) {
    (void)env;
    (void)mgr;
    return &g_dummy_asset_mgr;
}

static int ndk_AAsset_openFileDescriptor(void *asset, long *outStart, long *outLength) {
    talos_asset_t *a = (talos_asset_t *)asset;
    if (!a || !outStart || !outLength) return -1;
    char tmpl[] = "/tmp/talos_asset_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;
    unlink(tmpl);
    size_t off = 0;
    while (off < a->len) {
        ssize_t n = write(fd, a->data + off, a->len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return -1;
        }
        if (n == 0) { close(fd); return -1; }
        off += (size_t)n;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) { close(fd); return -1; }
    *outStart = 0;
    *outLength = (long)a->len;
    return fd;
}

static void *ndk_AConfiguration_new(void) { return calloc(1, 64); }
static void  ndk_AConfiguration_delete(void *cfg) { free(cfg); }
static void  ndk_AConfiguration_fromAssetManager(void *out, void *am) { (void)out; (void)am; }
static void  ndk_AConfiguration_getLanguage(void *cfg, char *outLang) {
    (void)cfg;
    if (outLang) { outLang[0] = 'e'; outLang[1] = 'n'; }
}
static void  ndk_AConfiguration_getCountry(void *cfg, char *outCountry) {
    (void)cfg;
    if (outCountry) { outCountry[0] = 'U'; outCountry[1] = 'S'; }
}

/* --------------------------------------------------------------------------
 * ANativeWindow
 * -------------------------------------------------------------------------- */
static int g_dummy_window = 1;
static int g_dummy_sensor_mgr = 1;
static int32_t g_win_w = TALOS_DEFAULT_WIDTH;
static int32_t g_win_h = TALOS_DEFAULT_HEIGHT;
static int32_t g_win_fmt = 1; /* WINDOW_FORMAT_RGBA_8888 */

void ndk_native_window_set_size(int32_t width, int32_t height) {
    if (width > 0) g_win_w = width;
    if (height > 0) g_win_h = height;
}

void *ndk_native_window_get_default(void) {
    return &g_dummy_window;
}

static void *ndk_ANativeWindow_fromSurface(void *env, void *surf) { (void)env; (void)surf; return &g_dummy_window; }
static void ndk_ANativeWindow_acquire(void *win) { (void)win; }
static void ndk_ANativeWindow_release(void *win) { (void)win; }
static int32_t ndk_ANativeWindow_getWidth(void *win) { (void)win; return g_win_w; }
static int32_t ndk_ANativeWindow_getHeight(void *win) { (void)win; return g_win_h; }
static int32_t ndk_ANativeWindow_getFormat(void *win) { (void)win; return g_win_fmt; }
static int32_t ndk_ANativeWindow_setBuffersGeometry(void *win, int32_t w, int32_t h, int32_t fmt) {
    (void)win;
    if (w > 0) g_win_w = w;
    if (h > 0) g_win_h = h;
    if (fmt > 0) g_win_fmt = fmt;
    return 0;
}
static int32_t ndk_ANativeWindow_lock(void *win, void *outBuffer, void *inOutDirtyBounds) {
    (void)win; (void)outBuffer; (void)inOutDirtyBounds;
    return -1;
}
static int32_t ndk_ANativeWindow_unlockAndPost(void *win) { (void)win; return 0; }

/* --------------------------------------------------------------------------
 * ASensorEvent (LP32 104-byte ABI) + ASensorEventQueue + synthetic provider
 * -------------------------------------------------------------------------- */
typedef struct ASensorEvent {
    int32_t version;       /* 0x00: sizeof(ASensorEvent) */
    int32_t sensor;        /* 0x04: opaque sensor handle */
    int32_t type;          /* 0x08: Android sensor type */
    int32_t reserved0;     /* 0x0C */
    int64_t timestamp;     /* 0x10: nanoseconds */
    union {                /* 0x18 */
        float   data[16];
        uint8_t raw[64];
    };
    uint32_t flags;        /* 0x58 */
    int32_t  reserved1[3]; /* 0x5C */
} ASensorEvent;

_Static_assert(sizeof(ASensorEvent) == 104, "ASensorEvent must be 104 bytes on ARM LP32");
_Static_assert(offsetof(ASensorEvent, timestamp) == 0x10, "ASensorEvent.timestamp must be at 0x10");
_Static_assert(offsetof(ASensorEvent, data) == 0x18, "ASensorEvent.data must be at 0x18");
_Static_assert(offsetof(ASensorEvent, flags) == 0x58, "ASensorEvent.flags must be at 0x58");
_Static_assert(offsetof(ASensorEvent, reserved1) == 0x5C, "ASensorEvent.reserved1 must be at 0x5C");

#define SENSOR_QUEUE_CAP 64

/* Written by the host (M5 input), read from guest NDK call paths. */
static ndk_sensor_provider_fn g_sensor_provider = NULL;

void ndk_sensor_set_provider(ndk_sensor_provider_fn fn) {
    __atomic_store_n(&g_sensor_provider, fn, __ATOMIC_RELEASE);
}

static ndk_sensor_provider_fn sensor_provider_load(void) {
    return __atomic_load_n(&g_sensor_provider, __ATOMIC_ACQUIRE);
}

static int sensor_slot_from_type(int type) {
    switch (type) {
        case M2_SENSOR_ACCELEROMETER: return 0;
        case M2_SENSOR_GYROSCOPE:     return 1;
        case M2_SENSOR_GRAVITY:       return 2;
        default: return -1;
    }
}

static int sensor_type_from_slot(int slot) {
    switch (slot) {
        case 0: return M2_SENSOR_ACCELEROMETER;
        case 1: return M2_SENSOR_GYROSCOPE;
        case 2: return M2_SENSOR_GRAVITY;
        default: return -1;
    }
}

/* Sensors are exposed as opaque sentinel handles (ASensorRef)(intptr_t)type. */
static int sensor_type_from_handle(const void *sensor) {
    intptr_t v = (intptr_t)sensor;
    if (v <= 0 || v > 0xFFFF) return -1;
    return sensor_slot_from_type((int)v) < 0 ? -1 : (int)v;
}

typedef struct {
    pthread_mutex_t mtx;
    ASensorEvent    ring[SENSOR_QUEUE_CAP];
    size_t          head;
    size_t          tail;
    size_t          count;
    uint32_t        enabled_mask; /* bit N set = sensor slot N enabled */
} talos_sensor_queue_t;

static const void *const g_sensor_sentinels[3] = {
    (const void *)(intptr_t)M2_SENSOR_ACCELEROMETER,
    (const void *)(intptr_t)M2_SENSOR_GYROSCOPE,
    (const void *)(intptr_t)M2_SENSOR_GRAVITY,
};

static void sensor_queue_clear_locked(talos_sensor_queue_t *q) {
    q->head = 0;
    q->tail = 0;
    q->count = 0;
}

static void sensor_queue_poll_locked(talos_sensor_queue_t *q) {
    ndk_sensor_provider_fn provider = sensor_provider_load();
    if (!provider) return;
    for (int slot = 0; slot < 3; slot++) {
        if (!(q->enabled_mask & (1u << slot))) continue;
        int type = sensor_type_from_slot(slot);
        float xyz[3] = {0.0f, 0.0f, 0.0f};
        int64_t ts_ns = 0;
        if (!provider(type, xyz, &ts_ns)) continue;
        if (q->count == SENSOR_QUEUE_CAP) {
            q->head = (q->head + 1u) % SENSOR_QUEUE_CAP;
            q->count--;
        }
        ASensorEvent *ev = &q->ring[q->tail];
        memset(ev, 0, sizeof(*ev));
        ev->version = (int32_t)sizeof(ASensorEvent);
        ev->sensor = type;
        ev->type = type;
        ev->timestamp = ts_ns;
        ev->data[0] = xyz[0];
        ev->data[1] = xyz[1];
        ev->data[2] = xyz[2];
        q->tail = (q->tail + 1u) % SENSOR_QUEUE_CAP;
        q->count++;
    }
}

static void *ndk_ASensorManager_getInstance(void) { return &g_dummy_sensor_mgr; }
static void *ndk_ASensorManager_getInstanceForPackage(const char *packageName) {
    (void)packageName;
    return &g_dummy_sensor_mgr;
}
static int ndk_ASensorManager_getSensorList(void *mgr, void *list) {
    (void)mgr;
    if (!sensor_provider_load()) {
        if (list) *(const void **)list = NULL;
        return 0;
    }
    if (list) *(const void **)list = (const void *)g_sensor_sentinels;
    return 3;
}
static const void *ndk_ASensorManager_getDefaultSensor(void *mgr, int type) {
    (void)mgr;
    if (!sensor_provider_load()) return NULL;
    if (sensor_slot_from_type(type) < 0) return NULL;
    return (const void *)(intptr_t)type;
}
static void *ndk_ASensorManager_createEventQueue(void *mgr, void *looper, int ident,
                                                 void *cb, void *data) {
    (void)mgr; (void)looper; (void)ident; (void)cb; (void)data;
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)calloc(1, sizeof(*q));
    if (!q) return NULL;
    pthread_mutex_init(&q->mtx, NULL);
    return q;
}
static int ndk_ASensorManager_destroyEventQueue(void *mgr, void *queue) {
    (void)mgr;
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)queue;
    if (!q) return 0;
    pthread_mutex_destroy(&q->mtx);
    free(q);
    return 0;
}
static int ndk_ASensorEventQueue_enableSensor(void *queue, const void *sensor) {
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)queue;
    int type = sensor_type_from_handle(sensor);
    if (!q || type < 0) return -1;
    int slot = sensor_slot_from_type(type);
    pthread_mutex_lock(&q->mtx);
    q->enabled_mask |= (1u << slot);
    pthread_mutex_unlock(&q->mtx);
    return 0;
}
static int ndk_ASensorEventQueue_disableSensor(void *queue, const void *sensor) {
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)queue;
    int type = sensor_type_from_handle(sensor);
    if (!q || type < 0) return -1;
    int slot = sensor_slot_from_type(type);
    pthread_mutex_lock(&q->mtx);
    q->enabled_mask &= ~(1u << slot);
    pthread_mutex_unlock(&q->mtx);
    return 0;
}
static int ndk_ASensorEventQueue_setEventRate(void *queue, const void *sensor, int32_t usec) {
    (void)usec;
    if (!queue || sensor_type_from_handle(sensor) < 0) return -1;
    return 0;
}
static int ndk_ASensorEventQueue_registerSensor(void *queue, const void *sensor,
                                                int32_t samplingPeriodUs,
                                                int64_t maxBatchReportLatencyUs) {
    (void)samplingPeriodUs;
    (void)maxBatchReportLatencyUs;
    return ndk_ASensorEventQueue_enableSensor(queue, sensor);
}
static int ndk_ASensorEventQueue_hasEvents(void *queue) {
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)queue;
    if (!q) return 0;
    pthread_mutex_lock(&q->mtx);
    if (!sensor_provider_load()) {
        sensor_queue_clear_locked(q);
        pthread_mutex_unlock(&q->mtx);
        return 0;
    }
    sensor_queue_poll_locked(q);
    int has = q->count > 0 ? 1 : 0;
    pthread_mutex_unlock(&q->mtx);
    return has;
}
static ssize_t ndk_ASensorEventQueue_getEvents(void *queue, void *events, size_t count) {
    talos_sensor_queue_t *q = (talos_sensor_queue_t *)queue;
    if (!q || !events || count == 0) return 0;
    pthread_mutex_lock(&q->mtx);
    if (!sensor_provider_load()) {
        sensor_queue_clear_locked(q);
        pthread_mutex_unlock(&q->mtx);
        return 0;
    }
    if (q->count == 0) {
        sensor_queue_poll_locked(q);
    }
    uint8_t *out = (uint8_t *)events;
    size_t n = 0;
    while (n < count && q->count > 0) {
        memcpy(out + n * sizeof(ASensorEvent), &q->ring[q->head], sizeof(ASensorEvent));
        q->head = (q->head + 1u) % SENSOR_QUEUE_CAP;
        q->count--;
        n++;
    }
    pthread_mutex_unlock(&q->mtx);
    return (ssize_t)n;
}
static const char *ndk_ASensor_getName(const void *s) {
    switch (sensor_type_from_handle(s)) {
        case M2_SENSOR_ACCELEROMETER: return "Accelerometer";
        case M2_SENSOR_GYROSCOPE:     return "Gyroscope";
        case M2_SENSOR_GRAVITY:       return "Gravity";
        default: return "StubSensor";
    }
}
static const char *ndk_ASensor_getVendor(const void *s) { (void)s; return "Talos"; }
static int ndk_ASensor_getType(const void *s) {
    int type = sensor_type_from_handle(s);
    return type < 0 ? 0 : type;
}
static ABI_SOFTFP float ndk_ASensor_getResolution(const void *s) {
    switch (sensor_type_from_handle(s)) {
        case M2_SENSOR_GYROSCOPE: return 0.001f;
        case M2_SENSOR_ACCELEROMETER:
        case M2_SENSOR_GRAVITY:
        default: return 0.01f;
    }
}
static int ndk_ASensor_getMinDelay(const void *s) { (void)s; return 10000; }
static int ndk_ASensor_getFifoMaxEventCount(const void *s) { (void)s; return SENSOR_QUEUE_CAP; }
static int ndk_ASensor_getFifoReservedEventCount(const void *s) { (void)s; return 0; }
static int ndk_ASensor_getReportingMode(const void *s) { (void)s; return 0; /* AREPORTING_MODE_CONTINUOUS */ }
static const char *ndk_ASensor_getStringType(const void *s) {
    switch (sensor_type_from_handle(s)) {
        case M2_SENSOR_ACCELEROMETER: return "android.sensor.accelerometer";
        case M2_SENSOR_GYROSCOPE:     return "android.sensor.gyroscope";
        case M2_SENSOR_GRAVITY:       return "android.sensor.gravity";
        default: return "android.sensor.unknown";
    }
}
static int ndk_ASensor_isWakeUpSensor(const void *s) { (void)s; return 0; }

static const so_default_dynlib k_ndk_m1[] = {
    {"AAssetManager_fromJava",                   (uintptr_t)ndk_AAssetManager_fromJava},
    {"AAsset_openFileDescriptor",                (uintptr_t)ndk_AAsset_openFileDescriptor},
    {"AAssetManager_open",                       (uintptr_t)ndk_AAssetManager_open},
    {"AAsset_close",                             (uintptr_t)ndk_AAsset_close},
    {"AAsset_getBuffer",                         (uintptr_t)ndk_AAsset_getBuffer},
    {"AAsset_getLength",                         (uintptr_t)ndk_AAsset_getLength},
    {"AAsset_getRemainingLength",                (uintptr_t)ndk_AAsset_getRemainingLength},
    {"AAsset_read",                              (uintptr_t)ndk_AAsset_read},
    {"AAsset_seek",                              (uintptr_t)ndk_AAsset_seek},
    {"AConfiguration_delete",                    (uintptr_t)ndk_AConfiguration_delete},
    {"AConfiguration_fromAssetManager",          (uintptr_t)ndk_AConfiguration_fromAssetManager},
    {"AConfiguration_getCountry",                (uintptr_t)ndk_AConfiguration_getCountry},
    {"AConfiguration_getLanguage",               (uintptr_t)ndk_AConfiguration_getLanguage},
    {"AConfiguration_new",                       (uintptr_t)ndk_AConfiguration_new},
    {"AInputEvent_getDeviceId",                  (uintptr_t)ndk_AInputEvent_getDeviceId},
    {"AInputEvent_getSource",                    (uintptr_t)ndk_AInputEvent_getSource},
    {"AInputEvent_getType",                      (uintptr_t)ndk_AInputEvent_getType},
    {"AInputQueue_attachLooper",                 (uintptr_t)ndk_AInputQueue_attachLooper},
    {"AInputQueue_detachLooper",                 (uintptr_t)ndk_AInputQueue_detachLooper},
    {"AInputQueue_finishEvent",                  (uintptr_t)ndk_AInputQueue_finishEvent},
    {"AInputQueue_getEvent",                     (uintptr_t)ndk_AInputQueue_getEvent},
    {"AInputQueue_preDispatchEvent",             (uintptr_t)ndk_AInputQueue_preDispatchEvent},
    {"AKeyEvent_getAction",                      (uintptr_t)ndk_AKeyEvent_getAction},
    {"AKeyEvent_getKeyCode",                     (uintptr_t)ndk_AKeyEvent_getKeyCode},
    {"AKeyEvent_getMetaState",                   (uintptr_t)ndk_AKeyEvent_getMetaState},
    {"ALooper_acquire",                          (uintptr_t)ndk_ALooper_acquire},
    {"ALooper_addFd",                            (uintptr_t)ndk_ALooper_addFd},
    {"ALooper_forThread",                        (uintptr_t)ndk_ALooper_forThread},
    {"ALooper_pollAll",                          (uintptr_t)ndk_ALooper_pollAll},
    {"ALooper_pollOnce",                         (uintptr_t)ndk_ALooper_pollOnce},
    {"ALooper_prepare",                          (uintptr_t)ndk_ALooper_prepare},
    {"ALooper_release",                          (uintptr_t)ndk_ALooper_release},
    {"ALooper_removeFd",                         (uintptr_t)ndk_ALooper_removeFd},
    {"ALooper_wake",                             (uintptr_t)ndk_ALooper_wake},
    {"AMotionEvent_getAction",                   (uintptr_t)ndk_AMotionEvent_getAction},
    {"AMotionEvent_getAxisValue",                (uintptr_t)ndk_AMotionEvent_getAxisValue},
    {"AMotionEvent_getDownTime",                 (uintptr_t)ndk_AMotionEvent_getDownTime},
    {"AMotionEvent_getEdgeFlags",                (uintptr_t)ndk_AMotionEvent_getEdgeFlags},
    {"AMotionEvent_getEventTime",                (uintptr_t)ndk_AMotionEvent_getEventTime},
    {"AMotionEvent_getFlags",                    (uintptr_t)ndk_AMotionEvent_getFlags},
    {"AMotionEvent_getHistoricalEventTime",      (uintptr_t)ndk_AMotionEvent_getHistoricalEventTime},
    {"AMotionEvent_getHistoricalPressure",       (uintptr_t)ndk_AMotionEvent_getHistoricalPressure},
    {"AMotionEvent_getHistoricalSize",           (uintptr_t)ndk_AMotionEvent_getHistoricalSize},
    {"AMotionEvent_getHistoricalX",              (uintptr_t)ndk_AMotionEvent_getHistoricalX},
    {"AMotionEvent_getHistoricalY",              (uintptr_t)ndk_AMotionEvent_getHistoricalY},
    {"AMotionEvent_getHistorySize",              (uintptr_t)ndk_AMotionEvent_getHistorySize},
    {"AMotionEvent_getMetaState",                (uintptr_t)ndk_AMotionEvent_getMetaState},
    {"AMotionEvent_getOrientation",              (uintptr_t)ndk_AMotionEvent_getOrientation},
    {"AMotionEvent_getPointerCount",             (uintptr_t)ndk_AMotionEvent_getPointerCount},
    {"AMotionEvent_getPointerId",                (uintptr_t)ndk_AMotionEvent_getPointerId},
    {"AMotionEvent_getPressure",                 (uintptr_t)ndk_AMotionEvent_getPressure},
    {"AMotionEvent_getSize",                     (uintptr_t)ndk_AMotionEvent_getSize},
    {"AMotionEvent_getToolMajor",                (uintptr_t)ndk_AMotionEvent_getToolMajor},
    {"AMotionEvent_getToolMinor",                (uintptr_t)ndk_AMotionEvent_getToolMinor},
    {"AMotionEvent_getTouchMajor",               (uintptr_t)ndk_AMotionEvent_getTouchMajor},
    {"AMotionEvent_getTouchMinor",               (uintptr_t)ndk_AMotionEvent_getTouchMinor},
    {"AMotionEvent_getX",                        (uintptr_t)ndk_AMotionEvent_getX},
    {"AMotionEvent_getXPrecision",               (uintptr_t)ndk_AMotionEvent_getXPrecision},
    {"AMotionEvent_getY",                        (uintptr_t)ndk_AMotionEvent_getY},
    {"AMotionEvent_getYPrecision",               (uintptr_t)ndk_AMotionEvent_getYPrecision},
    {"ANativeWindow_acquire",                    (uintptr_t)ndk_ANativeWindow_acquire},
    {"ANativeWindow_fromSurface",                (uintptr_t)ndk_ANativeWindow_fromSurface},
    {"ANativeWindow_getFormat",                  (uintptr_t)ndk_ANativeWindow_getFormat},
    {"ANativeWindow_getHeight",                  (uintptr_t)ndk_ANativeWindow_getHeight},
    {"ANativeWindow_getWidth",                   (uintptr_t)ndk_ANativeWindow_getWidth},
    {"ANativeWindow_lock",                       (uintptr_t)ndk_ANativeWindow_lock},
    {"ANativeWindow_release",                    (uintptr_t)ndk_ANativeWindow_release},
    {"ANativeWindow_setBuffersGeometry",         (uintptr_t)ndk_ANativeWindow_setBuffersGeometry},
    {"ANativeWindow_unlockAndPost",              (uintptr_t)ndk_ANativeWindow_unlockAndPost},
    {"ASensorEventQueue_disableSensor",          (uintptr_t)ndk_ASensorEventQueue_disableSensor},
    {"ASensorEventQueue_enableSensor",           (uintptr_t)ndk_ASensorEventQueue_enableSensor},
    {"ASensorEventQueue_getEvents",              (uintptr_t)ndk_ASensorEventQueue_getEvents},
    {"ASensorEventQueue_hasEvents",              (uintptr_t)ndk_ASensorEventQueue_hasEvents},
    {"ASensorEventQueue_registerSensor",         (uintptr_t)ndk_ASensorEventQueue_registerSensor},
    {"ASensorEventQueue_setEventRate",           (uintptr_t)ndk_ASensorEventQueue_setEventRate},
    {"ASensorManager_createEventQueue",          (uintptr_t)ndk_ASensorManager_createEventQueue},
    {"ASensorManager_destroyEventQueue",         (uintptr_t)ndk_ASensorManager_destroyEventQueue},
    {"ASensorManager_getDefaultSensor",          (uintptr_t)ndk_ASensorManager_getDefaultSensor},
    {"ASensorManager_getInstance",               (uintptr_t)ndk_ASensorManager_getInstance},
    {"ASensorManager_getInstanceForPackage",     (uintptr_t)ndk_ASensorManager_getInstanceForPackage},
    {"ASensorManager_getSensorList",             (uintptr_t)ndk_ASensorManager_getSensorList},
    {"ASensor_getFifoMaxEventCount",             (uintptr_t)ndk_ASensor_getFifoMaxEventCount},
    {"ASensor_getFifoReservedEventCount",        (uintptr_t)ndk_ASensor_getFifoReservedEventCount},
    {"ASensor_getMinDelay",                      (uintptr_t)ndk_ASensor_getMinDelay},
    {"ASensor_getName",                          (uintptr_t)ndk_ASensor_getName},
    {"ASensor_getReportingMode",                 (uintptr_t)ndk_ASensor_getReportingMode},
    {"ASensor_getResolution",                    (uintptr_t)ndk_ASensor_getResolution},
    {"ASensor_getStringType",                    (uintptr_t)ndk_ASensor_getStringType},
    {"ASensor_getType",                          (uintptr_t)ndk_ASensor_getType},
    {"ASensor_getVendor",                        (uintptr_t)ndk_ASensor_getVendor},
    {"ASensor_isWakeUpSensor",                   (uintptr_t)ndk_ASensor_isWakeUpSensor},
};

const so_default_dynlib *ndk_m1_get_entries(size_t *out_count) {
    if (out_count) {
        *out_count = sizeof(k_ndk_m1) / sizeof(k_ndk_m1[0]);
    }
    return k_ndk_m1;
}
