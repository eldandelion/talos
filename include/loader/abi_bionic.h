#ifndef LOADER_ABI_BIONIC_H
#define LOADER_ABI_BIONIC_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ABI_HIDDEN __attribute__((visibility("hidden")))

#ifdef __cplusplus
#define ABI_STATIC_ASSERT static_assert
#else
#define ABI_STATIC_ASSERT _Static_assert
#endif

#if defined(__arm__)
#define ABI_SOFTFP __attribute__((pcs("aapcs")))
#else
#define ABI_SOFTFP
#endif

/* --------------------------------------------------------------------------
 * Bionic 32-bit ARM ABI layouts (empirically verified against Android ARMv7 ELFs)
 * -------------------------------------------------------------------------- */

/* 32-bit ARM Bionic FILE array (__sF): sizeof(FILE) == 84 bytes (0x54).
 * Verified in libil2cpp.so and libunity.so disassembly:
 *   stdin  = &__sF[0] (+0)
 *   stdout = &__sF[1] (+84)
 *   stderr = &__sF[2] (+168) */
typedef struct {
    uint8_t opaque[84];
} bionic_FILE;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_FILE) == 84, "bionic_FILE must be 84 bytes");
#endif

/* 32-bit ARM Bionic struct stat / stat64 (__STAT64_BODY, 104 bytes). */
typedef struct {
    uint64_t st_dev;
    uint8_t  __pad0[4];
    uint32_t __st_ino;
    uint32_t st_mode;
    uint32_t st_nlink;
    uint32_t st_uid;
    uint32_t st_gid;
    uint64_t st_rdev;
    uint8_t  __pad3[4];
    /* 4-byte ARM EABI alignment pad before int64_t st_size */
    int64_t  st_size;
    uint32_t st_blksize;
    /* 4-byte ARM EABI alignment pad before uint64_t st_blocks */
    uint64_t st_blocks;
    int32_t  st_atime_sec;
    int32_t  st_atime_nsec;
    int32_t  st_mtime_sec;
    int32_t  st_mtime_nsec;
    int32_t  st_ctime_sec;
    int32_t  st_ctime_nsec;
    uint64_t st_ino;
} bionic_stat64;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_stat64) == 104, "bionic_stat64 must be 104 bytes on 32-bit ARM");
ABI_STATIC_ASSERT(offsetof(bionic_stat64, st_size) == 48, "bionic_stat64.st_size offset mismatch");
ABI_STATIC_ASSERT(offsetof(bionic_stat64, st_blocks) == 64, "bionic_stat64.st_blocks offset mismatch");
ABI_STATIC_ASSERT(offsetof(bionic_stat64, st_ino) == 96, "bionic_stat64.st_ino offset mismatch");
#endif

/* 32-bit ARM Bionic struct statfs (<sys/vfs.h>, 88 bytes with ARM EABI pad). */
typedef struct {
    uint32_t f_type;
    uint32_t f_bsize;
    uint64_t f_blocks;
    uint64_t f_bfree;
    uint64_t f_bavail;
    uint64_t f_files;
    uint64_t f_ffree;
    int32_t  f_fsid[2];
    uint32_t f_namelen;
    uint32_t f_frsize;
    uint32_t f_flags;
    uint32_t f_spare[4];
} bionic_statfs;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_statfs) == 88, "bionic_statfs must be 88 bytes on 32-bit ARM");
#endif

/* 32-bit ARM Bionic struct dirent (<dirent.h>, 280 bytes). */
typedef struct {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    char     d_name[256];
} bionic_dirent;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_dirent) == 280, "bionic_dirent must be 280 bytes on 32-bit ARM");
ABI_STATIC_ASSERT(offsetof(bionic_dirent, d_name) == 19, "bionic_dirent.d_name offset mismatch");
#endif

