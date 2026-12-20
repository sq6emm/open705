/* open705 - module "DVBS" (dvbs_mod.h): the export table and the module header. GPL-3.0-or-later. */
#include "o705mod.h"
#include "dvbs_mod.h"

static dvbs_rx_t R;
static dvbs_rx_t *state(void) { return &R; }
static const struct dvbs_exports X = { DVBS_EXPORTS_VER, state, dvbs_rx_init, dvbs_rx_s8, dvbs_rx_s16, dvbs_rx_stats, &dvbs_idle };
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("DVBS", "20261220", init, 0, &X, DVBS_EXPORTS_VER, 0, O705_MOD_F_FPU);
