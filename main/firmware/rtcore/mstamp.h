/* open705 product firmware - a millisecond timestamp where 0 means "none" (20261225).
 * Before: `t = now | 1`. On an even millisecond that is now + 1, so `now - t` on a pass in the same millisecond is 0xFFFFFFFF:
 * a timeout expired at once (the radio, OTA download of v0.10: "DNS: no answer" with no lookup answered yet) and a guard of the
 * form `t && now - t < T` let a second request through (a DNS query sent while the first was in flight: module status -8).
 * ms_stamp_of(now) is never later than now (1 only at now = 0). emu/fw/test_fw_time.py no_future_stamps keeps the old form out. */
#ifndef MSTAMP_H
#define MSTAMP_H
#include <stdint.h>
static inline uint32_t ms_stamp_of(uint32_t now) { return now ? now : 1u; }
#endif
