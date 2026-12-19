/* vdm.h - the DATV video module of open705: the H.264 decoder (vdec.c over the vendored libavcodec) and the picture converter
 * (vdraw.c) linked on their own at a fixed address in the decoder arena (vdm.ld), stored deflate-compressed in the firmware image
 * and unpacked when the DATV picture is opened (main/firmware/rtcore/vplay.c). GPL-3.0-or-later.
 *
 * Why a module: the decoder is ~560 kB of code - more than the firmware image has room for (2 MB, 10 % kept free), and it is
 * needed only while DATV runs, when the digital-mode decoders (the other users of the arena) are stopped. Compressed it takes
 * ~45 % of that in the image. The module calls nothing in the firmware: its C library is its own (vlibc.c); the firmware reaches it
 * only through the table at VDM_BASE, and it reaches the firmware only through the hook pointers in that table. Every function
 * takes and returns integers / pointers only, so the soft-float firmware calls the softfp + NEON module directly. */
#ifndef VDM_H
#define VDM_H
#include <stdint.h>
#include <stddef.h>
#include "vdec.h"

#define VDM_MAGIC   0x314D4456u          /* "VDM1" */
#define VDM_VERSION 1u
#define VDM_BASE    0x20860000u          /* = vdm.ld ORIGIN; the end of the arena is 0x20900000 */
#define VDM_MAX     0x000A0000u          /* code + data + bss, at most */

typedef struct vdm_api {
    uint32_t magic, version;
    uint32_t image_bytes;                /* bytes from VDM_BASE that the image holds (text, rodata, data) */
    uint32_t bss_start, bss_end;         /* zeroed by the loader */
    int  (*open)(void *heap, size_t bytes, vd_pic_cb cb, void *user);
    void (*close)(void);
    void (*feed)(const uint8_t *data, size_t n, int discontinuity);
    void (*flush)(void);
    void (*skip)(int level);
    void (*stats)(vd_stats_t *s);
    /* the last picture (held by the module until the next one): YUV -> RGB565, scaled (nearest) and letterboxed into the rectangle
     * x, y, w, h of fb (stride in pixels); the border black. Returns 1 when a picture was drawn, 0 when there is none (nothing drawn).
     * hold != 0: keep the last picture referenced so it can be drawn again (costs one picture of the heap) */
    int  (*draw)(uint16_t *fb, int stride, int x, int y, int w, int h, vd_draw_t *info);
    void (*hold)(int on);
    uint32_t (*pic_hash)(void);          /* CRC-32 (zlib) over the cropped Y, U, V planes of the last picture (tests) */
    void (**row_hook)(void);             /* = &vd_row_hook */
    void (**panic_hook)(const char *why);
    void (**log_hook)(const char *line);
} vdm_api_t;
#endif
