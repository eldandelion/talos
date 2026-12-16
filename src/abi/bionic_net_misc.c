#include "loader/abi_functions.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* --------------------------------------------------------------------------
 * Bionic <-> glibc addrinfo/getnameinfo/EAI translation
 * -------------------------------------------------------------------------- */
static int translate_bionic_ai_flags(int b_flags) {
    int g = 0;
    if (b_flags & BIONIC_AI_PASSIVE)       g |= AI_PASSIVE;
    if (b_flags & BIONIC_AI_CANONNAME)     g |= AI_CANONNAME;
    if (b_flags & BIONIC_AI_NUMERICHOST)   g |= AI_NUMERICHOST;
    if (b_flags & BIONIC_AI_NUMERICSERV)   g |= AI_NUMERICSERV;
    if (b_flags & BIONIC_AI_ALL)           g |= AI_ALL;
    if (b_flags & BIONIC_AI_ADDRCONFIG)    g |= AI_ADDRCONFIG;
    if (b_flags & (BIONIC_AI_V4MAPPED | BIONIC_AI_V4MAPPED_CFG)) g |= AI_V4MAPPED;
    return g;
}

static int translate_bionic_ni_flags(int b_flags) {
    int g = 0;
    if (b_flags & BIONIC_NI_NOFQDN)      g |= NI_NOFQDN;
    if (b_flags & BIONIC_NI_NUMERICHOST) g |= NI_NUMERICHOST;
    if (b_flags & BIONIC_NI_NAMEREQD)    g |= NI_NAMEREQD;
    if (b_flags & BIONIC_NI_NUMERICSERV) g |= NI_NUMERICSERV;
    if (b_flags & BIONIC_NI_DGRAM)       g |= NI_DGRAM;
    return g;
}

static int bionic_eai_from_glibc(int g_rc) {
    switch (g_rc) {
        case 0:              return 0;
        case EAI_ADDRFAMILY: return BIONIC_EAI_ADDRFAMILY;
        case EAI_AGAIN:      return BIONIC_EAI_AGAIN;
        case EAI_BADFLAGS:   return BIONIC_EAI_BADFLAGS;
        case EAI_FAIL:       return BIONIC_EAI_FAIL;
        case EAI_FAMILY:     return BIONIC_EAI_FAMILY;
        case EAI_MEMORY:     return BIONIC_EAI_MEMORY;
        case EAI_NODATA:     return BIONIC_EAI_NODATA;
        case EAI_NONAME:     return BIONIC_EAI_NONAME;
        case EAI_SERVICE:    return BIONIC_EAI_SERVICE;
        case EAI_SOCKTYPE:   return BIONIC_EAI_SOCKTYPE;
        case EAI_SYSTEM:     return BIONIC_EAI_SYSTEM;
        case EAI_OVERFLOW:   return BIONIC_EAI_OVERFLOW;
        default:             return BIONIC_EAI_FAIL;
    }
}

static int glibc_eai_from_bionic(int b_rc) {
    switch (b_rc) {
        case BIONIC_EAI_ADDRFAMILY: return EAI_ADDRFAMILY;
        case BIONIC_EAI_AGAIN:      return EAI_AGAIN;
        case BIONIC_EAI_BADFLAGS:   return EAI_BADFLAGS;
        case BIONIC_EAI_FAIL:       return EAI_FAIL;
        case BIONIC_EAI_FAMILY:     return EAI_FAMILY;
        case BIONIC_EAI_MEMORY:     return EAI_MEMORY;
        case BIONIC_EAI_NODATA:     return EAI_NODATA;
        case BIONIC_EAI_NONAME:     return EAI_NONAME;
        case BIONIC_EAI_SERVICE:    return EAI_SERVICE;
        case BIONIC_EAI_SOCKTYPE:   return EAI_SOCKTYPE;
        case BIONIC_EAI_SYSTEM:     return EAI_SYSTEM;
        case BIONIC_EAI_OVERFLOW:   return EAI_OVERFLOW;
        default:                    return b_rc;
    }
}

