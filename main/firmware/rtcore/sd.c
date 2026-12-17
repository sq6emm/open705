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
    /* (M4: no WLAN.TXT / BT.TXT any more - owner decision D1: WLAN and Bluetooth are set in the MENU, settings store) */
    log_printf("sd: mounted; \\OPEN705\\RADIO.CFG %s", sd_cfg_present ? "present (optional import, not read in M0)" : "absent");
    return 0;
}
