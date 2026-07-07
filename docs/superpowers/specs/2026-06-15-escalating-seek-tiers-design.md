# Escalating Seek Tiers — Design

**Date:** 2026-06-15
**Status:** REVISED 2026-06-15 after on-device measurement — see "Revision: tap-accumulate / idle-commit" at the bottom. The original "each tap seeks now" model below is superseded.

## Problem

The ±10s seek (Roku FastFwd / Rewind) is too small for long movies. Crossing
several minutes takes many presses. Roku's remote escalates the skip distance
when you tap quickly; we want the same.

## Behavior

Escalating tiers, each fresh tap jumps immediately and bumps the tier for the
next tap:

| Tier | Step  |
|------|-------|
| 0    | 10s   |
| 1    | 30s   |
| 2    | 60s   |
| 3    | 300s (5 min) — top, stays here |

Rules:

- **Each fresh tap seeks now** by the current tier's amount, then advances the
  tier for the *next* tap.
- **Reset window 0.8s:** if more than 0.8s elapses since the last seek tap, the
  tier resets to 0 (10s).
- **Direction change resets to tier 0.** Tapping the opposite direction means
  the user overshot and is now correcting precisely; a 5-min jump on the
  correction would be wrong.
- **Applies in both** normal playback and paused-scrub.

Worked example (rapid same-direction taps): +10s, +30s, +60s, +300s, +300s …
Accumulated landing offsets: 10 / 40 / 100 / 400 / 700s.

## Why this is a small change

The existing code already performs exactly one `do_seek(±10)` per *fresh*
button press. Held-button auto-repeat frames are deliberately ignored for seek
(`poll_controls`: `if (ev.repeat) continue;` — only volume auto-repeats). A
"tap" is therefore already a discrete fresh press (>250ms gap, per
`IR_ROKU_BURST_GAP_US`). The only change is **choosing the step value** passed
to `do_seek`; the seek/resync/A-V machinery underneath is untouched.

## Implementation

One helper plus two call-site swaps in `src/player/player.c`.

### New module state (alongside the existing seek state ~line 91)

- current tier index (0..3)
- last seek-tap timestamp
- last seek direction (+1 / -1 / 0 = none)

### New helper: `next_seek_step(bool fwd)`

Returns the signed seconds to seek (e.g. +30, -10) and updates tier state:

```
dir  = fwd ? +1 : -1
now  = get_absolute_time()
if last_dir == dir AND within 0.8s of last tap:
    tier = min(tier + 1, 3)
else:
    tier = 0                 # first tap, timed out, or direction change
last_tap = now
last_dir = dir
return seek_step_s[tier] * dir      # seek_step_s = {10, 30, 60, 300}
```

First-ever tap: `last_dir == 0 != dir` → tier 0 → 10s. Correct.

### Call-site swaps

- **Run loop** (`poll_controls` seek dispatch, player.c:596–598): replace
  `ctl == CTL_SEEK_FWD ? 10 : -10` with `next_seek_step(ctl == CTL_SEEK_FWD)`.
- **Paused scrub** (`do_pause`, player.c:284): replace
  `c == IR_CMD_SEEK_FWD ? 10 : -10` with
  `next_seek_step(c == IR_CMD_SEEK_FWD)`.

### Reset tier state at file start

Next to `skip_until = 0` (player.c:550): reset tier index, last_dir = 0, clear
last-tap timestamp. A new file always begins at the precise 10s step.

### Unchanged

`do_seek(hdr, has_audio, int dir_s, vframe)` already accepts an arbitrary signed
seconds value and clamps the target to `[0, duration]`. No change to its seek,
index-lookup, audio re-arm, or skip-window logic.

### OSD tweak

`do_seek` currently prints the step via `%+ds`; at tier 3 that reads `+300s`.
Render steps `>= 60s` as minutes (`+5m`, `+1m`, `-5m`); keep seconds below that
(`+10s`, `+30s`). Readability only.

## Testing

- **Unit:** factor `next_seek_step` so the tier logic is testable with injected
  timestamps. Assert: the 10/30/60/300 ladder on rapid same-direction taps; the
  cap at 300s; reset to 10s after a >0.8s gap; reset to 10s on direction change.
