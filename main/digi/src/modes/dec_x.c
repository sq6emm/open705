/* SPDX-License-Identifier: GPL-3.0-or-later
 * dec_x.c - the registry of the group-3 stream decoders (digi_x.h).  One line per decoder file src/modes/dec_<name>.c. */
#include <string.h>
#include "digi_x.h"

/* (add each decoder here: extern const digi_xmode_t digi_xmode_<name>;) */

const digi_xmode_t *const digi_xmodes[] = {
    0
};

const digi_xmode_t *digi_x_find(const char *name)
{
    for (int i = 0; digi_xmodes[i]; i++) if (!strcmp(digi_xmodes[i]->name, name)) return digi_xmodes[i];
    return 0;
}
