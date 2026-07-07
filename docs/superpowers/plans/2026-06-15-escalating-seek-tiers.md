# Escalating Seek Tiers Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make the FastFwd/Rewind seek escalate (10s → 30s → 60s → 5min) when tapped rapidly, instead of a fixed ±10s.

**Architecture:** A new header-only, pure tier-state module (`src/player/seek_tier.h`) computes the signed seconds for each fresh tap from injected timestamps — making it host-unit-testable like `ir_roku.h`. `player.c` owns one `seek_tier_t` instance and swaps the two hardcoded `±10` seek call-sites to ask the module for the step. The existing `do_seek()` (which already takes arbitrary signed seconds and clamps to the file duration) is unchanged.

**Tech Stack:** C (RP2350B / Pico SDK, SRAM+flash firmware), Python+pytest host harness driving a gcc-compiled C test stub, on-device validation via the bench FreeWili-1 IR sender + RTT.

**Spec:** `docs/superpowers/specs/2026-06-15-escalating-seek-tiers-design.md`

---

## File Structure

- **Create** `src/player/seek_tier.h` — pure escalating-tier state machine. Owns the ladder, the 0.8s reset window, and the direction-change reset. No SDK/time dependency (caller injects `now_us`).
- **Create** `tests/host/seek_tier_harness.c` — reads `fwd/back + timestamp` lines from stdin, prints the signed step per line. Mirrors `tests/host/roku_rep_harness.c`.
- **Create** `tests/test_seek_tier.py` — pytest wrapper compiling and driving the harness. Mirrors `tests/test_ir_roku_repeat.py`.
- **Modify** `src/player/player.c` — include the header, add module state, swap the two seek call-sites, reset tier state at file start, and render the seek OSD label in minutes for steps ≥ 60s.

---

## Task 1: Pure escalating-tier module (`seek_tier.h`)

**Files:**
- Create: `tests/host/seek_tier_harness.c`
- Create: `tests/test_seek_tier.py`
- Create: `src/player/seek_tier.h`

- [ ] **Step 1: Write the host harness**

Create `tests/host/seek_tier_harness.c`. Each stdin line is `<dir> <us>` where
`dir` is `f` (forward) or `b` (back) and `us` is an absolute microsecond
timestamp. It prints the signed step (seconds) returned for each tap.

```c
// tests/host/seek_tier_harness.c — drive seek_tier_step() from stdin.
// Line format: "<f|b> <now_us>"; prints the signed step seconds per line.
#include "player/seek_tier.h"
#include <stdio.h>

int main(void) {
    seek_tier_t st;
    seek_tier_reset(&st);
    char dir;
    unsigned long long us;
    int first = 1;
    while (scanf(" %c %llu", &dir, &us) == 2) {
        int step = seek_tier_step(&st, dir == 'f', (uint64_t)us);
        printf("%s%d", first ? "" : " ", step);
        first = 0;
    }
    printf("\n");
    return 0;
}
```

- [ ] **Step 2: Write the pytest wrapper**

Create `tests/test_seek_tier.py`.

