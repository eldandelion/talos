#include "loader/abi_bionic.h"
#include "loader/apk_inspect.h"
#include "loader/m2_runtime.h"
#include "loader/m5_input.h"
#include "loader/ndk_runtime.h"
#include "loader/so_util.h"
#include "loader/talos_config.h"
#include "loader/talos_input_config.h"
#include "loader/talos_jni_ext.hpp"
#include "loader/talos_jni_runtime.hpp"
#include "loader/talos_runtime_internal.h"
#include "loader/talos_zip.h"
#include "helpers.hpp"

#include "jni.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utime.h>
#include <vector>
#include <zlib.h>

#ifndef R_ARM_ABS32
#define R_ARM_ABS32 2
#endif
#ifndef R_ARM_RELATIVE
#define R_ARM_RELATIVE 23
#endif

/* ------------------------------------------------------------------ */
/* Generic helpers                                                     */
/* ------------------------------------------------------------------ */

static size_t count_substr(const std::string &hay, const std::string &needle) {
    size_t count = 0;
    size_t pos = 0;
    while ((pos = hay.find(needle, pos)) != std::string::npos) {
        count++;
        pos += needle.size();
    }
    return count;
}

/* ------------------------------------------------------------------ */
/* Little-endian binary builders                                       */
/* ------------------------------------------------------------------ */

static void put_u16(std::string &out, uint16_t v) {
    out.push_back((char)(v & 0xFF));
    out.push_back((char)((v >> 8) & 0xFF));
}

static void put_u32(std::string &out, uint32_t v) {
    out.push_back((char)(v & 0xFF));
    out.push_back((char)((v >> 8) & 0xFF));
    out.push_back((char)((v >> 16) & 0xFF));
    out.push_back((char)((v >> 24) & 0xFF));
}

static void set_u16(std::string &s, size_t off, uint16_t v) {
    s[off] = (char)(v & 0xFF);
    s[off + 1] = (char)((v >> 8) & 0xFF);
}

static void set_u32(std::string &s, size_t off, uint32_t v) {
    s[off] = (char)(v & 0xFF);
    s[off + 1] = (char)((v >> 8) & 0xFF);
    s[off + 2] = (char)((v >> 16) & 0xFF);
    s[off + 3] = (char)((v >> 24) & 0xFF);
}

static std::string raw_deflate(const std::string &in) {
    z_stream zs{};
    TEST_CHECK(deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                            Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(in.data()));
    zs.avail_in = static_cast<uInt>(in.size());
    std::string out;
    char buf[4096];
    int zr = Z_OK;
    do {
        zs.next_out = reinterpret_cast<Bytef *>(buf);
        zs.avail_out = sizeof(buf);
        zr = deflate(&zs, Z_FINISH);
        TEST_CHECK(zr == Z_OK || zr == Z_STREAM_END);
        out.append(buf, sizeof(buf) - zs.avail_out);
    } while (zr != Z_STREAM_END);
    deflateEnd(&zs);
    return out;
}

