/* open705 diagnostic firmware - "boot confirmed" towards the open bootloader (docs/BOOTLOADER.md,
 * confirmation contract of bootloader 0.2).
 * At entry r1 = 0x20004000 = service block: "O705BLSV", u32 version (1), u32 attempt (0xFFFFFFFF = this
 * start is not counted), u32 streak, u32 confirm (address of `int confirm(void)`, ARM), u32 bl_version,
 * char text[32], CRC-32 of the 60 bytes before it. The page 0x20004000-0x20004FFF stays untouched by this
 * image (RAM test starts at 0x20005000) and nothing here uses the SPI flash controller before the call.
 * Started without a valid block (monitor `go`): nothing is called, one log line only. */
#include "diag.h"

uint32_t boot_r1;                           /* r1 at entry (start.S) */
char bl_text[33];                           /* bootloader version text from the block, "" = none */
uint32_t bl_version;
int bl_confirm_result = -100;               /* -100 = no block, else the return value of confirm() */

struct svblock { char magic[8]; uint32_t version, attempt, streak, confirm, bl_version; char text[32]; uint32_t crc; };

void boot_confirm_run(void)
{
    const struct svblock *b = (const struct svblock *)boot_r1;
    static const char mg[8] = { 'O', '7', '0', '5', 'B', 'L', 'S', 'V' };
    int r;
    if (boot_r1 != 0x20004000u) { log_printf("boot confirm: no service block (r1 = %08x): started by the monitor, nothing to confirm", boot_r1); return; }
    for (int i = 0; i < 8; i++) if (b->magic[i] != mg[i]) { log_printf("boot confirm: no service block magic at %08x: skipped", boot_r1); return; }
    if (b->version != 1 || crc32_upd(0, b, 60) != b->crc || b->confirm < 0x20004000u || b->confirm > 0x20004FFCu || (b->confirm & 3)) {
        log_printf("boot confirm: service block invalid (version %u, crc %s, confirm %08x): skipped", b->version, crc32_upd(0, b, 60) == b->crc ? "ok" : "BAD", b->confirm);
        return;
    }
    for (int i = 0; i < 32; i++) bl_text[i] = (b->text[i] >= 0x20 && b->text[i] < 0x7F) ? b->text[i] : 0;
    bl_text[32] = 0; bl_version = b->bl_version;
    r = ((int (*)(void))b->confirm)();
    bl_confirm_result = r;
    rprintf("bootloader %s (%x), start %u, %u unconfirmed before: boot confirm %d = %s", bl_text, bl_version, b->attempt, b->streak, r,
            r == 0 ? "confirmed" : r == 1 ? "was already confirmed" : r == -1 ? "no service block" : r == -2 ? "this start is not counted" :
            r == -3 ? "flash not ready / write protected" : r == -4 ? "the bit did not verify" : "unknown code");
}
