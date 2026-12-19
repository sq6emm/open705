/* open705 product firmware - D-STAR DV framing + GMSK modem for D-PRS (docs/APRS.md 6). GPL-3. NO voice: the AMBE bits are neither
 * decoded nor encoded (transmit sends the standard "silence" frame). Built from public descriptions of the JARL D-STAR system:
 * 4800 bit/s GMSK BT 0.5 (h = 0.5: +-1200 Hz), bit sync 1010.., frame sync 111011001010000, the 41-byte radio header (flags 3,
 * RPT2 8, RPT1 8, UR 8, MY 8, MY suffix 4, CRC-16 X.25 2) coded rate 1/2 K = 3 (1 + D + D^2 first, 1 + D^2), 2 tail bits -> 660 bits,
 * interleaved 24 x 28/27 and scrambled (x^7 + x^4 + 1, all ones); then 20 ms frames of 72 voice + 24 slow-data bits, every 21st
 * slow-data field the data sync 55 2D 16, the others XOR 70 4F 93; slow data in 6-byte blocks (type | length, 5 bytes) over two
 * frames: 0x3n GPS / D-PRS text, 0x40..43 the 20-character message, 0x66 filler; end pattern 55 55 55 55 C8 7A. Bytes LSB first.
 * Interoperability with ICOM radios is NOT verified (no D-STAR signal or JARL document was available): see docs/APRS.md 6.3. */
#ifndef DSTAR_H
#define DSTAR_H
#include <stdint.h>

#define DSTAR_HDR_BYTES 41
#define DSTAR_HDR_BITS 660
enum { DSTAR_EV_HEADER = 1, DSTAR_EV_GPS = 2, DSTAR_EV_TEXT = 3, DSTAR_EV_END = 4 };
typedef void (*dstar_cb)(void *user, int kind, const uint8_t *p, int n);

struct dstar_hdr { uint8_t flag[3]; char rpt2[9], rpt1[9], ur[9], my[9], sfx[5]; uint8_t crc_ok; };
void dstar_hdr_parse(const uint8_t h[DSTAR_HDR_BYTES], struct dstar_hdr *o);
/* header bytes of a DV transmission: flags 0, the four calls (padded to 8 / 4 with spaces), the CRC */
void dstar_hdr_make(uint8_t h[DSTAR_HDR_BYTES], const char *rpt2, const char *rpt1, const char *ur, const char *my, const char *sfx);
int  dstar_hdr_encode(const uint8_t h[DSTAR_HDR_BYTES], uint8_t bits[DSTAR_HDR_BITS]);     /* FEC + interleave + scramble: 660 bits */
int  dstar_hdr_decode(const uint8_t bits[DSTAR_HDR_BITS], uint8_t h[DSTAR_HDR_BYTES]);      /* 0 = CRC good */
/* D-PRS: "$$CRCxxxx,<TNC2 packet>\r" (CRC-16 X.25 of the text after the comma, 4 hex digits); 1 = good */
int  dprs_make(const char *tnc2, char *o, int cap);
int  dprs_check(const char *line);

/* the whole transmission as bits: preamble, sync, header, nframes voice frames (silence + slow data), end pattern */
int  dstar_tx_bits(const uint8_t h[DSTAR_HDR_BYTES], const char *gps, const char *msg20, int nframes, uint8_t *bits, int cap);
/* GMSK modulator: the instantaneous frequency (Hz) at 48 kS/s, 10 samples a bit, Gaussian BT 0.5, +-1200 Hz (bit 1 = -) */
struct gmsk_tx { const uint8_t *bits; int nbits, k; };
void gmsk_tx_init(struct gmsk_tx *t, const uint8_t *bits, int nbits);
int  gmsk_tx_run(struct gmsk_tx *t, int16_t *out, int n);

/* receiver: FM discriminator on the 12 kS/s IQ -> bits (DPLL at 4800 bit/s, 2.5 samples a bit) -> sync / header / frames */
struct dstar_rx {
    float pi, pq, lp, dc, x1;
    int32_t pll;
    uint32_t sr;                            /* the last 32 bits */
    uint8_t st;                             /* 0 search, 1 header, 2 frames */
    int nb;
    uint8_t hb[DSTAR_HDR_BITS];
    uint8_t fb[96]; int fbits, frame;
    uint8_t sd[6]; int sdn, half;           /* slow data block being assembled */
    char gps[128]; int ngps;
    char txt[21]; uint8_t txt_mask;
    uint32_t samples, dcd_s, lost_sync;
    uint32_t headers, hdr_bad, frames, syncs, ends;
    dstar_cb cb; void *user;
};
void dstar_rx_init(struct dstar_rx *d, dstar_cb cb, void *user);
void dstar_rx_iq(struct dstar_rx *d, const int32_t *iq, int n);
int  dstar_rx_dcd(const struct dstar_rx *d);
#endif