```python
# tests/test_seek_tier.py — escalating seek-tier ladder.
#
# Ladder 10/30/60/300s: each fresh tap seeks by the current tier and the next
# tap (same direction, within the 0.8s window) climbs a tier. A gap > 0.8s or a
# direction change resets to tier 0 (10s).
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

MS = 1000  # microseconds per millisecond


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("seektier") / "seek_tier_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "seek_tier_harness.c")],
                   check=True)
    return exe


def steps(exe, taps):
    inp = "\n".join(f"{d} {t}" for d, t in taps) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return [int(x) for x in out.stdout.split()]


def test_first_tap_is_ten(harness):
    assert steps(harness, [("f", 0)]) == [10]


def test_rapid_forward_climbs_then_caps(harness):
    # Five rapid forward taps 300 ms apart (< 0.8s window): 10/30/60/300/300.
    taps = [("f", i * 300 * MS) for i in range(5)]
    assert steps(harness, taps) == [10, 30, 60, 300, 300]


def test_rapid_back_is_negative(harness):
    taps = [("b", i * 300 * MS) for i in range(3)]
    assert steps(harness, taps) == [-10, -30, -60]


def test_gap_past_window_resets(harness):
    # Second tap 900 ms later (> 0.8s) restarts at tier 0.
    assert steps(harness, [("f", 0), ("f", 900 * MS)]) == [10, 10]


def test_gap_within_window_climbs(harness):
    # 800 ms exactly is still within the window (<=), so it climbs.
    assert steps(harness, [("f", 0), ("f", 800 * MS)]) == [10, 30]


def test_direction_change_resets(harness):
    # Forward then a quick back press: the back press is a tier-0 correction.
    assert steps(harness, [("f", 0), ("f", 300 * MS),
                           ("b", 600 * MS)]) == [10, 30, -10]


def test_reset_function_restarts_ladder(harness):
    # Two independent fast bursts only differ if state carried over; the gap
    # between them (> 0.8s) must reset, proving no stale climb.
    taps = [("f", 0), ("f", 300 * MS),          # 10, 30
            ("f", 2000 * MS), ("f", 2300 * MS)]  # reset -> 10, 30
    assert steps(harness, taps) == [10, 30, 10, 30]
```

- [ ] **Step 3: Run the test to verify it fails**

Run: `python -m pytest tests/test_seek_tier.py -v`
Expected: FAIL — the gcc compile step errors with `player/seek_tier.h: No such file or directory` (header not yet created).

- [ ] **Step 4: Create the header**

Create `src/player/seek_tier.h`.

```c
// src/player/seek_tier.h — escalating seek-tier state machine.
//
// Each fresh FastFwd/Rewind tap seeks by the current tier's step; the NEXT tap
// (same direction, within SEEK_TIER_WINDOW_US of the last) climbs one tier.
// A longer gap, a direction change, or a file change resets to tier 0. The
// module is pure (caller injects now_us) so the ladder is host-unit-testable.
#ifndef SEEK_TIER_H
#define SEEK_TIER_H
#include <stdint.h>
#include <stdbool.h>

// Ladder: tap N seeks by seek_tier_step_s[min(N-1, last)] seconds.
#define SEEK_TIER_COUNT 4
static const int seek_tier_step_s[SEEK_TIER_COUNT] = {10, 30, 60, 300};

// Taps more than this apart restart at tier 0 (10s).
#define SEEK_TIER_WINDOW_US 800000ull

typedef struct {
    uint8_t  tier;      // current tier index (0 .. SEEK_TIER_COUNT-1)
    int8_t   last_dir;  // +1 / -1, or 0 = no prior tap
    uint64_t last_us;   // timestamp of the last tap (valid when last_dir != 0)
} seek_tier_t;

static inline void seek_tier_reset(seek_tier_t *st) {
    st->tier = 0;
    st->last_dir = 0;
    st->last_us = 0;
}

// Register a fresh tap at now_us and return the signed seconds to seek
// (e.g. +30 forward, -10 back). Same direction within the window climbs a
// tier (capped); otherwise restarts at tier 0.
static inline int seek_tier_step(seek_tier_t *st, bool fwd, uint64_t now_us) {
    int dir = fwd ? 1 : -1;
    bool cont = st->last_dir == dir &&
                (now_us - st->last_us) <= SEEK_TIER_WINDOW_US;
    if (cont) {
        if (st->tier < SEEK_TIER_COUNT - 1) st->tier++;
    } else {
        st->tier = 0;
    }
    st->last_dir = (int8_t)dir;
    st->last_us = now_us;
    return seek_tier_step_s[st->tier] * dir;
}

#endif
```

- [ ] **Step 5: Run the test to verify it passes**

Run: `python -m pytest tests/test_seek_tier.py -v`
Expected: PASS (all 7 tests).

- [ ] **Step 6: Commit**

```bash
git add src/player/seek_tier.h tests/host/seek_tier_harness.c tests/test_seek_tier.py
git commit -m "feat(seek): escalating seek-tier state machine + host tests"
```

