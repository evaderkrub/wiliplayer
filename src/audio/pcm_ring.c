// src/audio/pcm_ring.c — see pcm_ring.h. Lock-free SPSC; the __dmb() barrier
// is a no-op off-target (host build) and orders payload-before-index on the M33.
#include <assert.h>
#include "audio/pcm_ring.h"
#ifdef PICO_BUILD
#include "hardware/sync.h"
#define RING_DMB() __dmb()
#else
#define RING_DMB() ((void)0)
#endif

void pcm_ring_init(pcm_ring_t *r, int16_t *buf, uint32_t capacity) {
    assert(capacity > 0 && (capacity & (capacity - 1)) == 0);
    r->buf = buf;
    r->mask = capacity - 1u;       // capacity must be a power of two
    r->head = 0;
    r->tail = 0;
}

void pcm_ring_reset(pcm_ring_t *r) { r->head = r->tail = 0; }

uint32_t pcm_ring_avail(const pcm_ring_t *r) { return r->head - r->tail; }

uint32_t pcm_ring_space(const pcm_ring_t *r) {
    return r->mask - (r->head - r->tail);   // usable capacity is mask == capacity-1 (one slot reserved to tell full from empty)
}

uint32_t pcm_ring_write(pcm_ring_t *r, const int16_t *src, uint32_t n) {
    uint32_t space = pcm_ring_space(r);
    if (n > space) n = space;
    uint32_t h = r->head;
    for (uint32_t i = 0; i < n; i++) r->buf[(h + i) & r->mask] = src[i];
    RING_DMB();
    r->head = h + n;
    return n;
}

uint32_t pcm_ring_read(pcm_ring_t *r, int16_t *dst, uint32_t n) {
    uint32_t avail = pcm_ring_avail(r);
    if (n > avail) n = avail;
    uint32_t t = r->tail;
    for (uint32_t i = 0; i < n; i++) dst[i] = r->buf[(t + i) & r->mask];
    RING_DMB();
    r->tail = t + n;
    return n;
}
