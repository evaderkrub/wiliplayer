# HSTX DVI Output Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a second video output — DVI over the RP2350 HSTX peripheral — switchable against the onboard 480×320 LCD via the remote's STAR button (Both / LCD / DVI, default Both).

**Architecture:** Approach A "unified framebuffer, dual sink": a single 640×480 native-endian RGB565 framebuffer in PSRAM. The MJPEG decoder writes the centered video region into it; HSTX scans the whole framebuffer out to DVI autonomously; the LCD blits the centered 480×320 region on demand (DMA `bswap16`, since the panel is big-endian). A player-owned output-mode coordinator decides which sinks are live and gates the backlight. Audio stays on the speaker.

**Tech Stack:** C, Raspberry Pi Pico SDK 2.2.0 (RP2350B), `hardware_dma` + `hardware_hstx` register structs, TJpgDec, PSRAM. Host unit tests via gcc + pytest. Hardware verification via OpenOCD/RTT + the bench IR-sender FreeWili + a DVI monitor.

**Spec:** `docs/superpowers/specs/2026-06-14-hstx-dvi-output-design.md`

**Branch:** `stage6-hstx-dvi` (already created).

> 🔑 **STATUS 2026-06-14: Phase 0 spike DONE and the architecture is REVISED.** The
> validated design is NOT the PSRAM unified framebuffer described in "Architecture"
> above — see **"Phase 0 findings — REVISED ARCHITECTURE"** in the spec. Summary:
> framebuffer in **SRAM** (≤480×320 video), **HSTX-generated borders** (`TMDS_REPEAT`),
> zero-IRQ baked-command DMA, **_P-pin-non-inverted polarity**, dvhstx RGB565
> `expand_tmds`, native-LE pixels, target **640×480p60** via `clk_hstx=clk_sys/2`
> (clk_sys 252 MHz). Phases 1–4 below keep their intent but Phase 1/2 task internals
> change accordingly (SRAM framebuffer module; rewrite `hstx_dvi.c` on the proven
> zero-IRQ design; resolve clk_hstx sourcing). Phase 0 tasks are checked off.
> Host-TDD tasks 1.1 (geometry), 3.1 (STAR map), 3.2 (mode cycle) are DONE.

---

## Reference facts (don't re-derive)

- **DVI pins (HSTX):** CLK 12/13, D0 14/15, D1 16/17, D2 18/19 (N/P). HSTX TMDS-lane base = GPIO 12. Source: `experiments/fw2ref/FW2Display_pin_definitions.h`.
- **Framebuffer:** `uint16_t fb[640*480]` native-endian RGB565 in PSRAM. Video centered: `fb_x0=(640-w)/2`, `fb_y0=(480-h)/2`.
- **Endianness:** FB native-endian (for HSTX). LCD blit byte-swaps via RP2350 DMA `bswap16`. Decode therefore writes `v` (not `(v<<8)|(v>>8)`).
- **Clock:** keep `clk_sys=264 MHz`; drive `clk_hstx` separately for the DVI pixel clock (25.175 MHz pixel × 10 TMDS bits). Fallback: `clk_sys=252 MHz`.
- **Build:** `powershell -File tools/build.ps1` → `C:/buildfiles/movieplayer/movieplayer.elf`. Flash: `powershell -File tools/flash.ps1`. RTT: `powershell -File tools/rtt.ps1 -Seconds N`.
- **Host tests:** compile a `tests/host/*.c` harness with gcc (`-I src`), drive via pytest in `tests/test_*.py`. Run all: `python -m pytest tests/ -q`.
- **Hardware-test protocol (from memory):** beep + wait-for-OK before each interactive RTT/monitor capture; the bench FreeWili-1 sends Roku IR via Python `send_ir` (big-endian) to drive the remote autonomously.

---

## File Structure

- **Create `src/display/hstx_dvi.h`** — public API: `hstx_dvi_init(const uint16_t *fb)`, `hstx_dvi_enable(bool on)`.
- **Create `src/display/hstx_dvi.c`** — HSTX peripheral + scanout DMA + `clk_hstx` setup. Ported from the pico-examples HSTX DVI encoder, base pin 12, RGB565. (Born in the Phase 0 spike, promoted in Phase 2.)
- **Create `src/video/framebuffer.h`** — `fb_init(void)` (alloc in PSRAM), `fb_ptr()`, `fb_set_geometry(int w,int h)` (compute origin, paint border), `fb_origin(int *x0,int *y0)`, plus pure helper `fb_origin_for(int w,int h,int *x0,int *y0)`.
- **Create `src/video/framebuffer.c`** — the 640×480 PSRAM buffer + border paint.
- **Modify `src/video/decode_mjpeg.c`** — `decode_mjpeg_stream` writes into the framebuffer (native-endian); drop strip buffers.
- **Modify `src/video/decoder.h`** — update `decode_mjpeg_stream` signature/comment.
- **Modify `src/display/st7796.{c,h}`** — add `st7796_blit_region`.
- **Modify `src/input/ir_roku.h`** — add `IR_CMD_OUTPUT`, map `IR_ROKU_STAR`.
- **Modify `src/player/player.c`** — output-mode state, `apply_out_mode()`, STAR handling, per-frame sink drive.
- **Modify `CMakeLists.txt`** — add new sources, `hardware_hstx`, `MOVIE_HSTX_SPIKE` option.
- **Create `tests/host/fb_geom_harness.c` + `tests/test_fb_geom.py`** — letterbox geometry.
- **Create `tests/host/outmode_harness.c` + `tests/test_outmode.py`** — mode cycle.
- **Extend `tests/test_ir_roku.py`** — STAR → `IR_CMD_OUTPUT`.

