/* open705 product firmware - the application's drawing surface (diag m_gfx.c semantics, M1.5). Everything the UI draws goes into
 * its CANVAS (gfx_fb, a RAM buffer of the screen's size); gfx_present(rect) composes the finished rectangle (canvas + the knob
 * popup's overlay) into the API back buffer (api_lcd_back) and queues the rectangle; gfx_flush() at the end of a pass sends the
 * queued rectangles as LCD_FLIP, and the RT-core copies each one into the controller's front buffer. No cleared or half-drawn
 * state ever reaches the panel (no flicker); a rectangle that does not fit the command ring now is sent in the next pass. */
#include "ui.h"

static uint16_t canvas[LCD_W * LCD_H] __attribute__((aligned(32))) FASTBSS;   /* (20261219v14: cached - link.ld .fastbss) */
uint16_t *gfx_fb = canvas;
uint16_t gfx_ovl[LCD_W * LCD_H] __attribute__((aligned(32)));
uint32_t gfx_presents, gfx_present_px, gfx_flips, gfx_flip_px;
static int ox, oy, ow, oh; static uint16_t okey;
#define NDIRTY 8
static struct { int16_t x, y, w, h; } dirty[NDIRTY];
static int ndirty;
uint16_t *gfx_canvas(void) { return canvas; }
/* 20261219 (waterfall): a row copy 32 bytes a step (memcpy in util.c moves one word a loop): gfx_present and the waterfall scroll */
__attribute__((optimize("O2"))) void gfx_copy(uint16_t *d, const uint16_t *s, int n)
{
    if (((((__UINTPTR_TYPE__)d) ^ ((__UINTPTR_TYPE__)s)) & 3) == 0) {
        if (((__UINTPTR_TYPE__)d & 3) && n > 0) { *d++ = *s++; n--; }
        {
            uint32_t *a = (uint32_t *)(void *)d; const uint32_t *b = (const uint32_t *)(const void *)s; int k = n >> 1;
            for (; k >= 8; k -= 8, a += 8, b += 8) { uint32_t r0 = b[0], r1 = b[1], r2 = b[2], r3 = b[3], r4 = b[4], r5 = b[5], r6 = b[6], r7 = b[7]; a[0] = r0; a[1] = r1; a[2] = r2; a[3] = r3; a[4] = r4; a[5] = r5; a[6] = r6; a[7] = r7; }
            for (; k > 0; k--) *a++ = *b++;
            d = (uint16_t *)(void *)a; s = (const uint16_t *)(const void *)b; n &= 1;
        }
    }
    while (n-- > 0) *d++ = *s++;
}

void gfx_rect(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    for (int j = 0; j < h; j++) {
        uint16_t *p = gfx_fb + (y + j) * LCD_W + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}
void gfx_fill(uint16_t c) { gfx_rect(0, 0, LCD_W, LCD_H, c); }
static void queue(int x, int y, int w, int h)
{
    for (int i = 0; i < ndirty; i++) {                              /* inside one already queued: nothing to add */
        if (x >= dirty[i].x && y >= dirty[i].y && x + w <= dirty[i].x + dirty[i].w && y + h <= dirty[i].y + dirty[i].h) return;
    }
    if (ndirty == NDIRTY) {                                         /* full: everything into the first one's bounding box */
        int x0 = x, y0 = y, x1 = x + w, y1 = y + h;
        for (int i = 0; i < ndirty; i++) {
            if (dirty[i].x < x0) x0 = dirty[i].x;
            if (dirty[i].y < y0) y0 = dirty[i].y;
            if (dirty[i].x + dirty[i].w > x1) x1 = dirty[i].x + dirty[i].w;
            if (dirty[i].y + dirty[i].h > y1) y1 = dirty[i].y + dirty[i].h;
        }
        ndirty = 1; dirty[0].x = (int16_t)x0; dirty[0].y = (int16_t)y0; dirty[0].w = (int16_t)(x1 - x0); dirty[0].h = (int16_t)(y1 - y0);
        return;
    }
    dirty[ndirty].x = (int16_t)x; dirty[ndirty].y = (int16_t)y; dirty[ndirty].w = (int16_t)w; dirty[ndirty].h = (int16_t)h; ndirty++;
}
void gfx_present(int x, int y, int w, int h)
{
    uint16_t *bk = api_lcd_back();
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0 || gfx_fb != canvas) return;
    for (int j = 0; j < h; j++) gfx_copy(bk + (y + j) * LCD_W + x, canvas + (y + j) * LCD_W + x, w);
    if (ow) {                                                       /* the overlay where it meets this rectangle */
        int x0 = x > ox ? x : ox, x1 = x + w < ox + ow ? x + w : ox + ow, y0 = y > oy ? y : oy, y1 = y + h < oy + oh ? y + h : oy + oh;
        for (int j = y0; j < y1; j++)
            for (int i = x0; i < x1; i++) { uint16_t c = gfx_ovl[j * LCD_W + i]; if (c != okey) bk[j * LCD_W + i] = c; }
    }
    gfx_presents++; gfx_present_px += (uint32_t)(w * h);
    queue(x, y, w, h);
}
void gfx_flush(void)
{
    while (ndirty) {
        struct o705_lcd_flip f;
        f.x = (uint16_t)dirty[0].x; f.y = (uint16_t)dirty[0].y; f.w = (uint16_t)dirty[0].w; f.h = (uint16_t)dirty[0].h;
        if (!api_cmd(O705_MSG_LCD_FLIP, &f, sizeof f)) return;      /* ring full: the rest next pass (the back buffer keeps them) */
        gfx_flips++; gfx_flip_px += (uint32_t)f.w * f.h;
        for (int i = 1; i < ndirty; i++) dirty[i - 1] = dirty[i];
        ndirty--;
    }
}
void gfx_overlay(int x, int y, int w, int h, uint16_t key) { ox = x; oy = y; ow = w; oh = h; okey = key; gfx_present(x, y, w, h); }
void gfx_overlay_off(void) { int x = ox, y = oy, w = ow, h = oh; ow = 0; if (w) gfx_present(x, y, w, h); }
int  gfx_overlay_on(void) { return ow != 0; }