---

## Task 2: Wire the tier module into the player

**Files:**
- Modify: `src/player/player.c` (include ~line 18; seek state ~line 91-93; `do_pause` seek branch ~line 284; file-start reset ~line 550; run-loop seek dispatch ~line 596-598)

- [ ] **Step 1: Add the include**

In the include block (after `#include "player/home.h"`, player.c:19), add:

```c
#include "player/seek_tier.h"
```

- [ ] **Step 2: Add the module state**

In the seek-state block (player.c:91-93), after `static uint64_t seg_base_samples;`, add:

```c
static seek_tier_t seek_tier;      // escalating ±seek step (10/30/60/300s)
```

- [ ] **Step 3: Swap the run-loop seek dispatch**

Replace the run-loop seek handler (player.c:596-598):

```c
        if (ctl == CTL_SEEK_FWD || ctl == CTL_SEEK_BACK) {
            if (!do_seek(&hdr, has_audio, ctl == CTL_SEEK_FWD ? 10 : -10,
                         &vframe)) { audio_stop(); return PLAY_ABORT; }
            next = get_absolute_time();           // re-base no-audio pacing
        }
```

with:

```c
        if (ctl == CTL_SEEK_FWD || ctl == CTL_SEEK_BACK) {
            int step = seek_tier_step(&seek_tier, ctl == CTL_SEEK_FWD,
                                      to_us_since_boot(get_absolute_time()));
            if (!do_seek(&hdr, has_audio, step,
                         &vframe)) { audio_stop(); return PLAY_ABORT; }
            next = get_absolute_time();           // re-base no-audio pacing
        }
```

- [ ] **Step 4: Swap the paused-scrub seek branch**

Replace the `do_pause` scrub call (player.c:284-285):

```c
                if (!do_seek(hdr, has_audio, c == IR_CMD_SEEK_FWD ? 10 : -10,
                             vframe)) return -1;
```

with:

```c
                int step = seek_tier_step(&seek_tier, c == IR_CMD_SEEK_FWD,
                                          to_us_since_boot(get_absolute_time()));
                if (!do_seek(hdr, has_audio, step, vframe)) return -1;
```

- [ ] **Step 5: Reset tier state at file start**

In `play_file`, next to the seek reset (player.c:550, `skip_until = 0;`), add:

```c
    seek_tier_reset(&seek_tier);
```

- [ ] **Step 6: Build the firmware**

Run: `powershell -File tools/build.ps1`
Expected: build succeeds, ELF written to `C:\buildfiles\movieplayer`. No warnings (the project builds `-Wall -Werror`-clean). Confirm `seek_tier.h` compiled in with no unused-variable or sign warnings.

- [ ] **Step 7: Commit**

```bash
git add src/player/player.c
git commit -m "feat(seek): use escalating tiers for FastFwd/Rewind seek"
```

---

## Task 3: Render the seek OSD label in minutes for big jumps

**Files:**
- Modify: `src/player/player.c` (`do_seek` OSD label, ~line 407-409)

- [ ] **Step 1: Swap the label formatting**

Replace the OSD label block in `do_seek` (player.c:407-409):

```c
    char lbl[8];
    snprintf(lbl, sizeof lbl, "%+ds", dir_s);
    osd_progress(lbl, *vframe, hdr, 2000);
```

with:

```c
    char lbl[8];
    if (dir_s % 60 == 0 && (dir_s <= -60 || dir_s >= 60))
        snprintf(lbl, sizeof lbl, "%+dm", dir_s / 60);   // +5m / +1m / -5m
    else
        snprintf(lbl, sizeof lbl, "%+ds", dir_s);        // +10s / +30s
    osd_progress(lbl, *vframe, hdr, 2000);
```

- [ ] **Step 2: Build the firmware**

Run: `powershell -File tools/build.ps1`
Expected: build succeeds, no warnings.

- [ ] **Step 3: Commit**

```bash
git add src/player/player.c
git commit -m "feat(seek): show seek OSD in minutes for >=60s jumps"
```

---

