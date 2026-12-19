/* open705 - the JTTY receiver core as the loadable module "JTTY" (docs/MODULES.md): its export table. The resident client is
 * main/firmware/dg (dg.c: mod_get("JTTY") when the JTTY decoder starts, digi_jtty_core(&x->core), mod_put when it stops). */
#ifndef JTTY_MOD_H
#define JTTY_MOD_H
#include <stdint.h>
#include "jttydec.h"
#define JTTY_EXPORTS_VER 1u
struct jtty_exports {
    uint32_t ver;                   /* JTTY_EXPORTS_VER */
    struct jtty_core core;
};
#endif
