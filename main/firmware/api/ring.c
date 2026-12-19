/* open705 product firmware - single-producer / single-consumer message ring (ring.h). */
#include "ring.h"

static inline void dmb(void) { __asm__ volatile("dmb" ::: "memory"); }
static uint8_t *slot(struct o705_ring *r, uint32_t n) { return (uint8_t *)(r + 1) + (n % r->n_slots) * r->slot_size; }

int o705_ring_init(struct o705_ring *r, uint32_t n_slots, uint32_t slot_size)
{
    if (!n_slots || (n_slots & (n_slots - 1u)) || n_slots > 4096u || slot_size < sizeof(struct o705_hdr) || slot_size > O705_MSG_MAX || (slot_size & 3u)) return O705_RING_BAD;
    r->magic = 0; dmb();
    r->n_slots = n_slots; r->slot_size = slot_size; r->flags = 0;
    r->head = 0; r->tail = 0; r->drops = 0; r->rsv = 0;
    dmb(); r->magic = O705_RING_MAGIC;
    return O705_RING_OK;
}

int o705_ring_ok(const struct o705_ring *r)
{
    return r->magic == O705_RING_MAGIC && r->n_slots && !(r->n_slots & (r->n_slots - 1u)) && r->n_slots <= 4096u && r->slot_size >= sizeof(struct o705_hdr)
        && r->slot_size <= O705_MSG_MAX && !(r->slot_size & 3u) && r->head - r->tail <= r->n_slots;
}

uint32_t o705_ring_used(const struct o705_ring *r) { return o705_ring_ok(r) ? r->head - r->tail : 0u; }

int o705_ring_put(struct o705_ring *r, const void *msg, uint32_t len)
{
    uint32_t h;
    const uint8_t *s = msg; uint8_t *d;
    if (!o705_ring_ok(r)) return O705_RING_BAD;
    if (len < sizeof(struct o705_hdr) || len > r->slot_size) return O705_RING_BADLEN;
    h = r->head;
    if (h - r->tail >= r->n_slots) { r->drops++; return O705_RING_FULL; }
    d = slot(r, h);
    for (uint32_t i = 0; i < len; i++) d[i] = s[i];
    dmb();                                          /* the slot is complete before the consumer can see it */
    r->head = h + 1;
    return O705_RING_OK;
}

const void *o705_ring_peek(struct o705_ring *r)
{
    const uint8_t *s; uint32_t len;
    if (!o705_ring_ok(r) || r->head == r->tail) return 0;
    dmb();
    s = slot(r, r->tail); len = (uint32_t)s[0] | (uint32_t)s[1] << 8;
    return len < sizeof(struct o705_hdr) || len > r->slot_size ? 0 : s;
}
int o705_ring_get(struct o705_ring *r, void *buf, uint32_t cap)
{
    uint32_t t, len;
    const uint8_t *s; uint8_t *d = buf;
    if (!o705_ring_ok(r) || cap < r->slot_size) return O705_RING_BAD;
    t = r->tail;
    if (r->head == t) return 0;
    dmb();                                          /* the head was read before the slot */
    s = slot(r, t);
    len = (uint32_t)s[0] | (uint32_t)s[1] << 8;
    if (len < sizeof(struct o705_hdr) || len > r->slot_size) {
        for (uint32_t i = 0; i < sizeof(struct o705_hdr); i++) d[i] = s[i];
        dmb(); r->tail = t + 1;
        return O705_RING_BADLEN;
    }
    for (uint32_t i = 0; i < len; i++) d[i] = s[i];
    dmb();                                          /* the slot is read before the producer may reuse it */
    r->tail = t + 1;
    return (int)len;
}
