/* open705 - module "H264" (h264_mod.h): the export table and the module header. GPL-3.0-or-later. */
#include "o705mod.h"
#include "h264_mod.h"
#include "../../h264/vlibc.h"

static void (*panic_fn)(const char *why);
void vd_panic(const char *why) { if (panic_fn) panic_fn(why); for (;;) ; }

static const struct h264_exports X = {
    H264_EXPORTS_VER, vd_open, vd_close, vd_feed, vd_flush, vd_skip, vd_stats, vd_draw, vd_hold, vd_pic_hash,
    &vd_row_hook, &panic_fn, &vd_log_hook,
};
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("H264", "ffmpeg-7.1.3", init, 0, &X, H264_EXPORTS_VER, 0, O705_MOD_F_FPU);
