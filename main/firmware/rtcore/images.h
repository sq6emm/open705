/* open705 product firmware - the FPGA and IF-DSP images built into this firmware (images.c, main/firmware/images/). */
#ifndef IMAGES_H
#define IMAGES_H
#include <stdint.h>
#define IMG_DSP_USBIF_CRC 0xAEB04D84u
/* CRC-check both built-in images against this firmware's allow-list, refuse ICOM's (main/drivers/bootimg.c img_icom_refused), copy them
 * into main/drivers/dspfpga.c's RAM stores (the boot sources then; IC553 is never one in this build); 1 ok, 0 = refused (why says why) */
int images_load(char *why, int cap);
extern uint32_t img_fpga_crc_seen, img_dsp_crc_seen;     /* the CRC-32 of the last check */
#endif
