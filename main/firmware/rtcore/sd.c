/* open705 product firmware - SD card (PRODUCT_FW_PLAN 4.1 step 5). main/bootloader/core/sdhi.c + main/bootloader/core/diskio.c + FatFs, unchanged.
 * M0 only mounts and looks: nothing is written to the card. Settings do not live on the card (owner decision D3,
 * docs/API.md 6): \OPEN705\RADIO.CFG is an optional export / import file and is only noted here when present. */
#include "rt.h"
#include "fatfs/ff.h"

int sd_mounted;
int sd_cfg_present;                         /* \OPEN705\RADIO.CFG exists (import offered from M1) */
static FATFS fs;

int sd_mount(void)
{
    FILINFO fi;
    int r = sd_init();
    if (r) {
        if (!(REG16(0xE804E01Cu) & 0x0020u)) { log_printf("sd: no card in the slot"); return 1; }    /* SD_INFO1 card-detect */
        log_printf("sd: init failed step %d (%08x)", -r, sd_err_info);
        return r;
    }
    log_printf("sd: card ok, %u sectors (%u MiB)", sd_sectors(), sd_sectors() / 2048);
    if (f_mount(&fs, "", 1) != FR_OK) { log_printf("sd: FAT mount failed (FAT32 only)"); return -100; }
    sd_mounted = 1;
    sd_cfg_present = f_stat("/OPEN705/RADIO.CFG", &fi) == FR_OK;
    if (f_stat("/OPEN705/MAPS", &fi) != FR_OK) { f_mkdir("/OPEN705"); f_mkdir("/OPEN705/MAPS"); }   /* v86: the APRS map's folder (\OPEN705\MAPS\MAP.PAK, app/map.c), so a
                                                                                                   * pack can be copied there (the bootloader's `sd put` makes no folders) */
    /* (M4: no WLAN.TXT / BT.TXT any more - owner decision D1: WLAN and Bluetooth are set in the MENU, settings store) */
    log_printf("sd: mounted; \\OPEN705\\RADIO.CFG %s", sd_cfg_present ? "present (optional import, not read in M0)" : "absent");
    {   extern int (*api_file_hook)(const char *, uint32_t, void *, uint32_t, uint32_t *);
        int sd_file_read(const char *path, uint32_t off, void *buf, uint32_t n, uint32_t *size);
        api_file_hook = sd_file_read; }
    return 0;
}

/* 20261218 (API 0.9 addition, api.h api_file_read / api_file_size): read-only access for the application (the offline maps). One file is kept
 * open (the map pack is read tile by tile); a different path closes it first. Nothing is ever written. */
static FIL sd_rf; static char sd_rf_path[64]; static int sd_rf_open;
uint32_t sd_file_reads, sd_file_bytes;
int sd_file_read(const char *path, uint32_t off, void *buf, uint32_t n, uint32_t *size)
{
    UINT got = 0;
    int i;
    if (!sd_mounted) return -1;
    for (i = 0; path[i] && path[i] == sd_rf_path[i]; i++) { }
    if (!sd_rf_open || path[i] || sd_rf_path[i]) {
        if (sd_rf_open) { f_close(&sd_rf); sd_rf_open = 0; }
        for (i = 0; path[i] && i < (int)sizeof sd_rf_path - 1; i++) sd_rf_path[i] = path[i];
        sd_rf_path[i] = 0;
        if (path[i] || f_open(&sd_rf, sd_rf_path, FA_READ) != FR_OK) { sd_rf_path[0] = 0; return -2; }
        sd_rf_open = 1;
    }
    if (size) { *size = (uint32_t)f_size(&sd_rf); return 0; }
    if (f_lseek(&sd_rf, off) != FR_OK || f_read(&sd_rf, buf, n, &got) != FR_OK) { f_close(&sd_rf); sd_rf_open = 0; sd_rf_path[0] = 0; return -3; }
    sd_file_reads++; sd_file_bytes += got;
    return (int)got;
}
