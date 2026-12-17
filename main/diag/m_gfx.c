/* open705 diagnostic firmware 0.8K - off-screen drawing for the RADIO screens (the owner saw the waterfall / 3D flicker: it was
 * cleared and redrawn in the frame buffer the panel scans out). Everything RADIO draws goes into a RAM back buffer of the screen's
 * size (gfx_fb); only finished rectangles are copied to the visible buffer (gfx_present), row by row, old content -> new content,
 * with no cleared or half-drawn state in between. Without the RZ/A1H hardware manual in the repository the VDC5 base-address
 * swap at VSYNC (GR2_FLM2 + GR2_UPDATE) is not used: the copy is the same result without a page flip. */
#include "diag.h"
#include "lcd.h"
#include "m_gfx.h"

static uint16_t back[LCD_W * LCD_H] __attribute__((aligned(32)));
uint16_t *gfx_fb = back;
uint32_t gfx_presents, gfx_present_px;      /* copies / pixels copied (tests) */
static int ox, oy, ow, oh; static uint16_t okey;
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
/* an overlay (the knob popup, 08L): drawn into its own buffer, laid over every rectangle shown while it is on (its key colour =
 * transparent); the back buffer under it stays as it is, so switching it off only shows that rectangle again */
uint16_t gfx_ovl[LCD_W * LCD_H] __attribute__((aligned(32)));
void gfx_present(int x, int y, int w, int h)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0 || gfx_fb == LCD_FB) return;
    for (int j = 0; j < h; j++) memcpy(LCD_FB + (y + j) * LCD_W + x, gfx_fb + (y + j) * LCD_W + x, (size_t)w * 2);
    if (ow) {                                                       /* the overlay where it meets this rectangle */
        int x0 = x > ox ? x : ox, x1 = x + w < ox + ow ? x + w : ox + ow, y0 = y > oy ? y : oy, y1 = y + h < oy + oh ? y + h : oy + oh;
        for (int j = y0; j < y1; j++)
            for (int i = x0; i < x1; i++) { uint16_t c = gfx_ovl[j * LCD_W + i]; if (c != okey) LCD_FB[j * LCD_W + i] = c; }
    }
    gfx_presents++; gfx_present_px += (uint32_t)(w * h);
}
void gfx_overlay(int x, int y, int w, int h, uint16_t key) { ox = x; oy = y; ow = w; oh = h; okey = key; gfx_present(x, y, w, h); }
void gfx_overlay_off(void) { int x = ox, y = oy, w = ow, h = oh; ow = 0; if (w) gfx_present(x, y, w, h); }
int  gfx_overlay_on(void) { return ow != 0; }
