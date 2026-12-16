#ifndef LOADER_ABI_FUNCTIONS_H
#define LOADER_ABI_FUNCTIONS_H

#include "loader/abi_bionic.h"

#include <stdarg.h>
#include <sys/types.h>
#include <time.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Errno, stdio (__sF), ctype, stack protector */
ABI_HIDDEN int *abi___errno(void);
ABI_HIDDEN extern bionic_FILE abi_bionic_sF[3];
ABI_HIDDEN extern const char *abi__ctype_;
ABI_HIDDEN extern const int16_t *abi__tolower_tab_;
ABI_HIDDEN extern const int16_t *abi__toupper_tab_;
ABI_HIDDEN extern uintptr_t abi___stack_chk_guard;
ABI_HIDDEN extern int abi___page_size;
ABI_HIDDEN void abi___stack_chk_fail(void);

ABI_HIDDEN void *abi_fopen(const char *path, const char *mode);
ABI_HIDDEN void *abi_fdopen(int fd, const char *mode);
ABI_HIDDEN int abi_fclose(void *fp);
ABI_HIDDEN size_t abi_fread(void *ptr, size_t size, size_t nmemb, void *fp);
ABI_HIDDEN size_t abi_fwrite(const void *ptr, size_t size, size_t nmemb, void *fp);
ABI_HIDDEN int abi_fgetc(void *fp);
ABI_HIDDEN int abi_fputc(int c, void *fp);
ABI_HIDDEN int abi_fputs(const char *s, void *fp);
ABI_HIDDEN char *abi_fgets(char *s, int size, void *fp);
ABI_HIDDEN int abi_ungetc(int c, void *fp);
ABI_HIDDEN int abi_fflush(void *fp);
ABI_HIDDEN int abi_fseek(void *fp, long offset, int whence);
ABI_HIDDEN long abi_ftell(void *fp);
ABI_HIDDEN int abi_fseeko(void *fp, long offset, int whence);
ABI_HIDDEN long abi_ftello(void *fp);
ABI_HIDDEN int abi_vasprintf(char **strp, const char *fmt, va_list ap);
ABI_HIDDEN void abi___assert2(const char *file, int line, const char *func, const char *failedexpr) __attribute__((noreturn));
ABI_HIDDEN void abi_clearerr(void *fp);
ABI_HIDDEN int abi_ferror(void *fp);
ABI_HIDDEN int abi_setvbuf(void *fp, char *buf, int mode, size_t size);
ABI_HIDDEN int abi_fprintf(void *fp, const char *fmt, ...);
ABI_HIDDEN int abi_vfprintf(void *fp, const char *fmt, va_list ap);
ABI_HIDDEN int abi_fscanf(void *fp, const char *fmt, ...);
ABI_HIDDEN void abi_perror(const char *s);
ABI_HIDDEN wint_t abi_getwc(void *fp);
ABI_HIDDEN wint_t abi_putwc(wchar_t wc, void *fp);
ABI_HIDDEN wint_t abi_ungetwc(wint_t wc, void *fp);
ABI_HIDDEN size_t abi_mbrtowc(wchar_t *pwc, const char *s, size_t n, bionic_mbstate_t *ps);
ABI_HIDDEN size_t abi_wcrtomb(char *s, wchar_t wc, bionic_mbstate_t *ps);

/* Stat, dirent, filesystem path redirection */
ABI_HIDDEN int abi_stat(const char *path, bionic_stat64 *st);
ABI_HIDDEN int abi_lstat(const char *path, bionic_stat64 *st);
ABI_HIDDEN int abi_fstat(int fd, bionic_stat64 *st);
ABI_HIDDEN int abi_statfs(const char *path, bionic_statfs *st);
ABI_HIDDEN void *abi_opendir(const char *name);
ABI_HIDDEN bionic_dirent *abi_readdir(void *dirp);
ABI_HIDDEN int abi_closedir(void *dirp);
ABI_HIDDEN int abi_open(const char *pathname, int flags, ...);
ABI_HIDDEN int abi_access(const char *pathname, int mode);
ABI_HIDDEN int abi_mkdir(const char *pathname, unsigned int mode);
ABI_HIDDEN int abi_rmdir(const char *pathname);
ABI_HIDDEN int abi_unlink(const char *pathname);
ABI_HIDDEN int abi_remove(const char *pathname);
ABI_HIDDEN int abi_chown(const char *pathname, uint32_t owner, uint32_t group);
ABI_HIDDEN int abi_rename(const char *oldpath, const char *newpath);
ABI_HIDDEN int abi_chdir(const char *path);
ABI_HIDDEN int abi_chmod(const char *pathname, unsigned int mode);
ABI_HIDDEN ssize_t abi_readlink(const char *pathname, char *buf, size_t bufsiz);
ABI_HIDDEN int abi_truncate(const char *path, long length);
ABI_HIDDEN int abi_utime(const char *filename, const void *times);

