/* open705 diagnostic firmware - the RF/PA serial bus (MDAT P6_0, MCK P6_1, RFSTB P6_2, PASTB P6_5),
 * bit-banged; see rf_bus.c for sources and limits. */
#ifndef RF_BUS_H
#define RF_BUS_H
#include <stdint.h>
enum { RFB_OK = 0, RFB_E_STATE = -1, RFB_E_LINE = -2, RFB_E_DENIED = -3 };
int  rfb_open(void);                            /* checks the idle state the rails set leaves; 0 ok */
void rfb_close(void);                           /* bus lines low, read-back buffers off */
int  rfb_bits(const uint8_t *b, int nbits);     /* byte 0 first, LSB first, MDAT valid on the rising MCK edge; no strobe */
int  rfb_rf(const uint8_t f[5]);                /* 40 bits + RFSTB pulse; documented receive frames only */
int  rfb_pa(const uint8_t f[3]);                /* 24 bits + PASTB pulse; documented receive frames only */
int  rfb_idle(void);                            /* 40 zero bits + RFSTB, 24 zero bits + PASTB (stock FUN_2011f254) */
/* 0.6, receive path (rf_path.c): chain outputs enabled, DAC selects held inactive, no DAC word ever */
int  rfb_outputs_on(void);                      /* after rfb_open() + rfb_idle(): DMSTB / DPSTB driven high + read back, then RESL high */
void rfb_outputs_off(void);                     /* RESL low, selects released (inputs) */
int  rfb_outputs_are_on(void);
int  rfb_reopen(void);                          /* the bus while the outputs are enabled */
int  rfb_rx_rf(const uint8_t f[5]);             /* any RF frame without TXIFS / HFTXFS */
int  rfb_rx_pa(const uint8_t f[3]);             /* any PA frame without the HTX set coil */
const char *rfb_error(void);                    /* text of the first error since rfb_open() */
int  rfb_pin_rb(void);                          /* probe (needs the idle set driven): 1 = PPR with PBDC shows the wire of an output */
int  rfb_wire(int port, uint16_t bit);          /* level on the wire of a port output (PPR, PBDC set for the read) */
extern uint8_t rfb_rb;                          /* result of the last probe; 0 = outputs driven high are judged on the latch */
extern unsigned rfb_edges;                      /* MCK edges since rfb_open(), each read back */
#endif
