// src/stream/stream_ring.h — SPSC byte ring: core 1 writes (source), core 0
// reads (player). Lock-free: free-running 32-bit indices + DMB barriers.
// The ring lives in PSRAM (mapped at PSRAM_BASE) and is only usable after
// psram_init() succeeds. sring_reset() rules are unchanged: only safe while
// the consumer is parked (source handshake).
#ifndef STREAM_RING_H
#define STREAM_RING_H
#include <stdint.h>

// Power of two (the ring indices rely on natural u32 wrap + masking); PSRAM-
// backed. 4 MB (was 8 = all of PSRAM): the top half now hosts the HDMI ADPCM
// staging ring (see main.c) — it must absorb the packer's ~1 s audio interleave
// lead while playout is held for the first video frame, which the old 2 KB SRAM
// ring could not (audio played ~0.85 s early). 4 MB still buffers ~13 s of
// stream at the observed ~310 KB/s content bitrate.
#define STREAM_RING_SIZE (4u * 1024u * 1024u)

void     sring_reset(void);
uint32_t sring_avail(void);               // bytes readable (consumer view)
uint32_t sring_free(void);                // bytes writable (producer view)
uint32_t sring_write(const void *src, uint32_t n);  // copies up to n; returns written
uint32_t sring_read(void *dst, uint32_t n);         // copies up to n; returns read

#endif
