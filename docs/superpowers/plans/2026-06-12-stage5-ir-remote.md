# Stage 5: IR Remote Control (Roku) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Control the Stage 4 movie player from a Roku IR remote: play/pause, next/prev file, volume/mute, ±10 s seek, power (screen off), with letterbox-bar OSD feedback.

**Architecture:** A pure-C NEC decoder (host-testable) driven by a GPIO IRQ on core 1 (GPIO 24) pushes events through an SPSC queue to the core-0 player, which polls between records. Seek rides on a new packer-written index table (record offsets + ADPCM state snapshots in the reserved `index_offset` header field) plus a small producer reposition handshake mirroring the existing generation machinery.

**Tech Stack:** Pico SDK 2.2.0 (RP2350B), FatFs + vendored usbmsc, pytest + host gcc (msys64) for the decoder, RTT for hardware gates.

**Spec:** `docs/superpowers/specs/2026-06-12-stage5-ir-remote-design.md` — read it first.

**Branch:** work on `stage5-ir-remote` off `main` in this working directory (hardware tooling — `tools/build.ps1`, `tools/flash.ps1`, `tools/rtt.ps1` — is wired to this checkout; no worktree).

**Build/flash/debug cheat-sheet** (from project memory; details in `tools/`):
- Build: `powershell -File tools/build.ps1` (USB flavor, the default). Flash-blob flavor: add `-SourceFlash`. Add `-Clean` after CMake changes. Output: `C:\buildfiles\movieplayer`.
- Flash + run: `powershell -File tools/flash.ps1`. Diagnostics: RTT only (`powershell -File tools/rtt.ps1`) — there is no UART.
- Host tests: `python -m pytest tests -q` from the repo root (expects 19 passing today).
- Hardware gates need the user: flash, start RTT, then ask the user to perform the physical steps and paste/report RTT output.

---

### Task 0: Branch

- [ ] **Step 1: Create the work branch**

```powershell
git checkout -b stage5-ir-remote
```

---

### Task 1: NEC decoder core (pure C, host-tested)

The decoder is SDK-free so a host gcc can compile it. It consumes GPIO edges
(`level` = pin level AFTER the edge, absolute microsecond time) and emits
32-bit NEC frames and repeat events. Receiver idles HIGH; a "mark" is LOW.
Bits accumulate LSB-first in arrival order, so a frame reads as the
little-endian byte sequence `[addr_lo, addr_hi, cmd, ~cmd]` — exactly the
vendor Roku constant layout (OK = `0xD52AC7EA` = EA C7 2A D5).

**Files:**
- Create: `src/input/ir_nec_core.h`
- Create: `src/input/ir_nec_core.c`
- Create: `tests/host/nec_harness.c`
- Test: `tests/test_ir_nec.py`

- [ ] **Step 1: Write the host harness**

Create `tests/host/nec_harness.c`:

```c
// Host test harness for the NEC decoder core: reads "level delta_us" pairs
// (level after the edge, duration of the period that just ended) from stdin,
// prints one line per decoded event.
#include <stdio.h>
#include "input/ir_nec_core.h"

int main(void) {
    ir_nec_t d;
    ir_nec_init(&d);
    unsigned level;
    unsigned long dur;
    unsigned long long t = 0;
    while (scanf("%u %lu", &level, &dur) == 2) {
        t += dur;
        ir_nec_event_t ev;
        if (ir_nec_edge(&d, level != 0, t, &ev))
            printf("%s %08lx\n", ev.repeat ? "RPT" : "CODE",
                   (unsigned long)ev.code);
    }
    return 0;
}
```

- [ ] **Step 2: Write the failing tests**

Create `tests/test_ir_nec.py`:

```python
# tests/test_ir_nec.py — NEC decoder core, compiled and run on the host.
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")

pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("nec") / "nec_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "nec_harness.c"),
                    str(ROOT / "src" / "input" / "ir_nec_core.c")],
                   check=True)
    return exe


def run(exe, edges):
    inp = "\n".join(f"{lvl} {dur}" for lvl, dur in edges) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return out.stdout.split()


# Waveform builders. Receiver idles HIGH; mark = LOW period.
# Edge tuples: (level_after_edge, duration_of_period_that_just_ended).
def nec_frame(code, jitter=1.0):
    edges = [(0, 50000)]                      # long idle high, then AGC starts
    def mark(us):  edges.append((1, int(us * jitter)))
    def space(us): edges.append((0, int(us * jitter)))
    mark(9000); space(4500)
    for i in range(32):
        mark(562)
        space(1687 if (code >> i) & 1 else 562)
    mark(562)                                 # stop mark
    return edges


def nec_repeat(gap_us=40000):
    return [(0, gap_us), (1, 9000), (0, 2250), (1, 562)]


ROKU_OK = 0xD52AC7EA


def test_clean_frame(harness):
    assert run(harness, nec_frame(ROKU_OK)) == ["CODE", "d52ac7ea"]


def test_two_frames_back_to_back(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_frame(0xF00FC7EA))
    assert out == ["CODE", "d52ac7ea", "CODE", "f00fc7ea"]


def test_repeat_follows_frame(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_repeat())
    assert out == ["CODE", "d52ac7ea", "RPT", "d52ac7ea"]


def test_orphan_repeat_dropped(harness):
    assert run(harness, nec_repeat()) == []


def test_stale_repeat_dropped(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_repeat(gap_us=500000))
    assert out == ["CODE", "d52ac7ea"]


def test_timing_jitter_within_tolerance(harness):
    assert run(harness, nec_frame(ROKU_OK, jitter=1.15)) == ["CODE", "d52ac7ea"]
    assert run(harness, nec_frame(ROKU_OK, jitter=0.87)) == ["CODE", "d52ac7ea"]


def test_noise_rejected(harness):
    edges = [(0, 30000)] + [(1, 300), (0, 300)] * 40
    assert run(harness, edges) == []


def test_truncated_frame_then_clean_frame(harness):
    edges = nec_frame(ROKU_OK)[:30] + nec_frame(ROKU_OK)
    assert run(harness, edges) == ["CODE", "d52ac7ea"]
```

- [ ] **Step 3: Run tests to verify they fail**

Run: `python -m pytest tests/test_ir_nec.py -q`
Expected: FAIL/ERROR in the `harness` fixture (gcc cannot find `ir_nec_core.*`).

- [ ] **Step 4: Implement the decoder**

Create `src/input/ir_nec_core.h`:

```c
// src/input/ir_nec_core.h — pure NEC decoder state machine (no SDK deps, so
// the host test suite can compile it). Fed one GPIO edge at a time; emits
// 32-bit frames and repeat events. The receiver idles HIGH (demodulating
// TSOP-style part); a "mark" is a LOW period. Bits accumulate LSB-first in
// arrival order, so a frame reads as the little-endian byte sequence
// [addr_lo, addr_hi, cmd, ~cmd] — matching the vendor Roku constants
// (e.g. OK = 0xD52AC7EA).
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
    uint32_t last_code;       // replayed by repeat frames
    uint64_t last_edge_us;
    uint64_t last_event_us;   // repeat-chain freshness gate
} ir_nec_t;

void ir_nec_init(ir_nec_t *d);

// Process one edge. `level` = pin level AFTER the edge; `t_us` = edge time.
// Returns true when a complete event was decoded into *out.
bool ir_nec_edge(ir_nec_t *d, bool level, uint64_t t_us, ir_nec_event_t *out);

#endif
```

Create `src/input/ir_nec_core.c`:

```c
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

static bool near_us(uint32_t d, uint32_t nominal) {       // +/-25 %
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
            return true;                 // stop mark self-resets via ST_BIT_MARK
        }
        break;
    }
    return false;
}
```

- [ ] **Step 5: Run tests to verify they pass**

Run: `python -m pytest tests/test_ir_nec.py -q`
Expected: 8 passed.

- [ ] **Step 6: Run the full suite (no regressions)**

Run: `python -m pytest tests -q`
Expected: 27 passed (19 existing + 8 new).

- [ ] **Step 7: Commit**

