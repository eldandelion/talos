#ifndef LOADER_TALOS_ZIP_H
#define LOADER_TALOS_ZIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct talos_zip_entry {
    char     name[512];
    uint16_t method;      /* 0 = STORE, 8 = DEFLATE */
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t crc32;
    uint32_t lfh_off;
} talos_zip_entry_t;

typedef struct talos_zip talos_zip_t;

talos_zip_t *talos_zip_open(const char *path);
void talos_zip_close(talos_zip_t *zip);
size_t talos_zip_entry_count(const talos_zip_t *zip);
const talos_zip_entry_t *talos_zip_entry_at(const talos_zip_t *zip, size_t index);
const talos_zip_entry_t *talos_zip_find(const talos_zip_t *zip, const char *name);
int talos_zip_read_entry(talos_zip_t *zip, const talos_zip_entry_t *entry,
                         uint8_t **out_buf, size_t *out_len);
int talos_zip_extract_to_file(talos_zip_t *zip, const talos_zip_entry_t *entry,
                              const char *dest_path, int mode);

#ifdef __cplusplus
}
#endif

#endif /* LOADER_TALOS_ZIP_H */
