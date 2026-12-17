/* open705 bootloader - RZ/A1H USB 2.0 function controller, channel 0 (USB200 @ 0xE8010000).
 * Register offsets and the values written by usb0.c come from the STOCK firmware's USB0 driver
 * (IC-705 E1.40 main app, device struct base literal at 0x20246B28 / 0x2024A3D4):
 *   hw init        FUN_20245bd4      stop        FUN_20245ed4
 *   VBUS level     FUN_2024617c      (INTSTS0 & 0x80)
 *   CFIFO select   FUN_20246b38      D0FIFO select FUN_202468e8   D1FIFO select FUN_20246564
 *   CFIFO write    FUN_20246964      D1FIFO write FUN_2024639c    D0FIFO read  FUN_20246718
 *   pipe config    FUN_20247984      control/irq  FUN_20246d94
 * The layout is the Renesas USBHS / R8A66597 family one. */
#ifndef USB0_H
#define USB0_H
#include <stdint.h>

#define USB0_BASE   0xE8010000u
#define U16(off)    (*(volatile uint16_t *)(USB0_BASE + (off)))
#define U32(off)    (*(volatile uint32_t *)(USB0_BASE + (off)))
#define U8(off)     (*(volatile uint8_t  *)(USB0_BASE + (off)))

#define SYSCFG0     0x00    /* USBE 0001, UPLLE 0002, UCKSEL 0004, DPRPU 0010, DRPD 0020, DCFM 0040, HSE 0080 */
#define BUSWAIT     0x02
#define SYSSTS0     0x04    /* LNST 0003 */
#define DVSTCTR0    0x08    /* RHST 0007 (2 = full speed, 3 = high speed) */
#define D0FBCFG     0x10
#define D1FBCFG     0x12
#define CFIFO       0x14
#define D0FIFO      0x18
#define D1FIFO      0x1C
#define CFIFOSEL    0x20    /* MBW 0C00 (0800 = 32 bit), ISEL 0020, CURPIPE 000F */
#define CFIFOCTR    0x22    /* BVAL 8000, BCLR 4000, FRDY 2000, DTLN 0FFF */
#define D0FIFOSEL   0x28
#define D0FIFOCTR   0x2A
#define D1FIFOSEL   0x2C
#define D1FIFOCTR   0x2E
#define INTENB0     0x30
#define INTENB1     0x32
#define BRDYENB     0x36
#define NRDYENB     0x38
#define BEMPENB     0x3A
#define SOFCFG      0x3C
#define INTSTS0     0x40    /* VBINT 8000 RESM 4000 SOFR 2000 DVST 1000 CTRT 0800 BEMP 0400 NRDY 0200 BRDY 0100
                               VBSTS 0080 DVSQ 0070 VALID 0008 CTSQ 0007 */
#define INTSTS1     0x42
#define BRDYSTS     0x46
#define NRDYSTS     0x48
#define BEMPSTS     0x4A
#define FRMNUM      0x4C
#define USBADDR     0x50
#define USBREQ      0x54
#define USBVAL      0x56
#define USBINDX     0x58
#define USBLENG     0x5A
#define DCPCFG      0x5C
#define DCPMAXP     0x5E
#define DCPCTR      0x60    /* BSTS 8000 SQCLR 0100 SQSET 0080 PBUSY 0020 CCPL 0004 PID 0003 */
#define PIPESEL     0x64
#define PIPECFG     0x68    /* TYPE C000 (4000 bulk, 8000 int) DBLB 0200 CNTMD 0100 SHTNAK 0080 DIR 0010 EPNUM 000F */
#define PIPEBUF     0x6A    /* BUFSIZE 7C00 ((n+1)*64 bytes) BUFNMB 007F */
#define PIPEMAXP    0x6C
#define PIPEPERI    0x6E
#define PIPECTR(n)  (0x6E + 2 * (n))   /* n = 1..9: ACLRM 0200 SQCLR 0100 SQSET 0080 PBUSY 0020 PID 0003 */
#define SUSPMODE    0x102   /* SUSPM 4000 */

#define FIFO_BVAL   0x8000u
#define FIFO_BCLR   0x4000u
#define FIFO_FRDY   0x2000u
#define FIFO_MBW32  0x0800u
#define FIFO_ISEL   0x0020u
#define PID_NAK     0u
#define PID_BUF     1u
#define PID_STALL   2u

#define CPG_STBCR7  0xFCFE0430u         /* bit 1 = MSTP71 = USB0 (stock FUN_20245bd4, literal 0x20246B2C) */

/* internal API (mon uses these for the `usb` command) */
struct usb_stat {
    uint8_t up, vbus, pullup, forced, addr_state, configured, dtr, speed;
    uint16_t syscfg, intsts0, dvstctr;
    uint32_t n_reset, n_setup, n_stall, rx_bytes, tx_bytes, tx_drop;
};
void usb0_stat(struct usb_stat *s);
extern void (*con_sink)(const void *p, int n);   /* when set, con_write() is diverted (gdb qRcmd capture) */
void con_flush(uint32_t timeout_ms);             /* push pending TX to the host (bounded) */
int  usb0_brk_arm(void);      /* 0 = armed (or no link), 1 = host data already pending: do not run */
void usb0_brk_disarm(void);
void usb0_brk_ack(void);
#endif
