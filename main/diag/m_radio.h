/* open705 - module RADIO (m_radio.c): the operator application - LCD page RADIO, main dial tuning, bands, modes, AF, S-meter,
 * console `radio ...`, autostart from \OPEN705\RADIO.CFG. RECEIVE ONLY. Documentation: main/diag/M_RADIO.md. */
#ifndef M_RADIO_H
#define M_RADIO_H
#include <stdint.h>

void m_radio_cmd(char *arg);                /* console `radio ...` */
void m_radio_poll(void);                    /* main loop: page, dial / encoder / keys, S-meter, autostart */
void m_radio_sample(void);                  /* bg_poll: quadrature of encoder B (AF) while the page has the encoders */
void m_radio_touch(int x, int y);           /* ui_poll: pen down on the page (the whole screen is the page's) */
void m_radio_release(void);                 /* ui_poll: pen up */
void m_radio_move(int x, int y);            /* ui_poll: a further sample while the pen stays down (40 ms) */
void m_radio_page_draw(void);               /* ui_redraw: the whole page again at the next poll */
int  ui_radio_page(void);                   /* page number (outside the NEXT PAGE cycle) */
void m_radio_before_cmd(const char *line);  /* main.c: every console line; lines that are not RADIO's own (or read only) end RADIO first */
void m_radio_end(const char *why);          /* RADIO off (receiver stopped) - RE-RUN ALL, power off */
void m_radio_fault(void);                   /* main-loop fault: the rails are gone, forget the state */
void m_radio_boot_cfg(void);                /* fw_main, before the automatic run: read \OPEN705\RADIO.CFG (PWRS off) */
int  m_radio_cfg_runall(void);              /* 0 = RADIO.CFG says runall=0: no automatic test run at power-on */
void m_radio_autostart_arm(void);           /* fw_main: power-on start allowed (no crumb, automatic run allowed, not charge-only) */
extern int rad_knobs, rad_on;
#endif
