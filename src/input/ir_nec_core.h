// src/input/ir_nec_core.h — pure NEC decoder state machine (no SDK deps, so
// the host test suite can compile it). Fed one GPIO edge at a time; emits
// 32-bit frames and repeat events. The receiver idles HIGH (demodulating
// TSOP-style part); a "mark" is a LOW period. Bits accumulate LSB-first in
// arrival order, so a frame reads as the little-endian byte sequence
// [addr_lo, addr_hi, cmd, ~cmd] — matching the vendor Roku constants
// (e.g. OK = 0xD52AC7EA).
// The core emits raw frames without checksum or address validation — filtering and mapping live in the caller (ir_roku.h).
#ifndef IR_NEC_CORE_H
#define IR_NEC_CORE_H
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint32_t code;    // full 32-bit NEC frame (vendor constant layout)
    bool     repeat;  // true: NEC repeat frame (held button); code = last frame
} ir_nec_event_t;

typedef struct {
    int      state;
    uint32_t bits;
    int      nbits;
    uint32_t last_code;       // replayed by repeat frames; 0 = "no prior frame", so a raw code of 0x0 never repeats
    uint64_t last_edge_us;
    uint64_t last_event_us;   // repeat-chain freshness gate
} ir_nec_t;

void ir_nec_init(ir_nec_t *d);

// Process one edge. `level` = pin level AFTER the edge; `t_us` = edge time.
// Returns true when a complete event was decoded into *out.
bool ir_nec_edge(ir_nec_t *d, bool level, uint64_t t_us, ir_nec_event_t *out);

#endif
