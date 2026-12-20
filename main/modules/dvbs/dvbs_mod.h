/* open705 - module "DVBS": the DVB-S receiver of main/datv (dvbs_rx.c: matched filter, timing, carrier, Viterbi, deinterleaver,
 * Reed-Solomon, energy dispersal; dvbs_fec.c), loaded while DATV receives (main/firmware/rtcore/datv.c; docs/MODULES.md 7,
 * docs/DATV_VIDEO.md). The receiver state (dvbs_rx_t, ~43 KB) lives in the module's .bss. GPL-3.0-or-later. The transport-stream
 * demultiplexer (main/datv/ts.c) stays resident: the picture player (rtcore/vplay.c) uses it too. */
#ifndef DVBS_MOD_H
#define DVBS_MOD_H
#include <stdint.h>
#include "../../datv/dvbs.h"

#define DVBS_EXPORTS_VER 1u
struct dvbs_exports {
    uint32_t ver;                        /* DVBS_EXPORTS_VER */
    dvbs_rx_t *(*state)(void);           /* the module's receiver state: pass it to the calls below */
    int  (*rx_init)(dvbs_rx_t *r, uint32_t fs, uint32_t symrate, dvbs_rate_t rate, dvbs_ts_cb cb, void *user);
    void (*rx_s8)(dvbs_rx_t *r, const int8_t *iq, uint32_t npairs);
    void (*rx_s16)(dvbs_rx_t *r, const int16_t *iq, uint32_t npairs);
    void (*rx_stats)(const dvbs_rx_t *r, dvbs_stats_t *out);
    void (**idle)(void);                 /* = &dvbs_idle (rx_init builds its tables: the firmware's watchdog feed) */
};
#endif
