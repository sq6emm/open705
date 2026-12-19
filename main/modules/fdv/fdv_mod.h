/* open705 - FreeDV (the codec2 1.3.0 port main/codec2 + the engine fdv_eng.c) as a loadable module "FDV" (docs/MODULES.md):
 * its export table. The resident client is main/firmware/fdv/fdv.c (mod_get("FDV") at fdv_start, mod_put at fdv_stop). */
#ifndef FDV_MOD_H
#define FDV_MOD_H
#include "fdv_eng.h"
#include "c2_port.h"

#define FDV_EXPORTS_VER 1u
struct fdv_exports {
    uint32_t ver;                                              /* FDV_EXPORTS_VER */
    int  (*open)(struct fdv_eng *e, int mode, const struct fdv_cfg *c, fdv_pcm_fn speech, fdv_pcm_fn modem, fdv_chr_fn chars, void *user);
    void (*close)(struct fdv_eng *e);
    void (*set_squelch)(struct fdv_eng *e, int on, float db);
    void (*set_text)(struct fdv_eng *e, const char *text);
    int  (*rx)(struct fdv_eng *e, const int16_t *x, int n);
    int  (*tx)(struct fdv_eng *e, const int16_t *x, int n);
    void (*tx_reset)(struct fdv_eng *e);
    int  (*nin)(const struct fdv_eng *e);
    int  (*rx_pending)(const struct fdv_eng *e);
    int  (*n_nom_modem)(const struct fdv_eng *e);
    int  (*n_speech)(const struct fdv_eng *e);
    void (*stats)(const struct fdv_eng *e, struct fdv_stats *s);
    void (*heap_init)(void *base, uint32_t bytes);
    void (*heap_stats)(struct c2p_heap_stats *s);
    void (*set_fail_hook)(void (*h)(const char *expr, const char *file, int line));
    void (*assert_fail)(const char *expr, const char *file, int line);
};
#endif
