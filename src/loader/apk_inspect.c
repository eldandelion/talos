/* 32-bit ARM readdir() fails with EOVERFLOW on 64-bit inodes without this. */
#define _FILE_OFFSET_BITS 64
#define _GNU_SOURCE

#include "loader/apk_inspect.h"
#include "loader/talos_zip.h"
#include "loader/talos_strutil.h"
#include "loader/abi_bionic.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <libgen.h>

/* ------------------------------------------------------------------ */
/* Binary AXML (AndroidManifest.xml) parsing                          */
/* ------------------------------------------------------------------ */

#define RES_STRING_POOL_TYPE        0x0001u
#define RES_XML_TYPE                0x0003u
#define RES_XML_RESOURCE_MAP_TYPE   0x0180u
#define RES_XML_START_ELEMENT_TYPE  0x0102u
#define RES_XML_END_ELEMENT_TYPE    0x0103u

#define POOL_FLAG_UTF8              (1u << 8)

#define AXML_DATA_TYPE_STRING       0x03u
#define AXML_DATA_TYPE_INT_DEC      0x10u
#define AXML_DATA_TYPE_INT_HEX      0x11u
#define AXML_DATA_TYPE_INT_BOOLEAN  0x12u

/* Well-known android: attribute resource IDs */
#define AXML_ATTR_NAME              0x01010003u
#define AXML_ATTR_HAS_CODE          0x0101000cu
#define AXML_ATTR_VALUE             0x01010024u
#define AXML_ATTR_VERSION_CODE      0x0101021bu
#define AXML_ATTR_VERSION_NAME      0x0101021cu

#define AXML_MAX_STRINGS            8192u

typedef struct {
    char  **strings;
    size_t  alloc;
} axml_pool_t;

static void bounded_copy(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) src = "";
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static const char *pool_str(const axml_pool_t *pool, uint32_t idx) {
    if (!pool || idx == 0xFFFFFFFFu || idx >= pool->alloc) return "";
    return pool->strings[idx] ? pool->strings[idx] : "";
}

static void pool_free(axml_pool_t *pool) {
    if (!pool->strings) return;
    for (size_t i = 0; i < pool->alloc; i++) free(pool->strings[i]);
    free(pool->strings);
    pool->strings = NULL;
    pool->alloc = 0;
}

static void utf16le_to_utf8(const uint8_t *p, size_t nchars, char *dst, size_t dst_sz) {
    size_t di = 0;
    if (dst_sz == 0) return;
    for (size_t i = 0; i < nchars && di + 4 < dst_sz; ) {
        uint32_t cp = talos_read_le16(p + i * 2);
        i++;
        if (cp >= 0xD800u && cp <= 0xDBFFu && i < nchars) {
            uint32_t lo = talos_read_le16(p + i * 2);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                i++;
            }
        }
        if (cp < 0x80u) {
            dst[di++] = (char)cp;
        } else if (cp < 0x800u) {
            dst[di++] = (char)(0xC0u | (cp >> 6));
            dst[di++] = (char)(0x80u | (cp & 0x3Fu));
        } else if (cp < 0x10000u) {
            dst[di++] = (char)(0xE0u | (cp >> 12));
            dst[di++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[di++] = (char)(0x80u | (cp & 0x3Fu));
        } else {
            dst[di++] = (char)(0xF0u | (cp >> 18));
            dst[di++] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[di++] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[di++] = (char)(0x80u | (cp & 0x3Fu));
        }
    }
    dst[di] = '\0';
}

