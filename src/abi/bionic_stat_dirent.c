#include "loader/abi_functions.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>
#include <utime.h>

static char g_data_root[512] = "./savedata";
static char g_obb_root[512]  = "./runtime/obb";
static char g_package_name[256] = "com.example.app";
static uint64_t g_obb_ops = 0;
static uint64_t g_savedata_ops = 0;
static uint64_t g_translated_hits = 0;

static pthread_once_t g_cpuinfo_once = PTHREAD_ONCE_INIT;
static char g_compat_cpuinfo_path[128] = "";

static void cleanup_compat_cpuinfo(void) {
    if (g_compat_cpuinfo_path[0] != '\0') {
        unlink(g_compat_cpuinfo_path);
    }
}

static void init_compat_cpuinfo(void) {
    char raw[4096];
    int fd = open("/proc/cpuinfo", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, raw, sizeof(raw) - 1);
        close(fd);
        if (n > 0) {
            raw[n] = '\0';
            /* Only pass through a cpuinfo that already describes ARMv7. QEMU
             * user-mode exposes an ARM-style cpuinfo with vfp/neon but no
             * "CPU architecture" line, and aarch64 hosts use different feature
             * names; both must get the synthesized ARMv7 description below. */
            if (strstr(raw, "vfp") != NULL && strstr(raw, "neon") != NULL &&
                strstr(raw, "CPU architecture: 7") != NULL) {
                return;
            }
        }
    }

    long ncpus = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpus < 1) ncpus = 4;
    if (ncpus > 4) ncpus = 4;

    char tmp[] = "/tmp/talos_cpuinfo_XXXXXX";
    int out_fd = mkstemp(tmp);
    if (out_fd < 0) return;

    char body[2048];
    size_t pos = 0;
    for (long i = 0; i < ncpus && pos + 256 < sizeof(body); i++) {
        int written = snprintf(
            body + pos, sizeof(body) - pos,
            "processor\t: %ld\n"
            "model name\t: ARMv7 Processor rev 4 (v7l)\n"
            "BogoMIPS\t: 48.00\n"
            "Features\t: half thumb fastmult vfp edsp neon vfpv3 tls vfpv4 idiva idivt vfpd32 lpae evtstrm\n"
            "CPU implementer\t: 0x41\n"
            "CPU architecture: 7\n"
            "CPU variant\t: 0x0\n"
            "CPU part\t: 0xd04\n"
            "CPU revision\t: 4\n\n",
            i);
        if (written > 0) pos += (size_t)written;
    }
    if (pos > 0) {
        ssize_t written = write(out_fd, body, pos);
        if (written < 0 || (size_t)written != pos) {
            close(out_fd);
            unlink(tmp);
            return;
        }
    }
    if (close(out_fd) != 0) {
        unlink(tmp);
        return;
    }
    snprintf(g_compat_cpuinfo_path, sizeof(g_compat_cpuinfo_path), "%s", tmp);
    atexit(cleanup_compat_cpuinfo);
}

static const char *get_compat_cpuinfo_path(void) {
    pthread_once(&g_cpuinfo_once, init_compat_cpuinfo);
    return g_compat_cpuinfo_path[0] ? g_compat_cpuinfo_path : NULL;
}

static void trim_trailing_slashes(char *buf) {
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/') {
        buf[--n] = '\0';
    }
}

