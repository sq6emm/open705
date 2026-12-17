/* open705 diagnostic firmware - modulated transmit (m_txmod.c); document: main/diag/M_TXMOD.md.
 * The transmit module (m_tx.c) keeps the whole key-up / key-down sequence, the arm word, the time-out, every protection and
 * the fail-closed sub-CPU gate. This module only supplies what differs per mode: the IF-DSP block and the three values of
 * word 00 the sequencer sends, the words 58 / 59 / 61, MICBS, the CPU's audio in the transmit-modulation slot of DCR_PLAY and
 * the CW key words. Every entry point below is called from m_tx.c (or from bg_poll for the two pumps). */
#ifndef M_TXMOD_H
#define M_TXMOD_H
#include <stdint.h>

int  mtxm_begin(int rx_on);                 /* start(): 0 = the adjust-mode carrier as before (nothing of this module is used),
                                             * 1 = a mode transmission, <0 = refused (the reason was printed) */
void mtxm_block(uint32_t hz, const uint32_t *have, uint32_t *want);   /* the block the DSP must hold before the key words;
                                             * have = the lent receiver's block or 0 (from idle) */
uint32_t mtxm_word(int state, uint32_t legacy);   /* word 00 of sequencer state 0 (receive) / 2 (transmit) / 3 (+ modulation);
                                             * legacy = the adjust-mode value, returned unchanged while mtxm_begin() gave 0 */
int  mtxm_voice(void);                       /* 08U: a voice-mode transmission (the own chain then sends 7E 02 00 00 before the key) */
unsigned mtxm_micbs(void);                  /* D/A value of MICBS for this transmission (0 = leave it at 0) */
void mtxm_keyed(int state);                 /* after the word 00 of state 2 (words 58 / 59 / 61) and of state 3 (source starts) */
void mtxm_unkey(void);                      /* FIRST step of every way out of transmit: key up, stream stopped */
void mtxm_after_rx(void);                   /* after the receive word 00: words 58 / 59 / 61 / 01 back to the block's values */
void mtxm_end(void);                        /* the transmission is over (any way) */
void mtxm_abort(void);                      /* fault path: registers only, nothing sent */
const char *mtxm_poll(void);                /* m_tx_poll while transmitting: 0, or the reason the source ended (-> transmit off) */
void mtxm_pump(void);                       /* bg_poll: DMA stream pump + CW keyer (do nothing while not keyed) */
int  m_txmod_cmd(char *arg);                /* console `tx <arg>`: 1 = it was one of this module's sub-commands */
#endif
