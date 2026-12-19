/* SPDX-License-Identifier: MIT
 * digi_mem.c - the one-region memory scheme of digi_mem.h.
 */
#include "digi_mem.h"
#include "digi_x.h"

_Static_assert(sizeof(digi_mem_fixed_t) <= DIGI_MEM_FIXED_BYTES, "DIGI_MEM_FIXED_BYTES is smaller than digi_mem_fixed_t");
_Static_assert(sizeof(digi_cw_t) <= DIGI_MEM_CW_T_BYTES, "DIGI_MEM_CW_T_BYTES is smaller than digi_cw_t");
_Static_assert(sizeof(digi_dcf77_t) <= DIGI_DCF77_BYTES && sizeof(digi_eczas_t) <= DIGI_ECZAS_BYTES, "LF time instance sizes");

uint32_t digi_mem_need(digi_mode_t mode, int rec)
{
    switch (mode) {
    case DIGI_FT8:   return rec ? DIGI_FT8_ARENA_REC : DIGI_FT8_ARENA_MIN;
    case DIGI_FT4:   return rec ? DIGI_FT4_ARENA_REC : DIGI_FT4_ARENA_MIN;
    case DIGI_WSPR:  return rec ? DIGI_WSPR_ARENA_REC : DIGI_WSPR_ARENA_MIN;
    case DIGI_JT4:   return rec ? DIGI_JT4_ARENA_REC : DIGI_JT4_ARENA_MIN;
    case DIGI_PI4:   return rec ? DIGI_PI4_ARENA_REC : DIGI_PI4_ARENA_MIN;
    case DIGI_Q65:   return rec ? DIGI_MEM_Q65_REC : DIGI_MEM_Q65_MIN;        /* 0 while there is no Q65 decoder */
    case DIGI_CW:    return DIGI_MEM_CW_BYTES;
    case DIGI_DCF77: return DIGI_DCF77_BYTES;
    case DIGI_ECZAS: return DIGI_ECZAS_BYTES;
    case DIGI_JS8:   return rec ? DIGI_JS8_ARENA_REC : DIGI_JS8_ARENA_MIN;
    case DIGI_X:     return DIGI_X_ARENA_BYTES;                                /* group-3 stream decoders (digi_x.h): the large slot */
    case DIGI_JTTY:  return DIGI_JTTY_ARENA_MIN;                               /* (20261219) */
    default:         return 0;
    }
}
_Static_assert(DIGI_JS8_ARENA_REC <= DIGI_ARENA_MAX_BYTES, "JS8 arena above the largest period arena");
_Static_assert(DIGI_JTTY_ARENA_REC <= DIGI_ARENA_MAX_BYTES, "JTTY arena above the largest period arena");

int digi_mem_is_period(digi_mode_t mode)
{
    return mode == DIGI_FT8 || mode == DIGI_FT4 || mode == DIGI_WSPR || mode == DIGI_JT4 || mode == DIGI_PI4 || mode == DIGI_Q65 ||
           mode == DIGI_JS8 || mode == DIGI_X || mode == DIGI_JTTY;
}

int digi_mem_init(digi_mem_t *m, void *region, uint32_t bytes, uint32_t stream_bytes)
{
    if (!m || !region) return DIGI_ERR_ARG;
    if (((uintptr_t)region & 7u) || (stream_bytes & 7u)) return DIGI_ERR_ARENA;
    bytes &= ~7u;
    /* the smallest thing worth running in the large slot is the smallest stream decoder */
    if (bytes < DIGI_MEM_FIXED_BYTES + stream_bytes || bytes - DIGI_MEM_FIXED_BYTES - stream_bytes < DIGI_ECZAS_BYTES) return DIGI_ERR_ARENA;
    m->base = (uint8_t *)region; m->size = bytes;
    m->stream = m->base + DIGI_MEM_FIXED_BYTES; m->stream_bytes = stream_bytes;
    m->arena = m->stream + stream_bytes; m->arena_bytes = bytes - DIGI_MEM_FIXED_BYTES - stream_bytes;
    m->arena_mode = m->stream_mode = DIGI_MEM_NONE; m->refused = 0;
    return 0;
}

int digi_mem_active(const digi_mem_t *m, digi_mode_t mode)
{
    return m->arena_mode == (uint8_t)mode || m->stream_mode == (uint8_t)mode;
}

void *digi_mem_acquire(digi_mem_t *m, digi_mode_t mode, uint32_t *bytes)
{
    const uint32_t need = digi_mem_need(mode, 0);
    if (need && !digi_mem_active(m, mode)) {
        if (!digi_mem_is_period(mode) && m->stream_mode == DIGI_MEM_NONE && m->stream_bytes >= need) {
            m->stream_mode = (uint8_t)mode;
            if (bytes) *bytes = m->stream_bytes;
            return m->stream;
        }
        if (m->arena_mode == DIGI_MEM_NONE && m->arena_bytes >= need) {
            m->arena_mode = (uint8_t)mode;
            if (bytes) *bytes = m->arena_bytes;
            return m->arena;
        }
    }
    m->refused++;
    if (bytes) *bytes = 0;
    return 0;
}

int digi_mem_release(digi_mem_t *m, digi_mode_t mode)
{
    if (m->stream_mode == (uint8_t)mode) { m->stream_mode = DIGI_MEM_NONE; return 0; }
    if (m->arena_mode == (uint8_t)mode) { m->arena_mode = DIGI_MEM_NONE; return 0; }
    return DIGI_ERR_ARG;
}
