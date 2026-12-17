/* open705 diagnostic firmware - RIIC master, polled (i2c.c) */
#ifndef I2C_H
#define I2C_H
#include <stdint.h>
enum { I2C_OK = 0, I2C_NACK = -1, I2C_TIMEOUT = -2, I2C_NACK_DATA = -3, I2C_DENIED = -4 };
int  i2c_open(int ch);                      /* module clock, pins P1_(2ch)/(2ch+1) to function 1, bus set-up */
void i2c_close(int ch);                     /* pins back to port mode (direction untouched), module clock off */
int  i2c_probe(int ch, uint8_t addr);       /* address + STOP: I2C_OK = ACK */
int  i2c_read(int ch, uint8_t addr, uint32_t reg, int reglen, uint8_t *buf, int n);
int  i2c_write(int ch, uint8_t addr, uint8_t reg, const uint8_t *buf, int n);   /* refuses the EEPROMs and the charger */
const char *i2c_err(int e);
#define ICR1  0xFCFEF802u
#define IRQRR 0xFCFEF804u
#endif

/* debug aids (m_dbg.c) */
struct i2c_dbg { uint32_t n, unstuck; uint8_t ch, step, sr1, sr2, cr1, cr2, mr3, req; };
extern struct i2c_dbg i2c_dbg;
extern uint8_t i2c_cfg[4][3];
uint8_t i2c_req_mode(int ch);
void m_dbg_i2c_cmd(char *arg);
void m_dbg_peek_cmd(char *arg);
