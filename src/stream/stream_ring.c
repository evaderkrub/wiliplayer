// src/stream/stream_ring.c
#include "stream/stream_ring.h"
#include "platform/psram.h"
#include "hardware/sync.h"
#include <string.h>

#define MASK (STREAM_RING_SIZE - 1u)

static uint8_t *const ring = (uint8_t *)PSRAM_BASE;   // 8 MB PSRAM (psram_init first)
static volatile uint32_t head, tail;      // free-running; head-tail = fill

void sring_reset(void) { head = tail = 0; __dmb(); }

uint32_t sring_avail(void) { return head - tail; }
uint32_t sring_free(void)  { return STREAM_RING_SIZE - (head - tail); }

uint32_t sring_write(const void *src, uint32_t n) {
    uint32_t space = sring_free();
    if (n > space) n = space;
    if (!n) return 0;
    uint32_t h = head & MASK;
    uint32_t first = STREAM_RING_SIZE - h;
    if (first > n) first = n;
    memcpy(ring + h, src, first);
    if (n - first) memcpy(ring, (const uint8_t *)src + first, n - first);
    __dmb();                              // data lands before the index moves
    head += n;
    return n;
}

uint32_t sring_read(void *dst, uint32_t n) {
    uint32_t avail = sring_avail();
    if (n > avail) n = avail;
    if (!n) return 0;
    __dmb();                              // index read before data read
    uint32_t t = tail & MASK;
    uint32_t first = STREAM_RING_SIZE - t;
    if (first > n) first = n;
    memcpy(dst, ring + t, first);
    if (n - first) memcpy((uint8_t *)dst + first, ring, n - first);
    __dmb();
    tail += n;
    return n;
}
