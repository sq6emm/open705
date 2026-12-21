/* open705 sub firmware - shared declarations */
#ifndef FW_H
#define FW_H
#include "hw.h"

#define FW_IDENT   "O705D1"     /* report bytes 3..8  (stock: "120E00") */
#define FW_IDENT2  "212D01"     /* report bytes 9..14 (stock: "101E00"); anything but "000000" */
#define FW_VERSION 0x0212       /* 1.00: diagnostic commands + 1 s test gate; 2.00: operate functions; 2.10: IWDG, link watchdog; 2.11: FD 15 PLL restart; 2.12: centred IF plan (PROTOCOL.md) */

enum { MODE_OPERATE = 0, MODE_STANDBY = 1, MODE_PANEL = 2 };
#define CMD_SIZE 22
#define REP_SIZE 0x36

extern volatile uint32_t ms;                 /* SysTick milliseconds (stops in standby) */
extern volatile uint8_t mode;
extern volatile uint8_t cmd[CMD_SIZE];       /* command struct written by FC frames */
extern uint8_t rep[REP_SIZE];                /* report image */
extern uint32_t ram_test_result;
extern uint8_t matrix[3];
extern uint16_t keyword;
extern uint8_t boot_flags;                   /* RCC_CSR >> 24 at start (the flags are cleared then) */
extern uint8_t iwdg_on;

/* RAM 0x20001C00..0x20001C0B: kept through a system reset (the boot block clears only 0x20000000..0x20001BFF,
 * the start-up RAM test stops below it): "go to the updater" across the reset that stops the IWDG */
#define KEEP_ADDR  0x20001C00u
#define KEEP_MAGIC 0x55504454u               /* "TDPU"; +8: the backlight level (TIM2 CCR1) */

/* link.c */
enum { LS_IDLE, LS_RX, LS_TXREQ, LS_TX };
extern volatile uint8_t link_state;
extern volatile uint8_t mode_req;            /* A1..A4 received */
extern volatile uint8_t cmd_dirty, req_dirty;
extern volatile uint8_t diag_pending;
extern uint8_t diag_buf[64];
extern volatile uint8_t diag_len;
extern volatile uint16_t link_rx_frames, link_rx_errors, link_tx_frames, link_tx_fail;
extern volatile uint16_t link_sctrg_falls;   /* SCTRG falling edges (main -> sub transactions begun) */
extern uint8_t link_recoveries;              /* link watchdog: link resets since start */
extern uint8_t link_txbuf[128];
void link_init(void);
void link_exti(void);
void link_poll(void);
int  link_send(unsigned n);                  /* frame in link_txbuf; 0 = started, -1 = busy */
int  link_tx_result(void);                   /* 0 = in progress / nothing, 1 = sent, 2 = failed (reading clears) */
unsigned link_frame(uint8_t kind, uint8_t head, const uint8_t *data, unsigned n);   /* -> link_txbuf */
void link_quiesce(void);
void link_recover(void);
int  link_watch(void);                       /* main loop: 0 ok, 1 link reset done, 2 give up -> updater */

/* board.c */
void board_gpio_standby(int full);
void tim2_init(void);
void board_run_enter(void);
void board_run_leave(void);
void backlight_set(unsigned level);
void delay_us(unsigned us);
uint16_t adc_read(unsigned ch);              /* 12 bit, 0xFFFF = timeout */
void matrix_scan(void);
/* LMX2571 power-up timing (TI SNAS654A): 7.5.1 (p.15) "Wait 100 us for the internal LDOs to become stable" after CE HIGH,
 * then R0 RESET=1, R60..R1, R0 last; 7.6.31 (p.34) after leaving power-down (POWERDOWN 0 or CE HIGH) "a 100-us wait-time is
 * recommended before programming R0" (FCAL_EN = 1). delay_us(n): about 1.5 n us on the chip (a turn of its loop is 12 cycles at
 * 16 MHz, 2 turns per us), 0.875 n us in the emulator (one cycle per instruction, 7 a turn). */
#define PLL_CE_SETTLE_US   2000u     /* CE HIGH -> RESET word: 20 x the 100 us (2.12: 200) */
#define PLL_RESET_US        200u     /* RESET word -> start-up set (no wait required; kept from 2.12) */
#define PLL_SET_US          200u     /* start-up set -> LO registers / R0 (kept from 2.12) */
#define PLL_PD_EXIT_US      200u     /* POWERDOWN 0 -> R0 with FCAL_EN: 2 x the 100 us (2.12: only the changed LO words) */
#define PLL_PRIME_US       5000u     /* first FD 15 after CE: priming start (FCAL) -> power-down -> the restart (op.c tune) */
void pll_enable(void);
void pll_write(uint8_t reg, uint16_t val);
unsigned pll_load_table(void);
unsigned pll_init_default(void);
extern uint16_t pll_words, pll_r0;
void fpga_word(uint32_t w);

/* op.c */
void op_reset(void);
void op_poll(void);
unsigned op_tune(uint32_t hz, unsigned plan, uint8_t *flags);
int  op_ready(uint8_t *band);
unsigned op_band(uint32_t hz);
unsigned op_status(uint8_t *o);
void op_console(void);
void op_shadow_lost(void);
void op_pll_raw(int started);
uint32_t op_lo(void);
uint32_t op_word(void);


/* diag.c */
unsigned diag_exec(const uint8_t *in, unsigned n, uint8_t *out);     /* -> response payload length */
void diag_tick(void);                        /* 1 ms, from SysTick: transmit gate watchdog */
void diag_poll(void);                        /* main loop: LED pattern */
int  led_override(uint8_t *bits);
void tx_gate_off(void);                      /* mode change: gates low, hold ended */
int  gate_busy(void);                        /* a gate is open or the hold is enabled */
void tx_console(void);
extern volatile uint8_t gate_state;          /* bit 0 TXS, bit 1 VTXS, bit 2 UTXS as driven */
void adc6(uint16_t v10[6]);                  /* ALC VDL THML BTSENC VIN TEMP, 10 bit (0xFFFF = the conversion failed) */
int  auto_report_set(unsigned period_10ms, unsigned mask);
void keys_snapshot(uint16_t raw12[4]);

/* con.c */
void con_init(void);
void con_off(void);
void con_poll(void);
void con_flush(void);
void con_printf(const char *fmt, ...);
int  con_getc(void);

void boot_updater(void);
void enter_updater(void);
#endif
