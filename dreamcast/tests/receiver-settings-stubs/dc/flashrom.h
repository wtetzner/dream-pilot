#ifndef TEST_FLASHROM_H
#define TEST_FLASHROM_H
#define FLASHROM_PT_SETTINGS 3
#define FLASHROM_PT_BLOCK_1 2
#define FLASHROM_B1_SYSCFG 5
#define FLASHROM_B1_IP_SETTINGS 0xE0
#define FLASHROM_ISP_DHCP 1
int flashrom_info(int part, int *start_out, int *size_out);
int flashrom_read(int offset, void *buffer_out, int bytes);
int flashrom_write(int offset, void *buffer, int bytes);
int flashrom_delete(int offset);
#endif