/* Deterministic high-entropy bytes; deflate cannot shrink them meaningfully. */
static std::string make_incompressible(size_t n, uint32_t seed) {
    std::string out;
    out.resize(n);
    uint32_t st = seed;
    for (size_t i = 0; i < out.size(); i++) {
        st = st * 1664525u + 1013904223u;
        out[i] = (char)(st >> 24);
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* ZIP builder                                                         */
/* ------------------------------------------------------------------ */

struct ZipSpec {
    std::string name;
    std::string data;
    bool deflate = false;
    bool no_compressed_bytes = false; /* method 8 with an empty stored stream */
    bool has_raw_payload = false;     /* use raw_payload verbatim as stored stream */
    std::string raw_payload;
};

static ZipSpec zip_store(const std::string &name, const std::string &data) {
    ZipSpec s;
    s.name = name;
    s.data = data;
    s.deflate = false;
    return s;
}

static ZipSpec zip_deflate(const std::string &name, const std::string &data) {
    ZipSpec s;
    s.name = name;
    s.data = data;
    s.deflate = true;
    return s;
}

static ZipSpec zip_deflate_empty_stream(const std::string &name) {
    ZipSpec s;
    s.name = name;
    s.deflate = true;
    s.no_compressed_bytes = true;
    return s;
}

static ZipSpec zip_deflate_corrupt(const std::string &name, const std::string &data) {
    ZipSpec s;
    s.name = name;
    s.data = data;
    s.deflate = true;
    s.has_raw_payload = true;
    s.raw_payload = "not-a-valid-deflate-stream";
    return s;
}

static void write_test_zip(const std::string &path, const std::vector<ZipSpec> &specs) {
    struct BuiltEntry {
        std::string name;
        uint16_t method;
        uint32_t crc;
        uint32_t comp;
        uint32_t uncomp;
        uint32_t lfh_off;
    };

    std::string out;
    std::vector<BuiltEntry> built;
    for (const auto &sp : specs) {
        std::string payload = sp.has_raw_payload
                                  ? sp.raw_payload
                                  : (sp.no_compressed_bytes
                                         ? std::string()
                                         : (sp.deflate ? raw_deflate(sp.data) : sp.data));
        uLong crc = crc32(0L, Z_NULL, 0);
        if (!sp.data.empty()) {
            crc = crc32(crc, reinterpret_cast<const Bytef *>(sp.data.data()),
                        static_cast<uInt>(sp.data.size()));
        }
        BuiltEntry be;
        be.name = sp.name;
        be.method = sp.deflate ? 8 : 0;
        be.crc = (uint32_t)crc;
        be.comp = (uint32_t)payload.size();
        be.uncomp = (uint32_t)sp.data.size();
        be.lfh_off = (uint32_t)out.size();
        built.push_back(be);

        put_u32(out, 0x04034b50u);
        put_u16(out, 20);
        put_u16(out, 0);
        put_u16(out, be.method);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u32(out, be.crc);
        put_u32(out, be.comp);
        put_u32(out, be.uncomp);
        put_u16(out, (uint16_t)sp.name.size());
        put_u16(out, 0);
        out += sp.name;
        out += payload;
    }

    uint32_t cd_off = (uint32_t)out.size();
    for (const auto &be : built) {
        put_u32(out, 0x02014b50u);
        put_u16(out, 20);
        put_u16(out, 20);
        put_u16(out, 0);
        put_u16(out, be.method);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u32(out, be.crc);
        put_u32(out, be.comp);
        put_u32(out, be.uncomp);
        put_u16(out, (uint16_t)be.name.size());
        put_u16(out, 0);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u16(out, 0);
        put_u32(out, 0);
        put_u32(out, be.lfh_off);
        out += be.name;
    }
    uint32_t cd_size = (uint32_t)out.size() - cd_off;

    put_u32(out, 0x06054b50u);
    put_u16(out, 0);
    put_u16(out, 0);
    put_u16(out, (uint16_t)specs.size());
    put_u16(out, (uint16_t)specs.size());
    put_u32(out, cd_size);
    put_u32(out, cd_off);
    put_u16(out, 0);

    write_file(path, out);
}

/* ------------------------------------------------------------------ */
/* Binary AXML manifest builder                                        */
/* ------------------------------------------------------------------ */

static std::vector<uint16_t> utf8_to_utf16_units(const std::string &s) {
    std::vector<uint16_t> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = (uint32_t)((c & 0x1F) << 6) | (uint32_t)(s[i + 1] & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = (uint32_t)((c & 0x0F) << 12) |
                 (uint32_t)((s[i + 1] & 0x3F) << 6) |
                 (uint32_t)(s[i + 2] & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = (uint32_t)((c & 0x07) << 18) |
                 (uint32_t)((s[i + 1] & 0x3F) << 12) |
                 (uint32_t)((s[i + 2] & 0x3F) << 6) |
                 (uint32_t)(s[i + 3] & 0x3F);
            i += 4;
        } else {
            cp = c;
            i += 1;
        }
        if (cp <= 0xFFFF) {
            out.push_back((uint16_t)cp);
        } else {
            cp -= 0x10000;
            out.push_back((uint16_t)(0xD800 + (cp >> 10)));
            out.push_back((uint16_t)(0xDC00 + (cp & 0x3FF)));
        }
    }
    return out;
}

static size_t utf8_char_count(const std::string &s) {
    size_t n = 0;
    for (size_t i = 0; i < s.size(); i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

static void push_len8(std::string &out, size_t n) {
    if (n < 0x80) {
        out.push_back((char)(uint8_t)n);
    } else {
        out.push_back((char)(uint8_t)(0x80 | ((n >> 8) & 0x7F)));
        out.push_back((char)(uint8_t)(n & 0xFF));
    }
}

struct AxmlAttr {
    enum Kind { kStr, kInt, kBool };
    std::string name;
    Kind kind;
    std::string sval;
    uint32_t ival;
};

static AxmlAttr axml_str(const std::string &name, const std::string &val) {
    AxmlAttr a;
    a.name = name;
    a.kind = AxmlAttr::kStr;
    a.sval = val;
    a.ival = 0;
    return a;
}

static AxmlAttr axml_int(const std::string &name, uint32_t val) {
    AxmlAttr a;
    a.name = name;
    a.kind = AxmlAttr::kInt;
    a.sval.clear();
    a.ival = val;
    return a;
}

static AxmlAttr axml_bool(const std::string &name, bool val) {
    AxmlAttr a;
    a.name = name;
    a.kind = AxmlAttr::kBool;
    a.sval.clear();
    a.ival = val ? 1u : 0u;
    return a;
}

class AxmlWriter {
public:
    explicit AxmlWriter(bool utf16) : utf16_(utf16) {
        /* First five strings are resource-mapped (must stay in this order so
         * the resource map indices line up). */
        pool_ = {"versionCode", "versionName", "hasCode", "name", "value"};
        res_ids_ = {0x0101021bu, 0x0101021cu, 0x0101000cu, 0x01010003u, 0x01010024u};
    }

    uint32_t str_idx(const std::string &s) {
        for (size_t i = 0; i < pool_.size(); i++)
            if (pool_[i] == s) return (uint32_t)i;
        pool_.push_back(s);
        return (uint32_t)(pool_.size() - 1);
    }

    void start(const std::string &el, const std::vector<AxmlAttr> &attrs) {
        uint32_t name_idx = str_idx(el);
        size_t total = 36 + attrs.size() * 20;
        put_u16(elems_, 0x0102u);
        put_u16(elems_, 16);
        put_u32(elems_, (uint32_t)total);
        put_u32(elems_, 0);          /* lineNumber */
        put_u32(elems_, 0xFFFFFFFFu); /* comment */
        put_u32(elems_, 0xFFFFFFFFu); /* ns */
        put_u32(elems_, name_idx);
        put_u16(elems_, 20); /* attrStart */
        put_u16(elems_, 20); /* attrSize */
        put_u16(elems_, (uint16_t)attrs.size());
        put_u16(elems_, 0); /* idIndex */
        put_u16(elems_, 0); /* classIndex */
        put_u16(elems_, 0); /* styleIndex */
        for (const auto &a : attrs) {
            uint32_t aidx = str_idx(a.name);
            uint32_t raw = 0xFFFFFFFFu;
            uint8_t type = 0x10;
            uint32_t data = 0;
            if (a.kind == AxmlAttr::kStr) {
                uint32_t vidx = str_idx(a.sval);
                raw = vidx;
                type = 0x03;
                data = vidx;
            } else if (a.kind == AxmlAttr::kInt) {
                type = 0x10;
                data = a.ival;
            } else {
                type = 0x12;
                data = a.ival ? 1u : 0u;
            }
            put_u32(elems_, 0xFFFFFFFFu); /* ns */
            put_u32(elems_, aidx);
            put_u32(elems_, raw);
            put_u16(elems_, 8); /* typedValue.size */
            elems_.push_back(0); /* res0 */
            elems_.push_back((char)type);
            put_u32(elems_, data);
        }
    }

    void end(const std::string &el) {
        uint32_t name_idx = str_idx(el);
        put_u16(elems_, 0x0103u);
        put_u16(elems_, 16);
        put_u32(elems_, 24);
        put_u32(elems_, 0);
        put_u32(elems_, 0xFFFFFFFFu);
        put_u32(elems_, 0xFFFFFFFFu);
        put_u32(elems_, name_idx);
    }

    std::string finalize() const {
        std::string sdata;
        std::vector<uint32_t> offs;
        for (const auto &s : pool_) {
            offs.push_back((uint32_t)sdata.size());
            if (utf16_) {
                std::vector<uint16_t> units = utf8_to_utf16_units(s);
                put_u16(sdata, (uint16_t)units.size());
                for (uint16_t u : units) put_u16(sdata, u);
                put_u16(sdata, 0);
            } else {
                push_len8(sdata, utf8_char_count(s));
                push_len8(sdata, s.size());
                sdata += s;
                sdata.push_back('\0');
            }
            while (sdata.size() % 4 != 0) sdata.push_back('\0');
        }

        std::string pool;
        size_t header_sz = 28;
        size_t strings_start = header_sz + pool_.size() * 4;
        size_t pool_size = strings_start + sdata.size();
        put_u16(pool, 0x0001u);
        put_u16(pool, 28);
        put_u32(pool, (uint32_t)pool_size);
        put_u32(pool, (uint32_t)pool_.size());
        put_u32(pool, 0);
        put_u32(pool, utf16_ ? 0u : 0x100u);
        put_u32(pool, (uint32_t)strings_start);
        put_u32(pool, 0);
        for (uint32_t o : offs) put_u32(pool, o);
        pool += sdata;

        std::string resmap;
        put_u16(resmap, 0x0180u);
        put_u16(resmap, 8);
        put_u32(resmap, (uint32_t)(8 + res_ids_.size() * 4));
        for (uint32_t id : res_ids_) put_u32(resmap, id);

        std::string out;
        size_t total = 8 + pool.size() + resmap.size() + elems_.size();
        put_u16(out, 0x0003u);
        put_u16(out, 8);
        put_u32(out, (uint32_t)total);
        out += pool;
        out += resmap;
        out += elems_;
        return out;
    }

private:
    bool utf16_;
    std::vector<std::string> pool_;
    std::vector<uint32_t> res_ids_;
    std::string elems_;
};

struct ManifestSpec {
    std::string package = "com.test.game";
    uint32_t version_code = 1;
    std::string version_name = "1.0";
    bool has_code = true;
    std::string activity_name = ".MainActivity";
    bool with_launcher_filter = true;
    bool with_native_lib_meta = false;
    std::string native_lib_name;
    bool utf16 = false;
};

static std::string build_axml_manifest(const ManifestSpec &spec) {
    AxmlWriter w(spec.utf16);
    w.start("manifest", {axml_int("versionCode", spec.version_code),
                         axml_str("versionName", spec.version_name),
                         axml_str("package", spec.package)});
    w.start("application", {axml_bool("hasCode", spec.has_code)});
    if (spec.with_native_lib_meta) {
        w.start("meta-data", {axml_str("name", "android.app.lib_name"),
                              axml_str("value", spec.native_lib_name)});
        w.end("meta-data");
    }
    w.start("activity", {axml_str("name", spec.activity_name)});
    if (spec.with_launcher_filter) {
        w.start("intent-filter", {});
        w.start("action", {axml_str("name", "android.intent.action.MAIN")});
        w.end("action");
        w.start("category", {axml_str("name", "android.intent.category.LAUNCHER")});
        w.end("category");
        w.end("intent-filter");
    }
    w.end("activity");
    w.end("application");
    w.end("manifest");
    return w.finalize();
}

static uint16_t get_u16(const std::string &s, size_t off) {
    return (uint16_t)((uint8_t)s[off] | ((uint16_t)(uint8_t)s[off + 1] << 8));
}

static uint32_t get_u32(const std::string &s, size_t off) {
    return (uint32_t)(uint8_t)s[off] |
           ((uint32_t)(uint8_t)s[off + 1] << 8) |
           ((uint32_t)(uint8_t)s[off + 2] << 16) |
           ((uint32_t)(uint8_t)s[off + 3] << 24);
}

static size_t find_zip_eocd(const std::string &blob) {
    if (blob.size() < 22) return std::string::npos;
    for (size_t i = blob.size() - 22 + 1; i-- > 0;) {
        if ((uint8_t)blob[i] == 0x50 && (uint8_t)blob[i + 1] == 0x4b &&
            (uint8_t)blob[i + 2] == 0x05 && (uint8_t)blob[i + 3] == 0x06)
            return i;
    }
    return std::string::npos;
}

static size_t find_zip_cd_record(const std::string &blob, const std::string &name) {
    size_t eocd = find_zip_eocd(blob);
    if (eocd == std::string::npos) return std::string::npos;
    uint32_t cd_off = get_u32(blob, eocd + 16);
    uint32_t cd_size = get_u32(blob, eocd + 12);
    size_t pos = cd_off;
    size_t end = (size_t)cd_off + (size_t)cd_size;
    if (end > blob.size()) return std::string::npos;
    while (pos + 46 <= end) {
        if (get_u32(blob, pos) != 0x02014b50u) break;
        uint16_t nlen = get_u16(blob, pos + 28);
        uint16_t elen = get_u16(blob, pos + 30);
        uint16_t clen = get_u16(blob, pos + 32);
        if (pos + 46 + nlen <= end && blob.compare(pos + 46, nlen, name) == 0)
            return pos;
        pos += 46 + (size_t)nlen + elen + clen;
    }
    return std::string::npos;
}

static void zip_patch_entry_sizes(std::string &blob, const std::string &name,
                                  uint32_t comp, uint32_t uncomp) {
    size_t cd = find_zip_cd_record(blob, name);
    TEST_CHECK(cd != std::string::npos);
    uint32_t lfh = get_u32(blob, cd + 42);
    TEST_CHECK((size_t)lfh + 30 <= blob.size());
    set_u32(blob, cd + 20, comp);
    set_u32(blob, cd + 24, uncomp);
    set_u32(blob, lfh + 18, comp);
    set_u32(blob, lfh + 22, uncomp);
}

static void zip_patch_entry_crc(std::string &blob, const std::string &name, uint32_t crc) {
    size_t cd = find_zip_cd_record(blob, name);
    TEST_CHECK(cd != std::string::npos);
    uint32_t lfh = get_u32(blob, cd + 42);
    TEST_CHECK((size_t)lfh + 30 <= blob.size());
    set_u32(blob, cd + 16, crc);
    set_u32(blob, lfh + 14, crc);
}

/* Offset of the nth AXML chunk of the given type (walks valid chunk headers). */
static size_t axml_nth_chunk(const std::string &m, uint16_t ctype, int nth) {
    size_t off = 8;
    while (off + 8 <= m.size()) {
        uint16_t t = get_u16(m, off);
        uint32_t sz = get_u32(m, off + 4);
        if (t == ctype && nth-- == 0) return off;
        if (sz < 8) break;
        off += sz;
    }
    TEST_CHECK(false);
    return 0;
}

/* String-pool index whose string data starts at str_pos within the manifest. */
static size_t axml_pool_find_index(const std::string &m, size_t str_pos) {
    size_t pool = axml_nth_chunk(m, 0x0001u, 0);
    uint16_t hdr_sz = get_u16(m, pool + 2);
    uint32_t cnt = get_u32(m, pool + 8);
    uint32_t str_start = get_u32(m, pool + 20);
    for (uint32_t i = 0; i < cnt; i++) {
        size_t entry = pool + str_start + get_u32(m, pool + (size_t)hdr_sz + (size_t)i * 4);
        size_t data = entry + (((uint8_t)m[entry] & 0x80u) ? 2 : 1);
        data += (((uint8_t)m[data] & 0x80u) ? 2 : 1);
        if (data == str_pos) return i;
    }
    TEST_CHECK(false);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Synthetic ELF32 ARM shared object builder (DT_NEEDED only)          */
/* ------------------------------------------------------------------ */

static std::string build_elf32(const std::vector<std::string> &needed) {
    uint32_t dyn_off = 52 + 2 * 32;
    std::string strtab;
    strtab.push_back('\0');
    std::vector<uint32_t> noffs;
    for (const auto &n : needed) {
        noffs.push_back((uint32_t)strtab.size());
        strtab += n;
        strtab.push_back('\0');
    }
    uint32_t dyn_count = (uint32_t)needed.size() + 3;
    uint32_t dyn_size = dyn_count * 8;
    uint32_t strtab_off = dyn_off + dyn_size;
    uint32_t total = strtab_off + (uint32_t)strtab.size();

    std::string out(total, '\0');
    out[0] = '\x7f';
    out[1] = 'E';
    out[2] = 'L';
    out[3] = 'F';
    out[4] = 1; /* ELFCLASS32 */
    out[5] = 1; /* ELFDATA2LSB */
    out[6] = 1; /* EV_CURRENT */
    set_u16(out, 16, 3);  /* ET_DYN */
    set_u16(out, 18, 40); /* EM_ARM */
    set_u32(out, 20, 1);  /* e_version */
    set_u32(out, 24, 0);  /* e_entry */
    set_u32(out, 28, 52); /* e_phoff */
    set_u32(out, 32, 0);  /* e_shoff */
    set_u32(out, 36, 0);  /* e_flags */
    set_u16(out, 40, 52); /* e_ehsize */
    set_u16(out, 42, 32); /* e_phentsize */
    set_u16(out, 44, 2);  /* e_phnum */

    set_u32(out, 52, 1);  /* PT_LOAD */
    set_u32(out, 56, 0);
    set_u32(out, 60, 0);
    set_u32(out, 64, 0);
    set_u32(out, 68, total);
    set_u32(out, 72, total);
    set_u32(out, 76, 7);
    set_u32(out, 80, 0x1000);

    set_u32(out, 84, 2); /* PT_DYNAMIC */
    set_u32(out, 88, dyn_off);
    set_u32(out, 92, dyn_off);
    set_u32(out, 96, dyn_off);
    set_u32(out, 100, dyn_size);
    set_u32(out, 104, dyn_size);
    set_u32(out, 108, 6);
    set_u32(out, 112, 4);

    size_t pos = dyn_off;
    for (size_t i = 0; i < needed.size(); i++) {
        set_u32(out, pos, 1); /* DT_NEEDED */
        set_u32(out, pos + 4, noffs[i]);
        pos += 8;
    }
    set_u32(out, pos, 5); /* DT_STRTAB */
    set_u32(out, pos + 4, strtab_off);
    pos += 8;
    set_u32(out, pos, 10); /* DT_STRSZ */
    set_u32(out, pos + 4, (uint32_t)strtab.size());
    pos += 8;
    set_u32(out, pos, 0); /* DT_NULL */
    set_u32(out, pos + 4, 0);

    std::memcpy(&out[strtab_off], strtab.data(), strtab.size());
    return out;
}

/* ------------------------------------------------------------------ */
/* Synthetic ELF32 ARM module builder with dynamic tables              */
/* ------------------------------------------------------------------ */

static const uint32_t kSyntheticDynOff = 52 + 2 * 32;

class SyntheticElf32 {
public:
    SyntheticElf32() : buf_(0x200, '\0') {}

    uint32_t alloc_bytes(const std::string &data) {
        while (buf_.size() % 4 != 0) buf_.push_back('\0');
        uint32_t off = (uint32_t)buf_.size();
        buf_ += data;
        return off;
    }

    uint32_t alloc(size_t n) { return alloc_bytes(std::string(n, '\0')); }

    uint32_t alloc_u32(uint32_t v) {
        std::string s;
        put_u32(s, v);
        return alloc_bytes(s);
    }

    void patch_u32(uint32_t off, uint32_t v) { set_u32(buf_, off, v); }

    void dyn(uint32_t tag, uint32_t val) {
        if (tag != DT_NULL && !dyns_.empty() && dyns_.back().first == DT_NULL) {
            dyns_.insert(dyns_.end() - 1, {tag, val});
        } else {
            dyns_.emplace_back(tag, val);
        }
    }

    void set_dyn(uint32_t tag, uint32_t val) {
        for (auto &d : dyns_) {
            if (d.first == tag) {
                d.second = val;
                return;
            }
        }
        dyn(tag, val);
    }

    void remove_dyn(uint32_t tag) {
        for (auto it = dyns_.begin(); it != dyns_.end(); ++it) {
            if (it->first == tag) {
                dyns_.erase(it);
                return;
            }
        }
    }

    std::string finalize() const {
        TEST_CHECK(dyns_.size() * 8 <= 0x200 - kSyntheticDynOff);
        std::string out = buf_;
        uint32_t total = (uint32_t)out.size();
        uint32_t dyn_size = (uint32_t)dyns_.size() * 8;

        out[0] = '\x7f';
        out[1] = 'E';
        out[2] = 'L';
        out[3] = 'F';
        out[4] = 1; /* ELFCLASS32 */
        out[5] = 1; /* ELFDATA2LSB */
        out[6] = 1; /* EV_CURRENT */
        set_u16(out, 16, 3);  /* ET_DYN */
        set_u16(out, 18, 40); /* EM_ARM */
        set_u32(out, 20, 1);  /* e_version */
        set_u32(out, 28, 52); /* e_phoff */
        set_u16(out, 40, 52); /* e_ehsize */
        set_u16(out, 42, 32); /* e_phentsize */
        set_u16(out, 44, 2);  /* e_phnum */

        set_u32(out, 52, 1);      /* PT_LOAD */
        set_u32(out, 60, 0);      /* p_vaddr */
        set_u32(out, 68, total);  /* p_filesz */
        set_u32(out, 72, total);  /* p_memsz */
        set_u32(out, 76, 7);      /* p_flags: RWX */
        set_u32(out, 80, 0x1000); /* p_align */

        set_u32(out, 84, 2); /* PT_DYNAMIC */
        set_u32(out, 88, kSyntheticDynOff);
        set_u32(out, 92, kSyntheticDynOff);
        set_u32(out, 96, kSyntheticDynOff);
        set_u32(out, 100, dyn_size);
        set_u32(out, 104, dyn_size);
        set_u32(out, 108, 6);
        set_u32(out, 112, 4);

        size_t pos = kSyntheticDynOff;
        for (const auto &d : dyns_) {
            set_u32(out, pos, d.first);
            set_u32(out, pos + 4, d.second);
            pos += 8;
        }
        return out;
    }

private:
    std::string buf_;
    std::vector<std::pair<uint32_t, uint32_t>> dyns_;
};

struct ValidSo {
    SyntheticElf32 elf;
    uint32_t strtab = 0, strtab_size = 0;
    uint32_t dynsym = 0, hash = 0;
    uint32_t rel = 0;
    uint32_t rel_a_target = 0, rel_b_target = 0;
    uint32_t init_arr = 0, fini_arr = 0;
};

static ValidSo make_valid_so(uint32_t init_fn, uint32_t fini_fn) {
    ValidSo s;

    std::string strtab;
    strtab.push_back('\0');
    uint32_t export_name = (uint32_t)strtab.size();
    strtab += "my_export";
    strtab.push_back('\0');
    uint32_t needed_name = (uint32_t)strtab.size();
    strtab += "libdep.so";
    strtab.push_back('\0');
    s.strtab_size = (uint32_t)strtab.size();
    s.strtab = s.elf.alloc_bytes(strtab);

    std::string syms(16, '\0');  /* symbol 0: null entry */
    put_u32(syms, export_name);  /* st_name */
    put_u32(syms, 0x100);        /* st_value */
    put_u32(syms, 0);            /* st_size */
    syms.push_back((char)0x12);  /* STB_GLOBAL | STT_FUNC */
    syms.push_back(0);           /* st_other */
    put_u16(syms, 1);            /* st_shndx = 1 (defined) */
    s.dynsym = s.elf.alloc_bytes(syms);

    std::string hash;
    put_u32(hash, 1); /* nbucket */
    put_u32(hash, 2); /* nchain == number of .dynsym entries */
    s.hash = s.elf.alloc_bytes(hash);

    s.rel_a_target = s.elf.alloc_u32(0x40); /* relative relocation addend */
    s.rel_b_target = s.elf.alloc_u32(0);    /* ABS32 relocation target */
    std::string rels;
    put_u32(rels, s.rel_a_target);
    put_u32(rels, (0u << 8) | R_ARM_RELATIVE);
    put_u32(rels, s.rel_b_target);
    put_u32(rels, (1u << 8) | R_ARM_ABS32);
    s.rel = s.elf.alloc_bytes(rels);

    s.init_arr = s.elf.alloc_u32(init_fn);
    s.fini_arr = s.elf.alloc_u32(fini_fn);

    s.elf.dyn(DT_NEEDED, needed_name);
    s.elf.dyn(DT_STRTAB, s.strtab);
    s.elf.dyn(DT_STRSZ, s.strtab_size);
    s.elf.dyn(DT_SYMTAB, s.dynsym);
    s.elf.dyn(DT_HASH, s.hash);
    s.elf.dyn(DT_REL, s.rel);
    s.elf.dyn(DT_RELSZ, (uint32_t)rels.size());
    s.elf.dyn(DT_INIT_ARRAY, s.init_arr);
    s.elf.dyn(DT_INIT_ARRAYSZ, 4);
    s.elf.dyn(DT_FINI_ARRAY, s.fini_arr);
    s.elf.dyn(DT_FINI_ARRAYSZ, 4);
    s.elf.dyn(DT_NULL, 0);
    return s;
}

/* ------------------------------------------------------------------ */
/* Test 1: ZIP reader + NDK asset manager serving from APK             */
/* ------------------------------------------------------------------ */

static void test_talos_zip_and_ndk_asset(void) {
    typedef void *(*asset_open_fn)(void *, const char *, int);
    typedef int (*asset_read_fn)(void *, void *, size_t);
    typedef long (*asset_seek_fn)(void *, long, int);
    typedef long (*asset_len_fn)(void *);
    typedef void (*asset_close_fn)(void *);

    std::string tmp = make_temp_dir("talos_zip_test");
    std::string zip_path = tmp + "/test.zip";

    std::string payload;
    for (int i = 0; i < 300; i++)
        payload += "TalosDeflatePayload-0123456789-ABCDEFGHIJKLMNOPQRSTUVWXYZ\n";
    payload.push_back('\0');
    payload.push_back('\xFF');
    payload += "tail";

    /* Incompressible payloads: one spanning several 64 KiB streaming chunks
     * and one whose uncompressed size is an exact chunk multiple. */
    std::string large_payload = make_incompressible(200000, 0x12345678u);
    std::string edge_payload = make_incompressible(65536u * 3u, 0xC0FFEE11u);

    std::vector<ZipSpec> specs;
    specs.push_back(zip_store("assets/stored.txt", "hello store"));
    specs.push_back(zip_deflate("assets/deflated.bin", payload));
    specs.push_back(zip_store("assets/empty.bin", ""));
    specs.push_back(zip_deflate("assets/large_deflated.bin", large_payload));
    specs.push_back(zip_deflate("assets/edge_deflated.bin", edge_payload));
    specs.push_back(zip_deflate_empty_stream("assets/empty_deflate.bin"));
    write_test_zip(zip_path, specs);

    talos_zip_t *zip = talos_zip_open(zip_path.c_str());
    TEST_CHECK(zip != nullptr);
    TEST_CHECK(talos_zip_entry_count(zip) == 6);

    const talos_zip_entry_t *e_stored = talos_zip_find(zip, "assets/stored.txt");
    TEST_CHECK(e_stored != nullptr);
    TEST_CHECK(e_stored->method == 0);
    TEST_CHECK(e_stored->uncomp_size == 11);
    TEST_CHECK(e_stored->comp_size == 11);
    uint8_t *buf = nullptr;
    size_t len = 0;
    TEST_CHECK(talos_zip_read_entry(zip, e_stored, &buf, &len) == 0);
    TEST_CHECK(len == 11 && buf != nullptr);
    TEST_CHECK(std::memcmp(buf, "hello store", 11) == 0);
    free(buf);

    const talos_zip_entry_t *e_deflated = talos_zip_find(zip, "assets/deflated.bin");
    TEST_CHECK(e_deflated != nullptr);
    TEST_CHECK(e_deflated->method == 8);
    TEST_CHECK(e_deflated->uncomp_size == payload.size());
    TEST_CHECK(e_deflated->comp_size < payload.size());
    buf = nullptr;
    len = 0;
    TEST_CHECK(talos_zip_read_entry(zip, e_deflated, &buf, &len) == 0);
    TEST_CHECK(len == payload.size());
    TEST_CHECK(std::memcmp(buf, payload.data(), payload.size()) == 0);
    free(buf);

    const talos_zip_entry_t *e_empty = talos_zip_find(zip, "assets/empty.bin");
    TEST_CHECK(e_empty != nullptr);
    TEST_CHECK(e_empty->uncomp_size == 0);
    buf = nullptr;
    len = 123;
    TEST_CHECK(talos_zip_read_entry(zip, e_empty, &buf, &len) == 0);
    TEST_CHECK(len == 0 && buf != nullptr);
    free(buf);
    TEST_CHECK(talos_zip_find(zip, "assets/missing.txt") == nullptr);

    const talos_zip_entry_t *e_large = talos_zip_find(zip, "assets/large_deflated.bin");
    TEST_CHECK(e_large != nullptr);
    TEST_CHECK(e_large->method == 8);
    TEST_CHECK(e_large->uncomp_size == large_payload.size());
    TEST_CHECK(e_large->uncomp_size > 65536u);
    TEST_CHECK(e_large->comp_size > 65536u);
    buf = nullptr;
    len = 0;
    TEST_CHECK(talos_zip_read_entry(zip, e_large, &buf, &len) == 0);
    TEST_CHECK(len == large_payload.size());
    TEST_CHECK(buf != nullptr && std::memcmp(buf, large_payload.data(), large_payload.size()) == 0);
    free(buf);

    const talos_zip_entry_t *e_edge = talos_zip_find(zip, "assets/edge_deflated.bin");
    TEST_CHECK(e_edge != nullptr);
    TEST_CHECK(e_edge->method == 8);
    TEST_CHECK(e_edge->uncomp_size == edge_payload.size());
    TEST_CHECK(e_edge->uncomp_size % 65536u == 0u);
    TEST_CHECK(e_edge->comp_size > 65536u);

    const talos_zip_entry_t *e_edef = talos_zip_find(zip, "assets/empty_deflate.bin");
    TEST_CHECK(e_edef != nullptr);
    TEST_CHECK(e_edef->method == 8);
    TEST_CHECK(e_edef->comp_size == 0);
    TEST_CHECK(e_edef->uncomp_size == 0);

    std::string out_stored = tmp + "/out_stored.txt";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_stored, out_stored.c_str(), 0755) == 0);
    TEST_CHECK(read_file(out_stored) == "hello store");
    struct stat st{};
    TEST_CHECK(stat(out_stored.c_str(), &st) == 0);
    TEST_CHECK((st.st_mode & 0777) == 0755);

    std::string out_deflated = tmp + "/out_deflated.bin";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_deflated, out_deflated.c_str(), 0640) == 0);
    TEST_CHECK(read_file(out_deflated) == payload);
    TEST_CHECK(stat(out_deflated.c_str(), &st) == 0);
    TEST_CHECK((st.st_mode & 0777) == 0640);

    std::string out_empty = tmp + "/out_empty.bin";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_empty, out_empty.c_str(), 0644) == 0);
    TEST_CHECK(stat(out_empty.c_str(), &st) == 0);
    TEST_CHECK(st.st_size == 0);

    std::string out_large = tmp + "/out_large.bin";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_large, out_large.c_str(), 0600) == 0);
    TEST_CHECK(stat(out_large.c_str(), &st) == 0);
    TEST_CHECK(st.st_size == (off_t)large_payload.size());
    TEST_CHECK((st.st_mode & 0777) == 0600);
    TEST_CHECK(read_file(out_large) == large_payload);

    /* Exact chunk multiple exercises the final Z_FINISH drain. */
    std::string out_edge = tmp + "/out_edge.bin";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_edge, out_edge.c_str(), 0600) == 0);
    TEST_CHECK(stat(out_edge.c_str(), &st) == 0);
    TEST_CHECK(st.st_size == (off_t)edge_payload.size());
    TEST_CHECK(read_file(out_edge) == edge_payload);

    std::string out_edef = tmp + "/out_empty_deflate.bin";
    TEST_CHECK(talos_zip_extract_to_file(zip, e_edef, out_edef.c_str(), 0604) == 0);
    TEST_CHECK(stat(out_edef.c_str(), &st) == 0);
    TEST_CHECK(st.st_size == 0);
    TEST_CHECK((st.st_mode & 0777) == 0604);
    talos_zip_close(zip);

    /* NDK AAssetManager fallback to APK ZIP entries. */
    uintptr_t p_open = talos_lookup_dynlib("AAssetManager_open");
    uintptr_t p_read = talos_lookup_dynlib("AAsset_read");
    uintptr_t p_seek = talos_lookup_dynlib("AAsset_seek");
    uintptr_t p_len = talos_lookup_dynlib("AAsset_getLength");
    uintptr_t p_close = talos_lookup_dynlib("AAsset_close");
    TEST_CHECK(p_open != 0 && p_read != 0 && p_seek != 0 && p_len != 0 && p_close != 0);
    auto f_open = (asset_open_fn)p_open;
    auto f_read = (asset_read_fn)p_read;
    auto f_seek = (asset_seek_fn)p_seek;
    auto f_len = (asset_len_fn)p_len;
    auto f_close = (asset_close_fn)p_close;

    ndk_asset_manager_set_sources("", zip_path.c_str());
    void *mgr = ndk_asset_manager_get_default();
    TEST_CHECK(mgr != nullptr);

    void *a1 = f_open(mgr, "stored.txt", 3);
    TEST_CHECK(a1 != nullptr);
    TEST_CHECK(f_len(a1) == 11);
    char rbuf[128]{};
    TEST_CHECK(f_read(a1, rbuf, sizeof(rbuf)) == 11);
    TEST_CHECK(std::memcmp(rbuf, "hello store", 11) == 0);
    TEST_CHECK(f_read(a1, rbuf, 1) == 0);
    TEST_CHECK(f_seek(a1, 6, SEEK_SET) == 6);
    std::memset(rbuf, 0, sizeof(rbuf));
    TEST_CHECK(f_read(a1, rbuf, 5) == 5);
    TEST_CHECK(std::memcmp(rbuf, "store", 5) == 0);
    f_close(a1);

    void *a2 = f_open(mgr, "deflated.bin", 3);
    TEST_CHECK(a2 != nullptr);
    TEST_CHECK(f_len(a2) == (long)payload.size());
    std::vector<char> vbuf(payload.size());
    TEST_CHECK(f_read(a2, vbuf.data(), vbuf.size()) == (int)payload.size());
    TEST_CHECK(std::memcmp(vbuf.data(), payload.data(), payload.size()) == 0);
    f_close(a2);

    void *a3 = f_open(mgr, "empty.bin", 3);
    TEST_CHECK(a3 != nullptr);
    TEST_CHECK(f_len(a3) == 0);
    TEST_CHECK(f_read(a3, rbuf, 1) == 0);
    f_close(a3);

    TEST_CHECK(f_open(mgr, "nonexistent.bin", 3) == nullptr);
    ndk_asset_manager_set_sources("", "");

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_talos_zip_and_ndk_asset\n");
}

/* ------------------------------------------------------------------ */
/* Test 1b: malformed ZIP bounds, lying sizes, and CRC verification    */
/* ------------------------------------------------------------------ */

