// src/audio/audio_hdmi.h — HDMI-audio-mode pump, split across the cores. Core 0
// STAGES raw IMA-ADPCM bytes (audio_hdmi_stage) into an SPSC byte ring. Core 1's
// per-frame HDMI refresh IRQ CONSUMES them (audio_hdmi_topup): ADPCM -> 16 kHz mono
// -> x3 -> 48 kHz stereo, pushed into the HDMI audio ring the IRQ then drains. This
// is the codec-OFF counterpart to the I2S codec path.
#ifndef AUDIO_HDMI_H
#define AUDIO_HDMI_H
#include <stdint.h>
#include <stdbool.h>
#include "audio/hdmi_audio_ring.h"
#include "audio/adpcm_byte_ring.h"

// Store both rings, reset the internal resample + ADPCM decoder state. Call once at
// boot on core 0, BEFORE core 1 starts topping up. ring48 is the 48 kHz stereo ring
// drained by the refresh IRQ; bytes is the core0->core1 ADPCM staging ring.
void audio_hdmi_init(hdmi_audio_ring_t *ring48, adpcm_byte_ring_t *bytes);

// Core-0 producer: copy up to n ADPCM bytes into the staging ring. Returns bytes
// accepted (< n only when the ring is full — genuine core-1 overload). No decode.
uint32_t audio_hdmi_stage(const uint8_t *adpcm, uint32_t n);

// Core-1 consumer (call from the refresh IRQ): drain the staging ring into the 48k
// ring until the 48k ring is full or the staging ring is empty. Reserves 48k space
// before each ADPCM chunk so the stateful decode is never lossy. Owns the decode +
// resample state; must run in a single context (the core-1 IRQ) only.
void audio_hdmi_topup(void);

// True when all staged audio has been decoded AND delivered: the byte ring is empty
// and the 48k ring is fully drained. Core-0 read-only poll (end-of-file play-out).
bool audio_hdmi_drained(void);

// Reset the decode chain (ADPCM predictor + resampler phase) for a new file.
// SAFETY: call only while the byte ring is drained (audio_hdmi_drained(), or before
// core 1 launches) — the core-1 topup owns this state whenever bytes are staged;
// with the byte ring empty, topup pops 0 and breaks before touching it.
void audio_hdmi_reset(void);

// Seek: reset, then continue from a seek-index ADPCM snapshot (predictor + step)
// so decode stays in sync across the discontinuity. Same drained-only contract.
void audio_hdmi_reset_seeded(int16_t predictor, uint8_t step_index);

// Playout arm gate (see audio_hdmi.c): unarmed, topup idles and the islands emit
// silence while the fwmv ~1 s audio lead buffers in the byte ring; the player arms
// at the segment's first blitted frame so audio t=0 plays as frame 0 shows.
void audio_hdmi_arm(void);      // core 0, at first displayed frame of a segment
void audio_hdmi_disarm(void);   // core 0, before flushing (park the consumer)
bool audio_hdmi_armed(void);
// Drop staged-but-undecoded bytes. Only while disarmed + one frame quiesced.
void audio_hdmi_flush_staged(void);

#endif
