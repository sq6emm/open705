/* open705 product firmware - the FPGA and IF-DSP images built into this firmware (main/firmware/images/images.S, MANIFEST).
 *
 * The no-ICOM rule (owner 2026-12-09) in the product, three ways:
 *   1 this firmware's allow-list has OUR images only (OWN18, 24D; 24B until v07): an image that is not on it is not loaded;
 *   2 an image whose CRC / length is ICOM's (the list below, from main/diag/m_boot.c) is refused by main/drivers/bootimg.c
 *     img_icom_refused() before anything else - this build has no -DICOM_CODE, so that function refuses;
 *   3 the boot sources are the drivers' RAM stores (mb_fpga_set / mb_dsp_set): main/drivers/dspfpga.c never reads IC553 for an
 *     image in a build without -DICOM_CODE (dsp_source() refuses), and the product has no command that sets a source back
 *     to IC553.
 * Every RX start checks the CRC of both images in flash-copied RAM, copies them into the stores and checks the copies again. */
#include "rt.h"
#include "bootimg.h"
#include "dspfpga.h"
#include "images.h"
#include "tx.h"

extern const uint8_t img_fpga[], img_fpga_end[], img_dsp[], img_dsp_end[];

/* the only images this firmware loads */
#if TX_BUILD                                 /* M2: the transmit pair (receives as OWN18 + 24D) */
const struct img_allow fw_allow_fpga[] = { { 0x9565D86Du, 396896u, "open705 FPGA OWN22AT" } };   /* 20261219v07: OWN22AT = OWN20WT (RDS + wide IQ) + the DV-DSP boot buffer (words AD / AE), fpga/STATUS.md; OWN19T de6d816b until 20261218v48; 20261218v33: OWN19T = OWN18T + the RDS baseband on DFR_RXIF in WFM (fpga/rtl/wfm_rx.v); OWN18T 1b367ea5 until v31 */
const struct img_allow fw_allow_dsp[]  = { { 0x8710A103u, 134992u, "open705 IF-DSP 27E" } };   /* 20261225 (issue 12): 27E = 27C + CESSB (7E 0E; 27C c5641862 until 20261225v49); 20261225 (issue 7): 27C = 27A + the recorder (7E 0C bit 1; 27A 5891b3d8 until 20261224v02); 20261219v12: 27A = 25W + src/apath.inc (7E 0C / 7E 0D, the CPU audio paths; 25W c6861a06 until 20261219v11); 20261219v07: 25W = 25U + src/wide.inc (7E 57 / 7E 58) + the receive tone squelch 7E 0B (25U 1f87abe6 until 20261218v48); 20261218v17: 25U = 25S + the 0x18 codec board variant (straps FLAG11 / FLAG12); 20261218v13: 25S + FM atan2 discriminator, 300 Hz audio high-pass, the noise detector on the old value; 20261217v09: 25S = 25Q + the speaker queue flushed at the start of every frame (the CW side tone rasped: SPORT2 B ran empty ~110 times a second) + FM / DV Bessel channel filters (FM rasped); 25Q (e6370b05) 20261216v07..20261217v03: 25Q = 25O + the BT MOD gain 7E 0A (dsp/CONTRACT.md 7.1); 25O (efa5ecde) 20261216v05..v06 = 25M + the Bluetooth headset audio; 25M until 20261216v04 */
#else
const struct img_allow fw_allow_fpga[] = { { 0x047E888Du, 370173u, "open705 FPGA OWN18" } };
const struct img_allow fw_allow_dsp[]  = { { 0xC56BCD3Cu, 104568u, "open705 IF-DSP 24D" } };
#endif
/* ICOM's images (705E 1.40, IC553), only to recognise and refuse them */
const struct img_allow fw_icom[] = { { 0x82EB6EA3u, 348812u, "ICOM's FPGA bitstream 3.00" }, { 0x28D03A6Au, 144348u, "ICOM's IF-DSP program 3.06" } };
uint32_t img_fpga_crc_seen, img_dsp_crc_seen;

static void poll(void) { wdt_feed(); }
static int check(const char *what, const uint8_t *p, uint32_t n, const struct img_allow *own, uint32_t *seen, char *why, int cap)
{
    uint32_t crc = img_crc(p, n, poll);
    const struct img_allow *a = img_allowed(fw_icom, IMG_N(fw_icom), crc, n);
    *seen = crc;
    if (img_icom_refused(a)) { snprintf_(why, cap, "%s %u bytes crc32 %08x is %s: ICOM code is not run", what, n, crc, a->what); return 0; }
    if (!img_allowed(own, 1, crc, n)) { snprintf_(why, cap, "%s %u bytes crc32 %08x is not this release's image (%08x, %u)", what, n, crc, own->crc, own->len); return 0; }
    return 1;
}

int images_load(char *why, int cap)
{
    uint32_t nf = (uint32_t)(img_fpga_end - img_fpga), nd = (uint32_t)(img_dsp_end - img_dsp), c;
    mb_fpga_set(0, 0); mb_dsp_set(0, 0);
    if (!check("FPGA image", img_fpga, nf, fw_allow_fpga, &img_fpga_crc_seen, why, cap)) return 0;
    if (!check("IF-DSP image", img_dsp, nd, fw_allow_dsp, &img_dsp_crc_seen, why, cap)) return 0;
    if (nf > MB_FPGA_MAX || nd > MB_DSP_MAX) { snprintf_(why, cap, "image larger than the driver's store"); return 0; }
    memcpy(mb_fpga_buf(), img_fpga, nf);
    memset(mb_dsp_buf(), 0xFF, MB_DSP_MAX + 8u);
    memcpy(mb_dsp_buf(), img_dsp, nd);
    nd = (nd + 3u) & ~3u;                                    /* whole words (24B: 110348 already is) */
    if ((c = img_crc(mb_fpga_buf(), nf, poll)) != img_fpga_crc_seen) { snprintf_(why, cap, "FPGA image copy: crc32 %08x", c); return 0; }
    if ((c = img_crc(mb_dsp_buf(), nd, poll)) != img_dsp_crc_seen) { snprintf_(why, cap, "IF-DSP image copy: crc32 %08x", c); return 0; }
    mb_fpga_set(nf, img_fpga_crc_seen);
    mb_dsp_set(nd, img_dsp_crc_seen);
    log_printf("rx: images: %s %u bytes crc32 %08x, %s %u bytes crc32 %08x (built in, checked)", fw_allow_fpga[0].what, nf, img_fpga_crc_seen,
               fw_allow_dsp[0].what, nd, img_dsp_crc_seen);
    return 1;
}
