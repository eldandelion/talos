#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "loader/abi_functions.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* 3x84B Bionic __sF array: [0]=stdin (+0), [1]=stdout (+84), [2]=stderr (+168) */
ABI_HIDDEN bionic_FILE abi_bionic_sF[3];

static FILE *translate_file(void *fp) {
    if (fp == (void *)&abi_bionic_sF[0]) return stdin;
    if (fp == (void *)&abi_bionic_sF[1]) return stdout;
    if (fp == (void *)&abi_bionic_sF[2]) return stderr;
    return (FILE *)fp;
}

ABI_HIDDEN int *abi___errno(void) {
    return __errno_location();
}

ABI_HIDDEN uintptr_t abi___stack_chk_guard = 0x595A4241u;

ABI_HIDDEN void abi___stack_chk_fail(void) {
    fprintf(stderr, "[abi] *** stack smashing detected in guest Bionic library ***\n");
    abort();
}

ABI_HIDDEN void *abi_fopen(const char *path, const char *mode) {
    if (!path || !mode) {
        errno = EINVAL;
        return NULL;
    }
    char translated[1024];
    const char *p = abi_translate_path(path, translated, sizeof(translated));
    abi_record_storage_op(path, p);
    return (void *)fopen(p, mode);
}

ABI_HIDDEN void *abi_fdopen(int fd, const char *mode) {
    return (void *)fdopen(fd, mode);
}

ABI_HIDDEN int abi_fclose(void *fp) {
    FILE *f = translate_file(fp);
    if (f == stdin || f == stdout || f == stderr) {
        return 0;
    }
    return fclose(f);
}

ABI_HIDDEN size_t abi_fread(void *ptr, size_t size, size_t nmemb, void *fp) {
    return fread(ptr, size, nmemb, translate_file(fp));
}

ABI_HIDDEN size_t abi_fwrite(const void *ptr, size_t size, size_t nmemb, void *fp) {
    return fwrite(ptr, size, nmemb, translate_file(fp));
}

ABI_HIDDEN int abi_fgetc(void *fp) {
    return fgetc(translate_file(fp));
}

ABI_HIDDEN int abi_fputc(int c, void *fp) {
    return fputc(c, translate_file(fp));
}

ABI_HIDDEN int abi_fputs(const char *s, void *fp) {
    return fputs(s, translate_file(fp));
}

ABI_HIDDEN char *abi_fgets(char *s, int size, void *fp) {
    return fgets(s, size, translate_file(fp));
}

ABI_HIDDEN int abi_ungetc(int c, void *fp) {
    return ungetc(c, translate_file(fp));
}

ABI_HIDDEN int abi_fflush(void *fp) {
    return fp ? fflush(translate_file(fp)) : fflush(NULL);
}

ABI_HIDDEN int abi_fseek(void *fp, long offset, int whence) {
    return fseek(translate_file(fp), offset, whence);
}

ABI_HIDDEN long abi_ftell(void *fp) {
    return ftell(translate_file(fp));
}

ABI_HIDDEN int abi_fseeko(void *fp, long offset, int whence) {
    return fseeko(translate_file(fp), (off_t)offset, whence);
}

ABI_HIDDEN long abi_ftello(void *fp) {
    return (long)ftello(translate_file(fp));
}

ABI_HIDDEN int abi_vasprintf(char **strp, const char *fmt, va_list ap) {
    return vasprintf(strp, fmt, ap);
}

ABI_HIDDEN void abi___assert2(const char *file, int line, const char *func, const char *failedexpr) {
    fprintf(stderr, "[TALOS][ASSERT] %s:%d: %s: assertion \"%s\" failed\n",
            file ? file : "?", line, func ? func : "?", failedexpr ? failedexpr : "?");
    fflush(stderr);
    abort();
}

ABI_HIDDEN void abi_clearerr(void *fp) {
    clearerr(translate_file(fp));
}

ABI_HIDDEN int abi_ferror(void *fp) {
    return ferror(translate_file(fp));
}

ABI_HIDDEN int abi_setvbuf(void *fp, char *buf, int mode, size_t size) {
    return setvbuf(translate_file(fp), buf, mode, size);
}

ABI_HIDDEN int abi_fprintf(void *fp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfprintf(translate_file(fp), fmt, ap);
    va_end(ap);
    return r;
}

ABI_HIDDEN int abi_vfprintf(void *fp, const char *fmt, va_list ap) {
    return vfprintf(translate_file(fp), fmt, ap);
}