ABI_HIDDEN int abi_ensure_dir_recursive(const char *path) {
    if (!path || !*path) {
        errno = EINVAL;
        return -1;
    }
    char tmp[1024];
    if (strlen(path) >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    snprintf(tmp, sizeof(tmp), "%s", path);
    trim_trailing_slashes(tmp);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    struct stat st;
    if (stat(tmp, &st) != 0 || !S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    return 0;
}

ABI_HIDDEN void abi_set_data_root(const char *path) {
    if (path && *path) {
        snprintf(g_data_root, sizeof(g_data_root), "%s", path);
        trim_trailing_slashes(g_data_root);
        (void)abi_ensure_dir_recursive(g_data_root);
        char sdcard_dir[600];
        int n = snprintf(sdcard_dir, sizeof(sdcard_dir), "%s/sdcard", g_data_root);
        if (n > 0 && (size_t)n < sizeof(sdcard_dir)) {
            (void)abi_ensure_dir_recursive(sdcard_dir);
        }
    }
}

ABI_HIDDEN const char *abi_get_data_root(void) {
    return g_data_root;
}

ABI_HIDDEN void abi_set_obb_root(const char *path) {
    if (path && *path) {
        snprintf(g_obb_root, sizeof(g_obb_root), "%s", path);
        trim_trailing_slashes(g_obb_root);
    }
}

ABI_HIDDEN const char *abi_get_obb_root(void) {
    return g_obb_root;
}

ABI_HIDDEN void abi_set_package_name(const char *pkg) {
    if (pkg && *pkg) {
        snprintf(g_package_name, sizeof(g_package_name), "%s", pkg);
    }
}

ABI_HIDDEN const char *abi_get_package_name(void) {
    return g_package_name;
}

static const char *match_pkg_prefix_table(const char *path, const char *const *bases, size_t count,
                                          const char *pkg, const char *target_root,
                                          char *buf, size_t buf_sz) {
    size_t pkg_len = strlen(pkg);
    if (pkg_len == 0) return NULL;
    for (size_t i = 0; i < count; i++) {
        size_t blen = strlen(bases[i]);
        if (strncmp(path, bases[i], blen) == 0 &&
            strncmp(path + blen, pkg, pkg_len) == 0 &&
            (path[blen + pkg_len] == '\0' || path[blen + pkg_len] == '/')) {
            const char *rest = path + blen + pkg_len;
            while (*rest == '/') rest++;
            int n = *rest
                        ? snprintf(buf, buf_sz, "%s/%s", target_root, rest)
                        : snprintf(buf, buf_sz, "%s", target_root);
            if (n < 0 || (size_t)n >= buf_sz) {
                return NULL;
            }
            return buf;
        }
    }
    return NULL;
}

ABI_HIDDEN const char *abi_translate_path(const char *path, char *buf, size_t buf_sz) {
    if (!path || !buf || buf_sz == 0) {
        return path;
    }
    if (strcmp(path, "/proc/cpuinfo") == 0) {
        const char *compat = get_compat_cpuinfo_path();
        if (compat) {
            int n = snprintf(buf, buf_sz, "%s", compat);
            if (n > 0 && (size_t)n < buf_sz) {
                return buf;
            }
        }
        return path;
    }
    static const char *const k_data_bases[] = {
        "/data/data/",
        "/data/user/0/",
        "/sdcard/Android/data/",
        "/storage/emulated/0/Android/data/",
        "/mnt/sdcard/Android/data/",
    };
    static const char *const k_obb_bases[] = {
        "/sdcard/Android/obb/",
        "/storage/emulated/0/Android/obb/",
        "/mnt/sdcard/Android/obb/",
    };
    const char *hit = match_pkg_prefix_table(path, k_obb_bases,
                                             sizeof(k_obb_bases) / sizeof(k_obb_bases[0]),
                                             g_package_name, g_obb_root, buf, buf_sz);
    if (hit) {
        __atomic_add_fetch(&g_translated_hits, 1u, __ATOMIC_RELAXED);
        return hit;
    }
    hit = match_pkg_prefix_table(path, k_data_bases,
                                 sizeof(k_data_bases) / sizeof(k_data_bases[0]),
                                 g_package_name, g_data_root, buf, buf_sz);
    if (hit) {
        __atomic_add_fetch(&g_translated_hits, 1u, __ATOMIC_RELAXED);
        return hit;
    }

    static const char *const k_ext_bases[] = {
        "/sdcard",
        "/storage/emulated/0",
        "/mnt/sdcard",
    };
    for (size_t i = 0; i < sizeof(k_ext_bases) / sizeof(k_ext_bases[0]); i++) {
        size_t blen = strlen(k_ext_bases[i]);
        if (strncmp(path, k_ext_bases[i], blen) == 0 &&
            (path[blen] == '\0' || path[blen] == '/')) {
            const char *rest = path + blen;
            while (*rest == '/') rest++;
            int n = *rest
                        ? snprintf(buf, buf_sz, "%s/sdcard/%s", g_data_root, rest)
                        : snprintf(buf, buf_sz, "%s/sdcard", g_data_root);
            if (n > 0 && (size_t)n < buf_sz) {
                __atomic_add_fetch(&g_translated_hits, 1u, __ATOMIC_RELAXED);
                return buf;
            }
            return path;
        }
    }
    return path;
}

static int path_has_root_prefix(const char *path, const char *root, size_t root_len) {
    if (!path || !root || root_len == 0) return 0;
    return strncmp(path, root, root_len) == 0 &&
           (path[root_len] == '\0' || path[root_len] == '/');
}

ABI_HIDDEN void abi_record_storage_op(const char *orig_path, const char *translated_path) {
    const char *p = translated_path ? translated_path : orig_path;
    if (!p || !*p) return;
    size_t obb_len = strlen(g_obb_root);
    size_t data_len = strlen(g_data_root);
    if (path_has_root_prefix(p, g_obb_root, obb_len) || strstr(p, ".obb") != NULL) {
        __atomic_add_fetch(&g_obb_ops, 1u, __ATOMIC_RELAXED);
    } else if (path_has_root_prefix(p, g_data_root, data_len)) {
        __atomic_add_fetch(&g_savedata_ops, 1u, __ATOMIC_RELAXED);
    }
}

ABI_HIDDEN void abi_get_storage_stats(uint64_t *out_obb_ops, uint64_t *out_savedata_ops,
                                      uint64_t *out_translated_hits) {
    if (out_obb_ops) *out_obb_ops = __atomic_load_n(&g_obb_ops, __ATOMIC_RELAXED);
    if (out_savedata_ops) *out_savedata_ops = __atomic_load_n(&g_savedata_ops, __ATOMIC_RELAXED);
    if (out_translated_hits) *out_translated_hits = __atomic_load_n(&g_translated_hits, __ATOMIC_RELAXED);
}

ABI_HIDDEN void abi_reset_storage_stats(void) {
    __atomic_store_n(&g_obb_ops, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_savedata_ops, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&g_translated_hits, 0u, __ATOMIC_RELAXED);
}

static void copy_stat_to_bionic(const struct stat *src, bionic_stat64 *dst) {
    memset(dst, 0, sizeof(*dst));
    dst->st_dev = (uint64_t)src->st_dev;
    dst->__st_ino = (uint32_t)src->st_ino;
    dst->st_mode = (uint32_t)src->st_mode;
    dst->st_nlink = (uint32_t)src->st_nlink;
    dst->st_uid = (uint32_t)src->st_uid;
    dst->st_gid = (uint32_t)src->st_gid;
    dst->st_rdev = (uint64_t)src->st_rdev;
    dst->st_size = (int64_t)src->st_size;
    dst->st_blksize = (uint32_t)src->st_blksize;
    dst->st_blocks = (uint64_t)src->st_blocks;
    dst->st_atime_sec = (int32_t)src->st_atim.tv_sec;
    dst->st_atime_nsec = (int32_t)src->st_atim.tv_nsec;
    dst->st_mtime_sec = (int32_t)src->st_mtim.tv_sec;
    dst->st_mtime_nsec = (int32_t)src->st_mtim.tv_nsec;
    dst->st_ctime_sec = (int32_t)src->st_ctim.tv_sec;
    dst->st_ctime_nsec = (int32_t)src->st_ctim.tv_nsec;
    dst->st_ino = (uint64_t)src->st_ino;
}

ABI_HIDDEN int abi_stat(const char *path, bionic_stat64 *st) {
    if (!st) {
        errno = EFAULT;
        return -1;
    }
    char buf[1024];
    struct stat host_st;
    if (stat(abi_translate_path(path, buf, sizeof(buf)), &host_st) != 0) {
        return -1;
    }
    copy_stat_to_bionic(&host_st, st);
    return 0;
}

ABI_HIDDEN int abi_lstat(const char *path, bionic_stat64 *st) {
    if (!st) {
        errno = EFAULT;
        return -1;
    }
    char buf[1024];
    struct stat host_st;
    if (lstat(abi_translate_path(path, buf, sizeof(buf)), &host_st) != 0) {
        return -1;
    }
    copy_stat_to_bionic(&host_st, st);
    return 0;
}

ABI_HIDDEN int abi_fstat(int fd, bionic_stat64 *st) {
    if (!st) {
        errno = EFAULT;
        return -1;
    }
    struct stat host_st;
    if (fstat(fd, &host_st) != 0) {
        return -1;
    }
    copy_stat_to_bionic(&host_st, st);
    return 0;
}

ABI_HIDDEN int abi_statfs(const char *path, bionic_statfs *st) {
    if (!st) {
        errno = EFAULT;
        return -1;
    }
    char buf[1024];
    struct statfs host_sf;
    if (statfs(abi_translate_path(path, buf, sizeof(buf)), &host_sf) != 0) {
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->f_type = (uint32_t)host_sf.f_type;
    st->f_bsize = (uint32_t)host_sf.f_bsize;
    st->f_blocks = (uint64_t)host_sf.f_blocks;
    st->f_bfree = (uint64_t)host_sf.f_bfree;
    st->f_bavail = (uint64_t)host_sf.f_bavail;
    st->f_files = (uint64_t)host_sf.f_files;
    st->f_ffree = (uint64_t)host_sf.f_ffree;
    memcpy(st->f_fsid, &host_sf.f_fsid, sizeof(st->f_fsid));
    st->f_namelen = (uint32_t)host_sf.f_namelen;
    st->f_frsize = (uint32_t)host_sf.f_frsize;
#ifdef _STATFS_F_FLAGS
    st->f_flags = (uint32_t)host_sf.f_flags;
#endif
    return 0;
}

typedef struct {
    DIR          *host_dir;
    bionic_dirent cur;
} bionic_dir_wrap;

ABI_HIDDEN void *abi_opendir(const char *name) {
    char buf[1024];
    DIR *d = opendir(abi_translate_path(name, buf, sizeof(buf)));
    if (!d) {
        return NULL;
    }
    bionic_dir_wrap *w = (bionic_dir_wrap *)calloc(1, sizeof(*w));
    if (!w) {
        closedir(d);
        errno = ENOMEM;
        return NULL;
    }
    w->host_dir = d;
    return w;
}

ABI_HIDDEN bionic_dirent *abi_readdir(void *dirp) {
    bionic_dir_wrap *w = (bionic_dir_wrap *)dirp;
    if (!w || !w->host_dir) {
        errno = EBADF;
        return NULL;
    }
    struct dirent *de = readdir(w->host_dir);
    if (!de) {
        return NULL;
    }
    memset(&w->cur, 0, sizeof(w->cur));
    w->cur.d_ino = (uint64_t)de->d_ino;
    w->cur.d_off = (int64_t)de->d_off;
    w->cur.d_reclen = (uint16_t)sizeof(bionic_dirent);
    w->cur.d_type = (uint8_t)de->d_type;
    abi_strlcpy(w->cur.d_name, de->d_name, sizeof(w->cur.d_name));
    return &w->cur;
}

ABI_HIDDEN int abi_closedir(void *dirp) {
    bionic_dir_wrap *w = (bionic_dir_wrap *)dirp;
    if (!w) {
        errno = EBADF;
        return -1;
    }
    int r = closedir(w->host_dir);
    free(w);
    return r;
}

ABI_HIDDEN int abi_open(const char *pathname, int flags, ...) {
    char buf[1024];
    const char *p = abi_translate_path(pathname, buf, sizeof(buf));
    abi_record_storage_op(pathname, p);
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = (mode_t)va_arg(ap, int);
        va_end(ap);
        return open(p, flags, mode);
    }
    return open(p, flags);
}

ABI_HIDDEN int abi_access(const char *pathname, int mode) {
    char buf[1024];
    return access(abi_translate_path(pathname, buf, sizeof(buf)), mode);
}

ABI_HIDDEN int abi_mkdir(const char *pathname, unsigned int mode) {
    char buf[1024];
    return mkdir(abi_translate_path(pathname, buf, sizeof(buf)), (mode_t)mode);
}

ABI_HIDDEN int abi_rmdir(const char *pathname) {
    char buf[1024];
    return rmdir(abi_translate_path(pathname, buf, sizeof(buf)));
}

ABI_HIDDEN int abi_unlink(const char *pathname) {
    char buf[1024];
    return unlink(abi_translate_path(pathname, buf, sizeof(buf)));
}

ABI_HIDDEN int abi_rename(const char *oldpath, const char *newpath) {
    char buf1[1024], buf2[1024];
    return rename(abi_translate_path(oldpath, buf1, sizeof(buf1)),
                  abi_translate_path(newpath, buf2, sizeof(buf2)));
}

ABI_HIDDEN int abi_chdir(const char *path) {
    char buf[1024];
    return chdir(abi_translate_path(path, buf, sizeof(buf)));
}

ABI_HIDDEN int abi_chmod(const char *pathname, unsigned int mode) {
    char buf[1024];
    return chmod(abi_translate_path(pathname, buf, sizeof(buf)), (mode_t)mode);
}

ABI_HIDDEN ssize_t abi_readlink(const char *pathname, char *buf, size_t bufsiz) {
    char tbuf[1024];
    return readlink(abi_translate_path(pathname, tbuf, sizeof(tbuf)), buf, bufsiz);
}

ABI_HIDDEN int abi_truncate(const char *path, long length) {
    char buf[1024];
    return truncate(abi_translate_path(path, buf, sizeof(buf)), (off_t)length);
}

ABI_HIDDEN int abi_utime(const char *filename, const void *times) {
    char buf[1024];
    return utime(abi_translate_path(filename, buf, sizeof(buf)), (const struct utimbuf *)times);
}

ABI_HIDDEN int abi_remove(const char *pathname) {
    char buf[1024];
    return remove(abi_translate_path(pathname, buf, sizeof(buf)));
}

ABI_HIDDEN int abi_chown(const char *pathname, uint32_t owner, uint32_t group) {
    char buf[1024];
    return chown(abi_translate_path(pathname, buf, sizeof(buf)), (uid_t)owner, (gid_t)group);
}
