/* cocos_text_m2.cpp - Cocos2d-x 2.x bitmap text rasterizer (stb_truetype).
 *
 * Implements the Java-side Cocos2dxBitmap.createTextBitmap layout semantics
 * (refactor/split/wrap, line height from font ascent+descent, alignment bits,
 * auto/max dimensions) and rasterizes white premultiplied RGBA pixels for the
 * guest nativeInitBitmapDC(width, height, byte[]) callback. */

#include "engines/cocos2dx/cocos_text_m2.hpp"
#include "jni/android_classes_m2.hpp"
#include "loader/talos_zip.h"

#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/stat.h>

namespace {

constexpr int kMaxDim = 4096;
constexpr size_t kMaxPixels = 8u * 1024u * 1024u;
constexpr long kMaxFontFileBytes = 64L * 1024L * 1024L;

const char *const kSystemFonts[] = {
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/truetype/freefont/FreeSans.ttf",
    "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf",
    "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/system/fonts/Roboto-Regular.ttf",
};

struct FontCache {
    std::mutex mtx;
    std::string key;
    std::vector<uint8_t> data;
    stbtt_fontinfo info{};
    bool valid = false;
    std::string logged_fallback_path;
};

FontCache g_font_cache;

bool read_file_bytes(const std::string &path, std::vector<uint8_t> &out) {
    if (path.empty()) return false;
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (st.st_size <= 0 || st.st_size > kMaxFontFileBytes) return false;
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.resize((size_t)st.st_size);
    size_t n = std::fread(out.data(), 1, out.size(), f);
    std::fclose(f);
    if (n != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

bool has_dotdot_component(const std::string &rel) {
    size_t start = 0;
    while (start <= rel.size()) {
        size_t slash = rel.find('/', start);
        size_t end = (slash == std::string::npos) ? rel.size() : slash;
        if (end - start == 2 && rel[start] == '.' && rel[start + 1] == '.') return true;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return false;
}

bool read_asset_bytes(const std::string &rel, std::vector<uint8_t> &out) {
    if (rel.empty() || has_dotdot_component(rel)) return false;
    M2RuntimeState &state = m2_runtime_state();
    if (!state.assets_dir.empty()) {
        std::string path = state.assets_dir + "/" + rel;
        if (read_file_bytes(path, out)) return true;
    }
    if (!state.apk_path.empty()) {
        std::string target = "assets/" + rel;
        talos_zip_t *zip = talos_zip_open(state.apk_path.c_str());
        if (!zip) return false;
        const talos_zip_entry_t *entry = talos_zip_find(zip, target.c_str());
        bool ok = false;
        if (entry) {
            uint8_t *buf = nullptr;
            size_t len = 0;
            if (talos_zip_read_entry(zip, entry, &buf, &len) == 0 && buf && len > 0 &&
                len <= (size_t)kMaxFontFileBytes) {
                out.assign(buf, buf + len);
                ok = true;
            }
            free(buf);
        }
        talos_zip_close(zip);
        return ok;
    }
    return false;
}

bool looks_like_font_file(const std::string &name) {
    if (name.find('/') != std::string::npos) return true;
    auto ends_with_ci = [&](const char *suffix) {
        size_t n = std::strlen(suffix);
        if (name.size() < n) return false;
        for (size_t i = 0; i < n; ++i) {
            char a = name[name.size() - n + i];
            char b = suffix[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
            if (a != b) return false;
        }
        return true;
    };
    return ends_with_ci(".ttf") || ends_with_ci(".ttc");
}

/* Caller holds g_font_cache.mtx. */
stbtt_fontinfo *resolve_font_locked(const std::string &font_name) {
    std::vector<std::string> keys;
    const char *env_font = std::getenv("TALOS_FONT_PATH");
    if (env_font && *env_font) keys.push_back(std::string("env:") + env_font);
    if (looks_like_font_file(font_name)) {
        keys.push_back("asset:" + font_name);
        std::string pref = "fonts/" + font_name;
        if (pref != font_name) keys.push_back("asset:" + pref);
    }
    for (const char *p : kSystemFonts) keys.push_back(std::string("sys:") + p);

    for (const std::string &key : keys) {
        if (g_font_cache.valid && g_font_cache.key == key) return &g_font_cache.info;
        std::vector<uint8_t> data;
        bool loaded = false;
        bool is_fallback = false;
        const char *sys_path = nullptr;
        if (key.compare(0, 4, "env:") == 0) {
            loaded = read_file_bytes(key.substr(4), data);
        } else if (key.compare(0, 6, "asset:") == 0) {
            loaded = read_asset_bytes(key.substr(6), data);
        } else if (key.compare(0, 4, "sys:") == 0) {
            sys_path = key.c_str() + 4;
            loaded = read_file_bytes(sys_path, data);
            is_fallback = true;
        }
        if (!loaded || data.size() < 12) continue;

        int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
        if (offset < 0) continue;
        g_font_cache.key = key;
        g_font_cache.data = std::move(data);
        if (!stbtt_InitFont(&g_font_cache.info, g_font_cache.data.data(), offset)) {
            g_font_cache.valid = false;
            g_font_cache.key.clear();
            g_font_cache.data.clear();
            continue;
        }
        g_font_cache.valid = true;
        if (is_fallback && g_font_cache.logged_fallback_path != sys_path) {
            g_font_cache.logged_fallback_path = sys_path;
            std::printf("[Cocos2dx] Using fallback font \"%s\" for \"%s\"\n",
                        sys_path, font_name.c_str());
        }
        return &g_font_cache.info;
    }

    g_font_cache.valid = false;
    g_font_cache.key.clear();
    g_font_cache.data.clear();
    return nullptr;
}

/* Cocos2dxBitmap.refactorString: empty -> " ", normalize newlines, collapse
 * repeated newlines, turn leading/trailing newline into a space. */
std::string refactor_string(const std::string &in) {
    if (in.empty()) return " ";
    std::string normalized;
    normalized.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\r') {
            if (i + 1 < in.size() && in[i + 1] == '\n') ++i;
            normalized.push_back('\n');
        } else {
            normalized.push_back(in[i]);
        }
    }
    std::string collapsed;
    collapsed.reserve(normalized.size());
    for (char c : normalized) {
        if (c == '\n' && !collapsed.empty() && collapsed.back() == '\n') continue;
        collapsed.push_back(c);
    }
    if (collapsed.empty()) return " ";
    if (collapsed.front() == '\n') collapsed.front() = ' ';
    if (collapsed.back() == '\n') collapsed.back() = ' ';
    return collapsed;
}

std::vector<uint32_t> decode_utf8(const std::string &s) {
    std::vector<uint32_t> out;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char c = (unsigned char)s[i];
        uint32_t cp = 0xFFFD;
        size_t len = 1;
        if (c < 0x80) {
            cp = c;
        } else if ((c & 0xE0) == 0xC0) {
            cp = (uint32_t)(c & 0x1F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = (uint32_t)(c & 0x0F);
            len = 3;
        } else if ((c & 0xF8) == 0xF0) {
            cp = (uint32_t)(c & 0x07);
            len = 4;
        } else {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        if (len > 1) {
            if (i + len > s.size()) {
                out.push_back(0xFFFD);
                break;
            }
            bool ok = true;
            for (size_t k = 1; k < len; ++k) {
                unsigned char cc = (unsigned char)s[i + k];
                if ((cc & 0xC0) != 0x80) {
                    ok = false;
                    break;
                }
                cp = (cp << 6) | (uint32_t)(cc & 0x3F);
            }
            if (!ok) {
                out.push_back(0xFFFD);
                ++i;
                continue;
            }
        }
        out.push_back(cp);
        i += len;
    }
    return out;
}

struct TextShaper {
    const stbtt_fontinfo *font = nullptr;
    float scale = 1.0f;
    int top_neg = 0;
    int height_per_line = 1;

    float advance(uint32_t cp) const {
        int adv = 0;
        int lsb = 0;
        int glyph = stbtt_FindGlyphIndex(font, (int)cp);
        stbtt_GetGlyphHMetrics(font, glyph, &adv, &lsb);
        return (float)adv * scale;
    }

    float measure(const std::vector<uint32_t> &cps) const {
        float w = 0.0f;
        for (uint32_t cp : cps) w += advance(cp);
        return w;
    }
};

/* Greedy wrap equivalent to Cocos2dxBitmap.divideStringWithMaxWidth. */
void wrap_line(const TextShaper &shaper, const std::vector<uint32_t> &cps, int max_width,
               std::vector<std::vector<uint32_t>> &lines) {
    size_t i = 0;
    while (i < cps.size()) {
        float w = 0.0f;
        size_t fit = 0;
        while (i + fit < cps.size()) {
            float cw = shaper.advance(cps[i + fit]);
            if ((int)std::ceil(w + cw) > max_width) break;
            w += cw;
            ++fit;
        }
        if (i + fit >= cps.size()) {
            lines.emplace_back(cps.begin() + (std::ptrdiff_t)i, cps.end());
            return;
        }
        size_t take = 0;
        size_t next = 0;
        if (fit == 0) {
            /* Single codepoint wider than max_width: keep it as its own line. */
            take = 1;
            next = i + 1;
        } else {
            long last_space = -1;
            for (size_t k = fit; k > 0; --k) {
                if (cps[i + k - 1] == ' ') {
                    last_space = (long)(k - 1);
                    break;
                }
            }
            if (last_space > 0) {
                take = (size_t)last_space; /* drop the space at the break */
                next = i + take + 1;
            } else {
                take = fit; /* hard break before the overflowing codepoint */
                next = i + take;
            }
        }
        lines.emplace_back(cps.begin() + (std::ptrdiff_t)i,
                           cps.begin() + (std::ptrdiff_t)(i + take));
        i = next;
        while (i < cps.size() && cps[i] == ' ') ++i; /* skip spaces on continuation line */
    }
}

} /* namespace */

bool talos_cocos_render_text(const std::string &text, const std::string &font_name,
                             int font_size, int alignment, int max_width, int max_height,
                             CocosTextBitmap &out) {
    out.width = 0;
    out.height = 0;
    out.pixels.clear();

    if (font_size < 1) font_size = 1;
    if (max_width < 0) max_width = 0;
    if (max_height < 0) max_height = 0;
    if (font_size > 512) {
        std::fprintf(stderr,
                     "[Cocos2dx] Warning: createTextBitmap: font size %d exceeds cap (512)\n",
                     font_size);
        return false;
    }

    std::lock_guard<std::mutex> lock(g_font_cache.mtx);

    stbtt_fontinfo *font = resolve_font_locked(font_name);
    if (!font) {
        std::fprintf(stderr,
                     "[Cocos2dx] Warning: createTextBitmap: no usable TTF font for \"%s\" (set TALOS_FONT_PATH)\n",
                     font_name.c_str());
        return false;
    }

    TextShaper shaper;
    shaper.font = font;
    shaper.scale = stbtt_ScaleForPixelHeight(font, (float)font_size);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(font, &asc, &desc, &gap);
    shaper.top_neg = (int)std::ceil((float)asc * shaper.scale);
    int desc_px = (int)std::ceil((float)(-desc) * shaper.scale);
    shaper.height_per_line = shaper.top_neg + desc_px;
    if (shaper.height_per_line <= 0) shaper.height_per_line = 1;

    /* Refactor, split on newlines (drop trailing empty tokens), wrap. */
    std::vector<uint32_t> refactored = decode_utf8(refactor_string(text));
    std::vector<std::vector<uint32_t>> raw_lines;
    {
        std::vector<uint32_t> cur;
        for (uint32_t cp : refactored) {
            if (cp == '\n') {
                raw_lines.push_back(cur);
                cur.clear();
            } else {
                cur.push_back(cp);
            }
        }
        raw_lines.push_back(cur);
        while (!raw_lines.empty() && raw_lines.back().empty()) raw_lines.pop_back();
        if (raw_lines.empty()) raw_lines.push_back(std::vector<uint32_t>{' '});
    }

    const int max_lines =
        (max_height > 0 && shaper.height_per_line > 0) ? (max_height / shaper.height_per_line) : 0;

    std::vector<std::vector<uint32_t>> lines;
    for (const auto &raw : raw_lines) {
        if (max_lines > 0 && (int)lines.size() >= max_lines) break;
        if (max_width > 0) {
            std::vector<std::vector<uint32_t>> wrapped;
            wrap_line(shaper, raw, max_width, wrapped);
            for (auto &wl : wrapped) {
                if (max_lines > 0 && (int)lines.size() >= max_lines) break;
                lines.push_back(std::move(wl));
            }
        } else {
            lines.push_back(raw);
        }
    }
    if (lines.empty()) lines.push_back(std::vector<uint32_t>{' '});

    int max_line_width = 0;
    for (const auto &line : lines) {
        int lw = (int)std::ceil(shaper.measure(line));
        if (lw > max_line_width) max_line_width = lw;
    }
    const int total_height = shaper.height_per_line * (int)lines.size();
    const int width = (max_width == 0) ? max_line_width : max_width;
    const int height = (max_height == 0) ? total_height : max_height;
    if (width <= 0 || height <= 0) {
        std::fprintf(stderr,
                     "[Cocos2dx] Warning: createTextBitmap: empty bitmap (%dx%d)\n",
                     width, height);
        return false;
    }
    if (width > kMaxDim || height > kMaxDim ||
        (size_t)width * (size_t)height > kMaxPixels) {
        std::fprintf(stderr,
                     "[Cocos2dx] Warning: createTextBitmap: bitmap %dx%d exceeds caps\n",
                     width, height);
        return false;
    }

    const int h_align = alignment & 15;
    const int v_align = (alignment >> 4) & 15;
    int extra_y = 0;
    if (height > total_height) {
        if (v_align == 2) {
            extra_y = height - total_height;
        } else if (v_align == 3) {
            extra_y = (height - total_height) / 2;
        }
    }

    out.width = width;
    out.height = height;
    out.pixels.assign((size_t)width * (size_t)height * 4u, 0);

    for (size_t li = 0; li < lines.size(); ++li) {
        const std::vector<uint32_t> &line = lines[li];
        const int line_w = (int)std::ceil(shaper.measure(line));
        int x0 = 0;
        if (h_align == 2) {
            x0 = width - line_w;
        } else if (h_align == 3) {
            x0 = (width - line_w) / 2;
        }
        const int by = shaper.top_neg + extra_y + (int)li * shaper.height_per_line;
        int pen_x = x0;
        for (uint32_t cp : line) {
            int gw = 0, gh = 0, xoff = 0, yoff = 0;
            unsigned char *glyph = stbtt_GetCodepointBitmap(
                font, shaper.scale, shaper.scale, (int)cp, &gw, &gh, &xoff, &yoff);
            if (glyph) {
                int gx = pen_x + xoff;
                int gy = by + yoff;
                for (int row = 0; row < gh; ++row) {
                    int dy = gy + row;
                    if (dy < 0 || dy >= height) continue;
                    for (int col = 0; col < gw; ++col) {
                        int dx = gx + col;
                        if (dx < 0 || dx >= width) continue;
                        int cov = glyph[row * gw + col];
                        if (!cov) continue;
                        uint8_t *px = &out.pixels[((size_t)dy * (size_t)width + (size_t)dx) * 4u];
                        int na = (int)px[3] + cov;
                        if (na > 255) na = 255;
                        px[0] = px[1] = px[2] = px[3] = (uint8_t)na;
                    }
                }
                stbtt_FreeBitmap(glyph, nullptr);
            }
            int adv = 0, lsb = 0;
            int glyph_index = stbtt_FindGlyphIndex(font, (int)cp);
            stbtt_GetGlyphHMetrics(font, glyph_index, &adv, &lsb);
            pen_x += (int)std::lround((float)adv * shaper.scale);
        }
    }
    return true;
}
