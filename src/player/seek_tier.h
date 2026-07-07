// src/player/seek_tier.h — escalating seek with tap-accumulate / idle-commit.
//
// Each FastFwd/Rewind tap is INSTANT and FREE: it escalates the tier and adds
// the tier's step to a pending signed-seconds accumulator (shown live on the
// OSD). No actual seek happens per tap — every seek on this player drains the
// stream ring and forces a ~1-3 s USB rebuffer (measured 2026-06-15), so a
// seek-per-tap would stall playback on every press AND make the escalation
// window unobservable. Instead ONE seek commits once the user stops tapping for
// SEEK_TIER_WINDOW_US. Pure (caller injects now_us) so the logic is host
// unit-testable, mirroring src/input/ir_roku.h.
#ifndef SEEK_TIER_H
#define SEEK_TIER_H
#include <stdint.h>
#include <stdbool.h>

// Per-tap escalation ladder: tap N (same direction, within the window) adds
// seek_tier_step_s[min(N-1, last)] seconds to the pending total.
#define SEEK_TIER_COUNT 4
static const int seek_tier_step_s[SEEK_TIER_COUNT] = {10, 30, 60, 300};

// Idle gap that both (a) resets the escalation ladder and (b) commits the
// accumulated seek.
#define SEEK_TIER_WINDOW_US 800000ull

typedef struct {
    uint8_t  tier;       // current escalation tier (0 .. SEEK_TIER_COUNT-1)
    int8_t   last_dir;   // +1 / -1; only meaningful while armed
    uint64_t last_us;    // time of the last tap
    int32_t  pending_s;  // accumulated signed seconds awaiting commit
    bool     armed;      // a commit is pending
} seek_tier_t;

static inline void seek_tier_reset(seek_tier_t *st) {
    st->tier = 0;
    st->last_dir = 0;
    st->last_us = 0;
    st->pending_s = 0;
    st->armed = false;
}

// Register a fresh tap at now_us. Same direction within the window climbs a
// tier (capped); a direction change, the first tap, or a gap restarts at tier
// 0. The tier's step is added to the pending total. Returns the new pending
// total (signed seconds) for the OSD.
static inline int seek_tier_tap(seek_tier_t *st, bool fwd, uint64_t now_us) {
    int dir = fwd ? 1 : -1;
    bool cont = st->armed && st->last_dir == dir &&
                (now_us - st->last_us) <= SEEK_TIER_WINDOW_US;
    if (cont) {
        if (st->tier < SEEK_TIER_COUNT - 1) st->tier++;
    } else {
        st->tier = 0;
    }
    st->last_dir = (int8_t)dir;
    st->last_us  = now_us;
    st->pending_s += seek_tier_step_s[st->tier] * dir;
    st->armed = true;
    return st->pending_s;
}

// When a commit is armed and the idle window has elapsed since the last tap,
// hand back the accumulated seconds via *out_s, reset the ladder, and return
// true. *out_s may be 0 (taps cancelled out) — the caller should skip the seek
// in that case. Returns false (no commit) otherwise.
//
// Boundary note: commit fires when the gap is >= the window (here `< window`
// returns "not yet"); seek_tier_tap continues the burst when the gap is
// <= the window. At exactly the window both are true, but taps and commit
// checks never share a timestamp so this is moot.
static inline bool seek_tier_commit_due(seek_tier_t *st, uint64_t now_us,
                                        int *out_s) {
    if (!st->armed || (now_us - st->last_us) < SEEK_TIER_WINDOW_US)
        return false;
    *out_s = st->pending_s;
    seek_tier_reset(st);
    return true;
}

#endif