static void test_zip_bounds_and_crc(void) {
    std::string tmp = make_temp_dir("talos_zip_bounds_test");

    /* (a) Wrapped EOCD central-directory bounds: cd_off + cd_size wraps to a
     * small value on 32-bit size_t; open must reject it outright. */
    {
        std::string path = tmp + "/eocd_wrap.zip";
        write_test_zip(path, {zip_store("a.txt", "hello")});
        std::string blob = read_file(path);
        size_t eocd = find_zip_eocd(blob);
        TEST_CHECK(eocd != std::string::npos);
        set_u32(blob, eocd + 12, 0x40u);        /* cd_size */
        set_u32(blob, eocd + 16, 0xFFFFFFC0u);  /* cd_off: sum wraps to 0 */
        write_file(path, blob);
        std::string err = capture_stderr([&]() {
            TEST_CHECK(talos_zip_open(path.c_str()) == nullptr);
        });
        TEST_CHECK(err.find("[ZIP]") != std::string::npos);
    }

    /* (b) Lying/oversized entries are rejected at open without allocating the
     * declared size; valid entries in the same archive still work. */
    {
        std::string path = tmp + "/lying_sizes.zip";
        write_test_zip(path, {
            zip_store("good.bin", "good-bytes"),
            zip_store("store_cap.bin", "store-cap"),
            zip_deflate("deflate_comp.bin", "deflate-comp"),
            zip_store("store_short.bin", "hello store"),
        });
        std::string blob = read_file(path);
        /* Stored entry declaring a ~4 GiB payload in both sizes. */
        zip_patch_entry_sizes(blob, "store_cap.bin", 0xFFFFFFF0u, 0xFFFFFFF0u);
        /* Deflate entry whose compressed size runs past end of archive. */
        zip_patch_entry_sizes(blob, "deflate_comp.bin", 0x00100000u, 12u);
        /* Stored entry whose uncompressed size disagrees with compressed size. */
        zip_patch_entry_sizes(blob, "store_short.bin", 11u, 5u);
        write_file(path, blob);

        talos_zip_t *zip = nullptr;
        std::string err = capture_stderr([&]() {
            zip = talos_zip_open(path.c_str());
            TEST_CHECK(zip != nullptr);
        });
        TEST_CHECK(err.find("[ZIP]") != std::string::npos);
        TEST_CHECK(talos_zip_find(zip, "store_cap.bin") == nullptr);
        TEST_CHECK(talos_zip_find(zip, "deflate_comp.bin") == nullptr);
        TEST_CHECK(talos_zip_find(zip, "store_short.bin") == nullptr);
        TEST_CHECK(talos_zip_entry_count(zip) == 1);
        const talos_zip_entry_t *good = talos_zip_find(zip, "good.bin");
        TEST_CHECK(good != nullptr);
        uint8_t *buf = nullptr;
        size_t len = 0;
        TEST_CHECK(talos_zip_read_entry(zip, good, &buf, &len) == 0);
        TEST_CHECK(len == 10 && buf != nullptr);
        TEST_CHECK(std::memcmp(buf, "good-bytes", 10) == 0);
        free(buf);
        talos_zip_close(zip);
    }

    /* (c) A deflate entry claiming a large (under-cap) uncompressed size while
     * the stream is tiny must fail cleanly without a pre-sized allocation. */
    {
        std::string path = tmp + "/lying_uncomp.zip";
        write_test_zip(path, {zip_deflate("lie.bin", "tiny")});
        std::string blob = read_file(path);
        size_t cd = find_zip_cd_record(blob, "lie.bin");
        TEST_CHECK(cd != std::string::npos);
        zip_patch_entry_sizes(blob, "lie.bin", get_u32(blob, cd + 20), 0x10000000u);
        write_file(path, blob);

        talos_zip_t *zip = talos_zip_open(path.c_str());
        TEST_CHECK(zip != nullptr);
        const talos_zip_entry_t *e = talos_zip_find(zip, "lie.bin");
        TEST_CHECK(e != nullptr);
        uint8_t *buf = (uint8_t *)0x1;
        size_t len = 99;
        TEST_CHECK(talos_zip_read_entry(zip, e, &buf, &len) == -1);
        TEST_CHECK(buf == nullptr && len == 0);
        std::string dest = tmp + "/lie_out.bin";
        TEST_CHECK(talos_zip_extract_to_file(zip, e, dest.c_str(), 0644) == -1);
        struct stat st{};
        TEST_CHECK(stat(dest.c_str(), &st) != 0);
        TEST_CHECK(stat((dest + ".tmp").c_str(), &st) != 0);
        talos_zip_close(zip);
    }

    /* (d) CRC mismatch: read_entry and extract_to_file reject the entry, and
     * extraction leaves neither dest nor a temp file (existing dest intact). */
    {
        std::string path = tmp + "/bad_crc.zip";
        write_test_zip(path, {
            zip_store("stored.bin", "stored-contents"),
            zip_deflate("deflated.bin", "deflated-contents-here"),
        });
        std::string blob = read_file(path);
        zip_patch_entry_crc(blob, "stored.bin", 0xDEADBEEFu);
        zip_patch_entry_crc(blob, "deflated.bin", 0x12345678u);
        write_file(path, blob);

        talos_zip_t *zip = talos_zip_open(path.c_str());
        TEST_CHECK(zip != nullptr);
        const char *names[2] = {"stored.bin", "deflated.bin"};
        for (const char *name : names) {
            const talos_zip_entry_t *e = talos_zip_find(zip, name);
            TEST_CHECK(e != nullptr);
            uint8_t *buf = (uint8_t *)0x1;
            size_t len = 99;
            std::string err = capture_stderr([&]() {
                TEST_CHECK(talos_zip_read_entry(zip, e, &buf, &len) == -1);
            });
            TEST_CHECK(buf == nullptr && len == 0);
            TEST_CHECK(err.find("CRC") != std::string::npos);

            std::string dest = tmp + std::string("/out_") + name;
            err = capture_stderr([&]() {
                TEST_CHECK(talos_zip_extract_to_file(zip, e, dest.c_str(), 0755) == -1);
            });
            TEST_CHECK(err.find("CRC") != std::string::npos);
            struct stat st{};
            TEST_CHECK(stat(dest.c_str(), &st) != 0);
            TEST_CHECK(stat((dest + ".tmp").c_str(), &st) != 0);

            write_file(dest, "keep-me");
            err = capture_stderr([&]() {
                TEST_CHECK(talos_zip_extract_to_file(zip, e, dest.c_str(), 0755) == -1);
            });
            TEST_CHECK(read_file(dest) == "keep-me");
            TEST_CHECK(stat((dest + ".tmp").c_str(), &st) != 0);
            ::unlink(dest.c_str());
        }
        talos_zip_close(zip);
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_zip_bounds_and_crc\n");
}

/* ------------------------------------------------------------------ */
/* Test 2: AXML manifest parsing (UTF-8 + UTF-16LE, engine/ABI)        */
/* ------------------------------------------------------------------ */

static void test_axml_utf8_and_utf16_manifest(void) {
    std::string tmp = make_temp_dir("talos_axml_test");

    /* (a) UTF-8 manifest, plain activity, armeabi-v7a, assets/o embedded obb. */
    {
        std::string apk = tmp + "/a.apk";
        ManifestSpec ms;
        ms.package = "com.test.game";
        ms.version_code = 42;
        ms.version_name = "2.1";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libgame.so", "fake"),
                             zip_store("assets/o", "obb")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(std::strcmp(info.package_name, "com.test.game") == 0);
        TEST_CHECK(info.version_code == 42);
        TEST_CHECK(std::strcmp(info.version_name, "2.1") == 0);
        TEST_CHECK(std::strcmp(info.activity_class, "com.test.game.MainActivity") == 0);
        TEST_CHECK(info.has_code == 1);
        TEST_CHECK(info.engine_kind == APK_ENGINE_UNKNOWN);
        TEST_CHECK(std::strcmp(info.selected_abi, "armeabi-v7a") == 0);
        TEST_CHECK(info.has_embedded_obb == 1);
        TEST_CHECK(info.native_lib_name[0] == '\0');
    }

    /* (b) UTF-16LE manifest, Unity (libunity.so), embedded .obb, non-ASCII. */
    {
        std::string apk = tmp + "/b.apk";
        ManifestSpec ms;
        ms.package = "com.test.uni";
        ms.version_code = 7;
        ms.version_name = "2.1-\xC3\xA9";
        ms.activity_name = "com.unity3d.player.UnityPlayerActivity";
        ms.utf16 = true;
        write_test_zip(apk, {zip_deflate("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libunity.so", "unity"),
                             zip_store("assets/exp.obb", "obb")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(std::strcmp(info.package_name, "com.test.uni") == 0);
        TEST_CHECK(info.version_code == 7);
        TEST_CHECK(std::strcmp(info.version_name, "2.1-\xC3\xA9") == 0);
        TEST_CHECK(std::strcmp(info.activity_class,
                               "com.unity3d.player.UnityPlayerActivity") == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_UNITY);
        TEST_CHECK(std::strcmp(info.selected_abi, "armeabi-v7a") == 0);
        TEST_CHECK(info.has_embedded_obb == 1);
    }

    /* (c) NativeActivity + armeabi fallback. */
    {
        std::string apk = tmp + "/c.apk";
        ManifestSpec ms;
        ms.package = "com.test.nativeapp";
        ms.version_code = 3;
        ms.version_name = "3.0";
        ms.activity_name = "android.app.NativeActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi/libgame.so", "fake")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(std::strcmp(info.activity_class, "android.app.NativeActivity") == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_NATIVE_ACTIVITY);
        TEST_CHECK(std::strcmp(info.selected_abi, "armeabi") == 0);
        TEST_CHECK(info.has_embedded_obb == 0);
    }

    /* (d) hasCode=false + short activity name + meta-data lib_name. */
    {
        std::string apk = tmp + "/d.apk";
        ManifestSpec ms;
        ms.package = "com.test.legacy";
        ms.has_code = false;
        ms.activity_name = "Legacy";
        ms.with_native_lib_meta = true;
        ms.native_lib_name = "legacy";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/liblegacy.so", "fake")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.has_code == 0);
        TEST_CHECK(std::strcmp(info.activity_class, "com.test.legacy.Legacy") == 0);
        TEST_CHECK(std::strcmp(info.native_lib_name, "legacy") == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_NATIVE_ACTIVITY);
    }

    /* (e) SDL engine via libSDL2.so. */
    {
        std::string apk = tmp + "/e.apk";
        ManifestSpec ms;
        ms.package = "com.test.sdl";
        ms.activity_name = ".SDLActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libSDL2.so", "sdl")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(std::strcmp(info.activity_class, "com.test.sdl.SDLActivity") == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_SDL);
    }

    /* (f) short name resolution with MAIN/LAUNCHER filter. */
    {
        std::string apk = tmp + "/f.apk";
        ManifestSpec ms;
        ms.package = "com.test.short";
        ms.activity_name = "ShortActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms))});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(std::strcmp(info.activity_class, "com.test.short.ShortActivity") == 0);
        TEST_CHECK(info.selected_abi[0] == '\0');
        TEST_CHECK(info.engine_kind == APK_ENGINE_UNKNOWN);
    }

    /* (g) fallback when no MAIN/LAUNCHER intent-filter is present. */
    {
        std::string apk = tmp + "/g.apk";
        ManifestSpec ms;
        ms.package = "com.test.fallback";
        ms.activity_name = ".FallingBack";
        ms.with_launcher_filter = false;
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms))});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(std::strcmp(info.activity_class, "com.test.fallback.FallingBack") == 0);
        TEST_CHECK(err.find("no MAIN/LAUNCHER activity") != std::string::npos);
    }

    /* (h) invalid archives. */
    {
        std::string no_manifest = tmp + "/nomanifest.apk";
        write_test_zip(no_manifest, {zip_store("lib/armeabi-v7a/libx.so", "x")});
        std::string garbage = tmp + "/garbage.apk";
        write_file(garbage, "this is not a zip archive");
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(no_manifest.c_str(), &info) == -1);
        TEST_CHECK(apk_inspect_archive(garbage.c_str(), &info) == -1);
        TEST_CHECK(apk_inspect_archive((tmp + "/missing.apk").c_str(), &info) == -1);
    }

    /* (i) Cocos2d-x via libcocos2dcpp.so. */
    {
        std::string apk = tmp + "/i.apk";
        ManifestSpec ms;
        ms.package = "com.test.cocos";
        ms.activity_name = "org.cocos2dx.lib.Cocos2dxActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libcocos2dcpp.so", "cocos")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_COCOS2DX);
        TEST_CHECK(std::strcmp(info.selected_abi, "armeabi-v7a") == 0);
    }
    /* (j) Cocos2d-x via classes.dex marker only. */
    {
        std::string apk = tmp + "/j.apk";
        ManifestSpec ms;
        ms.package = "com.test.cocosdex";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("classes.dex", "Lorg/cocos2dx/lib/Cocos2dxRenderer;")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_COCOS2DX);
    }
    /* (k) Unity takes precedence over Cocos dex marker. */
    {
        std::string apk = tmp + "/k.apk";
        ManifestSpec ms;
        ms.package = "com.test.uniprec";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libunity.so", "unity"),
                             zip_store("classes.dex", "Lorg/cocos2dx/lib/Cocos2dxRenderer;")});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        TEST_CHECK(info.engine_kind == APK_ENGINE_UNITY);
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_axml_utf8_and_utf16_manifest\n");
}

/* ------------------------------------------------------------------ */
/* Test 2b: malformed AXML manifests are rejected cleanly              */
/* ------------------------------------------------------------------ */

static void test_axml_malformed_manifests(void) {
    std::string tmp = make_temp_dir("talos_axml_bad_test");

    /* (a) Chunk size 0xFFFFFFF8 wraps 32-bit off + csize; walk must stop. */
    {
        std::string apk = tmp + "/wrap.apk";
        ManifestSpec ms;
        ms.package = "com.malformed.wrap";
        std::string m = build_axml_manifest(ms);
        size_t manifest_chunk = axml_nth_chunk(m, 0x0102u, 0);
        set_u32(m, manifest_chunk + 4, 0xFFFFFFF8u);
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(info.package_name[0] == '\0');
        TEST_CHECK(info.version_code == 0);
        TEST_CHECK(info.activity_class[0] == '\0');
    }

    /* (b) attr_size 0 and 19 must reject the element. "package" is the first
     * attribute so a misaligned stride cannot hide behind pool lookups. */
    for (uint16_t bad_size : {(uint16_t)0, (uint16_t)19}) {
        std::string apk = tmp + "/attr_size_" + std::to_string(bad_size) + ".apk";
        AxmlWriter w(false);
        w.start("manifest", {axml_str("package", "com.malformed.attrsize"),
                             axml_str("versionName", "9.9")});
        w.start("application", {axml_bool("hasCode", true)});
        w.start("activity", {axml_str("name", ".Main")});
        w.end("activity");
        w.end("application");
        w.end("manifest");
        std::string m = w.finalize();
        size_t manifest_chunk = axml_nth_chunk(m, 0x0102u, 0);
        set_u16(m, manifest_chunk + 16 + 10, bad_size); /* attrSize */
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(info.package_name[0] == '\0');
    }

    /* (c) UTF-16 string with 31-bit length 0x7FFFFFFF must be rejected. */
    {
        std::string apk = tmp + "/utf16_len.apk";
        ManifestSpec ms;
        ms.utf16 = true;
        ms.package = "com.malformed.len";
        std::string m = build_axml_manifest(ms);
        std::string needle;
        for (uint16_t u : utf8_to_utf16_units(ms.package)) put_u16(needle, u);
        size_t pos = m.find(needle);
        TEST_CHECK(pos != std::string::npos && pos >= 2);
        set_u32(m, pos - 2, 0xFFFFFFFFu); /* length unit 0xFFFF + next unit 0xFFFF */
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(info.package_name[0] == '\0');
    }

    /* (d) attr_count * attr_size overflow attempt must reject the element. */
    {
        std::string apk = tmp + "/attr_count.apk";
        ManifestSpec ms;
        ms.package = "com.malformed.count";
        std::string m = build_axml_manifest(ms);
        size_t manifest_chunk = axml_nth_chunk(m, 0x0102u, 0);
        set_u16(m, manifest_chunk + 16 + 10, 0xFFFF); /* attrSize */
        set_u16(m, manifest_chunk + 16 + 12, 0xFFFF); /* attrCount */
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(info.package_name[0] == '\0');
    }

    /* (e) Truncated chunk header and truncated final chunk stop cleanly. */
    {
        std::string apk = tmp + "/truncated_header.apk";
        ManifestSpec ms;
        ms.package = "com.malformed.trunc";
        std::string m = build_axml_manifest(ms);
        m += std::string("\x02\x01\x10\x00\xff", 5);
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(std::strcmp(info.package_name, "com.malformed.trunc") == 0);

        std::string apk2 = tmp + "/truncated_body.apk";
        std::string m2 = build_axml_manifest(ms);
        m2.resize(m2.size() - 4);
        write_test_zip(apk2, {zip_store("AndroidManifest.xml", m2)});
        apk_manifest_info_t info2{};
        err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk2.c_str(), &info2) == 0);
        });
        TEST_CHECK(std::strcmp(info2.package_name, "com.malformed.trunc") == 0);
    }

    /* (f) UTF-8 pool string pointed at the last 2 bytes with a high-bit
     * second length byte: the 2-byte length read must stay in bounds. */
    {
        std::string apk = tmp + "/utf8_pool_edge.apk";
        ManifestSpec ms;
        ms.package = "com.malformed.utf8";
        std::string m = build_axml_manifest(ms);
        size_t pool = axml_nth_chunk(m, 0x0001u, 0);
        uint16_t hdr_sz = get_u16(m, pool + 2);
        uint32_t csize = get_u32(m, pool + 4);
        uint32_t str_start = get_u32(m, pool + 20);
        size_t val_pos = m.find(ms.package);
        TEST_CHECK(val_pos != std::string::npos);
        size_t val_idx = axml_pool_find_index(m, val_pos);
        uint32_t base_sz = csize - str_start;
        set_u32(m, pool + hdr_sz + val_idx * 4, base_sz - 2);
        m[pool + csize - 2] = 0x01;
        m[pool + csize - 1] = (char)0x80;
        write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
        apk_manifest_info_t info{};
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        });
        TEST_CHECK(info.package_name[0] == '\0');
    }

    /* (g) START/END_ELEMENT chunks shorter than their ext structs must be
     * skipped before reading ext+4/ext+8..13. */
    {
        ManifestSpec ms;
        ms.package = "com.malformed.short";
        std::string orig = build_axml_manifest(ms);
        size_t pool = axml_nth_chunk(orig, 0x0001u, 0);
        uint32_t pool_size = get_u32(orig, pool + 4);
        std::string head = orig.substr(0, pool + pool_size);

        for (uint16_t elem_type : {(uint16_t)0x0102u, (uint16_t)0x0103u}) {
            size_t chunk_off = axml_nth_chunk(orig, elem_type, 0);
            std::string chunk = orig.substr(chunk_off, 20);
            set_u32(chunk, 4, 20); /* node_hdr(16) + 4, no ext+4 name field */
            std::string m = head + chunk;
            set_u32(m, 4, (uint32_t)m.size());
            std::string apk = tmp + "/short_elem_" + std::to_string(elem_type) + ".apk";
            write_test_zip(apk, {zip_store("AndroidManifest.xml", m)});
            apk_manifest_info_t info{};
            std::string err = capture_stderr([&]() {
                TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
            });
            TEST_CHECK(info.package_name[0] == '\0');
        }
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_axml_malformed_manifests\n");
}

/* ------------------------------------------------------------------ */
/* Test 3: APK cache extraction, stamp hit and invalidation            */
/* ------------------------------------------------------------------ */

static void test_so_cache_stamp_and_invalidation(void) {
    std::string tmp = make_temp_dir("talos_cache_test");
    std::string data_dir = tmp + "/data";
    std::string apk = tmp + "/game.apk";

    ManifestSpec ms;
    ms.package = "com.test.cache";
    ms.version_code = 5;
    ms.version_name = "5.0";
    std::string manifest = build_axml_manifest(ms);

    std::vector<ZipSpec> entries;
    entries.push_back(zip_store("AndroidManifest.xml", manifest));
    entries.push_back(zip_store("lib/armeabi-v7a/libfoo.so", "foo-lib-bytes"));
    entries.push_back(zip_deflate("lib/armeabi-v7a/libbar.so", "bar-lib-bytes"));
    entries.push_back(zip_store("lib/armeabi-v7a/sub/libevil.so", "evil"));
    entries.push_back(zip_store("lib/armeabi-v7a/..evil.so", "evil2"));
    entries.push_back(zip_store("lib/armeabi/libold.so", "old-abi"));
    write_test_zip(apk, entries);

    apk_manifest_info_t info{};
    TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
    TEST_CHECK(std::strcmp(info.package_name, "com.test.cache") == 0);
    TEST_CHECK(std::strcmp(info.selected_abi, "armeabi-v7a") == 0);

    char lib_dir[1024];
    char libs[8][128];
    size_t count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
    TEST_CHECK(count == 2);
    auto has_lib = [&](const char *name) {
        for (size_t i = 0; i < count; i++)
            if (std::strcmp(libs[i], name) == 0) return true;
        return false;
    };
    TEST_CHECK(has_lib("libfoo.so"));
    TEST_CHECK(has_lib("libbar.so"));

    std::string cache_dir = lib_dir;
    TEST_CHECK(cache_dir.find("lib_cache/com.test.cache") != std::string::npos);
    TEST_CHECK(read_file(cache_dir + "/libfoo.so") == "foo-lib-bytes");
    TEST_CHECK(read_file(cache_dir + "/libbar.so") == "bar-lib-bytes");

    struct stat st{};
    TEST_CHECK(stat((cache_dir + "/libfoo.so").c_str(), &st) == 0);
    TEST_CHECK((st.st_mode & 0777) == 0755);
    TEST_CHECK(stat((cache_dir + "/.talos_cache.stamp").c_str(), &st) == 0);
    TEST_CHECK(stat((cache_dir + "/libevil.so").c_str(), &st) != 0);
    TEST_CHECK(stat((cache_dir + "/..evil.so").c_str(), &st) != 0);
    TEST_CHECK(stat((cache_dir + "/libold.so").c_str(), &st) != 0);

    /* Cache hit: overwrite cached lib; next call must not re-extract. */
    write_file(cache_dir + "/libfoo.so", "SENTINEL");
    count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
    TEST_CHECK(count == 2);
    TEST_CHECK(read_file(cache_dir + "/libfoo.so") == "SENTINEL");

    /* Size change in APK invalidates the stamp. */
    entries.push_back(zip_store("assets/extra.txt", "extra"));
    write_test_zip(apk, entries);
    count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
    TEST_CHECK(count == 2);
    TEST_CHECK(read_file(cache_dir + "/libfoo.so") == "foo-lib-bytes");

    /* mtime-only change invalidates the stamp. */
    write_file(cache_dir + "/libbar.so", "SENTINEL2");
    struct stat ast{};
    TEST_CHECK(stat(apk.c_str(), &ast) == 0);
    struct utimbuf ut{};
    ut.actime = ast.st_atime;
    ut.modtime = ast.st_mtime + 10;
    TEST_CHECK(utime(apk.c_str(), &ut) == 0);
    count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
    TEST_CHECK(count == 2);
    TEST_CHECK(read_file(cache_dir + "/libbar.so") == "bar-lib-bytes");

    /* Hit again with latest stamp. */
    write_file(cache_dir + "/libbar.so", "SENTINEL3");
    count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
    TEST_CHECK(read_file(cache_dir + "/libbar.so") == "SENTINEL3");

    /* NULL out_libs still counts libraries (readdir regression guard). */
    count = 0;
    TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                       lib_dir, sizeof(lib_dir), nullptr, 0, &count) == 0);
    TEST_CHECK(count == 2);

    /* Nonexistent APK. */
    TEST_CHECK(apk_extract_libs_cached((tmp + "/missing.apk").c_str(), data_dir.c_str(),
                                       &info, lib_dir, sizeof(lib_dir), libs, 8, &count) == -1);

    /* ZIP without any native libraries. */
    std::string nolib_apk = tmp + "/nolib.apk";
    ManifestSpec ms2;
    ms2.package = "com.test.nolib";
    write_test_zip(nolib_apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms2))});
    apk_manifest_info_t nlinfo{};
    TEST_CHECK(apk_inspect_archive(nolib_apk.c_str(), &nlinfo) == 0);
    TEST_CHECK(apk_extract_libs_cached(nolib_apk.c_str(), data_dir.c_str(), &nlinfo,
                                       lib_dir, sizeof(lib_dir), libs, 8, &count) == -1);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_so_cache_stamp_and_invalidation\n");
}

