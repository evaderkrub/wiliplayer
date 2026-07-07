// src/audio/karaoke_mix.c — see karaoke_mix.h. Integer-only, no SDK.
#include "audio/karaoke_mix.h"

// Q8 scale per gain level. Index 4 == 256 (1.0x). Gentle low end, 2x ceiling.
static const uint16_t SCALE_Q8[KMIX_GAIN_MAX + 1] = {
    0, 64, 128, 192, 256, 320, 384, 448, 512,
};

uint16_t kmix_gain_scale(int level) {
    if (level < 0) level = 0;
    if (level > KMIX_GAIN_MAX) level = KMIX_GAIN_MAX;
    return SCALE_Q8[level];
}

static int16_t clamp16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

void kmix_block(int16_t *movie, const int16_t *mic, uint32_t n, uint16_t scale_q8) {
    if (scale_q8 == 0) return;                       // mic off: leave movie as-is
    for (uint32_t i = 0; i < n; i++) {
        int32_t m = ((int32_t)mic[i] * scale_q8) >> 8;
        movie[i] = clamp16((int32_t)movie[i] + m);
    }
}

uint16_t kmix_peak(const int16_t *pcm, uint32_t n) {
    int32_t peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        int32_t a = pcm[i] < 0 ? -(int32_t)pcm[i] : pcm[i];
        if (a > peak) peak = a;
    }
    return (uint16_t)peak;
}