```powershell
git add src/input/ir_nec_core.h src/input/ir_nec_core.c tests/host/nec_harness.c tests/test_ir_nec.py
git commit -m "feat: NEC IR decoder core (pure C, host-tested)"
```

---

### Task 2: IR driver glue + Roku map + Gate A logging

GPIO-IRQ wiring on core 1, SPSC event queue to core 0, the Roku code table,
and DIAG logging of every event so Gate A can verify the actual remote.
No host test (hardware paths); Gate A is the test.

**Files:**
- Create: `src/input/ir_nec.h`
- Create: `src/input/ir_nec.c`
- Create: `src/input/ir_roku.h`
- Modify: `CMakeLists.txt` (add the two new .c files)
- Modify: `src/stream/source_usb.c` (call `ir_init()` at the top of `source_run`)
- Modify: `src/stream/source_flash.c` (same)

- [ ] **Step 1: Write the driver header**

Create `src/input/ir_nec.h`:

```c
// src/input/ir_nec.h — IR remote receiver: GPIO-IRQ NEC decode on core 1,
// SPSC event queue drained by core 0. Pin: FW2 display processor IR receiver
// on GPIO 24 (experiments/fw2ref/FW2Display_pin_definitions.h).
#ifndef IR_NEC_H
#define IR_NEC_H
#include "input/ir_nec_core.h"

#define IR_RX_GPIO 24

// Hook the GPIO IRQ on the CALLING core (call from core 1's entry).
void ir_init(void);

// Drain one decoded event (core 0 only). False when the queue is empty.
bool ir_poll(ir_nec_event_t *out);

#endif
```

- [ ] **Step 2: Write the driver**

Create `src/input/ir_nec.c`:

```c
#include "input/ir_nec.h"
#include "platform/diag.h"
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"

#define IR_QUEUE_LEN 8u                      // power of two
static ir_nec_event_t queue[IR_QUEUE_LEN];
static volatile uint32_t q_head, q_tail;     // free-running; head = ISR side

static ir_nec_t dec;

static void ir_gpio_irq(uint gpio, uint32_t events) {
    (void)gpio; (void)events;
    ir_nec_event_t ev;
    if (!ir_nec_edge(&dec, gpio_get(IR_RX_GPIO), time_us_64(), &ev)) return;
    if (q_head - q_tail >= IR_QUEUE_LEN) return;   // full: drop the newest
    queue[q_head % IR_QUEUE_LEN] = ev;
    __dmb();
    q_head++;
}

void ir_init(void) {
    ir_nec_init(&dec);
    gpio_init(IR_RX_GPIO);
    gpio_set_dir(IR_RX_GPIO, GPIO_IN);
    gpio_pull_up(IR_RX_GPIO);    // demodulator output idles high
    gpio_set_irq_enabled_with_callback(
        IR_RX_GPIO, GPIO_IRQ_EDGE_RISE | GPIO_IRQ_EDGE_FALL, true, ir_gpio_irq);
    DIAG("ir: rx on GPIO %d (core %u)\n", IR_RX_GPIO, (unsigned)get_core_num());
}

bool ir_poll(ir_nec_event_t *out) {
    if (q_head == q_tail) return false;
    *out = queue[q_tail % IR_QUEUE_LEN];
    __dmb();
    q_tail++;
    return true;
}
```

- [ ] **Step 3: Write the Roku table**

Create `src/input/ir_roku.h`:

```c
// src/input/ir_roku.h — Roku remote NEC codes (extended-NEC address 0xEAC7)
// and the player command map. Code values vendored from the FreeWili vendor
// app (experiments/fw2ref/rmpLib/rpIRComm.h, citing github.com/probonopd/irdb);
// full 32-bit frames in arrival order [addr_lo addr_hi cmd ~cmd], LSB-first.
// If Gate A shows a different remote variant, fix THIS TABLE, not the decoder.
#ifndef IR_ROKU_H
#define IR_ROKU_H
#include <stdint.h>

typedef enum {
    IR_CMD_NONE = 0,
    IR_CMD_PLAYPAUSE,
    IR_CMD_NEXT,
    IR_CMD_PREV,
    IR_CMD_SEEK_FWD,
    IR_CMD_SEEK_BACK,
    IR_CMD_VOL_UP,
    IR_CMD_VOL_DOWN,
    IR_CMD_MUTE,
    IR_CMD_POWER,
} ir_cmd_t;

#define IR_ROKU_OK       0xD52AC7EAu
#define IR_ROKU_PLAY     0xB34CC7EAu
#define IR_ROKU_POWER    0xE817C7EAu
#define IR_ROKU_VOL_UP   0xF00FC7EAu
#define IR_ROKU_VOL_DOWN 0xEF10C7EAu
#define IR_ROKU_LEFT     0x619EC7EAu
#define IR_ROKU_RIGHT    0xD22DC7EAu
#define IR_ROKU_UP       0x6699C7EAu
#define IR_ROKU_DOWN     0xCC33C7EAu
#define IR_ROKU_HOME     0xFC03C7EAu
#define IR_ROKU_BACK     0x9966C7EAu
#define IR_ROKU_STAR     0x9361C7EAu
#define IR_ROKU_REWIND   0x4BB4C7EAu
#define IR_ROKU_FASTFWD  0xAA55C7EAu

static inline ir_cmd_t ir_roku_map(uint32_t code) {
    switch (code) {
    case IR_ROKU_OK:
    case IR_ROKU_PLAY:     return IR_CMD_PLAYPAUSE;
    case IR_ROKU_RIGHT:    return IR_CMD_NEXT;
    case IR_ROKU_LEFT:     return IR_CMD_PREV;
    case IR_ROKU_FASTFWD:  return IR_CMD_SEEK_FWD;
    case IR_ROKU_REWIND:   return IR_CMD_SEEK_BACK;
    case IR_ROKU_VOL_UP:   return IR_CMD_VOL_UP;
    case IR_ROKU_VOL_DOWN: return IR_CMD_VOL_DOWN;
    case IR_ROKU_STAR:     return IR_CMD_MUTE;
    case IR_ROKU_POWER:    return IR_CMD_POWER;
    default:               return IR_CMD_NONE;
    }
}

#endif
```

- [ ] **Step 4: Wire into the build and both sources**

In `CMakeLists.txt`, in the `add_executable(movieplayer ...)` list, after
`src/main.c` add:

```cmake
    src/input/ir_nec_core.c
    src/input/ir_nec.c
```

In `src/stream/source_usb.c`: add `#include "input/ir_nec.h"` to the include
block, and make the first line of `source_run()`:

```c
void source_run(void) {
    ir_init();                 // IR decode rides core 1's GPIO IRQ
    usb_msc_init();
```

In `src/stream/source_flash.c`: same include; make the first line of
`source_run()`:

```c
void source_run(void) {
    ir_init();                 // IR decode rides core 1's GPIO IRQ
    const uint8_t *blob = (const uint8_t *)(XIP_BASE + FWMV_FLASH_OFFSET);
```

- [ ] **Step 5: Temporary Gate A probe in the player**

In `src/player/player.c`: add includes `#include "input/ir_nec.h"` and
`#include "input/ir_roku.h"`. At the top of the `for (;;)` body in
`player_loop()` (before the `req_gen` check) add:

```c
        // Gate A probe: log every IR event (made permanent-but-quieter later).
        ir_nec_event_t ir_ev;
        while (ir_poll(&ir_ev))
            DIAG("ir: code=%08x%s cmd=%d\n", (unsigned)ir_ev.code,
                 ir_ev.repeat ? " (rpt)" : "", (int)ir_roku_map(ir_ev.code));
```

(This drains the queue once per loop — during playback `play_file` doesn't
return for minutes, so Gate A should be run on the WAIT SCREEN, no drive
inserted, where this loop spins at 20 Hz. Task 4 moves polling into
`play_file`.)

- [ ] **Step 6: Build both flavors**

Run: `powershell -File tools/build.ps1 -Clean` then
`powershell -File tools/build.ps1 -SourceFlash -Clean`
Expected: both succeed. Rebuild the USB flavor last (that is the Gate A image):
`powershell -File tools/build.ps1 -Clean`.

- [ ] **Step 7: Commit**

