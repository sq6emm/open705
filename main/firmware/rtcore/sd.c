/* open705 product firmware - SD card (PRODUCT_FW_PLAN 4.1 step 5). main/bootloader/core/sdhi.c + main/bootloader/core/diskio.c + FatFs, unchanged.
 * M0 only mounts and looks: nothing is written to the card. Settings do not live on the card (owner decision D3,
 * docs/API.md 6): \OPEN705\RADIO.CFG is an optional export / import file and is only noted here when present. */
#include "rt.h"
#include "fatfs/ff.h"

int sd_mounted;
int sd_cfg_present;                         /* \OPEN705\RADIO.CFG exists (import offered from M1) */
static FATFS fs;

static int sd_mount_(void)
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
int sd_mount(void)
{
    int r = sd_mount_();
    (void)sd_card_poll();                   /* (v91) the card-detect events up to here are not news for sd_poll */
    return r;
}

/* v91 (:8099 rehearsal, v89 / v90: a card pulled and pushed in while the firmware ran - every write failed until a reset): the card comes
 * back unpowered (idle state, default speed), so it needs the whole sd_init (CMD0 .. CMD3, 4-bit, the high-speed switch, the clock) and a
 * new f_mount; the old volume, the open read file (its fast-seek table) and a running `sd put2` belong to the card that went. As the
 * bootloader's sd_poll (main/bootloader/core/main.c): any card-detect event or the level gone -> everything dropped WITHOUT card I/O;
 * inserted -> 300 ms without a new event (contact bounce), then sd_mount again. A card that fails is tried again only after the next
 * insertion. Main loop only (rtcore_poll), never inside a FatFs call. */
#define SD_SETTLE_MS 300u
static int sd_want;
static uint32_t sd_ins_t;
uint32_t sd_swaps;                          /* (tests) removals seen */
void sdput_card_gone(void);                 /* rtcore/sdput.c */
void sd_file_changed(void);
static void sd_file_drop(void);
void sd_poll(void)
{
    int ev = sd_card_poll();
    if ((ev & (SD_EV_REMOVED | SD_EV_INSERTED)) || (sd_ready && !(ev & SD_EV_PRESENT))) {
        if (sd_ready || sd_mounted) {
            sdput_card_gone(); rec_card_gone();   /* (issue 7: the recorder drops its file, no I/O) */
            sd_file_drop();
            if (sd_mounted) f_mount(0, "", 0);
            sd_mounted = 0; sd_cfg_present = 0; sd_gone(); sd_swaps++;
            log_printf("sd: card removed - unmounted");
        }
        sd_want = 0;
    }
    if (ev & SD_EV_INSERTED) { sd_want = 1; sd_ins_t = ms_now(); }
    if (sd_want && !(ev & SD_EV_PRESENT)) sd_want = 0;
    if (sd_want && ms_now() - sd_ins_t >= SD_SETTLE_MS) {
        sd_want = 0;
        log_printf("sd: card inserted - mounting");
        sd_mount();
        sd_file_changed();                  /* (a reader caching a file - app/map.c - opens it again) */
    }
}

/* 20261218 (API 0.9 addition, api.h api_file_read / api_file_size): read-only access for the application (the offline maps). One file is kept
 * open (the map pack is read tile by tile); a different path closes it first. Nothing is ever written. */
static FIL sd_rf; static char sd_rf_path[64]; static int sd_rf_open;
uint32_t sd_file_reads, sd_file_bytes;
/* 20261221v89: fast seek. Without it every f_lseek backwards (each index probe of app/map.c after a tile read) walked the file's FAT chain
 * from its first cluster: 1.06 GB in 32 KiB clusters = up to 32768 FAT entries (256 FAT sector reads) a seek. The open file gets a
 * cluster link map (FatFs CLMT, FF_USE_FASTSEEK = 1 in this build only): built once at open by one walk of the chain, then a seek is a table
 * lookup and no FAT sector is read again. 2 + 2 x fragments entries: 1 KiB = 127 fragments (a card filled by `sd put` = 1 fragment,
 * rtcore/sdput.c allocates the file contiguously). A file in more fragments than that is read the old way (logged). */
