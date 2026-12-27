#ifndef DC_FLASHROM_H
#define DC_FLASHROM_H
#define FLASHROM_PT_SYSTEM 0
#define FLASHROM_REGION_UNKNOWN 0
#define FLASHROM_REGION_JAPAN 1
#define FLASHROM_REGION_US 2
#define FLASHROM_REGION_EUROPE 3
int flashrom_info(int part, int *start_out, int *size_out);
int flashrom_read(int offset, void *buffer_out, int bytes);
int flashrom_get_region(void);
#endif
