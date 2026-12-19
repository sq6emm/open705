/* open705 - module "CWNN": the neural CW reader (cwnn.c, cwnn_net.c) and its 253 KB of weights (cwnn_w.c), loaded only while
 * the CW decoder runs the neural engine (docs/MODULES.md). GPL-3.0-or-later. */
#include "o705mod.h"
#include "cwnn_mod.h"

static const struct cwnn_exports X = {
    CWNN_EXPORTS_VER, cwnn_bytes, cwnn_init, cwnn_of, cwnn_feed, cwnn_step, cwnn_flush, cwnn_stats, cwnn_net_check, cwnn_net_params, cwnn_covers,
};
static int init(const struct o705_modapi *api)
{
    o705_api = api;
    if (cwnn_net_check()) { api->log("cwnn: the built-in weights do not parse"); return -1; }
    return 0;
}
O705_MODULE("CWNN", "20261219", init, 0, &X, CWNN_EXPORTS_VER, 0, O705_MOD_F_FPU);
