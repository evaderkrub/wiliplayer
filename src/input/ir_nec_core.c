// src/input/ir_nec_core.c — NEC protocol state machine. See ir_nec_core.h.
#include "input/ir_nec_core.h"

enum { ST_IDLE, ST_LEADER_SPACE, ST_REPEAT_MARK, ST_BIT_MARK, ST_BIT_SPACE };

#define NEC_AGC_MARK_US      9000u
#define NEC_LEADER_SPACE_US  4500u
#define NEC_REPEAT_SPACE_US  2250u
#define NEC_BIT_MARK_US       562u
#define NEC_SPACE_0_US        562u
#define NEC_SPACE_1_US       1687u
// A held button repeats every ~108 ms; anything staler is an orphan.
#define NEC_REPEAT_GAP_MAX_US 130000u

static bool near_us(uint32_t d, uint32_t nominal) {       // accepts (nominal*3/4, nominal*5/4) exclusive (~ +/-25%), integer-truncated — comfortably inside NEC's +/-30% budget
    return d > nominal - nominal / 4 && d < nominal + nominal / 4;
}

void ir_nec_init(ir_nec_t *d) {
    d->state = ST_IDLE;
    d->bits = 0;
    d->nbits = 0;
    d->last_code = 0;
    d->last_edge_us = 0;
    d->last_event_us = 0;
}

bool ir_nec_edge(ir_nec_t *d, bool level, uint64_t t_us, ir_nec_event_t *out) {
    uint64_t delta = t_us - d->last_edge_us;
    d->last_edge_us = t_us;
    uint32_t dur = delta > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)delta;
    // `level` is the pin level after the edge, so the period that just ended
    // was the opposite: marks (low) end on a rising edge.
    bool was_mark = level;

    switch (d->state) {
    case ST_IDLE:
        if (was_mark && near_us(dur, NEC_AGC_MARK_US))
            d->state = ST_LEADER_SPACE;
        break;

    case ST_LEADER_SPACE:
        if (!was_mark && near_us(dur, NEC_LEADER_SPACE_US)) {
            d->bits = 0;
            d->nbits = 0;
            d->state = ST_BIT_MARK;
        } else if (!was_mark && near_us(dur, NEC_REPEAT_SPACE_US)) {
            d->state = ST_REPEAT_MARK;
        } else {
            d->state = ST_IDLE;
        }
        break;

    case ST_REPEAT_MARK:
        d->state = ST_IDLE;
        if (was_mark && near_us(dur, NEC_BIT_MARK_US) && d->last_code &&
            t_us - d->last_event_us < NEC_REPEAT_GAP_MAX_US) {
            d->last_event_us = t_us;
            out->code = d->last_code;
            out->repeat = true;
            return true;
        }
        break;

    case ST_BIT_MARK:
        d->state = (was_mark && near_us(dur, NEC_BIT_MARK_US)) ? ST_BIT_SPACE
                                                               : ST_IDLE;
        break;

    case ST_BIT_SPACE:
        if (was_mark ||
            (!near_us(dur, NEC_SPACE_0_US) && !near_us(dur, NEC_SPACE_1_US))) {
            d->state = ST_IDLE;
            break;
        }
        if (near_us(dur, NEC_SPACE_1_US))
            d->bits |= 1u << d->nbits;
        d->nbits++;
        d->state = ST_BIT_MARK;          // next: data mark, or the stop mark
        if (d->nbits == 32) {
            d->last_code = d->bits;
            d->last_event_us = t_us;
            out->code = d->bits;
            out->repeat = false;
            return true;   // state=ST_BIT_MARK: stop mark, then the out-of-range inter-frame space drains to ST_IDLE
        }
        break;
    }
    return false;
}
