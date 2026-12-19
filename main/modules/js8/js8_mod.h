/* open705 - the JS8 decoder core as the loadable module "JS8" (docs/MODULES.md): its export table. The resident client is
 * main/firmware/dg (dg.c: mod_get("JS8") when the JS8 decoder starts, digi_js8_core(&x->core), mod_put when it stops). */
#ifndef JS8_MOD_H
#define JS8_MOD_H
#include "js8dec.h"
#define JS8_EXPORTS_VER 1u
struct js8_exports {
    uint32_t ver;                   /* JS8_EXPORTS_VER */
    struct js8_core core;
};
#endif
