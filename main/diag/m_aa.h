/* open705 - anti-aliased drawing primitives (m_aa.c): Wu lines at 1/16 px, rounded rectangles, 16-level blends */
#ifndef M_AA_H
#define M_AA_H
#include <stdint.h>
extern int rad_aa;                          /* 1 = anti-aliased (default), 0 = hard edges (comparison, speed) */
void aa_clip(int x0, int y0, int x1, int y1);
uint16_t aa_mix(uint16_t fg, uint16_t bg, int a);       /* a 0..16 */
void aa_px(int x, int y, uint16_t c, int a);
void aa_line(int x0q, int y0q, int x1q, int y1q, uint16_t c);   /* coordinates in 1/16 px */
void aa_rrect(int x, int y, int w, int h, int r, uint16_t fill, int32_t bd, uint16_t out);
#endif
