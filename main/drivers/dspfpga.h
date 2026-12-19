/* open705 driver - FPGA configuration, IF-DSP (SHARC) boot, IC553 read, DV-DSP start, and the hardware side of module m_boot
 * (main/drivers/dspfpga.c; milestone M1.2, docs/M1_SPLIT_PLAN.md 1). Not to be confused with the probe library header
 * main/probes/dsp_common/dspfpga.h, which main/drivers/dspfpga.c includes by its relative path (its guard is DSPFPGA_H). */
#ifndef DRV_DSPFPGA_H
#define DRV_DSPFPGA_H
#include <stdint.h>

struct tctx;                                        /* diag.h: a test's (or a session's) context: message + status */

/* ---- bring-up (every caller holds PWRS) ---- */
struct shb { uint32_t count, ms, paused; const char *why; int accepted; };     /* a SHARC boot; accepted: HSK1 went low after >= 1 word */
int  dsp_begin(struct tctx *c, int *st);            /* idle set again, input buffers on, 30 ms; 0 = *st set (PWRS not on) */
void dsp_end(void);                                 /* RSPI0/3/4 off, FPGA and both DSPs in reset, the pins of before */
int  dsp_ifboot(struct tctx *c, int *st, struct shb *b);    /* FPGA + SHARC (C5517 stays in reset); 0 = not running, *st set */
int  ic553_regions(int *blank, char *t_sharc, char *t_fpga);   /* IC553 regions with content (of 4); -1 = RSPI4 stuck */
/* the command link around main/probes/audio_common/dsplink.c (dl_init / dl_off / dl_send there): a waiting reply is read first */
void dl_settle(void);
int  dl_word(uint32_t w);                           /* dl_send (receive-only guard dl_allowed) */
int  dl_ident(unsigned rec, unsigned half, uint32_t *v);
const char *dl_why(int r);
void ver3(char *o, uint32_t v);                     /* F0333036 -> "3.06" */

/* ---- the tests of group dsp (main/diag/t_dsp.c): the probe library's static helpers ---- */
struct dspf_cfg { uint32_t clocked, crc, t_ms; };
int  dspf_fpga(struct tctx *c, int *st, struct dspf_cfg *o, int for_dsp);     /* FPGA configured from its boot source; 0 = *st set */
int  dspf_dv_source(struct tctx *c, int *st);       /* IC553 holds the C5517 boot tables (emulation build only); 0 = *st set */
uint32_t dspf_ic553_id(void);                       /* JEDEC id (RDID 9f) */
void dspf_fpga_reset(void);                         /* nCONFIG low */
int  dspf_conf_done_low(uint32_t ms);               /* 1 = CONF_DONE fell within ms */
void dspf_rspi3_setup(void);
int  dspf_dv_boot(void);                            /* C5517: boot select 3, reset released, version request; 1 = version frame */
char *dspf_dv_text(void);                           /* the last "dv: " log line of dspf_dv_boot (version text / why not) */
const char *dspf_tag(void);                         /* version tag of the IC553 region read last ("sd-file": the image in RAM) */

/* ---- sessions of other modules ---- */
int  mif_bringup(struct tctx *c, int *st, uint32_t *boot_bytes);      /* receiver (main/diag/m_ifdsp.c): begin + FPGA + SHARC */
void mif_teardown(void);
int  m_tx_dsp_boot(struct tctx *c);                 /* transmit module: booted, link open; 0 ok, else the test status */
void m_tx_dsp_quit(void);
int  maud_boot(char *why, int cap, uint32_t *id);   /* module AUDIO's own session: 0 ok; 1 rails; 2 no image; 3 boot failed; 4 no identity */
int  maud_word(uint32_t w);
void maud_settle(void);
const char *maud_why(int r);
void maud_ver(char *o, uint32_t id);
void maud_quit(void);
void maud_quiet(void);

/* ---- module m_boot: boot sources in RAM, IC553 backup, discovery / debug read-out, our FPGA's A7 / A8 / AA words ---- */
#ifndef MB_FPGA_MAX                     /* 20261219v07: the product firmware builds with 0x70000 (448 KiB: its own images only, OWN22AT 396 896 bytes; main/firmware/Makefile) */
#define MB_FPGA_MAX   0x80000u          /* DF_BITSTREAM_MAX: what stock streams at most */
#endif
#define MB_DSP_MAX    0x3FFF8u          /* region 1 without its 8-byte tag */
#define DISC_POLLS    256u

struct mb_bk { uint32_t jedec, crc, crc2, used; char tag[4][9]; int blank; };
/* result block of `fpga disc`, little-endian words, written to \DIAG\DISC.BIN as it is */
struct mb_disc {
    uint32_t magic, layout, file_crc, file_len;     /* "O7DC", 2, the bitstream loaded */
    uint32_t conf_done, clocked, cfg_ms, nstatus_fell;
    uint32_t id[3], version, scratch, nscratch, badmagic, link_ok;
    uint32_t status_gate, polls;
    uint32_t level[DISC_POLLS][2];                  /* LEVEL0, LEVEL1 of each poll (one joint sample per frame) */
    uint32_t gate_ms[2], cnt[2][64], corr[2][4];    /* gates of 100 ms and 1 s */
    uint32_t restore_done, restore_clocked, restore_crc;
    uint32_t lost, lost_phase;                      /* layout 2: configuration lost during the read-out: bit 0 CONF_DONE low,
                                                     * bit 1 nSTATUS low; phase 1 after configuration, 2 polls, 3 gate 100 ms, 4 gate 1 s */
};

