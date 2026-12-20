/* vdm_entry.c - the table at the start of the DATV video module (vdm.h, vdm.ld). GPL-3.0-or-later, own code. */
#include "vdm.h"
#include "vlibc.h"

extern uint8_t __vdm_image_end[], __vdm_bss_start[], __vdm_bss_end[];
static void (*panic_fn)(const char *why);
void vd_panic(const char *why) { if (panic_fn) panic_fn(why); for (;;) ; }

__attribute__((section(".vdm_head"), used)) const vdm_api_t vdm_api = {
    VDM_MAGIC, VDM_VERSION,
    (uint32_t)__vdm_image_end - VDM_BASE,
    (uint32_t)__vdm_bss_start, (uint32_t)__vdm_bss_end,
    vd_open, vd_close, vd_feed, vd_flush, vd_skip, vd_stats,
    vd_draw, vd_hold, vd_pic_hash,
    &vd_row_hook, &panic_fn, &vd_log_hook,
};
