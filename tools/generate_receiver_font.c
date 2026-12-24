/* Regenerate the embedded font from Iced 0.14.0's FiraSans-Regular.ttf.
 * cc -O2 -o /tmp/generate_receiver_font tools/generate_receiver_font.c $(pkg-config --cflags --libs freetype2)
 * /tmp/generate_receiver_font /path/to/FiraSans-Regular.ttf > dreamcast/src/receiver_font_data.h
 * The font data remains under the SIL Open Font License (see dreamcast/src/receiver_font.LICENSE).
 */
#include <ft2build.h>
#include FT_FREETYPE_H

#include <stdio.h>
#include <stdlib.h>

static const unsigned sizes[] = {14, 17, 25};
static const char *const names[] = {"small", "body", "title"};
static const unsigned extra[] = {
    0x2013, 0x2014, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2026,
};

enum { ASCII_COUNT = 95, LATIN_COUNT = 96,
       GLYPH_COUNT = ASCII_COUNT + LATIN_COUNT + sizeof(extra) / sizeof(extra[0]) };

static unsigned codepoint(unsigned i)
{
    if (i < ASCII_COUNT)
        return i + 0x20;
    if (i < ASCII_COUNT + LATIN_COUNT)
        return i - ASCII_COUNT + 0xa0;
    return extra[i - ASCII_COUNT - LATIN_COUNT];
}

static void generate_size(FT_Face face, unsigned size, const char *name)
{
    unsigned offset = 0;
    unsigned columns = 0;
    unsigned alpha_pair = 0;
    struct {
        unsigned offset, width, height, advance;
        int left, top;
    } glyphs[GLYPH_COUNT];

    if (FT_Set_Pixel_Sizes(face, 0, size))
        exit(EXIT_FAILURE);
    printf("static const uint8_t %s_alpha[] = {\n", name);
    for (unsigned i = 0; i < GLYPH_COUNT; ++i) {
        unsigned cp = codepoint(i);
        if (FT_Load_Char(face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL))
            exit(EXIT_FAILURE);
        const FT_GlyphSlot glyph = face->glyph;
        const FT_Bitmap *bitmap = &glyph->bitmap;
        unsigned count = 0;
        if (bitmap->pixel_mode != FT_PIXEL_MODE_GRAY || bitmap->pitch < 0 ||
            offset >= 65536u || bitmap->width >= 256u || bitmap->rows >= 256u ||
            glyph->advance.x < 0 || glyph->advance.x >= 256u * 64u)
            exit(EXIT_FAILURE);
        glyphs[i].offset = offset;
        glyphs[i].width = bitmap->width;
        glyphs[i].height = bitmap->rows;
        glyphs[i].advance = (unsigned)(glyph->advance.x + 32) / 64;
        glyphs[i].left = glyph->bitmap_left;
        glyphs[i].top = glyph->bitmap_top;
        for (unsigned y = 0; y < bitmap->rows; ++y) {
            for (unsigned x = 0; x < bitmap->width; ++x) {
                unsigned gray = bitmap->buffer[y * bitmap->pitch + x];
                unsigned nibble = (gray * 15 + 127) / 255;
                if ((count++ & 1) == 0) {
                    alpha_pair = nibble << 4;
                    if (count != bitmap->width * bitmap->rows)
                        continue;
                } else {
                    alpha_pair |= nibble;
                }
                if (columns == 0)
                    printf("   ");
                printf(" 0x%02x,", alpha_pair);
                if (++columns == 12) {
                    putchar('\n');
                    columns = 0;
                }
                ++offset;
            }
        }
    }
    if (columns != 0)
        putchar('\n');
    printf("};\n\nstatic const struct font_glyph %s_glyphs[] = {\n", name);
    for (unsigned i = 0; i < GLYPH_COUNT; ++i) {
        printf("    { %5u, %2u, %2u, %2u, %3d, %2d }, /* U+%04X */\n",
               glyphs[i].offset, glyphs[i].width, glyphs[i].height,
               glyphs[i].advance, glyphs[i].left, glyphs[i].top, codepoint(i));
    }
    printf("};\n\n");
}

int main(int argc, char **argv)
{
    FT_Library library;
    FT_Face face;
    if (argc != 2) {
        fprintf(stderr, "Usage: %s FiraSans-Regular.ttf\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (FT_Init_FreeType(&library) || FT_New_Face(library, argv[1], 0, &face)) {
        fprintf(stderr, "Could not load font: %s\n", argv[1]);
        return EXIT_FAILURE;
    }
    puts("/* Generated bitmap subset from Fira Sans Regular 4.203.\n"
         " * See receiver_font.LICENSE and tools/generate_receiver_font.c.\n"
         " * SPDX-License-Identifier: OFL-1.1\n"
         " */\n");
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
        generate_size(face, sizes[i], names[i]);
    FT_Done_Face(face);
    FT_Done_FreeType(library);
    return EXIT_SUCCESS;
}
