#define _GNU_SOURCE
#include "loader/abi_functions.h"
#include "loader/jni_and_stubs.h"
#include "loader/so_util.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <locale.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <zlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

extern char **environ;

/* Unwind & C++ runtime symbols provided by linked libgcc_eh / libstdc++ */
extern void _Unwind_Backtrace(void);
extern void _Unwind_Complete(void);
extern void _Unwind_DeleteException(void);
extern void _Unwind_GetDataRelBase(void);
extern void _Unwind_GetLanguageSpecificData(void);
extern void _Unwind_GetRegionStart(void);
extern void _Unwind_GetTextRelBase(void);
extern void _Unwind_RaiseException(void);
extern void _Unwind_Resume(void);
extern void _Unwind_Resume_or_Rethrow(void);
extern void _Unwind_VRS_Get(void);
extern void _Unwind_VRS_Set(void);
extern void __gnu_unwind_frame(void);
extern void __aeabi_unwind_cpp_pr0(void);
extern void __aeabi_unwind_cpp_pr1(void);
extern void __cxa_begin_cleanup(void);
extern void __cxa_call_unexpected(void);
extern void __cxa_type_match(void);

#if defined(__arm__)
extern void abi___aeabi_ldivmod(void);
#endif
extern int abi___aeabi_idiv0(void);
extern uint64_t abi___aeabi_ldiv0(void);
extern uint64_t abi___gnu_uldivmod_helper(uint64_t a, uint64_t b, uint64_t *rem);
extern uint64_t abi___aeabi_llsl(uint64_t v, int shift);
extern uint64_t abi___aeabi_llsr(uint64_t v, int shift);
extern void *abi___aeabi_memcpy(void *dst, const void *src, size_t n);
extern void *abi___aeabi_memmove(void *dst, const void *src, size_t n);
extern void *abi___aeabi_memset(void *s, size_t n, int c);

#if !defined(__arm__)
static void abi___aeabi_ldivmod(void) {}
#endif

static uintptr_t g_dummy_data_start = 0;

static void *abi_memalign(size_t alignment, size_t size) {
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment < sizeof(void *) ? sizeof(void *) : alignment, size) != 0) {
        return NULL;
    }
    return ptr;
}

static void abi_exit(int status) {
    if (status != 0) {
        uintptr_t lr = (uintptr_t)__builtin_return_address(0);
        fprintf(stderr, "[abi_exit] status=%d caller_lr=0x%lx", status, (unsigned long)lr);
        for (so_module *m = so_first_module(); m; m = m->next) {
            if (lr >= m->load_base + m->min_vaddr && lr < m->load_base + m->min_vaddr + m->map_size) {
                fprintf(stderr, " (%s +0x%lx)", m->name, (unsigned long)(lr - m->load_base));
            }
        }
        fprintf(stderr, "\n");
        fflush(stderr);
    }
    exit(status);
}

