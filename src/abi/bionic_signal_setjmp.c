#include "loader/abi_functions.h"

#include <errno.h>
#include <signal.h>
#include <string.h>

static void bionic_to_host_sigset(bionic_sigset_t bset, sigset_t *hset) {
    sigemptyset(hset);
    for (int sig = 1; sig <= 32; sig++) {
        if (bset & (1u << (sig - 1))) {
            sigaddset(hset, sig);
        }
    }
}

static bionic_sigset_t host_to_bionic_sigset(const sigset_t *hset) {
    bionic_sigset_t bset = 0;
    for (int sig = 1; sig <= 32; sig++) {
        if (sigismember(hset, sig) == 1) {
            bset |= (1u << (sig - 1));
        }
    }
    return bset;
}

ABI_HIDDEN int abi_sigaction(int signum, const bionic_sigaction *act, bionic_sigaction *oldact) {
    struct sigaction h_act;
    struct sigaction h_old;
    const struct sigaction *p_act = NULL;
    struct sigaction *p_old = oldact ? &h_old : NULL;

    if (act) {
        memset(&h_act, 0, sizeof(h_act));
        /* Strip BIONIC_SA_RESTORER so glibc supplies its valid signal trampoline */
        int flags = (int)(act->sa_flags & ~BIONIC_SA_RESTORER);
        h_act.sa_flags = flags;
        if (flags & SA_SIGINFO) {
            h_act.sa_sigaction = (void (*)(int, siginfo_t *, void *))act->_u._sa_sigaction;
        } else {
            h_act.sa_handler = act->_u._sa_handler;
        }
        bionic_to_host_sigset(act->sa_mask, &h_act.sa_mask);
        p_act = &h_act;
    }

    int r = sigaction(signum, p_act, p_old);
    if (r == 0 && oldact) {
        memset(oldact, 0, sizeof(*oldact));
        if (h_old.sa_flags & SA_SIGINFO) {
            oldact->_u._sa_sigaction = (void (*)(int, void *, void *))h_old.sa_sigaction;
        } else {
            oldact->_u._sa_handler = h_old.sa_handler;
        }
        oldact->sa_mask = host_to_bionic_sigset(&h_old.sa_mask);
        oldact->sa_flags = (uint32_t)h_old.sa_flags;
        oldact->sa_restorer = NULL;
    }
    return r;
}

ABI_HIDDEN int abi_sigsuspend(const bionic_sigset_t *mask) {
    if (!mask) {
        errno = EFAULT;
        return -1;
    }
    sigset_t hset;
    bionic_to_host_sigset(*mask, &hset);
    return sigsuspend(&hset);
}

ABI_HIDDEN int abi_pthread_sigmask(int how, const bionic_sigset_t *set, bionic_sigset_t *oldset) {
    sigset_t h_set, h_old;
    if (set) {
        bionic_to_host_sigset(*set, &h_set);
    }
    int r = pthread_sigmask(how, set ? &h_set : NULL, oldset ? &h_old : NULL);
    if (r == 0 && oldset) {
        *oldset = host_to_bionic_sigset(&h_old);
    }
    return r;
}

ABI_HIDDEN void *abi_bsd_signal(int signum, void (*handler)(int)) {
    bionic_sigaction act, oldact;
    memset(&act, 0, sizeof(act));
    act._u._sa_handler = handler;
    act.sa_flags = BIONIC_SA_RESTART;
    if (abi_sigaction(signum, &act, &oldact) != 0) {
        return (void *)SIG_ERR;
    }
    return (void *)oldact._u._sa_handler;
}