/* ------------------------------------------------------------------ */
/* Test 3b: native-lib cache integrity (atomic extract, stale purge)   */
/* ------------------------------------------------------------------ */

static void test_native_lib_cache_integrity(void) {
    std::string tmp = make_temp_dir("talos_cache_integrity");
    std::string data_dir = tmp + "/data";

    /* (a) Corrupt DEFLATE: extraction fails and leaves neither dest nor tmp,
     * and a pre-existing destination file is left untouched. */
    {
        std::string zip_path = tmp + "/corrupt.zip";
        write_test_zip(zip_path, {zip_deflate_corrupt("bad.bin", "expected-bytes")});
        talos_zip_t *zip = talos_zip_open(zip_path.c_str());
        TEST_CHECK(zip != nullptr);
        const talos_zip_entry_t *e = talos_zip_find(zip, "bad.bin");
        TEST_CHECK(e != nullptr);
        TEST_CHECK(e->method == 8);

        std::string dest = tmp + "/out_bad.bin";
        TEST_CHECK(talos_zip_extract_to_file(zip, e, dest.c_str(), 0755) == -1);
        struct stat st{};
        TEST_CHECK(stat(dest.c_str(), &st) != 0);
        TEST_CHECK(stat((dest + ".tmp").c_str(), &st) != 0);

        write_file(dest, "previous-contents");
        TEST_CHECK(talos_zip_extract_to_file(zip, e, dest.c_str(), 0755) == -1);
        TEST_CHECK(read_file(dest) == "previous-contents");
        TEST_CHECK(stat((dest + ".tmp").c_str(), &st) != 0);
        talos_zip_close(zip);
    }

    /* (b) Failed re-extraction over a populated cache: the stale stamp and old
     * libraries are removed and the corrupt entry leaves no partial file. */
    {
        std::string apk = tmp + "/partial.apk";
        ManifestSpec ms;
        ms.package = "com.test.cachelib.partial";
        std::string manifest = build_axml_manifest(ms);

        write_test_zip(apk, {
            zip_store("AndroidManifest.xml", manifest),
            zip_store("lib/armeabi-v7a/libold.so", "old-good-bytes"),
        });
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        char lib_dir[1024];
        char libs[8][128];
        size_t count = 0;
        TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                           lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
        TEST_CHECK(count == 1);
        std::string cache_dir = lib_dir;
        struct stat st{};
        TEST_CHECK(stat((cache_dir + "/.talos_cache.stamp").c_str(), &st) == 0);

        /* Same package, new APK revision (size changes): one good lib and one
         * corrupt lib. */
        write_test_zip(apk, {
            zip_store("AndroidManifest.xml", manifest),
            zip_store("lib/armeabi-v7a/libgood.so", "good-bytes-longer"),
            zip_deflate_corrupt("lib/armeabi-v7a/libbad.so", "bad-lib-bytes"),
        });
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        count = 99;
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                               lib_dir, sizeof(lib_dir), libs, 8, &count) == -1);
        });
        TEST_CHECK(count == 0);
        TEST_CHECK(err.find("libbad.so") != std::string::npos);
        TEST_CHECK(stat((cache_dir + "/.talos_cache.stamp").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libold.so").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libgood.so").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libbad.so").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libbad.so.tmp").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libgood.so.tmp").c_str(), &st) != 0);
    }

    /* (c) Cache miss purges stale .so/.tmp files and re-extraction yields
     * exactly the current APK's libraries. */
    {
        std::string apk = tmp + "/redef.apk";
        ManifestSpec ms;
        ms.package = "com.test.cachelib.redef";
        std::string manifest = build_axml_manifest(ms);
        write_test_zip(apk, {
            zip_store("AndroidManifest.xml", manifest),
            zip_store("lib/armeabi-v7a/libold.so", "old"),
            zip_store("lib/armeabi-v7a/libkeep.so", "keep-v1"),
        });

        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        char lib_dir[1024];
        char libs[8][128];
        size_t count = 0;
        TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                           lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
        TEST_CHECK(count == 2);
        std::string cache_dir = lib_dir;

        write_file(cache_dir + "/libghost.so", "ghost");
        write_file(cache_dir + "/libghost.so.tmp", "ghost-tmp");

        /* New APK revision: libold dropped, libnew added (size changes). */
        write_test_zip(apk, {
            zip_store("AndroidManifest.xml", manifest),
            zip_store("lib/armeabi-v7a/libkeep.so", "keep-v2"),
            zip_store("lib/armeabi-v7a/libnew.so", "new-lib-bytes"),
        });
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        count = 0;
        TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                           lib_dir, sizeof(lib_dir), libs, 8, &count) == 0);
        TEST_CHECK(count == 2);
        bool has_keep = false, has_new = false, has_old = false;
        for (size_t i = 0; i < count; i++) {
            if (std::strcmp(libs[i], "libkeep.so") == 0) has_keep = true;
            if (std::strcmp(libs[i], "libnew.so") == 0) has_new = true;
            if (std::strcmp(libs[i], "libold.so") == 0) has_old = true;
        }
        TEST_CHECK(has_keep && has_new && !has_old);
        TEST_CHECK(read_file(cache_dir + "/libkeep.so") == "keep-v2");
        TEST_CHECK(read_file(cache_dir + "/libnew.so") == "new-lib-bytes");
        struct stat st{};
        TEST_CHECK(stat((cache_dir + "/libold.so").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libghost.so").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libghost.so.tmp").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/.talos_cache.stamp").c_str(), &st) == 0);
    }

    /* (d) Zero-lib APK: stale stamp and files are purged, no stamp written,
     * and the call fails. */
    {
        std::string apk = tmp + "/empty.apk";
        ManifestSpec ms;
        ms.package = "com.test.cachelib.empty";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms))});
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);

        std::string cache_dir = data_dir + "/lib_cache/com.test.cachelib.empty";
        TEST_CHECK(mkdir(cache_dir.c_str(), 0755) == 0);
        write_file(cache_dir + "/.talos_cache.stamp", "size=0 mtime=0 abi=\n");
        write_file(cache_dir + "/libstale.so", "stale");

        char lib_dir[1024];
        char libs[8][128];
        size_t count = 7;
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                               lib_dir, sizeof(lib_dir), libs, 8, &count) == -1);
        });
        TEST_CHECK(count == 0);
        TEST_CHECK(err.find("no libraries found") != std::string::npos);
        struct stat st{};
        TEST_CHECK(stat((cache_dir + "/.talos_cache.stamp").c_str(), &st) != 0);
        TEST_CHECK(stat((cache_dir + "/libstale.so").c_str(), &st) != 0);
    }

    /* (e) More libraries than max_libs: truncated output is reported with a
     * warning instead of silently dropping entries. */
    {
        std::string apk = tmp + "/many.apk";
        ManifestSpec ms;
        ms.package = "com.test.cachelib.many";
        write_test_zip(apk, {
            zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
            zip_store("lib/armeabi-v7a/liba.so", "a"),
            zip_store("lib/armeabi-v7a/libb.so", "b"),
            zip_store("lib/armeabi-v7a/libc.so", "c"),
        });
        apk_manifest_info_t info{};
        TEST_CHECK(apk_inspect_archive(apk.c_str(), &info) == 0);
        char lib_dir[1024];
        char small_libs[2][128];
        size_t count = 0;
        std::string err = capture_stderr([&]() {
            TEST_CHECK(apk_extract_libs_cached(apk.c_str(), data_dir.c_str(), &info,
                                               lib_dir, sizeof(lib_dir), small_libs, 2,
                                               &count) == 0);
        });
        TEST_CHECK(count == 2);
        TEST_CHECK(err.find("truncated") != std::string::npos);
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_native_lib_cache_integrity\n");
}

/* ------------------------------------------------------------------ */
/* Test 4: OBB auto-discovery priority                                 */
/* ------------------------------------------------------------------ */

