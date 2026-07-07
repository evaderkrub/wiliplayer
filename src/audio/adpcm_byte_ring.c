#include "audio/adpcm_byte_ring.h"
#include <string.h>

// On-device: a DMB orders the payload store before the index advance so the other
// core observes them in order. On the host unit build (no PICO_ON_DEVICE) a plain
// compiler barrier suffices — the test is single-threaded.
#ifdef PICO_ON_DEVICE
#include "hardware/sync.h"
#define BR_BARRIER() __dmb()
#else
#define BR_BARRIER() __asm volatile("" ::: "memory")
#endif

void adpcm_byte_ring_init(adpcm_byte_ring_t *q, uint8_t *buf, uint32_t cap) {
    q->buf = buf;
    q->cap = cap;              // power of two (mask arithmetic below)
    q->head = q->tail = 0;
}

uint32_t adpcm_byte_ring_avail(const adpcm_byte_ring_t *q) { return q->head - q->tail; }
uint32_t adpcm_byte_ring_free(const adpcm_byte_ring_t *q) {
    return q->cap - (q->head - q->tail);
}

uint32_t adpcm_byte_ring_push(adpcm_byte_ring_t *q, const uint8_t *src, uint32_t n) {
    uint32_t space = adpcm_byte_ring_free(q);
    if (n > space) n = space;
    if (!n) return 0;
    uint32_t h = q->head & (q->cap - 1u);
    uint32_t first = q->cap - h;
    if (first > n) first = n;
    memcpy(q->buf + h, src, first);
    if (n - first) memcpy(q->buf, src + first, n - first);
    BR_BARRIER();                      // payload lands before head advances
    q->head += n;
    return n;
}

uint32_t adpcm_byte_ring_pop(adpcm_byte_ring_t *q, uint8_t *dst, uint32_t n) {
    uint32_t avail = adpcm_byte_ring_avail(q);
    if (n > avail) n = avail;
    if (!n) return 0;
    BR_BARRIER();                      // read index observed before payload read
    uint32_t t = q->tail & (q->cap - 1u);
    uint32_t first = q->cap - t;
    if (first > n) first = n;
    memcpy(dst, q->buf + t, first);
    if (n - first) memcpy(dst + first, q->buf, n - first);
    BR_BARRIER();                      // payload consumed before tail advances
    q->tail += n;
    return n;
}
