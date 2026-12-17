/* open705 - the RADIO screens' off-screen buffer (m_gfx.c): draw into gfx_fb, show with gfx_present */
#ifndef M_GFX_H
#define M_GFX_H
#include <stdint.h>
extern uint16_t *gfx_fb;                    /* the back buffer, LCD_W x LCD_H RGB565 */
void gfx_rect(int x, int y, int w, int h, uint16_t c);
void gfx_fill(uint16_t c);
void gfx_present(int x, int y, int w, int h);   /* the rectangle to the visible frame buffer, in one pass */
extern uint16_t gfx_ovl[];                  /* the overlay buffer (screen size); draw into it by pointing gfx_fb at it */
void gfx_overlay(int x, int y, int w, int h, uint16_t key);   /* show gfx_ovl's rectangle over everything (key = transparent) */
void gfx_overlay_off(void);
int  gfx_overlay_on(void);
#endif