---

# Phase 0 — Standalone HSTX spike (de-risk PSRAM scanout + clock)

Goal: prove a clean 640×480p60 DVI signal scanned out of PSRAM on this board, before touching the player.

### Task 0.1: Vendor the HSTX DVI encoder + add the spike build

**Files:**
- Create: `src/display/hstx_dvi.h`, `src/display/hstx_dvi.c`
- Create: `src/spike_hstx_main.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Vendor the encoder source.** Copy the HSTX DVI encoder from pico-examples `hstx/dvi_out_hstx_encoder/dvi_out_hstx_encoder.c` (SDK 2.2.0 companion examples) into `src/display/hstx_dvi.c`. Keep its TMDS LUT, HSTX command lists, and the `dma_irq` scanline handler. Make these edits to fit this board:
  - Set the HSTX output to **base GPIO 12** for the four TMDS lanes (CLK 12/13, D0 14/15, D1 16/17, D2 18/19): in the `hstx_ctrl_hw->bit[i]` / `gpio_set_function(12+i, GPIO_FUNC_HSTX)` loop, iterate GPIO 12..19.
  - Confirm the example's mode table is **640×480p60** (`MODE_H_*`/`MODE_V_*` = 640 active / 480 active, standard VESA front/back porch + sync).
  - Confirm pixel format is **RGB565** (the example's `--% ` 16bpp variant; the expander shift config emits 5/6/5). Framebuffer read is a `uint16_t*`.

- [ ] **Step 2: Write the public header.**

```c
// src/display/hstx_dvi.h — DVI 640x480p60 over RP2350 HSTX (GPIO 12-19).
#ifndef HSTX_DVI_H
#define HSTX_DVI_H
#include <stdint.h>
#include <stdbool.h>

#define HSTX_DVI_W 640
#define HSTX_DVI_H 480

// Configure clk_hstx + HSTX + GPIO 12-19, point the scanout at a 640x480
// native-endian RGB565 framebuffer, and start continuous scanout. The buffer
// must stay valid for the lifetime of the program.
void hstx_dvi_init(const uint16_t *fb);

// Gate the TMDS output without tearing down the DMA chain. on=false drives
// blanking (screen sees no signal); on=true resumes. Instant, glitch-free.
void hstx_dvi_enable(bool on);

#endif
```

- [ ] **Step 3: Clock setup — use the example's approach for the spike.** The spike runs neither decode nor audio, so it does **not** need the independent-`clk_hstx` trick yet. Follow the pico-examples encoder's own clock setup verbatim: it sets `clk_sys` to the DVI bit-clock rate (e.g. `set_sys_clock_khz(...)` to the mode's bit clock) and runs HSTX off `clk_sys`. This is the known-good path and isolates the PSRAM-scanout/pinout/endianness questions from the clocking question.

  **Defer the independent `clk_hstx` work to Phase 2 integration** (where decode/audio need 264 MHz). At that point `hstx_dvi_init` will instead configure `clk_hstx` separately:
  ```c
  // Phase 2 only — keep clk_sys=264 for decode/audio, clock HSTX independently:
  // clock_configure(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS, ...);
  // Fallback if a clean divide isn't reachable: clk_sys=252 MHz (spec).
  ```
  Record in a comment which clock the spike used and at what rate the picture locked.

- [ ] **Step 4: Implement `hstx_dvi_enable`.** Track an internal `bool g_on`. When toggling off, mask the TMDS data so the encoder emits blanking (e.g. point the active-line DMA at a static black line, or clear the HSTX `CSR` enable for the data lanes while leaving CLK running). When on, restore the framebuffer scanout. Keep the scanout DMA/IRQ chain alive in both states.

- [ ] **Step 5: Write the spike main.**

```c
// src/spike_hstx_main.c — Phase 0: prove 640x480 DVI from a PSRAM framebuffer.
#include "pico/stdlib.h"
#include "platform/board.h"
#include "platform/psram.h"
#include "platform/diag.h"
#include "display/hstx_dvi.h"
#include "hardware/clocks.h"