ABI_HIDDEN int abi_fscanf(void *fp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfscanf(translate_file(fp), fmt, ap);
    va_end(ap);
    return r;
}

ABI_HIDDEN void abi_perror(const char *s) {
    perror(s);
}

ABI_HIDDEN wint_t abi_getwc(void *fp) {
    return getwc(translate_file(fp));
}

ABI_HIDDEN wint_t abi_putwc(wchar_t wc, void *fp) {
    return putwc(wc, translate_file(fp));
}

ABI_HIDDEN wint_t abi_ungetwc(wint_t wc, void *fp) {
    return ungetwc(wc, translate_file(fp));
}

/* 4-byte Bionic mbstate_t <-> 8-byte glibc mbstate_t bridge.
 * Value 0 denotes initial shift state; partial multi-byte sequences store a
 * slot cookie (0x4D420000 | idx) inside the 4-byte guest buffer. */
#define MBSTATE_MAGIC_MASK 0xFFFF0000u
#define MBSTATE_MAGIC_VAL  0x4D420000u
#define MAX_MB_SLOTS       64

static mbstate_t g_mb_slots[MAX_MB_SLOTS];
static uint8_t   g_mb_used[MAX_MB_SLOTS];
static pthread_mutex_t g_mb_mtx = PTHREAD_MUTEX_INITIALIZER;

static void unpack_mbstate(bionic_mbstate_t *ps, mbstate_t *out, int *out_slot) {
    memset(out, 0, sizeof(*out));
    *out_slot = -1;
    if (!ps) return;
    uint32_t raw = 0;
    memcpy(&raw, ps, sizeof(raw));
    if ((raw & MBSTATE_MAGIC_MASK) == MBSTATE_MAGIC_VAL) {
        uint32_t idx = raw & 0xFFFFu;
        if (idx < MAX_MB_SLOTS) {
            pthread_mutex_lock(&g_mb_mtx);
            if (g_mb_used[idx]) {
                *out = g_mb_slots[idx];
                *out_slot = (int)idx;
            }
            pthread_mutex_unlock(&g_mb_mtx);
        }
    }
}

static void pack_mbstate(bionic_mbstate_t *ps, const mbstate_t *in, int slot) {
    if (!ps) return;
    if (mbsinit(in)) {
        if (slot >= 0) {
            pthread_mutex_lock(&g_mb_mtx);
            g_mb_used[slot] = 0;
            pthread_mutex_unlock(&g_mb_mtx);
        }
        uint32_t zero = 0;
        memcpy(ps, &zero, sizeof(zero));
        return;
    }
    pthread_mutex_lock(&g_mb_mtx);
    int target = slot;
    if (target < 0) {
        for (int i = 0; i < MAX_MB_SLOTS; i++) {
            if (!g_mb_used[i]) {
                target = i;
                g_mb_used[i] = 1;
                break;
            }
        }
    }
    if (target >= 0) {
        g_mb_slots[target] = *in;
        uint32_t cookie = MBSTATE_MAGIC_VAL | (uint32_t)target;
        memcpy(ps, &cookie, sizeof(cookie));
    }
    pthread_mutex_unlock(&g_mb_mtx);
}

ABI_HIDDEN size_t abi_mbrtowc(wchar_t *pwc, const char *s, size_t n, bionic_mbstate_t *ps) {
    mbstate_t host_st;
    int slot = -1;
    if (!ps) {
        return mbrtowc(pwc, s, n, NULL);
    }
    unpack_mbstate(ps, &host_st, &slot);
    size_t r = mbrtowc(pwc, s, n, &host_st);
    pack_mbstate(ps, &host_st, slot);
    return r;
}

ABI_HIDDEN size_t abi_wcrtomb(char *s, wchar_t wc, bionic_mbstate_t *ps) {
    mbstate_t host_st;
    int slot = -1;
    if (!ps) {
        return wcrtomb(s, wc, NULL);
    }
    unpack_mbstate(ps, &host_st, &slot);
    size_t r = wcrtomb(s, wc, &host_st);
    pack_mbstate(ps, &host_st, slot);
    return r;
}

/* --------------------------------------------------------------------------
 * Bionic _ctype_, _tolower_tab_, _toupper_tab_ (C locale, 257 entries each)
 * Bit flags: _U=0x01, _L=0x02, _N=0x04, _S=0x08, _P=0x10, _C=0x20, _X=0x40, _B=0x80
 * -------------------------------------------------------------------------- */
