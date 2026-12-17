#include "loader/talos_zip.h"
#include "loader/talos_strutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define ZIP_CD_SIG     0x02014b50u
#define ZIP_LFH_SIG    0x04034b50u
#define ZIP_TAIL_MAX   (65536u + 22u)
#define ZIP_CHUNK_SZ   65536u

struct talos_zip {
    FILE             *fp;
    talos_zip_entry_t *entries;
    size_t            entry_count;
};

talos_zip_t *talos_zip_open(const char *path) {
    if (!path || !*path) return NULL;
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;

    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long fsize_l = ftell(fp);
    if (fsize_l < 22) { fclose(fp); return NULL; }
    size_t fsize = (size_t)fsize_l;

    size_t tail_sz = fsize < ZIP_TAIL_MAX ? fsize : ZIP_TAIL_MAX;
    uint8_t *tail = (uint8_t *)malloc(tail_sz);
    if (!tail) { fclose(fp); return NULL; }
    if (fseek(fp, (long)(fsize - tail_sz), SEEK_SET) != 0 ||
        fread(tail, 1, tail_sz, fp) != tail_sz) {
        free(tail); fclose(fp); return NULL;
    }

    long eocd_rel = -1;
    for (long i = (long)tail_sz - 22; i >= 0; i--) {
        if (tail[i] == 0x50 && tail[i + 1] == 0x4b &&
            tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
            eocd_rel = i;
            break;
        }
    }
    if (eocd_rel < 0) {
        free(tail); fclose(fp); return NULL;
    }

    uint16_t total_entries = talos_read_le16(&tail[eocd_rel + 10]);
    uint32_t cd_size = talos_read_le32(&tail[eocd_rel + 12]);
    uint32_t cd_off  = talos_read_le32(&tail[eocd_rel + 16]);
    free(tail);

    if ((size_t)cd_off + (size_t)cd_size > fsize || cd_size < 46) {
        fclose(fp); return NULL;
    }

    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) { fclose(fp); return NULL; }
    if (fseek(fp, (long)cd_off, SEEK_SET) != 0 ||
        fread(cd, 1, cd_size, fp) != cd_size) {
        free(cd); fclose(fp); return NULL;
    }

    talos_zip_entry_t *entries = (talos_zip_entry_t *)calloc(
        total_entries > 0 ? total_entries : 1, sizeof(talos_zip_entry_t));
    if (!entries) { free(cd); fclose(fp); return NULL; }

    size_t count = 0;
    size_t pos = 0;
    while (pos + 46 <= cd_size && count < total_entries) {
        if (talos_read_le32(&cd[pos]) != ZIP_CD_SIG) break;
        uint16_t method      = talos_read_le16(&cd[pos + 10]);
        uint32_t crc         = talos_read_le32(&cd[pos + 16]);
        uint32_t comp_size   = talos_read_le32(&cd[pos + 20]);
        uint32_t uncomp_size = talos_read_le32(&cd[pos + 24]);
        uint16_t name_len    = talos_read_le16(&cd[pos + 28]);
        uint16_t extra_len   = talos_read_le16(&cd[pos + 30]);
        uint16_t comment_len = talos_read_le16(&cd[pos + 32]);
        uint32_t lfh_off     = talos_read_le32(&cd[pos + 42]);
        size_t next_pos = pos + 46u + name_len + extra_len + comment_len;
        if (next_pos > cd_size) break;

        if (method != 0 && method != 8) {
            fprintf(stderr, "[ZIP] Warning: unsupported method %u for entry at offset %u, skipping\n",
                    method, lfh_off);
            pos = next_pos;
            continue;
        }

        talos_zip_entry_t *e = &entries[count];
        size_t copy_len = name_len < sizeof(e->name) - 1 ? name_len : sizeof(e->name) - 1;
        memcpy(e->name, &cd[pos + 46], copy_len);
        e->name[copy_len] = '\0';
        e->method = method;
        e->comp_size = comp_size;
        e->uncomp_size = uncomp_size;
        e->crc32 = crc;
        e->lfh_off = lfh_off;
        count++;
        pos = next_pos;
    }

    free(cd);

    talos_zip_t *zip = (talos_zip_t *)calloc(1, sizeof(*zip));
    if (!zip) { free(entries); fclose(fp); return NULL; }
    zip->fp = fp;
    zip->entries = entries;
    zip->entry_count = count;
    return zip;
}

void talos_zip_close(talos_zip_t *zip) {
    if (!zip) return;
    if (zip->fp) fclose(zip->fp);
    free(zip->entries);
    free(zip);
}

size_t talos_zip_entry_count(const talos_zip_t *zip) {
    return zip ? zip->entry_count : 0;
}

const talos_zip_entry_t *talos_zip_entry_at(const talos_zip_t *zip, size_t index) {
    if (!zip || index >= zip->entry_count) return NULL;
    return &zip->entries[index];
}

const talos_zip_entry_t *talos_zip_find(const talos_zip_t *zip, const char *name) {
    if (!zip || !name) return NULL;
    for (size_t i = 0; i < zip->entry_count; i++) {
        if (strcmp(zip->entries[i].name, name) == 0) {
            return &zip->entries[i];
        }
    }
    return NULL;
}

static int seek_to_entry_data(talos_zip_t *zip, const talos_zip_entry_t *entry) {
    uint8_t lfh[30];
    if (fseek(zip->fp, (long)entry->lfh_off, SEEK_SET) != 0) return -1;
    if (fread(lfh, 1, 30, zip->fp) != 30) return -1;
    if (talos_read_le32(lfh) != ZIP_LFH_SIG) return -1;
    uint16_t l_name  = talos_read_le16(&lfh[26]);
    uint16_t l_extra = talos_read_le16(&lfh[28]);
    long data_off = (long)entry->lfh_off + 30L + (long)l_name + (long)l_extra;
    if (fseek(zip->fp, data_off, SEEK_SET) != 0) return -1;
    return 0;
}

