#include "gdrom_command.h"

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

struct mock_drive {
    cd_cmd_code_t command;
    void *params;
    gdc_cmd_hnd_t handle;
    unsigned submit_busy;
    unsigned check_busy;
    unsigned abort_busy;
    cd_cmd_chk_t response;
    cd_cmd_chk_t abort_response;
    int sense;
    bool lock_failure;
    bool locked;
    bool active;
    bool aborting;
    unsigned submissions;
    unsigned checks;
    unsigned aborts;
    unsigned resets;
    unsigned inits;
    unsigned unlocks;
};
static struct mock_drive drive;
static uint32_t params;

int g1_ata_mutex_lock(void) {
    assert(!drive.locked);
    if(drive.lock_failure)
        return -1;
    drive.locked = true;
    return 0;
}

int g1_ata_mutex_unlock(void) {
    assert(drive.locked && !drive.active);
    drive.locked = false;
    ++drive.unlocks;
    return 0;
}

gdc_cmd_hnd_t syscall_gdrom_send_command(cd_cmd_code_t command, void *arguments) {
    assert(drive.locked && !drive.active);
    assert(command == drive.command && arguments == drive.params);
    ++drive.submissions;
    if(drive.submit_busy) {
        --drive.submit_busy;
        return 0;
    }
    if(drive.handle > 0)
        drive.active = true;
    return drive.handle;
}

void syscall_gdrom_exec_server(void) {
    assert(drive.locked);
}

cd_cmd_chk_t syscall_gdrom_check_command(gdc_cmd_hnd_t handle, cd_cmd_chk_status_t *status) {
    assert(drive.locked && drive.active && handle == drive.handle);
    ++drive.checks;
    if(drive.aborting) {
        if(drive.abort_busy) {
            --drive.abort_busy;
            return CD_CMD_PROCESSING;
        }
        if(drive.abort_response != CD_CMD_BUSY && drive.abort_response != CD_CMD_PROCESSING &&
           drive.abort_response != CD_CMD_STREAMING)
            drive.active = false;
        return drive.abort_response;
    }
    if(drive.check_busy) {
        --drive.check_busy;
        return drive.check_busy % 2 ? CD_CMD_BUSY : CD_CMD_PROCESSING;
    }
    status->err1 = drive.sense;
    if(drive.response != CD_CMD_BUSY && drive.response != CD_CMD_PROCESSING &&
       drive.response != CD_CMD_STREAMING)
        drive.active = false;
    return drive.response;
}

int syscall_gdrom_abort_command(gdc_cmd_hnd_t handle) {
    assert(drive.locked && drive.active && handle == drive.handle);
    ++drive.aborts;
    drive.aborting = true;
    return 0;
}

void syscall_gdrom_reset(void) {
    assert(drive.locked && drive.active);
    ++drive.resets;
    drive.active = false;
}

void syscall_gdrom_init(void) {
    assert(drive.locked && !drive.active && drive.resets > drive.inits);
    ++drive.inits;
}

int thd_poll(int (*callback)(void *), void *data, unsigned long timeout_ms) {
    assert(drive.locked && timeout_ms > 0);
    for(unsigned long i = 0; i < timeout_ms; ++i) {
        int result = callback(data);
        if(result)
            return result;
    }
    return 0;
}

static void setup(cd_cmd_code_t command) {
    memset(&drive, 0, sizeof(drive));
    drive.command = command;
    drive.params = &params;
    drive.handle = 37;
    drive.response = CD_CMD_COMPLETED;
    drive.abort_response = CD_CMD_COMPLETED;
}

int main(void) {
    setup(CD_CMD_INIT);
    drive.submit_busy = 2;
    drive.check_busy = 4;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_OK);
    assert(drive.submissions == 3 && drive.checks == 5 && drive.unlocks == 1 && drive.aborts == 0);

    /* No obtained handle: never accidentally use a timeout error code as a request ID. */
    setup(CD_CMD_INIT);
    drive.submit_busy = 15;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_SYS);
    assert(drive.submissions == 10 && drive.checks == 0 && drive.unlocks == 1 && drive.aborts == 0);
    setup(CD_CMD_INIT);
    drive.handle = -1;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_SYS);
    assert(drive.submissions == 1 && drive.checks == 0 && drive.unlocks == 1);

    /* Preserve the KOS error mapping, including media change for mount retries. */
    setup(CD_CMD_INIT);
    drive.response = CD_CMD_FAILED;
    drive.sense = 2;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_NO_DISC);
    assert(drive.unlocks == 1 && !drive.aborts);
    setup(CD_CMD_INIT);
    drive.response = CD_CMD_FAILED;
    drive.sense = 6;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_DISC_CHG);
    assert(drive.unlocks == 1 && !drive.aborts);
    setup(CD_CMD_GETTOC2);
    drive.response = CD_CMD_NOT_FOUND;
    assert(gdrom_command(CD_CMD_GETTOC2, &params, 5) == ERR_NO_ACTIVE);
    assert(drive.unlocks == 1 && !drive.aborts);

    /* Timeout in a PIO read: wait for abort without taking the lock twice. */
    setup(CD_CMD_PIOREAD);
    drive.check_busy = 20;
    drive.abort_busy = 2;
    assert(gdrom_command(CD_CMD_PIOREAD, &params, 5) == ERR_TIMEOUT);
    assert(drive.aborts == 1 && drive.resets == 0 && drive.inits == 0 && drive.unlocks == 1);
    assert(drive.checks == 8);

    /* A stuck abort is recovered by resetting/reinitializing before unlocking. */
    setup(CD_CMD_GETTOC2);
    drive.response = CD_CMD_PROCESSING;
    drive.abort_response = CD_CMD_PROCESSING;
    assert(gdrom_command(CD_CMD_GETTOC2, &params, 5) == ERR_TIMEOUT);
    assert(drive.aborts == 1 && drive.resets == 1 && drive.inits == 1 && drive.unlocks == 1);
    assert(drive.checks == 1005);

    /* A streaming response must never leave a pending command owned by a returned stack frame. */
    setup(CD_CMD_PIOREAD);
    drive.response = CD_CMD_STREAMING;
    drive.abort_response = CD_CMD_FAILED;
    assert(gdrom_command(CD_CMD_PIOREAD, &params, 5) == ERR_TIMEOUT);
    assert(drive.aborts == 1 && !drive.resets && drive.unlocks == 1);

    setup(CD_CMD_DMAREAD);
    assert(gdrom_command(CD_CMD_DMAREAD, &params, 5) == ERR_SYS);
    assert(!drive.locked && !drive.unlocks && !drive.submissions);
    setup(CD_CMD_INIT);
    assert(gdrom_command(CD_CMD_INIT, &params, 0) == ERR_SYS);
    assert(!drive.locked && !drive.unlocks && !drive.submissions);
    drive.lock_failure = true;
    assert(gdrom_command(CD_CMD_INIT, &params, 5) == ERR_SYS);
    assert(!drive.locked && !drive.unlocks && !drive.submissions);

    puts("GD-ROM command tests passed");
}
