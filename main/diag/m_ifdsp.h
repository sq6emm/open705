/* open705 - module IF-DSP + FPGA signal chain in RECEIVE (m_ifdsp.c). Protocol, sources, confidence: main/diag/M_IFDSP.md.
 * Console: `ifdsp <subcommand>`; tests: group m_ifdsp (m_ifdsp_rows.h). */
#ifndef M_IFDSP_H
#define M_IFDSP_H
#include <stdint.h>
#include "ifdsp.h"                          /* main/drivers/ifdsp.h: the command link, struct mif_meter (M1.2) */

enum { MIF_LSB, MIF_USB, MIF_CW, MIF_CWR, MIF_RTTY, MIF_RTTYR, MIF_AM, MIF_FM, MIF_WFM, MIF_DV, MIF_NMODES };   /* = stock mode index */
enum { MIF_OK = 0, MIF_E_OFF = -1, MIF_E_ARG = -2, MIF_E_LINK = -3, MIF_E_REFUSED = -4, MIF_E_BOOT = -5, MIF_E_LOST = -6, MIF_E_BUSY = -7 };
enum { MIF_AGC_OFF, MIF_AGC_FAST, MIF_AGC_MID, MIF_AGC_SLOW };
#define MIF_NWORDS 27                       /* the stock parameter block (builder FUN_2011b120, table 0x204987C0) */
#define MIF_F_MIN  30000u
#define MIF_F_MAX  470000000u

/* struct mif_meter (S-meter, noise, polls / replies): main/drivers/ifdsp.h */

/* receiver control API (every call: MIF_OK or MIF_E_*). All of them only change the parameter block and send the words
 * that changed, as the stock firmware does. */
int  mif_start(uint32_t hz, int mode, int own_rails);   /* FPGA + IF-DSP boot, stock start-up block, operate block, AF gate */
int  mif_start_with(uint32_t hz, int mode, int fil, int af, int own_rails);   /* the same with filter 1..3 and AF 0..255 (< 0 = stock 0x33) in the first operate block */
const char *mif_error(void);                            /* why the last mif_start* failed */
void mif_s_text(unsigned scale, char *o, int cap);      /* meter scale 0..255 -> "S7" / "S9+20" */
int  mif_stop(void);                                    /* mute, link off, DSP + FPGA in reset, rails given back */
int  mif_is_on(void);
int  mif_set_freq(uint32_t hz);                         /* word 13 (+ 02 / 27 / 01 on a band change) and the FPGA tuning word (sub-CPU); from 25 MHz up
                                                         * the hold is taken back only when the PLL is locked: MIF_OK + mif_held() = tuned but held */
int  mif_set_mode(int mode, int fil);                   /* fil 1..3, 0 = keep */
int  mif_set_filter(int fil);
int  mif_set_passband(int lo_hz, int hi_hz);            /* word 20: audio edges from the carrier point */
int  mif_set_narrow(int centre_hz, int width_hz);       /* word 21 form B: 50..500 Hz */
int  mif_set_shape(int soft);
int  mif_set_af(unsigned af);                           /* 0..255 */
int  mif_set_rf(unsigned rf);                           /* 0..255 */
int  mif_set_agc(int sel, int idx);                     /* MIF_AGC_*; idx >= 0 = time-constant index instead of the mode default */
int  mif_set_nb(int on, int level);                     /* level 0..255, < 0 = keep */
int  mif_set_nr(int on, int level);                     /* level 0..15 */
int  mif_set_anf(int on);
int  mif_set_notch(int on, int pos, int width);         /* pos 0..255 (128 = centre), width 0 wide 1 mid 2 narrow; < 0 = keep */
int  mif_set_squelch(unsigned level, unsigned noise);   /* S-meter threshold on the 0..255 scale (0 = open), FM noise threshold (0 = off) */
int  mif_set_route(unsigned route);                     /* word 02 bits 9:8: 1 internal speaker, 2 / 3 with a plug */
int  mif_set_preamp(int on);                            /* only the RX total-gain byte (word 27); the RF stage is rf_path.c's, whose `preamp` / `band` call this */
int  mif_mute(int on);
int  mif_beep(unsigned tone, unsigned ms);
int  mif_set_tone_level(unsigned pct);                  /* words 50 / 52 bytes 2, 1 (beep, side tone) x pct / 100, 0..100; 100 = stock (module m_cw) */
/* 08M: CW side tone of OUR IF-DSP in receive (23E / 23F: word 00 bit 21, pitch word 43, level word 50 / 51 byte 1). Usable only
 * with `ifdsp stone on` (mif_stone_enable, OFF at every start, not stored) AND our program reporting cc bit 7 in its 7E 00 reply */
