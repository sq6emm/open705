/* open705 - module "FDV": FreeDV 700D / 700E / 1600 (codec2 1.3.0 port, main/codec2, and fdv_eng.c), loaded only while the FDV
 * screen runs FreeDV (docs/MODULES.md, docs/FREEDV.md). GPL-3.0-or-later (codec2: LGPL-2.1). */
#include "o705mod.h"
#include "fdv_mod.h"

static const struct fdv_exports X = {
    FDV_EXPORTS_VER, fdv_eng_open, fdv_eng_close, fdv_eng_set_squelch, fdv_eng_set_text, fdv_eng_rx, fdv_eng_tx, fdv_eng_tx_reset,
    fdv_eng_nin, fdv_eng_rx_pending, fdv_eng_n_nom_modem, fdv_eng_n_speech, fdv_eng_stats, c2p_heap_init, c2p_heap_stats,
    c2p_set_fail_hook, c2p_assert_fail,
};
static int init(const struct o705_modapi *api) { o705_api = api; return 0; }
O705_MODULE("FDV", "codec2-1.3.0", init, 0, &X, FDV_EXPORTS_VER, 0, O705_MOD_F_FPU);