static void test_obb_autodiscovery(void) {
    std::string tmp = make_temp_dir("talos_obb_test");
    std::string apk = tmp + "/game.apk";
    write_file(apk, "dummy");

    apk_manifest_info_t info{};
    std::snprintf(info.package_name, sizeof(info.package_name), "%s", "com.test.game");
    info.version_code = 42;

    char out[1024];
    TEST_CHECK(apk_find_obb(apk.c_str(), &info, out, sizeof(out)) == -1);
    TEST_CHECK(out[0] == '\0');

    auto expect_obb = [&](const char *name) {
        TEST_CHECK(apk_find_obb(apk.c_str(), &info, out, sizeof(out)) == 0);
        TEST_CHECK(std::string(out) == tmp + "/" + name);
    };

    write_file(tmp + "/foo.obb", "x");
    expect_obb("foo.obb");

    write_file(tmp + "/main.1.otherpkg.obb", "x");
    expect_obb("main.1.otherpkg.obb");

    write_file(tmp + "/main.7.com.test.game.obb", "x");
    expect_obb("main.7.com.test.game.obb");

    write_file(tmp + "/main.42.com.test.game.obb", "x");
    expect_obb("main.42.com.test.game.obb");

    unlink((tmp + "/main.42.com.test.game.obb").c_str());
    expect_obb("main.7.com.test.game.obb");

    unlink((tmp + "/main.7.com.test.game.obb").c_str());
    expect_obb("main.1.otherpkg.obb");

    unlink((tmp + "/main.1.otherpkg.obb").c_str());
    expect_obb("foo.obb");

    unlink((tmp + "/foo.obb").c_str());
    TEST_CHECK(apk_find_obb(apk.c_str(), &info, out, sizeof(out)) == -1);

    /* Fallback to <apk_dir>/obb/<package>/. */
    std::string obb_pkg_dir = tmp + "/obb/com.test.game";
    TEST_CHECK(mkdir((tmp + "/obb").c_str(), 0755) == 0);
    TEST_CHECK(mkdir(obb_pkg_dir.c_str(), 0755) == 0);
    write_file(obb_pkg_dir + "/main.5.com.test.game.obb", "x");
    {
        TEST_CHECK(apk_find_obb(apk.c_str(), &info, out, sizeof(out)) == 0);
        TEST_CHECK(std::string(out) == obb_pkg_dir + "/main.5.com.test.game.obb");
    }
    write_file(obb_pkg_dir + "/main.42.com.test.game.obb", "x");
    {
        TEST_CHECK(apk_find_obb(apk.c_str(), &info, out, sizeof(out)) == 0);
        TEST_CHECK(std::string(out) == obb_pkg_dir + "/main.42.com.test.game.obb");
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_obb_autodiscovery\n");
}

/* ------------------------------------------------------------------ */
/* Test 5: DT_NEEDED reading + dependency topological sort             */
/* ------------------------------------------------------------------ */

static void test_dt_needed_topological_sort(void) {
    std::string tmp = make_temp_dir("talos_dtneeded_test");

    /* so_read_dt_needed on synthetic ELF32. */
    std::string elf_path = tmp + "/probe.so";
    write_file(elf_path, build_elf32({"libc++_shared.so", "libc.so", "libfoo.so"}));
    char needed[8][128];
    size_t cnt = 0;
    TEST_CHECK(so_read_dt_needed(elf_path.c_str(), needed, 8, &cnt) == 0);
    TEST_CHECK(cnt == 3);
    TEST_CHECK(std::strcmp(needed[0], "libc++_shared.so") == 0);
    TEST_CHECK(std::strcmp(needed[1], "libc.so") == 0);
    TEST_CHECK(std::strcmp(needed[2], "libfoo.so") == 0);

    /* Truncated output capacity. */
    cnt = 0;
    TEST_CHECK(so_read_dt_needed(elf_path.c_str(), needed, 2, &cnt) == 0);
    TEST_CHECK(cnt == 2);
    TEST_CHECK(std::strcmp(needed[0], "libc++_shared.so") == 0);
    TEST_CHECK(std::strcmp(needed[1], "libc.so") == 0);

    /* ELF with no DT_NEEDED. */
    std::string empty_elf = tmp + "/empty.so";
    write_file(empty_elf, build_elf32({}));
    cnt = 99;
    TEST_CHECK(so_read_dt_needed(empty_elf.c_str(), needed, 8, &cnt) == 0);
    TEST_CHECK(cnt == 0);

    /* Nonexistent / garbage / ELF-less files. */
    cnt = 99;
    TEST_CHECK(so_read_dt_needed((tmp + "/missing.so").c_str(), needed, 8, &cnt) == -1);
    TEST_CHECK(cnt == 0);
    std::string garbage = tmp + "/garbage.so";
    write_file(garbage, "not an ELF file");
    cnt = 99;
    TEST_CHECK(so_read_dt_needed(garbage.c_str(), needed, 8, &cnt) == -1);
    TEST_CHECK(cnt == 0);

    /* Topological sort: dependencies first, canonical priority tie-break. */
    std::string libs_dir = tmp + "/libs";
    TEST_CHECK(mkdir(libs_dir.c_str(), 0755) == 0);
    write_file(libs_dir + "/libgame.so",
               build_elf32({"libdep.so", "libc++_shared.so", "libc.so", "liblog.so"}));
    write_file(libs_dir + "/libdep.so", build_elf32({"libc.so", "libm.so"}));
    write_file(libs_dir + "/libc++_shared.so", build_elf32({"libc.so", "libdl.so"}));
    write_file(libs_dir + "/libunity.so", build_elf32({}));
    write_file(libs_dir + "/libil2cpp.so", build_elf32({}));

    char libs[8][128];
    const char *input[5] = {"libgame.so", "libunity.so", "libil2cpp.so",
                            "libdep.so", "libc++_shared.so"};
    for (size_t i = 0; i < 5; i++)
        std::snprintf(libs[i], sizeof(libs[i]), "%s", input[i]);
    TEST_CHECK(talos_sort_libs_by_deps(libs_dir.c_str(), libs, 5) == 0);
    TEST_CHECK(std::strcmp(libs[0], "libunity.so") == 0);
    TEST_CHECK(std::strcmp(libs[1], "libil2cpp.so") == 0);
    TEST_CHECK(std::strcmp(libs[2], "libc++_shared.so") == 0);
    TEST_CHECK(std::strcmp(libs[3], "libdep.so") == 0);
    TEST_CHECK(std::strcmp(libs[4], "libgame.so") == 0);

    /* System-library DT_NEEDED entries must not add ordering edges. */
    std::string sys_dir = tmp + "/syslibs";
    TEST_CHECK(mkdir(sys_dir.c_str(), 0755) == 0);
    write_file(sys_dir + "/libgame.so", build_elf32({"liblog.so", "libc.so"}));
    write_file(sys_dir + "/liblog.so", build_elf32({}));
    char syslibs[2][128];
    std::snprintf(syslibs[0], sizeof(syslibs[0]), "%s", "libgame.so");
    std::snprintf(syslibs[1], sizeof(syslibs[1]), "%s", "liblog.so");
    TEST_CHECK(talos_sort_libs_by_deps(sys_dir.c_str(), syslibs, 2) == 0);
    TEST_CHECK(std::strcmp(syslibs[0], "libgame.so") == 0);
    TEST_CHECK(std::strcmp(syslibs[1], "liblog.so") == 0);

    /* Canonical priority: libmain < libunity < libil2cpp. */
    std::string canon_dir = tmp + "/canonlibs";
    TEST_CHECK(mkdir(canon_dir.c_str(), 0755) == 0);
    write_file(canon_dir + "/libmain.so", build_elf32({}));
    write_file(canon_dir + "/libunity.so", build_elf32({}));
    write_file(canon_dir + "/libil2cpp.so", build_elf32({}));
    char canon[3][128];
    std::snprintf(canon[0], sizeof(canon[0]), "%s", "libil2cpp.so");
    std::snprintf(canon[1], sizeof(canon[1]), "%s", "libunity.so");
    std::snprintf(canon[2], sizeof(canon[2]), "%s", "libmain.so");
    TEST_CHECK(talos_sort_libs_by_deps(canon_dir.c_str(), canon, 3) == 0);
    TEST_CHECK(std::strcmp(canon[0], "libmain.so") == 0);
    TEST_CHECK(std::strcmp(canon[1], "libunity.so") == 0);
    TEST_CHECK(std::strcmp(canon[2], "libil2cpp.so") == 0);

    /* Dependency cycle: warn and append remaining libs in input order. */
    std::string cyc_dir = tmp + "/cyclibs";
    TEST_CHECK(mkdir(cyc_dir.c_str(), 0755) == 0);
    write_file(cyc_dir + "/libA.so", build_elf32({"libB.so"}));
    write_file(cyc_dir + "/libB.so", build_elf32({"libA.so"}));
    write_file(cyc_dir + "/libC.so", build_elf32({}));
    char cyc[3][128];
    std::snprintf(cyc[0], sizeof(cyc[0]), "%s", "libA.so");
    std::snprintf(cyc[1], sizeof(cyc[1]), "%s", "libB.so");
    std::snprintf(cyc[2], sizeof(cyc[2]), "%s", "libC.so");
    std::string err = capture_stderr([&]() {
        TEST_CHECK(talos_sort_libs_by_deps(cyc_dir.c_str(), cyc, 3) == 0);
    });
    TEST_CHECK(err.find("DT_NEEDED cycle detected") != std::string::npos);
    TEST_CHECK(err.find("input order") != std::string::npos);
    TEST_CHECK(err.find("canonical order") == std::string::npos);
    TEST_CHECK(std::strcmp(cyc[0], "libC.so") == 0);
    TEST_CHECK(std::strcmp(cyc[1], "libA.so") == 0);
    TEST_CHECK(std::strcmp(cyc[2], "libB.so") == 0);

    /* More than SORT_MAX_LIBS (32) libs must be diagnosed, not silently
       sorted as a truncated prefix. */
    std::string big_dir = tmp + "/biglibs";
    TEST_CHECK(mkdir(big_dir.c_str(), 0755) == 0);
    char big[33][128];
    for (size_t i = 0; i < 33; i++)
        std::snprintf(big[i], sizeof(big[i]), "lib%02zu.so", i);
    int big_rc = 0;
    std::string big_err = capture_stderr([&]() {
        big_rc = talos_sort_libs_by_deps(big_dir.c_str(), big, 33);
    });
    TEST_CHECK(big_rc == -1);
    TEST_CHECK(big_err.find("[SO]") != std::string::npos);
    TEST_CHECK(big_err.find("33") != std::string::npos);
    for (size_t i = 0; i < 33; i++) {
        char expected[128];
        std::snprintf(expected, sizeof(expected), "lib%02zu.so", i);
        TEST_CHECK(std::strcmp(big[i], expected) == 0);
    }

    /* Exactly 32 libs is still within capacity and sorted normally. */
    char maxlibs[32][128];
    for (size_t i = 0; i < 32; i++)
        std::snprintf(maxlibs[i], sizeof(maxlibs[i]), "lib%02zu.so", 31 - i);
    TEST_CHECK(talos_sort_libs_by_deps(big_dir.c_str(), maxlibs, 32) == 0);
    TEST_CHECK(std::strcmp(maxlibs[0], "lib00.so") == 0);
    TEST_CHECK(std::strcmp(maxlibs[31], "lib31.so") == 0);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_dt_needed_topological_sort\n");
}

/* ------------------------------------------------------------------ */
/* Test 5b: ELF loader rejects malformed dynamic tables                */
/* ------------------------------------------------------------------ */

static int g_so_init_calls = 0;
static int g_so_fini_calls = 0;
static void so_init_probe(void) { g_so_init_calls++; }
static void so_fini_probe(void) { g_so_fini_calls++; }

static void test_so_load_table_bounds(void) {
    std::string tmp = make_temp_dir("talos_so_bounds_test");
    uint32_t init_fn = (uint32_t)(uintptr_t)&so_init_probe;
    uint32_t fini_fn = (uint32_t)(uintptr_t)&so_fini_probe;

    /* (a) Valid fixture still loads, relocates, resolves, and initializes. */
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        std::string path = tmp + "/valid.so";
        write_file(path, s.elf.finalize());

        so_module mod;
        std::string err = capture_stderr([&]() {
            TEST_CHECK(so_load(&mod, path.c_str(), 0) == 0);
        });
        TEST_CHECK(err.empty());
        TEST_CHECK(mod.rel_dyn_count == 2);
        TEST_CHECK(mod.init_array_count == 1);
        TEST_CHECK(mod.fini_array_count == 1);
        TEST_CHECK(mod.num_dynsym == 2);
        TEST_CHECK(mod.dynstr_size == s.strtab_size);
        TEST_CHECK(mod.dt_needed_count == 1);
        TEST_CHECK(std::strcmp(mod.dt_needed[0], "libdep.so") == 0);

        TEST_CHECK(so_relocate(&mod) == 0);
        uint32_t *slot_a = (uint32_t *)(mod.load_base + s.rel_a_target);
        uint32_t *slot_b = (uint32_t *)(mod.load_base + s.rel_b_target);
        TEST_CHECK(*slot_a == (uint32_t)mod.load_base + 0x40u);
        TEST_CHECK(*slot_b == 0);

        TEST_CHECK(so_resolve(&mod, nullptr, 0, 1) == 0);
        TEST_CHECK(*slot_b == (uint32_t)mod.load_base + 0x100u);
        TEST_CHECK(so_symbol(&mod, "my_export") == mod.load_base + 0x100u);

        TEST_CHECK(so_finalize_protections(&mod) == 0);
        g_so_init_calls = 0;
        g_so_fini_calls = 0;
        so_initialize(&mod);
        TEST_CHECK(g_so_init_calls == 1);
        TEST_CHECK(mod.initialized == 1);
        so_unload(&mod);
        TEST_CHECK(g_so_fini_calls == 1);
    }

    auto expect_rejected = [&](const char *name, const SyntheticElf32 &elf) {
        std::string path = tmp + "/" + name + ".so";
        write_file(path, elf.finalize());
        so_module mod;
        std::string err = capture_stderr([&]() {
            TEST_CHECK(so_load(&mod, path.c_str(), 0) == -1);
        });
        TEST_CHECK(err.find("[so_load]") != std::string::npos);
        TEST_CHECK(mod.map_size == 0);
    };

    /* (b) Oversized relocation/init/fini table sizes. */
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.set_dyn(DT_RELSZ, 0x10000000u);
        expect_rejected("huge_relsz", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.dyn(DT_JMPREL, s.rel);
        s.elf.set_dyn(DT_PLTRELSZ, 0x10000000u);
        expect_rejected("huge_pltrelsz", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.remove_dyn(DT_REL);
        expect_rejected("relsz_without_rel", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.set_dyn(DT_INIT_ARRAYSZ, 0x10000000u);
        expect_rejected("huge_init_arraysz", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.set_dyn(DT_FINI_ARRAYSZ, 0x10000000u);
        expect_rejected("huge_fini_arraysz", s.elf);
    }

    /* (c) DT_HASH nchain past the mapped image, and a truncated hash header
     * at the end of the mapping (only 4 of the 8 header bytes are in-map). */
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.patch_u32(s.hash + 4, 0xFFFFFFFFu); /* nchain */
        expect_rejected("hash_nchain", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.set_dyn(DT_HASH, 0xFFCu); /* page end is 0x1000 */
        expect_rejected("hash_header_trunc", s.elf);
    }

    /* (d) DT_STRTAB without DT_STRSZ, oversized DT_STRSZ, and DT_STRSZ
     * without a valid DT_STRTAB pointer. */
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.remove_dyn(DT_STRSZ);
        expect_rejected("strtab_no_strsz", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.set_dyn(DT_STRSZ, 0xFFFFFFFFu);
        expect_rejected("huge_strsz", s.elf);
    }
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.remove_dyn(DT_STRTAB);
        expect_rejected("strsz_no_strtab", s.elf);
    }

    /* (e) r_offset + sizeof(uintptr_t) wraps 32-bit: 0xFFFFFFFC. The load
     * succeeds, but relocation must reject it without touching the address. */
    {
        ValidSo s = make_valid_so(init_fn, fini_fn);
        s.elf.patch_u32(s.rel, 0xFFFFFFFCu); /* rel[0].r_offset */
        std::string path = tmp + "/r_offset_wrap.so";
        write_file(path, s.elf.finalize());
        so_module mod;
        TEST_CHECK(so_load(&mod, path.c_str(), 0) == 0);
        std::string err = capture_stderr([&]() {
            TEST_CHECK(so_relocate(&mod) == -1);
        });
        TEST_CHECK(err.find("[so_reloc]") != std::string::npos);
        TEST_CHECK(err.find("out of bounds") != std::string::npos);
        so_unload(&mod);
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_so_load_table_bounds\n");
}

/* ------------------------------------------------------------------ */
/* Test 6: talos.ini parser                                            */
/* ------------------------------------------------------------------ */

static void test_talos_config_ini(void) {
    std::string tmp = make_temp_dir("talos_cfg_test");
    std::string ini_path = tmp + "/talos.ini";

    write_file(ini_path,
               "# leading comment\n"
               "; semicolon comment\n"
               "\n"
               "[app]\n"
               "name = \"Test Game\"        # quoted name with comment\n"
               "package = com.test.game   ; inline comment\n"
               "activity = .MainActivity\n"
               "version_code = 123\n"
               "version_name = \"1.2.3\"\n"
               "runtime_mode = native_activity\n"
               "width = 800\n"
               "height = 480\n"
               "dpi = 240\n"
               "gles = 3\n"
               "frames = 0\n"
               "vsync = 1\n"
               "fullscreen = 0\n"
               "device_model = \"Pixel 5\"\n"
               "device_manufacturer = Google\n"
               "device_hardware = redfin\n"
               "device_abi = armeabi-v7a\n"
               "sdk_int = 30\n"
               "\n"
               "[libraries]\n"
               "order = [\"libmain.so\", \"libunity.so\", \"libil2cpp.so\"]\n"
               "il2cpp_lib = libil2cpp.so\n"
               "\n"
               "[paths]\n"
               "data_dir = ./savedata\n"
               "obb = ~/obbdir\n"
               "assets_dir = assets\n"
               "apk = game.apk\n"
               "\n"
               "[jni.deny]\n"
               "com/google/android/gms/ = true\n"
               "com/unity3d/ads/ = true\n"
               "com/example/disabled/ = false\n"
               "com/example/zero/ = 0\n"
               "com/example/bare/\n"
               "com/example/bare2/ # trailing comment\n"
               "\n"
               "[jni.settings]\n"
               "unity.player_sessionid = \"session-123\"\n"
               "unity.enable_logging = true\n"
               "unity.frame_rate = 60\n"
               "unity.gravity = false\n"
               "unity.negative = -5\n"
               "unity.tag = \"abc # not comment\"\n"
               "unity.fps = 30 # target\n"
               "\n"
               "[jni.hooks]\n"
               "com/example/Ads#showBanner()V = void\n"
               "static com/example/Utils#getVersion()I = 42   # answer\n"
               "field com/example/Player#coins:I = 100 # give coins\n"
               "static_field com/example/Constants#MAX_HP:F = 99.5f\n"
               "com/example/Ads#getName()Ljava/lang/String; = \"hello # world\" # keep quotes\n"
               "com/example/Ads#isPro()Z = true\n"
               "com.example.dot.Class#doThing(I)V = log\n"
               "\n"
               "[input.keymap]\n"
               "button_a = touch\n"
               "button_b = back\n"
               "combo = \"a + b\"\n");

    talos_config_t cfg;
    std::memset(&cfg, 0, sizeof(cfg));
    TEST_CHECK(talos_config_load(ini_path.c_str(), &cfg) == 0);

    TEST_CHECK(std::strcmp(cfg.name, "Test Game") == 0);
    TEST_CHECK(std::strcmp(cfg.package, "com.test.game") == 0);
    TEST_CHECK(std::strcmp(cfg.activity, ".MainActivity") == 0);
    TEST_CHECK(cfg.version_code == 123);
    TEST_CHECK(std::strcmp(cfg.version_name, "1.2.3") == 0);
    TEST_CHECK(std::strcmp(cfg.runtime_mode, "native_activity") == 0);
    TEST_CHECK(cfg.width == 800);
    TEST_CHECK(cfg.height == 480);
    TEST_CHECK(cfg.dpi == 240);
    TEST_CHECK(cfg.gles == 3);
    TEST_CHECK(cfg.frames == 0);
    TEST_CHECK(cfg.vsync == 1);
    TEST_CHECK(cfg.fullscreen == 0);
    TEST_CHECK(std::strcmp(cfg.device_model, "Pixel 5") == 0);
    TEST_CHECK(std::strcmp(cfg.device_manufacturer, "Google") == 0);
    TEST_CHECK(std::strcmp(cfg.device_hardware, "redfin") == 0);
    TEST_CHECK(std::strcmp(cfg.device_abi, "armeabi-v7a") == 0);
    TEST_CHECK(cfg.sdk_int == 30);

    TEST_CHECK(cfg.order_count == 3);
    TEST_CHECK(std::strcmp(cfg.order[0], "libmain.so") == 0);
    TEST_CHECK(std::strcmp(cfg.order[1], "libunity.so") == 0);
    TEST_CHECK(std::strcmp(cfg.order[2], "libil2cpp.so") == 0);
    TEST_CHECK(std::strcmp(cfg.il2cpp_lib, "libil2cpp.so") == 0);

    const char *home = std::getenv("HOME");
    std::string exp_obb = std::string(home ? home : "") + "/obbdir";
    TEST_CHECK(std::strcmp(cfg.data_dir, "./savedata") == 0);
    TEST_CHECK(std::string(cfg.obb) == exp_obb);
    TEST_CHECK(std::string(cfg.assets_dir) == tmp + "/assets");
    TEST_CHECK(std::string(cfg.apk) == tmp + "/game.apk");
    TEST_CHECK(std::string(cfg.base_dir) == tmp);

    TEST_CHECK(cfg.deny_count == 4);
    TEST_CHECK(std::strcmp(cfg.deny_prefixes[0], "com/google/android/gms/") == 0);
    TEST_CHECK(std::strcmp(cfg.deny_prefixes[1], "com/unity3d/ads/") == 0);
    TEST_CHECK(std::strcmp(cfg.deny_prefixes[2], "com/example/bare/") == 0);
    TEST_CHECK(std::strcmp(cfg.deny_prefixes[3], "com/example/bare2/") == 0);

    TEST_CHECK(cfg.settings_count == 7);
    const char *exp_set_keys[7] = {"unity.player_sessionid", "unity.enable_logging",
                                   "unity.frame_rate", "unity.gravity",
                                   "unity.negative", "unity.tag", "unity.fps"};
    const char *exp_set_vals[7] = {"session-123", "true", "60", "false",
                                   "-5", "abc # not comment", "30"};
    for (size_t i = 0; i < 7; i++) {
        TEST_CHECK(std::strcmp(cfg.settings[i].section, "jni.settings") == 0);
        TEST_CHECK(std::strcmp(cfg.settings[i].key, exp_set_keys[i]) == 0);
        TEST_CHECK(std::strcmp(cfg.settings[i].value, exp_set_vals[i]) == 0);
    }
    const char *fr = talos_config_get_value(&cfg, "jni.settings", "unity.frame_rate");
    TEST_CHECK(fr != nullptr && std::strcmp(fr, "60") == 0);

    TEST_CHECK(cfg.hook_count == 7);
    auto check_hook = [&](size_t idx, talos_jni_hook_kind_t kind, const char *cls,
                          const char *member, const char *sig, const char *ret) {
        TEST_CHECK(idx < cfg.hook_count);
        const talos_jni_hook_entry_t &h = cfg.hooks[idx];
        TEST_CHECK(h.kind == kind);
        TEST_CHECK(std::strcmp(h.class_name, cls) == 0);
        TEST_CHECK(std::strcmp(h.member_name, member) == 0);
        TEST_CHECK(std::strcmp(h.signature, sig) == 0);
        TEST_CHECK(std::strcmp(h.return_spec, ret) == 0);
    };
    check_hook(0, TALOS_HOOK_METHOD, "com/example/Ads", "showBanner", "()V", "void");
    check_hook(1, TALOS_HOOK_STATIC_METHOD, "com/example/Utils", "getVersion", "()I", "42");
    check_hook(2, TALOS_HOOK_FIELD, "com/example/Player", "coins", "I", "100");
    check_hook(3, TALOS_HOOK_STATIC_FIELD, "com/example/Constants", "MAX_HP", "F", "99.5f");
    check_hook(4, TALOS_HOOK_METHOD, "com/example/Ads", "getName",
               "()Ljava/lang/String;", "\"hello # world\"");
    check_hook(5, TALOS_HOOK_METHOD, "com/example/Ads", "isPro", "()Z", "true");
    check_hook(6, TALOS_HOOK_METHOD, "com/example/dot/Class", "doThing", "(I)V", "log");

    const char *v_a = talos_config_get_value(&cfg, "input.keymap", "button_a");
    const char *v_combo = talos_config_get_value(&cfg, "input.keymap", "combo");
    TEST_CHECK(v_a != nullptr && std::strcmp(v_a, "touch") == 0);
    TEST_CHECK(v_combo != nullptr && std::strcmp(v_combo, "a + b") == 0);
    const talos_config_kv_t *items = nullptr;
    TEST_CHECK(talos_config_get_section(&cfg, "input.keymap", &items, 16) == 3);
    TEST_CHECK(items != nullptr);
    TEST_CHECK(std::strcmp(items[0].key, "button_a") == 0);
    TEST_CHECK(std::strcmp(items[0].value, "touch") == 0);
    TEST_CHECK(std::strcmp(items[1].key, "button_b") == 0);
    TEST_CHECK(std::strcmp(items[1].value, "back") == 0);
    TEST_CHECK(std::strcmp(items[2].key, "combo") == 0);
    TEST_CHECK(std::strcmp(items[2].value, "a + b") == 0);
    items = nullptr;
    TEST_CHECK(talos_config_get_section(&cfg, "input.keymap", &items, 2) == 2);
    TEST_CHECK(items != nullptr && std::strcmp(items[1].key, "button_b") == 0);
    talos_config_free(&cfg);
    TEST_CHECK(cfg.base_dir[0] == '\0');

    /* Base dir is owned per config and freed with it: a later load from a
     * different directory resolves against its own dir only. */
    std::string subdir = tmp + "/sub";
    TEST_CHECK(mkdir(subdir.c_str(), 0755) == 0);
    std::string sub_ini = subdir + "/sub.ini";
    write_file(sub_ini, "[paths]\napk = sub.apk\n");
    talos_config_t scfg;
    std::memset(&scfg, 0, sizeof(scfg));
    TEST_CHECK(talos_config_load(sub_ini.c_str(), &scfg) == 0);
    TEST_CHECK(std::string(scfg.base_dir) == subdir);
    TEST_CHECK(std::string(scfg.apk) == subdir + "/sub.apk");
    talos_config_free(&scfg);
    TEST_CHECK(scfg.base_dir[0] == '\0');

    /* Second INI: quoted/absolute paths, plain comma library order. */
    std::string paths_ini = tmp + "/paths.ini";
    write_file(paths_ini,
               "[paths]\n"
               "apk = \"/quoted path/game.apk\"\n"
               "data_dir = /abs/data\n"
               "obb = \"rel dir/obb.bin\"\n"
               "\n"
               "[libraries]\n"
               "order = liba.so, libb.so\n"
               "il2cpp_lib = libb.so\n"
               "\n"
               "[app]\n"
               "name = \"Spaces OK\"\n");
    talos_config_t pcfg;
    std::memset(&pcfg, 0, sizeof(pcfg));
    TEST_CHECK(talos_config_load(paths_ini.c_str(), &pcfg) == 0);
    TEST_CHECK(std::strcmp(pcfg.apk, "/quoted path/game.apk") == 0);
    TEST_CHECK(std::strcmp(pcfg.data_dir, "/abs/data") == 0);
    TEST_CHECK(std::string(pcfg.obb) == tmp + "/rel dir/obb.bin");
    TEST_CHECK(pcfg.order_count == 2);
    TEST_CHECK(std::strcmp(pcfg.order[0], "liba.so") == 0);
    TEST_CHECK(std::strcmp(pcfg.order[1], "libb.so") == 0);
    TEST_CHECK(std::strcmp(pcfg.il2cpp_lib, "libb.so") == 0);
    TEST_CHECK(std::strcmp(pcfg.name, "Spaces OK") == 0);
    talos_config_free(&pcfg);

    /* Malformed INI lines log errors and are skipped. */
    std::string bad_ini = tmp + "/bad.ini";
    write_file(bad_ini,
               "orphan = 1\n"
               "[app]\n"
               "name = Good\n"
               "[broken\n"
               "  = oops\n"
               "no_equals_here\n"
               "[jni.hooks]\n"
               "com/example/NoHash()V = void\n"
               "[input.keymap]\n"
               "button_a = touch\n");
    talos_config_t bcfg;
    std::memset(&bcfg, 0, sizeof(bcfg));
    int load_rc = -99;
    std::string bad_err = capture_stderr([&]() {
        load_rc = talos_config_load(bad_ini.c_str(), &bcfg);
    });
    TEST_CHECK(load_rc == 0);
    TEST_CHECK(std::strcmp(bcfg.name, "Good") == 0);
    TEST_CHECK(bcfg.hook_count == 0);
    const char *bad_val = talos_config_get_value(&bcfg, "input.keymap", "button_a");
    TEST_CHECK(bad_val != nullptr && std::strcmp(bad_val, "touch") == 0);
    TEST_CHECK(bad_err.find("[CFG] Error at line 1:") != std::string::npos);
    TEST_CHECK(bad_err.find("[CFG] Error at line 4:") != std::string::npos);
    TEST_CHECK(bad_err.find("[CFG] Error at line 5:") != std::string::npos);
    TEST_CHECK(bad_err.find("[CFG] Error at line 6:") != std::string::npos);
    TEST_CHECK(bad_err.find("[CFG] Error at line 8:") != std::string::npos);
    talos_config_free(&bcfg);

    /* Overlong line: warns, is skipped, and the next line still parses. */
    std::string long_ini = tmp + "/long.ini";
    std::string long_val(5000, 'x');
    write_file(long_ini,
               "[app]\n"
               "package = " + long_val + "\n"
               "activity = .AfterLong\n");
    talos_config_t lcfg;
    std::memset(&lcfg, 0, sizeof(lcfg));
    int long_rc = -99;
    std::string long_err = capture_stderr([&]() {
        long_rc = talos_config_load(long_ini.c_str(), &lcfg);
    });
    TEST_CHECK(long_rc == 0);
    TEST_CHECK(lcfg.package[0] == '\0');
    TEST_CHECK(std::strcmp(lcfg.activity, ".AfterLong") == 0);
    TEST_CHECK(long_err.find("[CFG] WARN at line 2: line too long") != std::string::npos);
    TEST_CHECK(long_err.find("[CFG] Error at line 2:") == std::string::npos);
    talos_config_free(&lcfg);

    /* Exactly CFG_LINE_MAX-1 chars plus newline is a valid line (no warning). */
    std::string max_ini = tmp + "/maxline.ini";
    const std::string max_prefix = "k = ";
    std::string max_val(4095 - max_prefix.size(), 'y');
    write_file(max_ini, "[jni.settings]\n" + max_prefix + max_val + "\n");
    talos_config_t xcfg;
    std::memset(&xcfg, 0, sizeof(xcfg));
    int max_rc = -99;
    std::string max_err = capture_stderr([&]() {
        max_rc = talos_config_load(max_ini.c_str(), &xcfg);
    });
    TEST_CHECK(max_rc == 0);
    const char *max_stored = talos_config_get_value(&xcfg, "jni.settings", "k");
    TEST_CHECK(max_stored != nullptr && max_val == max_stored);
    TEST_CHECK(max_err.find("[CFG] WARN") == std::string::npos);
    talos_config_free(&xcfg);

    /* Max-length line with CRLF ending is also accepted without warning. */
    std::string crlf_ini = tmp + "/maxline_crlf.ini";
    write_file(crlf_ini, "[jni.settings]\r\n" + max_prefix + max_val + "\r\n");
    talos_config_t ccfg;
    std::memset(&ccfg, 0, sizeof(ccfg));
    int crlf_rc = -99;
    std::string crlf_err = capture_stderr([&]() {
        crlf_rc = talos_config_load(crlf_ini.c_str(), &ccfg);
    });
    TEST_CHECK(crlf_rc == 0);
    const char *crlf_stored = talos_config_get_value(&ccfg, "jni.settings", "k");
    TEST_CHECK(crlf_stored != nullptr && max_val == crlf_stored);
    TEST_CHECK(crlf_err.find("[CFG] WARN") == std::string::npos);
    talos_config_free(&ccfg);

    /* Final line without a trailing newline still parses cleanly. */
    std::string nonl_ini = tmp + "/nonl.ini";
    write_file(nonl_ini, "[app]\nactivity = .NoNewline");
    talos_config_t ncfg;
    std::memset(&ncfg, 0, sizeof(ncfg));
    int nonl_rc = -99;
    std::string nonl_err = capture_stderr([&]() {
        nonl_rc = talos_config_load(nonl_ini.c_str(), &ncfg);
    });
    TEST_CHECK(nonl_rc == 0);
    TEST_CHECK(std::strcmp(ncfg.activity, ".NoNewline") == 0);
    TEST_CHECK(nonl_err.find("[CFG] WARN") == std::string::npos);
    talos_config_free(&ncfg);

    /* Parsed-but-unapplied keys are accepted and warn explicitly. */
    std::string ignored_ini = tmp + "/ignored.ini";
    write_file(ignored_ini,
               "[app]\n"
               "name = Legacy\n"
               "vsync = 1\n"
               "fullscreen = 0\n"
               "package = com.test.kept\n");
    talos_config_t icfg;
    std::memset(&icfg, 0, sizeof(icfg));
    int ignored_rc = -99;
    std::string ignored_err = capture_stderr([&]() {
        ignored_rc = talos_config_load(ignored_ini.c_str(), &icfg);
    });
    TEST_CHECK(ignored_rc == 0);
    TEST_CHECK(std::strcmp(icfg.name, "Legacy") == 0);
    TEST_CHECK(icfg.vsync == 1 && icfg.fullscreen == 0);
    TEST_CHECK(std::strcmp(icfg.package, "com.test.kept") == 0);
    TEST_CHECK(ignored_err.find("[CFG] WARN: key 'name' accepted but not applied") !=
               std::string::npos);
    TEST_CHECK(ignored_err.find("[CFG] WARN: key 'vsync' accepted but not applied") !=
               std::string::npos);
    TEST_CHECK(ignored_err.find("[CFG] WARN: key 'fullscreen' accepted but not applied") !=
               std::string::npos);
    talos_config_free(&icfg);

    /* Missing file. */
    talos_config_t mcfg;
    TEST_CHECK(talos_config_load((tmp + "/missing.ini").c_str(), &mcfg) == -1);
    talos_config_free(&mcfg);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_talos_config_ini\n");
}

/* ------------------------------------------------------------------ */
/* Test 7: dynamic JNI hooks + --generate-config probe tracing         */
/* ------------------------------------------------------------------ */

static talos_jni_hook_entry_t make_hook(talos_jni_hook_kind_t kind, const char *cls,
                                        const char *member, const char *sig,
                                        const char *spec) {
    talos_jni_hook_entry_t h{};
    h.kind = kind;
    h.class_name = const_cast<char *>(cls);
    h.member_name = const_cast<char *>(member);
    h.signature = const_cast<char *>(sig);
    h.return_spec = const_cast<char *>(spec);
    return h;
}

template <typename Fn>
static Fn load_jni_fn(void *raw) {
    Fn fn = nullptr;
    std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

static void test_dynamic_jni_hooks_and_trace_gen(void) {
    std::string tmp = make_temp_dir("talos_jnigen_test");
    std::string data_dir = tmp + "/data";
    std::string apk_path = tmp + "/gen.apk";
    std::string gen_ini = tmp + "/gen.ini";
    write_file(apk_path, "dummy apk path");

    const char *kDM = "android/util/DisplayMetrics";
    const char *kHooks = "com/example/TalosHooks";
    std::vector<talos_jni_hook_entry_t> hooks;
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosVoid", "(I)V", "void"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosBool", "()Z", "true"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosInt", "(II)I", "42"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosLong", "()J", "1234567890123"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosFloat", "(IF)F", "2.5f"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosDouble", "()D", "3.25"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosString",
                              "()Ljava/lang/String;", "\"hello talos\""));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, kDM, "talosNull",
                              "()Ljava/lang/Object;", "null"));

    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticVoid", "()V", "void"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticBool", "(Z)Z", "false"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticInt", "()I", "1337"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticLong", "()J", "9876543210"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticFloat", "()F", "1.5f"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticDouble", "()D", "2.75"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "staticString",
                              "()Ljava/lang/String;", "\"static str\""));

    hooks.push_back(make_hook(TALOS_HOOK_FIELD, kDM, "talosFieldInt", "I", "7"));
    hooks.push_back(make_hook(TALOS_HOOK_FIELD, kDM, "talosFieldFloat", "F", "1.25f"));
    hooks.push_back(make_hook(TALOS_HOOK_FIELD, kDM, "talosFieldStr",
                              "Ljava/lang/String;", "\"field str\""));

    hooks.push_back(make_hook(TALOS_HOOK_STATIC_FIELD, kHooks, "talosStaticInt", "I", "55"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_FIELD, kHooks, "talosStaticBool", "Z", "true"));

    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.apk_path = apk_path.c_str();
    cfg.package_name = "com.test.gen";
    cfg.activity_class = "com.test.gen.MainActivity";
    cfg.frames = 1;
    cfg.generate_config_path = gen_ini.c_str();
    cfg.jni_hooks = hooks.data();
    cfg.jni_hook_count = hooks.size();

    TEST_CHECK(jni_m2_init(&cfg) == 0);
    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);

    jclass dm_cls = jenv->FindClass(kDM);
    TEST_CHECK(dm_cls != nullptr);
    jmethodID dm_ctor = jenv->GetMethodID(dm_cls, "<init>", "()V");
    TEST_CHECK(dm_ctor != nullptr);
    jobject dm = jenv->NewObject(dm_cls, dm_ctor);
    TEST_CHECK(dm != nullptr);

    /* Instance methods. */
    jmethodID m_void = jenv->GetMethodID(dm_cls, "talosVoid", "(I)V");
    TEST_CHECK(m_void != nullptr);
    jenv->CallVoidMethod(dm, m_void, (jint)7);

    jmethodID m_bool = jenv->GetMethodID(dm_cls, "talosBool", "()Z");
    TEST_CHECK(m_bool != nullptr);
    TEST_CHECK(jenv->CallBooleanMethod(dm, m_bool) == JNI_TRUE);

    jmethodID m_int = jenv->GetMethodID(dm_cls, "talosInt", "(II)I");
    TEST_CHECK(m_int != nullptr);
    TEST_CHECK(jenv->CallIntMethod(dm, m_int, (jint)1, (jint)2) == 42);

    jmethodID m_long = jenv->GetMethodID(dm_cls, "talosLong", "()J");
    TEST_CHECK(m_long != nullptr);
    TEST_CHECK(jenv->CallLongMethod(dm, m_long) == 1234567890123LL);

    typedef uint32_t (ABI_SOFTFP *call_float_a_fn)(JNIEnv *, jobject, jmethodID, jvalue *);
    typedef uint64_t (ABI_SOFTFP *call_double_a_fn)(JNIEnv *, jobject, jmethodID, jvalue *);
    typedef uint32_t (ABI_SOFTFP *call_static_float_a_fn)(JNIEnv *, jclass, jmethodID, jvalue *);
    typedef uint64_t (ABI_SOFTFP *call_static_double_a_fn)(JNIEnv *, jclass, jmethodID, jvalue *);
    typedef uint32_t (ABI_SOFTFP *get_float_field_fn)(JNIEnv *, jobject, jfieldID);
    typedef void (ABI_SOFTFP *set_float_field_fn)(JNIEnv *, jobject, jfieldID, uint32_t);

    jmethodID m_float = jenv->GetMethodID(dm_cls, "talosFloat", "(IF)F");
    TEST_CHECK(m_float != nullptr);
    {
        jvalue args[2]{};
        args[0].i = 3;
        args[1].f = 1.0f;
        auto fn = load_jni_fn<call_float_a_fn>((void *)jenv->functions->CallFloatMethodA);
        uint32_t bits = fn(jenv, dm, m_float, args);
        float got = 0.0f;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 2.5f) < 1e-5f);
    }

    jmethodID m_double = jenv->GetMethodID(dm_cls, "talosDouble", "()D");
    TEST_CHECK(m_double != nullptr);
    {
        jvalue args[1]{};
        auto fn = load_jni_fn<call_double_a_fn>((void *)jenv->functions->CallDoubleMethodA);
        uint64_t bits = fn(jenv, dm, m_double, args);
        double got = 0.0;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 3.25) < 1e-9);
    }

    jmethodID m_str = jenv->GetMethodID(dm_cls, "talosString", "()Ljava/lang/String;");
    TEST_CHECK(m_str != nullptr);
    {
        auto s = (jstring)jenv->CallObjectMethod(dm, m_str);
        TEST_CHECK(s != nullptr);
        const char *cs = jenv->GetStringUTFChars(s, nullptr);
        TEST_CHECK(cs != nullptr && std::strcmp(cs, "hello talos") == 0);
        jenv->ReleaseStringUTFChars(s, cs);
    }

    jmethodID m_null = jenv->GetMethodID(dm_cls, "talosNull", "()Ljava/lang/Object;");
    TEST_CHECK(m_null != nullptr);
    TEST_CHECK(jenv->CallObjectMethod(dm, m_null) == nullptr);

    /* Static methods. */
    jclass hook_cls = jenv->FindClass(kHooks);
    TEST_CHECK(hook_cls != nullptr);

    jmethodID sm_void = jenv->GetStaticMethodID(hook_cls, "staticVoid", "()V");
    TEST_CHECK(sm_void != nullptr);
    jenv->CallStaticVoidMethod(hook_cls, sm_void);

    jmethodID sm_bool = jenv->GetStaticMethodID(hook_cls, "staticBool", "(Z)Z");
    TEST_CHECK(sm_bool != nullptr);
    TEST_CHECK(jenv->CallStaticBooleanMethod(hook_cls, sm_bool, JNI_TRUE) == JNI_FALSE);

    jmethodID sm_int = jenv->GetStaticMethodID(hook_cls, "staticInt", "()I");
    TEST_CHECK(sm_int != nullptr);
    TEST_CHECK(jenv->CallStaticIntMethod(hook_cls, sm_int) == 1337);

    jmethodID sm_long = jenv->GetStaticMethodID(hook_cls, "staticLong", "()J");
    TEST_CHECK(sm_long != nullptr);
    TEST_CHECK(jenv->CallStaticLongMethod(hook_cls, sm_long) == 9876543210LL);

    jmethodID sm_float = jenv->GetStaticMethodID(hook_cls, "staticFloat", "()F");
    TEST_CHECK(sm_float != nullptr);
    {
        jvalue args[1]{};
        auto fn = load_jni_fn<call_static_float_a_fn>(
            (void *)jenv->functions->CallStaticFloatMethodA);
        uint32_t bits = fn(jenv, hook_cls, sm_float, args);
        float got = 0.0f;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 1.5f) < 1e-5f);
    }

    jmethodID sm_double = jenv->GetStaticMethodID(hook_cls, "staticDouble", "()D");
    TEST_CHECK(sm_double != nullptr);
    {
        jvalue args[1]{};
        auto fn = load_jni_fn<call_static_double_a_fn>(
            (void *)jenv->functions->CallStaticDoubleMethodA);
        uint64_t bits = fn(jenv, hook_cls, sm_double, args);
        double got = 0.0;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 2.75) < 1e-9);
    }

    jmethodID sm_str = jenv->GetStaticMethodID(hook_cls, "staticString",
                                               "()Ljava/lang/String;");
    TEST_CHECK(sm_str != nullptr);
    {
        auto s = (jstring)jenv->CallStaticObjectMethod(hook_cls, sm_str);
        TEST_CHECK(s != nullptr);
        const char *cs = jenv->GetStringUTFChars(s, nullptr);
        TEST_CHECK(cs != nullptr && std::strcmp(cs, "static str") == 0);
        jenv->ReleaseStringUTFChars(s, cs);
    }

    /* Instance fields. */
    jfieldID f_int = jenv->GetFieldID(dm_cls, "talosFieldInt", "I");
    TEST_CHECK(f_int != nullptr);
    TEST_CHECK(jenv->GetIntField(dm, f_int) == 7);
    jenv->SetIntField(dm, f_int, 99);
    TEST_CHECK(jenv->GetIntField(dm, f_int) == 99);

    jfieldID f_float = jenv->GetFieldID(dm_cls, "talosFieldFloat", "F");
    TEST_CHECK(f_float != nullptr);
    {
        auto get_ff = load_jni_fn<get_float_field_fn>((void *)jenv->functions->GetFloatField);
        auto set_ff = load_jni_fn<set_float_field_fn>((void *)jenv->functions->SetFloatField);
        uint32_t bits = get_ff(jenv, dm, f_float);
        float got = 0.0f;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 1.25f) < 1e-5f);
        float target = 4.5f;
        uint32_t target_bits = 0;
        std::memcpy(&target_bits, &target, sizeof(target_bits));
        set_ff(jenv, dm, f_float, target_bits);
        bits = get_ff(jenv, dm, f_float);
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - target) < 1e-5f);
    }

    jfieldID f_str = jenv->GetFieldID(dm_cls, "talosFieldStr", "Ljava/lang/String;");
    TEST_CHECK(f_str != nullptr);
    {
        auto s = (jstring)jenv->GetObjectField(dm, f_str);
        TEST_CHECK(s != nullptr);
        const char *cs = jenv->GetStringUTFChars(s, nullptr);
        TEST_CHECK(cs != nullptr && std::strcmp(cs, "field str") == 0);
        jenv->ReleaseStringUTFChars(s, cs);

        jstring ns = jenv->NewStringUTF("changed");
        jenv->SetObjectField(dm, f_str, ns);
        auto s2 = (jstring)jenv->GetObjectField(dm, f_str);
        TEST_CHECK(s2 != nullptr);
        const char *cs2 = jenv->GetStringUTFChars(s2, nullptr);
        TEST_CHECK(cs2 != nullptr && std::strcmp(cs2, "changed") == 0);
        jenv->ReleaseStringUTFChars(s2, cs2);
    }

    /* Static fields. */
    jfieldID sf_int = jenv->GetStaticFieldID(hook_cls, "talosStaticInt", "I");
    TEST_CHECK(sf_int != nullptr);
    TEST_CHECK(jenv->GetStaticIntField(hook_cls, sf_int) == 55);
    jenv->SetStaticIntField(hook_cls, sf_int, 77);
    TEST_CHECK(jenv->GetStaticIntField(hook_cls, sf_int) == 77);

    jfieldID sf_bool = jenv->GetStaticFieldID(hook_cls, "talosStaticBool", "Z");
    TEST_CHECK(sf_bool != nullptr);
    TEST_CHECK(jenv->GetStaticBooleanField(hook_cls, sf_bool) == JNI_TRUE);
    jenv->SetStaticBooleanField(hook_cls, sf_bool, JNI_FALSE);
    TEST_CHECK(jenv->GetStaticBooleanField(hook_cls, sf_bool) == JNI_FALSE);

    /* Probe tracing: unimplemented members are recorded and deduplicated. */
    jclass unc = jenv->FindClass("com/example/Unimplemented");
    TEST_CHECK(unc != nullptr);
    TEST_CHECK(jenv->GetMethodID(unc, "doThing", "(II)V") != nullptr);
    TEST_CHECK(jenv->GetMethodID(unc, "doThing", "(II)V") != nullptr);
    TEST_CHECK(jenv->GetMethodID(unc, "matchRet", "(Ljava/lang/String;I)I") != nullptr);
    TEST_CHECK(jenv->GetStaticMethodID(unc, "staticProbe", "()I") != nullptr);
    TEST_CHECK(jenv->GetFieldID(unc, "probeField", "I") != nullptr);
    TEST_CHECK(jenv->GetStaticFieldID(unc, "probeStaticField", "Z") != nullptr);

    TEST_CHECK(talos_jni_trace_flush_to_file() == 0);
    std::string generated = read_file(gen_ini);
    TEST_CHECK(generated.find("# talos.ini - starter config generated") != std::string::npos);
    TEST_CHECK(generated.find("[app]") != std::string::npos);
    TEST_CHECK(generated.find("package = \"com.test.gen\"") != std::string::npos);
    TEST_CHECK(generated.find("activity = \"com.test.gen.MainActivity\"") != std::string::npos);
    TEST_CHECK(generated.find("[paths]") != std::string::npos);
    TEST_CHECK(generated.find("apk = \"" + apk_path + "\"") != std::string::npos);
    TEST_CHECK(generated.find("[jni.deny]") != std::string::npos);
    TEST_CHECK(generated.find("[jni.hooks]") != std::string::npos);
    TEST_CHECK(generated.find("# com/example/Unimplemented#doThing(II)V = log") !=
               std::string::npos);
    TEST_CHECK(generated.find("# static com/example/Unimplemented#staticProbe()I = log") !=
               std::string::npos);
    TEST_CHECK(generated.find("# field com/example/Unimplemented#probeField:I = log") !=
               std::string::npos);
    TEST_CHECK(generated.find("# static_field com/example/Unimplemented#probeStaticField:Z = log") !=
               std::string::npos);
    TEST_CHECK(count_substr(generated, "Unimplemented#doThing(II)V = log") == 1);

    /* Return/param type match adds an argN hint; void-return probes get none. */
    TEST_CHECK(generated.find(
                   "# com/example/Unimplemented#matchRet(Ljava/lang/String;I)I = log ; "
                   "return matches param 2 (arg2)") != std::string::npos);
    TEST_CHECK(generated.find("doThing(II)V = log ;") == std::string::npos);

    /* Generated INI parses back cleanly. */
    talos_config_t gcfg;
    std::memset(&gcfg, 0, sizeof(gcfg));
    TEST_CHECK(talos_config_load(gen_ini.c_str(), &gcfg) == 0);
    TEST_CHECK(std::strcmp(gcfg.package, "com.test.gen") == 0);
    TEST_CHECK(std::strcmp(gcfg.activity, "com.test.gen.MainActivity") == 0);
    TEST_CHECK(std::string(gcfg.apk) == apk_path);
    TEST_CHECK(gcfg.hook_count == 0);
    TEST_CHECK(gcfg.deny_count == 0);
    talos_config_free(&gcfg);

    /* Uncommenting one probe yields a valid hook entry. */
    const std::string pristine = generated;
    const std::string commented = "# com/example/Unimplemented#doThing(II)V = log";
    const std::string uncommented = "com/example/Unimplemented#doThing(II)V = log";
    size_t pos = generated.find(commented);
    TEST_CHECK(pos != std::string::npos);
    generated.replace(pos, commented.size(), uncommented);
    std::string manual_ini = tmp + "/gen_manual.ini";
    write_file(manual_ini, generated);
    talos_config_t mcfg;
    std::memset(&mcfg, 0, sizeof(mcfg));
    TEST_CHECK(talos_config_load(manual_ini.c_str(), &mcfg) == 0);
    TEST_CHECK(mcfg.hook_count == 1);
    TEST_CHECK(mcfg.hooks[0].kind == TALOS_HOOK_METHOD);
    TEST_CHECK(std::strcmp(mcfg.hooks[0].class_name, "com/example/Unimplemented") == 0);
    TEST_CHECK(std::strcmp(mcfg.hooks[0].member_name, "doThing") == 0);
    TEST_CHECK(std::strcmp(mcfg.hooks[0].signature, "(II)V") == 0);
    TEST_CHECK(std::strcmp(mcfg.hooks[0].return_spec, "log") == 0);
    talos_config_free(&mcfg);

    /* Uncommenting a hinted probe still parses; the hint is a value comment. */
    const std::string hinted_commented =
        "# com/example/Unimplemented#matchRet(Ljava/lang/String;I)I = log ; "
        "return matches param 2 (arg2)";
    const std::string hinted_uncommented =
        "com/example/Unimplemented#matchRet(Ljava/lang/String;I)I = log ; "
        "return matches param 2 (arg2)";
    std::string hinted = pristine;
    size_t hpos = hinted.find(hinted_commented);
    TEST_CHECK(hpos != std::string::npos);
    hinted.replace(hpos, hinted_commented.size(), hinted_uncommented);
    std::string hinted_ini = tmp + "/gen_hinted.ini";
    write_file(hinted_ini, hinted);
    talos_config_t hcfg;
    std::memset(&hcfg, 0, sizeof(hcfg));
    TEST_CHECK(talos_config_load(hinted_ini.c_str(), &hcfg) == 0);
    TEST_CHECK(hcfg.hook_count == 1);
    TEST_CHECK(hcfg.hooks[0].kind == TALOS_HOOK_METHOD);
    TEST_CHECK(std::strcmp(hcfg.hooks[0].class_name, "com/example/Unimplemented") == 0);
    TEST_CHECK(std::strcmp(hcfg.hooks[0].member_name, "matchRet") == 0);
    TEST_CHECK(std::strcmp(hcfg.hooks[0].signature, "(Ljava/lang/String;I)I") == 0);
    TEST_CHECK(std::strcmp(hcfg.hooks[0].return_spec, "log") == 0);
    talos_config_free(&hcfg);

    jni_m2_shutdown();
    talos_jni_trace_reset();
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_dynamic_jni_hooks_and_trace_gen\n");
}

