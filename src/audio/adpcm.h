// src/audio/adpcm.h — IMA-ADPCM (mono, 4-bit) chunk-fed streaming decoder.
// Stream format (matches tools/adpcm.py): headerless nibble stream, LOW nibble
// first, initial predictor 0 / step index 0. Data arrives in byte chunks via
// adpcm_decode_bytes(); state carries across chunks and resets at file start.
#ifndef ADPCM_H
#define ADPCM_H
#include <stdint.h>
#include <stdbool.h>

// v2 streaming decoder: state only; data arrives in byte chunks (2 samples per
// byte, low nibble first). State carries across chunks; reset at file start.
typedef struct {
    int32_t predictor;
    int32_t step_index;
} adpcm_state_t;

void adpcm_state_reset(adpcm_state_t *st);

// Decode nbytes of ADPCM continuing `st`. dst must hold 2*nbytes samples.
// Returns the sample count (always 2*nbytes).
uint32_t adpcm_decode_bytes(adpcm_state_t *st, const uint8_t *src,
                            uint32_t nbytes, int16_t *dst);

#endif
