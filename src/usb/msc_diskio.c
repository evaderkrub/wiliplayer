// src/usb/msc_diskio.c — FatFs diskio over the vendored usbmsc block driver
// (third_party/usbmsc): polled, self-recovering, ~1.1 MiB/s. Single drive.
#include "ff.h"
#include "diskio.h"
#include "usb_msc.h"

DSTATUS disk_status(BYTE pdrv) {
    return (pdrv == 0 && usb_msc_ready()) ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0) return RES_PARERR;
    msc_result_t r = usb_msc_read((uint32_t)sector, (uint32_t)count, buff);
    if (r == MSC_MEDIA_ERROR)   // UNIT ATTENTION after an internal recovery
        r = usb_msc_read((uint32_t)sector, (uint32_t)count, buff);
    return r == MSC_OK ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (pdrv != 0) return RES_PARERR;
    if (!usb_msc_ready()) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:        return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)buff = usb_msc_block_count(); return RES_OK;
    case GET_SECTOR_SIZE:  *(WORD *)buff = (WORD)usb_msc_block_size(); return RES_OK;
    case GET_BLOCK_SIZE:   *(DWORD *)buff = 1; return RES_OK;
    }
    return RES_PARERR;
}