/* Pthread, semaphores, and Bionic cleanup / _np waits */
ABI_HIDDEN int abi_pthread_create(bionic_pthread_t *thread, const bionic_pthread_attr_t *attr,
                                  void *(*start_routine)(void *), void *arg);
ABI_HIDDEN bionic_pthread_t abi_pthread_self(void);
ABI_HIDDEN int abi_pthread_equal(bionic_pthread_t t1, bionic_pthread_t t2);
ABI_HIDDEN int abi_pthread_join(bionic_pthread_t thread, void **retval);
ABI_HIDDEN int abi_pthread_detach(bionic_pthread_t thread);
ABI_HIDDEN void abi_pthread_exit(void *retval);
ABI_HIDDEN int abi_pthread_attr_init(bionic_pthread_attr_t *attr);
ABI_HIDDEN int abi_pthread_attr_destroy(bionic_pthread_attr_t *attr);
ABI_HIDDEN int abi_pthread_attr_setdetachstate(bionic_pthread_attr_t *attr, int detachstate);
ABI_HIDDEN int abi_pthread_attr_getdetachstate(const bionic_pthread_attr_t *attr, int *detachstate);
ABI_HIDDEN int abi_pthread_attr_setstacksize(bionic_pthread_attr_t *attr, size_t stacksize);
ABI_HIDDEN int abi_pthread_attr_getstack(const bionic_pthread_attr_t *attr, void **stackaddr, size_t *stacksize);
ABI_HIDDEN int abi_pthread_attr_setschedparam(bionic_pthread_attr_t *attr, const void *param);
ABI_HIDDEN int abi_pthread_attr_setschedpolicy(bionic_pthread_attr_t *attr, int policy);
ABI_HIDDEN int abi_pthread_getattr_np(bionic_pthread_t thread, bionic_pthread_attr_t *attr);
ABI_HIDDEN int abi_pthread_getschedparam(bionic_pthread_t thread, int *policy, void *param);
ABI_HIDDEN int abi_pthread_setschedparam(bionic_pthread_t thread, int policy, const void *param);
ABI_HIDDEN int abi_pthread_setname_np(bionic_pthread_t thread, const char *name);
ABI_HIDDEN int abi_pthread_mutexattr_init(int *attr);
ABI_HIDDEN int abi_pthread_mutexattr_destroy(int *attr);
ABI_HIDDEN int abi_pthread_mutexattr_settype(int *attr, int type);
ABI_HIDDEN int abi_pthread_mutex_init(bionic_pthread_mutex_t *mutex, const int *attr);
ABI_HIDDEN int abi_pthread_mutex_destroy(bionic_pthread_mutex_t *mutex);
ABI_HIDDEN int abi_pthread_mutex_lock(bionic_pthread_mutex_t *mutex);
ABI_HIDDEN int abi_pthread_mutex_trylock(bionic_pthread_mutex_t *mutex);
ABI_HIDDEN int abi_pthread_mutex_unlock(bionic_pthread_mutex_t *mutex);
ABI_HIDDEN int abi_pthread_cond_init(bionic_pthread_cond_t *cond, const void *attr);
ABI_HIDDEN int abi_pthread_cond_destroy(bionic_pthread_cond_t *cond);
ABI_HIDDEN int abi_pthread_cond_wait(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex);
ABI_HIDDEN int abi_pthread_cond_timedwait(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex,
                                          const struct timespec *abstime);
ABI_HIDDEN int abi_pthread_cond_timedwait_monotonic_np(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex,
                                                       const struct timespec *abstime);
ABI_HIDDEN int abi_pthread_cond_timedwait_relative_np(bionic_pthread_cond_t *cond, bionic_pthread_mutex_t *mutex,
                                                      const struct timespec *reltime);
ABI_HIDDEN int abi_pthread_cond_signal(bionic_pthread_cond_t *cond);
ABI_HIDDEN int abi_pthread_cond_broadcast(bionic_pthread_cond_t *cond);
ABI_HIDDEN int abi_pthread_once(volatile int *once_control, void (*init_routine)(void));
ABI_HIDDEN int abi_pthread_key_create(unsigned int *key, void (*destructor)(void *));
ABI_HIDDEN int abi_pthread_key_delete(unsigned int key);
ABI_HIDDEN void *abi_pthread_getspecific(unsigned int key);
ABI_HIDDEN int abi_pthread_setspecific(unsigned int key, const void *value);
ABI_HIDDEN void abi___pthread_cleanup_push(bionic_pthread_cleanup_t *c, void (*routine)(void *), void *arg);
ABI_HIDDEN void abi___pthread_cleanup_pop(bionic_pthread_cleanup_t *c, int execute);
ABI_HIDDEN int abi_sem_init(bionic_sem_t *sem, int pshared, unsigned int value);
ABI_HIDDEN int abi_sem_destroy(bionic_sem_t *sem);
ABI_HIDDEN int abi_sem_wait(bionic_sem_t *sem);
ABI_HIDDEN int abi_sem_trywait(bionic_sem_t *sem);
ABI_HIDDEN int abi_sem_timedwait(bionic_sem_t *sem, const bionic_timespec *abstime);
ABI_HIDDEN int abi_sem_post(bionic_sem_t *sem);
ABI_HIDDEN int abi_sem_getvalue(bionic_sem_t *sem, int *sval);
ABI_HIDDEN int abi_tkill(int tid, int sig);
ABI_HIDDEN int abi_gettid(void);
/* Guest-thread slot registry inspection/reset (reset only when no guest threads run). */
ABI_HIDDEN size_t abi_pthread_active_guest_count(void);
ABI_HIDDEN void abi_pthread_reset_registry(void);