static void test_generate_config_write_failure(void) {
    /* /dev/full accepts fopen() but fails on flush with ENOSPC. */
    talos_jni_trace_reset();
    talos_jni_trace_enable("/dev/full", "dummy.apk", "com.test.gen",
                           "com.test.gen.MainActivity");
    int rc = 0;
    std::string err = capture_stderr([&]() {
        rc = talos_jni_trace_flush_to_file();
    });
    TEST_CHECK(rc == -1);
    TEST_CHECK(err.find("[JNI-GEN] FAIL") != std::string::npos);
    TEST_CHECK(err.find("/dev/full") != std::string::npos);
    talos_jni_trace_reset();
    std::printf("[PASS] test_generate_config_write_failure\n");
}

static jint test_override_native_impl(JNIEnv *, jobject) { return 999; }

static void test_hook_replace_native_warns(void) {
    std::string tmp = make_temp_dir("talos_hook_override");
    std::string data_dir = tmp + "/data";

    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.package_name = "com.test.override";
    cfg.activity_class = "com.test.override.MainActivity";
    cfg.frames = 1;
    TEST_CHECK(jni_m2_init(&cfg) == 0);
    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);

    const char *kCls = "com/example/OverrideTarget";
    jclass cls = jenv->FindClass(kCls);
    TEST_CHECK(cls != nullptr);
    JNINativeMethod nm = {const_cast<char *>("overrideMe"),
                          const_cast<char *>("()I"),
                          (void *)&test_override_native_impl};
    TEST_CHECK(jenv->RegisterNatives(cls, &nm, 1) == 0);

    talos_jni_hook_entry_t hook =
        make_hook(TALOS_HOOK_METHOD, kCls, "overrideMe", "()I", "7");
    int installed = -1;
    std::string err = capture_stderr([&]() {
        installed = talos_jni_runtime_register_hooks(
            jnivm::ENV::FromJNIEnv(jenv), &hook, 1);
    });
    TEST_CHECK(installed == 1);
    TEST_CHECK(err.find("[JNI-HOOK] WARN") != std::string::npos);
    TEST_CHECK(err.find("OverrideTarget#overrideMe") != std::string::npos);

    jni_m2_shutdown();
    talos_jni_trace_reset();
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_hook_replace_native_warns\n");
}

