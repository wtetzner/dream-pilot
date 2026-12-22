#ifndef MOCK_CDROM_H
#define MOCK_CDROM_H

#include <stdint.h>
#include <stddef.h>

typedef enum {
    CD_CMD_PIOREAD = 16,
    CD_CMD_DMAREAD = 17,
    CD_CMD_GETTOC2 = 19,
    CD_CMD_INIT = 24,
} cd_cmd_code_t;

typedef int32_t gdc_cmd_hnd_t;
typedef enum {
    CD_CMD_FAILED = -1,
    CD_CMD_NOT_FOUND = 0,
    CD_CMD_PROCESSING = 1,
    CD_CMD_COMPLETED = 2,
    CD_CMD_STREAMING = 3,
    CD_CMD_BUSY = 4
} cd_cmd_chk_t;

typedef struct {
    int32_t err1, err2;
    size_t size;
    int ata;
} cd_cmd_chk_status_t;

enum {
    ERR_OK = 0,
    ERR_NO_DISC = 1,
    ERR_DISC_CHG = 2,
    ERR_SYS = 3,
    ERR_ABORTED = 4,
    ERR_NO_ACTIVE = 5,
    ERR_TIMEOUT = 6,
};

gdc_cmd_hnd_t syscall_gdrom_send_command(cd_cmd_code_t command, void *params);
void syscall_gdrom_exec_server(void);
cd_cmd_chk_t syscall_gdrom_check_command(gdc_cmd_hnd_t handle, cd_cmd_chk_status_t *status);
int syscall_gdrom_abort_command(gdc_cmd_hnd_t handle);
void syscall_gdrom_reset(void);
void syscall_gdrom_init(void);

#endif
