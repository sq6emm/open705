/*
 * AKM AK4951EN 24-bit stereo codec (datasheet "AK4951 24bit Stereo CODEC with MIC/HP/SPK-AMP",
 * 014008541-E-01, 2015/09) and the IC-705 main unit's two codecs IC251 / IC301 on the IF-DSP
 * (IC202, ADSP-21478) as wired on SM p.81. Host independent: used by sharc.c (QEMU) and by the
 * standalone runner tools/sharc/sharc_run.c (bare-metal tests).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef AK4951_H
#define AK4951_H

#include <stdbool.h>
#include <stdint.h>

#define AK_NREG 0x50

/* analog input pins (volts at the pin, AC) and output pins (volts, AC around VCOM / VSS) */
enum { AK_LIN1, AK_RIN1, AK_LIN2, AK_RIN2, AK_LIN3, AK_RIN3, AK_NAIN };
/* pin 19 = SPN / ROUT, pin 20 = SPP / LOUT (AK4951EN, LOSEL selects) */
enum { AK_HPL, AK_HPR, AK_PIN19, AK_PIN20, AK_NAOUT };

enum { AK_RESET, AK_DUMMY, AK_RUN };

#define AK4951_ADC_FS_V 1.035   /* ADC 0 dBFS peak at MGAIN 0 dB: 0.9 x 2.3 Vpp / 2 [AK p.15] */
#define AK4951_LO_FS_V  1.13    /* LOUT/ROUT 0 dBFS peak at LVCM gain 0 dB: 2.26 Vpp [AK p.16] */

#define AK_DLY 32               /* delay lines (group delays up to 29/fs) */

typedef struct { double a0, a1, b1; } AkC1;   /* y = a0 x + a1 x[-1] - b1 y[-1] */
typedef struct { double x1, y1; } AkS1;
typedef struct { double a, b, c; } AkC2;      /* w = a (x - x[-2]) + b w[-1] + c w[-2] */
typedef struct { double x1, x2, w1, w2; } AkS2;

typedef struct AK4951 {
    char name[8];
    uint8_t reg[AK_NREG];
    bool ti18;                  /* (open705 26A) the board variant with ICOM's 0x18 codec on this bus: a stub that acknowledges TWI
                                 * 0x18, keeps the bytes in treg[] and logs "reg rr = vv (0x18 codec)"; no audio (sharc_run --straps) */
    uint8_t treg[128];
    int state;                  /* AK_RESET (PDN low), AK_DUMMY (PDN high, no dummy command
                                 * yet), AK_RUN */
    bool pdn;
    uint8_t ptr;                /* I2C register address counter */
    int64_t now;                /* time in frames (1/fs), set by the board before each call */
    unsigned writes;
    void *opaque;
    void (*log)(void *opaque, const char *msg);
    void (*on_write)(void *opaque, struct AK4951 *a, int reg, uint8_t val);

    /* derived from the registers (ak_derive) */
    bool clk_ok;                /* clock mode / MCKI / FS consistent with the board clocks */
    int64_t t_clk, t_vcom, t_adc, t_dac, t_hp[2];
    double mg;                  /* MIC-Amp gain (linear), 0 = N/A setting */
    int insel[2];               /* analog pin of the ADC L / R channel, -1 = N/A */
    bool adc_on[2], dmic;
    AkC1 hpf1;
    double mgr;                 /* Rch MIC sensitivity correction */
    unsigned pf;                /* enabled programmable-filter stages (AKPF_*) */
    AkC1 hpf2, lpf, fil3, eq0, alceq;
    double gn;                  /* gain block after EQ0 */
    AkC2 eq[6];                 /* EQ1..EQ5 (index 1..5) */
    double eqg[6], eqg_t[6], eqg_rate[6];
    double pfvol;
    int iv_tgt[2], iv_cur[2], iv_div, iv_cnt[2];   /* IVOL level, 0.375 dB units (0 = 0 dB) */
    int dv_tgt[2], dv_cur[2], dv_div, dv_cnt[2];   /* DVOL code (0x18 = 0 dB, 0xCC = mute) */
    /* ALC */
    bool alc;
    double alc_db, alc_g, alc_fast_ref;
    int alc_att, alc_wait, alc_rdiv, alc_fdiv;
    bool alc_fast;
    double lim_lvl, rst_lvl;
    int wtm, rg_div;
    double rg_step, rf_step, ref_db;
    int fr_div;

    /* signal state */
    AkS1 s_hpf1[2], s_hpf2[2], s_lpf[2], s_fil3[2], s_eq0[2], s_alceq[2];
    AkS2 s_eq[6][2];
    unsigned dpos;
    double dl_adc[2][AK_DLY], dl_pf[2][AK_DLY], dl_dac[2][AK_DLY];
} AK4951;