/* Signals & ARM setjmp/longjmp */
ABI_HIDDEN int abi_sigaction(int signum, const bionic_sigaction *act, bionic_sigaction *oldact);
ABI_HIDDEN int abi_sigsuspend(const bionic_sigset_t *mask);
ABI_HIDDEN int abi_pthread_sigmask(int how, const bionic_sigset_t *set, bionic_sigset_t *oldset);
ABI_HIDDEN void *abi_bsd_signal(int signum, void (*handler)(int));
ABI_HIDDEN int abi_setjmp(bionic_jmp_buf env);
ABI_HIDDEN int abi_sigsetjmp(bionic_jmp_buf env, int savesigs);
ABI_HIDDEN void abi_longjmp(bionic_jmp_buf env, int val) __attribute__((noreturn));
ABI_HIDDEN void abi_siglongjmp(bionic_jmp_buf env, int val) __attribute__((noreturn));

/* Dynamic linker, unwind, sysconf, cxa */
ABI_HIDDEN void *abi_dlopen(const char *filename, int flags);
ABI_HIDDEN void *abi_dlsym(void *handle, const char *symbol);
ABI_HIDDEN uintptr_t abi_dlsym_lookup_external(const char *symbol);
ABI_HIDDEN int abi_dlclose(void *handle);
ABI_HIDDEN const char *abi_dlerror(void);
ABI_HIDDEN uintptr_t abi___gnu_Unwind_Find_exidx(uintptr_t pc, int *pcount);
ABI_HIDDEN long abi_sysconf(int name);
ABI_HIDDEN int abi___cxa_atexit(void (*func)(void *), void *arg, void *dso_handle);
ABI_HIDDEN void abi___cxa_finalize(void *dso_handle);
ABI_HIDDEN int abi_cxa_atexit_purge_range(uintptr_t lo, uintptr_t hi);
ABI_HIDDEN int abi___aeabi_atexit(void *arg, void (*func)(void *), void *dso_handle);
ABI_HIDDEN void abi___cxa_pure_virtual(void) __attribute__((noreturn));
ABI_HIDDEN void abi_operator_delete(void *ptr);

/* Networking, SHA1, logging, properties, misc */
ABI_HIDDEN int abi_getaddrinfo(const char *node, const char *service,
                               const bionic_addrinfo *hints, bionic_addrinfo **res);
ABI_HIDDEN void abi_freeaddrinfo(bionic_addrinfo *res);
ABI_HIDDEN int abi_getnameinfo(const void *sa, uint32_t salen, char *host, uint32_t hostlen,
                               char *serv, uint32_t servlen, int flags);
ABI_HIDDEN const char *abi_gai_strerror(int b_ecode);
ABI_HIDDEN void *abi_getpwuid(unsigned int uid);
ABI_HIDDEN int abi_fcntl(int fd, int cmd, ...);
ABI_HIDDEN void abi_SHA1Init(bionic_SHA1_CTX *ctx);
ABI_HIDDEN void abi_SHA1Update(bionic_SHA1_CTX *ctx, const uint8_t *data, uint32_t len);
ABI_HIDDEN void abi_SHA1Final(uint8_t digest[20], bionic_SHA1_CTX *ctx);
ABI_HIDDEN size_t abi_strlcpy(char *dst, const char *src, size_t size);
ABI_HIDDEN int abi___system_property_get(const char *name, char *value);
ABI_HIDDEN int abi___android_log_print(int prio, const char *tag, const char *fmt, ...);
ABI_HIDDEN int abi___android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap);
ABI_HIDDEN int abi___android_log_write(int prio, const char *tag, const char *text);
ABI_HIDDEN void abi___google_potentially_blocking_region_begin(void);
ABI_HIDDEN void abi___google_potentially_blocking_region_end(void);
ABI_HIDDEN long abi_syscall(long number, ...);
ABI_HIDDEN int abi_fork(void);
ABI_HIDDEN int abi_execl(const char *path, const char *arg, ...);
ABI_HIDDEN int abi_ptrace(int request, ...);
ABI_HIDDEN struct tm *abi_localtime_r(const int32_t *timep, struct tm *result);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_ABI_FUNCTIONS_H */
