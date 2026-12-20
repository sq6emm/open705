/* open705 - module "H264": the DATV video module (main/h264: the vendored FFmpeg H.264 decoder subset + vdec / vdraw / vlibc),
 * loaded while the DATV picture player runs (main/firmware/rtcore/vplay.c; docs/DATV_VIDEO.md, docs/MODULES.md 8.6).
 * GPL-3.0-or-later (FFmpeg: LGPL-2.1-or-later). The table replaces main/h264/vdm.h vdm_api_t (the module was a fixed-address
 * blob in the image until 20261220). Integers / pointers only: the soft-float firmware calls the softfp + NEON module directly. */
#ifndef H264_MOD_H
#define H264_MOD_H
#include <stdint.h>
#include <stddef.h>
#include "../../h264/vdec.h"

#define H264_EXPORTS_VER 1u
struct h264_exports {
    uint32_t ver;                        /* H264_EXPORTS_VER */
    int  (*open)(void *heap, size_t bytes, vd_pic_cb cb, void *user);
    void (*close)(void);
    void (*feed)(const uint8_t *data, size_t n, int discontinuity);
    void (*flush)(void);
    void (*skip)(int level);
    void (*stats)(vd_stats_t *s);
    int  (*draw)(uint16_t *fb, int stride, int x, int y, int w, int h, vd_draw_t *info);
    void (*hold)(int on);
    uint32_t (*pic_hash)(void);
    void (**row_hook)(void);             /* the module's hook pointers: the firmware sets them after mod_get */
    void (**panic_hook)(const char *why);
    void (**log_hook)(const char *line);
};
#endif