## Task 4: On-device validation (bench IR sender + RTT)

No code. Validate real escalation, the reset window, the direction-change
reset, and A/V sync after a 5-min jump, using the bench FreeWili-1 IR sender
(`C:\buildfiles\ir_send.py`) and RTT (`tools/rtt.ps1`). FastFwd = `AA55C7EA`,
Rewind = `4BB4C7EA`. Per-tap single frames are sufficient stimulus (each frame
> 250ms from the last is a fresh press). NOTE: FW1 inflates the scripted
`--gap` by ~150-250ms, so keep the climb gap small and the reset gap well above
0.8s — the 0.8s window has margin both ways.

- [ ] **Step 1: Flash and start RTT capture**

```bash
powershell -File tools/flash.ps1
powershell -File tools/rtt.ps1 *> C:\buildfiles\rtt.log
```
Start a movie playing (long file preferred). RTT logs each seek as
`player: seek %+ds -> T=... frame=... skip_until=...` (player.c:410).

- [ ] **Step 2: Verify the escalation ladder**

Beep + wait for OK (per the hardware-test-signaling habit) before firing, then
send 5 FastFwd taps ~0.3s apart:

```bash
python C:\buildfiles\ir_send.py FW4989 AA55C7EA --order be --repeat 5 --rgap 0.3
```
Expected in `rtt.log`: five seeks with `+10s, +30s, +60s, +300s, +300s` (T
advancing by the accumulating amounts, clamped at the file duration).

- [ ] **Step 3: Verify the reset window**

Send 2 FastFwd taps ~1.5s apart (> 0.8s):

```bash
python C:\buildfiles\ir_send.py FW4989 AA55C7EA --order be --repeat 2 --rgap 1.5
```
Expected: both seeks are `+10s` (the second did not climb).

- [ ] **Step 4: Verify direction-change reset**

Send 2 fast FastFwd taps, then a quick Rewind (within 0.8s of the last FF):

```bash
python C:\buildfiles\ir_send.py FW4989 AA55C7EA AA55C7EA 4BB4C7EA --order be --gap 0.3
```
Expected: `+10s, +30s, -10s` — the Rewind is a tier-0 correction, not `-300s`.

- [ ] **Step 5: Verify A/V sync after a big jump**

After the Step 2 burst lands a +300s jump, watch/listen: video and audio
resume in sync at the destination (the existing index/seed path is unchanged,
so this should hold — confirm the 5-min jump didn't expose an edge). Confirm
the OSD reads `+5m` on the top-tier jumps and `+10s`/`+30s` on the small ones.

- [ ] **Step 6: Record the result**

Write a short findings note to
`docs/superpowers/findings/2026-06-15-escalating-seek-tiers.md` capturing the
RTT lines for each step and the observed on-screen behavior. Commit it.

```bash
git add docs/superpowers/findings/2026-06-15-escalating-seek-tiers.md
git commit -m "docs(seek): on-device validation of escalating seek tiers"
```

---

## Self-Review Notes

- **Spec coverage:** ladder 10/30/60/300 (Task 1 header + tests), each-tap-jumps-now (Task 2 swaps, immediate `do_seek` per tap), 0.8s reset (`SEEK_TIER_WINDOW_US`, tested), direction-change reset (tested + Task 4 Step 4), both playback & paused (Task 2 Steps 3-4), reset at file start (Task 2 Step 5), `do_seek` unchanged (only call-sites swapped), `+5m` OSD (Task 3). All spec sections map to a task.
- **Timing source:** `do_seek`'s clamp to `[0, duration]` is unchanged, so over-tapping past the ends is already safe. The tier timestamp is taken at the `do_seek` call site (sub-frame after the IR press); `poll_controls` returns one seek per drain pass, matching existing behavior — no regression.
- **Type consistency:** `seek_tier_t`, `seek_tier_reset()`, `seek_tier_step()`, `seek_tier_step_s[]`, `SEEK_TIER_COUNT`, `SEEK_TIER_WINDOW_US` are used identically in the header, harness, and player.c.