int main(void) {
    // Spike clocking: set clk_sys to the DVI bit-clock rate (the example's
    // approach) BEFORE psram_init, since PSRAM/QMI timing derives from clk_sys.
    // Do vreg + the DVI sys clock here rather than board_init's 264 MHz path
    // (board_init's SPI/backlight bring-up is irrelevant to the spike). hstx_dvi
    // can own the set_sys_clock_khz call, or do it here — keep them consistent.
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(10);
    // (clk_sys set to the DVI rate inside hstx_dvi_init per the example, OR here)
    DIAG("HSTX spike: boot, clk_sys=%u kHz\n",
         (unsigned)(clock_get_hz(clk_sys) / 1000));
    size_t psb = psram_init();
    DIAG("psram: %u bytes\n", (unsigned)psb);

    // 640x480 RGB565 framebuffer at the base of PSRAM (mapped XIP window).
    uint16_t *fb = (uint16_t *)0x11000000;   // PSRAM XIP base on RP2350
    // Test pattern: vertical color bars + a centered 480x320 box outline.
    for (int y = 0; y < HSTX_DVI_H; y++)
        for (int x = 0; x < HSTX_DVI_W; x++) {
            uint16_t c = ((x / 80) & 1) ? 0xFFFF : 0x001F;   // bars
            int bx0 = (640 - 480) / 2, by0 = (480 - 320) / 2;
            bool edge = (x == bx0 || x == bx0 + 479) ||
                        (y == by0 || y == by0 + 319);
            fb[y * HSTX_DVI_W + x] = (x >= bx0 && x < bx0 + 480 &&
                                      y >= by0 && y < by0 + 320 && edge)
                                     ? 0xF800 : c;
        }
    DIAG("HSTX spike: framebuffer painted, starting DVI\n");
    hstx_dvi_init(fb);
    for (;;) tight_loop_contents();
}
```

> Confirm the PSRAM XIP base address (`0x11000000`) against `src/platform/psram.c`; use whatever symbol/base that module exposes rather than a magic number if one exists.

- [ ] **Step 6: Add the spike build option to CMake.** In `CMakeLists.txt`, after the `MOVIE_SOURCE_FLASH` option:

```cmake
option(MOVIE_HSTX_SPIKE "build the standalone Phase-0 HSTX DVI spike instead of the player" OFF)
```

Wrap the executable definition so the spike swaps `main`/`player` sources for `src/spike_hstx_main.c` + `src/display/hstx_dvi.c` + the platform/psram/diag deps. **No new link library is needed:** SDK 2.2.0 has no `hardware_hstx` CMake target — HSTX is driven via the header-only register structs (`#include "hardware/structs/hstx_ctrl.h"`, `hstx_fifo.h`) and `clk_hstx` via `hardware/clocks.h`; both `hardware_dma` and `hardware_clocks` are already in `target_link_libraries`. Do **not** add `hardware_hstx` (it doesn't exist and CMake will error).

- [ ] **Step 7: Build the spike.**

Run: `powershell -File tools/build.ps1 -Clean` after temporarily configuring with `-DMOVIE_HSTX_SPIKE=ON` (add a `-Spike` switch to `build.ps1` mirroring `-SourceFlash`, or pass the define through). 
Expected: links `movieplayer.elf` with no undefined HSTX symbols.

- [ ] **Step 8: Commit.**

```bash
git add src/display/hstx_dvi.h src/display/hstx_dvi.c src/spike_hstx_main.c CMakeLists.txt tools/build.ps1
git commit -m "spike: standalone HSTX DVI encoder + Phase-0 test build"
```

### Task 0.2: Verify the spike on a monitor (DECISION GATE)

**Files:** none (hardware verification)

- [ ] **Step 1: Flash + attach RTT.** `powershell -File tools/flash.ps1` then `powershell -File tools/rtt.ps1 -Seconds 15`. Expected RTT: `HSTX spike: boot`, `psram: <nonzero> bytes`, `framebuffer painted, starting DVI`.

- [ ] **Step 2: Beep + wait for OK, then capture the monitor.** Connect the DVI connector to a monitor. Confirm visually:
  - Monitor locks and reports **640×480 @ 60 Hz**.
  - Color bars are correct (blue/white alternating) — this validates **native-endian** (if bytes are swapped the colors are wrong).
  - The centered red box outline is crisp and positioned at the 480×320 region.
  - **No sparkle, tearing, or sync dropout** over ~30 s of staring (the PSRAM real-time scanout check).

- [ ] **Step 3: Record the decision gate result** in the spec's Risks section (append a dated note):
  - PSRAM-direct scanout **stable** → integration uses the framebuffer directly; no SRAM line buffer needed.
  - **Sparkles/tears** → add an SRAM scanline double-buffer in `hstx_dvi.c` (DMA copies the next line from PSRAM to SRAM ahead of HSTX consumption), re-flash, re-verify. The public API (`hstx_dvi_init/enable`) does not change.

- [ ] **Step 4: Commit the decision note.**

```bash
git add docs/superpowers/specs/2026-06-14-hstx-dvi-output-design.md src/display/hstx_dvi.c
git commit -m "spike: Phase-0 gate result (PSRAM scanout decision)"
```

---

# Phase 1 — Framebuffer + decode-to-FB; LCD fed from FB

Goal: pure refactor. Player still LCD-only, but routed through the PSRAM framebuffer. Verify playback is visually identical to today. No DVI yet.

### Task 1.1: Letterbox geometry helper (host TDD)

**Files:**
- Create: `src/video/framebuffer.h` (helper only for now)
- Create: `tests/host/fb_geom_harness.c`
- Create: `tests/test_fb_geom.py`

- [ ] **Step 1: Write the failing test.**