```powershell
git add src/input/ir_nec.h src/input/ir_nec.c src/input/ir_roku.h CMakeLists.txt src/stream/source_usb.c src/stream/source_flash.c src/player/player.c
git commit -m "feat: IR GPIO-IRQ driver on core 1 + Roku code table + Gate A logging"
```

---

### Task 3: GATE A — live code capture (hardware, needs the user)

- [ ] **Step 1: Flash and attach RTT**

Run: `powershell -File tools/flash.ps1` then `powershell -File tools/rtt.ps1`
Expected boot lines include `ir: rx on GPIO 24 (core 1)`.

- [ ] **Step 2: Ask the user to press every remote button (no drive inserted)**

Ask: "Point the Roku remote at the board (no USB drive inserted) and press,
one at a time: OK, Play, Power, Vol+, Vol−, Left, Right, Up, Down, Home,
Back, Star(*), Rewind, FastFwd. Then HOLD Vol+ for two seconds. Tell me what
the RTT log shows."

- [ ] **Step 3: Evaluate**

PASS criteria:
- Every press logs exactly one `ir: code=XXXXXXXX cmd=N` line (no repeat spam,
  no garbage codes between presses).
- The codes match the `IR_ROKU_*` table (mapped `cmd` ≠ 0 for the mapped
  buttons). If codes differ but are CONSISTENT, update `ir_roku.h` constants
  to the captured values, rebuild, re-verify, and note the change for the
  findings doc.
- Holding Vol+ logs a stream of `(rpt)` lines at roughly 9/s.
- (Then) Insert the USB drive, let a movie play, mash buttons: the
  `fps=.. ring_low=..` telemetry stays normal (ISR does not hurt usbmsc).
  Events logged during playback are NOT expected to print until Task 4 —
  the wait-screen capture is the code check here.

If the receiver polarity is inverted (no events at all): check RTT for any
edge activity by temporarily logging in the ISR; if idle level is LOW, the
decoder's `was_mark = level` becomes `was_mark = !level` — but verify with
the user before changing.

- [ ] **Step 4: Record results**

Append findings (actual codes seen, any table fixes) to
`docs/superpowers/findings/2026-06-12-stage5-gate-a.md` and commit:

```powershell
git add docs/superpowers/findings/2026-06-12-stage5-gate-a.md
git commit -m "docs: Stage 5 Gate A findings - IR capture verified"
```

---

### Task 4: OSD module

**Files:**
- Create: `src/player/osd.h`
- Create: `src/player/osd.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write the module**

Create `src/player/osd.h`:

```c
// src/player/osd.h — transient status text in the bottom letterbox bar (the
// proven BUFFERING pattern): draw on action, auto-clear after a timeout.
// Core 0 only. No-op when the video is full-height (no bar to draw in).
#ifndef OSD_H
#define OSD_H
#include <stdint.h>

void osd_set_geometry(int video_w, int video_h);  // call at file start
void osd_show(const char *msg, uint32_t ttl_ms);  // ttl 0 = until osd_clear
void osd_clear(void);                             // repaint the bar
void osd_tick(void);                              // expire stale text (cheap)

#endif
```

Create `src/player/osd.c`:

```c
#include "player/osd.h"
#include "display/st7796.h"
#include "pico/time.h"
#include <stdbool.h>

static int vid_w, vid_h;
static bool shown, has_ttl;
static absolute_time_t expiry;

void osd_set_geometry(int video_w, int video_h) {
    vid_w = video_w;
    vid_h = video_h;
    shown = false;            // bars were just repainted by the caller
}

static int bar_h(void) { return (ST7796_H - vid_h) / 2; }

void osd_show(const char *msg, uint32_t ttl_ms) {
    if (bar_h() <= 0) return;
    if (shown) osd_clear();                  // wipe the previous text
    int scale = bar_h() >= 18 ? 2 : 1;       // the BUFFERING text geometry
    int y = ST7796_H - bar_h() / 2 - 4 * scale;
    st7796_draw_text(8, y, scale, 0xFFFF, 0x0000, msg);
    shown = true;
    has_ttl = ttl_ms != 0;
    if (has_ttl) expiry = make_timeout_time_ms(ttl_ms);
}

void osd_clear(void) {
    if (!shown) return;
    shown = false;
    st7796_bars_invalidate();
    st7796_paint_bars(vid_w, vid_h, 0x0000);
}

void osd_tick(void) {
    if (shown && has_ttl && time_reached(expiry)) osd_clear();
}
```

- [ ] **Step 2: Add to CMakeLists.txt** (in the source list, after `src/player/player.c`):

```cmake
    src/player/osd.c
```

- [ ] **Step 3: Build**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: success (module compiles; not yet called).

- [ ] **Step 4: Commit**

```powershell
git add src/player/osd.h src/player/osd.c CMakeLists.txt
git commit -m "feat: letterbox-bar OSD module"
```

---

### Task 5: Player controls — pause, volume, mute, power

All control handling lives in `player.c` (it is inseparable from the record
loop's state). Polling happens between records; worst-case latency is one
MJPEG decode + one frame period (~100 ms), imperceptible for remote input.

**Files:**
- Modify: `src/player/player.c`

- [ ] **Step 1: Add includes and control state**

In `src/player/player.c` add to the includes (ir includes exist from Task 2):

```c
#include "player/osd.h"
```

After the `buf_start_target` block (player.c:30-31) add:

```c
// ---- IR remote control state (Stage 5) ----
typedef enum { CTL_NONE, CTL_NEXT, CTL_PREV, CTL_SEEK_FWD, CTL_SEEK_BACK,
               CTL_ABORT } ctl_t;

#define VOL_SHIFT_MAX 6          // 6 dB per step: 0 dB .. -36 dB, then mute
#define GAIN_MUTE     15         // s16 >> 15 = silence
static int vol_shift;            // 0 = full scale
static bool user_mute;
static absolute_time_t vol_step_gate;   // held-button repeat throttle

// force_mute covers the pause drain window; user_mute survives across it.
static void apply_gain(bool force_mute) {
    audio_set_gain_shift(user_mute || force_mute ? GAIN_MUTE : vol_shift);
}

static void osd_show_vol(void) {
    if (user_mute) { osd_show("MUTE", 2000); return; }
    char msg[12] = "VOL ";
    int bars = VOL_SHIFT_MAX + 1 - vol_shift;        // 1..7
    for (int i = 0; i < VOL_SHIFT_MAX + 1; i++)
        msg[4 + i] = i < bars ? '#' : '-';
    msg[4 + VOL_SHIFT_MAX + 1] = 0;
    osd_show(msg, 2000);
}

// Volume/mute: legal in every context (playing, paused, buffering).
// Returns true if the event was one of them.
static bool handle_stationary(ir_cmd_t c, bool is_repeat) {
    if (is_repeat && (c == IR_CMD_VOL_UP || c == IR_CMD_VOL_DOWN) &&
        !time_reached(vol_step_gate))
        return true;                                  // throttled: swallow
    switch (c) {
    case IR_CMD_VOL_UP:
        if (vol_shift > 0) vol_shift--;
        vol_step_gate = make_timeout_time_ms(150);
        apply_gain(false); osd_show_vol(); return true;
    case IR_CMD_VOL_DOWN:
        if (vol_shift < VOL_SHIFT_MAX) vol_shift++;
        vol_step_gate = make_timeout_time_ms(150);
        apply_gain(false); osd_show_vol(); return true;
    case IR_CMD_MUTE:
        if (is_repeat) return true;
        user_mute = !user_mute;
        apply_gain(false); osd_show_vol(); return true;
    default:
        return false;
    }
}
```

- [ ] **Step 2: Add the pause/power machinery**

Below `handle_stationary` add:

```c
// Drain-then-pause (the Stage 4 clock-safe sequence) with instant mute over
// the drain. Returns -1 session died, 1 we paused the engine, 0 engine was
// not running (video-only / lead / already paused by buffering).
static int pause_engine(bool has_audio) {
    if (!(has_audio && audio_stream_running())) return 0;
    apply_gain(true);                  // silence within one refill (<=128 ms)
    absolute_time_t deadline = make_timeout_time_ms(2000);
    while (audio_samples_played() < audio_stream_samples_fed() &&
           !time_reached(deadline)) {
        if (g_source.req_gen != acked_gen) return -1;
        tight_loop_contents();
    }
    audio_stream_pause();
    return 1;
}

