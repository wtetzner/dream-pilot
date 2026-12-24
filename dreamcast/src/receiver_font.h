#ifndef RECEIVER_FONT_H
#define RECEIVER_FONT_H

#include <stdint.h>

/* Proportional anti-aliased font drawn into a 640x480 RGB565 framebuffer.
   Input is UTF-8. Rendering clips to the requested width and the framebuffer. */
enum receiver_font_size {
    UI_FONT_SMALL,
    UI_FONT_BODY,
    UI_FONT_TITLE,
};

int receiver_font_width(enum receiver_font_size size, const char *str);
void receiver_font_text(uint16_t *pixels, int x, int y, int max_width,
                        enum receiver_font_size size, uint16_t color, const char *str);

#endif
