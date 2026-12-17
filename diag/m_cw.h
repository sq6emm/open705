/* open705 diagnostic firmware - module m_cw: KEY jack (straight key / paddles), keyer, PRACTICE side tone (m_cw.c).
 * Design: docs/CW_KEYER.md. Receive only: the TX ban stands; the key never reaches a transmitter from this module
 * (the TX hook below is for the RT-core's TX state machine of milestone M2 and is not registered by anything in diag). */
#ifndef M_CW_H
#define M_CW_H
#include <stdint.h>

void m_cw_sample(void);         /* bg_poll: KEY jack lines (AN4 / AN5) at most once per ms -> keyer -> decoder */
void m_cw_poll(void);           /* main loop: side-tone words to the IF-DSP, "TX disabled - practice", echo, CW.CFG at start */
void m_cw_cmd(char *arg);       /* console `cw ...` */
int  m_cw_on(void);             /* 1 = practice mode runs */
void m_cw_fault(void);          /* main-loop fault path: practice off, registers only */

/* TX hook (docs/CW_KEYER.md 6): called with the keyer's key ONLY when a hook is registered AND the transmit gating said
 * yes (tx_armed). Nothing in the diagnostic image registers it: the TX ban stands, practice = side tone only. */
extern int (*cw_tx_hook)(int down);
#endif
