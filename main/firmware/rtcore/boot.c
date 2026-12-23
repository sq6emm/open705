/* open705 product firmware - the bootloader's service block and confirm() (docs/BOOTLOADER.md "Confirmation
 * contract", bootloader 0.2; PRODUCT_FW_PLAN 4.1 step 7).
 *
 * At entry r1 = 0x20004000 = service block: "O705BLSV", u32 version (1), u32 attempt (0xFFFFFFFF = not counted),
 * u32 streak, u32 confirm (address of `int confirm(void)`, ARM), u32 bl_version, char text[32], CRC-32 of the 60 bytes
 * before it. The block is READ once at start (copied out); nothing in 0x20000000-0x20004FFF is ever written.
 *
 * Policy (differs from diag, which confirms at once): confirm() is called ONCE, from the main loop, after the loop has
 * run for CONFIRM_AFTER_MS = 2 s - independent of the RF chain. A fault or a watchdog reset before that is a failed
 * start; three in a row and the bootloader shows its menu (the safety net). Nothing else uses the SPI flash
 * controller in this image, so the call never meets a flash access of ours. */
#include "rt.h"

uint32_t boot_r1;
int bl_confirm_result = -100;
uint32_t bl_version, bl_attempt, bl_streak;
char bl_text[33];
static uint32_t confirm_fn;                 /* 0 = no valid block: nothing to call */
static uint8_t called;

struct svblock { char magic[8]; uint32_t version, attempt, streak, confirm, bl_version; char text[32]; uint32_t crc; };

int boot_block_read(void)
{
    const struct svblock *b = (const struct svblock *)boot_r1;
    static const char mg[8] = { 'O', '7', '0', '5', 'B', 'L', 'S', 'V' };
    if (boot_r1 != 0x20004000u) { log_printf("boot: no service block (r1 = %08x): started by the monitor, nothing to confirm", boot_r1); return 0; }
    for (int i = 0; i < 8; i++) if (b->magic[i] != mg[i]) { log_printf("boot: no service block magic at %08x", boot_r1); return 0; }
    if (b->version != 1 || crc32_upd(0, b, 60) != b->crc || b->confirm < 0x20004000u || b->confirm > 0x20004FFCu || (b->confirm & 3)) {
        log_printf("boot: service block invalid (version %u, crc %s, confirm %08x)", b->version, crc32_upd(0, b, 60) == b->crc ? "ok" : "BAD", b->confirm);
        return 0;
    }
    for (int i = 0; i < 32; i++) bl_text[i] = (b->text[i] >= 0x20 && b->text[i] < 0x7F) ? b->text[i] : 0;
    bl_text[32] = 0;
    bl_version = b->bl_version; bl_attempt = b->attempt; bl_streak = b->streak; confirm_fn = b->confirm;
    log_printf("boot: bootloader %s (%x), start %u, %u unconfirmed before", bl_text, bl_version, bl_attempt, bl_streak);
    bl_family_read();
    return 1;
}

/* 2026-12-22 (owner: the Japan band plan is the default on radios installed from the JA packages): the FAMILY of the bootloader that started
 * this image. The product firmware is one binary for EU and JA; what differs on a J radio is the bootloader: the JA packages carry the
 * J-keyed build (tools/blrekey.py), whose ICOM ID block (body +0x40, main/bootloader/core/start.S icom_id) holds the J family's model key,
 * and the bootloader, the installer, blupdate and Restore ICOM all refuse anything keyed for the other family (docs/REGIONS.md 4). The
 * bootloader runs from its RAM image at 0x20005000 (main/bootloader/core/link.ld) and hands over from there (r1 = the service block), so
 * its ID block is still in RAM at the hand-over: read ONCE here, at the start, before anything (the module arena 0x20010000.. is above it)
 * may reuse that RAM; nothing is written. Recognised only when the service block was valid, the descriptor "O705BL" is at +0x60 and the
 * version text starts "SX4075 V"; then the model key at +0x40 is compared with the two family keys (RE data = format bytes, the same
 * constants as tools/icom_format.py ID_HDR / ID_HDR_J; no ICOM code). Anything else (no block, another loader, a foreign key, the emulator
 * without a bootloader image): 0 = unknown, and the default band plan stays IARU R1. */
char bl_family;                             /* 'E', 'J' or 0 = unknown */
#define BL_IMG 0x20005000u
void bl_family_read(void)
{
    static const char kE[16] = { 'J','E','B','A','8','8','I','P','1','B','Q','A','Y','3','A','V' };
    static const char kJ[16] = { 'Q','7','0','R','B','T','X','T','F','U','Z','0','L','T','F','2' };
    static const char tag[8] = { 'S','X','4','0','7','5',' ','V' }, mg[6] = { 'O','7','0','5','B','L' };
    const volatile char *b = (const volatile char *)BL_IMG;
    int e = 1, j = 1, t = 1;
    bl_family = 0;
    for (int i = 0; i < 6; i++) if (b[0x60 + i] != mg[i]) t = 0;
    for (int i = 0; i < 8; i++) if (b[0x50 + i] != tag[i]) t = 0;
    for (int i = 0; i < 16; i++) { if (b[0x40 + i] != kE[i]) e = 0; if (b[0x40 + i] != kJ[i]) j = 0; }
    if (t && e) bl_family = 'E'; else if (t && j) bl_family = 'J';
    log_printf("boot: bootloader family %s (ICOM ID block at %08x)", bl_family == 'J' ? "J (Japan)" : bl_family == 'E' ? "E (export)" : "unknown", BL_IMG + 0x40u);
}

int boot_confirmed(void) { return called; }

void boot_confirm_poll(uint32_t loop_ms)
{
    int r;
    if (called || loop_ms < CONFIRM_AFTER_MS) return;
    called = 1;
    if (!confirm_fn) { log_printf("boot: main loop %u ms, no service block: nothing to confirm", loop_ms); return; }
    r = ((int (*)(void))confirm_fn)();
    bl_confirm_result = r;
    log_printf("boot: main loop %u ms: confirm() = %d %s", loop_ms, r,
               r == 0 ? "confirmed" : r == 1 ? "was already confirmed" : r == -1 ? "no service block" : r == -2 ? "this start is not counted" :
               r == -3 ? "flash not ready / write protected" : r == -4 ? "the bit did not verify" : "unknown code");
}