- **On-device:** the bench FreeWili IR sender drives timed FastFwd / Rewind
  bursts autonomously (see memory: FreeWili IR sender). Validate real
  escalation, the 0.8s reset window, the direction-change reset, and that
  landings stay A/V in sync after a 5-min jump. No human button presses needed.

## Out of scope (YAGNI)

- Press-and-hold continuous scrub / acceleration.
- Configurable tier ladder.

---

## Revision: tap-accumulate / idle-commit (2026-06-15, post on-device measurement)

The "each tap seeks now" model above was implemented and tested on hardware
(branch `feat/escalating-seek`). It **does not work**, for a measured,
architectural reason.

### Measured root cause

Instrumented RTT on `mack.fwmv` (29.5 min, 224 MB, USB-streamed) showed:

```
c1: seek -> offset ...
DBG do_seek dur=12ms              ← the seek itself is fast
player: buffering (ring=9012)     ← but the ring is now ~empty
player: resumed (ring=1057588)    ← it refills ~1 MB over USB before resuming
DBG seektap gap=1407ms inflight=1 ← so consecutive taps are processed >0.8s
DBG seektap gap=2907ms inflight=0    apart → the tier always resets to 10
```

**Every seek drains the stream ring and forces a full ~1 MB rebuffer (~1.4–2.9 s
at the 1.12 MiB/s USB rate) before playback resumes.** Because tier escalation
was keyed to *processing* time, the rebuffer stall always exceeded the 0.8 s
window, so the tier reset to 10 on every tap — the feature was stuck at +10s.
Tapping faster did not help: fast taps land during the rebuffer/catch-up and
were dropped by the in-flight guard. Even if escalation worked, "seek per tap"
would mean one ~2 s stall per press — unusable for skipping far.

### Revised behavior

Taps **accumulate**; one seek **commits** when tapping stops.

- Each FastFwd/Rewind tap is instant and free: it escalates the tier (same
  10/30/60/300 ladder, same 0.8 s window, same direction-change reset) and adds
  the tier's step to a **pending signed-seconds accumulator**. No seek per tap.
- The OSD shows the pending jump live (`+10s → +40s → +1:40 → +6:40 …`) and the
  projected landing on the position bar — instant per-tap feedback.
- When no tap arrives for `SEEK_TIER_WINDOW_US` (0.8 s), **one** `do_seek` of the
  accumulated total commits → exactly one rebuffer. A net-zero accumulation
  (e.g. +10 then −10) commits nothing.
- Applies in both playback and paused-scrub.

This matches how Roku actually behaves (scrub indicator while tapping, seek on
release) and turns N rebuffer stalls into one.

### Revised module (`seek_tier.h`)

`seek_tier_t` gains `int32_t pending_s` and `bool armed`. New pure interface:

- `seek_tier_tap(st, fwd, now_us)` → escalate tier, add step to `pending_s`,
  arm; returns the new pending total (for the OSD).
- `seek_tier_commit_due(st, now_us, &out_s)` → true once idle ≥ window; hands
  back `pending_s` and resets. `out_s` may be 0 (caller skips the seek).
- `seek_tier_reset(st)` clears tier, direction, pending, armed.

### Revised player wiring

- Playback loop and `do_pause`: a seek tap calls `seek_tier_tap` + shows the
  pending OSD (no `do_seek`). Each loop iteration calls `seek_tier_commit_due`;
  on commit, one `do_seek(pending)` runs (paused path also re-renders the
  landing frame). The in-flight guard is removed (no per-tap seek).
- `do_seek` itself is unchanged except its OSD label now formats arbitrary
  totals as `±M:SS` (`fmt_seek_delta`), since committed totals (e.g. +700s) are
  not round minutes.

### Revised testing

- **Unit:** `seek_tier_tap` accumulation + cap (`P10,P40,P100,P400,P700`),
  negative direction, direction-change tier-reset-and-net, `seek_tier_commit_due`
  not-due-within-window / due-after-window / resets-ladder, net-zero commit.
- **On-device:** confirmed root cause via instrumented RTT; re-validate that
  rapid taps accumulate to `+M:SS` on the OSD and a single seek lands correctly
  with one rebuffer.
