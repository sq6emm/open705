/* open705 product firmware - the CW skimmer's telnet spot server for the RBN Aggregator (rbn.c, docs/RBN.md). Only <stdint.h> here
 * (and the dg spot type for rbn_line). Settings rbnfeed (0/1, default 0), rbnport (default 7300); console `rbn`. */
#ifndef RBN_H
#define RBN_H
#include <stdint.h>

#define RBN_PORT_DEF 7300u
struct rbn_cfg { uint8_t on; uint16_t port; };
extern struct rbn_cfg rbn_cfg;
extern uint32_t rbn_lines, rbn_logins;
int  rbn_cfg_check(const char *kv);         /* SETTINGS_PUT: 0 not an rbn key, 1 valid (stored, then rbn_cfg_load), < 0 -O705_E* */
void rbn_cfg_load(void);
void rbn_poll(void);                        /* wlansvc_poll while it serves (S_UP) */
void rbn_reset(const char *why, int close_it);   /* the clients and the listening socket (close_it 0: the module is gone) */
int  rbn_console(const char *args, char *o, int cap);
struct dg_cwspot;
int  rbn_line(const struct dg_cwspot *p, const char *mycall, char *o, int cap);   /* one spot as CW Skimmer's telnet line (CR LF) */
#endif
