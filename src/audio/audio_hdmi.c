// src/audio/audio_hdmi.c — HDMI-audio-mode pump, split across the cores (see the
// header). Core 0 stages ADPCM bytes; core 1's refresh IRQ decodes them JIT into the
// 48 kHz stereo ring it drains. The decode + resample state is core-1-only.
#include "audio/audio_hdmi.h"
#include "audio/adpcm.h"
#include "audio/resample.h"

// Per-topup chunk: <=64 ADPCM bytes -> 128 mono 16k samples -> up to 128*3 = 384
// interleaved L/R frames (768 int16s). We reserve room for a whole chunk in the 48k
// ring before decoding so the stateful decode is never lossy, then loop.
#define ADPCM_CHUNK_BYTES 64u
#define MONO_CHUNK_SAMPS  (ADPCM_CHUNK_BYTES * 2u)        // 128
#define STEREO_CHUNK_INTS (MONO_CHUNK_SAMPS * 3u * 2u)    // 768 (384 frames)

static hdmi_audio_ring_t *s_ring48;
static adpcm_byte_ring_t  *s_bytes;
static resample_state_t    s_rs;
static adpcm_state_t       s_adpcm;

// Playout arm gate: the fwmv stream interleaves audio ~1 s AHEAD of video, and
// that lead is staged (into the big PSRAM byte ring) before the first video frame
// can possibly display. Unarmed, topup stays idle (islands emit silence) so the
// lead BUFFERS instead of playing early; the player arms playout the moment it
// blits the segment's first frame — audio t=0 leaves the TV as frame 0 appears.
static volatile bool s_armed;

void audio_hdmi_init(hdmi_audio_ring_t *ring48, adpcm_byte_ring_t *bytes) {
    s_ring48 = ring48;
    s_bytes  = bytes;
    s_armed  = false;
    resample_init(&s_rs);
    adpcm_state_reset(&s_adpcm);
}

void audio_hdmi_arm(void)    { s_armed = true; }
void audio_hdmi_disarm(void) { s_armed = false; }
bool audio_hdmi_armed(void)  { return s_armed; }

// Drop all staged-but-undecoded bytes (seek/skip: stale pre-seek audio). Producer-
// side head rewind — legal ONLY while the consumer is parked: caller must disarm
// and wait out any in-flight refresh IRQ first (see player.c hdmi_audio_flush_reset).
void audio_hdmi_flush_staged(void) {
    if (s_bytes) s_bytes->head = s_bytes->tail;
}

uint32_t audio_hdmi_stage(const uint8_t *adpcm, uint32_t n) {
    return s_bytes ? adpcm_byte_ring_push(s_bytes, adpcm, n) : 0u;
}

void audio_hdmi_topup(void) {
    // Single-context (core-1 IRQ): static scratch keeps it off the IRQ stack.
    static int16_t mono[MONO_CHUNK_SAMPS];
    static int16_t stereo[STEREO_CHUNK_INTS];
    if (!s_ring48 || !s_bytes) return;
    if (!s_armed) return;   // lead is buffering; islands emit silence until armed

    for (;;) {
        uint32_t space = hdmi_ring_free(s_ring48);           // 48k frames free
        if (space < 6u) break;                               // < one ADPCM byte's output

        // Cap the chunk so its x6 output fits the reserved 48k space AND the scratch.
        uint32_t take = ADPCM_CHUNK_BYTES;
        uint32_t by_space = space / 6u;                      // frames -> bytes (6 frames/byte)
        if (take > by_space) take = by_space;
        if (take == 0u) break;

        uint8_t abytes[ADPCM_CHUNK_BYTES];
        uint32_t got = adpcm_byte_ring_pop(s_bytes, abytes, take);
        if (got == 0u) break;                                // staging ring empty

        uint32_t mono_n = adpcm_decode_bytes(&s_adpcm, abytes, got, mono);
        uint32_t st_ints = resample_16k_mono_to_48k_stereo(&s_rs, mono, mono_n,
                                                           stereo, STEREO_CHUNK_INTS);
        uint32_t frames = st_ints / 2u;
        hdmi_ring_push(s_ring48, stereo, frames);            // fits: space reserved above
    }
}

bool audio_hdmi_drained(void) {
    if (!s_ring48 || !s_bytes) return true; // unreachable in HDMI mode (init runs first); guards host/early calls
    return adpcm_byte_ring_avail(s_bytes) == 0u &&
           hdmi_ring_free(s_ring48) == HDMI_RING_FRAMES - 1u;
}

void audio_hdmi_reset(void) {
    resample_init(&s_rs);
    adpcm_state_reset(&s_adpcm);
}

// Seek support: continue decoding from a seek-index snapshot instead of a
// zero predictor (the codec path's audio_stream_start_seeded equivalent).
// Same contract as audio_hdmi_reset(): call only while drained.
void audio_hdmi_reset_seeded(int16_t predictor, uint8_t step_index) {
    audio_hdmi_reset();
    s_adpcm.predictor  = predictor;
    s_adpcm.step_index = step_index;
}