/* ------------------------------------------------------------------ */
/* Test 8: argN passthrough return specs                               */
/* ------------------------------------------------------------------ */

static void test_arg_passthrough_return_specs(void) {
    std::string tmp = make_temp_dir("talos_jnigen_arg_test");
    std::string data_dir = tmp + "/data";
    std::string apk_path = tmp + "/arg.apk";
    write_file(apk_path, "dummy apk path");

    const char *kHooks = "com/example/ArgHooks";
    std::vector<talos_jni_hook_entry_t> hooks;
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickInt", "(II)I", "arg2"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickBool", "(IZ)Z", "arg2"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickStr",
                              "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", "arg2"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickObj",
                              "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;", "arg1"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickFloat", "(IF)F", "arg2"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_METHOD, kHooks, "pickOob", "(II)I", "arg3"));
    hooks.push_back(make_hook(TALOS_HOOK_METHOD, "android/util/DisplayMetrics", "pickInstInt",
                              "(II)I", "arg2"));
    hooks.push_back(make_hook(TALOS_HOOK_STATIC_FIELD, kHooks, "argField", "I", "arg1"));

    m2_config_t cfg{};
    cfg.data_dir = data_dir.c_str();
    cfg.apk_path = apk_path.c_str();
    cfg.package_name = "com.test.arg";
    cfg.activity_class = "com.test.arg.MainActivity";
    cfg.frames = 1;
    cfg.jni_hooks = hooks.data();
    cfg.jni_hook_count = hooks.size();

    TEST_CHECK(jni_m2_init(&cfg) == 0);
    JNIEnv *jenv = (JNIEnv *)jni_m2_get_jnienv_softfp();
    TEST_CHECK(jenv != nullptr);

    jclass cls = jenv->FindClass(kHooks);
    TEST_CHECK(cls != nullptr);

    jmethodID m_int = jenv->GetStaticMethodID(cls, "pickInt", "(II)I");
    TEST_CHECK(m_int != nullptr);
    TEST_CHECK(jenv->CallStaticIntMethod(cls, m_int, (jint)7, (jint)42) == 42);

    jmethodID m_bool = jenv->GetStaticMethodID(cls, "pickBool", "(IZ)Z");
    TEST_CHECK(m_bool != nullptr);
    TEST_CHECK(jenv->CallStaticBooleanMethod(cls, m_bool, (jint)1, JNI_TRUE) == JNI_TRUE);
    TEST_CHECK(jenv->CallStaticBooleanMethod(cls, m_bool, (jint)1, JNI_FALSE) == JNI_FALSE);

    jmethodID m_str = jenv->GetStaticMethodID(cls, "pickStr",
                                              "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;");
    TEST_CHECK(m_str != nullptr);
    {
        jstring first = jenv->NewStringUTF("first");
        jstring second = jenv->NewStringUTF("second");
        auto res = (jstring)jenv->CallStaticObjectMethod(cls, m_str, first, second);
        TEST_CHECK(res != nullptr);
        const char *cs = res ? jenv->GetStringUTFChars(res, nullptr) : nullptr;
        TEST_CHECK(cs != nullptr && std::strcmp(cs, "second") == 0);
        if (cs) jenv->ReleaseStringUTFChars(res, cs);
    }

    jmethodID m_obj = jenv->GetStaticMethodID(cls, "pickObj",
                                              "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
    TEST_CHECK(m_obj != nullptr);
    {
        jstring first = jenv->NewStringUTF("first");
        jstring second = jenv->NewStringUTF("second");
        auto res = (jstring)jenv->CallStaticObjectMethod(cls, m_obj, first, second);
        TEST_CHECK(res != nullptr);
        const char *cs = res ? jenv->GetStringUTFChars(res, nullptr) : nullptr;
        TEST_CHECK(cs != nullptr && std::strcmp(cs, "first") == 0);
        if (cs) jenv->ReleaseStringUTFChars(res, cs);
    }

    typedef uint32_t (ABI_SOFTFP *call_static_float_a_fn)(JNIEnv *, jclass, jmethodID, jvalue *);
    jmethodID m_float = jenv->GetStaticMethodID(cls, "pickFloat", "(IF)F");
    TEST_CHECK(m_float != nullptr);
    {
        jvalue args[2]{};
        args[0].i = 3;
        args[1].f = 1.25f;
        auto fn = load_jni_fn<call_static_float_a_fn>(
            (void *)jenv->functions->CallStaticFloatMethodA);
        uint32_t bits = fn(jenv, cls, m_float, args);
        float got = 0.0f;
        std::memcpy(&got, &bits, sizeof(got));
        TEST_CHECK(std::fabs(got - 1.25f) < 1e-5f);
    }

    jmethodID m_oob = jenv->GetStaticMethodID(cls, "pickOob", "(II)I");
    TEST_CHECK(m_oob != nullptr);
    TEST_CHECK(jenv->CallStaticIntMethod(cls, m_oob, (jint)11, (jint)22) == 0);

    /* Instance method: argN excludes `this` and passes the 2nd declared param. */
    jclass dm_cls = jenv->FindClass("android/util/DisplayMetrics");
    TEST_CHECK(dm_cls != nullptr);
    jmethodID dm_ctor = jenv->GetMethodID(dm_cls, "<init>", "()V");
    TEST_CHECK(dm_ctor != nullptr);
    jobject dm = jenv->NewObject(dm_cls, dm_ctor);
    TEST_CHECK(dm != nullptr);
    jmethodID m_inst = jenv->GetMethodID(dm_cls, "pickInstInt", "(II)I");
    TEST_CHECK(m_inst != nullptr);
    TEST_CHECK(jenv->CallIntMethod(dm, m_inst, (jint)7, (jint)42) == 42);

    /* Field hook with argN: warns and returns the type default. */
    jfieldID f_arg = jenv->GetStaticFieldID(cls, "argField", "I");
    TEST_CHECK(f_arg != nullptr);
    TEST_CHECK(jenv->GetStaticIntField(cls, f_arg) == 0);

    jni_m2_shutdown();
    talos_jni_trace_reset();
    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_arg_passthrough_return_specs\n");
}

static void test_prepare_apk_engine_routing(void) {
    std::string tmp = make_temp_dir("talos_apk_engine_routing");
    std::string data = tmp + "/savedata";

    /* (a) SDL APK: descriptor has no boot -> generic "not implemented" rejection. */
    {
        std::string apk = tmp + "/sdl.apk";
        ManifestSpec ms;
        ms.package = "com.test.sdl";
        ms.activity_name = ".SDLActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libSDL2.so", "sdl")});
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        talos_runtime_ctx_t ctx;
        int rc = 0;
        std::string err = capture_stderr([&]() {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 1);
        TEST_CHECK(err.find("[APK] Detected SDL engine \xE2\x80\x94 runtime support not implemented yet.\n") !=
                   std::string::npos);
        talos_runtime_shutdown(&ctx);
    }

    /* (b) NativeActivity APK auto-selects native_activity; manifest activity adopted. */
    {
        std::string apk = tmp + "/native.apk";
        ManifestSpec ms;
        ms.package = "com.test.nativeapp";
        ms.activity_name = "android.app.NativeActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libgame.so", "fake")});
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_NATIVE_ACTIVITY);
        TEST_CHECK(opts.m2.activity_class != nullptr &&
                   std::strcmp(opts.m2.activity_class, "android.app.NativeActivity") == 0);
        TEST_CHECK(ctx.discovered_lib_count == 1);
        talos_runtime_shutdown(&ctx);
    }

    /* (c) Cocos2d-x detection overrides an explicit non-cocos mode (auto_select=1)
     * and logs an [APK] notice about the override. */
    {
        std::string apk = tmp + "/cocos.apk";
        ManifestSpec ms;
        ms.package = "com.test.cocosgame";
        ms.activity_name = ".MainActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libcocos2dcpp.so", "cocos")});
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        opts.m2.runtime_mode = M2_RUNTIME_NATIVE_ACTIVITY;
        opts.runtime_mode_explicit = 1;
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 0);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
        TEST_CHECK(err.find("[APK] WARN: engine detection auto-selected 'cocos2dx', "
                            "overriding explicit runtime_mode 'native_activity'") !=
                   std::string::npos);
        talos_runtime_shutdown(&ctx);
    }

    /* (c2) Default Unity mode is not an explicit selection: Cocos2d-x detection
     * auto-selects without printing the override notice. */
    {
        std::string apk = tmp + "/cocos.apk";
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 0);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
        TEST_CHECK(opts.runtime_mode_explicit == 0);
        TEST_CHECK(err.find("auto-selected") == std::string::npos);
        talos_runtime_shutdown(&ctx);
    }

    /* (d) Unity detection never overrides an explicit mode (auto_select=0). */
    {
        std::string apk = tmp + "/unity.apk";
        ManifestSpec ms;
        ms.package = "com.test.unitygame";
        ms.activity_name = "com.unity3d.player.UnityPlayerActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libunity.so", "unity")});
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        opts.m2.runtime_mode = M2_RUNTIME_COCOS2DX;
        talos_runtime_ctx_t ctx;
        TEST_CHECK(talos_runtime_prepare(&ctx, &opts, nullptr) == 0);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
        talos_runtime_shutdown(&ctx);
    }

    /* (e) Explicit --engine sdl rejected before APK cache extraction: no
     * lib_cache directory or discovered libs are created. */
    {
        std::string apk = tmp + "/sdl_explicit.apk";
        ManifestSpec ms;
        ms.package = "com.test.sdlexplicit";
        ms.activity_name = "com.unity3d.player.UnityPlayerActivity";
        write_test_zip(apk, {zip_store("AndroidManifest.xml", build_axml_manifest(ms)),
                             zip_store("lib/armeabi-v7a/libunity.so", "unity")});
        std::string sdl_data = tmp + "/sdl_savedata";
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        char arg0[] = "talos-loader";
        char arg1[] = "--engine";
        char arg2[] = "sdl";
        char *argv[] = {arg0, arg1, arg2};
        TEST_CHECK(talos_cli_parse(&opts, 3, argv, nullptr) == TALOS_CLI_OK);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = sdl_data.c_str();
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 1);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_SDL);
        TEST_CHECK(err.find("[M2] FAIL: engine 'sdl' has no runtime boot implementation") !=
                   std::string::npos);
        TEST_CHECK(::access(sdl_data.c_str(), F_OK) != 0);
        TEST_CHECK(ctx.discovered_lib_count == 0);
        talos_runtime_shutdown(&ctx);
    }

    /* (f) Explicit INI runtime_mode overridden by Cocos detection logs the notice. */
    {
        std::string apk = tmp + "/cocos.apk";
        std::string ini = tmp + "/cocos_explicit.ini";
        write_file(ini, "[app]\nruntime_mode = native_activity\n");
        talos_cli_options_t opts;
        talos_cli_options_init(&opts, nullptr);
        opts.m2.apk_path = apk.c_str();
        opts.m2.data_dir = data.c_str();
        opts.config_path = ini.c_str();
        talos_runtime_ctx_t ctx;
        int rc = -1;
        std::string err = capture_stderr([&] {
            rc = talos_runtime_prepare(&ctx, &opts, nullptr);
        });
        TEST_CHECK(rc == 0);
        TEST_CHECK(opts.m2.runtime_mode == M2_RUNTIME_COCOS2DX);
        TEST_CHECK(opts.runtime_mode_explicit == 1);
        TEST_CHECK(err.find("[APK] WARN: engine detection auto-selected 'cocos2dx', "
                            "overriding explicit runtime_mode 'native_activity'") !=
                   std::string::npos);
        talos_runtime_shutdown(&ctx);
    }

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_prepare_apk_engine_routing\n");
}

/* ------------------------------------------------------------------ */
/* [input.*] control-mapping INI schema parser                          */
/* ------------------------------------------------------------------ */

static bool input_nearf(float a, float b) {
    return std::fabs(a - b) < 1e-5f;
}

static void input_load_ini(const std::string &tmp, const std::string &text,
                           talos_config_t *cfg, std::string *err_out) {
    std::string path = tmp + "/game.ini";
    write_file(path, text);
    std::memset(cfg, 0, sizeof(*cfg));
    *err_out = capture_stderr([&]() {
        TEST_CHECK(talos_config_load(path.c_str(), cfg) == 0);
    });
}

static bool input_has_warn(const std::string &err, const char *section_key) {
    return err.find(std::string("[CFG] WARN: [input] ") + section_key + ": ") !=
           std::string::npos;
}