/* Parse a RES_STRING_POOL_TYPE chunk into pool. Supports UTF-8 and UTF-16LE. */
static int axml_parse_pool(const uint8_t *chunk, size_t chunk_sz, axml_pool_t *pool) {
    if (chunk_sz < 28) return -1;
    uint16_t header_sz   = talos_read_le16(chunk + 2);
    uint32_t string_cnt  = talos_read_le32(chunk + 8);
    uint32_t flags       = talos_read_le32(chunk + 16);
    uint32_t str_start   = talos_read_le32(chunk + 20);

    if (header_sz < 28 || string_cnt > AXML_MAX_STRINGS) return -1;
    if ((size_t)header_sz + (size_t)string_cnt * 4 > chunk_sz) return -1;
    if (str_start > chunk_sz) return -1;

    pool->strings = (char **)calloc(string_cnt ? string_cnt : 1u, sizeof(char *));
    if (!pool->strings) return -1;
    pool->alloc = string_cnt;

    const int is_utf8 = (flags & POOL_FLAG_UTF8) != 0;
    const uint8_t *base = chunk + str_start;
    const size_t base_sz = chunk_sz - str_start;
    char buf[1024];

    for (uint32_t i = 0; i < string_cnt; i++) {
        uint32_t off = talos_read_le32(chunk + header_sz + (size_t)i * 4);
        if (off >= base_sz) continue;
        const uint8_t *p = base + off;
        const size_t rem = base_sz - off;
        size_t idx = 0;

        if (is_utf8) {
            /* u16-len style: char count (1-2 bytes) then byte count (1-2 bytes) */
            if (p[idx] & 0x80u) idx += 2; else idx += 1;
            if (idx >= rem) continue;
            size_t blen;
            if (p[idx] & 0x80u) {
                if (idx + 2 > rem) continue;
                blen = ((size_t)(p[idx] & 0x7Fu) << 8) | (size_t)p[idx + 1];
                idx += 2;
            } else {
                blen = (size_t)p[idx];
                idx += 1;
            }
            if (idx + blen > rem || blen >= sizeof(buf)) continue;
            memcpy(buf, p + idx, blen);
            buf[blen] = '\0';
        } else {
            if (rem < 4) continue;
            size_t nchars;
            if (talos_read_le16(p) & 0x8000u) {
                nchars = ((size_t)(talos_read_le16(p) & 0x7FFFu) << 16) | (size_t)talos_read_le16(p + 2);
                idx = 4;
            } else {
                nchars = (size_t)talos_read_le16(p);
                idx = 2;
            }
            if (nchars > (rem - idx) / 2) continue;
            utf16le_to_utf8(p + idx, nchars, buf, sizeof(buf));
        }
        pool->strings[i] = talos_strdup(buf);
    }
    return 0;
}

/* Extract a typed attribute value as a string. */
static void attr_value_str(const uint8_t *attr, const axml_pool_t *pool,
                           char *out, size_t out_sz) {
    uint32_t raw = talos_read_le32(attr + 8);
    const uint8_t *tv = attr + 12;
    uint8_t type = tv[3];
    uint32_t data = talos_read_le32(tv + 4);

    if (out_sz == 0) return;
    out[0] = '\0';

    if (raw != 0xFFFFFFFFu) {
        snprintf(out, out_sz, "%s", pool_str(pool, raw));
    } else if (type == AXML_DATA_TYPE_STRING) {
        snprintf(out, out_sz, "%s", pool_str(pool, data));
    } else if (type == AXML_DATA_TYPE_INT_DEC) {
        snprintf(out, out_sz, "%d", (int)data);
    } else if (type == AXML_DATA_TYPE_INT_HEX) {
        snprintf(out, out_sz, "0x%x", data);
    } else if (type == AXML_DATA_TYPE_INT_BOOLEAN) {
        snprintf(out, out_sz, "%s", data != 0 ? "true" : "false");
    }
}

/* Extract a typed attribute value as an integer (with string fallback). */
static int attr_value_int(const uint8_t *attr, const axml_pool_t *pool) {
    uint32_t raw = talos_read_le32(attr + 8);
    const uint8_t *tv = attr + 12;
    uint8_t type = tv[3];
    uint32_t data = talos_read_le32(tv + 4);

    if (raw == 0xFFFFFFFFu &&
        (type == AXML_DATA_TYPE_INT_DEC || type == AXML_DATA_TYPE_INT_HEX ||
         type == AXML_DATA_TYPE_INT_BOOLEAN)) {
        return (int)data;
    }
    char buf[64];
    attr_value_str(attr, pool, buf, sizeof(buf));
    return atoi(buf);
}

