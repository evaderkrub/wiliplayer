// src/audio/karaoke_mix.h — pure (host-testable) mic mixing math: gain-level
// table, saturating add-mix of mic PCM into movie PCM, and peak/VU. No SDK.
#ifndef KARAOKE_MIX_H
#define KARAOKE_MIX_H
#include <stdint.h>

// Mic gain is a small integer level the user nudges with UP/DOWN.
#define KMIX_GAIN_LEVELS 8       // valid levels 0..8 (0 = mic off)
#define KMIX_GAIN_MAX    8
#define KMIX_GAIN_DEFAULT 4      // ~1.0x at boot

// Q8 multiplier for a gain level (level 0 -> 0, 4 -> 256 == 1.0x, 8 -> 512 == 2x).
// Levels above range clamp to the endpoints.
uint16_t kmix_gain_scale(int level);

// In place: movie[i] = clamp16(movie[i] + ((mic[i]*scale_q8) >> 8)) for i<n.
// `scale_q8` is from kmix_gain_scale(). Saturates to int16 range.
void kmix_block(int16_t *movie, const int16_t *mic, uint32_t n, uint16_t scale_q8);

// Peak absolute value over n samples (for the VU bar). 0 for n==0.
uint16_t kmix_peak(const int16_t *pcm, uint32_t n);

#endif // KARAOKE_MIX_H
