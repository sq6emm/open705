/* open705 diagnostic firmware - additions to the sub-CPU link (main/drivers/subcpu.c) for the open sub-CPU
 * diagnostic firmware (identity "O705..", frames FD <cmd> <args> FE -> FD <cmd> <status> <data> FE,
 * sub/subfw/diag.c) and the sub-CPU firmware updater (main/diag/subflash.c). */
#ifndef SUB_DIAG_H
#define SUB_DIAG_H
#include <stdint.h>

#define SUB_FD_MAX 48
extern int sub_fw_open;                 /* -1 identity not read in this session, 0 other firmware, 1 "O705.." */
extern uint8_t sub_fd[SUB_FD_MAX];
extern int sub_fd_n;
int sub_diag(uint8_t cmd, const uint8_t *args, int nargs, uint8_t *data, int max, uint8_t *status, uint32_t ms);
const char *sub_diag_status(uint8_t st);    /* 00 ok, E0 unknown command, E1 argument, E2 mode, E3 refused */

/* FD command numbers */
enum { SD_IDENT = 0x01, SD_SELFTEST = 0x02, SD_GPIO = 0x03, SD_LED = 0x04, SD_ADC = 0x05, SD_EEPROM = 0x06, SD_INPUTS = 0x07,
       SD_PLL_INIT = 0x10, SD_PLL_WRITE = 0x11, SD_PLL_OFF = 0x12, SD_FPGA_WORD = 0x13, SD_FPGA_FREQ = 0x14,
       SD_TX_ARM = 0x20, SD_TX_KEY = 0x21, SD_TX_OFF = 0x22,
       /* open sub firmware 2.00 and later (subfw/PROTOCOL.md) */
       SD_TUNE = 0x15, SD_TX_HOLD = 0x30, SD_TX_ALIVE = 0x31, SD_TX_STATUS = 0x33, SD_OP_STATUS = 0x34, SD_AUTO_REPORT = 0x35 };
#define SUB_OPEN_V2 0x0200              /* first version with TUNE, the continuous transmit gate (TX_HOLD / TX_ALIVE), the status commands */
#define SUB_OPEN_V212 0x0212           /* FD 15 TUNE with a fifth byte: the IF plan (0 ICOM's, 1 centred IF; sub/subfw/ifplan.h) */
int sub_open_version(uint32_t ms);      /* FD 01 of the open firmware: version (0x0200 = 2.00), or -1 (not the open firmware / no answer) */

/* subflash.c */
#define SUBFLASH_WORD "REPLACE-SUB-FIRMWARE"
#define SUBFLASH_DAT  "/DIAG/SUB.DAT"       /* fixed place of the official .dat for the LCD button */
void subflash_cmd(char *arg);               /* console: subflash check | diag <word> | icom <path> <word> [openstub] */
void subflash_page_draw(void);              /* LCD page "SUB-CPU" */
int  subflash_page_touch(int x, int y);     /* 1 = the touch was on one of the page's buttons */
void subflash_poll(void);                   /* main loop: runs what a button asked for */
extern uint32_t subflash_embedded_crc;      /* CRC-32 the embedded diagnostic image carries (its word at 0xFFF0) */
#endif
