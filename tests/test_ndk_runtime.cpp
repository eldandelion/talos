#include "loader/abi_bionic.h"
#include "loader/abi_functions.h"
#include "loader/jni_and_stubs.h"
#include "loader/m2_runtime.h"
#include "loader/ndk_runtime.h"
#include "loader/so_util.h"
#include "test_util.h"

#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

static int g_cb_hits = 0;

static int test_looper_cb(int fd, int events, void *data) {
    (void)events;
    int *out_val = (int *)data;
    char ch = 0;
    if (read(fd, &ch, 1) == 1 && out_val) {
        *out_val += (int)(unsigned char)ch;
    }
    g_cb_hits++;
    return 1;
}

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void write_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Build a minimal 2-entry ZIP archive containing one STORED and one DEFLATED asset. */
static void write_test_zip(const char *zip_path, const char *stored_name, const char *stored_txt,
                           const char *deflated_name, const char *deflated_txt) {
    uint32_t slen = (uint32_t)std::strlen(stored_txt);
    uint32_t d_uncomp = (uint32_t)std::strlen(deflated_txt);

    uint8_t comp_buf[256];
    z_stream zs{};
    TEST_CHECK(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = (Bytef *)deflated_txt;
    zs.avail_in = d_uncomp;
    zs.next_out = comp_buf;
    zs.avail_out = sizeof(comp_buf);
    TEST_CHECK(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    uint32_t d_comp = (uint32_t)zs.total_out;
    TEST_CHECK(deflateEnd(&zs) == Z_OK);

    FILE *f = std::fopen(zip_path, "wb");
    TEST_CHECK(f != nullptr);

    struct EntryInfo {
        const char *name;
        uint16_t    method;
        const void *data;
        uint32_t    comp_sz;
        uint32_t    uncomp_sz;
        uint32_t    crc;
        uint32_t    lfh_off;
    } entries[2] = {
        {stored_name, 0, stored_txt, slen, slen,
         (uint32_t)crc32(0, (const Bytef *)stored_txt, slen), 0},
        {deflated_name, 8, comp_buf, d_comp, d_uncomp,
         (uint32_t)crc32(0, (const Bytef *)deflated_txt, d_uncomp), 0},
    };

    for (int i = 0; i < 2; i++) {
        entries[i].lfh_off = (uint32_t)std::ftell(f);
        uint16_t nlen = (uint16_t)std::strlen(entries[i].name);
        uint8_t lfh[30]{};
        write_le32(&lfh[0], 0x04034b50u);
        write_le16(&lfh[4], 20);
        write_le16(&lfh[8], entries[i].method);
        write_le32(&lfh[14], entries[i].crc);
        write_le32(&lfh[18], entries[i].comp_sz);
        write_le32(&lfh[22], entries[i].uncomp_sz);
        write_le16(&lfh[26], nlen);
        TEST_CHECK(std::fwrite(lfh, 1, 30, f) == 30);
        TEST_CHECK(std::fwrite(entries[i].name, 1, nlen, f) == nlen);
        TEST_CHECK(std::fwrite(entries[i].data, 1, entries[i].comp_sz, f) == entries[i].comp_sz);
    }

    uint32_t cd_off = (uint32_t)std::ftell(f);
    for (int i = 0; i < 2; i++) {
        uint16_t nlen = (uint16_t)std::strlen(entries[i].name);
        uint8_t cd[46]{};
        write_le32(&cd[0], 0x02014b50u);
        write_le16(&cd[4], 20);
        write_le16(&cd[6], 20);
        write_le16(&cd[10], entries[i].method);
        write_le32(&cd[16], entries[i].crc);
        write_le32(&cd[20], entries[i].comp_sz);
        write_le32(&cd[24], entries[i].uncomp_sz);
        write_le16(&cd[28], nlen);
        write_le32(&cd[42], entries[i].lfh_off);
        TEST_CHECK(std::fwrite(cd, 1, 46, f) == 46);
        TEST_CHECK(std::fwrite(entries[i].name, 1, nlen, f) == nlen);
    }
    uint32_t cd_sz = (uint32_t)std::ftell(f) - cd_off;

    uint8_t eocd[22]{};
    write_le32(&eocd[0], 0x06054b50u);
    write_le16(&eocd[8], 2);
    write_le16(&eocd[10], 2);
    write_le32(&eocd[12], cd_sz);
    write_le32(&eocd[16], cd_off);
    TEST_CHECK(std::fwrite(eocd, 1, 22, f) == 22);
    std::fclose(f);
}

static int call_vasprintf(char **out, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = abi_vasprintf(out, fmt, ap);
    va_end(ap);
    return r;
}

static uint32_t f2u(float f) { uint32_t u = 0; std::memcpy(&u, &f, 4); return u; }
static float    u2f(uint32_t u) { float f = 0.0f; std::memcpy(&f, &u, 4); return f; }
static uint64_t d2u(double d) { uint64_t u = 0; std::memcpy(&u, &d, 8); return u; }
static double   u2d(uint64_t u) { double d = 0.0; std::memcpy(&d, &u, 8); return d; }

static void test_abi_and_path_additions(const char *tmp_dir) {
    /* Verify semaphore trywait/timedwait */
    bionic_sem_t sem{};
    TEST_CHECK(abi_sem_init(&sem, 0, 1) == 0);
    TEST_CHECK(abi_sem_trywait(&sem) == 0);
    errno = 0;
    TEST_CHECK(abi_sem_trywait(&sem) == -1 && errno == EAGAIN);

    struct timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    bionic_timespec past{};
    past.tv_sec = (int32_t)(now.tv_sec - 1);
    past.tv_nsec = 0;
    errno = 0;
    TEST_CHECK(abi_sem_timedwait(&sem, &past) == -1 && errno == ETIMEDOUT);
    TEST_CHECK(abi_sem_post(&sem) == 0);
    TEST_CHECK(abi_sem_destroy(&sem) == 0);

    /* Verify localtime_r, vasprintf, fseeko/ftello, remove */
    int32_t t32 = 1700000000;
    struct tm tm_res{};
    TEST_CHECK(abi_localtime_r(&t32, &tm_res) == &tm_res);
    TEST_CHECK(tm_res.tm_year >= 123);

    char *vbuf = nullptr;
    TEST_CHECK(call_vasprintf(&vbuf, "talos-%d-%s", 42, "ok") > 0);
    TEST_CHECK(std::strcmp(vbuf, "talos-42-ok") == 0);
    free(vbuf);

    std::string file_path = std::string(tmp_dir) + "/seek.bin";
    void *fp = abi_fopen(file_path.c_str(), "wb+");
    TEST_CHECK(fp != nullptr);
    TEST_CHECK(abi_fwrite("abcdef", 1, 6, fp) == 6);
    TEST_CHECK(abi_fseeko(fp, 2, SEEK_SET) == 0);
    TEST_CHECK(abi_ftello(fp) == 2);
    TEST_CHECK(abi_fclose(fp) == 0);
    TEST_CHECK(abi_remove(file_path.c_str()) == 0);

    /* Verify softfp math rint / lrintf in dynlib table (raw bits match ARMv7 aapcs). */
    typedef uint64_t (*rint_fn_t)(uint64_t);
    typedef long (*lrintf_fn_t)(uint32_t);
    rint_fn_t p_rint = (rint_fn_t)talos_lookup_dynlib("rint");
    lrintf_fn_t p_lrintf = (lrintf_fn_t)talos_lookup_dynlib("lrintf");
    TEST_CHECK(p_rint != nullptr && p_lrintf != nullptr);
    TEST_CHECK(std::fabs(u2d(p_rint(d2u(3.6))) - 4.0) < 1e-6);
    TEST_CHECK(p_lrintf(f2u(7.25f)) == 7L);

    /* Verify zlib entries exist in dynlib table */
    TEST_CHECK(talos_lookup_dynlib("inflateInit2_") != 0);
    TEST_CHECK(talos_lookup_dynlib("deflateInit2_") != 0);
    TEST_CHECK(talos_lookup_dynlib("_ZdlPv") != 0);
    TEST_CHECK(talos_lookup_dynlib("__cxa_pure_virtual") != 0);
    TEST_CHECK(talos_lookup_dynlib("__assert2") != 0);

    /* Verify /sdcard/ fallback AND priority over OBB / Android/data paths */
    std::string data_root = std::string(tmp_dir) + "/data";
    std::string obb_root = std::string(tmp_dir) + "/obb";
    abi_set_data_root(data_root.c_str());
    abi_set_obb_root(obb_root.c_str());
    abi_set_package_name("com.example.game");

    char xbuf[512];
    const char *obb_x = abi_translate_path("/sdcard/Android/obb/com.example.game/main.1.obb", xbuf, sizeof(xbuf));
    TEST_CHECK(std::string(obb_x) == obb_root + "/main.1.obb");

    const char *sd_x = abi_translate_path("/sdcard/GameSaves/slot0.sav", xbuf, sizeof(xbuf));
    TEST_CHECK(std::string(sd_x) == data_root + "/sdcard/GameSaves/slot0.sav");

    /* Verify /proc/cpuinfo compat provides ARMv7 vfp + neon + CPU architecture: 7 */
    int cpufd = abi_open("/proc/cpuinfo", O_RDONLY);
    TEST_CHECK(cpufd >= 0);
    char cpu_buf[4096]{};
    ssize_t cpn = read(cpufd, cpu_buf, sizeof(cpu_buf) - 1);
    close(cpufd);
    TEST_CHECK(cpn > 0);
    TEST_CHECK(std::strstr(cpu_buf, "vfp") != nullptr);
    TEST_CHECK(std::strstr(cpu_buf, "neon") != nullptr);
    TEST_CHECK(std::strstr(cpu_buf, "CPU architecture: 7") != nullptr);

    /* Compat cpuinfo must never live at a predictable pid-based /tmp path. */
    char cp_path[512];
    std::string cp = abi_translate_path("/proc/cpuinfo", cp_path, sizeof(cp_path));
    std::string predictable = "/tmp/talos_cpuinfo_" + std::to_string((long)getpid());
    TEST_CHECK(cp != predictable);
    if (cp != "/proc/cpuinfo") {
        TEST_CHECK(cp.rfind("/tmp/talos_cpuinfo_", 0) == 0);
    }
}

static void test_alooper_and_input_queue(void) {
    typedef void *(*prep_fn)(int);
    typedef int (*addfd_fn)(void *, int, int, int, int (*)(int, int, void *), void *);
    typedef int (*poll_fn)(int, int *, int *, void **);
    typedef void (*wake_fn)(void *);
    typedef void (*rel_fn)(void *);
    typedef void (*attach_fn)(void *, void *, int, int (*)(int, int, void *), void *);
    typedef int32_t (*getev_fn)(void *, void **);
    typedef void (*finev_fn)(void *, void *, int);
    typedef int32_t (*i32_ev_fn)(const void *);
    typedef uint32_t (*axis_fn)(const void *, int32_t, size_t);

    auto f_prep   = (prep_fn)talos_lookup_dynlib("ALooper_prepare");
    auto f_addfd  = (addfd_fn)talos_lookup_dynlib("ALooper_addFd");
    auto f_poll   = (poll_fn)talos_lookup_dynlib("ALooper_pollAll");
    auto f_wake   = (wake_fn)talos_lookup_dynlib("ALooper_wake");
    auto f_rel    = (rel_fn)talos_lookup_dynlib("ALooper_release");
    auto f_attach = (attach_fn)talos_lookup_dynlib("AInputQueue_attachLooper");
    auto f_getev  = (getev_fn)talos_lookup_dynlib("AInputQueue_getEvent");
    auto f_finev  = (finev_fn)talos_lookup_dynlib("AInputQueue_finishEvent");
    auto f_type   = (i32_ev_fn)talos_lookup_dynlib("AInputEvent_getType");
    auto f_key    = (i32_ev_fn)talos_lookup_dynlib("AKeyEvent_getKeyCode");
    auto f_axis   = (axis_fn)talos_lookup_dynlib("AMotionEvent_getAxisValue");

    TEST_CHECK(f_prep && f_addfd && f_poll && f_wake && f_rel &&
           f_attach && f_getev && f_finev && f_type && f_key && f_axis);

    void *looper = f_prep(0);
    TEST_CHECK(looper != nullptr);

    /* 1. Poll ident-based pipe FD */
    int pfd[2]{};
    TEST_CHECK(pipe(pfd) == 0);
    int marker = 123;
    TEST_CHECK(f_addfd(looper, pfd[0], 42, 1, nullptr, &marker) == 1);
    TEST_CHECK(write(pfd[1], "x", 1) == 1);
    int out_fd = -1, out_ev = 0;
    void *out_data = nullptr;
    int r = f_poll(50, &out_fd, &out_ev, &out_data);
    TEST_CHECK(r == 42 && out_fd == pfd[0] && (out_ev & 1) != 0 && out_data == &marker);
    char sink = 0;
    TEST_CHECK(read(pfd[0], &sink, 1) == 1);

    /* 2. Callback FD inside ALooper_pollAll + wake */
    int sum = 0;
    g_cb_hits = 0;
    TEST_CHECK(f_addfd(looper, pfd[0], 77, 1, test_looper_cb, &sum) == 1);
    TEST_CHECK(write(pfd[1], "\x05", 1) == 1);
    r = f_poll(15, nullptr, nullptr, nullptr);
    TEST_CHECK(g_cb_hits == 1 && sum == 5 && r == -3 /* ALOOPER_POLL_TIMEOUT */);
    f_wake(looper);
    r = f_poll(50, nullptr, nullptr, nullptr);
    TEST_CHECK(r == -1 /* ALOOPER_POLL_WAKE */);
    close(pfd[0]);
    close(pfd[1]);

    /* 3. AInputQueue push -> ALooper wake -> AKeyEvent + AMotionEvent softfp axis values */
    void *q = ndk_input_queue_create();
    TEST_CHECK(q != nullptr);
    f_attach(q, looper, 2 /* LOOPER_ID_INPUT */, nullptr, nullptr);

    m2_input_event_t kev{};
    kev.type = M2_INPUT_KEY;
    kev.device_id = 1;
    kev.source = 0x501;
    kev.action = 0;
    kev.keycode = 82; /* KEYCODE_MENU */
    TEST_CHECK(ndk_input_queue_push(q, &kev) == 0);

    m2_input_event_t mev{};
    mev.type = M2_INPUT_MOTION;
    mev.device_id = 1;
    mev.source = 0x01000010;
    mev.action = 2;
    mev.pointer_count = 1;
    mev.axes[11] = -0.625f; /* AXIS_Z */
    mev.axes[14] = 0.875f;  /* AXIS_RZ */
    mev.axes[22] = 0.5f;    /* AXIS_GAS */
    mev.axes[23] = 0.25f;   /* AXIS_BRAKE */
    TEST_CHECK(ndk_input_queue_push(q, &mev) == 0);

    r = f_poll(50, nullptr, nullptr, nullptr);
    TEST_CHECK(r == 2);

    void *ev = nullptr;
    TEST_CHECK(f_getev(q, &ev) == 0 && ev != nullptr);
    TEST_CHECK(f_type(ev) == 1 && f_key(ev) == 82);
    f_finev(q, ev, 1);

    TEST_CHECK(f_getev(q, &ev) == 0 && ev != nullptr);
    TEST_CHECK(f_type(ev) == 2);
    TEST_CHECK(std::fabs(u2f(f_axis(ev, 11, 0)) - (-0.625f)) < 1e-5f);
    TEST_CHECK(std::fabs(u2f(f_axis(ev, 14, 0)) - 0.875f) < 1e-5f);
    TEST_CHECK(std::fabs(u2f(f_axis(ev, 22, 0)) - 0.5f) < 1e-5f);
    TEST_CHECK(std::fabs(u2f(f_axis(ev, 23, 0)) - 0.25f) < 1e-5f);
    f_finev(q, ev, 1);

    TEST_CHECK(f_getev(q, &ev) < 0);

    ndk_input_queue_destroy(q);
    f_rel(looper);
}

static void test_asset_manager_and_config(const char *tmp_dir) {
    typedef void *(*open_fn)(void *, const char *, int);
    typedef int (*read_fn)(void *, void *, size_t);
    typedef long (*seek_fn)(void *, long, int);
    typedef long (*len_fn)(void *);
    typedef void (*close_fn)(void *);
    typedef void *(*cfg_new_fn)(void);
    typedef void (*cfg_str_fn)(void *, char *);
    typedef void (*cfg_del_fn)(void *);

    auto f_open  = (open_fn)talos_lookup_dynlib("AAssetManager_open");
    auto f_read  = (read_fn)talos_lookup_dynlib("AAsset_read");
    auto f_seek  = (seek_fn)talos_lookup_dynlib("AAsset_seek");
    auto f_len   = (len_fn)talos_lookup_dynlib("AAsset_getLength");
    auto f_close = (close_fn)talos_lookup_dynlib("AAsset_close");
    auto f_cnew  = (cfg_new_fn)talos_lookup_dynlib("AConfiguration_new");
    auto f_clang = (cfg_str_fn)talos_lookup_dynlib("AConfiguration_getLanguage");
    auto f_cctry = (cfg_str_fn)talos_lookup_dynlib("AConfiguration_getCountry");
    auto f_cdel  = (cfg_del_fn)talos_lookup_dynlib("AConfiguration_delete");

    TEST_CHECK(f_open && f_read && f_seek && f_len && f_close && f_cnew && f_clang && f_cctry && f_cdel);

    std::string assets_dir = std::string(tmp_dir) + "/assets";
    mkdir(assets_dir.c_str(), 0755);
    std::string fs_asset = assets_dir + "/shader.fsh";
    FILE *af = std::fopen(fs_asset.c_str(), "wb");
    TEST_CHECK(af != nullptr);
    const char *shader_txt = "void main(){gl_FragColor=vec4(1.0);}";
    std::fwrite(shader_txt, 1, std::strlen(shader_txt), af);
    std::fclose(af);

    std::string apk_path = std::string(tmp_dir) + "/test.apk";
    const char *zip_deflated = "Talos Deflated ZIP Asset Payload 1234567890 ABCDEFGHIJKLMNOPQRSTUVWXYZ!";
    write_test_zip(apk_path.c_str(), "assets/stored.txt", "HELLO_STORED",
                   "assets/deflated.txt", zip_deflated);

    ndk_asset_manager_set_sources(assets_dir.c_str(), apk_path.c_str());
    void *mgr = ndk_asset_manager_get_default();
    TEST_CHECK(mgr != nullptr);

    /* 1. Filesystem directory asset */
    void *a1 = f_open(mgr, "shader.fsh", 3);
    TEST_CHECK(a1 != nullptr && f_len(a1) == (long)std::strlen(shader_txt));
    char rbuf[128]{};
    TEST_CHECK(f_read(a1, rbuf, sizeof(rbuf) - 1) == (int)std::strlen(shader_txt));
    TEST_CHECK(std::strcmp(rbuf, shader_txt) == 0);
    f_close(a1);

    /* 2. APK ZIP STORED + DEFLATED assets */
    void *a2 = f_open(mgr, "stored.txt", 3);
    TEST_CHECK(a2 != nullptr && f_len(a2) == 12);
    std::memset(rbuf, 0, sizeof(rbuf));
    TEST_CHECK(f_seek(a2, 6, SEEK_SET) == 6);
    TEST_CHECK(f_read(a2, rbuf, 6) == 6);
    TEST_CHECK(std::strcmp(rbuf, "STORED") == 0);
    f_close(a2);

    void *a3 = f_open(mgr, "deflated.txt", 3);
    TEST_CHECK(a3 != nullptr && f_len(a3) == (long)std::strlen(zip_deflated));
    std::memset(rbuf, 0, sizeof(rbuf));
    TEST_CHECK(f_read(a3, rbuf, sizeof(rbuf) - 1) == (int)std::strlen(zip_deflated));
    TEST_CHECK(std::strcmp(rbuf, zip_deflated) == 0);
    f_close(a3);

    TEST_CHECK(f_open(mgr, "nonexistent.bin", 3) == nullptr);

    typedef void *(*asset_mgr_from_java_fn)(void *, void *);
    typedef int (*asset_open_fd_fn)(void *, long *, long *);
    auto f_from_java = (asset_mgr_from_java_fn)talos_lookup_dynlib("AAssetManager_fromJava");
    auto f_open_fd = (asset_open_fd_fn)talos_lookup_dynlib("AAsset_openFileDescriptor");
    TEST_CHECK(f_from_java && f_open_fd);
    TEST_CHECK(f_from_java(nullptr, mgr) == mgr);
    void *a4 = f_open(mgr, "stored.txt", 3);
    TEST_CHECK(a4 != nullptr);
    long start = -1, length = -1;
    int fd = f_open_fd(a4, &start, &length);
    TEST_CHECK(fd >= 0);
    TEST_CHECK(start == 0 && length == 12);
    char fdbuf[16]{};
    TEST_CHECK(pread(fd, fdbuf, 12, 0) == 12);
    TEST_CHECK(std::strcmp(fdbuf, "HELLO_STORED") == 0);
    close(fd);
    f_close(a4);

    void *cfg = f_cnew();
    char lang[2]{}, country[2]{};
    f_clang(cfg, lang);
    f_cctry(cfg, country);
    TEST_CHECK(lang[0] == 'e' && lang[1] == 'n');
    TEST_CHECK(country[0] == 'U' && country[1] == 'S');
    f_cdel(cfg);
}

static char g_tmp_dirs[4][256];
static size_t g_tmp_dir_count = 0;

static void track_tmp_dir(const char *path) {
    if (!path || !*path) return;
    if (g_tmp_dir_count < sizeof(g_tmp_dirs) / sizeof(g_tmp_dirs[0])) {
        std::snprintf(g_tmp_dirs[g_tmp_dir_count], sizeof(g_tmp_dirs[0]), "%s", path);
        g_tmp_dir_count++;
    }
}

static void cleanup_tmp_dirs(void) {
    for (size_t i = g_tmp_dir_count; i > 0; i--) {
        rm_rf_dir(g_tmp_dirs[i - 1]);
    }
    g_tmp_dir_count = 0;
}

static void cleanup_on_signal(int sig) {
    /* TEST_CHECK aborts without running atexit handlers */
    cleanup_tmp_dirs();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

int main(void) {
    std::atexit(cleanup_tmp_dirs);
    std::signal(SIGABRT, cleanup_on_signal);

    char tmpl[] = "/tmp/talos_ndk_test_XXXXXX";
    char *tmp_dir = mkdtemp(tmpl);
    TEST_CHECK(tmp_dir != nullptr);
    track_tmp_dir(tmp_dir);

    test_abi_and_path_additions(tmp_dir);
    test_alooper_and_input_queue();
    test_asset_manager_and_config(tmp_dir);

    cleanup_tmp_dirs();
    std::printf("[PASS] talos_ndk_tests completed successfully!\n");
    return 0;
}
