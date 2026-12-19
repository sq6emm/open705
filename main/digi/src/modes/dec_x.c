/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_x.c - the registry of the group-3 stream decoders (digi_x.h).  One line per decoder file src/modes/dec_<name>.c. */
#include <string.h>
#include "digi_x.h"

/* (add each decoder here: extern const digi_xmode_t digi_xmode_<name>;) */
extern const digi_xmode_t digi_xmode_selcal, digi_xmode_ale;     /* 20261219: HF SELCAL, ALE 2G (dec_selcal.c, dec_ale.c) */

const digi_xmode_t *const digi_xmodes[] = {
    &digi_xmode_selcal, &digi_xmode_ale,
    0
};

const digi_xmode_t *digi_x_find(const char *name)
{
    for (int i = 0; digi_xmodes[i]; i++) if (!strcmp(digi_xmodes[i]->name, name)) return digi_xmodes[i];
    return 0;
}