#define CU 0x01
#define CL 0x02
#define CN 0x04
#define CS 0x08
#define CP 0x10
#define CC 0x20
#define CX 0x40
#define CB 0x80

static const char g_bionic_ctype_tab[257] = {
    0,
    /* 0x00..0x08 */ CC, CC, CC, CC, CC, CC, CC, CC, CC,
    /* 0x09 \t    */ CC | CS,
    /* 0x0a..0x0d */ CC | CS, CC | CS, CC | CS, CC | CS,
    /* 0x0e..0x1f */ CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC, CC,
    /* 0x20 ' '   */ CS | CB,
    /* 0x21..0x2f */ CP, CP, CP, CP, CP, CP, CP, CP, CP, CP, CP, CP, CP, CP, CP,
    /* 0x30..0x39 */ CN | CX, CN | CX, CN | CX, CN | CX, CN | CX, CN | CX, CN | CX, CN | CX, CN | CX, CN | CX,
    /* 0x3a..0x40 */ CP, CP, CP, CP, CP, CP, CP,
    /* 0x41..0x46 */ CU | CX, CU | CX, CU | CX, CU | CX, CU | CX, CU | CX,
    /* 0x47..0x5a */ CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU, CU,
    /* 0x5b..0x60 */ CP, CP, CP, CP, CP, CP,
    /* 0x61..0x66 */ CL | CX, CL | CX, CL | CX, CL | CX, CL | CX, CL | CX,
    /* 0x67..0x7a */ CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL, CL,
    /* 0x7b..0x7e */ CP, CP, CP, CP,
    /* 0x7f       */ CC
    /* 0x80..0xff zero-initialized */
};

static const int16_t g_bionic_tolower_tab[257] = {
    -1,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o',
     'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',0x5b,0x5c,0x5d,0x5e,0x5f,
    0x60,0x61,0x62,0x63,0x64,0x65,0x66,0x67,0x68,0x69,0x6a,0x6b,0x6c,0x6d,0x6e,0x6f,
    0x70,0x71,0x72,0x73,0x74,0x75,0x76,0x77,0x78,0x79,0x7a,0x7b,0x7c,0x7d,0x7e,0x7f,
    0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f,
    0xa0,0xa1,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xab,0xac,0xad,0xae,0xaf,
    0xb0,0xb1,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xbe,0xbf,
    0xc0,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,
    0xe0,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,
    0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff
};

static const int16_t g_bionic_toupper_tab[257] = {
    -1,
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x4b,0x4c,0x4d,0x4e,0x4f,
    0x50,0x51,0x52,0x53,0x54,0x55,0x56,0x57,0x58,0x59,0x5a,0x5b,0x5c,0x5d,0x5e,0x5f,
    0x60, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O',
     'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z',0x7b,0x7c,0x7d,0x7e,0x7f,
    0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8a,0x8b,0x8c,0x8d,0x8e,0x8f,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9a,0x9b,0x9c,0x9d,0x9e,0x9f,
    0xa0,0xa1,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8,0xa9,0xaa,0xab,0xac,0xad,0xae,0xaf,
    0xb0,0xb1,0xb2,0xb3,0xb4,0xb5,0xb6,0xb7,0xb8,0xb9,0xba,0xbb,0xbc,0xbd,0xbe,0xbf,
    0xc0,0xc1,0xc2,0xc3,0xc4,0xc5,0xc6,0xc7,0xc8,0xc9,0xca,0xcb,0xcc,0xcd,0xce,0xcf,
    0xd0,0xd1,0xd2,0xd3,0xd4,0xd5,0xd6,0xd7,0xd8,0xd9,0xda,0xdb,0xdc,0xdd,0xde,0xdf,
    0xe0,0xe1,0xe2,0xe3,0xe4,0xe5,0xe6,0xe7,0xe8,0xe9,0xea,0xeb,0xec,0xed,0xee,0xef,
    0xf0,0xf1,0xf2,0xf3,0xf4,0xf5,0xf6,0xf7,0xf8,0xf9,0xfa,0xfb,0xfc,0xfd,0xfe,0xff
};

ABI_HIDDEN const char *abi__ctype_ = g_bionic_ctype_tab;
ABI_HIDDEN const int16_t *abi__tolower_tab_ = g_bionic_tolower_tab;
ABI_HIDDEN const int16_t *abi__toupper_tab_ = g_bionic_toupper_tab;