static void resolve_activity_name(const char *pkg, const char *raw,
                                  char *out, size_t out_sz) {
    if (out_sz == 0) return;
    if (raw[0] == '\0') {
        out[0] = '\0';
    } else if (raw[0] == '.') {
        out[0] = '\0';
        talos_append_str(out, out_sz, pkg);
        talos_append_str(out, out_sz, raw);
    } else if (!strchr(raw, '.')) {
        out[0] = '\0';
        talos_append_str(out, out_sz, pkg);
        talos_append_str(out, out_sz, ".");
        talos_append_str(out, out_sz, raw);
    } else {
        bounded_copy(out, out_sz, raw);
    }
}

static int axml_parse_manifest(const uint8_t *data, size_t len,
                               apk_manifest_info_t *info) {
    if (len < 8 || talos_read_le16(data) != RES_XML_TYPE) {
        fprintf(stderr, "[APK] AndroidManifest.xml is not a binary AXML chunk\n");
        return -1;
    }

    axml_pool_t pool = { NULL, 0 };
    uint32_t *resmap = NULL;
    size_t resmap_count = 0;

    size_t off = (size_t)talos_read_le16(data + 2); /* XML chunk header size */
    if (off < 8) off = 8;

    /* Element walk state */
    int in_activity = 0;
    int in_intent_filter = 0;
    int pending_main = 0;
    int pending_launcher = 0;
    char pending_activity[256] = "";
    char fallback_activity[256] = "";

    int rc = -1;

    while (off + 8 <= len) {
        uint16_t ctype = talos_read_le16(data + off);
        uint16_t chdr = talos_read_le16(data + off + 2);
        uint32_t csize = talos_read_le32(data + off + 4);
        if (csize < 8 || csize > len - off) break;
        if (chdr < 8 || chdr > csize) break;

        if (ctype == RES_STRING_POOL_TYPE && !pool.strings) {
            if (axml_parse_pool(data + off, csize, &pool) != 0) {
                fprintf(stderr, "[APK] Failed to parse AXML string pool\n");
                goto done;
            }
        } else if (ctype == RES_XML_RESOURCE_MAP_TYPE && !resmap) {
            size_t ids = (csize - chdr) / 4;
            if (ids > 0) {
                resmap = (uint32_t *)malloc(ids * sizeof(uint32_t));
                if (!resmap) goto done;
                for (size_t i = 0; i < ids; i++)
                    resmap[i] = talos_read_le32(data + off + chdr + i * 4);
                resmap_count = ids;
            }
        } else if (ctype == RES_XML_START_ELEMENT_TYPE ||
                   ctype == RES_XML_END_ELEMENT_TYPE) {
            /* ResXMLTree_node: header + lineNumber(u32) + comment(u32), then ext */
            size_t node_hdr = (size_t)chdr; /* typically 16 */
            if (node_hdr > csize) goto next;
            size_t ext_sz = csize - node_hdr;

            if (ctype == RES_XML_END_ELEMENT_TYPE) {
                if (ext_sz < 8) goto next;
                const uint8_t *ext = data + off + node_hdr;
                const char *el = pool_str(&pool, talos_read_le32(ext + 4));
                if (strcmp(el, "activity") == 0 || strcmp(el, "activity-alias") == 0) {
                    if (pending_main && pending_launcher && info->activity_class[0] == '\0')
                        resolve_activity_name(info->package_name, pending_activity,
                                              info->activity_class, sizeof(info->activity_class));
                    in_activity = 0;
                    pending_main = 0;
                    pending_launcher = 0;
                    pending_activity[0] = '\0';
                } else if (strcmp(el, "intent-filter") == 0) {
                    in_intent_filter = 0;
                }
                goto next;
            }

            if (ext_sz < 14) goto next;
            const uint8_t *ext = data + off + node_hdr;
            uint32_t name_idx = talos_read_le32(ext + 4);
            const char *el = pool_str(&pool, name_idx);

            uint16_t attr_start = talos_read_le16(ext + 8);
            uint16_t attr_size  = talos_read_le16(ext + 10);
            uint16_t attr_count = talos_read_le16(ext + 12);
            if (attr_size < 20) goto next;
            if (attr_start > ext_sz ||
                (size_t)attr_count > (ext_sz - attr_start) / attr_size)
                goto next;
            const uint8_t *attrs = ext + attr_start;

            /* Per-attribute helpers as local state */
            char attr_name_buf[256];
            char attr_value_buf[1024];

            if (strcmp(el, "manifest") == 0) {
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    uint32_t ns = talos_read_le32(a);
                    if (ns == 0xFFFFFFFFu &&
                        strcmp(pool_str(&pool, aid_idx), "package") == 0) {
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                        bounded_copy(info->package_name, sizeof(info->package_name),
                                     attr_value_buf);
                    } else if (aid == AXML_ATTR_VERSION_CODE) {
                        info->version_code = attr_value_int(a, &pool);
                    } else if (aid == AXML_ATTR_VERSION_NAME) {
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                        bounded_copy(info->version_name, sizeof(info->version_name),
                                     attr_value_buf);
                    }
                }
            } else if (strcmp(el, "application") == 0) {
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    if (aid == AXML_ATTR_HAS_CODE)
                        info->has_code = attr_value_int(a, &pool) ? 1 : 0;
                }
            } else if (strcmp(el, "activity") == 0 || strcmp(el, "activity-alias") == 0) {
                in_activity = 1;
                pending_main = 0;
                pending_launcher = 0;
                pending_activity[0] = '\0';
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    if (aid == AXML_ATTR_NAME) {
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                        bounded_copy(pending_activity, sizeof(pending_activity),
                                     attr_value_buf);
                        if (fallback_activity[0] == '\0')
                            bounded_copy(fallback_activity, sizeof(fallback_activity),
                                         attr_value_buf);
                    }
                }
            } else if (strcmp(el, "intent-filter") == 0) {
                if (in_activity) in_intent_filter = 1;
            } else if (strcmp(el, "action") == 0 && in_intent_filter) {
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    if (aid == AXML_ATTR_NAME) {
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                        if (strcmp(attr_value_buf, "android.intent.action.MAIN") == 0)
                            pending_main = 1;
                    }
                }
            } else if (strcmp(el, "category") == 0 && in_intent_filter) {
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    if (aid == AXML_ATTR_NAME) {
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                        if (strcmp(attr_value_buf, "android.intent.category.LAUNCHER") == 0)
                            pending_launcher = 1;
                    }
                }
            } else if (strcmp(el, "meta-data") == 0) {
                attr_name_buf[0] = '\0';
                attr_value_buf[0] = '\0';
                for (uint16_t i = 0; i < attr_count; i++) {
                    const uint8_t *a = attrs + (size_t)i * attr_size;
                    uint32_t aid_idx = talos_read_le32(a + 4);
                    uint32_t aid = (aid_idx < resmap_count) ? resmap[aid_idx] : 0;
                    if (aid == AXML_ATTR_NAME)
                        attr_value_str(a, &pool, attr_name_buf, sizeof(attr_name_buf));
                    else if (aid == AXML_ATTR_VALUE)
                        attr_value_str(a, &pool, attr_value_buf, sizeof(attr_value_buf));
                }
                if (strcmp(attr_name_buf, "android.app.lib_name") == 0) {
                    bounded_copy(info->native_lib_name, sizeof(info->native_lib_name),
                                 attr_value_buf);
                }
            }
        }
