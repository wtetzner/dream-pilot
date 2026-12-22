#include "gdrom_command.h"

#include <dc/g1ata.h>
#include <kos/thread.h>

struct gdrom_request {
    cd_cmd_code_t command;
    void *params;
    gdc_cmd_hnd_t handle;
    cd_cmd_chk_t response;
    cd_cmd_chk_status_t status;
};

static int submit_command(void *arg) {
    struct gdrom_request *request = arg;
    request->handle = syscall_gdrom_send_command(request->command, request->params);
    syscall_gdrom_exec_server();
    return request->handle != 0;
}

static void check_command(struct gdrom_request *request) {
    syscall_gdrom_exec_server();
    request->response = syscall_gdrom_check_command(request->handle, &request->status);
}

static int command_complete(void *arg) {
    struct gdrom_request *request = arg;
    check_command(request);
    return request->response != CD_CMD_BUSY && request->response != CD_CMD_PROCESSING;
}

static int abort_complete(void *arg) {
    struct gdrom_request *request = arg;
    check_command(request);
    return request->response == CD_CMD_COMPLETED || request->response == CD_CMD_NOT_FOUND ||
           request->response == CD_CMD_FAILED;
}

/* The caller already owns the G1 semaphore. In the pinned version of KOS,
   cdrom_exec_cmd_timed() calls cdrom_abort_cmd() while holding this semaphore;
   that abort path waits on the same semaphore again for non-DMA commands.
   Poll and recover under the original lock so we can return on a timeout. */
static void abort_command(struct gdrom_request *request) {
    syscall_gdrom_abort_command(request->handle);
    if(!thd_poll(abort_complete, request, 1000)) {
        syscall_gdrom_reset();
        syscall_gdrom_init();
    }
}

int gdrom_command(cd_cmd_code_t command, void *params, uint32_t timeout_ms) {
    /* Streaming/DMA commands use separate KOS state and completion handling. */
    if((command != CD_CMD_INIT && command != CD_CMD_GETTOC2 && command != CD_CMD_PIOREAD) ||
       !timeout_ms || g1_ata_mutex_lock() != 0)
        return ERR_SYS;

    struct gdrom_request request = { .command = command, .params = params };
    int result = ERR_SYS;
    if(!thd_poll(submit_command, &request, 10) || request.handle <= 0)
        goto done;

    /* Keep stack parameters and read buffers valid until the command is done
       or the BIOS command queue has been aborted/reset. */
    if(!thd_poll(command_complete, &request, timeout_ms)) {
        abort_command(&request);
        result = ERR_TIMEOUT;
    } else if(request.response == CD_CMD_COMPLETED) {
        result = ERR_OK;
    } else if(request.response == CD_CMD_NOT_FOUND) {
        result = ERR_NO_ACTIVE;
    } else if(request.response == CD_CMD_FAILED) {
        if(request.status.err1 == 2)
            result = ERR_NO_DISC;
        else if(request.status.err1 == 6)
            result = ERR_DISC_CHG;
    } else {
        /* None of the supported commands should leave an active stream. */
        abort_command(&request);
        result = ERR_TIMEOUT;
    }

done:
    g1_ata_mutex_unlock();
    return result;
}
