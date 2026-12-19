/* open705 product firmware - single-producer / single-consumer message ring (docs/API.md 5.1; struct o705_ring in o705api.h).
 *
 * A ring is the 32-byte header followed by n_slots slots of slot_size bytes; one message per slot (header + payload, at most
 * slot_size bytes). head is written only by the producer, tail only by the consumer; both count messages for ever (wrap at 2^32),
 * slot = counter % n_slots (n_slots a power of two). Empty = head == tail, full = head - tail == n_slots. The producer writes the slot first and the head
 * last (a data memory barrier in between), the consumer reads the slot before it moves the tail - so the two sides may run in
 * different contexts (main loop / timer IRQ / another core) without a lock. Used by both layers: it includes only o705api.h. */
#ifndef O705_RING_H
#define O705_RING_H
#include <stdint.h>
#include "o705api.h"

enum { O705_RING_OK = 0, O705_RING_FULL = -1, O705_RING_BADLEN = -2, O705_RING_BAD = -3 };
/* set up a ring in place (magic, counts, slot size); 0 ok, O705_RING_BAD unless n_slots is a power of two (1 .. 4096: the
 * counters wrap at 2^32, and only then does counter % n_slots stay continuous across the wrap) and 8 <= slot_size <= 256, a
 * multiple of 4 */
int  o705_ring_init(struct o705_ring *r, uint32_t n_slots, uint32_t slot_size);
/* producer: one message (len = its hdr.len bytes, 8 .. slot_size); O705_RING_FULL counts r->drops */
int  o705_ring_put(struct o705_ring *r, const void *msg, uint32_t len);
/* consumer: the next message into buf (cap >= slot_size): its length (8 .. slot_size), 0 = empty, O705_RING_BADLEN = the slot's
 * header length is outside 8 .. slot_size: the first 8 bytes are in buf (type, seq: the caller answers EINVAL), the slot is taken;
 * O705_RING_BAD = the ring header itself is damaged (magic / counts): nothing taken */
int  o705_ring_get(struct o705_ring *r, void *buf, uint32_t cap);
uint32_t o705_ring_used(const struct o705_ring *r);       /* messages waiting */
const void *o705_ring_peek(struct o705_ring *r);          /* 20261219: the next message in place (not taken), 0 = none / damaged */
int  o705_ring_ok(const struct o705_ring *r);             /* 1 = magic, slot size and the head / tail distance are sane */
#endif
