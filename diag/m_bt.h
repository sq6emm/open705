/* open705 - Bluetooth module HRM1016 (IC1131) host-side driver: see M_BT.md.
 * Hooks used by existing files (one line each): main.c (command `bt`, help line), plat.c (bg_poll, con_getc),
 * out.c (cq_put), tests.c (m_bt_rows.h twice). */
#ifndef M_BT_H
#define M_BT_H
#include <stdint.h>
void m_bt_cmd(char *arg);                       /* console: bt <subcommand ...> */
void m_bt_poll(void);                           /* from bg_poll(): receiver, events, console-over-Bluetooth output */
int  m_bt_con_getc(void);                       /* console input that arrived over the Bluetooth serial channel, -1 = none */
void m_bt_con_out(const char *s, uint32_t n);   /* console output tap (out.c cq_put) */
#endif