// User pause (and screen-off when `dark`). Parks between records until
// unpaused. Returns false when the session died (caller aborts).
static bool do_pause(bool has_audio, bool dark) {
    int paused = pause_engine(has_audio);
    if (paused < 0) return false;
    if (dark) {
        board_backlight_set(0);
        backlight_on = false;
    } else {
        osd_show("PAUSED", 0);
    }
    bool stay = true;
    while (stay) {
        if (g_source.req_gen != acked_gen) return false;   // yank: normal abort
        ir_nec_event_t ev;
        if (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (ev.repeat) {
                if (!dark) handle_stationary(c, true);
            } else if (dark) {
                stay = false;          // any key wakes; the key is consumed
            } else if (c == IR_CMD_PLAYPAUSE || c == IR_CMD_POWER) {
                if (c == IR_CMD_POWER) {     // pause -> screen off, stay parked
                    board_backlight_set(0);
                    backlight_on = false;
                    dark = true;
                    osd_clear();
                    continue;
                }
                stay = false;
            } else {
                handle_stationary(c, false);
            }
        }
        tight_loop_contents();
    }
    if (dark) {
        board_backlight_set(255);
        backlight_on = true;
    }
    osd_clear();
    apply_gain(false);                 // refill picks the user gain back up
    if (paused == 1) audio_stream_resume();
    return true;
}

// Between-records control dispatch. Pause/power are handled internally;
// navigation is returned to the record loop which owns the stream machinery.
static ctl_t poll_controls(bool has_audio, absolute_time_t *pace_next) {
    osd_tick();
    ir_nec_event_t ev;
    while (ir_poll(&ev)) {
        ir_cmd_t c = ir_roku_map(ev.code);
        DIAG("ir: code=%08x%s cmd=%d\n", (unsigned)ev.code,
             ev.repeat ? " (rpt)" : "", (int)c);
        if (handle_stationary(c, ev.repeat)) continue;
        if (ev.repeat) continue;       // only volume auto-repeats
        switch (c) {
        case IR_CMD_PLAYPAUSE:
        case IR_CMD_POWER:
            if (!do_pause(has_audio, c == IR_CMD_POWER)) return CTL_ABORT;
            *pace_next = get_absolute_time();   // re-base no-audio pacing
            break;
        case IR_CMD_NEXT:      return CTL_NEXT;
        case IR_CMD_PREV:      return CTL_PREV;
        case IR_CMD_SEEK_FWD:  return CTL_SEEK_FWD;
        case IR_CMD_SEEK_BACK: return CTL_SEEK_BACK;
        default: break;
        }
    }
    return CTL_NONE;
}
```

- [ ] **Step 3: Hook into the record loop and buffer_up**

In `play_file()`, right after `st7796_paint_bars(...)` at the top
(player.c:144) add:

```c
    osd_set_geometry(hdr.width, hdr.height);
