#include "loader/talos_strutil.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

char *talos_strdup(const char *s) {
    if (!s) return NULL;
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p) memcpy(p, s, n + 1);
    return p;
}

char *talos_trim_inplace(char *s) {
    if (!s) return NULL;
    while (*s && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) *--end = '\0';
    return s;
}

void talos_append_str(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0 || !src) return;
    size_t cur = strlen(dst);
    if (cur + 1 >= dst_sz) return;
    size_t n = strlen(src);
    size_t rem = dst_sz - 1 - cur;
    if (n > rem) n = rem;
    memcpy(dst + cur, src, n);
    dst[cur + n] = '\0';
}

uint16_t talos_read_le16(const uint8_t *p) {
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
}

uint32_t talos_read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void strutil_copy_bounded(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void talos_join_path_bounded(char *out, size_t out_sz, const char *dir, const char *name) {
    if (!out || out_sz == 0) return;
    out[0] = '\0';
    strutil_copy_bounded(out, out_sz, dir);
    talos_append_str(out, out_sz, "/");
    talos_append_str(out, out_sz, name);
}
