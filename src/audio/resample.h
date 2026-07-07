// src/audio/resample.h — 16 kHz mono -> 48 kHz stereo (x3 polyphase FIR upsample).
// 90-tap Kaiser windowed sinc (passband ~7 kHz, stopband ~9 kHz where the first
// zero-stuff images land, ~60 dB rejection). Replaces the original linear
// interpolation, whose images above 8 kHz were audible as hiss on the TV
// (2026-07-07 on-device listening).
#ifndef RESAMPLE_H
#define RESAMPLE_H
#include <stdint.h>

#define RESAMPLE_HIST 30u   // input-sample history (taps / phases)

typedef struct { int16_t hist[RESAMPLE_HIST]; } resample_state_t;

void resample_init(resample_state_t *s);
// Upsample `n` mono 16k samples to 48k stereo. Writes up to n*3 interleaved L/R
// pairs into `out` (capacity out_cap int16s). Returns int16s written. Filter
// group delay is ~15 input samples (~0.94 ms) — constant, so A/V sync unaffected.
uint32_t resample_16k_mono_to_48k_stereo(resample_state_t *s,
                                         const int16_t *in, uint32_t n,
                                         int16_t *out, uint32_t out_cap);
#endif