/* 32-bit ARM Bionic struct addrinfo (<netdb.h>): ai_canonname precedes ai_addr. */
struct sockaddr;
typedef struct bionic_addrinfo {
    int32_t                 ai_flags;
    int32_t                 ai_family;
    int32_t                 ai_socktype;
    int32_t                 ai_protocol;
    int32_t                 ai_addrlen;
    char                   *ai_canonname;
    struct sockaddr        *ai_addr;
    struct bionic_addrinfo *ai_next;
} bionic_addrinfo;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_addrinfo) == 32, "bionic_addrinfo must be 32 bytes");
ABI_STATIC_ASSERT(offsetof(bionic_addrinfo, ai_canonname) == 20, "ai_canonname offset mismatch");
ABI_STATIC_ASSERT(offsetof(bionic_addrinfo, ai_addr) == 24, "ai_addr offset mismatch");
#endif

/* 32-bit ARM Bionic sigset_t & struct sigaction (16 bytes). */
typedef uint32_t bionic_sigset_t;

typedef struct {
    union {
        void (*_sa_handler)(int);
        void (*_sa_sigaction)(int, void *, void *);
    } _u;
    bionic_sigset_t sa_mask;
    uint32_t        sa_flags;
    void          (*sa_restorer)(void);
} bionic_sigaction;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_sigset_t) == 4, "bionic_sigset_t must be 4 bytes");
ABI_STATIC_ASSERT(sizeof(bionic_sigaction) == 16, "bionic_sigaction must be 16 bytes");
ABI_STATIC_ASSERT(offsetof(bionic_sigaction, sa_mask) == 4, "sa_mask offset mismatch");
ABI_STATIC_ASSERT(offsetof(bionic_sigaction, sa_flags) == 8, "sa_flags offset mismatch");
#endif

/* 32-bit ARM Bionic pthread primitives */
typedef long bionic_pthread_t;

typedef struct {
    volatile int32_t value;
} bionic_pthread_mutex_t;

typedef struct {
    volatile int32_t value;
} bionic_pthread_cond_t;

typedef struct {
    volatile uint32_t count;
} bionic_sem_t;

typedef struct {
    int32_t tv_sec;
    int32_t tv_nsec;
} bionic_timespec;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_timespec) == 8, "bionic_timespec must be 8 bytes");
#endif

typedef struct {
    uint32_t flags;
    void    *stack_base;
    uint32_t stack_size;
    uint32_t guard_size;
    int32_t  sched_policy;
    int32_t  sched_priority;
} bionic_pthread_attr_t;

typedef struct bionic_pthread_cleanup_t {
    struct bionic_pthread_cleanup_t *__cleanup_prev;
    void (*__cleanup_routine)(void *);
    void *__cleanup_arg;
} bionic_pthread_cleanup_t;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_pthread_mutex_t) == 4, "bionic_pthread_mutex_t must be 4 bytes");
ABI_STATIC_ASSERT(sizeof(bionic_pthread_cond_t) == 4, "bionic_pthread_cond_t must be 4 bytes");
ABI_STATIC_ASSERT(sizeof(bionic_sem_t) == 4, "bionic_sem_t must be 4 bytes");
ABI_STATIC_ASSERT(sizeof(bionic_pthread_attr_t) == 24, "bionic_pthread_attr_t must be 24 bytes");
ABI_STATIC_ASSERT(sizeof(bionic_pthread_cleanup_t) == 12, "bionic_pthread_cleanup_t must be 12 bytes");
#endif

/* 32-bit ARM Bionic jmp_buf (256 bytes vs glibc 392 bytes). */
typedef int32_t bionic_jmp_buf[64];

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_jmp_buf) == 256, "bionic_jmp_buf must be 256 bytes");
#endif

/* 32-bit Bionic SHA1_CTX (92 bytes). */
typedef struct {
    uint32_t state[5];
    uint32_t count[2];
    uint8_t  buffer[64];
} bionic_SHA1_CTX;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_SHA1_CTX) == 92, "bionic_SHA1_CTX must be 92 bytes");
#endif

/* 32-bit Bionic mbstate_t (4 bytes vs 8 bytes in 32-bit armhf glibc). */
typedef struct {
    uint8_t __seq[4];
} bionic_mbstate_t;

#if defined(__arm__)
ABI_STATIC_ASSERT(sizeof(bionic_mbstate_t) == 4, "bionic_mbstate_t must be 4 bytes");
#endif

