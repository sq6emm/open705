/* open705 - module "JTTY": the JTTY (WSJT-X 3.2 keyboard mode) receiver core, loaded only while the DIGI screen runs JTTY
 * (docs/MODULES.md). GPL-3.0-or-later. */
#include "o705mod.h"
#include "jtty_mod.h"

static const struct jtty_exports X = { JTTY_EXPORTS_VER, { jtty_rx_bytes, jtty_rx_init, jtty_rx_feed, jtty_rx_pos, jtty_rx_step } };
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("JTTY", "20261219", init, 0, &X, JTTY_EXPORTS_VER, 0, O705_MOD_F_FPU);
