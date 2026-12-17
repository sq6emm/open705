/* open705 module m_boot - IC553 backup, FPGA / IF-DSP boot sources from the SD card, discovery read-out (M_BOOT.md).
 * m_boot.c: console commands, files, guards, allow-lists. main/drivers/dspfpga.c (M1.2; was m_boot_glue.h inside t_dsp.c): everything
 * that touches the pins, declared in main/drivers/dspfpga.h. */
#ifndef M_BOOT_H
#define M_BOOT_H
#include "diag.h"
#include "dspfpga.h"                                /* main/drivers/dspfpga.h: mb_* of the hardware side */

/* m_boot.c */
void m_boot_ic553_cmd(char *arg), m_boot_fpga_cmd(char *arg), m_boot_dsp_cmd(char *arg);
void m_boot_fault(void);
int  m_boot_dsp_auto(const char *file, uint32_t want_crc, char *why_not, int cap);    /* module RADIO autostart: 1 = IF-DSP source = file */
const char *mb_allowed_what(int fpga, uint32_t crc, uint32_t len);    /* own allow-lists: the image's name, 0 = not allowed */
int  mb_tx_pair(char *what, int cap);              /* 08M: 1 = FPGA + IF-DSP sources are an allow-listed TRANSMIT pair (name in what) */
const char *m_boot_dsp_name(void), *m_boot_fpga_name(void);                         /* "" = IC553 */
int  m_boot_fpga_auto(const char *file, uint32_t want_crc, char *why_not, int cap);   /* module RADIO autostart: 1 = FPGA source = file (allow-list or CRC = want_crc) */
void m_boot_keep_end(const char *why);              /* a kept program ended (console line, boot source = IC553 again) */
void m_boot_before_cmd(const char *line);           /* main.c: any line but `dsp pins|word|status|release` ends a kept program first */
void m_boot_poll(void);                             /* main loop: the keep's time limit */
#endif