next:
        off += csize;
    }

    if (info->activity_class[0] == '\0' && fallback_activity[0] != '\0') {
        resolve_activity_name(info->package_name, fallback_activity,
                              info->activity_class, sizeof(info->activity_class));
        fprintf(stderr, "[APK] Warning: no MAIN/LAUNCHER activity, falling back to %s\n",
                info->activity_class);
    }

    rc = (pool.strings != NULL) ? 0 : -1;

done:
    pool_free(&pool);
    free(resmap);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Engine / ABI detection                                             */
/* ------------------------------------------------------------------ */

static int ends_with(const char *s, const char *suffix) {
    size_t ls = strlen(s);
    size_t lf = strlen(suffix);
    return ls >= lf && strcmp(s + ls - lf, suffix) == 0;
}

static int apk_dex_has_cocos2dx(talos_zip_t *zip, const talos_zip_entry_t *e) {
    uint8_t *buf = NULL;
    size_t len = 0;
    if (talos_zip_read_entry(zip, e, &buf, &len) != 0 || !buf) return 0;
    static const char k_marker[] = "Lorg/cocos2dx/lib/";
    const size_t marker_len = sizeof(k_marker) - 1;
    int found = 0;
    if (len >= marker_len) {
        const uint8_t *end = buf + len - marker_len + 1;
        for (const uint8_t *p = buf; p < end; p++) {
            if (p[0] == 'L' && memcmp(p, k_marker, marker_len) == 0) {
                found = 1;
                break;
            }
        }
    }
    free(buf);
    return found;
}

