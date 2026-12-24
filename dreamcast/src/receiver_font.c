#include "receiver_font.h"

#include <limits.h>
#include <stdbool.h>

#define FRAME_WIDTH 640
#define FRAME_HEIGHT 480

struct font_glyph {
    uint16_t offset;
    uint8_t width, height, advance;
    int8_t left, top;
};

#include "receiver_font_data.h"

struct font {
    const uint8_t *alpha;
    const struct font_glyph *glyphs;
    int baseline;
};

static const struct font fonts[] = {
    [UI_FONT_SMALL] = {small_alpha, small_glyphs, 14},
    [UI_FONT_BODY] = {body_alpha, body_glyphs, 17},
    [UI_FONT_TITLE] = {title_alpha, title_glyphs, 25},
};

static const struct font *get_font(enum receiver_font_size size)
{
    if ((unsigned)size >= sizeof(fonts) / sizeof(fonts[0]))
        size = UI_FONT_BODY;
    return &fonts[size];
}

/* Consume a complete UTF-8 sequence, or one byte of malformed input. */
static unsigned next_codepoint(const char **str)
{
    const unsigned char *bytes = (const unsigned char *)*str;
    unsigned code = bytes[0];
    unsigned length = 1;
    if (code >= 0xc2 && code <= 0xdf)
        length = 2;
    else if (code >= 0xe0 && code <= 0xef)
        length = 3;
    else if (code >= 0xf0 && code <= 0xf4)
        length = 4;
    else if (code >= 0x80)
        code = '?';
    *str += 1;
    if (length == 1)
        return code;

    code &= (1u << (7 - length)) - 1;
    for (unsigned i = 1; i < length; ++i) {
        if ((bytes[i] & 0xc0) != 0x80)
            return '?';
        code = (code << 6) | (bytes[i] & 0x3f);
    }
    if ((length == 3 && code < 0x800) ||
        (length == 4 && code < 0x10000) ||
        (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff)
        return '?';
    *str += length - 1;
    return code;
}

static unsigned glyph_index(unsigned code)
{
    static const uint16_t extra[] = {
        0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
    };
    if (code >= 0x20 && code <= 0x7e)
        return code - 0x20;
    if (code >= 0xa0 && code <= 0xff)
        return 95 + code - 0xa0;
    for (unsigned i = 0; i < sizeof(extra) / sizeof(extra[0]); ++i) {
        if (code == extra[i])
            return 191 + i;
    }
    return '?' - 0x20;
}

int receiver_font_width(enum receiver_font_size size, const char *str)
{
    const struct font *font = get_font(size);
    int width = 0;
    while (str && *str) {
        int advance = font->glyphs[glyph_index(next_codepoint(&str))].advance;
        if (width > INT_MAX - advance)
            return INT_MAX;
        width += advance;
    }
    return width;
}

static uint16_t blend(uint16_t background, uint16_t color, unsigned alpha)
{
    unsigned inverse = 15 - alpha;
    unsigned red = ((background >> 11) * inverse + (color >> 11) * alpha + 7) / 15;
    unsigned green = (((background >> 5) & 63) * inverse + ((color >> 5) & 63) * alpha + 7) / 15;
    unsigned blue = ((background & 31) * inverse + (color & 31) * alpha + 7) / 15;
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

static void draw_glyph(uint16_t *pixels, const struct font *font,
                       const struct font_glyph *glyph, int64_t pen_x, int y,
                       int left, int right, uint16_t color)
{
    int64_t glyph_x = pen_x + glyph->left;
    int64_t glyph_y = (int64_t)y + font->baseline - glyph->top;
    if (glyph_x >= right || glyph_x + glyph->width <= left ||
        glyph_y >= FRAME_HEIGHT || glyph_y + glyph->height <= 0)
        return;

    /* Clip once per glyph so the per-pixel loop only uses small integers. */
    int x0 = glyph_x < left ? left - (int)glyph_x : 0;
    int x1 = glyph_x + glyph->width > right ? right - (int)glyph_x : glyph->width;
    int y0 = glyph_y < 0 ? -(int)glyph_y : 0;
    int y1 = glyph_y + glyph->height > FRAME_HEIGHT ? FRAME_HEIGHT - (int)glyph_y : glyph->height;
    const uint8_t *alpha_data = font->alpha + glyph->offset;
    for (int row = y0; row < y1; ++row) {
        unsigned dest_offset = ((int)glyph_y + row) * FRAME_WIDTH + ((int)glyph_x + x0);
        uint16_t *dest = pixels + dest_offset;
        for (int col = x0; col < x1; ++col, ++dest) {
            unsigned index = row * glyph->width + col;
            unsigned byte = alpha_data[index / 2];
            unsigned alpha = (index & 1) ? byte & 15 : byte >> 4;
            if (alpha == 15)
                *dest = color;
            else if (alpha)
                *dest = blend(*dest, color, alpha);
        }
    }
}

void receiver_font_text(uint16_t *pixels, int x, int y, int max_width,
                        enum receiver_font_size size, uint16_t color, const char *str)
{
    int64_t end = (int64_t)x + max_width;
    if (!pixels || !str || max_width <= 0 || end <= 0 || x >= FRAME_WIDTH)
        return;
    int left = x >= 0 ? x : 0;
    int right = end < FRAME_WIDTH ? (int)end : FRAME_WIDTH;
    const struct font *font = get_font(size);
    const struct font_glyph *ellipsis = &font->glyphs[glyph_index(0x2026)];
    bool truncated = receiver_font_width(size, str) > max_width;
    bool use_ellipsis = truncated && max_width >= ellipsis->advance;
    int limit = max_width - (use_ellipsis ? ellipsis->advance : 0);
    int used = 0;

    while (*str) {
        const struct font_glyph *glyph = &font->glyphs[glyph_index(next_codepoint(&str))];
        if (use_ellipsis && glyph->advance > limit - used)
            break;
        int64_t pen = (int64_t)x + used;
        if (pen >= right || used >= limit)
            break;
        draw_glyph(pixels, font, glyph, pen, y, left, right, color);
        if (glyph->advance > limit - used)
            break;
        used += glyph->advance;
    }
    if (use_ellipsis)
        draw_glyph(pixels, font, ellipsis, (int64_t)x + used, y, left, right, color);
}
