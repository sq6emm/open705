/* open705 driver - boot images of the FPGA and the IF-DSP: CRC-32 of an image and its look-up in an allow-list, and the
 * owner's rule "no ICOM code is run" (2026-12-09) as one function (main/drivers/bootimg.c; milestone M1.2, docs/M1_SPLIT_PLAN.md 2).
 * The lists are the image's own: diag keeps ICOM's list (to recognise and refuse ICOM's images, and for `ic553 extract`)
 * and the lists of our images it accepts (main/diag/m_boot.c); the product firmware keeps its embedded-image list. */
#ifndef DRV_BOOTIMG_H
#define DRV_BOOTIMG_H
#include <stdint.h>

struct img_allow { uint32_t crc, len; const char *what; };     /* one image: CRC-32 of its bytes, length, name */
#define IMG_N(l) ((unsigned)(sizeof (l) / sizeof (l)[0]))
/* the entry of crc AND len in the list; 0 = not on it */
const struct img_allow *img_allowed(const struct img_allow *l, unsigned n, uint32_t crc, uint32_t len);
/* CRC-32 (the one of main/drivers/dspfpga.c mb_crc, as `ic553 extract` and zip compute it) of n bytes; poll (may be 0) is called
 * after every 32 KiB block */
uint32_t img_crc(const uint8_t *p, uint32_t n, void (*poll)(void));
/* the owner's rule: 1 = the image is ICOM's (icom = its entry in the caller's list of ICOM's images, 0 = not ICOM's) and this
 * build runs no ICOM code - it must be refused. Only an emulation build (-DICOM_CODE: its rigs model ICOM's images) returns 0
 * for an ICOM image. IC553 (ICOM's images in the radio's flash) is never booted by a build without -DICOM_CODE: that path is
 * not compiled in at all (main/drivers/dspfpga.c dsp_source). */
int img_icom_refused(const struct img_allow *icom);
#endif
