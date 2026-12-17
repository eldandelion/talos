#include "loader/talos_zip.h"
#include "loader/talos_strutil.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#define ZIP_CD_SIG         0x02014b50u
#define ZIP_LFH_SIG        0x04034b50u
#define ZIP_TAIL_MAX       (65536u + 22u)
#define ZIP_CHUNK_SZ       65536u
/* Upper bound for a single entry's compressed/uncompressed size. Larger
 * declarations are rejected instead of allocated or streamed. */
#define ZIP_MAX_ENTRY_SIZE (512u * 1024u * 1024u)

struct talos_zip {
    FILE              *fp;
    talos_zip_entry_t *entries;
    size_t             entry_count;
    size_t             file_size;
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

    if (cd_size < 46 || (size_t)cd_off > fsize ||
        (size_t)cd_size > fsize - (size_t)cd_off) {
        fprintf(stderr, "[ZIP] Rejecting %s: central directory out of bounds\n", path);
        fclose(fp); return NULL;
    }

    uint8_t *cd = (uint8_t *)malloc(cd_size);
    if (!cd) { fclose(fp); return NULL; }
    if (fseek(fp, (long)cd_off, SEEK_SET) != 0 ||
        fread(cd, 1, cd_size, fp) != cd_size) {
        free(cd); fclose(fp); return NULL;
    }

    /* A central directory record is at least 46 bytes; never allocate more
     * entry slots than the directory could possibly hold. */
    size_t max_entries = cd_size / 46u;
    if (max_entries > total_entries) max_entries = total_entries;
    talos_zip_entry_t *entries = (talos_zip_entry_t *)calloc(
        max_entries > 0 ? max_entries : 1, sizeof(talos_zip_entry_t));
    if (!entries) { free(cd); fclose(fp); return NULL; }

