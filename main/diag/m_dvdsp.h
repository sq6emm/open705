/* open705 module DV-DSP (IC602, TMS320C5517 running ICOM's D-STAR program): host-side interface.
 * Protocol table, sequences, sources and confidence: main/diag/M_DVDSP.md. */
#ifndef M_DVDSP_H
#define M_DVDSP_H
#include <stdint.h>

/* ---- requests CPU -> DSP (stock builders FUN_202019f4 .. FUN_20201ef0) ---- */
#define DVQ_IDENT     0x00      /* 1 byte (stock always 0)                 -> frame 00 + 02 */
#define DVQ_CTL       0x01      /* 6 bytes control block                                    */
#define DVQ_TXHDR     0x03      /* 39 bytes: flags 1-3, RPT2, RPT1, UR, MY, MY suffix (no CRC) */
#define DVQ_05        0x05      /* 1 byte, meaning unknown (replicated from stock)          */
#define DVQ_TXSLOW    0x07      /* 7 bytes: one 6-byte slow-data block (plain) + 1          */
#define DVQ_CFG30     0x30      /* 16 bytes, replicated from stock                          */
#define DVQ_CFG31     0x31      /* 10 bytes, replicated from stock                          */
#define DVQ_40        0x40      /* 2 bytes, meaning unknown                                 */
#define DVQ_NETVOICE  0x70      /* 14 bytes [ctr][seq|0x40 end][AMBE 9][slow data 3]  -> 71 */
#define DVQ_QUERY     0x72      /* no payload                                         -> 73 */
#define DVQ_NETHDR    0x74      /* 39 bytes: header of a network stream                     */
#define DVQ_NETHDR2   0x76      /* same, ITAP sub-mode 2                                    */
#define DVQ_NETVOICE2 0x77      /* 14 bytes, ITAP sub-mode 2                          -> 78 */
/* ---- frames DSP -> CPU (stock classifier FUN_201ffc0c) ---- */
#define DVF_VERSION   0x00      /* 20: "1.11-000" (shown) "1.41-000" (checked) + 4 flags    */
#define DVF_STATUS    0x02      /* 2                                                        */
#define DVF_RXHDR     0x04      /* 42: 39 header + CRC (LE) + status                        */
#define DVF_06        0x06      /* 2                                                        */
#define DVF_SLOW      0x08      /* 7: 6 plain slow-data bytes + flags                       */
#define DVF_09        0x09      /* 3                                                        */
#define DVF_EOT       0x0C      /* 2: end of transmission                                   */
#define DVF_41        0x41      /* 6                                                        */
#define DVF_VOICE     0x60      /* 14: voice record                                         */
#define DVF_ACK71     0x71      /* 1: counter of the 70 record taken                        */
#define DVF_R73       0x73      /* 1: answer to 72                                          */
#define DVF_OWNHDR    0x75      /* 42: header of our own TX (terminal mode)                 */
#define DVF_ACK78     0x78      /* 1                                                        */

/* control block, byte 0 */
#define DVC0_TX       0x01      /* transmit: the DSP sends header + voice frames            */
#define DVC0_PTT      0x02      /* PTT pressed (stock sets it before the TX chain is up)    */
#define DVC0_RXBUSY   0x08      /* stock: a DV signal is being received (squelch)           */
#define DVC0_DV       0x10      /* stock: set while DV mode is selected                     */
#define DVC1_AP       0x10      /* byte 1: access point mode                                */
#define DVC2_FAST     0x80      /* byte 2: DV fast data                                     */
#define DVC3_TERMINAL 0x80      /* byte 3: terminal mode                                    */
#define DVC3_STOCK_TERM 0xAA    /* byte 3 as stock sends it in terminal mode (bits 5,3,1: replicated) */
/* status frame byte 0 */
#define DVS_TXRUN     0x01
#define DVS_RX2       0x02
#define DVS_SYNC      0x08
#define DVS_TX        0x10