ABI_HIDDEN int abi_getaddrinfo(const char *node, const char *service,
                               const bionic_addrinfo *hints, bionic_addrinfo **res) {
    if (!res) {
        return BIONIC_EAI_FAIL;
    }
    *res = NULL;

    struct addrinfo h_hints;
    if (hints) {
        memset(&h_hints, 0, sizeof(h_hints));
        h_hints.ai_flags = translate_bionic_ai_flags(hints->ai_flags);
        h_hints.ai_family = hints->ai_family;
        h_hints.ai_socktype = hints->ai_socktype;
        h_hints.ai_protocol = hints->ai_protocol;
        h_hints.ai_addrlen = (socklen_t)hints->ai_addrlen;
        h_hints.ai_addr = hints->ai_addr;
        h_hints.ai_canonname = hints->ai_canonname;
    }

    struct addrinfo *h_res = NULL;
    int rc = getaddrinfo(node, service, hints ? &h_hints : NULL, &h_res);
    if (rc != 0 || !h_res) {
        return rc ? bionic_eai_from_glibc(rc) : 0;
    }

    bionic_addrinfo *head = NULL;
    bionic_addrinfo *tail = NULL;
    for (struct addrinfo *cur = h_res; cur; cur = cur->ai_next) {
        bionic_addrinfo *node_out = (bionic_addrinfo *)calloc(1, sizeof(bionic_addrinfo));
        if (!node_out) {
            freeaddrinfo(h_res);
            abi_freeaddrinfo(head);
            return BIONIC_EAI_MEMORY;
        }
        node_out->ai_flags = cur->ai_flags;
        node_out->ai_family = cur->ai_family;
        node_out->ai_socktype = cur->ai_socktype;
        node_out->ai_protocol = cur->ai_protocol;
        node_out->ai_addrlen = (int32_t)cur->ai_addrlen;
        if (cur->ai_canonname) {
            node_out->ai_canonname = strdup(cur->ai_canonname);
        }
        if (cur->ai_addr && cur->ai_addrlen > 0) {
            node_out->ai_addr = (struct sockaddr *)malloc(cur->ai_addrlen);
            if (!node_out->ai_addr) {
                free(node_out->ai_canonname);
                free(node_out);
                freeaddrinfo(h_res);
                abi_freeaddrinfo(head);
                return BIONIC_EAI_MEMORY;
            }
            memcpy(node_out->ai_addr, cur->ai_addr, cur->ai_addrlen);
        }
        if (!head) head = node_out;
        else tail->ai_next = node_out;
        tail = node_out;
    }

    freeaddrinfo(h_res);
    *res = head;
    return 0;
}

ABI_HIDDEN void abi_freeaddrinfo(bionic_addrinfo *res) {
    while (res) {
        bionic_addrinfo *next = res->ai_next;
        free(res->ai_canonname);
        free(res->ai_addr);
        free(res);
        res = next;
    }
}

ABI_HIDDEN int abi_getnameinfo(const void *sa, uint32_t salen, char *host, uint32_t hostlen,
                               char *serv, uint32_t servlen, int flags) {
    int rc = getnameinfo((const struct sockaddr *)sa, (socklen_t)salen,
                         host, (socklen_t)hostlen, serv, (socklen_t)servlen,
                         translate_bionic_ni_flags(flags));
    return bionic_eai_from_glibc(rc);
}

ABI_HIDDEN const char *abi_gai_strerror(int b_ecode) {
    return gai_strerror(glibc_eai_from_bionic(b_ecode));
}

/* Bionic struct passwd omits glibc's pw_gecos field */
typedef struct {
    char    *pw_name;
    char    *pw_passwd;
    uint32_t pw_uid;
    uint32_t pw_gid;
    char    *pw_dir;
    char    *pw_shell;
} bionic_passwd;

ABI_HIDDEN void *abi_getpwuid(unsigned int uid) {
    static __thread bionic_passwd b_pw;
    struct passwd *pw = getpwuid((uid_t)uid);
    if (!pw) {
        return NULL;
    }
    b_pw.pw_name = pw->pw_name;
    b_pw.pw_passwd = pw->pw_passwd;
    b_pw.pw_uid = (uint32_t)pw->pw_uid;
    b_pw.pw_gid = (uint32_t)pw->pw_gid;
    b_pw.pw_dir = pw->pw_dir;
    b_pw.pw_shell = pw->pw_shell;
    return &b_pw;
}

ABI_HIDDEN int abi_fcntl(int fd, int cmd, ...) {
    va_list ap;
    va_start(ap, cmd);
    unsigned long arg = va_arg(ap, unsigned long);
    va_end(ap);
    return fcntl(fd, cmd, arg);
}

/* --------------------------------------------------------------------------
 * RFC 3174 SHA1 for Bionic libc symbols (SHA1Init / SHA1Update / SHA1Final)
 * -------------------------------------------------------------------------- */
#define ROL32(v, b) (((v) << (b)) | ((v) >> (32 - (b))))

