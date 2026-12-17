/* open705 - bitmap text at any pixel position and scale for the operator UI (docs/UI_DESIGN.md, the owner's "01 Main" design
 * at 1x): the classic 5x7 glyphs (the same set as main/probes/common/lcd.c) drawn with sx x sy pixels a dot. sx 1 sy 2 = a tall
 * condensed face (6 x 14 cell, the design's labels), 1 x 1 = small scale labels, 2 x 2 = the 12 x 16 face of lcd_text. */
#ifndef M_FONT_H
#define M_FONT_H
#include <stdint.h>
#define FNT_TRANSPARENT 0x0821u             /* bg value meaning "do not paint the background" */
int  fnt_text(int x, int y, int sx, int sy, uint16_t fg, uint16_t bg, const char *s);   /* returns the x after the text */
int  fnt_width(const char *s, int sx);      /* pixels: 6 sx a character (the last one without its gap) */

/* 0.8K: anti-aliased fonts (Nunito, OFL; tools/fontgen.py -> build/fonts/ui_fonts.h): 4-bit alpha glyphs on a common baseline.
 * f = the font table index (m_ui.h F_SMALL .. F_HUGE); y = the BASELINE; bg = the colour behind (a 16-entry blend table per call),
 * or UF_BLEND = blend with what the frame buffer holds; drawing is clipped to uf_clip(). Digits are tabular. */
#define UF_BLEND (-1)
int  uf_text(int f, int x, int y, uint16_t fg, int32_t bg, const char *s);    /* returns the x after the text */
int  uf_width(int f, const char *s);
int  uf_ascent(int f), uf_descent(int f), uf_cap(int f), uf_nfonts(void);
int  uf_glyph_bottom(int f, char c);            /* the lowest row of a glyph relative to the baseline (> 0 = below it) */
int  uf_gdesc(int f);                          /* the deepest descender of g j p q y (from the glyphs): text blocks = cap + gdesc */
const char *uf_name(int f);
void uf_clip(int x0, int y0, int x1, int y1);   /* the drawing area (x1 / y1 exclusive); uf_clip(0, 0, LCD_W, LCD_H) = all */
int  uf_char_x(int f, const char *s, int i);    /* the x offset of character i of s */
#endif