static const so_default_dynlib k_talos_dynlib[] = {
    /* Bionic internals & linker */
    {"__aeabi_atexit",                          (uintptr_t)abi___aeabi_atexit},
    {"__aeabi_idiv0",                           (uintptr_t)abi___aeabi_idiv0},
    {"__aeabi_ldiv0",                           (uintptr_t)abi___aeabi_ldiv0},
    {"__aeabi_ldivmod",                         (uintptr_t)abi___aeabi_ldivmod},
    {"__aeabi_llsl",                            (uintptr_t)abi___aeabi_llsl},
    {"__aeabi_llsr",                            (uintptr_t)abi___aeabi_llsr},
    {"__aeabi_memcpy",                          (uintptr_t)abi___aeabi_memcpy},
    {"__aeabi_memmove",                         (uintptr_t)abi___aeabi_memmove},
    {"__aeabi_memset",                          (uintptr_t)abi___aeabi_memset},
    {"__aeabi_unwind_cpp_pr0",                  (uintptr_t)__aeabi_unwind_cpp_pr0},
    {"__aeabi_unwind_cpp_pr1",                  (uintptr_t)__aeabi_unwind_cpp_pr1},
    {"__android_log_print",                     (uintptr_t)abi___android_log_print},
    {"__android_log_vprint",                    (uintptr_t)abi___android_log_vprint},
    {"__android_log_write",                     (uintptr_t)abi___android_log_write},
    {"__assert2",                               (uintptr_t)abi___assert2},
    {"__cxa_atexit",                            (uintptr_t)abi___cxa_atexit},
    {"__cxa_begin_cleanup",                     (uintptr_t)__cxa_begin_cleanup},
    {"__cxa_call_unexpected",                   (uintptr_t)__cxa_call_unexpected},
    {"__cxa_finalize",                          (uintptr_t)abi___cxa_finalize},
    {"__cxa_pure_virtual",                      (uintptr_t)abi___cxa_pure_virtual},
    {"__cxa_type_match",                        (uintptr_t)__cxa_type_match},
    {"__data_start",                            (uintptr_t)&g_dummy_data_start},
    {"__errno",                                 (uintptr_t)abi___errno},
    {"__gnu_Unwind_Find_exidx",                 (uintptr_t)abi___gnu_Unwind_Find_exidx},
    {"__gnu_uldivmod_helper",                   (uintptr_t)abi___gnu_uldivmod_helper},
    {"__gnu_unwind_frame",                      (uintptr_t)__gnu_unwind_frame},
    {"__google_potentially_blocking_region_begin",(uintptr_t)abi___google_potentially_blocking_region_begin},
    {"__google_potentially_blocking_region_end",(uintptr_t)abi___google_potentially_blocking_region_end},
    {"__page_size",                             (uintptr_t)&abi___page_size},
    {"__pthread_cleanup_pop",                   (uintptr_t)abi___pthread_cleanup_pop},
    {"__pthread_cleanup_push",                  (uintptr_t)abi___pthread_cleanup_push},
    {"__sF",                                    (uintptr_t)abi_bionic_sF},
    {"__stack_chk_fail",                        (uintptr_t)abi___stack_chk_fail},
    {"__stack_chk_guard",                       (uintptr_t)&abi___stack_chk_guard},
    {"__system_property_get",                   (uintptr_t)abi___system_property_get},
    {"_ctype_",                                 (uintptr_t)&abi__ctype_},
    {"_tolower_tab_",                           (uintptr_t)&abi__tolower_tab_},
    {"_toupper_tab_",                           (uintptr_t)&abi__toupper_tab_},
    {"_Unwind_Backtrace",                       (uintptr_t)_Unwind_Backtrace},
    {"_Unwind_Complete",                        (uintptr_t)_Unwind_Complete},
    {"_Unwind_DeleteException",                 (uintptr_t)_Unwind_DeleteException},
    {"_Unwind_GetDataRelBase",                  (uintptr_t)_Unwind_GetDataRelBase},
    {"_Unwind_GetLanguageSpecificData",         (uintptr_t)_Unwind_GetLanguageSpecificData},
    {"_Unwind_GetRegionStart",                  (uintptr_t)_Unwind_GetRegionStart},
    {"_Unwind_GetTextRelBase",                  (uintptr_t)_Unwind_GetTextRelBase},
    {"_Unwind_RaiseException",                  (uintptr_t)_Unwind_RaiseException},
    {"_Unwind_Resume",                          (uintptr_t)_Unwind_Resume},
    {"_Unwind_Resume_or_Rethrow",               (uintptr_t)_Unwind_Resume_or_Rethrow},
    {"_Unwind_VRS_Get",                         (uintptr_t)_Unwind_VRS_Get},
    {"_Unwind_VRS_Set",                         (uintptr_t)_Unwind_VRS_Set},
    {"_ZdlPv",                                  (uintptr_t)abi_operator_delete},
    {"data_start",                              (uintptr_t)&g_dummy_data_start},

    /* Pthread, semaphores, signals, setjmp */
    {"bsd_signal",                              (uintptr_t)abi_bsd_signal},
    {"gettid",                                  (uintptr_t)abi_gettid},
#if defined(__arm__)
    {"longjmp",                                 (uintptr_t)abi_longjmp},
#endif
    {"pthread_attr_destroy",                    (uintptr_t)abi_pthread_attr_destroy},
    {"pthread_attr_getdetachstate",             (uintptr_t)abi_pthread_attr_getdetachstate},
    {"pthread_attr_getstack",                   (uintptr_t)abi_pthread_attr_getstack},
    {"pthread_attr_init",                       (uintptr_t)abi_pthread_attr_init},
    {"pthread_attr_setdetachstate",             (uintptr_t)abi_pthread_attr_setdetachstate},
    {"pthread_attr_setschedparam",              (uintptr_t)abi_pthread_attr_setschedparam},
    {"pthread_attr_setschedpolicy",             (uintptr_t)abi_pthread_attr_setschedpolicy},
    {"pthread_attr_setstacksize",               (uintptr_t)abi_pthread_attr_setstacksize},
    {"pthread_cond_broadcast",                  (uintptr_t)abi_pthread_cond_broadcast},
    {"pthread_cond_destroy",                    (uintptr_t)abi_pthread_cond_destroy},
    {"pthread_cond_init",                       (uintptr_t)abi_pthread_cond_init},
    {"pthread_cond_signal",                     (uintptr_t)abi_pthread_cond_signal},
    {"pthread_cond_timedwait",                  (uintptr_t)abi_pthread_cond_timedwait},
    {"pthread_cond_timedwait_monotonic_np",     (uintptr_t)abi_pthread_cond_timedwait_monotonic_np},
    {"pthread_cond_timedwait_relative_np",      (uintptr_t)abi_pthread_cond_timedwait_relative_np},
    {"pthread_cond_wait",                       (uintptr_t)abi_pthread_cond_wait},
    {"pthread_create",                          (uintptr_t)abi_pthread_create},
    {"pthread_detach",                          (uintptr_t)abi_pthread_detach},
    {"pthread_equal",                           (uintptr_t)abi_pthread_equal},
    {"pthread_exit",                            (uintptr_t)abi_pthread_exit},
    {"pthread_getattr_np",                      (uintptr_t)abi_pthread_getattr_np},
    {"pthread_getschedparam",                   (uintptr_t)abi_pthread_getschedparam},
    {"pthread_getspecific",                     (uintptr_t)abi_pthread_getspecific},
    {"pthread_join",                            (uintptr_t)abi_pthread_join},
    {"pthread_key_create",                      (uintptr_t)abi_pthread_key_create},
    {"pthread_key_delete",                      (uintptr_t)abi_pthread_key_delete},
    {"pthread_mutex_destroy",                   (uintptr_t)abi_pthread_mutex_destroy},
    {"pthread_mutex_init",                      (uintptr_t)abi_pthread_mutex_init},
    {"pthread_mutex_lock",                      (uintptr_t)abi_pthread_mutex_lock},
    {"pthread_mutex_trylock",                   (uintptr_t)abi_pthread_mutex_trylock},
    {"pthread_mutex_unlock",                    (uintptr_t)abi_pthread_mutex_unlock},
    {"pthread_mutexattr_destroy",               (uintptr_t)abi_pthread_mutexattr_destroy},
    {"pthread_mutexattr_init",                  (uintptr_t)abi_pthread_mutexattr_init},
    {"pthread_mutexattr_settype",               (uintptr_t)abi_pthread_mutexattr_settype},
    {"pthread_once",                            (uintptr_t)abi_pthread_once},
    {"pthread_self",                            (uintptr_t)abi_pthread_self},
    {"pthread_setname_np",                      (uintptr_t)abi_pthread_setname_np},
    {"pthread_setschedparam",                   (uintptr_t)abi_pthread_setschedparam},
    {"pthread_setspecific",                     (uintptr_t)abi_pthread_setspecific},
    {"pthread_sigmask",                         (uintptr_t)abi_pthread_sigmask},
    {"sched_get_priority_max",                  (uintptr_t)sched_get_priority_max},
    {"sched_get_priority_min",                  (uintptr_t)sched_get_priority_min},
    {"sched_yield",                             (uintptr_t)sched_yield},
    {"sem_destroy",                             (uintptr_t)abi_sem_destroy},
    {"sem_getvalue",                            (uintptr_t)abi_sem_getvalue},
    {"sem_init",                                (uintptr_t)abi_sem_init},
    {"sem_post",                                (uintptr_t)abi_sem_post},
    {"sem_timedwait",                           (uintptr_t)abi_sem_timedwait},
    {"sem_trywait",                             (uintptr_t)abi_sem_trywait},
    {"sem_wait",                                (uintptr_t)abi_sem_wait},
#if defined(__arm__)
    {"setjmp",                                  (uintptr_t)abi_setjmp},
#endif
    {"sigaction",                               (uintptr_t)abi_sigaction},
#if defined(__arm__)
    {"siglongjmp",                              (uintptr_t)abi_siglongjmp},
    {"sigsetjmp",                               (uintptr_t)abi_sigsetjmp},
#endif
    {"sigsuspend",                              (uintptr_t)abi_sigsuspend},
    {"tkill",                                   (uintptr_t)abi_tkill},

    /* Dynamic linker, sysconf, SHA1, strings, net, filesystem, libc/POSIX */
    {"SHA1Final",                               (uintptr_t)abi_SHA1Final},
    {"SHA1Init",                                (uintptr_t)abi_SHA1Init},
    {"SHA1Update",                              (uintptr_t)abi_SHA1Update},
    {"abort",                                   (uintptr_t)abort},
    {"accept",                                  (uintptr_t)accept},
    {"access",                                  (uintptr_t)abi_access},
    {"atoll",                                   (uintptr_t)atoll},
    {"atoi",                                    (uintptr_t)atoi},
    {"atol",                                    (uintptr_t)atol},
    {"bind",                                    (uintptr_t)bind},
    {"bsearch",                                 (uintptr_t)bsearch},
    {"btowc",                                   (uintptr_t)btowc},
    {"calloc",                                  (uintptr_t)calloc},
    {"chdir",                                   (uintptr_t)abi_chdir},
    {"chmod",                                   (uintptr_t)abi_chmod},
    {"chown",                                   (uintptr_t)abi_chown},
    {"clearerr",                                (uintptr_t)abi_clearerr},
    {"clock",                                   (uintptr_t)clock},
    {"clock_getres",                            (uintptr_t)clock_getres},
    {"clock_gettime",                           (uintptr_t)clock_gettime},
    {"close",                                   (uintptr_t)close},
    {"closedir",                                (uintptr_t)abi_closedir},
    {"connect",                                 (uintptr_t)connect},
    {"div",                                     (uintptr_t)div},
    {"dladdr",                                  (uintptr_t)dladdr},
    {"dlclose",                                 (uintptr_t)abi_dlclose},
    {"dlerror",                                 (uintptr_t)abi_dlerror},
    {"dlopen",                                  (uintptr_t)abi_dlopen},
    {"dlsym",                                   (uintptr_t)abi_dlsym},
    {"dup2",                                    (uintptr_t)dup2},
    {"environ",                                 (uintptr_t)&environ},
    {"execl",                                   (uintptr_t)abi_execl},
    {"exit",                                    (uintptr_t)abi_exit},
    {"fclose",                                  (uintptr_t)abi_fclose},
    {"fcntl",                                   (uintptr_t)abi_fcntl},
    {"fdopen",                                  (uintptr_t)abi_fdopen},
    {"ferror",                                  (uintptr_t)abi_ferror},
    {"fflush",                                  (uintptr_t)abi_fflush},
    {"fgets",                                   (uintptr_t)abi_fgets},
    {"flock",                                   (uintptr_t)flock},
    {"fopen",                                   (uintptr_t)abi_fopen},
    {"fork",                                    (uintptr_t)abi_fork},
    {"fprintf",                                 (uintptr_t)abi_fprintf},
    {"fputc",                                   (uintptr_t)abi_fputc},
    {"fputs",                                   (uintptr_t)abi_fputs},
    {"fread",                                   (uintptr_t)abi_fread},
    {"free",                                    (uintptr_t)free},
    {"freeaddrinfo",                            (uintptr_t)abi_freeaddrinfo},
    {"fscanf",                                  (uintptr_t)abi_fscanf},
    {"fseek",                                   (uintptr_t)abi_fseek},
    {"fseeko",                                  (uintptr_t)abi_fseeko},
    {"fstat",                                   (uintptr_t)abi_fstat},
    {"fsync",                                   (uintptr_t)fsync},
    {"ftell",                                   (uintptr_t)abi_ftell},
    {"ftello",                                  (uintptr_t)abi_ftello},
    {"ftruncate",                               (uintptr_t)ftruncate},
    {"fwrite",                                  (uintptr_t)abi_fwrite},
    {"gai_strerror",                            (uintptr_t)abi_gai_strerror},
    {"getaddrinfo",                             (uintptr_t)abi_getaddrinfo},
    {"getc",                                    (uintptr_t)abi_fgetc},
    {"getcwd",                                  (uintptr_t)getcwd},
    {"getenv",                                  (uintptr_t)getenv},
    {"gethostbyname",                           (uintptr_t)gethostbyname},
    {"gethostname",                             (uintptr_t)gethostname},
    {"getnameinfo",                             (uintptr_t)abi_getnameinfo},
    {"getopt",                                  (uintptr_t)getopt},
    {"getpeername",                             (uintptr_t)getpeername},
    {"getpid",                                  (uintptr_t)getpid},
    {"getpwuid",                                (uintptr_t)abi_getpwuid},
    {"getsockname",                             (uintptr_t)getsockname},
    {"getsockopt",                              (uintptr_t)getsockopt},
    {"gettimeofday",                            (uintptr_t)gettimeofday},
    {"getuid",                                  (uintptr_t)getuid},
    {"getwc",                                   (uintptr_t)abi_getwc},
    {"gmtime",                                  (uintptr_t)gmtime},
    {"inet_addr",                               (uintptr_t)inet_addr},
    {"inet_aton",                               (uintptr_t)inet_aton},
    {"inet_ntoa",                               (uintptr_t)inet_ntoa},
    {"inet_ntop",                               (uintptr_t)inet_ntop},
    {"inet_pton",                               (uintptr_t)inet_pton},
    {"ioctl",                                   (uintptr_t)ioctl},
    {"isatty",                                  (uintptr_t)isatty},
    {"iswctype",                                (uintptr_t)iswctype},
    {"kill",                                    (uintptr_t)kill},
    {"listen",                                  (uintptr_t)listen},
    {"localtime",                               (uintptr_t)localtime},
    {"localtime_r",                             (uintptr_t)abi_localtime_r},
    {"lrand48",                                 (uintptr_t)lrand48},
    {"lseek",                                   (uintptr_t)lseek},
    {"lstat",                                   (uintptr_t)abi_lstat},
    {"malloc",                                  (uintptr_t)malloc},
    {"mbrtowc",                                 (uintptr_t)abi_mbrtowc},
    {"memalign",                                (uintptr_t)abi_memalign},
    {"memchr",                                  (uintptr_t)memchr},
    {"memcmp",                                  (uintptr_t)memcmp},
    {"memcpy",                                  (uintptr_t)memcpy},
    {"memmem",                                  (uintptr_t)memmem},
    {"memmove",                                 (uintptr_t)memmove},
    {"memset",                                  (uintptr_t)memset},
    {"mkdir",                                   (uintptr_t)abi_mkdir},
    {"mktime",                                  (uintptr_t)mktime},
    {"mmap",                                    (uintptr_t)mmap},
    {"mprotect",                                (uintptr_t)mprotect},
    {"munmap",                                  (uintptr_t)munmap},
    {"nanosleep",                               (uintptr_t)nanosleep},
    {"open",                                    (uintptr_t)abi_open},
    {"optarg",                                  (uintptr_t)&optarg},
    {"optind",                                  (uintptr_t)&optind},
    {"opendir",                                 (uintptr_t)abi_opendir},
    {"pclose",                                  (uintptr_t)pclose},
    {"perror",                                  (uintptr_t)abi_perror},
    {"pipe",                                    (uintptr_t)pipe},
    {"poll",                                    (uintptr_t)poll},
    {"popen",                                   (uintptr_t)popen},
    {"prctl",                                   (uintptr_t)prctl},
    {"printf",                                  (uintptr_t)printf},
    {"ptrace",                                  (uintptr_t)abi_ptrace},
    {"putc",                                    (uintptr_t)abi_fputc},
    {"putchar",                                 (uintptr_t)putchar},
    {"puts",                                    (uintptr_t)puts},
    {"putwc",                                   (uintptr_t)abi_putwc},
    {"qsort",                                   (uintptr_t)qsort},
    {"raise",                                   (uintptr_t)raise},
    {"read",                                    (uintptr_t)read},
    {"readdir",                                 (uintptr_t)abi_readdir},
    {"readlink",                                (uintptr_t)abi_readlink},
    {"realloc",                                 (uintptr_t)realloc},
    {"recv",                                    (uintptr_t)recv},
    {"recvfrom",                                (uintptr_t)recvfrom},
    {"recvmsg",                                 (uintptr_t)recvmsg},
    {"remove",                                  (uintptr_t)abi_remove},
    {"rename",                                  (uintptr_t)abi_rename},
    {"rmdir",                                   (uintptr_t)abi_rmdir},
    {"select",                                  (uintptr_t)select},
    {"send",                                    (uintptr_t)send},
    {"sendfile",                                (uintptr_t)sendfile},
    {"sendmsg",                                 (uintptr_t)sendmsg},
    {"sendto",                                  (uintptr_t)sendto},
    {"setenv",                                  (uintptr_t)setenv},
    {"setlocale",                               (uintptr_t)setlocale},
    {"setsockopt",                              (uintptr_t)setsockopt},
    {"setvbuf",                                 (uintptr_t)abi_setvbuf},
    {"shutdown",                                (uintptr_t)shutdown},
    {"sleep",                                   (uintptr_t)sleep},
    {"snprintf",                                (uintptr_t)snprintf},
    {"socket",                                  (uintptr_t)socket},
    {"sprintf",                                 (uintptr_t)sprintf},
    {"srand48",                                 (uintptr_t)srand48},
    {"sscanf",                                  (uintptr_t)sscanf},
    {"stat",                                    (uintptr_t)abi_stat},
    {"statfs",                                  (uintptr_t)abi_statfs},
    {"strcasecmp",                              (uintptr_t)strcasecmp},
    {"strcasestr",                              (uintptr_t)strcasestr},
    {"strcat",                                  (uintptr_t)strcat},
    {"strchr",                                  (uintptr_t)strchr},
    {"strcmp",                                  (uintptr_t)strcmp},
    {"strcoll",                                 (uintptr_t)strcoll},
    {"strcpy",                                  (uintptr_t)strcpy},
    {"strdup",                                  (uintptr_t)strdup},
    {"strerror",                                (uintptr_t)strerror},
    {"strftime",                                (uintptr_t)strftime},
    {"strlcpy",                                 (uintptr_t)abi_strlcpy},
    {"strlen",                                  (uintptr_t)strlen},
    {"strncasecmp",                             (uintptr_t)strncasecmp},
    {"strncat",                                 (uintptr_t)strncat},
    {"strncmp",                                 (uintptr_t)strncmp},
    {"strncpy",                                 (uintptr_t)strncpy},
    {"strpbrk",                                 (uintptr_t)strpbrk},
    {"strrchr",                                 (uintptr_t)strrchr},
    {"strsep",                                  (uintptr_t)strsep},
    {"strstr",                                  (uintptr_t)strstr},
    {"strtok",                                  (uintptr_t)strtok},
    {"strtol",                                  (uintptr_t)strtol},
    {"strtoul",                                 (uintptr_t)strtoul},
    {"strtoull",                                (uintptr_t)strtoull},
    {"strxfrm",                                 (uintptr_t)strxfrm},
    {"swscanf",                                 (uintptr_t)swscanf},
    {"syscall",                                 (uintptr_t)abi_syscall},
    {"sys_siglist",                             (uintptr_t)&sys_siglist},
    {"sysconf",                                 (uintptr_t)abi_sysconf},
    {"time",                                    (uintptr_t)time},
    {"towlower",                                (uintptr_t)towlower},
    {"towupper",                                (uintptr_t)towupper},
    {"truncate",                                (uintptr_t)abi_truncate},
    {"uname",                                   (uintptr_t)uname},
    {"ungetc",                                  (uintptr_t)abi_ungetc},
    {"ungetwc",                                 (uintptr_t)abi_ungetwc},
    {"unlink",                                  (uintptr_t)abi_unlink},
    {"unsetenv",                                (uintptr_t)unsetenv},
    {"usleep",                                  (uintptr_t)usleep},
    {"utime",                                   (uintptr_t)abi_utime},
    {"vasprintf",                               (uintptr_t)abi_vasprintf},
    {"vfprintf",                                (uintptr_t)abi_vfprintf},
    {"vprintf",                                 (uintptr_t)vprintf},
    {"vsnprintf",                               (uintptr_t)vsnprintf},
    {"vsprintf",                                (uintptr_t)vsprintf},
    {"waitpid",                                 (uintptr_t)waitpid},
    {"wcrtomb",                                 (uintptr_t)abi_wcrtomb},
    {"wcscat",                                  (uintptr_t)wcscat},
    {"wcscmp",                                  (uintptr_t)wcscmp},
    {"wcscoll",                                 (uintptr_t)wcscoll},
    {"wcscpy",                                  (uintptr_t)wcscpy},
    {"wcsftime",                                (uintptr_t)wcsftime},
    {"wcslen",                                  (uintptr_t)wcslen},
    {"wcsncat",                                 (uintptr_t)wcsncat},
    {"wcsncmp",                                 (uintptr_t)wcsncmp},
    {"wcsncpy",                                 (uintptr_t)wcsncpy},
    {"wcstol",                                  (uintptr_t)wcstol},
    {"wcsxfrm",                                 (uintptr_t)wcsxfrm},
    {"wctob",                                   (uintptr_t)wctob},
    {"wctype",                                  (uintptr_t)wctype},
    {"wmemchr",                                 (uintptr_t)wmemchr},
    {"wmemcmp",                                 (uintptr_t)wmemcmp},
    {"wmemcpy",                                 (uintptr_t)wmemcpy},
    {"wmemmove",                                (uintptr_t)wmemmove},
    {"wmemset",                                 (uintptr_t)wmemset},
    {"wprintf",                                 (uintptr_t)wprintf},
    {"write",                                   (uintptr_t)write},
    {"writev",                                  (uintptr_t)writev},

    /* zlib */
    {"adler32",                                 (uintptr_t)adler32},
    {"compress",                                (uintptr_t)compress},
    {"crc32",                                   (uintptr_t)crc32},
    {"deflate",                                 (uintptr_t)deflate},
    {"deflateEnd",                              (uintptr_t)deflateEnd},
    {"deflateInit2_",                           (uintptr_t)deflateInit2_},
    {"deflateInit_",                            (uintptr_t)deflateInit_},
    {"inflate",                                 (uintptr_t)inflate},
    {"inflateEnd",                              (uintptr_t)inflateEnd},
    {"inflateInit2_",                           (uintptr_t)inflateInit2_},
    {"inflateInit_",                            (uintptr_t)inflateInit_},
    {"inflateReset",                            (uintptr_t)inflateReset},
    {"uncompress",                              (uintptr_t)uncompress},
};