static void apk_detect_engine(talos_zip_t *zip, apk_manifest_info_t *info) {
    int unity_lib = 0;
    int unity_assets = 0;
    int sdl_lib = 0;
    int cocos_lib = 0;
    int cocos_dex = 0;
    int abi_v7a = 0;
    int abi_arm = 0;

    size_t n = talos_zip_entry_count(zip);
    for (size_t i = 0; i < n; i++) {
        const talos_zip_entry_t *e = talos_zip_entry_at(zip, i);
        if (!e) continue;
        const char *name = e->name;

        if (strncmp(name, "lib/", 4) == 0) {
            if (ends_with(name, "libunity.so")) unity_lib = 1;
            if (ends_with(name, "libSDL2.so")) sdl_lib = 1;
            if (strstr(name, "/libcocos2d") != NULL) cocos_lib = 1;
            if (strncmp(name, "lib/armeabi-v7a/", 16) == 0 && ends_with(name, ".so"))
                abi_v7a = 1;
            else if (strncmp(name, "lib/armeabi/", 12) == 0 && ends_with(name, ".so"))
                abi_arm = 1;
        }
        if (strncmp(name, "assets/bin/Data/", 16) == 0) unity_assets = 1;
        if (ends_with(name, ".dex") && strchr(name, '/') == NULL &&
            !cocos_dex && apk_dex_has_cocos2dx(zip, e)) {
            cocos_dex = 1;
        }
        if (strcmp(name, "assets/o") == 0) {
            info->has_embedded_obb = 1;
        } else if (strncmp(name, "assets/", 7) == 0 && ends_with(name, ".obb")) {
            info->has_embedded_obb = 1;
        }
    }

    if (abi_v7a)
        bounded_copy(info->selected_abi, sizeof(info->selected_abi), "armeabi-v7a");
    else if (abi_arm) {
        bounded_copy(info->selected_abi, sizeof(info->selected_abi), "armeabi");
        fprintf(stderr, "[APK] Warning: no armeabi-v7a .so; falling back to armeabi\n");
    } else {
        info->selected_abi[0] = '\0';
    }

    if (info->has_embedded_obb)
        fprintf(stderr, "[APK] Embedded assets/o detected; NDK AAssetManager will serve it from APK\n");

    if (unity_lib || unity_assets) {
        info->engine_kind = APK_ENGINE_UNITY;
    } else if (cocos_lib || cocos_dex) {
        info->engine_kind = APK_ENGINE_COCOS2DX;
    } else if (strstr(info->activity_class, "SDLActivity") || sdl_lib) {
        info->engine_kind = APK_ENGINE_SDL;
    } else if (strstr(info->activity_class, "NativeActivity") ||
               !info->has_code || info->native_lib_name[0] != '\0') {
        info->engine_kind = APK_ENGINE_NATIVE_ACTIVITY;
    } else {
        info->engine_kind = APK_ENGINE_UNKNOWN;
    }
}

