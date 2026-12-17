/* SPDX-License-Identifier: GPL-3.0-or-later
 * q65msg.h - WSJT-X 77-bit message unpacking for the Q65 decoder: every type that WSJT-X unpack77 renders
 * (0.0 free text, 0.1 DXpedition, 0.3 / 0.4 ARRL Field Day, 0.5 telemetry, 0.6 WSPR-LF, 1 standard incl. /R and
 * <hashed> calls, 2 EU VHF /P, 3 ARRL RTTY Roundup, 4 non-standard calls, 5 EU VHF contest), with a small table of
 * recently decoded callsigns that resolves the 10 / 12 / 22-bit hashes "<...>".
 * C port of WSJT-X lib/77bit/packjt77.f90 (unpack77, unpack28, callok, to_grid*, hash*, save_hash_call;
 * (C) Joe Taylor K1JT and the WSJT-X development group, GPL-3.0-or-later).  Freestanding, no malloc, no libm.
 */
#ifndef Q65MSG_H
#define Q65MSG_H
#include <stdint.h>

#define Q65_CALLS_N   32           /* callsigns kept, most recently heard first (WSJT-X: 1000 + direct 10 / 12-bit tables) */
#define Q65_CALL_LEN  12            /* 11 characters (the longest non-standard call) + NUL */
typedef struct {
    uint32_t h22[Q65_CALLS_N];      /* 22-bit hash of call[i]; the 10 / 12-bit hashes are its top bits */
    char     call[Q65_CALLS_N][Q65_CALL_LEN];
    uint32_t n;                     /* entries in use */
} q65_calls_t;

/* WSJT-X ihashcall: the top `bits` (1..22) bits of 47055833459 * (the call as an 11-digit base-38 number).
 * Characters outside " 0-9A-Z/" make it -1 (no call); longer than 11 characters: -1. */
int32_t q65_hash_call(const char *call, int bits);
void q65_calls_init(q65_calls_t *t);
/* save a callsign (WSJT-X save_hash_call): ignored when shorter than 3 characters, "<...>" or not hashable; an entry
 * with the same 22-bit hash is replaced and moved to the front, otherwise the oldest entry drops out. */
void q65_calls_add(q65_calls_t *t, const char *call);
/* learn the complete callsigns of a decoded message (13 user symbols): both calls of types 1 / 2 / 3 / 0.1 / 0.3 /
 * 0.4 (not tokens or hashes), the non-standard call of type 4, the call of a WSPR-LF type 1 / 2 message. */
void q65_calls_learn(q65_calls_t *t, const uint8_t msg[13]);

/* 13 user symbols (6 bits each, MSB first; 77 payload bits + one 0) -> text as WSJT-X unpack77 (nrx = 1) prints
 * it, hashes resolved from `t` (may be 0: every hash prints "<...>").  Returns 0, or -1 where unpack77 reports
 * failure (undefined type / sub-type, invalid callsign, grid, section, ...) or the text would be blank. */
int q65_unpack77(const uint8_t msg[13], const q65_calls_t *t, char *text, uint32_t cap);

#endif
