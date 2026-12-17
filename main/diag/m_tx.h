/* open705 diagnostic firmware - transmit module (m_tx.c, m_tx_tab.c, m_tx_dsp.c); see main/diag/M_TX.md */
#ifndef M_TX_H
#define M_TX_H
#include <stdint.h>

#define MTX_NBAND    29
#define MTX_CAL_SIZE 0x194
struct mtx_band { uint32_t lo; uint8_t b[20]; };            /* b[k] = byte +4+k of the stock table entry */
extern const struct mtx_band mtx_band[MTX_NBAND];           /* m_tx_tab.c (generated from the stock image) */
extern const uint8_t mtx_cal_default[MTX_CAL_SIZE];
const uint8_t *mtx_cal_get(void);           /* EEPROM block if plausible, else mtx_cal_default; read only */

/* registration points in the existing files (one line each, listed in M_TX.md section 11) */
void m_tx_cmd(char *arg);                   /* main.c exec_line: console `tx <...>` */
void m_tx_before_cmd(const char *line);     /* main.c console_poll: any other console line ends transmit first */
void m_tx_poll(void);                       /* main.c main loop: time-out, protections, automatic off, LCD page */
void m_tx_abort(void);                      /* fw.c safe_state: fault path - pins only, the module knows it is off */
int  m_tx_frame_ok(const uint8_t *f, int n);/* t_tx.c diag_tx_frame_ok: sub-CPU frames of this module (armed + active only) */
int  m_tx_active(void);                     /* 1 = starting, set up or transmitting (module AUDIO: no session then) */
int  m_tx_page(void);                       /* ui.c: number of the LCD page TX (the page after INPUTS) */
void m_tx_draw(void);                       /* ui.c ui_redraw: the page was cleared, draw all of it at the next poll */
struct tctx;
int  m_tx_dsp_boot(struct tctx *c);         /* t_dsp.c: IF-DSP booted, command link open; 0 ok, else the test status + c->msg */
void m_tx_dsp_quit(void);                   /* t_dsp.c: link closed, FPGA and DSPs back in reset */

/* m_tx_dsp.c: one command word to the running IF-DSP, WITHOUT the receive-only guard of dsplink.c */
int  mtx_dsp_word(uint32_t w);              /* 0 ok, <0 = DL_E_* */
extern uint32_t mtx_w00, mtx_resent;
#define MTX_W00_LOG 16
struct mtx_w00_ev { uint32_t t, w; int8_t r; };      /* 08S: one word-00 attempt: ms, word, 0 taken / DL_E_* */
extern struct mtx_w00_ev mtx_w00_log[MTX_W00_LOG];
extern uint32_t mtx_w00_n, mtx_w00_want;
extern int mtx_unkeying;
int  m_tx_dsp_tone(int on);                   /* 08U: `tx tone on|off`: the IF-DSP's test tone (7E 02 03 00) while keyed in a voice mode */                      /* 08S: set by stop() around its un-key words */        /* 08M: last word 00 sent; words sent again (frame under the word) */
#endif
