/* open705 product firmware - the RADE V2 receive speed test (fdv/rade.c, docs/RADE.md). Main loop only. */
#ifndef RADE_H
#define RADE_H
#include <stdint.h>
int  rade_start(void);                      /* 0 = running; -1 = refused (transmitting, DATV has the decoder memory) */
void rade_stop(const char *why);            /* nothing when it does not run */
int  rade_running(void);
void rade_poll(void);                       /* main loop (rtcore/fault.c rade_poll_guarded) */
void rade_fault(void);
void rade_text(int row, char *o, int cap);  /* MENU > System: 0 state, 1 CPU load, 2 parts, 3 memory, 4 voice */
int  rade_console(const char *a, char *o, int cap);     /* `rade [start | stop]` */
extern uint32_t rade_seq;                   /* + 1 when a text changed */
extern volatile uint8_t rade_in_poll;
#endif