static const char *engine_kind_name(apk_engine_kind_t kind) {
    switch (kind) {
    case APK_ENGINE_UNITY:           return "unity";
    case APK_ENGINE_NATIVE_ACTIVITY: return "native-activity";
    case APK_ENGINE_SDL:             return "sdl";
    case APK_ENGINE_COCOS2DX:        return "cocos2dx";
    default:                         return "unknown";
    }
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

int apk_inspect_archive(const char *apk_path, apk_manifest_info_t *out_info) {
    if (!apk_path || !out_info) return -1;
    memset(out_info, 0, sizeof(*out_info));
    out_info->has_code = 1;

    talos_zip_t *zip = talos_zip_open(apk_path);
    if (!zip) {
        fprintf(stderr, "[APK] Failed to open archive: %s\n", apk_path);
        return -1;
    }

    const talos_zip_entry_t *manifest = talos_zip_find(zip, "AndroidManifest.xml");
    if (!manifest) {
        fprintf(stderr, "[APK] AndroidManifest.xml not found in %s\n", apk_path);
        talos_zip_close(zip);
        return -1;
    }

    uint8_t *buf = NULL;
    size_t buf_len = 0;
    if (talos_zip_read_entry(zip, manifest, &buf, &buf_len) != 0) {
        fprintf(stderr, "[APK] Failed to read AndroidManifest.xml from %s\n", apk_path);
        talos_zip_close(zip);
        return -1;
    }

    if (axml_parse_manifest(buf, buf_len, out_info) != 0)
        fprintf(stderr, "[APK] Warning: manifest parse incomplete for %s\n", apk_path);
    free(buf);

    apk_detect_engine(zip, out_info);
    talos_zip_close(zip);

    printf("[APK] package=%s versionCode=%d versionName=%s\n",
           out_info->package_name, out_info->version_code, out_info->version_name);
    printf("[APK] activity=%s lib_name=%s hasCode=%d\n",
           out_info->activity_class, out_info->native_lib_name, out_info->has_code);
    printf("[APK] engine=%s abi=%s embedded_obb=%d\n",
           engine_kind_name(out_info->engine_kind),
           out_info->selected_abi[0] ? out_info->selected_abi : "(none)",
           out_info->has_embedded_obb);
    return 0;
}

static void sanitize_pkg(const char *pkg, char *out, size_t out_sz) {
    if (out_sz == 0) return;
    size_t j = 0;
    for (size_t i = 0; pkg[i] != '\0' && j + 1 < out_sz; i++) {
        char c = pkg[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        out[j++] = ok ? c : '_';
    }
    out[j] = '\0';
    if (j == 0) snprintf(out, out_sz, "unknown");
}

static int has_path_traversal(const char *basename_part) {
    return basename_part[0] == '\0' ||
           strchr(basename_part, '/') != NULL ||
           strstr(basename_part, "..") != NULL;
}

static int cache_stamp_matches(const char *stamp_path, const struct stat *st,
                               const char *abi) {
    FILE *fp = fopen(stamp_path, "r");
    if (!fp) return 0;
    unsigned long long s_size = 0;
    long long s_mtime = 0;
    char s_abi[32] = "";
    int matched = 0;
    if (fscanf(fp, "size=%llu mtime=%lld abi=%31s", &s_size, &s_mtime, s_abi) == 3) {
        matched = ((unsigned long long)st->st_size == s_size &&
                   (long long)st->st_mtime == s_mtime &&
                   strcmp(s_abi, abi) == 0);
    }
    fclose(fp);
    return matched;
}

/* Remove cached libraries and partial-extraction temp files from the cache dir. */
static void cache_purge_artifacts(const char *cache_dir) {
    DIR *d = opendir(cache_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!ends_with(de->d_name, ".so") && !ends_with(de->d_name, ".tmp")) continue;
        char path[1280];
        snprintf(path, sizeof(path), "%s/%s", cache_dir, de->d_name);
        if (unlink(path) != 0)
            fprintf(stderr, "[CACHE] Warning: failed to remove stale file: %s\n", path);
    }
    closedir(d);
}

int apk_extract_libs_cached(const char *apk_path, const char *data_dir,
                            const apk_manifest_info_t *info,
                            char *out_lib_dir, size_t out_lib_dir_sz,
                            char out_libs[][128], size_t max_libs,
                            size_t *out_lib_count) {
    if (!apk_path || !data_dir || !info || !out_lib_dir || out_lib_dir_sz == 0)
        return -1;
    out_lib_dir[0] = '\0';
    if (out_lib_count) *out_lib_count = 0;

    struct stat st;
    if (stat(apk_path, &st) != 0) {
        fprintf(stderr, "[CACHE] Cannot stat APK: %s\n", apk_path);
        return -1;
    }

    char pkg_dir[256];
    sanitize_pkg(info->package_name, pkg_dir, sizeof(pkg_dir));

    char cache_dir[1024];
    snprintf(cache_dir, sizeof(cache_dir), "%s/lib_cache/%s", data_dir, pkg_dir);
    if (abi_ensure_dir_recursive(cache_dir) != 0) {
        fprintf(stderr, "[CACHE] Failed to create cache dir: %s\n", cache_dir);
        return -1;
    }

    char stamp_path[1152];
    snprintf(stamp_path, sizeof(stamp_path), "%s/.talos_cache.stamp", cache_dir);

    const char *abi = info->selected_abi;

    if (cache_stamp_matches(stamp_path, &st, abi)) {
        printf("[CACHE] Hit for %s (size=%lld mtime=%lld abi=%s)\n",
               pkg_dir, (long long)st.st_size, (long long)st.st_mtime, abi);
    } else {
        printf("[CACHE] Miss for %s (size=%lld mtime=%lld abi=%s), extracting\n",
               pkg_dir, (long long)st.st_size, (long long)st.st_mtime, abi);

        /* Invalidate the old stamp and purge stale artifacts up front so a
         * failed or partial extraction never validates or reports old libs. */
        unlink(stamp_path);
        cache_purge_artifacts(cache_dir);

        talos_zip_t *zip = talos_zip_open(apk_path);
        if (!zip) {
            fprintf(stderr, "[CACHE] Failed to open APK: %s\n", apk_path);
            return -1;
        }

        char prefix[64];
        snprintf(prefix, sizeof(prefix), "lib/%s/", abi);
        size_t prefix_len = strlen(prefix);
        size_t extracted = 0;
        size_t failed = 0;

        size_t n = talos_zip_entry_count(zip);
        for (size_t i = 0; i < n; i++) {
            const talos_zip_entry_t *e = talos_zip_entry_at(zip, i);
            if (!e) continue;
            if (strncmp(e->name, prefix, prefix_len) != 0) continue;
            const char *base = e->name + prefix_len;
            if (!ends_with(base, ".so")) continue;
            if (has_path_traversal(base)) {
                fprintf(stderr, "[CACHE] Rejecting suspicious entry: %s\n", e->name);
                continue;
            }
            char dest[1280];
            snprintf(dest, sizeof(dest), "%s/%s", cache_dir, base);
            if (talos_zip_extract_to_file(zip, e, dest, 0755) != 0) {
                fprintf(stderr, "[CACHE] Failed to extract %s\n", e->name);
                failed++;
                continue;
            }
            extracted++;
        }
        talos_zip_close(zip);

        if (failed > 0 || extracted == 0) {
            cache_purge_artifacts(cache_dir);
            if (failed > 0)
                fprintf(stderr, "[CACHE] Extraction failed for %zu libraries; cache cleared\n",
                        failed);
            else
                fprintf(stderr, "[CACHE] Warning: no libraries found under %s\n", prefix);
            return -1;
        }

        printf("[CACHE] Extracted %zu libraries to %s\n", extracted, cache_dir);

        /* Stamp is written LAST so a partial extraction never validates. */
        FILE *fp = fopen(stamp_path, "w");
        if (fp) {
            fprintf(fp, "size=%llu mtime=%lld abi=%s\n",
                    (unsigned long long)st.st_size, (long long)st.st_mtime, abi);
            fclose(fp);
        } else {
            fprintf(stderr, "[CACHE] Failed to write stamp: %s\n", stamp_path);
        }
    }

    bounded_copy(out_lib_dir, out_lib_dir_sz, cache_dir);

    DIR *d = opendir(cache_dir);
    if (!d) {
        fprintf(stderr, "[CACHE] Failed to open cache dir: %s\n", cache_dir);
        return -1;
    }
    size_t count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!ends_with(de->d_name, ".so")) continue;
        if (out_libs && count < max_libs)
            bounded_copy(out_libs[count], 128, de->d_name);
        count++;
    }
    closedir(d);

    if (out_libs && count > max_libs)
        fprintf(stderr, "[CACHE] Warning: %zu libraries exceed max_libs=%zu; truncated\n",
                count, max_libs);
    if (out_lib_count) *out_lib_count = (out_libs && count > max_libs) ? max_libs : count;
    if (count == 0) {
        fprintf(stderr, "[CACHE] No native libraries available in %s\n", cache_dir);
        return -1;
    }
    printf("[CACHE] %zu native libraries ready in %s\n", count, cache_dir);
    return 0;
}