```

In the record loop, immediately after the low-water buffering block (after
the `DIAG("player: resumed ...)` line, before `fwmv_record_hdr_t rh;`) add:

```c
        ctl_t ctl = poll_controls(has_audio, &next);
        if (ctl == CTL_ABORT) { audio_stop(); return PLAY_ABORT; }
        if (ctl == CTL_NEXT)  { audio_stop(); return PLAY_NEXT; }
        if (ctl == CTL_PREV)  { audio_stop(); return PLAY_PREV; }
        // CTL_SEEK_* handled in the seek task; ignored for now.
```

Change `buffer_up` to honor volume/mute and navigation while buffering: new
signature `static bool buffer_up(uint32_t target, const fwmv_header_t *hdr,
ctl_t *nav)` — set `*nav = CTL_NONE;` at entry, and inside the wait loop
(next to the `time_reached(next_draw)` check) add:

```c
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (handle_stationary(c, ev.repeat) || ev.repeat) continue;
            if (c == IR_CMD_NEXT) { *nav = CTL_NEXT; return true; }
            if (c == IR_CMD_PREV) { *nav = CTL_PREV; return true; }
            // pause/power/seek are ignored while buffering (short window)
        }
```

Update both `buffer_up` call sites in `play_file`:

```c
    ctl_t nav = CTL_NONE;
    if (!buffer_up(start_target, &hdr, &nav)) return PLAY_ABORT;
    if (nav == CTL_NEXT) { audio_stop(); return PLAY_NEXT; }
    if (nav == CTL_PREV) { audio_stop(); return PLAY_PREV; }
```

(and the same three lines after the mid-play `buffer_up(resume_target, &hdr,
&nav)` call, where the existing `{ audio_stop(); return PLAY_ABORT; }` failure
branch stays as-is).

- [ ] **Step 4: Result codes + wait-screen power + drop the Gate A probe**

In the `play_result_t` enum (player.c:21) add the two nav results:

```c
typedef enum { PLAY_END, PLAY_ABORT, PLAY_ERR, PLAY_NEXT, PLAY_PREV } play_result_t;
```

In `player_loop()`: REPLACE the Gate A probe block from Task 2 with
wait-screen handling — inside the `if (g_source.state != SRC_STREAMING || ...)`
branch, before `sleep_ms(50);`:

```c
            ir_nec_event_t ev;
            while (ir_poll(&ev)) {
                DIAG("ir: code=%08x%s\n", (unsigned)ev.code,
                     ev.repeat ? " (rpt)" : "");
                if (!ev.repeat && ir_roku_map(ev.code) == IR_CMD_POWER) {
                    backlight_on = !backlight_on;
                    board_backlight_set(backlight_on ? 255 : 0);
                }
            }
```

And update the result dispatch at the bottom of `player_loop()`:

```c
        play_result_t r = play_file();
        if (r == PLAY_ERR || r == PLAY_NEXT) g_source.skip_req++;
        if (r == PLAY_PREV) g_source.prev_req++;     // producer support: next task
        if (r != PLAY_ABORT) g_source.files_done++;
```

(`prev_req` does not exist yet — Task 6 adds it. To keep this task buildable,
use `g_source.skip_req++;` for PLAY_PREV here with a `// TODO Task 6` comment,
OR do Step 4 of Task 6 first. Preferred: write `g_source.skip_req++` now and
fix in Task 6.)

- [ ] **Step 5: Build**

Run: `powershell -File tools/build.ps1`
Expected: success, no warnings about unused CTL_SEEK values (the switch
ignores them via the `if` chain).

- [ ] **Step 6: Commit**

```powershell
git add src/player/player.c
git commit -m "feat: IR controls - pause/resume, volume, mute, power, nav plumbing"
```

---

### Task 6: Previous-file support in the producer

**Files:**
- Modify: `src/stream/source.h` (add `prev_req`)
- Modify: `src/stream/source_usb.c` (honor it)
- Modify: `src/player/player.c` (PLAY_PREV bumps it)

- [ ] **Step 1: Add the counter**

In `src/stream/source.h`, inside `source_ctrl_t` after `skip_req`:

```c
    volatile uint32_t prev_req;   // consumer-owned: previous-file counter
```

- [ ] **Step 2: Honor it in source_usb.c**

Add a module-static next to `skip_seen` (source_usb.c:30):

```c
static uint32_t prev_seen;        // last g_source.prev_req we acknowledged
```

In `source_run()` next to `skip_seen = g_source.skip_req;` add:

```c
    prev_seen = g_source.prev_req;
```

In `stream_file()`: add a prev check beside every `skip_req` check (the push
loop and the files_done wait loop):

```c
            if (g_source.prev_req != prev_seen) { f_close(&f); return true; }
```

(in the wait loop, the `f_close` is already done at EOF in the current code —
match the structure that exists at that point; after Task 8's restructure both
checks live in the two loops with the file still open.)

Replace the playlist advance in `source_run()`:

```c
        source_begin_session();
        int i = 0;
        while (usb_msc_ready()) {
            if (!stream_file(i)) break;          // device trouble -> rescan
            bool resync = false;
            if (g_source.skip_req != skip_seen) {
                skip_seen = g_source.skip_req;   // next file / bad file
                resync = true;
                i = (i + 1) % n_files;
            } else if (g_source.prev_req != prev_seen) {
                prev_seen = g_source.prev_req;   // previous file (wraps)
                resync = true;
                i = (i + n_files - 1) % n_files;
            } else {
                i = (i + 1) % n_files;           // normal advance
            }
            if (resync) {
                source_abort_session();          // fresh ring for the jump
                source_begin_session();
            }
        }
```

- [ ] **Step 3: Fix the player dispatch**

In `player_loop()` (from Task 5 Step 4) make PLAY_PREV bump the real counter:

```c
        if (r == PLAY_PREV) g_source.prev_req++;
```

(Note: on the flash source `prev_req` is ignored; a PREV there degenerates to
a blob restart via the subsequent header-parse failure + skip. Acceptable —
the flash flavor is a bench rig.)

- [ ] **Step 4: Build both flavors**

Run: `powershell -File tools/build.ps1` and
`powershell -File tools/build.ps1 -SourceFlash`
Expected: both succeed.

- [ ] **Step 5: Commit**

```powershell
git add src/stream/source.h src/stream/source_usb.c src/player/player.c
git commit -m "feat: previous-file navigation (prev_req producer hook)"
```

---

### Task 7: GATE B — controls on hardware (needs the user)

- [ ] **Step 1: Flash the USB flavor, attach RTT, insert the drive**

`powershell -File tools/build.ps1`, `powershell -File tools/flash.ps1`,
`powershell -File tools/rtt.ps1`. Ask the user to insert the playlist drive.

- [ ] **Step 2: Ask the user to exercise every control**

Ask the user to verify, while watching/listening and reporting RTT lines:
1. OK pauses (video freezes, sound cuts immediately, "PAUSED" in the bar);
   OK again resumes in sync. Pause >30 s, resume: still in sync,
   `underruns=0` in the telemetry.
2. Vol−/Vol+ step audibly; OSD bar matches; holding Vol− ramps smoothly.
3. Star mutes (OSD "MUTE"); unpausing does not unmute; Star restores.
4. Right skips to the next file (gapless-ish restart on the next entry);
   Left goes back one; both wrap at the playlist ends.
5. Power blanks the screen and silences audio; any key wakes, resumes in sync.
6. Power on the wait screen (no drive) toggles the backlight.
7. Yank the drive while paused: clean abort to the wait screen, no squeal;
   re-insert restarts the playlist.

- [ ] **Step 3: Evaluate + record**

PASS = all seven behave, `underruns=0` throughout, fps telemetry normal.
Append findings to `docs/superpowers/findings/2026-06-12-stage5-gate-b.md`,
commit as in Gate A.

---

### Task 8: Packer seek index (format + tools, TDD)

**Files:**
- Modify: `tools/adpcm.py` (add `scan_states`)
- Modify: `tools/fwmv_format.py` (index pack/parse helpers)
- Modify: `tools/pack_fwmv.py` (emit the index, budget-aware)
- Modify: `src/video/fwmv.h` (C-side index definitions)
- Test: `tests/test_fwmv_index.py`

- [ ] **Step 1: Write the failing tests**

Create `tests/test_fwmv_index.py`:

```python
# tests/test_fwmv_index.py — FWMV v2 seek index: packer emission + layout.
import pathlib, re, struct
from tools import fwmv_format as F
from tools import pack_fwmv, adpcm


def _mk(tmp_path, n_frames=45, fps=15, name="i.fwmv"):
    frames = [bytes([i & 0xFF]) * (20 + i % 7) for i in range(n_frames)]
    pcm = [(i * 31) % 4096 - 2048 for i in range(n_frames * 16000 // fps)]
    out = tmp_path / name
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=fps, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    blob = out.read_bytes()
    return blob, F.parse_header(blob)


def test_index_present_and_parses(tmp_path):
    blob, hdr = _mk(tmp_path)
    assert hdr["index_offset"] != 0
    idx = F.parse_index(blob, hdr["index_offset"])
    assert [e["frame_no"] for e in idx] == [0, 15, 30]   # 3 s @ 15 fps


def test_index_offsets_land_on_video_records(tmp_path):
    blob, hdr = _mk(tmp_path)
    for e in F.parse_index(blob, hdr["index_offset"]):
        rtype, _res, _size = struct.unpack_from("<HHI", blob, e["file_offset"])
        assert rtype == F.REC_VIDEO


def test_index_audio_bytes_and_state_match_stream(tmp_path):
    blob, hdr = _mk(tmp_path)
    idx = F.parse_index(blob, hdr["index_offset"])
    for e in idx:
        off = hdr["data_offset"]
        abytes = 0
        while off < e["file_offset"]:
            rtype, _res, size = struct.unpack_from("<HHI", blob, off)
            if rtype == F.REC_AUDIO:
                abytes += size
            off += F.RECORD_HDR_SIZE + size + F.record_padding(size)
        assert off == e["file_offset"]            # entry IS a record boundary
        assert abytes == e["audio_bytes_before"]
    audio = b"".join(p for t, p in F.iter_records(blob, hdr["data_offset"])
                     if t == F.REC_AUDIO)
    states = adpcm.scan_states(audio, [e["audio_bytes_before"] for e in idx])
    for e, (pred, step) in zip(idx, states):
        assert e["adpcm_predictor"] == pred
        assert e["adpcm_step_index"] == step


def test_index_entry_zero_audio_is_the_lead(tmp_path):
    blob, hdr = _mk(tmp_path)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert idx[0]["audio_bytes_before"] > 0       # the 1 s lead precedes V_0


def test_no_audio_file_still_indexed(tmp_path):
    frames = [b"xy" * 10] * 30
    out = tmp_path / "na.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert [e["frame_no"] for e in idx] == [0, 15]
    assert all(e["audio_bytes_before"] == 0 for e in idx)


def test_long_file_coarsens_to_max_entries(tmp_path):
    frames = [b"z" * 5] * (15 * 1300)             # 1300 s at 15 fps
    out = tmp_path / "long.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert 0 < len(idx) <= F.INDEX_MAX_ENTRIES
    assert idx[1]["frame_no"] - idx[0]["frame_no"] >= 30   # >= 2 s spacing


def test_budget_still_respected_with_index(tmp_path):
    frames = [b"f" * 1000] * 100
    pcm = [0] * (100 * 16000 // 15 + 100)
    out = tmp_path / "d.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000,
                   max_bytes=40000)
    assert out.stat().st_size <= 40000


def test_scan_states_matches_naive_decode():
    pcm = [(i * 17) % 3000 - 1500 for i in range(8000)]
    blob = adpcm.encode(pcm)
    offs = [0, 1, 100, 4000, len(blob)]
    states = adpcm.scan_states(blob, offs)
    for off, (pred, step) in zip(offs, states):
        p, s = 0, 0
        for b in blob[:off]:
            p, s = adpcm._step(p, s, b & 0x0F)
            p, s = adpcm._step(p, s, b >> 4)
        assert (pred, step) == (p, s)


def test_c_header_matches_index_layout():
    c = (pathlib.Path(__file__).parent.parent / "src" / "video" / "fwmv.h").read_text()
    assert "fwmv_index_entry_t" in c
    assert "FWMV_INDEX_MAGIC" in c
    assert re.search(r'FWMV_INDEX_MAX\s+600', c)
    for field in ["frame_no", "file_offset", "audio_bytes_before",
                  "adpcm_predictor", "adpcm_step_index"]:
        assert field in c, f"fwmv.h missing {field}"
```

- [ ] **Step 2: Run to verify failure**

Run: `python -m pytest tests/test_fwmv_index.py -q`
Expected: FAIL (`parse_index`/`scan_states`/`INDEX_MAX_ENTRIES` missing).

- [ ] **Step 3: Implement `adpcm.scan_states`**

Append to `tools/adpcm.py`:

```python
def scan_states(blob, byte_offsets):
    """Decoder state (predictor, step_index) after each prefix length in
    byte_offsets (sorted ascending). Single pass over the nibble stream."""
    states = []
    predictor, step_index = 0, 0
    want = list(byte_offsets)
    wi = 0
    for pos in range(len(blob) + 1):
        while wi < len(want) and want[wi] == pos:
            states.append((predictor, step_index))
            wi += 1
        if pos == len(blob):
            break
        b = blob[pos]
        predictor, step_index = _step(predictor, step_index, b & 0x0F)
        predictor, step_index = _step(predictor, step_index, b >> 4)
    while wi < len(want):                      # offsets past the end clamp
        states.append((predictor, step_index))
        wi += 1
    return states
```

- [ ] **Step 4: Implement the format helpers**

Append to `tools/fwmv_format.py`:

```python
# ---- FWMV v2 seek index (appended after REC_END; header.index_offset) ----
# Layout: b"FWIX" + u32 count + count * 16-byte entries. An entry pins a
# video-record boundary: frame_no of the next VIDEO record, its absolute file
# offset, the ADPCM bytes delivered in records before that offset, and the
# reference decoder state after those bytes (so playback can enter the
# headerless stateful ADPCM stream mid-file with zero glitch).
INDEX_MAGIC = b"FWIX"
INDEX_ENTRY_STRUCT = "<IIIhBB"     # frame_no, file_offset, audio_bytes_before,
                                   # adpcm_predictor, adpcm_step_index, pad
INDEX_ENTRY_SIZE = struct.calcsize(INDEX_ENTRY_STRUCT)   # = 16
INDEX_MAX_ENTRIES = 600


def index_size(n_entries):
    return 8 + n_entries * INDEX_ENTRY_SIZE


def pack_index(entries):
    out = INDEX_MAGIC + struct.pack("<I", len(entries))
    for e in entries:
        out += struct.pack(INDEX_ENTRY_STRUCT, e["frame_no"], e["file_offset"],
                           e["audio_bytes_before"], e["adpcm_predictor"],
                           e["adpcm_step_index"], 0)
    return out


def parse_index(blob, offset):
    if blob[offset:offset + 4] != INDEX_MAGIC:
        return []
    (count,) = struct.unpack_from("<I", blob, offset + 4)
    entries = []
    for i in range(count):
        f, o, a, p, s, _pad = struct.unpack_from(
            INDEX_ENTRY_STRUCT, blob, offset + 8 + i * INDEX_ENTRY_SIZE)
        entries.append(dict(frame_no=f, file_offset=o, audio_bytes_before=a,
                            adpcm_predictor=p, adpcm_step_index=s))
    return entries
```

- [ ] **Step 5: Emit the index from the packer**

In `tools/pack_fwmv.py`:

Add a helper after `_lead_frames`:

```python
def _index_entry_frames(n_frames, fps_num, fps_den):
    """Frame numbers that get index entries: the first frame of every
    interval_s-second tick, where interval_s grows so the table never
    exceeds INDEX_MAX_ENTRIES."""
    dur_s = n_frames * fps_den // fps_num
    interval_s = max(1, -(-dur_s // F.INDEX_MAX_ENTRIES)) if dur_s else 1
    out = []
    k = 0
    while True:
        fk = -(-k * fps_num // fps_den)        # ceil: first frame at second k
        if fk >= n_frames:
            break
        out.append(fk)
        k += interval_s
    return out
```

In `_v2_size`, account for the index (so `max_bytes` budgets stay exact) —
add before `return total`:

```python
    total += F.index_size(len(_index_entry_frames(len(frames), fps_num, fps_den)))
```

In `pack()`, replace the stream-building block (the `stream = bytearray()`
section through `stream += F.pack_record(F.REC_END)`) with:

```python
    entry_frames = _index_entry_frames(n, fps_num, fps_den)
    entries = []
    audio_bytes_emitted = 0
    ei = 0
    stream = bytearray()
    for i in range(lead):
        stream += F.pack_record(F.REC_AUDIO, chunks[i])
        audio_bytes_emitted += len(chunks[i])
    for i, fr in enumerate(frames):
        if ei < len(entry_frames) and i == entry_frames[ei]:
            entries.append(dict(frame_no=i,
                                file_offset=F.HEADER_SIZE + len(stream),
                                audio_bytes_before=audio_bytes_emitted,
                                adpcm_predictor=0, adpcm_step_index=0))
            ei += 1
        stream += F.pack_record(F.REC_VIDEO, fr)
        j = i + lead
        if has_audio and j < n:
            stream += F.pack_record(F.REC_AUDIO, chunks[j])
            audio_bytes_emitted += len(chunks[j])
    stream += F.pack_record(F.REC_END)
    index_offset = F.HEADER_SIZE + len(stream)
    if has_audio and entries:
        states = adpcm.scan_states(
            audio_blob, [e["audio_bytes_before"] for e in entries])
        for e, (p, s) in zip(entries, states):
            e["adpcm_predictor"] = p
            e["adpcm_step_index"] = s
    stream += F.pack_index(entries)
```

and change the header call to `index_offset=index_offset`.

- [ ] **Step 6: Add the C-side definitions**

In `src/video/fwmv.h`, after the `FWMV_REC_*` defines add:

```c
// v2 seek index (appended after the END record; header index_offset points at
// it): "FWIX" + u32 count + count 16-byte entries. An entry pins a VIDEO
// record boundary with the audio-stream position and ADPCM decoder state at
// that boundary (the headerless ADPCM stream is stateful from file start).
#define FWMV_INDEX_MAGIC  "FWIX"
#define FWMV_INDEX_MAX    600
```

and inside the `#pragma pack(push, 1)` block, after `fwmv_record_hdr_t`:

```c
typedef struct {
    uint32_t frame_no;            // first VIDEO record at/after this offset
    uint32_t file_offset;         // absolute byte offset of that record header
    uint32_t audio_bytes_before;  // ADPCM bytes in records before this offset
    int16_t  adpcm_predictor;     // decoder state after those bytes
    uint8_t  adpcm_step_index;
    uint8_t  pad;
} fwmv_index_entry_t;
```

and after the existing `_Static_assert`s:

```c
_Static_assert(sizeof(fwmv_index_entry_t) == 16, "FWMV index entry must be 16 bytes");
```

- [ ] **Step 7: Run the tests**

Run: `python -m pytest tests -q`
Expected: all pass (existing 19 + 8 NEC + 9 index = 36). The pre-existing
budget test `test_pack_v2_budget_trims_whole_frames` must still pass with the
index counted in `_v2_size`.

- [ ] **Step 8: Build firmware (header-only C change)**

Run: `powershell -File tools/build.ps1`
Expected: success.

- [ ] **Step 9: Commit**

```powershell
git add tools/adpcm.py tools/fwmv_format.py tools/pack_fwmv.py src/video/fwmv.h tests/test_fwmv_index.py
git commit -m "feat: FWMV v2 seek index - packer emission, ADPCM state snapshots"
```

---

### Task 9: Producer seek support (USB source)

The producer loads the index at file open into a shared buffer, keeps the
file open through the EOF wait, and services reposition requests via a
seek_req/seek_ack handshake (the player parks while waiting, so the ring is
safe to reset).

**Files:**
- Modify: `src/stream/source.h` (handshake fields + shared index)
- Modify: `src/stream/source.c` (define `g_seek_index`)
- Modify: `src/stream/source_usb.c` (index load + handshake + restructure)

- [ ] **Step 1: Extend source.h**

Add `#include "video/fwmv.h"` to source.h's includes. Inside `source_ctrl_t`
after `prev_req`:

```c
    volatile uint32_t seek_req;      // consumer-owned: reposition counter
    volatile uint32_t seek_ack;      // producer-owned: == seek_req when done
    volatile uint32_t seek_offset;   // consumer: absolute target file offset
```

After the `source_ctrl_t` block:

```c
// Seek index for the file in flight, producer-filled BEFORE the file's first
// byte enters the ring (same single-file-in-flight visibility argument as
// start_target). count == 0 means no index: seek is disabled for this file.
typedef struct {
    volatile uint32_t count;
    fwmv_index_entry_t e[FWMV_INDEX_MAX];
} seek_index_t;

extern seek_index_t g_seek_index;
```

Document the handshake in the header comment block (append to the protocol
comment at the top):

```c
// Seek (Stage 5): the consumer writes seek_offset, bumps seek_req, and PARKS
// spinning on seek_ack. The producer notices between chunks, resets the ring
// (consumer parked = both sides off it), f_lseeks, clears eof_pushed, and
// acks. A session abort (req_gen) trumps a pending seek; the producer
// re-syncs its seek_seen counter at every file open.
```

- [ ] **Step 2: Define the index in source.c**

In `src/stream/source.c` add:

```c
seek_index_t g_seek_index;
```

- [ ] **Step 3: Load the index at file open (source_usb.c)**

In `stream_file()`, after the `g_source.start_target = ...` line and before
`g_source.eof_pushed = 0;`, insert:

```c
    // Load the seek index (if the file has one) before any byte enters the
    // ring — same visibility rule as start_target.
    g_seek_index.count = 0;
    const fwmv_header_t *h = (const fwmv_header_t *)buf;
    uint32_t idx_off = (fwmv_header_check(h) == 0) ? h->index_offset : 0;
    if (idx_off && idx_off < f_size(&f)) {
        uint8_t ih[8];
        UINT igot = 0;
        if (f_lseek(&f, idx_off) == FR_OK &&
            f_read(&f, ih, 8, &igot) == FR_OK && igot == 8 &&
            memcmp(ih, FWMV_INDEX_MAGIC, 4) == 0) {
            uint32_t count;
            memcpy(&count, ih + 4, 4);
            if (count > 0 && count <= FWMV_INDEX_MAX) {
                UINT want = count * sizeof(fwmv_index_entry_t);
                if (f_read(&f, (void *)g_seek_index.e, want, &igot) == FR_OK &&
                    igot == want) {
                    __dmb();
                    g_seek_index.count = count;
                    DIAG("c1: seek index: %u entries\n", (unsigned)count);
                }
            }
        }
        // rewind and refill the first chunk for streaming
        if (f_lseek(&f, 0) != FR_OK ||
            f_read(&f, buf, sizeof buf, &got) != FR_OK || got < FWMV_HEADER_SIZE) {
            DIAG("c1: index rewind failed: %s\n", path);
            f_close(&f);
            return true;
        }
    }
```

- [ ] **Step 4: Seek handshake + keep the file open through the EOF wait**

Add a module-static and helper above `stream_file()`:

```c
static uint32_t seek_seen;        // last g_source.seek_req we acknowledged

// Service a pending reposition. The player parks on seek_ack, so the ring is
// ours to reset. Returns true if we repositioned (caller restarts its read).
static bool handle_seek(FIL *f) {
    if (g_source.seek_req == seek_seen) return false;
    seek_seen = g_source.seek_req;
    sring_reset();
    f_lseek(f, g_source.seek_offset);
    g_source.eof_pushed = 0;          // mid-file again: refills will arrive
    __dmb();
    g_source.seek_ack = seek_seen;
    DIAG("c1: seek -> offset %u\n", (unsigned)g_source.seek_offset);
    return true;
}
```

In `source_run()` next to the other `*_seen` inits add
`seek_seen = g_source.seek_req;`.

At the TOP of `stream_file()` (first line) re-sync so a stale request from an
aborted session can't fire into a new file:

```c
    seek_seen = g_source.seek_req;
    g_source.seek_ack = seek_seen;
```

Restructure the delivery section of `stream_file()` (from `uint32_t done_seen
= ...` to the end) as:

```c
    uint32_t done_seen = g_source.files_done;
    for (;;) {
        // --- deliver until EOF ---
        for (;;) {
            uint32_t off = 0;
            while (off < got) {
                if (!usb_msc_ready()) { f_close(&f); return false; }
                if (g_source.skip_req != skip_seen ||
                    g_source.prev_req != prev_seen) { f_close(&f); return true; }
                if (handle_seek(&f)) { got = 0; break; }   // abandon this buf
                uint32_t w = sring_write(buf + off, got - off);
                off += w;
                if (!w) usb_msc_task();         // ring full: keep USB serviced
            }
            usb_msc_task();
            if (f_read(&f, buf, sizeof buf, &got) != FR_OK) {
                DIAG("c1: read error: %s\n", path);
                f_close(&f);
                return false;
            }
            if (!got) break;                    // EOF
        }
        g_source.eof_pushed = 1;
        // --- wait for the consumer (or a nav/seek/unplug) ---
        bool reseek = false;
        while ((int32_t)(g_source.files_done - done_seen) <= 0) {
            if (!usb_msc_ready()) { f_close(&f); return false; }
            if (g_source.skip_req != skip_seen ||
                g_source.prev_req != prev_seen) { f_close(&f); return true; }
            if (handle_seek(&f)) { reseek = true; break; }  // back into the file
            usb_msc_task();
        }
        if (!reseek) break;                     // consumer finished normally
        // a seek re-entered the file: prime the next chunk and deliver again
        if (f_read(&f, buf, sizeof buf, &got) != FR_OK || !got) {
            DIAG("c1: post-seek read error: %s\n", path);
            f_close(&f);
            return false;
        }
    }
    f_close(&f);
    return true;
```

Note the `eof_pushed=1` placement: it must come BEFORE the wait loop, exactly
as today. `handle_seek` inside the delivery loop resets it to 0.

- [ ] **Step 5: Build both flavors**

Run: `powershell -File tools/build.ps1` and
`powershell -File tools/build.ps1 -SourceFlash`
Expected: both succeed (`source_flash.c` ignores the new fields;
`g_seek_index.count` stays 0 there, so the player's seek shows NO INDEX).

- [ ] **Step 6: Commit**

```powershell
git add src/stream/source.h src/stream/source.c src/stream/source_usb.c
git commit -m "feat: producer seek - index load at open, seek_req/ack reposition handshake"
```

---

### Task 10: Player seek + seeded audio segments

**Files:**
- Modify: `src/audio/audio.h`, `src/audio/audio.c` (seeded start)
- Modify: `src/player/player.c` (do_seek, skip window, segment pacing)

- [ ] **Step 1: Seeded audio segment start**

In `src/audio/audio.h` after `audio_stream_start()`:

```c
// audio_stream_start() variant for mid-file entry: seeds the ADPCM decoder
// with the index-snapshot state instead of resetting it (the FWMV v2 audio
// stream is headerless and stateful from file start).
void audio_stream_start_seeded(int16_t predictor, uint8_t step_index);
```

In `src/audio/audio.c` after `audio_stream_start()`:

```c
void audio_stream_start_seeded(int16_t predictor, uint8_t step_index) {
    audio_stream_start();
    astream_dec.predictor = predictor;
    astream_dec.step_index = step_index;
}
```

- [ ] **Step 2: Seek state + do_seek in player.c**

Add next to the other control state statics:

```c
// ---- seek state (per file; reset at file start) ----
static uint32_t skip_until;        // discard decoded video below this frame
static uint64_t seg_base_samples;  // media samples at engine segment sample 0
```

Add after `poll_controls`:

```c
// ±10 s seek. Picks the index entry whose audio coverage starts at/before the
// target second T (the packer's 1 s interleave lead means entry k's audio
// begins at ~k+1 s — the spec's "T-1 rule"), asks the producer to reposition,
// re-arms the audio segment with the entry's ADPCM snapshot, and sets the
// video skip window so display resumes exactly at frame(T) in A/V sync.
// Returns false when the session died while waiting for the ack.
static bool do_seek(const fwmv_header_t *hdr, bool has_audio, int dir_s,
                    uint32_t *vframe) {
    if (*vframe < skip_until) return true;        // seek in flight: drop press
    uint32_t cur_s = (uint32_t)((uint64_t)*vframe * hdr->fps_den / hdr->fps_num);
    int32_t T = (int32_t)cur_s + dir_s;
    uint32_t dur_s = (uint32_t)((uint64_t)hdr->frame_count * hdr->fps_den
                                / hdr->fps_num);
    if (T > (int32_t)dur_s) T = (int32_t)dur_s;
    if (T < 0) T = 0;
    if (T > 0 && g_seek_index.count == 0) {       // old file: no index table
        osd_show("NO INDEX", 2000);
        return true;
    }

    uint32_t offset;
    const fwmv_index_entry_t *e = NULL;
    if (T == 0) {
        offset = hdr->data_offset;                // restart: plain file start
    } else {
        // Last entry whose coverage starts at/before T: by audio sample
        // position when the file has audio (the T-1 lead rule falls out of
        // audio_bytes_before), by video frame time otherwise.
        e = &g_seek_index.e[0];
        for (uint32_t j = 1; j < g_seek_index.count; j++) {
            const fwmv_index_entry_t *c = &g_seek_index.e[j];
            bool at_or_before_t = has_audio
                ? (uint64_t)c->audio_bytes_before * 2 <=
                      (uint64_t)T * hdr->audio_rate
                : (uint64_t)c->frame_no * hdr->fps_den <=
                      (uint64_t)T * hdr->fps_num;
            if (!at_or_before_t) break;
            e = c;
        }
        offset = e->file_offset;
    }

    audio_stop();                                  // abandoning the segment
    g_source.seek_offset = offset;
    __dmb();
    g_source.seek_req++;
    uint32_t want = g_source.seek_req;
    while (g_source.seek_ack != want) {
        if (g_source.req_gen != acked_gen) return false;   // yank mid-seek
        tight_loop_contents();
    }

    uint32_t f_t = (uint32_t)(((uint64_t)T * hdr->fps_num + hdr->fps_den - 1)
                              / hdr->fps_den);
    if (T == 0) {
        *vframe = 0;
        skip_until = 0;
        seg_base_samples = 0;
        if (has_audio) audio_stream_start();
    } else {
        *vframe = e->frame_no;
        skip_until = f_t;
        seg_base_samples = (uint64_t)e->audio_bytes_before * 2;
        if (has_audio)
            audio_stream_start_seeded(e->adpcm_predictor, e->adpcm_step_index);
    }
    char m[8];
    snprintf(m, sizeof m, "%+ds", dir_s);
    osd_show(m, 2000);
    DIAG("player: seek %+ds -> T=%d frame=%u skip_until=%u\n",
         dir_s, (int)T, (unsigned)*vframe, (unsigned)skip_until);
    return true;
}
```

- [ ] **Step 3: Hook into play_file**

In `play_file()` initialization (next to `uint32_t vframe = 0, ...`):

```c
    skip_until = 0;
    seg_base_samples = 0;
```

Complete the control dispatch from Task 5:

```c
        if (ctl == CTL_SEEK_FWD || ctl == CTL_SEEK_BACK) {
            if (!do_seek(&hdr, has_audio, ctl == CTL_SEEK_FWD ? 10 : -10,
                         &vframe)) { audio_stop(); return PLAY_ABORT; }
            next = get_absolute_time();           // re-base no-audio pacing
        }
```

In the VIDEO record branch, right after the
`if (!read_exact(frame_buf, rh.size) || !skip_bytes(pad)) {...}` block and
BEFORE the `audio_stream_go` trigger, add the skip window:

```c
        if (vframe < skip_until) {     // seek catch-up: discard, don't decode
            vframe++;
            continue;
        }
```

Make the pacing target segment-relative — replace the existing target
computation in the `if (has_audio)` pacing block at the bottom of the loop:

```c
            int64_t target = (int64_t)((uint64_t)vframe * hdr.audio_rate
                                       * hdr.fps_den / hdr.fps_num)
                             - (int64_t)seg_base_samples;
            while (target > 0 && (int64_t)audio_samples_played() < target) {
                if (g_source.req_gen != acked_gen) { audio_stop(); return PLAY_ABORT; }
                tight_loop_contents();
            }
```

(For a never-seeked file `seg_base_samples` is 0 and this is bit-identical to
the old formula.)

- [ ] **Step 4: Build both flavors**

Run: `powershell -File tools/build.ps1` and
`powershell -File tools/build.ps1 -SourceFlash`
Expected: both succeed.

- [ ] **Step 5: Run the full host suite**

Run: `python -m pytest tests -q`
Expected: 36 passed.

- [ ] **Step 6: Commit**

```powershell
git add src/audio/audio.h src/audio/audio.c src/player/player.c
git commit -m "feat: player seek - index-entry jumps, video skip window, segment-relative A/V clock"
```

---

### Task 11: GATE C — seek on hardware (needs the user)

- [ ] **Step 1: Repack the movies with the index**

The drive's `.fwmv` files predate the index. Re-run the conversion pipeline
(`tools/convert.ps1`; movie output lives at `C:\buildfiles\movie` — see that
script for its inputs). Then ask the user to copy the fresh `.fwmv` files to
the thumb drive, KEEPING ONE OLD un-indexed file on the drive for the
degradation check.

- [ ] **Step 2: Flash, RTT, drive in**

Build/flash/RTT as in Gate B.

- [ ] **Step 3: Ask the user to exercise seek**

1. Mid-file FastFwd: video jumps ~10 s forward, audio in sync from the first
   frame; RTT shows `player: seek +10s ...` and telemetry stays clean
   (`underruns=0`, fps locked after the post-seek rebuffer).
2. Rewind: ~10 s back, in sync.
3. Rewind near the start (< 10 s in): restarts the file from 0.
4. FastFwd near the end: lands at/near the end, rolls to the next file.
5. Seek-spam: 5 fast FastFwd presses — no crash; extra presses during an
   in-flight seek are dropped (one jump per serviced press).
6. Seek during the eof tail (last ~5 s of a file): works (the producer
   re-enters the closed-out file via the handshake).
7. The OLD un-indexed file: FastFwd shows `NO INDEX` in the bar, playback
   unaffected.
8. Yank mid-seek (press FastFwd, yank immediately): clean abort to the wait
   screen; re-insert recovers.

- [ ] **Step 4: Evaluate + record**

PASS = all eight. Watch RTT for the post-seek rebuffer time (expect ~1–1.5 s:
ring refill to the 1 MB resume watermark + ≤1 s video skip at 1.1 MiB/s). If
it annoys, a smaller post-seek `resume_target` is the known knob — note it,
don't tune it in this task. Append findings to
`docs/superpowers/findings/2026-06-12-stage5-gate-c.md`, commit.

---

### Task 12: GATE D — soak + wrap-up

- [ ] **Step 1: Soak (needs the user)**

Full playlist loop with sustained remote abuse: pause/resume across file
boundaries, volume ramps, mute toggles, next/prev wraps, seeks both ways,
power off/on, plus a yank/replug while paused and another immediately after a
seek. 10+ minutes. PASS = no wedge, no squeal, `underruns=0` except across
deliberate aborts, playlist keeps looping.

- [ ] **Step 2: Final verification**

- `python -m pytest tests -q` → 36 passed.
- `powershell -File tools/build.ps1` and `-SourceFlash` → both green.
- `git status` → clean tree, all commits on `stage5-ir-remote`.

- [ ] **Step 3: Findings + memory**

Write `docs/superpowers/findings/2026-06-12-stage5-gates-cd-final.md`
(structure like the Stage 4 final findings: measured behavior, surprises,
ship state). Update the project memory files
(`freewili-movieplayer-status.md`: Stage 5 complete, controls list, seek
design facts; `freewili-dev-workflow.md` only if new technique emerged).
Commit docs.

- [ ] **Step 4: Finish the branch**

Use the superpowers:finishing-a-development-branch skill (merge to main is
the expected outcome, matching Stages 1–4).

---

## Execution notes for the orchestrator

- Hardware gates (Tasks 3, 7, 11, 12) cannot be delegated to subagents
  blindly: they need the user's hands (remote, drive, eyes/ears). Run the
  build/flash/RTT setup steps, then ask the user, then evaluate.
- If Gate A shows different codes, ONLY `ir_roku.h` changes; do not let a
  subagent "fix" the decoder to match unverified expectations.
- The st7796 NOP guards and the audio DMA paths must not be touched by any
  task; if a subagent proposes edits there, reject and re-scope.
- `src/main.c.tmp.*` / `*.tmp.*` files in the tree are editor debris from a
  prior session — ignore them; never commit them.
