/* open705 bootloader - FatFs disk glue (single drive = SD card on SDHI0) */
#include "svc.h"
#include "fatfs/ff.h"
#include "fatfs/diskio.h"

DSTATUS disk_status(BYTE pdrv) { (void)pdrv; return sd_ready ? 0 : STA_NOINIT; }
DSTATUS disk_initialize(BYTE pdrv) { (void)pdrv; return sd_ready ? 0 : STA_NOINIT; }
uint32_t fs_deadline;            /* armed by every f_xxx() call (fsg.h) */
int fs_timed_out;                /* latched: the SD side is dead for this session */
int in_disk_io;

/* every sector transfer: refuse after the deadline, and keep LED / USB / key sampling alive
 * (bg_poll does not start flash work while in_disk_io is set) */
static int io_gate(void)
{
    if (fs_timed_out) return -1;
    if (fs_deadline && (int32_t)(ms_now() - fs_deadline) > 0) { fs_timed_out = 1; return -1; }
    in_disk_io++; bg_poll(); in_disk_io--;
    return 0;
}
DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    if (io_gate()) return RES_ERROR;
    return sd_read((uint32_t)sector, buff, count) ? RES_ERROR : RES_OK;
}
DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    (void)pdrv;
    if (io_gate()) return RES_ERROR;
    return sd_write((uint32_t)sector, buff, count) ? RES_ERROR : RES_OK;
}
DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    (void)pdrv;
    switch (cmd) {
    case CTRL_SYNC: return RES_OK;
    case GET_SECTOR_COUNT: *(LBA_t *)buff = sd_sectors(); return RES_OK;
    case GET_SECTOR_SIZE: *(WORD *)buff = 512; return RES_OK;
    case GET_BLOCK_SIZE: *(DWORD *)buff = 1; return RES_OK;
    }
    return RES_PARERR;
}
DWORD get_fattime(void) { return ((DWORD)(2026 - 1980) << 25) | (11u << 21) | (19u << 16); }   /* no RTC use */
