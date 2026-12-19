/* open705 - module "JS8": the JS8 (JS8Call) decoder core, loaded only while the DIGI screen runs JS8 (docs/MODULES.md).
 * GPL-3.0-or-later. */
#include "o705mod.h"
#include "js8_mod.h"

static const struct js8_exports X = { JS8_EXPORTS_VER, { js8_work_bytes, js8_decode } };
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("JS8", "20261219", init, 0, &X, JS8_EXPORTS_VER, 0, O705_MOD_F_FPU);
