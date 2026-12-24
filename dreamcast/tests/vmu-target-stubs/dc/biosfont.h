#ifndef TEST_BIOSFONT_H
#define TEST_BIOSFONT_H
#include <stdint.h>
typedef enum bfont_vmu_icon {
    BFONT_ICON_VMUICON = 0x05,
    BFONT_ICON_EMBROIDERY = 0x80,
} bfont_vmu_icon_t;
uint8_t *bfont_find_icon(bfont_vmu_icon_t icon);
#endif
