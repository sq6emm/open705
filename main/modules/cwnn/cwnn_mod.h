/* open705 - the neural CW reader as a loadable module "CWNN" (docs/MODULES.md): its export table. The resident client is
 * main/firmware/dg (dg.c: mod_get("CWNN") when the neural engine starts, mod_put when the CW decoder stops). */
#ifndef CWNN_MOD_H
#define CWNN_MOD_H
#include "cwnn.h"

#define CWNN_EXPORTS_VER 2u                  /* 2 (20261219): + covers (the skimmer, dg/cwnn_skim.c) */
struct cwnn_exports {
    uint32_t ver;                                              /* CWNN_EXPORTS_VER */
    uint32_t (*bytes)(void);
    int      (*init)(void *mem, uint32_t bytes, const cwnn_cfg_t *cfg);
    cwnn_t  *(*of)(void *mem);
    void     (*feed)(cwnn_t *d, const int16_t *x, uint32_t n);
    int      (*step)(cwnn_t *d, uint32_t budget);
    void     (*flush)(cwnn_t *d);
    void     (*stats)(const cwnn_t *d, struct cwnn_stat *s);
    int      (*net_check)(void);
    uint32_t (*net_params)(void);
    int      (*covers)(const cwnn_t *d, float hz);
};
#endif