```python
# tests/test_fb_geom.py — letterbox origin math, compiled and run on the host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("fbg") / "fb_geom.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "fb_geom_harness.c")],
                   check=True)
    return exe

def origin(exe, w, h):
    out = subprocess.run([str(exe), str(w), str(h)], capture_output=True,
                         text=True, check=True)
    return tuple(int(x) for x in out.stdout.split())

def test_centered(harness):
    assert origin(harness, 480, 320) == (80, 80)   # (640-480)/2, (480-320)/2
    assert origin(harness, 640, 480) == (0, 0)
    assert origin(harness, 320, 240) == (160, 120)
```

- [ ] **Step 2: Run it, verify it fails** (no harness yet).

Run: `python -m pytest tests/test_fb_geom.py -q`
Expected: FAIL (gcc can't find `fb_geom_harness.c` / `framebuffer.h`).

- [ ] **Step 3: Write the helper + harness.**

`src/video/framebuffer.h` (helper portion):

```c
// src/video/framebuffer.h — 640x480 native-endian RGB565 framebuffer in PSRAM,
// shared by the MJPEG decoder (writer), HSTX scanout, and the LCD blit.
#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H
#include <stdint.h>
#include "display/hstx_dvi.h"   // HSTX_DVI_W / HSTX_DVI_H

// Centered letterbox origin for a w*h image in the 640x480 frame. Pure; host-testable.
static inline void fb_origin_for(int w, int h, int *x0, int *y0) {
    *x0 = (HSTX_DVI_W - w) / 2;
    *y0 = (HSTX_DVI_H - h) / 2;
}
#endif
```

`tests/host/fb_geom_harness.c`:

```c
#include <stdio.h>
#include <stdlib.h>
#include "video/framebuffer.h"
int main(int argc, char **argv) {
    int x0, y0;
    fb_origin_for(atoi(argv[1]), atoi(argv[2]), &x0, &y0);
    printf("%d %d\n", x0, y0);
    return 0;
}
```

> `framebuffer.h` includes `display/hstx_dvi.h` for the dims; that header is header-only-safe (no SDK includes in its declarations), so the host compile works.

- [ ] **Step 4: Run the test, verify it passes.**

Run: `python -m pytest tests/test_fb_geom.py -q`
Expected: PASS (3 cases).

- [ ] **Step 5: Commit.**

```bash
git add src/video/framebuffer.h tests/host/fb_geom_harness.c tests/test_fb_geom.py
git commit -m "feat: letterbox geometry helper + host test"
```

### Task 1.2: Framebuffer module (PSRAM alloc + border paint)

**Files:**
- Modify: `src/video/framebuffer.h`
- Create: `src/video/framebuffer.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Add the runtime API to the header** (below the helper):

```c
#ifndef FB_HOST_TEST            // SDK-only runtime API (skipped in host harness)
// Reserve the 640x480 framebuffer in PSRAM. Call after psram_init(). Returns the
// base pointer (also retrievable via fb_ptr()).
uint16_t *fb_init(void);
uint16_t *fb_ptr(void);

// Set the current video geometry: compute + store the centered origin and paint
// the letterbox border (black) around the w*h active region. Only the border is
// touched here; the decoder fills the active region per frame.
void fb_set_geometry(int w, int h);
void fb_origin(int *x0, int *y0);
#endif
```

Wrap the `#include "display/hstx_dvi.h"` and add `#ifndef FB_HOST_TEST` so the host harness (which defines `FB_HOST_TEST` and supplies `HSTX_DVI_W/H`) doesn't pull SDK headers. Update `fb_geom_harness.c` to `#define FB_HOST_TEST` and `#define HSTX_DVI_W 640` / `HSTX_DVI_H 480` before the include.

- [ ] **Step 2: Implement `framebuffer.c`.**

```c
// src/video/framebuffer.c
#include "video/framebuffer.h"
#include "platform/psram.h"

static uint16_t *g_fb;
static int g_x0, g_y0, g_w, g_h;

uint16_t *fb_init(void) {
    g_fb = (uint16_t *)psram_base();           // 640*480*2 = 614400 bytes
    return g_fb;
}
uint16_t *fb_ptr(void) { return g_fb; }
void fb_origin(int *x0, int *y0) { *x0 = g_x0; *y0 = g_y0; }

void fb_set_geometry(int w, int h) {
    fb_origin_for(w, h, &g_x0, &g_y0);
    g_w = w; g_h = h;
    // Paint the whole frame black once; the active region is overwritten per frame.
    for (int i = 0; i < HSTX_DVI_W * HSTX_DVI_H; i++) g_fb[i] = 0x0000;
}
```

> Use the real PSRAM base accessor from `src/platform/psram.c`. If the stream ring already claims PSRAM, reserve the framebuffer's 614400 bytes explicitly so they don't overlap the ring — check `psram.c` / `stream_ring.c` for how PSRAM is partitioned and carve the FB out at a fixed offset, documenting the layout in a comment.

- [ ] **Step 3: Add to CMake.** Add `src/video/framebuffer.c` to `add_executable` sources (non-spike path).

- [ ] **Step 4: Build.** Run: `powershell -File tools/build.ps1`. Expected: clean link.

- [ ] **Step 5: Commit.**

```bash
git add src/video/framebuffer.h src/video/framebuffer.c tests/host/fb_geom_harness.c CMakeLists.txt
git commit -m "feat: PSRAM framebuffer module (alloc + border paint)"
```

### Task 1.3: Decode straight into the framebuffer (native-endian)

**Files:**
- Modify: `src/video/decode_mjpeg.c`
- Modify: `src/video/decoder.h`

- [ ] **Step 1: Change the decoder signature** in `decoder.h`:

```c
// MJPEG only: decode one frame into the framebuffer's centered region at
// (fb_x0,fb_y0) within a 640-wide, native-endian RGB565 buffer. Border painted
// by fb_set_geometry beforehand. Returns 0 on success, negative on error.
int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        uint16_t *fb, int fb_x0, int fb_y0, int w, int h);
```

- [ ] **Step 2: Rewrite the stream decode** in `decode_mjpeg.c`. Replace the strip-buffer machinery (`mjs_buf`, `st7796_stream_*`) with direct framebuffer writes:

```c
typedef struct {
    const uint8_t *src; uint32_t src_size, src_pos;
    uint16_t *fb; int fb_x0, fb_y0; int w, h;
} mjs_ctx_t;

static int mjs_out_cb(JDEC *jd, void *bitmap, JRECT *r) {
    mjs_ctx_t *c = (mjs_ctx_t *)jd->device;
    const uint16_t *px = (const uint16_t *)bitmap;   // native-endian RGB565
    for (int y = r->top; y <= r->bottom; y++) {
        if (y >= c->h) break;
        uint16_t *row = c->fb + (size_t)(c->fb_y0 + y) * HSTX_DVI_W
                              + c->fb_x0 + r->left;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            if (x < c->w) *row++ = v;                // native-endian: store as-is
        }
    }
    return 1;
}

int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        uint16_t *fb, int fb_x0, int fb_y0, int w, int h) {
    static uint8_t work[10240];
    mjs_ctx_t ctx = { src, src_size, 0, fb, fb_x0, fb_y0, w, h };
    JDEC jd;
    if (jd_prepare(&jd, mjs_in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd.width != w || jd.height != h) return -3;
    return (jd_decomp(&jd, mjs_out_cb, 0) == JDR_OK) ? 0 : -2;
}
```

Add `#include "video/framebuffer.h"` (for `HSTX_DVI_W`) and `#include "video/decoder.h"`. Keep `mjs_in_cb` as-is. Remove `MJS_MAX_STRIP_H`, `mjs_buf`, and the `#include "display/st7796.h"` from this file. Leave the unused full-buffer `decode_mjpeg_frame` if other code uses it; otherwise delete it.

- [ ] **Step 3: Build (expect a player.c break).** Run: `powershell -File tools/build.ps1`. Expected: compile error in `player.c` at the old `decode_mjpeg_stream(...)` call sites — that's fixed in Task 1.5. (If building task-isolated, this task ends at "decode compiles"; the link is restored in 1.5.)

- [ ] **Step 4: Commit.**

```bash
git add src/video/decode_mjpeg.c src/video/decoder.h
git commit -m "refactor: decode MJPEG into the PSRAM framebuffer (native-endian)"
```

### Task 1.4: `st7796_blit_region` (FB → panel with bswap16)

**Files:**
- Modify: `src/display/st7796.h`, `src/display/st7796.c`

- [ ] **Step 1: Declare the API** in `st7796.h`:

```c
// Blit a w*h region starting at (src_x0,src_y0) within a 640-wide native-endian
// RGB565 framebuffer to the centered panel window. DMA byte-swaps each pixel
// (panel is big-endian); one RAMWR/CS session, streamed row by row from PSRAM.
void st7796_blit_region(const uint16_t *fb, int src_x0, int src_y0, int w, int h);
```

- [ ] **Step 2: Implement it** in `st7796.c`, reusing the existing window/CS/DMA setup from `st7796_stream_*`. Enable `bswap` on the DMA channel config (`channel_config_set_bswap(&cfg, true)`), 16-bit transfers, and feed one framebuffer row per DMA (stride `HSTX_DVI_W`, `w` pixels each):

```c
void st7796_blit_region(const uint16_t *fb, int src_x0, int src_y0, int w, int h) {
    int x0 = (ST7796_W - w) / 2, y0 = (ST7796_H - h) / 2;
    st7796_set_window(x0, y0, x0 + w - 1, y0 + h - 1);
    // ... open CS, RAMWR (as in st7796_stream_begin) ...
    // dma config: 16-bit, read-increment, write to SPI DR, bswap=true.
    for (int row = 0; row < h; row++) {
        const uint16_t *line = fb + (size_t)(src_y0 + row) * HSTX_DVI_W + src_x0;
        // start DMA of `w` halfwords from `line`; wait for completion
    }
    // ... drain SPI, close CS (as in st7796_stream_end) ...
}
```

Match the exact DMA/SPI/CS sequence already proven in `st7796_stream_begin/strip/end` — copy that structure; the only new bits are `bswap=true` and the strided per-row source. Add `#include "video/framebuffer.h"` for `HSTX_DVI_W`.

- [ ] **Step 3: Build.** Run: `powershell -File tools/build.ps1`. Expected: `st7796.c` compiles (player still broken until 1.5).

- [ ] **Step 4: Commit.**

```bash
git add src/display/st7796.h src/display/st7796.c
git commit -m "feat: st7796_blit_region (framebuffer to panel, DMA bswap16)"
```

### Task 1.5: Wire the player through the framebuffer (LCD-only, identical behavior)

**Files:**
- Modify: `src/player/player.c`
- Modify: `src/main.c`

- [ ] **Step 1: Init the framebuffer at boot.** In `main.c`, after `psram_memtest` passes and before `multicore_launch_core1`, add `fb_init();` and `#include "video/framebuffer.h"`. (The framebuffer lives in PSRAM, already verified by the memtest.)

- [ ] **Step 2: Replace bars + decode calls in `player.c`.**
  - Add `#include "video/framebuffer.h"`.
  - In `play_file`, replace `st7796_paint_bars(hdr.width, hdr.height, 0x0000)` with `fb_set_geometry(hdr.width, hdr.height);` and capture origin: `int fb_x0, fb_y0; fb_origin(&fb_x0, &fb_y0);` (drop the old `x0/y0` panel-window vars or repoint them).
  - Replace the hot-path call `decode_mjpeg_stream(frame_buf, rh.size, x0, y0, hdr.width, hdr.height)` with:
    ```c
    int rc = decode_mjpeg_stream(frame_buf, rh.size, fb_ptr(),
                                 fb_x0, fb_y0, hdr.width, hdr.height);
    if (rc == 0) st7796_blit_region(fb_ptr(), fb_x0, fb_y0, hdr.width, hdr.height);
    ```
  - Do the same in `render_one_frame` (the paused-seek path).
  - Remove the now-unused `st7796_bars_invalidate`/`st7796_paint_bars` calls tied to BUFFERING text *only if* they conflict; the BUFFERING/OSD text still draws to the panel for now (DVI OSD handled in Phase 3). Keep wait/buffering screens drawing to the panel via existing `st7796_*` text APIs.

- [ ] **Step 3: Build.** Run: `powershell -File tools/build.ps1`. Expected: clean link, no unresolved symbols.

- [ ] **Step 4: Hardware verify — LCD playback unchanged.** Flash (`tools/flash.ps1`), play a known `.fwmv` (USB drive or `-SourceFlash` build). Beep + wait for OK, then capture:
  - LCD shows the video centered with black letterbox, correct colors, smooth motion.
  - RTT `fps=` line matches pre-change numbers (within noise); no new decode errors.
  - A/V sync, seek (±10 s), next/prev, pause all behave as before.

- [ ] **Step 5: Commit.**

```bash
git add src/player/player.c src/main.c
git commit -m "refactor: route LCD playback through the PSRAM framebuffer"
```

---

# Phase 2 — Wire HSTX into the player (default Both)

### Task 2.1: Promote the HSTX driver into the player build

**Files:**
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Add `src/display/hstx_dvi.c` to the non-spike `add_executable` sources.** No link-library change (HSTX is register-level; `hardware_dma`/`hardware_clocks` already linked). The spike `main` stays gated behind `MOVIE_HSTX_SPIKE`.

- [ ] **Step 2: Build.** Run: `powershell -File tools/build.ps1`. Expected: clean link of the player with `hstx_dvi.o`.

- [ ] **Step 3: Commit.**

```bash
git add CMakeLists.txt
git commit -m "build: link the HSTX DVI driver into the player"
```

### Task 2.2: Start scanout at boot; play on both outputs

**Files:**
- Modify: `src/main.c`

- [ ] **Step 1: Init HSTX after the framebuffer.** In `main.c`, after `fb_init();`:

```c
hstx_dvi_init(fb_ptr());        // continuous 640x480 DVI scanout of the framebuffer
```

Add `#include "display/hstx_dvi.h"`. Default state is Both (DVI on); `hstx_dvi_enable(true)` is implied by init. The player coordinator (Phase 3) will gate it thereafter.

- [ ] **Step 2: Build + flash.** `powershell -File tools/build.ps1` then `tools/flash.ps1`.

- [ ] **Step 3: Hardware verify — simultaneous output.** Connect the monitor, insert a movie source. Beep + wait for OK, then capture:
  - The same frame plays on **both** the LCD (centered 480×320) and the DVI monitor (640×480 with letterbox), in sync.
  - Audio plays on the speaker.
  - A/V sync holds; no DVI sparkle/tear during steady playback (PSRAM now also serving the stream ring + decode — this is the contention check).
  - RTT `fps=`/`underruns=` healthy.

- [ ] **Step 4: Commit.**

```bash
git add src/main.c
git commit -m "feat: start HSTX DVI scanout at boot (default Both output)"
```

---

# Phase 3 — STAR cycling, OSD, backlight gating

### Task 3.1: Map STAR → IR_CMD_OUTPUT (host TDD)

**Files:**
- Modify: `src/input/ir_roku.h`
- Modify: `tests/test_ir_roku.py`

- [ ] **Step 1: Write the failing test.** Add to `tests/test_ir_roku.py` (extend the `NONE,...` unpacking to include `OUTPUT` as the new last enum value):

```python
# after POWER in the range() unpack, add OUTPUT:
# NONE, PLAYPAUSE, NEXT, PREV, SEEK_FWD, SEEK_BACK, VOL_UP, VOL_DOWN, MUTE, POWER, OUTPUT = range(11)

def test_star_maps_output(harness):
    # IR_ROKU_STAR = 0x9361C7EA; toggle phase flips cmd-byte bit7 -> 0x13E1C7EA
    assert maps(harness, [0x9361C7EA, 0x13E1C7EA]) == [OUTPUT, OUTPUT]
```

Update the `range(10)` line at the top of the file to `range(11)` with `OUTPUT` appended.

- [ ] **Step 2: Run it, verify it fails.**

Run: `python -m pytest tests/test_ir_roku.py::test_star_maps_output -q`
Expected: FAIL (STAR currently maps to `IR_CMD_NONE` = 0, not 10).

- [ ] **Step 3: Add the command + mapping** in `ir_roku.h`:
  - Append `IR_CMD_OUTPUT,` to the `ir_cmd_t` enum (after `IR_CMD_POWER`).
  - Add to `ir_roku_map`'s switch: `case IR_ROKU_CMD7(IR_ROKU_STAR): return IR_CMD_OUTPUT;`

- [ ] **Step 4: Run the test, verify it passes.**

Run: `python -m pytest tests/test_ir_roku.py -q`
Expected: PASS (existing cases + the new one).

- [ ] **Step 5: Commit.**

```bash
git add src/input/ir_roku.h tests/test_ir_roku.py
git commit -m "feat: map remote STAR to IR_CMD_OUTPUT"
```

### Task 3.2: Output-mode cycle function (host TDD)

**Files:**
- Create: `src/player/out_mode.h`
- Create: `tests/host/outmode_harness.c`
- Create: `tests/test_outmode.py`

- [ ] **Step 1: Write the failing test.**

```python
# tests/test_outmode.py
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("om") / "outmode.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "outmode_harness.c")],
                   check=True)
    return exe

def test_cycle(harness):
    # start BOTH(0); press STAR n times; print resulting modes.
    out = subprocess.run([str(exe := str(harness)), "4"], capture_output=True,
                         text=True, check=True).stdout.split()
    # BOTH->LCD->DVI->BOTH->LCD
    assert out == ["1", "2", "0", "1"]   # LCD=1, DVI=2, BOTH=0
```

- [ ] **Step 2: Run it, verify it fails.**

Run: `python -m pytest tests/test_outmode.py -q`
Expected: FAIL (no harness/header).

- [ ] **Step 3: Write the header + harness.**

`src/player/out_mode.h`:

```c
// src/player/out_mode.h — output selection state. Pure cycle logic is host-tested.
#ifndef OUT_MODE_H
#define OUT_MODE_H
typedef enum { OUT_BOTH = 0, OUT_LCD = 1, OUT_DVI = 2 } out_mode_t;

// STAR cycle: BOTH -> LCD -> DVI -> BOTH.
static inline out_mode_t out_mode_next(out_mode_t m) {
    switch (m) {
    case OUT_BOTH: return OUT_LCD;
    case OUT_LCD:  return OUT_DVI;
    default:       return OUT_BOTH;
    }
}
static inline int out_mode_lcd_active(out_mode_t m) { return m == OUT_BOTH || m == OUT_LCD; }
static inline int out_mode_dvi_active(out_mode_t m) { return m == OUT_BOTH || m == OUT_DVI; }
#endif
```

`tests/host/outmode_harness.c`:

```c
#include <stdio.h>
#include <stdlib.h>
#include "player/out_mode.h"
int main(int argc, char **argv) {
    int n = atoi(argv[1]);
    out_mode_t m = OUT_BOTH;
    for (int i = 0; i < n; i++) { m = out_mode_next(m); printf("%d\n", (int)m); }
    return 0;
}
```

- [ ] **Step 4: Run the test, verify it passes.**

Run: `python -m pytest tests/test_outmode.py -q`
Expected: PASS.

- [ ] **Step 5: Commit.**

```bash
git add src/player/out_mode.h tests/host/outmode_harness.c tests/test_outmode.py
git commit -m "feat: output-mode cycle logic + host test"
```

### Task 3.3: Wire STAR + apply_out_mode into the player

**Files:**
- Modify: `src/player/player.c`

- [ ] **Step 1: Add state + the apply function** near the other control state in `player.c`:

```c
#include "player/out_mode.h"
#include "display/hstx_dvi.h"

static out_mode_t out_mode = OUT_BOTH;     // boot default

// Single source of truth for output sinks + backlight.
static void apply_out_mode(void) {
    hstx_dvi_enable(out_mode_dvi_active(out_mode));
    bool lcd = out_mode_lcd_active(out_mode);
    board_backlight_set(lcd ? 255 : 0);
    backlight_on = lcd;
}
```

- [ ] **Step 2: Gate the per-frame LCD blit.** In `play_file` and `render_one_frame`, wrap the blit:

```c
if (rc == 0 && out_mode_lcd_active(out_mode))
    st7796_blit_region(fb_ptr(), fb_x0, fb_y0, hdr.width, hdr.height);
```

The backlight-on-first-frame logic becomes conditional on `out_mode_lcd_active(out_mode)` (don't force the backlight on in DVI-only).

- [ ] **Step 3: Handle STAR in `handle_stationary`** (so it works playing/paused/buffering/wait):

```c
case IR_CMD_OUTPUT:
    if (is_repeat) return true;                 // no auto-cycle on hold
    out_mode = out_mode_next(out_mode);
    apply_out_mode();
    osd_show(out_mode == OUT_BOTH ? "OUTPUT: BOTH"
           : out_mode == OUT_LCD  ? "OUTPUT: LCD"
                                  : "OUTPUT: DVI", 2000);
    return true;
```

- [ ] **Step 4: Reconcile with POWER/backlight.** Where POWER currently flips `backlight_on` (wait-screen) or does dark-pause, leave the temporary override but call `apply_out_mode()` when leaving those states so the mode re-asserts the correct backlight. (In `do_pause`, on exit, replace the bare `board_backlight_set(255)` restore with `apply_out_mode()`.)

- [ ] **Step 5: OSD onto DVI (minimal).** So the mode OSD is visible on the DVI sink too, ensure `osd_*` draws into the framebuffer region (or, simplest acceptable v1: OSD shows on the LCD only; the monitor just shows video). Pick the framebuffer-draw path if `osd.c` already renders into a buffer; otherwise note OSD-on-DVI as a follow-up and keep OSD on the panel. Document the choice in a comment.

- [ ] **Step 6: Build.** Run: `powershell -File tools/build.ps1`. Expected: clean link.

- [ ] **Step 7: Hardware verify — full switching (autonomous IR).** Flash. Use the bench IR-sender to send STAR (`0x9361C7EA`). Beep + wait for OK before each capture:
  - From Both: STAR → LCD-only (monitor blanks, LCD keeps playing). STAR → DVI-only (LCD backlight off, monitor keeps playing). STAR → Both.
  - OSD shows `OUTPUT: BOTH/LCD/DVI` on each press.
  - Switching mid-playback doesn't disturb A/V sync or cause DVI sync loss.
  - STAR works while paused, while buffering, and on the wait screen.
  - Volume/mute/seek/next/prev still work in every mode.

- [ ] **Step 8: Commit.**

```bash
git add src/player/player.c
git commit -m "feat: STAR cycles output (Both/LCD/DVI) with backlight + OSD"
```

---

# Phase 4 — Soak & contention

### Task 4.1: Soak gate

**Files:** none (hardware verification); append findings to the spec.

- [ ] **Step 1: Long playback per mode.** Play a long file fully in Both, then LCD-only, then DVI-only. Beep + wait for OK before captures. Expect: no DVI sync loss, no audio underruns climbing, no decode-error storm, RTT `fps=` stable.

- [ ] **Step 2: Mode-switch stress.** Drive STAR repeatedly (bench IR-sender) during playback for several minutes. Expect: no hang, no DVI corruption that doesn't recover on the next frame, A/V sync preserved.

- [ ] **Step 3: Navigation under DVI.** In Both and DVI-only, exercise seek ±10 s, next, prev, pause/resume repeatedly. Expect: clean behavior; PSRAM contention (scanout + ring refill + decode) doesn't starve any consumer (watch `underruns=` and `ring_low=`).

- [ ] **Step 4: Record soak findings** in the spec (dated note, like prior gates), including any clock/line-buffer decisions confirmed under load.

- [ ] **Step 5: Commit.**

```bash
git add docs/superpowers/specs/2026-06-14-hstx-dvi-output-design.md
git commit -m "docs: Stage 6 soak findings (HSTX DVI under load)"
```

---

## Self-review notes

- **Spec coverage:** framebuffer in PSRAM (T1.2), 640×480 letterbox (T1.1/1.2), decode native-endian (T1.3), HSTX driver + clk_hstx (T0.1/0.3), autonomous scanout (T2.2), LCD bswap16 sink (T1.4/1.5), STAR=IR_CMD_OUTPUT (T3.1), Both→LCD→DVI cycle + default Both (T3.2/2.2), apply_out_mode table incl. backlight (T3.3), audio-speaker-only (unchanged, no task needed), Phase-0 spike + decision gate incl. SRAM line-buffer fallback (T0.2), clock fallback to 252 MHz (noted in T0.1), soak/contention (T4.1), no-HPD edge case (OSD-only, covered by T3.3 OSD). All spec sections map to tasks.
- **Open implementation detail flagged, not hidden:** the exact HSTX encoder internals are ported from pico-examples (vendored like tjpgd/fatfs) rather than reproduced line-for-line; T0.1 lists the precise edits (base pin 12, 640×480p60, RGB565, clk_hstx). The PSRAM base/partition accessor must be taken from the real `psram.c` (flagged in T0.1/1.2).
- **Type consistency:** `decode_mjpeg_stream(src,size,fb,fb_x0,fb_y0,w,h)` used identically in decoder.h/decode_mjpeg.c/player.c. `out_mode_t {OUT_BOTH=0,OUT_LCD=1,OUT_DVI=2}` consistent across header, host test, player. `st7796_blit_region(fb,src_x0,src_y0,w,h)`, `fb_ptr()`, `fb_origin()`, `fb_set_geometry()`, `hstx_dvi_init()/enable()` consistent across all call sites.