extern int mif_stone_enable;
int  mif_stone_ready(void);                             /* 1 = mif_stone_key() will be taken */
int  mif_stone_key(int down);                           /* MIF_OK, MIF_E_REFUSED when not ready */
int  mif_dsp_caps(void);                                /* the low 16 bits (vv cc) of the 7E 00 reply FE 4F vv cc, -1 none (ICOM's program / receiver off) */
int  mif_lent(void);                                    /* 08Q: 1 = the receiver is lent to another module (its link: hands off) */
int  mif_caps_now(void);                                /* 08Q: 7E 00 asked again now (polled); vv cc, -1 = the DSP does not answer */
#define MIF_CAP_TX            0x0002u                   /* bit 1: transmit compiled in AND enabled (dsp/CONTRACT.md 7) */
#define MIF_CAP_STONE         0x0080u                   /* bit 7: side tone in receive (23E / 23F / 23G / 23H / 24A / 24B) */
#define MIF_CAP_CARRIER_LEVEL 0x8000u                   /* bit 15 (top bit of vv): TX attenuation word 7E 05 00 LL, LL 0..60 dB (23G / 23H: FE4F81E7;
                                                         * 0 in the receive-only images) - `tx mindrive` 7E050020 and `fpga aa` need it */
extern uint32_t mif_resent;                             /* words sent again because a scope frame started under them */
int  mif_service(struct mif_meter *m);                  /* one status poll: S-meter, squelch decision, AF gate word if it changed */
#define MIF_SCOPE_BINS 240
int  mif_scope(int rate, int span, int avg);            /* OUR IF-DSP only: word 6C rr ss aa (rate 0 = off); docs/UI_DESIGN.md 4 */
uint32_t mif_scope_count(void);                         /* frames received in this session */
int  mif_scope_poll(void);                              /* read waiting replies (scope frames); 1 = a frame is ready */
int  mif_scope_frame(uint8_t bins[MIF_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames);   /* 1 = new frame copied */
int  mif_raw(uint32_t w);                               /* one word through the receive guard */
int  mif_allowed(uint32_t w);
int  mif_usb_af(int on);                                /* word 01 bit 14: receiver audio to the USB codec. 1 = sent now, 0 = kept for the next word 01, < 0 = link */
int  mif_usb_af_get(void);
int  mif_audio_gate(int closed);                        /* module AUDIO's mute: word 01 bit 11 held closed (1) / given back to the squelch decision (0) */
int  mif_audio_get(unsigned *af, unsigned *route, int *closed, uint32_t *prog_ident);   /* the audio settings of the running receiver */
/* for the transmit module (m_tx.c, M_TX.md 14): the running receiver's IF-DSP session lent for a transmission and taken back.
 * While it is lent every other call above answers MIF_E_BUSY (nothing is sent, no setting changes). */
int  mif_lend(uint32_t blk[MIF_NWORDS]);                /* AF gate closed (word 01 = 01841650, the stock adjust-mode word), blk = the block the DSP has now */
int  mif_return(void);                                  /* the whole receive block again through the receive guard, FPGA tuning word, gate decision as before */
void mif_lend_abort(void);                              /* fault path: the loan is over, nothing sent (the rails are gone: the next call finds the receiver lost) */
int  mif_held(void);                                    /* 1 = on, but HELD: word 01 keeps bit 0 because UNLK shows no lock (>= 25 MHz): level 0, no audio */
void m_ifdsp_poll(void);                                /* main loop: lock supervision as stock - unlocked for 3 ms: ..51 once; locked again: the gate word once */
#define MIF_SAVE 48
int  mif_save(uint8_t buf[MIF_SAVE]);                    /* 1 = the running receiver's setting is in buf (0 = it is off) */
int  mif_restore(const uint8_t buf[MIF_SAVE]);           /* ... sent again: the words that differ, the FPGA tuning word, the squelch thresholds */
uint32_t mif_tune_word(void);                           /* the FPGA tuning word of the last tune (sub-CPU answer / computed) */
int  mif_tuned(const char **why);                       /* 1 = the FPGA has its tuning word (open sub-CPU firmware); else *why says why not */
uint32_t mif_freq(void);                                /* the running receiver's frequency, Hz; 0 = it is off */
int  mif_describe(char *o, int cap);                    /* "14100000 Hz USB FIL2" of the running receiver; 0 = it is off */
void mif_words(uint32_t hz, int mode, int fil, uint32_t out[MIF_NWORDS]);   /* the operate block for a setting, nothing sent */
void mif_sub_mode2(void);                               /* ICOM sub firmware left its operate mode (transmit module's shut-down) */
extern int (*mif_tune_hook)(uint32_t hz, uint32_t *word);  /* another module's way to give the FPGA its tuning word (default: FD 14) */

void ifdsp_cmd(char *arg);                              /* console */
#endif
