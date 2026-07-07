// src/audio/pcm_ring.h — single-producer/single-consumer int16 PCM ring.
// Producer = mic filter (core 0 service); consumer = audio DMA-IRQ refill.
// Capacity must be a power of two. Lock-free: free-running head/tail indices,
// a __dmb() (real firmware) orders the payload before the index publish.
#ifndef PCM_RING_H
#define PCM_RING_H
#include <stdint.h>

typedef struct {
    int16_t *buf;
    uint32_t mask;            // capacity-1 (capacity is a power of two)
    volatile uint32_t head;   // producer writes
    volatile uint32_t tail;   // consumer reads
} pcm_ring_t;

// Bind a caller-owned buffer of `capacity` int16 samples (power of two).
void pcm_ring_init(pcm_ring_t *r, int16_t *buf, uint32_t capacity);

// Drop all buffered samples. ONLY call when the ring is idle (producer and
// consumer both quiesced) — it resets both indices, so calling it while the
// consumer may be mid-read is a data race. (Caller: mic_start, pre-capture.)
void pcm_ring_reset(pcm_ring_t *r);

uint32_t pcm_ring_avail(const pcm_ring_t *r);   // samples available to read
uint32_t pcm_ring_space(const pcm_ring_t *r);   // free sample slots

// Append up to n samples; returns how many were accepted (ring may fill).
uint32_t pcm_ring_write(pcm_ring_t *r, const int16_t *src, uint32_t n);

// Pop up to n samples; returns how many were consumed (may be < n if dry).
uint32_t pcm_ring_read(pcm_ring_t *r, int16_t *dst, uint32_t n);

#endif // PCM_RING_H
