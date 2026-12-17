/* open705 product firmware - the application's drawing surface (diag m_gfx.c semantics, M1.5). Everything the UI draws goes into
 * its CANVAS (gfx_fb, a RAM buffer of the screen's size); gfx_present(rect) composes the finished rectangle (canvas + the knob
 * popup's overlay) into the API back buffer (api_lcd_back) and queues the rectangle; gfx_flush() at the end of a pass sends the
 * queued rectangles as LCD_FLIP, and the RT-core copies each one into the controller's front buffer. No cleared or half-drawn
 * state ever reaches the panel (no flicker); a rectangle that does not fit the command ring now is sent in the next pass. */
#include "ui.h"

static uint16_t canvas[LCD_W * LCD_H] __attribute__((aligned(32)));
uint16_t *gfx_fb = canvas;
uint16_t gfx_ovl[LCD_W * LCD_H] __attribute__((aligned(32)));
uint32_t gfx_presents, gfx_present_px, gfx_flips, gfx_flip_px;
static int ox, oy, ow, oh; static uint16_t okey;
#define NDIRTY 8
static struct { int16_t x, y, w, h; } dirty[NDIRTY];
static int ndirty;
uint16_t *gfx_canvas(void) { return canvas; }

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
    for (int j = 0; j < h; j++) memcpy(bk + (y + j) * LCD_W + x, canvas + (y + j) * LCD_W + x, (__SIZE_TYPE__)w * 2u);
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
