#ifndef DC_CDROM_H
#define DC_CDROM_H
#define ERR_OK 0
#define CD_CDROM 0x10
#define CD_CDROM_XA 0x20
#define CD_GDROM 0x80
int cdrom_get_status(int *status, int *disc_type);
#endif
