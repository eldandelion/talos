#ifndef TALOS_TESTS_TEST_UTIL_H
#define TALOS_TESTS_TEST_UTIL_H

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ftw.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#define TEST_CHECK(cond)                                                          \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                         \
        }                                                                         \
    } while (0)

static inline int rm_nftw_cb(const char *fpath, const struct stat *, int, struct FTW *) {
    return ::remove(fpath);
}

static inline void rm_rf_dir(const char *path) {
    if (!path || !*path) return;
    ::nftw(path, rm_nftw_cb, 32, FTW_DEPTH | FTW_PHYS);
}

static inline std::string make_temp_dir(const char *prefix) {
    char tpl[256];
    std::snprintf(tpl, sizeof(tpl), "/tmp/%s_XXXXXX", prefix);
    char *dir = ::mkdtemp(tpl);
    TEST_CHECK(dir != nullptr);
    return std::string(dir);
}

#endif /* TALOS_TESTS_TEST_UTIL_H */