static so_default_dynlib g_combined_dynlib[1536];
static size_t g_combined_count = 0;
static pthread_once_t g_combined_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_dynlib_mtx = PTHREAD_MUTEX_INITIALIZER;

static void append_entries(const so_default_dynlib *src, size_t n) {
    size_t cap = sizeof(g_combined_dynlib) / sizeof(g_combined_dynlib[0]);
    for (size_t i = 0; i < n && g_combined_count < cap; i++) {
        g_combined_dynlib[g_combined_count++] = src[i];
    }
}

static void init_combined_dynlib(void) {
    size_t n_math = 0, n_egl = 0, n_ndk = 0;
    const so_default_dynlib *math_e = softfp_math_get_entries(&n_math);
    const so_default_dynlib *egl_e = egl_m1_get_entries(&n_egl);
    const so_default_dynlib *ndk_e = ndk_m1_get_entries(&n_ndk);

    append_entries(k_talos_dynlib, sizeof(k_talos_dynlib) / sizeof(k_talos_dynlib[0]));
    append_entries(math_e, n_math);
    append_entries(egl_e, n_egl);
    append_entries(ndk_e, n_ndk);
}

int talos_dynlib_register(const so_default_dynlib *entries, size_t count) {
    if (!entries && count > 0) return -1;
    pthread_once(&g_combined_once, init_combined_dynlib);
    pthread_mutex_lock(&g_dynlib_mtx);
    size_t cap = sizeof(g_combined_dynlib) / sizeof(g_combined_dynlib[0]);
    for (size_t i = 0; i < count; i++) {
        if (!entries[i].symbol) continue;
        int replaced = 0;
        for (size_t j = 0; j < g_combined_count; j++) {
            if (strcmp(g_combined_dynlib[j].symbol, entries[i].symbol) == 0) {
                g_combined_dynlib[j].func = entries[i].func;
                replaced = 1;
                break;
            }
        }
        if (!replaced) {
            if (g_combined_count >= cap) {
                pthread_mutex_unlock(&g_dynlib_mtx);
                fprintf(stderr, "[dynlib_table] Overflow registering '%s' (cap=%zu)\n",
                        entries[i].symbol, cap);
                return -1;
            }
            g_combined_dynlib[g_combined_count++] = entries[i];
        }
    }
    pthread_mutex_unlock(&g_dynlib_mtx);
    return 0;
}

const so_default_dynlib *talos_get_dynlib(size_t *out_count) {
    pthread_once(&g_combined_once, init_combined_dynlib);
    pthread_mutex_lock(&g_dynlib_mtx);
    if (out_count) {
        *out_count = g_combined_count;
    }
    pthread_mutex_unlock(&g_dynlib_mtx);
    return g_combined_dynlib;
}

uintptr_t talos_lookup_dynlib(const char *name) {
    if (!name) return 0;
    pthread_once(&g_combined_once, init_combined_dynlib);
    pthread_mutex_lock(&g_dynlib_mtx);
    uintptr_t res = 0;
    for (size_t i = 0; i < g_combined_count; i++) {
        if (strcmp(g_combined_dynlib[i].symbol, name) == 0) {
            res = g_combined_dynlib[i].func;
            break;
        }
    }
    pthread_mutex_unlock(&g_dynlib_mtx);
    return res;
}
