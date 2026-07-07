// src/audio/hdmi_audio_ring.h — SPSC 48 kHz stereo (interleaved L/R int16) ring.
#ifndef HDMI_AUDIO_RING_H
#define HDMI_AUDIO_RING_H
#include <stdint.h>

#define HDMI_RING_FRAMES 2048u   /* power of two; ~43 ms of 48k stereo. Its own static
                                  * buffer (~8 KB) — NOT the HSTX arena, which is the live
                                  * island command buffer in HDMI mode. Sized to ride
                                  * through the ~32 ms MJPEG inter-frame decode gap. */
#define HDMI_RING_MASK   (HDMI_RING_FRAMES - 1u)

typedef struct {
    int16_t  l[HDMI_RING_FRAMES];
    int16_t  r[HDMI_RING_FRAMES];
    volatile uint32_t head;      // producer writes
    volatile uint32_t tail;      // consumer reads
    int16_t  last_l, last_r;     // for underrun hold
    volatile uint32_t underrun;  // frames synthesized on empty
} hdmi_audio_ring_t;

void     hdmi_ring_init(hdmi_audio_ring_t *q);
uint32_t hdmi_ring_free(const hdmi_audio_ring_t *q);   // frames of space
// Producer: push up to n interleaved L/R pairs; returns frames pushed.
uint32_t hdmi_ring_push(hdmi_audio_ring_t *q, const int16_t *lr, uint32_t n);
// Consumer (IRQ): pop one L/R frame; on empty, repeats last + bumps underrun.
void     hdmi_ring_pop1(hdmi_audio_ring_t *q, int16_t *l, int16_t *r);
#endif
