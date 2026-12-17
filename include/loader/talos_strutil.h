#ifndef LOADER_TALOS_STRUTIL_H
#define LOADER_TALOS_STRUTIL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Duplicate a NUL-terminated string; returns NULL when s is NULL or on OOM. */
char *talos_strdup(const char *s);

/* Trim leading/trailing ASCII whitespace in place; returns s advanced past leading space. */
char *talos_trim_inplace(char *s);

/* Append src to a bounded dst string, truncating without overflow. */
void talos_append_str(char *dst, size_t dst_sz, const char *src);

/* Copy src into dst, truncating to dst_sz - 1 bytes and always NUL-terminating; NULL src copies "". */
void talos_copy_str(char *dst, size_t dst_sz, const char *src);

/* Little-endian binary readers. */
uint16_t talos_read_le16(const uint8_t *p);
uint32_t talos_read_le32(const uint8_t *p);

/* Join dir + "/" + name into a bounded buffer (truncating, always NUL-terminated). */
void talos_join_path_bounded(char *out, size_t out_sz, const char *dir, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_STRUTIL_H */