static int dir_find_obb(const char *dir, const char *pkg, int version_code,
                        char *out, size_t out_sz) {
    char cand[1280];

    /* Priority 1: exact main.<versionCode>.<package>.obb */
    char vbuf[16];
    char entry_name[512];
    snprintf(vbuf, sizeof(vbuf), "%d", version_code);
    entry_name[0] = '\0';
    talos_append_str(entry_name, sizeof(entry_name), "main.");
    talos_append_str(entry_name, sizeof(entry_name), vbuf);
    talos_append_str(entry_name, sizeof(entry_name), ".");
    talos_append_str(entry_name, sizeof(entry_name), pkg);
    talos_append_str(entry_name, sizeof(entry_name), ".obb");
    talos_join_path_bounded(cand, sizeof(cand), dir, entry_name);
    if (access(cand, R_OK) == 0) {
        bounded_copy(out, out_sz, cand);
        return 0;
    }

    /* Priorities 2-4 via directory scan */
    char best_pkg[1280] = "";
    char best_main[1280] = "";
    char best_any[1280] = "";
    char suffix[300];
    suffix[0] = '\0';
    talos_append_str(suffix, sizeof(suffix), ".");
    talos_append_str(suffix, sizeof(suffix), pkg);
    talos_append_str(suffix, sizeof(suffix), ".obb");

    DIR *d = opendir(dir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const char *n = de->d_name;
            if (!ends_with(n, ".obb")) continue;
            char full[1536];
            talos_join_path_bounded(full, sizeof(full), dir, n);
            if (access(full, R_OK) != 0) continue;
            int is_main = (strncmp(n, "main.", 5) == 0);
            if (is_main && pkg[0] != '\0' && ends_with(n, suffix) && !best_pkg[0])
                bounded_copy(best_pkg, sizeof(best_pkg), full);
            if (is_main && !best_main[0])
                bounded_copy(best_main, sizeof(best_main), full);
            if (!best_any[0])
                bounded_copy(best_any, sizeof(best_any), full);
        }
        closedir(d);
    }

    const char *pick = best_pkg[0] ? best_pkg : (best_main[0] ? best_main : best_any);
    if (pick[0] != '\0') {
        bounded_copy(out, out_sz, pick);
        return 0;
    }
    return -1;
}

int apk_find_obb(const char *apk_path, const apk_manifest_info_t *info,
                 char *out_obb_path, size_t out_obb_sz) {
    if (!apk_path || !info || !out_obb_path || out_obb_sz == 0) return -1;
    out_obb_path[0] = '\0';

    char path_copy[1024];
    snprintf(path_copy, sizeof(path_copy), "%s", apk_path);
    char *dir = dirname(path_copy);

    if (dir_find_obb(dir, info->package_name, info->version_code,
                     out_obb_path, out_obb_sz) == 0) {
        printf("[APK] Found OBB: %s\n", out_obb_path);
        return 0;
    }

    char obb_dir[1280];
    snprintf(obb_dir, sizeof(obb_dir), "%s/obb/%s", dir, info->package_name);
    if (dir_find_obb(obb_dir, info->package_name, info->version_code,
                     out_obb_path, out_obb_sz) == 0) {
        printf("[APK] Found OBB: %s\n", out_obb_path);
        return 0;
    }

    printf("[APK] No OBB found for %s\n",
           info->package_name[0] ? info->package_name : "(unknown package)");
    return -1;
}
