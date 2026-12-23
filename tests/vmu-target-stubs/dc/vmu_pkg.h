#ifndef TEST_VMU_PKG_H
#define TEST_VMU_PKG_H
#include <stdint.h>
#define VMUPKG_EC_NONE 0
#define VMUPKG_EC_16BIT 1
#define VMUPKG_EC_256COL 2
#define VMUPKG_EC_16COL 3
typedef struct {
    char desc_short[16], desc_long[32], app_id[16];
    uint16_t icon_cnt, icon_anim_speed, eyecatch_type, crc;
    uint32_t data_len;
    uint8_t reserved[20];
    uint16_t icon_pal[16];
} vmu_hdr_t;
_Static_assert(sizeof(vmu_hdr_t) == 128, "VMS header size");
#endif