void ak4951_init(AK4951 *a, const char *name);
void ak4951_set_pdn(AK4951 *a, bool level);
/* one I2C byte (phase 0 = slave address, rd = direction; then the data bytes): true = ACK */
bool ak4951_i2c(AK4951 *a, int addr, int phase, bool rd, uint8_t *val);
/* register as an I2C read returns it */
uint8_t ak4951_read(AK4951 *a, int reg);
/* one sampling period: sdti = the codec's L / R input words (24-bit two's complement) taken
 * from SDTI in the previous frame, ain = the analog pins; out: sdto (24-bit L / R), aout */
void ak4951_frame(AK4951 *a, const int32_t sdti[2], const double ain[AK_NAIN], int32_t sdto[2],
                  double aout[AK_NAOUT]);

/* ---- the IC-705 board: IC251 / IC301 on the IF-DSP's SPORTs, TWI buses and FLAG pins ---- */

struct SharcIop;

/* board nets (Icom slot numbers sp*2+ch of sharc_iop.c / sharc.c) */
#define AKB_NET_DAX_DET1 5      /* DAI_P13 -> IC251 SDTI */
#define AKB_NET_DAR_MIC1 7      /* DAI_P19 <- IC251 SDTO */
#define AKB_NET_DAX_DET2 2      /* DAI_P12 -> IC301 SDTI */
#define AKB_NET_DAR_MIC2 0      /* DAI_P11 <- IC301 SDTO */

typedef struct {
    uint64_t tick;              /* IOP frame counter of the last processed frame */
    bool done;
    uint32_t tx[2];             /* SDTI words of the frame being received (SPORT order) */
    int ntx;
    uint64_t tx_tick;
    bool tx_pend;
    uint32_t tx_last;           /* word 1 of the frame before (I2S delay bit) */
    uint32_t rx[2];             /* SDTO words of this frame (SPORT order) */
    int nrx;
    int txch, rxch;             /* SPORT channel (sp*2+ch) on the net, cached; -1 = none */
    uint32_t sp_ctl_tx, sp_ctl_rx;
} AkIo;

typedef struct AkBoard {
    AK4951 c[2];                /* 0 = IC251 (SCL/SDAT), 1 = IC301 (SCL2/SDAT2) */
    struct SharcIop *iop;
    void *opaque;
    /* analog pins of codec k for this frame (volts) / its outputs */
    void (*ain)(void *opaque, int k, double ain[AK_NAIN]);
    void (*aout)(void *opaque, int k, const double aout[AK_NAOUT]);
    AkIo io[2];
    uint64_t hz_key;            /* frame_hz / core_hz the factor below was made for */
    double frames_per_cycle;
} AkBoard;

void akb_init(AkBoard *b, struct SharcIop *iop);
/* SPORT TX word on a board net: true = a codec net (consumed) */
bool akb_sport_tx(AkBoard *b, int net, uint32_t w);
/* SPORT RX word from a board net: true = a codec net */
bool akb_sport_rx(AkBoard *b, int net, uint32_t *w);
/* TWI byte on bus 0 (IC251) / 1 (IC301) (sharc_iop.h twi_byte hook) */
bool akb_twi_byte(AkBoard *b, int bus, int addr, int phase, bool rd, uint8_t *val);
/* FLAGS register (bit 2n = FLGn pin level): PDN_CODEC1 = FLAG11, PDN_CODEC2 = FLAG12 */
void akb_flags(AkBoard *b, uint32_t flags);

#endif