static void test_input_config_schema(void) {
    std::string tmp = make_temp_dir("talos_input_cfg");

    /* profile_init defaults */
    m5_control_profile_t def;
    std::memset(&def, 0xAB, sizeof(def));
    talos_input_config_profile_init(&def);
    TEST_CHECK(def.layer_count == 1);
    TEST_CHECK(def.layers[0].name[0] == '\0');
    TEST_CHECK(def.layers[0].button_count == 0);
    TEST_CHECK(def.layers[0].suppress_unmapped == 0);
    TEST_CHECK(def.cursor.enabled == 0);
    TEST_CHECK(def.cursor.start_active == 0);
    TEST_CHECK(def.cursor.hotkey_btn == M5_BTN_NONE);
    TEST_CHECK(def.cursor.hotkey_chord_btn == M5_BTN_NONE);
    TEST_CHECK(def.cursor.stick == M5_STICK_LEFT);
    TEST_CHECK(input_nearf(def.cursor.speed_px_per_sec, M5_DEFAULT_CURSOR_SPEED_PX));
    TEST_CHECK(def.cursor.log_coords == 1);
    TEST_CHECK(def.sensor.accel_enabled == 0);
    TEST_CHECK(def.sensor.gyro_enabled == 0);
    TEST_CHECK(def.sensor.smoothing == 0.0f);
    for (int i = 0; i < M5_MAX_STICKS; i++) {
        TEST_CHECK(def.sticks[i].mode == M5_STICK_PASSTHROUGH);
        TEST_CHECK(input_nearf(def.sticks[i].max_tilt_g, M5_DEFAULT_MAX_TILT_G));
        TEST_CHECK(input_nearf(def.sticks[i].max_rad_s, M5_DEFAULT_MAX_RAD_S));
    }

    /* Example game.ini from the plan contract, end-to-end. */
    const std::string example =
        "[input]\n"
        "a = touch 0.85 0.80          # jump button in corner\n"
        "b = touch 0.15 0.85\n"
        "y = layer_hold aim\n"
        "up = key dpad_up\n"
        "\n"
        "[input.layer.aim]\n"
        "l1 = swipe 0.50 0.80 0.50 0.20 250\n"
        "x = block\n"
        "\n"
        "[input.stick.left]\n"
        "mode = touch_joystick\n"
        "center = 0.20 0.75\n"
        "radius = 0.12 0.12\n"
        "recenter = true\n"
        "\n"
        "[input.stick.right]\n"
        "mode = touch_drag\n"
        "anchor = 0.60 0.50\n"
        "sensitivity = 1.5\n"
        "\n"
        "[input.cursor]\n"
        "hotkey = l3\n"
        "stick = right\n"
        "speed = 240\n"
        "\n"
        "[input.sensors]\n"
        "accel = true\n"
        "smoothing = 0.2\n";
    talos_config_t cfg;
    std::string cfg_err;
    input_load_ini(tmp, example, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    TEST_CHECK(cfg.kv_count == 18);

    m5_control_profile_t prof;
    talos_input_config_profile_init(&prof);
    int applied = -1;
    std::string apply_err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(apply_err.empty());
    TEST_CHECK(applied == 18);

    TEST_CHECK(prof.layer_count == 2);
    const m5_layer_profile_t *base = &prof.layers[0];
    TEST_CHECK(base->name[0] == '\0');
    TEST_CHECK(base->suppress_unmapped == 0);
    TEST_CHECK(base->button_count == 4);
    TEST_CHECK(base->buttons[0].button == M5_BTN_A);
    TEST_CHECK(base->buttons[0].action == M5_BIND_TOUCH);
    TEST_CHECK(input_nearf(base->buttons[0].norm_x, 0.85f));
    TEST_CHECK(input_nearf(base->buttons[0].norm_y, 0.80f));
    TEST_CHECK(base->buttons[1].button == M5_BTN_B);
    TEST_CHECK(base->buttons[1].action == M5_BIND_TOUCH);
    TEST_CHECK(input_nearf(base->buttons[1].norm_x, 0.15f));
    TEST_CHECK(input_nearf(base->buttons[1].norm_y, 0.85f));
    TEST_CHECK(base->buttons[2].button == M5_BTN_Y);
    TEST_CHECK(base->buttons[2].action == M5_BIND_LAYER_HOLD);
    TEST_CHECK(base->buttons[2].target_layer == 1);
    TEST_CHECK(base->buttons[3].button == M5_BTN_UP);
    TEST_CHECK(base->buttons[3].action == M5_BIND_KEY);
    TEST_CHECK(base->buttons[3].keycode == 19);

    const m5_layer_profile_t *aim = &prof.layers[1];
    TEST_CHECK(std::strcmp(aim->name, "aim") == 0);
    TEST_CHECK(aim->button_count == 2);
    TEST_CHECK(aim->buttons[0].button == M5_BTN_L1);
    TEST_CHECK(aim->buttons[0].action == M5_BIND_SWIPE);
    TEST_CHECK(input_nearf(aim->buttons[0].norm_x, 0.50f));
    TEST_CHECK(input_nearf(aim->buttons[0].norm_y, 0.80f));
    TEST_CHECK(input_nearf(aim->buttons[0].norm_x2, 0.50f));
    TEST_CHECK(input_nearf(aim->buttons[0].norm_y2, 0.20f));
    TEST_CHECK(aim->buttons[0].duration_ms == 250);
    TEST_CHECK(aim->buttons[1].button == M5_BTN_X);
    TEST_CHECK(aim->buttons[1].action == M5_BIND_BLOCK);

    const m5_stick_profile_t *ls = &prof.sticks[M5_STICK_LEFT];
    TEST_CHECK(ls->mode == M5_STICK_TOUCH_JOYSTICK);
    TEST_CHECK(input_nearf(ls->center_x, 0.20f));
    TEST_CHECK(input_nearf(ls->center_y, 0.75f));
    TEST_CHECK(input_nearf(ls->radius_x, 0.12f));
    TEST_CHECK(input_nearf(ls->radius_y, 0.12f));
    TEST_CHECK(ls->recenter == 1);
    TEST_CHECK(input_nearf(ls->max_tilt_g, M5_DEFAULT_MAX_TILT_G));
    TEST_CHECK(input_nearf(ls->max_rad_s, M5_DEFAULT_MAX_RAD_S));

    const m5_stick_profile_t *rs = &prof.sticks[M5_STICK_RIGHT];
    TEST_CHECK(rs->mode == M5_STICK_TOUCH_DRAG);
    TEST_CHECK(input_nearf(rs->anchor_x, 0.60f));
    TEST_CHECK(input_nearf(rs->anchor_y, 0.50f));
    TEST_CHECK(input_nearf(rs->sensitivity, 1.5f));
    TEST_CHECK(rs->recenter == 0);
    TEST_CHECK(prof.sticks[M5_STICK_DPAD].mode == M5_STICK_PASSTHROUGH);

    TEST_CHECK(prof.cursor.enabled == 1);
    TEST_CHECK(prof.cursor.start_active == 0);
    TEST_CHECK(prof.cursor.hotkey_btn == M5_BTN_L3);
    TEST_CHECK(prof.cursor.hotkey_chord_btn == M5_BTN_NONE);
    TEST_CHECK(prof.cursor.stick == M5_STICK_RIGHT);
    TEST_CHECK(input_nearf(prof.cursor.speed_px_per_sec, 240.0f));
    TEST_CHECK(prof.cursor.log_coords == 1);

    TEST_CHECK(prof.sensor.accel_enabled == 1);
    TEST_CHECK(prof.sensor.gyro_enabled == 0);
    TEST_CHECK(input_nearf(prof.sensor.smoothing, 0.2f));
    talos_config_free(&cfg);

    /* Duplicate keys last-wins (append order; the engine resolves reverse) and
     * layer order follows first appearance even across interleaved sections. */
    const std::string dup_ini =
        "[input.layer.zeta]\n"
        "a = block\n"
        "[input]\n"
        "a = touch 0.1 0.2\n"
        "a = touch 0.5 0.6\n"
        "[input.layer.alpha]\n"
        "b = key 42\n"
        "[input.layer.zeta]\n"
        "x = passthrough\n"
        "[input.cursor]\n"
        "hotkey = select+x\n"
        "speed = 300\n"
        "[input]\n"
        "a = touch 0.9 0.8\n";
    input_load_ini(tmp, dup_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    apply_err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(apply_err.empty());
    TEST_CHECK(applied == 8);
    TEST_CHECK(prof.layer_count == 3);
    TEST_CHECK(std::strcmp(prof.layers[1].name, "zeta") == 0);
    TEST_CHECK(std::strcmp(prof.layers[2].name, "alpha") == 0);
    TEST_CHECK(prof.layers[0].button_count == 3);
    TEST_CHECK(prof.layers[0].buttons[2].action == M5_BIND_TOUCH);
    TEST_CHECK(input_nearf(prof.layers[0].buttons[2].norm_x, 0.9f));
    TEST_CHECK(input_nearf(prof.layers[0].buttons[2].norm_y, 0.8f));
    TEST_CHECK(prof.layers[1].button_count == 2);
    TEST_CHECK(prof.layers[1].buttons[0].action == M5_BIND_BLOCK);
    TEST_CHECK(prof.layers[1].buttons[1].action == M5_BIND_PASSTHROUGH);
    TEST_CHECK(prof.layers[2].button_count == 1);
    TEST_CHECK(prof.layers[2].buttons[0].button == M5_BTN_B);
    TEST_CHECK(prof.layers[2].buttons[0].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[2].buttons[0].keycode == 42);
    TEST_CHECK(prof.cursor.enabled == 1);
    TEST_CHECK(prof.cursor.hotkey_btn == M5_BTN_SELECT);
    TEST_CHECK(prof.cursor.hotkey_chord_btn == M5_BTN_X);
    TEST_CHECK(input_nearf(prof.cursor.speed_px_per_sec, 300.0f));
    TEST_CHECK(prof.cursor.stick == M5_STICK_LEFT);
    TEST_CHECK(prof.cursor.log_coords == 1);
    talos_config_free(&cfg);

    /* Full option coverage: suppress_unmapped, key aliases, cursor action,
     * layer_toggle target resolution, all stick fields, sensor flags. */
    const std::string full_ini =
        "[input]\n"
        "suppress_unmapped = true\n"
        "guide = cursor\n"
        "back = passthrough\n"
        "start = key back\n"
        "select = key home\n"
        "l2 = layer_toggle extra\n"
        "[input.layer.extra]\n"
        "suppress_unmapped = false\n"
        "a = passthrough\n"
        "[input.stick.right]\n"
        "mode = sensor_accel\n"
        "max_tilt_g = 0.75\n"
        "invert_x = true\n"
        "invert_y = true\n"
        "recenter = false\n"
        "sensitivity = 0.5\n"
        "anchor = 0.4 0.6\n"
        "center = 0.1 0.2\n"
        "radius = 0.3 0.4\n"
        "[input.stick.dpad]\n"
        "mode = sensor_gyro\n"
        "max_rad_s = 3.5\n"
        "invert_x = true\n"
        "[input.stick.left]\n"
        "mode = passthrough\n"
        "recenter = true\n"
        "[input.cursor]\n"
        "hotkey = select+x\n"
        "stick = right\n"
        "start_active = true\n"
        "speed = 2000\n"
        "log_coords = false\n"
        "[input.sensors]\n"
        "accel = true\n"
        "gyro = true\n"
        "smoothing = 1.0\n";
    input_load_ini(tmp, full_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    apply_err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(apply_err.empty());
    TEST_CHECK(applied == 30);
    TEST_CHECK(prof.layer_count == 2);
    TEST_CHECK(prof.layers[0].suppress_unmapped == 1);
    TEST_CHECK(prof.layers[0].button_count == 5);
    TEST_CHECK(prof.layers[0].buttons[0].button == M5_BTN_GUIDE);
    TEST_CHECK(prof.layers[0].buttons[0].action == M5_BIND_CURSOR);
    TEST_CHECK(prof.layers[0].buttons[1].button == M5_BTN_BACK);
    TEST_CHECK(prof.layers[0].buttons[1].action == M5_BIND_PASSTHROUGH);
    TEST_CHECK(prof.layers[0].buttons[2].button == M5_BTN_START);
    TEST_CHECK(prof.layers[0].buttons[2].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[0].buttons[2].keycode == 4);
    TEST_CHECK(prof.layers[0].buttons[3].button == M5_BTN_SELECT);
    TEST_CHECK(prof.layers[0].buttons[3].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[0].buttons[3].keycode == 3);
    TEST_CHECK(prof.layers[0].buttons[4].button == M5_BTN_L2);
    TEST_CHECK(prof.layers[0].buttons[4].action == M5_BIND_LAYER_TOGGLE);
    TEST_CHECK(prof.layers[0].buttons[4].target_layer == 1);
    TEST_CHECK(std::strcmp(prof.layers[1].name, "extra") == 0);
    TEST_CHECK(prof.layers[1].suppress_unmapped == 0);
    TEST_CHECK(prof.layers[1].button_count == 1);
    TEST_CHECK(prof.layers[1].buttons[0].button == M5_BTN_A);
    TEST_CHECK(prof.layers[1].buttons[0].action == M5_BIND_PASSTHROUGH);

    const m5_stick_profile_t *rs2 = &prof.sticks[M5_STICK_RIGHT];
    TEST_CHECK(rs2->mode == M5_STICK_SENSOR_ACCEL);
    TEST_CHECK(input_nearf(rs2->max_tilt_g, 0.75f));
    TEST_CHECK(rs2->invert_x == 1);
    TEST_CHECK(rs2->invert_y == 1);
    TEST_CHECK(rs2->recenter == 0);
    TEST_CHECK(input_nearf(rs2->sensitivity, 0.5f));
    TEST_CHECK(input_nearf(rs2->anchor_x, 0.4f));
    TEST_CHECK(input_nearf(rs2->anchor_y, 0.6f));
    TEST_CHECK(input_nearf(rs2->center_x, 0.1f));
    TEST_CHECK(input_nearf(rs2->center_y, 0.2f));
    TEST_CHECK(input_nearf(rs2->radius_x, 0.3f));
    TEST_CHECK(input_nearf(rs2->radius_y, 0.4f));
    const m5_stick_profile_t *ds = &prof.sticks[M5_STICK_DPAD];
    TEST_CHECK(ds->mode == M5_STICK_SENSOR_GYRO);
    TEST_CHECK(input_nearf(ds->max_rad_s, 3.5f));
    TEST_CHECK(ds->invert_x == 1);
    TEST_CHECK(ds->invert_y == 0);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].mode == M5_STICK_PASSTHROUGH);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].recenter == 1);
    TEST_CHECK(input_nearf(prof.sticks[M5_STICK_LEFT].max_rad_s, M5_DEFAULT_MAX_RAD_S));

    TEST_CHECK(prof.cursor.enabled == 1);
    TEST_CHECK(prof.cursor.start_active == 1);
    TEST_CHECK(prof.cursor.hotkey_btn == M5_BTN_SELECT);
    TEST_CHECK(prof.cursor.hotkey_chord_btn == M5_BTN_X);
    TEST_CHECK(prof.cursor.stick == M5_STICK_RIGHT);
    TEST_CHECK(input_nearf(prof.cursor.speed_px_per_sec, 2000.0f));
    TEST_CHECK(prof.cursor.log_coords == 0);
    TEST_CHECK(prof.sensor.accel_enabled == 1);
    TEST_CHECK(prof.sensor.gyro_enabled == 1);
    TEST_CHECK(input_nearf(prof.sensor.smoothing, 1.0f));
    talos_config_free(&cfg);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_input_config_schema\n");
}

static void test_input_config_validation(void) {
    std::string tmp = make_temp_dir("talos_input_cfg_bad");
    talos_config_t cfg;
    std::string cfg_err;

    const std::string bad_ini =
        "[input]\n"
        "a = banana\n"
        "b = touch 0.5\n"
        "c = block\n"
        "up = touch 1.5 0.5\n"
        "down = touch 0.2 nan\n"
        "left = key 70000\n"
        "right = key run\n"
        "x = swipe 0 0 1 1 0\n"
        "y = layer_hold missing\n"
        "l1 = swipe 0 0 1 1 -5\n"
        "l2 = key 65535\n"
        "l3 = key 0\n"
        "suppress_unmapped = maybe\n"
        "[input.layer.bad name!]\n"
        "a = block\n"
        "[input.stick.left]\n"
        "mode = bogus\n"
        "center = 0.2 1.5\n"
        "sensitivity = nan\n"
        "recenter = maybe\n"
        "[input.stick.weird]\n"
        "mode = touch_joystick\n"
        "[input.cursor]\n"
        "hotkey = banana\n"
        "hotkey = a+a\n"
        "speed = 0\n"
        "speed = 2001\n"
        "stick = dpad\n"
        "start_active = yes\n"
        "log_coords = false\n"
        "[input.sensors]\n"
        "accel = maybe\n"
        "gyro = true\n"
        "smoothing = 1.5\n"
        "[input.unknown]\n"
        "foo = bar\n"
        "[other]\n"
        "z = 1\n";
    input_load_ini(tmp, bad_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    m5_control_profile_t prof;
    talos_input_config_profile_init(&prof);
    int applied = -1;
    std::string err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(applied == 5);
    TEST_CHECK(prof.layer_count == 1);
    TEST_CHECK(prof.layers[0].button_count == 3);
    TEST_CHECK(prof.layers[0].suppress_unmapped == 0);
    TEST_CHECK(prof.layers[0].buttons[0].button == M5_BTN_X);
    TEST_CHECK(prof.layers[0].buttons[0].action == M5_BIND_SWIPE);
    TEST_CHECK(prof.layers[0].buttons[0].duration_ms == 1);
    TEST_CHECK(prof.layers[0].buttons[1].button == M5_BTN_L2);
    TEST_CHECK(prof.layers[0].buttons[1].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[0].buttons[1].keycode == 65535);
    TEST_CHECK(prof.layers[0].buttons[2].button == M5_BTN_L3);
    TEST_CHECK(prof.layers[0].buttons[2].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[0].buttons[2].keycode == 0);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].mode == M5_STICK_PASSTHROUGH);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].center_x == 0.0f);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].sensitivity == 0.0f);
    TEST_CHECK(prof.sticks[M5_STICK_LEFT].recenter == 0);
    TEST_CHECK(prof.cursor.enabled == 1);
    TEST_CHECK(prof.cursor.log_coords == 0);
    TEST_CHECK(prof.cursor.hotkey_btn == M5_BTN_NONE);
    TEST_CHECK(prof.cursor.hotkey_chord_btn == M5_BTN_NONE);
    TEST_CHECK(prof.cursor.stick == M5_STICK_LEFT);
    TEST_CHECK(input_nearf(prof.cursor.speed_px_per_sec, M5_DEFAULT_CURSOR_SPEED_PX));
    TEST_CHECK(prof.cursor.start_active == 0);
    TEST_CHECK(prof.sensor.accel_enabled == 0);
    TEST_CHECK(prof.sensor.gyro_enabled == 1);
    TEST_CHECK(prof.sensor.smoothing == 0.0f);

    TEST_CHECK(input_has_warn(err, "input.a"));
    TEST_CHECK(input_has_warn(err, "input.b"));
    TEST_CHECK(input_has_warn(err, "input.c"));
    TEST_CHECK(input_has_warn(err, "input.up"));
    TEST_CHECK(input_has_warn(err, "input.down"));
    TEST_CHECK(input_has_warn(err, "input.left"));
    TEST_CHECK(input_has_warn(err, "input.right"));
    TEST_CHECK(input_has_warn(err, "input.x"));
    TEST_CHECK(input_has_warn(err, "input.y"));
    TEST_CHECK(input_has_warn(err, "input.l1"));
    TEST_CHECK(!input_has_warn(err, "input.l2"));
    TEST_CHECK(!input_has_warn(err, "input.l3"));
    TEST_CHECK(input_has_warn(err, "input.suppress_unmapped"));
    TEST_CHECK(input_has_warn(err, "input.layer.bad name!.a"));
    TEST_CHECK(input_has_warn(err, "input.stick.left.mode"));
    TEST_CHECK(input_has_warn(err, "input.stick.left.center"));
    TEST_CHECK(input_has_warn(err, "input.stick.left.sensitivity"));
    TEST_CHECK(input_has_warn(err, "input.stick.left.recenter"));
    TEST_CHECK(input_has_warn(err, "input.stick.weird.mode"));
    TEST_CHECK(input_has_warn(err, "input.cursor.hotkey"));
    TEST_CHECK(input_has_warn(err, "input.cursor.speed"));
    TEST_CHECK(input_has_warn(err, "input.cursor.stick"));
    TEST_CHECK(input_has_warn(err, "input.cursor.start_active"));
    TEST_CHECK(!input_has_warn(err, "input.cursor.log_coords"));
    TEST_CHECK(input_has_warn(err, "input.sensors.accel"));
    TEST_CHECK(!input_has_warn(err, "input.sensors.gyro"));
    TEST_CHECK(input_has_warn(err, "input.sensors.smoothing"));
    TEST_CHECK(input_has_warn(err, "input.unknown.foo"));
    TEST_CHECK(err.find("other.z") == std::string::npos);
    TEST_CHECK(err.find("input.l2") == std::string::npos);
    talos_config_free(&cfg);

    /* Invalid layer names rejected; 31-char name accepted. */
    const std::string name_ini =
        "[input.layer.abcdefghijklmnopqrstuvwxyz01234]\n"
        "a = block\n"
        "[input.layer.abcdefghijklmnopqrstuvwxyz012345]\n"
        "a = block\n"
        "[input.layer.]\n"
        "a = block\n"
        "[input.layer.bad.name]\n"
        "a = block\n"
        "[input.layer.bad name]\n"
        "a = block\n";
    input_load_ini(tmp, name_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(applied == 1);
    TEST_CHECK(prof.layer_count == 2);
    TEST_CHECK(std::strcmp(prof.layers[1].name, "abcdefghijklmnopqrstuvwxyz01234") == 0);
    TEST_CHECK(input_has_warn(err, "input.layer.abcdefghijklmnopqrstuvwxyz012345.a"));
    TEST_CHECK(input_has_warn(err, "input.layer..a"));
    TEST_CHECK(input_has_warn(err, "input.layer.bad.name.a"));
    TEST_CHECK(input_has_warn(err, "input.layer.bad name.a"));
    talos_config_free(&cfg);

    /* More than 8 layers: base + 7 named accepted, extras warn and skip. */
    std::string nine_ini;
    for (int i = 1; i <= 9; i++) {
        nine_ini += "[input.layer.l" + std::to_string(i) + "]\n";
        nine_ini += "a = block\n";
    }
    input_load_ini(tmp, nine_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(applied == 7);
    TEST_CHECK(prof.layer_count == M5_MAX_LAYERS);
    TEST_CHECK(std::strcmp(prof.layers[1].name, "l1") == 0);
    TEST_CHECK(std::strcmp(prof.layers[7].name, "l7") == 0);
    TEST_CHECK(input_has_warn(err, "input.layer.l8.a"));
    TEST_CHECK(input_has_warn(err, "input.layer.l9.a"));
    talos_config_free(&cfg);

    /* 32 bindings per layer cap: 33rd warns and is skipped. */
    std::string cap_ini = "[input]\n";
    for (int i = 0; i < 32; i++) cap_ini += "a = block\n";
    cap_ini += "a = touch 0.9 0.9\n";
    input_load_ini(tmp, cap_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(applied == 32);
    TEST_CHECK(prof.layers[0].button_count == M5_MAX_BINDINGS_PER_LAYER);
    TEST_CHECK(prof.layers[0].buttons[31].action == M5_BIND_BLOCK);
    TEST_CHECK(input_has_warn(err, "input.a"));
    TEST_CHECK(err.find("too many bindings") != std::string::npos);
    talos_config_free(&cfg);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_input_config_validation\n");
}

static void test_input_config_limits(void) {
    std::string tmp = make_temp_dir("talos_input_cfg_limits");
    talos_config_t cfg;
    std::string cfg_err;

    TEST_CHECK(TALOS_CFG_MAX_KV == 512);

    /* 512 KV entries fill the store; input entries past the old 256 cap apply. */
    std::string ini512 = "[notes]\n";
    for (int i = 0; i < 510; i++) {
        ini512 += "k" + std::to_string(i) + " = v\n";
    }
    ini512 += "[input]\na = block\nb = key 4\n";
    input_load_ini(tmp, ini512, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    TEST_CHECK(cfg.kv_count == 512);
    m5_control_profile_t prof;
    talos_input_config_profile_init(&prof);
    int applied = -1;
    std::string err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(err.empty());
    TEST_CHECK(applied == 2);
    TEST_CHECK(prof.layers[0].button_count == 2);
    TEST_CHECK(prof.layers[0].buttons[0].button == M5_BTN_A);
    TEST_CHECK(prof.layers[0].buttons[1].button == M5_BTN_B);
    TEST_CHECK(prof.layers[0].buttons[1].action == M5_BIND_KEY);
    TEST_CHECK(prof.layers[0].buttons[1].keycode == 4);
    talos_config_free(&cfg);

    /* Entry 513 is still silently dropped by cfg_store_kv. */
    std::string ini513 = "[notes]\n";
    for (int i = 0; i < 511; i++) {
        ini513 += "k" + std::to_string(i) + " = v\n";
    }
    ini513 += "[input]\na = block\n";
    input_load_ini(tmp, ini513, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    TEST_CHECK(cfg.kv_count == 512);
    talos_config_free(&cfg);

    /* Non-input config: applied count 0, profile byte-identical, no warnings. */
    const std::string other_ini =
        "[notes]\n"
        "foo = bar\n"
        "[other]\n"
        "a = b\n";
    input_load_ini(tmp, other_ini, &cfg, &cfg_err);
    TEST_CHECK(cfg_err.empty());
    talos_input_config_profile_init(&prof);
    m5_control_profile_t before = prof;
    err = capture_stderr([&]() {
        applied = talos_input_config_apply(&cfg, &prof);
    });
    TEST_CHECK(applied == 0);
    TEST_CHECK(err.empty());
    TEST_CHECK(std::memcmp(&before, &prof, sizeof(prof)) == 0);
    TEST_CHECK(talos_input_config_apply(nullptr, &prof) == 0);
    TEST_CHECK(talos_input_config_apply(&cfg, nullptr) == 0);
    TEST_CHECK(std::memcmp(&before, &prof, sizeof(prof)) == 0);

    talos_config_t empty_cfg;
    std::memset(&empty_cfg, 0, sizeof(empty_cfg));
    TEST_CHECK(talos_input_config_apply(&empty_cfg, &prof) == 0);
    TEST_CHECK(std::memcmp(&before, &prof, sizeof(prof)) == 0);
    talos_config_free(&cfg);

    rm_rf_dir(tmp.c_str());
    std::printf("[PASS] test_input_config_limits\n");
}

int main(void) {
    test_talos_zip_and_ndk_asset();
    test_zip_bounds_and_crc();
    test_axml_utf8_and_utf16_manifest();
    test_axml_malformed_manifests();
    test_so_cache_stamp_and_invalidation();
    test_native_lib_cache_integrity();
    test_obb_autodiscovery();
    test_dt_needed_topological_sort();
    test_so_load_table_bounds();
    test_talos_config_ini();
    test_dynamic_jni_hooks_and_trace_gen();
    test_generate_config_write_failure();
    test_hook_replace_native_warns();
    test_arg_passthrough_return_specs();
    test_prepare_apk_engine_routing();
    test_input_config_schema();
    test_input_config_validation();
    test_input_config_limits();
    std::printf("[PASS] test_apk_config: all 18 tests passed\n");
    return 0;
}