/* Bionic netdb.h flags & EAI_* codes (BSD-style, differing from glibc) */
#define BIONIC_AI_PASSIVE       0x00000001
#define BIONIC_AI_CANONNAME     0x00000002
#define BIONIC_AI_NUMERICHOST   0x00000004
#define BIONIC_AI_NUMERICSERV   0x00000008
#define BIONIC_AI_ALL           0x00000100
#define BIONIC_AI_V4MAPPED_CFG  0x00000200
#define BIONIC_AI_ADDRCONFIG    0x00000400
#define BIONIC_AI_V4MAPPED      0x00000800

#define BIONIC_NI_NOFQDN        0x00000001
#define BIONIC_NI_NUMERICHOST   0x00000002
#define BIONIC_NI_NAMEREQD      0x00000004
#define BIONIC_NI_NUMERICSERV   0x00000008
#define BIONIC_NI_DGRAM         0x00000010

#define BIONIC_EAI_ADDRFAMILY   1
#define BIONIC_EAI_AGAIN        2
#define BIONIC_EAI_BADFLAGS     3
#define BIONIC_EAI_FAIL         4
#define BIONIC_EAI_FAMILY       5
#define BIONIC_EAI_MEMORY       6
#define BIONIC_EAI_NODATA       7
#define BIONIC_EAI_NONAME       8
#define BIONIC_EAI_SERVICE      9
#define BIONIC_EAI_SOCKTYPE     10
#define BIONIC_EAI_SYSTEM       11
#define BIONIC_EAI_OVERFLOW     14

/* Bionic user-space constants differing from glibc */
#define BIONIC_RTLD_DEFAULT       ((void *)(uintptr_t)-1)
#define BIONIC_RTLD_NEXT          ((void *)(uintptr_t)-2)

#define BIONIC_MUTEX_INIT_NORMAL     0
#define BIONIC_MUTEX_INIT_RECURSIVE  0x4000
#define BIONIC_MUTEX_INIT_ERRORCHECK 0x8000

#define BIONIC_SA_NOCLDSTOP 0x00000001u
#define BIONIC_SA_SIGINFO   0x00000004u
#define BIONIC_SA_RESTORER  0x04000000u
#define BIONIC_SA_ONSTACK   0x08000000u
#define BIONIC_SA_RESTART   0x10000000u
#define BIONIC_SA_NODEFER   0x40000000u
#define BIONIC_SA_RESETHAND 0x80000000u

#define BIONIC_SC_ARG_MAX            0
#define BIONIC_SC_CHILD_MAX          5
#define BIONIC_SC_CLK_TCK            6
#define BIONIC_SC_OPEN_MAX           11
#define BIONIC_SC_PAGESIZE           39
#define BIONIC_SC_PAGE_SIZE          40
#define BIONIC_SC_TIMERS             70
#define BIONIC_SC_GETGR_R_SIZE_MAX   71
#define BIONIC_SC_GETPW_R_SIZE_MAX   72
#define BIONIC_SC_NPROCESSORS_CONF   96
#define BIONIC_SC_NPROCESSORS_ONLN   97
#define BIONIC_SC_PHYS_PAGES         98
#define BIONIC_SC_AVPHYS_PAGES       99
#define BIONIC_SC_MONOTONIC_CLOCK    100

/* Path redirection roots for /data/data/... and /sdcard/Android/{data,obb}/... */
ABI_HIDDEN void abi_set_data_root(const char *path);
ABI_HIDDEN const char *abi_get_data_root(void);
ABI_HIDDEN void abi_set_obb_root(const char *path);
ABI_HIDDEN const char *abi_get_obb_root(void);
ABI_HIDDEN void abi_set_package_name(const char *pkg);
ABI_HIDDEN const char *abi_get_package_name(void);
ABI_HIDDEN void abi_set_device_props(const char *model, const char *manufacturer, const char *hardware);
ABI_HIDDEN int abi_ensure_dir_recursive(const char *path);
ABI_HIDDEN const char *abi_translate_path(const char *path, char *buf, size_t buf_sz);
ABI_HIDDEN void abi_record_storage_op(const char *orig_path, const char *translated_path);
ABI_HIDDEN void abi_get_storage_stats(uint64_t *out_obb_ops, uint64_t *out_savedata_ops,
                                      uint64_t *out_translated_hits);
ABI_HIDDEN void abi_reset_storage_stats(void);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_ABI_BIONIC_H */
