/* open705 driver - the IF-DSP (SHARC IC202) command link in receive: word sender with the frame-announce / word-resend
 * insurance, the block of words the DSP has, status poll (S-meter reply), scope frame reader, 7E 00 capability query,
 * the PLL-lock wait and lock watch around the receiver hold (main/drivers/ifdsp.c; milestone M1.2, docs/M1_SPLIT_PLAN.md 3).
 * What to send (the words of a mode / filter / AGC setting, squelch, the word-01 decision) and the word guard are the
 * owner's: main/diag/m_ifdsp.c. The boot is main/drivers/dspfpga.c (mif_bringup), the link's RSPI3 set-up main/drivers/dsp_link_inc.c (dl_init). */
#ifndef DRV_IFDSP_H
#define DRV_IFDSP_H
#include <stdint.h>

/* return codes: the values of MIF_OK / MIF_E_LINK / MIF_E_REFUSED (main/diag/m_ifdsp.h) */
enum { IFD_OK = 0, IFD_E_LINK = -3, IFD_E_REFUSED = -4 };
#define IFD_NWORDS     27                   /* the stock parameter block (= MIF_NWORDS) */
#define IFD_SCOPE_BINS 240                  /* bins of one scope frame of OUR IF-DSP program (= MIF_SCOPE_BINS) */
#define IFD_NLOG       10
#define IFD_F_LOCK     25000000u            /* from here up stock looks at UNLK (P0_4, the LMX2571's lock detector) */

struct mif_meter {
    uint16_t raw;                           /* class-1 reply bits 25..16 */
    uint8_t  scale;                         /* stock meter scale 0..255: 120 = S9, 241 = S9+60 dB (filled by the owner) */
    uint8_t  ovf;                           /* class 9 = class 1 with the ADC overload bit */
    uint8_t  noise, noise_valid;            /* FM / AM / DV noise sample (class-1 word with bits 27..26 = 2) */
    uint8_t  gate;                          /* AF gate as sent (word 01 bit 11; filled by the owner) */
    uint32_t polls, replies;
    uint32_t cla; uint8_t cla_valid;        /* 20261218: the last class-A word (our IF-DSP: FM |frequency|, bit 8 tone squelch on, bit 9 tone / code heard) */
};
/* the link's state: read by the owner; written only here, except m.scale / m.gate / m.noise_valid (the owner's meter) */
struct ifd_link {
    uint32_t w[IFD_NWORDS];                 /* what the DSP has: the last word sent of every slot (slot 5 = 20 or 21) */
    uint32_t sent, refused;                 /* words of this session sent / refused by the guard */
    uint32_t log[IFD_NLOG]; int nlog;       /* words sent since ifd_log_clear() (the console's "sent ..." line) */
    struct mif_meter m;                     /* status replies */
    uint8_t unlk_low; uint32_t t_unlk;      /* lock supervision: UNLK seen low since t_unlk */
};
extern struct ifd_link ifd;
extern uint32_t mif_resent;                 /* words sent again because a scope frame started under them (name kept: emulator tests) */
extern uint32_t mif_scope_pad_words;        /* pad words read after frames (21C / 21D: 2 a frame; name kept: emulator tests) */

/* a session: the word guard (every word that ifd_put sends must pass it; without one nothing is sent) and what to do with a
 * refused word; counters, log, meter and lock supervision cleared (the block ifd.w is the caller's to fill) */
void ifd_open(int (*allowed)(uint32_t w), void (*refused)(uint32_t w));
int  ifd_alive(void);                       /* PWRS on, DRESD driven high, nCONFIG high, the RSPI3 pins: the DSP still runs */
int  ifd_put(uint32_t w);                   /* one word: guard, waiting replies read, HSK0 low, word, once more if a frame started under it */
int  ifd_put_once(uint32_t w);              /* 20261219v04: the same, never sent twice (dvdsp.c: the FPGA boot buffer counts words) */
void ifd_drain(void);                       /* replies waiting (HSK0 high) read and handled (meter, scope frames) */
void ifd_reply(uint32_t v);                  /* v22: a reply word already read handled as ifd_drain would (a class-C scope header reads its frame) */
int  ifd_is_scope_hdr(uint32_t v);          /* v22: v is a panorama frame header Cs qq 3C ff (s span 0..8, flags < 16) */
int  ifd_ident(unsigned rec, unsigned half, uint32_t *v);   /* identity request E000000x, a waiting reply read first; DL_* */
int  ifd_caps_query(void);                  /* `7E 00 00 00` to OUR program only (mb_dsp_src), the reply polled for: vv cc of FE 4F vv cc, -1 = none */
int  ifd_ext_raw(int status, uint32_t *raw, int max, int *nraw);   /* 7E 00 (status 0: FE 4F vv cc) or 7E 04 (1: FE 43 hh cc) once more;
                                                                    * raw = every word the polls read; vv cc / hh cc, -1 = none */
int  ifd_sync(const uint32_t t[IFD_NWORDS]);    /* the words of t that differ from ifd.w, in table order (not slot 1) */
int  ifd_word01(uint32_t w);                /* word 01 when it differs from what the DSP has */
int  ifd_status_poll(void);                 /* two polls 80000000 (one may be the noise word): replies handled, how many came */
void ifd_log_clear(void);
/* 08O read-back of OUR program (no read-back of the last command word exists in 23H / 24B): debug words E00000kk (kk = 6 + k) */
#define IFD_DBG_N 12
int  ifd_dbg_raw(uint32_t w, uint32_t *v);    /* 08R: any E00000xx debug word of our program; 1 = read */
int  ifd_dbg_word(unsigned k, uint32_t *v);  /* 1 = read: the first word of the reply block after E00000kk */
const char *ifd_dbg_name(unsigned k);
int  ifd_poll_raw(uint32_t *v);             /* one poll 80000000, first word raw (not handled) */
void ifd_report(void (*pf)(const char *, ...));     /* 3 raw polls + the 12 debug words + the frame counter again */
/* PLL lock (UNLK) at IFD_F_LOCK and above, as stock */
int  ifd_pll_locked(void);                  /* 20261219: UNLK now (1 = locked), no wait */
int  ifd_lock_wait(uint32_t hz);            /* 1 = locked within 300 ms (or below IFD_F_LOCK), 0 = not: the hold stays */
void ifd_lock_reset(void);                  /* the UNLK-low timer restarts (after a tune / release) */
enum { IFD_LOCK_SAME = 0, IFD_LOCK_BACK = 1, IFD_LOCK_LOST = 2 };
int  ifd_lock_watch(uint32_t hz, int muted, int held);  /* main loop / status poll: BACK = locked again while held, LOST = UNLK low for 3 ms */
/* scope frames of OUR IF-DSP program (reply class C, read by the reply handler) */
int  ifd_scope_poll(void);                  /* replies waiting read; 1 = a frame not yet taken */
void ifd_scope_unfresh(void);               /* the frame in store is old (a new scope setting was sent) */
uint32_t ifd_scope_count(void);
int  ifd_scope_frame(uint8_t bins[IFD_SCOPE_BINS], unsigned *span, unsigned *flags, uint32_t *frames);   /* 1 = new frame copied */
#endif
