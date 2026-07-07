// src/audio/adpcm_byte_ring.h — SPSC byte FIFO staging raw IMA-ADPCM bytes from
// core 0 (player feed_audio) to core 1 (the HDMI refresh IRQ pump). The buffer is
// EXTERNAL (caller-provided): on device it lives in PSRAM above the stream ring
// (64 KB — big enough to absorb the fwmv packer's ~1 s audio interleave lead while
// playout is held for the first video frame; the original embedded 2 KB SRAM
// buffer could not, so audio started ~0.85 s before video ever could). Single
// producer (core 0), single consumer (core 1); lock-free via free-running 32-bit
// indices + a barrier. Capacity must be a power of two.
#ifndef ADPCM_BYTE_RING_H
#define ADPCM_BYTE_RING_H
#include <stdint.h>

typedef struct {
    uint8_t *buf;             // caller-provided; cap bytes, power of two
    uint32_t cap;
    volatile uint32_t head;   // producer writes (core 0)
    volatile uint32_t tail;   // consumer reads  (core 1)
} adpcm_byte_ring_t;

void     adpcm_byte_ring_init(adpcm_byte_ring_t *q, uint8_t *buf, uint32_t cap);
uint32_t adpcm_byte_ring_free(const adpcm_byte_ring_t *q);   // writable bytes
uint32_t adpcm_byte_ring_avail(const adpcm_byte_ring_t *q);  // readable bytes
// Producer (core 0): copy up to n bytes in; returns bytes accepted.
uint32_t adpcm_byte_ring_push(adpcm_byte_ring_t *q, const uint8_t *src, uint32_t n);
// Consumer (core 1): copy up to n bytes into dst; returns bytes delivered.
uint32_t adpcm_byte_ring_pop(adpcm_byte_ring_t *q, uint8_t *dst, uint32_t n);
#endif
