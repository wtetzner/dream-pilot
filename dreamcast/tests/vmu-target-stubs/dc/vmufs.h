#ifndef TEST_VMUFS_H
#define TEST_VMUFS_H
#include <stdint.h>
#define VMU_BLOCK_SIZE 512
#define VMU_FILENAME_SIZE 12
#define VMU_FAT_UNALLOCATED 0xfffc
#define VMU_FAT_LAST_IN_FILE 0xfffa
#define VMU_FILE_DATA 0x33
#define VMU_FILE_GAME 0xcc
#define VMU_FILE_COPYABLE 0x00
#define VMU_FILE_PROTECTED 0xff
typedef struct {
    uint8_t cent, year, month, day, hour, min, sec, dow;
} vmu_timestamp_t;
typedef struct {
    uint8_t magic[16], use_custom, custom_color[4], pad1[27];
    vmu_timestamp_t timestamp;
    uint8_t pad2[8], unk1[6];
    uint16_t fat_loc, fat_size, dir_loc, dir_size, icon_shape, blk_cnt;
    uint8_t unk2[430];
} vmu_root_t;
typedef struct {
    uint8_t filetype, copyprotect;
    uint16_t firstblk;
    char filename[VMU_FILENAME_SIZE];
    vmu_timestamp_t timestamp;
    uint16_t filesize, hdroff;
    uint8_t dirty, pad1[3];
} vmu_dir_t;
_Static_assert(sizeof(vmu_root_t) == VMU_BLOCK_SIZE, "VMU root size");
_Static_assert(sizeof(vmu_dir_t) == 32, "VMU directory entry size");
void vmufs_dir_fill_time(vmu_dir_t *entry);
int vmufs_mutex_lock(void);
void vmufs_mutex_unlock(void);
#endif
