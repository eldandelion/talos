#ifndef TALOS_JNI_COCOS_TEXT_M2_HPP
#define TALOS_JNI_COCOS_TEXT_M2_HPP

#include <cstdint>
#include <string>
#include <vector>

/* Rasterized bitmap text output for Cocos2dxBitmap.createTextBitmap.
 * pixels is width*height*4 bytes of premultiplied RGBA (white text:
 * every channel equals the glyph coverage alpha). */
struct CocosTextBitmap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> pixels; /* width*height*4, premultiplied RGBA, white text */
};

/* Render text using Cocos2d-x 2.x bitmap text layout (alignment low nibble:
 * 1 left/2 right/3 center; high nibble: 1 top/2 bottom/3 center; max_width /
 * max_height of 0 mean auto-size). Returns false (with a stderr warning) when
 * no usable TTF font can be resolved or dimensions exceed safety caps. */
bool talos_cocos_render_text(const std::string &text, const std::string &font_name,
                             int font_size, int alignment, int max_width, int max_height,
                             CocosTextBitmap &out);

#endif /* TALOS_JNI_COCOS_TEXT_M2_HPP */