    size_t count = 0;
    size_t pos = 0;
    while (count < max_entries && pos <= cd_size && cd_size - pos >= 46u) {
        if (talos_read_le32(&cd[pos]) != ZIP_CD_SIG) break;
        uint16_t method      = talos_read_le16(&cd[pos + 10]);
        uint32_t crc         = talos_read_le32(&cd[pos + 16]);
        uint32_t comp_size   = talos_read_le32(&cd[pos + 20]);
        uint32_t uncomp_size = talos_read_le32(&cd[pos + 24]);
        uint16_t name_len    = talos_read_le16(&cd[pos + 28]);
        uint16_t extra_len   = talos_read_le16(&cd[pos + 30]);
        uint16_t comment_len = talos_read_le16(&cd[pos + 32]);
        uint32_t lfh_off     = talos_read_le32(&cd[pos + 42]);
        size_t rec_len = 46u + (size_t)name_len + (size_t)extra_len +
                         (size_t)comment_len;
        if (rec_len > cd_size - pos) break;
        size_t next_pos = pos + rec_len;

        if (method != 0 && method != 8) {
            fprintf(stderr, "[ZIP] Warning: unsupported method %u for entry at offset %u, skipping\n",
                    method, lfh_off);
            pos = next_pos;
            continue;
        }

        if (comp_size > ZIP_MAX_ENTRY_SIZE || uncomp_size > ZIP_MAX_ENTRY_SIZE ||
            (method == 0 && comp_size != uncomp_size)) {
            fprintf(stderr, "[ZIP] Warning: rejecting entry at offset %u: invalid sizes (comp=%u uncomp=%u)\n",
                    lfh_off, comp_size, uncomp_size);
            pos = next_pos;
            continue;
        }

        if ((size_t)lfh_off > fsize || fsize - (size_t)lfh_off < 30u ||
            (size_t)comp_size > fsize - (size_t)lfh_off) {
            fprintf(stderr, "[ZIP] Warning: rejecting entry at offset %u: data outside archive\n",
                    lfh_off);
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
    zip->file_size = fsize;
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

/* Validate an entry's declared sizes and locate its payload inside the file. */
static int zip_entry_data_offset(talos_zip_t *zip, const talos_zip_entry_t *entry,
                                 long *out_off) {
    if (entry->method != 0 && entry->method != 8) return -1;
    if (entry->comp_size > ZIP_MAX_ENTRY_SIZE ||
        entry->uncomp_size > ZIP_MAX_ENTRY_SIZE) return -1;
    if (entry->method == 0 && entry->uncomp_size != entry->comp_size) return -1;
    if ((size_t)entry->lfh_off > zip->file_size ||
        zip->file_size - (size_t)entry->lfh_off < 30u) return -1;

    uint8_t lfh[30];
    if (fseek(zip->fp, (long)entry->lfh_off, SEEK_SET) != 0) return -1;
    if (fread(lfh, 1, 30, zip->fp) != 30) return -1;
    if (talos_read_le32(lfh) != ZIP_LFH_SIG) return -1;
    uint16_t l_name  = talos_read_le16(&lfh[26]);
    uint16_t l_extra = talos_read_le16(&lfh[28]);
    size_t data_off = (size_t)entry->lfh_off + 30u + (size_t)l_name + (size_t)l_extra;
    if (data_off > zip->file_size) return -1;
    if ((size_t)entry->comp_size > zip->file_size - data_off) return -1;
    *out_off = (long)data_off;
    return 0;
}

static int seek_to_entry_data(talos_zip_t *zip, const talos_zip_entry_t *entry) {
    long data_off = 0;
    if (zip_entry_data_offset(zip, entry, &data_off) != 0) return -1;
    return fseek(zip->fp, data_off, SEEK_SET) == 0 ? 0 : -1;
}

typedef int (*zip_sink_fn)(void *ctx, const uint8_t *data, size_t len);

/* Stream a DEFLATE payload through fixed-size buffers into sink. Verifies
 * STREAM_END and that total output matches the declared uncompressed size. */
static int zip_inflate_stream(talos_zip_t *zip, const talos_zip_entry_t *entry,
                              zip_sink_fn sink, void *ctx) {
    uint8_t obuf[ZIP_CHUNK_SZ];
    uint8_t cbuf[ZIP_CHUNK_SZ];
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return -1;

    uint32_t remaining = entry->comp_size;
    int zr = Z_OK;
    int ok = 1;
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
        if (produced > 0 && sink(ctx, obuf, produced) != 0) {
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
    if (ok && (zr != Z_STREAM_END || total_out != (uLong)entry->uncomp_size)) ok = 0;
    return ok ? 0 : -1;
}

struct zip_buf_sink {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
    size_t   max;
    uLong    crc;
};

static int zip_buf_sink_append(void *ctx, const uint8_t *data, size_t len) {
    struct zip_buf_sink *s = (struct zip_buf_sink *)ctx;
    if (len > s->max - s->len) return -1;
    size_t need = s->len + len;
    if (need > s->cap) {
        size_t new_cap = s->cap ? s->cap : 4096u;
        while (new_cap < need) new_cap *= 2;
        if (new_cap > s->max) new_cap = s->max;
        uint8_t *nb = (uint8_t *)realloc(s->buf, new_cap);
        if (!nb) return -1;
        s->buf = nb;
        s->cap = new_cap;
    }
    memcpy(s->buf + s->len, data, len);
    s->crc = crc32(s->crc, data, (uInt)len);
    s->len += len;
    return 0;
}

struct zip_file_sink {
    FILE   *out;
    size_t  written;
    size_t  max;
    uLong   crc;
};

static int zip_file_sink_write(void *ctx, const uint8_t *data, size_t len) {
    struct zip_file_sink *s = (struct zip_file_sink *)ctx;
    if (len > s->max - s->written) return -1;
    if (fwrite(data, 1, len, s->out) != len) return -1;
    s->crc = crc32(s->crc, data, (uInt)len);
    s->written += len;
    return 0;
}

int talos_zip_read_entry(talos_zip_t *zip, const talos_zip_entry_t *entry,
                         uint8_t **out_buf, size_t *out_len) {
    if (!zip || !entry || !out_buf || !out_len) return -1;
    *out_buf = NULL;
    *out_len = 0;

    if (seek_to_entry_data(zip, entry) != 0) return -1;

    struct zip_buf_sink sink;
    memset(&sink, 0, sizeof(sink));
    sink.max = entry->uncomp_size;
    sink.crc = crc32(0L, Z_NULL, 0);

    int ok = 1;
    if (entry->method == 0) {
        uint8_t chunk[ZIP_CHUNK_SZ];
        uint32_t remaining = entry->comp_size;
        while (remaining > 0) {
            size_t to_read = remaining < ZIP_CHUNK_SZ ? remaining : ZIP_CHUNK_SZ;
            if (fread(chunk, 1, to_read, zip->fp) != to_read ||
                zip_buf_sink_append(&sink, chunk, to_read) != 0) {
                ok = 0;
                break;
            }
            remaining -= (uint32_t)to_read;
        }
        if (ok && sink.len != entry->uncomp_size) ok = 0;
    } else if (entry->comp_size == 0) {
        /* Nothing to inflate: only a zero-length payload counts as success. */
        ok = (entry->uncomp_size == 0);
    } else if (zip_inflate_stream(zip, entry, zip_buf_sink_append, &sink) != 0 ||
               sink.len != entry->uncomp_size) {
        ok = 0;
    }

    if (ok && (uint32_t)sink.crc != entry->crc32) {
        fprintf(stderr, "[ZIP] CRC mismatch for %s: got %08lx, expected %08lx\n",
                entry->name, (unsigned long)sink.crc, (unsigned long)entry->crc32);
        ok = 0;
    }

    if (!ok) {
        free(sink.buf);
        return -1;
    }
    if (!sink.buf) {
        sink.buf = (uint8_t *)malloc(1);
        if (!sink.buf) return -1;
    }
    *out_buf = sink.buf;
    *out_len = sink.len;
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

    struct zip_file_sink sink;
    memset(&sink, 0, sizeof(sink));
    sink.out = out;
    sink.max = entry->uncomp_size;
    sink.crc = crc32(0L, Z_NULL, 0);

    int ok = 1;
    if (entry->method == 0) {
        uint8_t chunk[ZIP_CHUNK_SZ];
        uint32_t remaining = entry->uncomp_size;
        while (remaining > 0) {
            size_t to_read = remaining < ZIP_CHUNK_SZ ? remaining : ZIP_CHUNK_SZ;
            if (fread(chunk, 1, to_read, zip->fp) != to_read ||
                zip_file_sink_write(&sink, chunk, to_read) != 0) {
                ok = 0;
                break;
            }
            remaining -= (uint32_t)to_read;
        }
    } else if (entry->comp_size == 0) {
        /* Nothing to inflate: only a zero-length payload counts as success. */
        ok = (entry->uncomp_size == 0);
    } else if (zip_inflate_stream(zip, entry, zip_file_sink_write, &sink) != 0) {
        ok = 0;
    }

    if (ok && sink.written != entry->uncomp_size) ok = 0;
    if (ok && (uint32_t)sink.crc != entry->crc32) {
        fprintf(stderr, "[ZIP] CRC mismatch for %s: got %08lx, expected %08lx\n",
                entry->name, (unsigned long)sink.crc, (unsigned long)entry->crc32);
        ok = 0;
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
