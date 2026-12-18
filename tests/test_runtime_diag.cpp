#include "loader/talos_runtime_internal.h"
#include "test_util.h"

#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <sys/types.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

struct child_result_t {
    int         status;
    std::string err;
};

#define CHECK_CHILD(cond, res)                                                  \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n--- child stderr ---\n%s",  \
                         __FILE__, __LINE__, #cond, (res).err.c_str());         \
            std::abort();                                                       \
        }                                                                       \
    } while (0)

static child_result_t run_in_child(const std::function<void()> &fn) {
    int pfd[2];
    TEST_CHECK(pipe(pfd) == 0);
    std::fflush(nullptr);
    pid_t pid = fork();
    TEST_CHECK(pid >= 0);
    if (pid == 0) {
        close(pfd[0]);
        if (dup2(pfd[1], STDERR_FILENO) < 0) _exit(97);
        close(pfd[1]);
        fn();
        _exit(0);
    }
    close(pfd[1]);
    std::string err;
    char buf[512];
    ssize_t n;
    while ((n = read(pfd[0], buf, sizeof(buf))) > 0)
        err.append(buf, (size_t)n);
    close(pfd[0]);
    int status = 0;
    TEST_CHECK(waitpid(pid, &status, 0) == pid);
    return {status, err};
}