static void sha1_transform(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 80; i++) {
        w[i] = ROL32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = ROL32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = ROL32(b, 30);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

ABI_HIDDEN void abi_SHA1Init(bionic_SHA1_CTX *ctx) {
    if (!ctx) return;
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->count[0] = 0;
    ctx->count[1] = 0;
}

ABI_HIDDEN void abi_SHA1Update(bionic_SHA1_CTX *ctx, const uint8_t *data, uint32_t len) {
    if (!ctx || (!data && len > 0)) return;
    uint32_t j = (ctx->count[0] >> 3) & 63u;
    uint32_t prev = ctx->count[0];
    ctx->count[0] += (len << 3);
    if (ctx->count[0] < prev) {
        ctx->count[1]++;
    }
    ctx->count[1] += (len >> 29);

    uint32_t i = 0;
    if ((j + len) > 63u) {
        uint32_t part = 64u - j;
        memcpy(&ctx->buffer[j], data, part);
        sha1_transform(ctx->state, ctx->buffer);
        for (i = part; i + 63u < len; i += 64u) {
            sha1_transform(ctx->state, &data[i]);
        }
        j = 0;
    }
    if (i < len) {
        memcpy(&ctx->buffer[j], &data[i], len - i);
    }
}

ABI_HIDDEN void abi_SHA1Final(uint8_t digest[20], bionic_SHA1_CTX *ctx) {
    if (!ctx || !digest) return;
    uint8_t finalcount[8];
    for (int i = 0; i < 8; i++) {
        finalcount[i] = (uint8_t)((ctx->count[(i >= 4 ? 0 : 1)] >> ((3 - (i & 3)) * 8)) & 255u);
    }
    uint8_t c = 0x80u;
    abi_SHA1Update(ctx, &c, 1);
    while ((ctx->count[0] & 504u) != 448u) {
        c = 0;
        abi_SHA1Update(ctx, &c, 1);
    }
    abi_SHA1Update(ctx, finalcount, 8);
    for (int i = 0; i < 20; i++) {
        digest[i] = (uint8_t)((ctx->state[i >> 2] >> ((3 - (i & 3)) * 8)) & 255u);
    }
    memset(ctx, 0, sizeof(*ctx));
}

ABI_HIDDEN size_t abi_strlcpy(char *dst, const char *src, size_t size) {
    size_t slen = strlen(src);
    if (size > 0) {
        size_t copy_len = (slen >= size) ? (size - 1) : slen;
        memcpy(dst, src, copy_len);
        dst[copy_len] = '\0';
    }
    return slen;
}

static char g_prop_model[128] = "ARM Linux";
static char g_prop_mfr[128]   = "Talos";
static char g_prop_hw[128]    = "armhf";

ABI_HIDDEN void abi_set_device_props(const char *model, const char *manufacturer, const char *hardware) {
    if (model && *model) abi_strlcpy(g_prop_model, model, sizeof(g_prop_model));
    if (manufacturer && *manufacturer) abi_strlcpy(g_prop_mfr, manufacturer, sizeof(g_prop_mfr));
    if (hardware && *hardware) abi_strlcpy(g_prop_hw, hardware, sizeof(g_prop_hw));
}

ABI_HIDDEN int abi___system_property_get(const char *name, char *value) {
    if (!name || !value) return 0;
    const char *v = "";
    if (strcmp(name, "ro.build.version.sdk") == 0) v = "23";
    else if (strcmp(name, "ro.build.version.release") == 0) v = "6.0";
    else if (strcmp(name, "ro.product.cpu.abi") == 0) v = "armeabi-v7a";
    else if (strcmp(name, "ro.product.model") == 0) v = g_prop_model;
    else if (strcmp(name, "ro.product.manufacturer") == 0) v = g_prop_mfr;
    else if (strcmp(name, "ro.hardware") == 0) v = g_prop_hw;
    size_t len = strlen(v);
    memcpy(value, v, len + 1);
    return (int)len;
}

ABI_HIDDEN int abi___android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    fprintf(stderr, "[ANDROID/%d][%s] ", prio, tag ? tag : "?");
    int r = vfprintf(stderr, fmt ? fmt : "", ap);
    fputc('\n', stderr);
    return r;
}

ABI_HIDDEN int abi___android_log_print(int prio, const char *tag, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = abi___android_log_vprint(prio, tag, fmt, ap);
    va_end(ap);
    return r;
}

ABI_HIDDEN int abi___android_log_write(int prio, const char *tag, const char *text) {
    return fprintf(stderr, "[ANDROID/%d][%s] %s\n", prio, tag ? tag : "?", text ? text : "");
}

ABI_HIDDEN void abi___google_potentially_blocking_region_begin(void) {}
ABI_HIDDEN void abi___google_potentially_blocking_region_end(void) {}

ABI_HIDDEN long abi_syscall(long number, ...) {
    va_list ap;
    va_start(ap, number);
    long a0 = va_arg(ap, long);
    long a1 = va_arg(ap, long);
    long a2 = va_arg(ap, long);
    long a3 = va_arg(ap, long);
    long a4 = va_arg(ap, long);
    long a5 = va_arg(ap, long);
    va_end(ap);
    return syscall(number, a0, a1, a2, a3, a4, a5);
}

ABI_HIDDEN int abi_fork(void) {
    errno = EAGAIN;
    return -1;
}

ABI_HIDDEN int abi_execl(const char *path, const char *arg, ...) {
    (void)path;
    (void)arg;
    errno = EACCES;
    return -1;
}

ABI_HIDDEN int abi_ptrace(int request, ...) {
    (void)request;
    errno = EPERM;
    return -1;
}

ABI_HIDDEN struct tm *abi_localtime_r(const int32_t *timep, struct tm *result) {
    if (!timep || !result) {
        errno = EINVAL;
        return NULL;
    }
    time_t t = (time_t)(*timep);
    return localtime_r(&t, result);
}

ABI_HIDDEN void abi___cxa_pure_virtual(void) {
    fprintf(stderr, "[TALOS][ABI] Pure virtual function called in guest library\n");
    fflush(stderr);
    abort();
}

ABI_HIDDEN void abi_operator_delete(void *ptr) {
    free(ptr);
}

ABI_HIDDEN int abi___page_size = 4096;