#define DV_HDR        39
#define DV_SLOW_MAX   48
#define DV_REC_MAX    64

struct dv_state {
    uint8_t  alive;                     /* a version frame arrived since dv_open() */
    char     ver_shown[9], ver_tag[9];  /* payload 0..7 / 8..15 */
    uint8_t  ver_flags[4];
    uint8_t  status[2];
    uint8_t  rxhdr[42], ownhdr[42];
    uint8_t  slow[DV_SLOW_MAX][7];
    uint8_t  rec[DV_REC_MAX][14];
    uint8_t  eot[2], b06[2], b09[3], b41[6];
    uint8_t  ack71, ack78, r73;
    uint16_t n_ver, n_status, n_rxhdr, n_ownhdr, n_slow, n_rec, n_eot, n_06, n_09, n_41, n_ack71, n_ack78, n_r73;
    uint16_t n_sync;                    /* status frames with DVS_SYNC */
    uint16_t n_bad, n_badlen, n_unknown, n_frames, n_sent, n_refused;
    uint8_t n_boot, boot_byte;          /* bytes outside a frame before the first good frame (the DSP coming out of reset), the last of them */
    uint8_t  last_unknown;
    uint8_t  ctl[6];                    /* control block sent last */
    uint8_t  ack_miss;                  /* 71 counters that did not follow the previous one */
};
extern struct dv_state dv;
extern int dv_verbose;                  /* 1: every frame also as a console line */

/* bring-up: PWRS must be on. FPGA configuration, boot select 3, DRESDD released, DSP_PD low, RSPI0;
 * waits for the version frame (2 s), else sends the identify request and waits again (stock FUN_201fb8e8).
 * 0 = running; else a text in *why. */
int  dv_open(const char **why);
void dv_close(void);                    /* DSP and FPGA back in reset, RSPI0 / RSPI3 / RSPI4 off, pins at the idle set */
int  dv_send(uint8_t type, const uint8_t *p, int n);   /* 1 sent, 0 RSPI0 does not shift, -1 refused (guard / size) */
void dv_poll(void);                     /* read what the DSP holds (DSP_REQ high or a frame in progress) */
int  dv_wait(const uint16_t *counter, uint16_t at_least, uint32_t ms);   /* polls until *counter >= at_least; 1 = reached */
void dv_idle(uint32_t ms);              /* polls for ms */
int  dv_req(void);                      /* DSP_REQ level  */
int  dv_demp(void);                     /* DSP_DEMP level */
void dv_pd(int level);                  /* DSP_PD: 1 = power-down request (the link goes silent), 0 = run */
int  dv_ctl(uint8_t b0, uint8_t b1, uint8_t b2, uint8_t b3, uint8_t b4, uint8_t b5);
int  dv_ctl_allowed(const uint8_t *p);  /* transmit bits only in terminal mode or after tx-arm */
int  dv_cfg_stock(void);                /* requests 30 and 31 with the stock values (replicated from stock) */
int  dv_ident(void);                    /* request 00 -> version frame; 1 = arrived */

/* D-STAR helpers on the CPU side */
uint16_t dv_crc(const uint8_t *p, int n);                       /* P_FCS: CRC-CCITT reflected, init ffff, inverted */
void dv_header(uint8_t *h39, uint8_t f1, const char *rpt2, const char *rpt1, const char *ur, const char *my, const char *sfx);
int  dv_header_ok(const uint8_t *h42);                          /* 1 = the CRC of a 04 / 75 frame is right */
void dv_scramble3(uint8_t *d, const uint8_t *s);                /* slow data in voice records: xor 70 4f 93 */
int  dv_message(char *out21);                                   /* 20-character message from the 08 blocks 40..43; chars found */
int  dv_data(uint8_t *out, int cap);                            /* bytes of the 3n blocks (GPS / DV data) */
void dv_field(char *out9, const uint8_t *f, int n);
#endif