static bool has_prefix_hex(const std::string &s, size_t &pos, const char *prefix) {
    size_t len = std::strlen(prefix);
    if (s.compare(pos, len, prefix) != 0) return false;
    pos += len;
    size_t digits = sizeof(uintptr_t) * 2;
    if (pos + digits > s.size()) return false;
    for (size_t i = 0; i < digits; i++) {
        char c = s[pos + i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    pos += digits;
    return true;
}

static void test_synthetic_crash_report(void) {
    const uintptr_t base = 0x20000000u;
    child_result_t res = run_in_child([&] {
        unsetenv("TALOS_CRASH_REPORT");
        TEST_CHECK(talos_runtime_diag_install() == 0);

        stack_t cur_ss;
        std::memset(&cur_ss, 0, sizeof(cur_ss));
        TEST_CHECK(sigaltstack(nullptr, &cur_ss) == 0);
        TEST_CHECK((cur_ss.ss_flags & SS_DISABLE) == 0);
        TEST_CHECK(cur_ss.ss_size >= 64u * 1024u);

        talos_runtime_diag_publish_range(0, base, base + 0x10000u, base, "libfake.so");

        struct sigaction sa;
        std::memset(&sa, 0, sizeof(sa));
        TEST_CHECK(sigaction(SIGSEGV, nullptr, &sa) == 0);
        TEST_CHECK(sa.sa_sigaction != nullptr);
        TEST_CHECK((sa.sa_flags & (SA_SIGINFO | SA_ONSTACK)) == (SA_SIGINFO | SA_ONSTACK));

        siginfo_t info;
        std::memset(&info, 0, sizeof(info));
        info.si_code = SEGV_MAPERR;
        info.si_addr = (void *)(uintptr_t)0xdeadf00d;

        ucontext_t uc;
        std::memset(&uc, 0, sizeof(uc));
#if defined(__arm__)
        uintptr_t fake_stack[128];
        std::memset(fake_stack, 0, sizeof(fake_stack));
        fake_stack[0] = base + 0x340u;
        fake_stack[1] = base + 0x450u;
        uc.uc_mcontext.arm_pc = base + 0x120u;
        uc.uc_mcontext.arm_lr = base + 0x240u;
        uc.uc_mcontext.arm_sp = (uintptr_t)fake_stack;
#endif
        sa.sa_sigaction(SIGSEGV, &info, &uc);
        _exit(0); /* the handler must re-raise, never return */
    });

    CHECK_CHILD(WIFSIGNALED(res.status) && WTERMSIG(res.status) == SIGSEGV, res);
    CHECK_CHILD(res.err.find("[CRASH] SIGSEGV PC=") != std::string::npos, res);
    CHECK_CHILD(res.err.find(" LR=") != std::string::npos, res);
    CHECK_CHILD(res.err.find(" SP=") != std::string::npos, res);
    CHECK_CHILD(res.err.find(" fault=0xdeadf00d\n") != std::string::npos, res);
#if defined(__arm__)
    CHECK_CHILD(res.err.find("[CRASH] SIGSEGV PC=0x20000120 LR=0x20000240 SP=0x") != std::string::npos, res);
    CHECK_CHILD(res.err.find("[CRASH] PC inside libfake.so +0x00000120\n") != std::string::npos, res);
    CHECK_CHILD(res.err.find("[CRASH] LR inside libfake.so +0x00000240\n") != std::string::npos, res);
    CHECK_CHILD(res.err.find("[CRASH] STK libfake.so +0x00000340\n") != std::string::npos, res);
    CHECK_CHILD(res.err.find("[CRASH] STK libfake.so +0x00000450\n") != std::string::npos, res);
#endif
    std::printf("[PASS] test_synthetic_crash_report\n");
}

static void test_user_generated_signal_no_fault(void) {
    child_result_t res = run_in_child([] {
        unsetenv("TALOS_CRASH_REPORT");
        TEST_CHECK(talos_runtime_diag_install() == 0);

        struct sigaction sa;
        std::memset(&sa, 0, sizeof(sa));
        TEST_CHECK(sigaction(SIGSEGV, nullptr, &sa) == 0);

        siginfo_t info;
        std::memset(&info, 0, sizeof(info));
        info.si_code = SI_USER;
        info.si_addr = (void *)(uintptr_t)0xdeadf00d;

        ucontext_t uc;
        std::memset(&uc, 0, sizeof(uc));
#if defined(__arm__)
        uintptr_t fake_stack[128];
        std::memset(fake_stack, 0, sizeof(fake_stack));
        uc.uc_mcontext.arm_sp = (uintptr_t)fake_stack;
#endif
        sa.sa_sigaction(SIGSEGV, &info, &uc);
        _exit(0);
    });

    CHECK_CHILD(WIFSIGNALED(res.status) && WTERMSIG(res.status) == SIGSEGV, res);
    CHECK_CHILD(res.err.find("[CRASH] SIGSEGV PC=0x") != std::string::npos, res);
    CHECK_CHILD(res.err.find("fault=") == std::string::npos, res);
    std::printf("[PASS] test_user_generated_signal_no_fault\n");
}

static void test_real_sigsegv_report(void) {
    child_result_t res = run_in_child([] {
        unsetenv("TALOS_CRASH_REPORT");
        TEST_CHECK(talos_runtime_diag_install() == 0);
        raise(SIGSEGV);
        _exit(0);
    });

    CHECK_CHILD(WIFSIGNALED(res.status) && WTERMSIG(res.status) == SIGSEGV, res);
    CHECK_CHILD(res.err.find("[CRASH] SIGSEGV PC=0x") != std::string::npos, res);
    CHECK_CHILD(res.err.find(" LR=0x") != std::string::npos, res);
    CHECK_CHILD(res.err.find(" SP=0x") != std::string::npos, res);
    std::printf("[PASS] test_real_sigsegv_report\n");
}

static void test_crash_report_opt_out(void) {
    child_result_t res = run_in_child([] {
        setenv("TALOS_CRASH_REPORT", "0", 1);
        TEST_CHECK(talos_runtime_diag_install() == 0);
        struct sigaction cur;
        std::memset(&cur, 0, sizeof(cur));
        TEST_CHECK(sigaction(SIGSEGV, nullptr, &cur) == 0);
        TEST_CHECK(cur.sa_handler == SIG_DFL);
        raise(SIGSEGV);
        _exit(0);
    });

    CHECK_CHILD(WIFSIGNALED(res.status) && WTERMSIG(res.status) == SIGSEGV, res);
    CHECK_CHILD(res.err.find("[CRASH]") == std::string::npos, res);
    std::printf("[PASS] test_crash_report_opt_out\n");
}

static void test_watchdog_output_unchanged(void) {
    child_result_t res = run_in_child([] {
        TEST_CHECK(talos_runtime_diag_install_watchdog(1) == 0);
        for (;;) pause();
    });

    CHECK_CHILD(WIFEXITED(res.status) && WEXITSTATUS(res.status) == 124, res);
    size_t pos = 0;
    CHECK_CHILD(has_prefix_hex(res.err, pos, "\n[WATCHDOG] SIGALRM PC=0x"), res);
    CHECK_CHILD(has_prefix_hex(res.err, pos, " LR=0x"), res);
    CHECK_CHILD(has_prefix_hex(res.err, pos, " SP=0x"), res);
    CHECK_CHILD(pos < res.err.size() && res.err[pos] == '\n', res);
    CHECK_CHILD(res.err.find("fault=") == std::string::npos, res);
    CHECK_CHILD(res.err.find("[CRASH]") == std::string::npos, res);
    std::printf("[PASS] test_watchdog_output_unchanged\n");
}

int main(void) {
    test_synthetic_crash_report();
    test_user_generated_signal_no_fault();
    test_real_sigsegv_report();
    test_crash_report_opt_out();
    test_watchdog_output_unchanged();
    std::printf("[PASS] talos_diag_tests completed successfully!\n");
    return 0;
}
