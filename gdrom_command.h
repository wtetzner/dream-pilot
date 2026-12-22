#ifndef GDROM_COMMAND_H
#define GDROM_COMMAND_H

#include <dc/cdrom.h>

/* Synchronous, non-streaming GD-ROM commands used by the disc launcher.
   Returns a KOS ERR_* code. A processing timeout aborts the active command
   (resetting the BIOS drive state if the abort does not finish). The caller
   must not assume its selected image is still mounted after ERR_TIMEOUT. */
int gdrom_command(cd_cmd_code_t command, void *params, uint32_t timeout_ms);

#endif