int talos_zip_read_entry(talos_zip_t *zip, const talos_zip_entry_t *entry,
                         uint8_t **out_buf, size_t *out_len) {
    if (!zip || !entry || !out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;

    if (seek_to_entry_data(zip, entry) != 0) return -1;

    size_t alloc_sz = entry->uncomp_size > 0 ? entry->uncomp_size : 1u;

    if (entry->method == 0) {
        uint8_t *buf = (uint8_t *)malloc(alloc_sz);
        if (!buf) return -1;
        if (entry->uncomp_size > 0 &&
            fread(buf, 1, entry->uncomp_size, zip->fp) != entry->uncomp_size) {
            free(buf);
            return -1;
        }
        *out_buf = buf;
        *out_len = entry->uncomp_size;
        return 0;
    }

    /* DEFLATE */
    uint8_t *cbuf = (uint8_t *)malloc(entry->comp_size > 0 ? entry->comp_size : 1u);
    uint8_t *ubuf = (uint8_t *)malloc(alloc_sz);
    if (!cbuf || !ubuf) { free(cbuf); free(ubuf); return -1; }

    if (entry->comp_size > 0 &&
        fread(cbuf, 1, entry->comp_size, zip->fp) != entry->comp_size) {
        free(cbuf); free(ubuf); return -1;
    }

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    zs.next_in = cbuf;
    zs.avail_in = entry->comp_size;
    zs.next_out = ubuf;
    zs.avail_out = entry->uncomp_size;

    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        free(cbuf); free(ubuf); return -1;
    }
    int zr = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    free(cbuf);

    if (zr != Z_STREAM_END || zs.total_out != entry->uncomp_size) {
        free(ubuf);
        return -1;
    }

    *out_buf = ubuf;
    *out_len = entry->uncomp_size;
    return 0;
}

int talos_zip_extract_to_file(talos_zip_t *zip, const talos_zip_entry_t *entry,
                              const char *dest_path, int mode) {
    if (!zip || !entry || !dest_path) return -1;

    if (seek_to_entry_data(zip, entry) != 0) return -1;

    /* Extract into <dest>.tmp and rename on full success so a failed or
     * partial extraction never leaves a truncated file at dest_path. */
    size_t dest_len = strlen(dest_path);
    char *tmp_path = (char *)malloc(dest_len + sizeof(".tmp"));
    if (!tmp_path) return -1;
    memcpy(tmp_path, dest_path, dest_len);
    memcpy(tmp_path + dest_len, ".tmp", sizeof(".tmp"));

    FILE *out = fopen(tmp_path, "wb");
    if (!out) {
        free(tmp_path);
        return -1;
    }

    int ok = 0;

    if (entry->method == 0) {
        uint8_t chunk[ZIP_CHUNK_SZ];
        uint32_t remaining = entry->uncomp_size;
        ok = 1;
        while (remaining > 0) {
            size_t to_read = remaining < ZIP_CHUNK_SZ ? remaining : ZIP_CHUNK_SZ;
            if (fread(chunk, 1, to_read, zip->fp) != to_read ||
                fwrite(chunk, 1, to_read, out) != to_read) {
                ok = 0;
                break;
            }
            remaining -= (uint32_t)to_read;
        }
    } else if (entry->comp_size == 0) {
        /* Nothing to inflate: only a zero-length payload counts as success. */
        ok = (entry->uncomp_size == 0);
    } else {
        /* DEFLATE: bounded streaming inflate through fixed-size input/output chunks. */
        uint8_t obuf[ZIP_CHUNK_SZ];
        uint8_t cbuf[ZIP_CHUNK_SZ];
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) == Z_OK) {
            uint32_t remaining = entry->comp_size;
            int zr = Z_OK;
            ok = 1;
            while (zr == Z_OK) {
                if (zs.avail_in == 0 && remaining > 0) {
                    size_t want = remaining < sizeof(cbuf) ? remaining : sizeof(cbuf);
                    size_t got = fread(cbuf, 1, want, zip->fp);
                    if (got != want) {
                        ok = 0;
                        break;
                    }
                    remaining -= (uint32_t)got;
                    zs.next_in = cbuf;
                    zs.avail_in = (uInt)got;
                }
                zs.next_out = obuf;
                zs.avail_out = ZIP_CHUNK_SZ;
                /* Flush only once every compressed byte has been handed to zlib. */
                zr = inflate(&zs, (zs.avail_in > 0 || remaining > 0) ? Z_NO_FLUSH : Z_FINISH);
                if (zr != Z_OK && zr != Z_STREAM_END) {
                    ok = 0;
                    break;
                }
                size_t produced = ZIP_CHUNK_SZ - zs.avail_out;
                if (produced > 0 && fwrite(obuf, 1, produced, out) != produced) {
                    ok = 0;
                    break;
                }
                if (zr == Z_OK && produced == 0 && zs.avail_in == 0 && remaining == 0) {
                    ok = 0;
                    break;
                }
            }
            uLong total_out = zs.total_out;
            inflateEnd(&zs);
            if (ok && (zr != Z_STREAM_END || total_out != entry->uncomp_size)) ok = 0;
        }
    }

    if (fclose(out) != 0) ok = 0;

    if (ok) {
        chmod(tmp_path, (mode_t)mode);
        if (rename(tmp_path, dest_path) == 0) {
            free(tmp_path);
            return 0;
        }
    }

    unlink(tmp_path);
    free(tmp_path);
    return -1;
}
