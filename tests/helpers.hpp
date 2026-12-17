#ifndef TALOS_TESTS_HELPERS_HPP
#define TALOS_TESTS_HELPERS_HPP

#include "test_util.h"

#include <cstdio>
#include <functional>
#include <string>
#include <unistd.h>

static inline void write_file(const std::string &path, const std::string &data) {
    FILE *f = std::fopen(path.c_str(), "wb");
    TEST_CHECK(f != nullptr);
    if (!data.empty())
        TEST_CHECK(std::fwrite(data.data(), 1, data.size(), f) == data.size());
    TEST_CHECK(std::fclose(f) == 0);
}

static inline std::string read_file(const std::string &path) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return std::string();
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        out.append(buf, n);
    std::fclose(f);
    return out;
}

static inline std::string capture_stderr(const std::function<void()> &fn) {
    char tpl[] = "/tmp/talos_stderr_XXXXXX";
    int fd = ::mkstemp(tpl);
    TEST_CHECK(fd >= 0);
    std::fflush(stderr);
    int saved = ::dup(STDERR_FILENO);
    TEST_CHECK(saved >= 0);
    TEST_CHECK(::dup2(fd, STDERR_FILENO) >= 0);
    fn();
    std::fflush(stderr);
    TEST_CHECK(::dup2(saved, STDERR_FILENO) >= 0);
    ::close(saved);
    ::close(fd);
    std::string content = read_file(tpl);
    ::unlink(tpl);
    return content;
}

#endif /* TALOS_TESTS_HELPERS_HPP */
