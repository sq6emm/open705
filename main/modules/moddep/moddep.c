/* open705 - test module with a dependency (docs/MODULES.md): MODDEP needs MODTEST, so loading MODDEP loads MODTEST first and
 * unloading MODDEP lets MODTEST go (emu/fw/test_fw_mod.py). GPL-3.0-or-later. */
#include "o705mod.h"

static const uint32_t X[2] = { 1, 0x4D4F4444u };
static int init(const struct o705_modapi *api) { o705_api = api; api->log("moddep: init"); return 0; }

O705_MODULE_DEPS("MODDEP", "1.0", init, 0, X, 1, 0, 0, "MODTEST", "");