static DWORD sd_clmt[256];
uint32_t sd_clmt_frags;                     /* (tests) fragments of the open file's map, 0 = no fast seek */
int sd_put_busy(const char *path);          /* rtcore/sdput.c: 1 = that file is being written now */
void sd_file_close(void) { if (sd_rf_open) f_close(&sd_rf); sd_rf_open = 0; sd_rf_path[0] = 0; sd_clmt_frags = 0; }
static int sd_rf_changed;                   /* (v89) a file was written / deleted (rtcore/sdput.c): the next size query answers -4 once, so a
                                             * reader that compares sizes (app/map.c) reopens even when the new file has the same size */
void sd_file_changed(void) { sd_rf_changed = 1; }
static void sd_file_drop(void) { sd_rf_open = 0; sd_rf_path[0] = 0; sd_clmt_frags = 0; sd_rf_changed = 1; }   /* (v91) the card is gone: no FatFs call */
int sd_file_read(const char *path, uint32_t off, void *buf, uint32_t n, uint32_t *size)
{
    UINT got = 0;
    int i;
    if (!sd_mounted) return -1;
    if (size && sd_rf_changed) { sd_rf_changed = 0; return -4; }
    if (sd_put_busy(path)) return -2;       /* (v89: half written - the map sees no pack until `sd put` is done) */
    for (i = 0; path[i] && path[i] == sd_rf_path[i]; i++) { }
    if (!sd_rf_open || path[i] || sd_rf_path[i]) {
        if (sd_rf_open) { f_close(&sd_rf); sd_rf_open = 0; }
        for (i = 0; path[i] && i < (int)sizeof sd_rf_path - 1; i++) sd_rf_path[i] = path[i];
        sd_rf_path[i] = 0;
        if (path[i] || f_open(&sd_rf, sd_rf_path, FA_READ) != FR_OK) { sd_rf_path[0] = 0; return -2; }
        sd_rf_open = 1;
        sd_clmt[0] = sizeof sd_clmt / sizeof sd_clmt[0]; sd_rf.cltbl = sd_clmt; sd_clmt_frags = 0;
        if (f_size(&sd_rf) == 0) sd_rf.cltbl = 0;
        else if (f_lseek(&sd_rf, CREATE_LINKMAP) == FR_OK) sd_clmt_frags = (sd_clmt[0] - 1) / 2;
        else { sd_rf.cltbl = 0; log_printf("sd: %s: more than %u fragments - no fast seek", sd_rf_path, (unsigned)(sizeof sd_clmt / sizeof sd_clmt[0] - 2) / 2); }
        if (sd_clmt_frags && f_size(&sd_rf) > 1048576u) log_printf("sd: %s: %u MiB, fast seek (%u fragment%s)", sd_rf_path, (unsigned)(f_size(&sd_rf) >> 20), sd_clmt_frags, sd_clmt_frags == 1 ? "" : "s");
    }
    if (size) { *size = (uint32_t)f_size(&sd_rf); return 0; }
    if (f_lseek(&sd_rf, off) != FR_OK || f_read(&sd_rf, buf, n, &got) != FR_OK) { f_close(&sd_rf); sd_rf_open = 0; sd_rf_path[0] = 0; return -3; }
    sd_file_reads++; sd_file_bytes += got;
    return (int)got;
}

/* 20261224 (rtcore/ota.c): the card's free space WITHOUT scanning the FAT - f_getfree counts the whole FAT when the volume's free count is
 * not known (seconds on a big card: a main-loop stall, as f_expand in v89). 1 = *kb is the FSINFO / running count, 0 = not known (the
 * download then finds a full card by its write failing), -1 = no card. */
int sd_free_kb(uint32_t *kb)
{
    if (!sd_mounted) return -1;
    if (fs.free_clst == 0xFFFFFFFFu || fs.free_clst > fs.n_fatent - 2u) return 0;
    *kb = (uint32_t)((uint64_t)fs.free_clst * fs.csize / 2u);
    return 1;
}