int  mb_fpga_src(void), mb_dsp_src(void);           /* 1 = the source is the image in RAM, 0 = IC553 */
uint8_t *mb_fpga_buf(void), *mb_dsp_buf(void);
void mb_fpga_set(uint32_t len, uint32_t crc), mb_dsp_set(uint32_t len, uint32_t crc);     /* len 0 = IC553 */
uint32_t mb_fpga_crc(void), mb_dsp_crc_now(void), mb_fpga_length(void), mb_dsp_length(void);
uint32_t mb_crc(uint32_t crc, const uint8_t *p, uint32_t n);
int  mb_ic553_read(uint8_t *buf, struct mb_bk *r, char *why, int cap);
enum { MB_KEPT = 2 };
int  mb_fpga_trial(char *msg, int cap);
int  mb_dsp_trial(char *msg, int cap, int keep);    /* 1 ok, 0 failed (reset, rails off), MB_KEPT = failed after the boot was taken, left RUNNING */
int  mb_dsp_kept(void);                             /* 1 = an own program is kept running (`dsp load ... keep`) */
uint32_t mb_kept_ms(void);
extern uint32_t mb_keep_ms;                         /* longest keep, default 600000 ms */
void mb_keep_close(void);                           /* the kept program: FPGA and DSP in reset, rails reference given back */
struct mb_edge { uint32_t t_us; uint8_t lv; };      /* lv bit 0 = HSK0, bit 1 = HSK1 after the edge */
uint32_t mb_hsk_sample(uint32_t us, struct mb_edge *e, uint32_t max, uint32_t *n_all, uint8_t *start, uint32_t *samples);
int  mb_word(uint32_t w);                           /* one RSPI3 word as df_mux sends it; only while kept */
int  mb_read_reply(uint32_t *v);                    /* 1 = a reply read (HSK0 was high), 0 = none waiting, -1 = RSPI3 did not shift */
#define MB_DBG_N 32u                                    /* words of the first A9 frame (address 0) */
#define MB_DBG_W 61u                                    /* words 0..60 kept (32..40 from revision 4, 41..43 from 10, 44..60 from 11) */
#define MB_DBG_V11 0x46440B08u                          /* VERSION from which words 44..60 exist (ADC SPI capture + replay) */
#define MB_DBG_V4 0x46440408u                           /* VERSION from which words 32..40 and the raw snapshot 64..95 exist */
#define MB_DBG_V10 0x46440A08u                          /* VERSION from which words 41..43 exist (ADC SPI monitor, OWN11.RBF) */
/* our FPGA design's debug block (A9 frames): 0 = refused / not our design; 1 = words 0..31 (32..40 zero: older bitstream);
 * 2 = also 32..40 and, if raw is given, the 32 snapshot words 64..95 */
int  mb_dbg_read(uint32_t w[MB_DBG_W], uint32_t *raw, char *why, int cap);
void mb_dbg_show(const uint32_t *w, void (*pf)(const char *, ...));
void mb_dbg_twice(void (*pf)(const char *, ...));
extern uint32_t mb_dbg_version_seen;                /* VERSION of the last good `fpga dbg` read */
#define MB_OPT_BITS 0x0000FF7Fu                     /* A8 option bits: 0 pass-through, 1..3 pattern, 4 real tone, 5 / 6 ADC format, 9..8 pair mode (rev. 4);
                                                     * 11..10 DFR gain code, 13..12 L status byte, 15..14 pattern frequency (rev. 6, VERSION 46440608) */
#define MB_OPT_V6   0x0000FC00u                     /* the bits only revision 6 knows (older images ignore them) */
int  mb_dcdc_ok(uint32_t w);                        /* a7000000 / a7aa0000 / a7553615 / a7553815 only */
uint32_t mb_dcdc_default(void);                     /* the running own image's A7 default: a7553815 OWN18/18T, else a7553615 */
int  mb_fpga_sets_adc(void);                        /* 1 = our FPGA OWN17/17T/18/18T runs: it sets the ADC up, no priming */
int  mb_dcdc_send(uint32_t w);                      /* our FPGA's DC-DC sync word A7 on RSPI3; 1 sent, < 0 refused / failed */
int  mb_dcdc_restore(void);                         /* before `ifdsp off`: the image's A7 default again if another word was set; 1 = sent */
int  mb_opt_send(uint32_t w);                       /* our FPGA's option word A8 00 00 0o on RSPI3; 1 sent, < 0 refused / failed */
int  mb_adcreplay_send(unsigned k, int test);       /* A8 word a88k0000 (test: a8ck0000), k 0..5, on RSPI3; 1 sent */
int  mb_aa_send(uint32_t w);                        /* our FPGA's DAC-order word AA (AA002000 / AA006000 only); 1 sent */
int  mb_disc_run(struct mb_disc *d, uint32_t want_version, char *why, int cap);     /* want_version 0 = any 4d32xx40 */
const char *mb_fpga_why(void);
void mb_fault_quiet(void);

/* ---- hooks the image provides (diag: m_boot.c) ---- */
void m_boot_keep_end(const char *why);              /* a kept program ended (console line, boot source = IC553 again) */
int  mb_tx_pair(char *what, int cap);               /* 1 = FPGA + IF-DSP sources are an allow-listed TRANSMIT pair */
#endif
