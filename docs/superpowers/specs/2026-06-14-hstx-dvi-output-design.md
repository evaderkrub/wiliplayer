# HSTX DVI Output — Design

**Date:** 2026-06-14
**Branch context:** follows Stage 5 (IR remote). Adds a second video output: DVI over
the RP2350 HSTX peripheral, switchable against the existing 480×320 LCD via the
remote's STAR (`*`) button.

## Goal

Send the decoded video out the FreeWili 2's DVI connector (driven by RP2350 HSTX),
in addition to the onboard LCD. The remote's STAR button cycles the active output
among **Both → LCD → DVI**. Audio stays on the onboard speaker in every mode (DVI
carries video only).

## Hardware context (confirmed)

The FreeWili 2 already routes the RP2350 HSTX pins to a DVI connector, in the
standard picodvi-hstx / Adafruit Fruit Jam pinout
(`experiments/fw2ref/FW2Display_pin_definitions.h`):

| Signal | GPIO (N / P) |
|--------|--------------|
| DVI_CLK | 12 / 13 |
| DVI_D0  | 14 / 15 |
| DVI_D1  | 16 / 17 |
| DVI_D2  | 18 / 19 |

No extra wiring required; the Fruit Jam HSTX DVI code should port cleanly. (This is
also why `board.h` notes "GPIO12 is DVI_CLK_N" and the panel has no LCD-reset GPIO.)

## Key facts that shape the design

1. **No framebuffer today.** The MJPEG decoder streams 16-row strips straight to the
   LCD over SPI DMA (`decode_mjpeg_stream` → `st7796_stream_strip`); nothing keeps a
   whole frame. HSTX DVI needs the opposite — a persistent framebuffer scanned out
   ~60×/s, decoupled from decode. Introducing that framebuffer is the core change and
   is also what makes simultaneous output ("Both") natural.
2. **Endianness split.** HSTX consumes **little-endian** (native) RGB565; the ST7796
   wants **big-endian**. The framebuffer is stored native-endian for HSTX, and the
   LCD blit byte-swaps via RP2350 DMA `bswap16`. This also drops the per-pixel swap
   from the decode hot loop.
3. **Clock.** `clk_sys` is 264 MHz (chosen for decode). RP2350's HSTX has its own
   `clk_hstx`, sourceable from a PLL independently of `clk_sys`, so the DVI pixel
   clock can be derived without retuning the system clock. Confirmed in the spike.
4. **STAR is already defined but unmapped** (`IR_ROKU_STAR`) — used here for the
   output toggle.

## Decisions (from brainstorming)

> ⚠️ **The PSRAM-framebuffer decision below was DISPROVEN by the Phase 0 spike.**
> See **"Phase 0 findings — REVISED ARCHITECTURE"** at the end of this doc, which
> supersedes the framebuffer/clock/scanout decisions in this section. The
> output-mode/STAR/audio decisions still stand.

- **Framebuffer:** single 640×480 native-endian RGB565 buffer in **PSRAM** (~614 KB),
  alongside the 8 MB stream ring. Video (≤480×320) is centered with letterbox borders.
  Full-resolution picture (the Fruit Jam path).
- **Default output:** **Both**, at power-on.
- **Cycle order:** **Both → LCD → DVI → Both** (STAR).
- **Audio:** speaker only, unchanged, in all modes. No HDMI audio.
- **Approach A (unified framebuffer, dual sink):** one decode path writes the
  framebuffer; HSTX reads it autonomously; the LCD reads it on demand. Chosen over
  keeping the legacy strip-direct path (Approach B) for simplicity and a free "Both".

## Architecture & module boundaries

Unchanged: stream/source/audio/IR-decode layers.

- **New `src/display/hstx_dvi.{c,h}`** — DVI-over-HSTX driver. Owns the HSTX
  peripheral, the scanout DMA chain (plus SRAM scanline staging if the spike shows
  it's needed), and DVI timing/clock setup. Public surface:
  - `hstx_dvi_init(const uint16_t *fb)` — configure HSTX + GPIO 12–19, point scanout
    at the 640×480 framebuffer, start continuous scanout.
  - `hstx_dvi_enable(bool on)` — gate the DVI pins on/off without tearing down the DMA
    chain (instant, glitch-free toggle).

  Knows nothing about video, decode, or the LCD. *Does:* turn a framebuffer into a DVI
  signal. *Depends on:* hardware_dma, the HSTX hardware, the framebuffer pointer.
- **New framebuffer** — single 640×480 native-endian RGB565 buffer in PSRAM, the
  shared contract between decode (writer) and the two sinks (HSTX reader, LCD reader).
  Lives in `video/framebuffer.{c,h}` or folded into the player.
- **Changed `src/video/decode_mjpeg.c`** — `decode_mjpeg_stream` writes decoded MCUs
  into the centered region of the framebuffer, native-endian; no strip buffers, no
  `st7796_stream_*` calls.
- **Changed `src/display/st7796.{c,h}`** — gains `st7796_blit_region(fb, x0, y0, w, h)`
  that DMA-streams a centered region out of PSRAM to the panel with `bswap16`. Existing
  strip/text APIs remain for OSD/wait screens.
- **New output coordinator (in `player.c`)** — holds the `{BOTH, LCD, DVI}` state,
  handles STAR to cycle it, drives the active sinks after each decoded frame, and gates
  the LCD backlight.

Separation: **decode writes the framebuffer; HSTX reads it autonomously; the LCD reads
it on demand; the coordinator decides who's active.**

## Data flow & per-frame pipeline

**Framebuffer layout.** `uint16_t fb[640*480]` in PSRAM, native-endian. Video centered
at `fb_x0 = (640-w)/2`, `fb_y0 = (480-h)/2`. Letterbox border painted once (black) at
file-geometry set; only the active region is rewritten per frame. (Replaces
`st7796_paint_bars`; bars now live in the framebuffer and are correct for both sinks.)

**Decode (writer).** `mjs_out_cb` writes each MCU into `fb` at
`(fb_y0 + y)*640 + fb_x0 + x`, storing the pixel native-endian (`v`, not
`(v<<8)|(v>>8)`).

**Sink 1 — HSTX (DVI).** Autonomous. `hstx_dvi_init` starts the scanout DMA; it reads
`fb` 60×/s forever with no per-frame CPU work. A decoded frame appears on DVI as its
pixels land (tear-on-write; acceptable because decode is far slower than 60 Hz, so the
frame is stable most of the time). Add a second FB + flip only if the spike shows
tearing matters — start single-buffer.

**Sink 2 — LCD.** After a frame decodes, if the LCD is active the coordinator calls
`st7796_blit_region(fb, fb_x0, fb_y0, w, h)`: set the panel window to the centered
480×320 and DMA-stream those rows from PSRAM with `bswap16`. Strided read — each panel
row is `w` pixels at `fb + (fb_y0+row)*640 + fb_x0`.

**Per-frame loop (replacing the current decode-then-pace block in `play_file`):**
1. `decode_mjpeg_stream(...)` → centered region of `fb`.
2. DVI: nothing (scanout already shows it).
3. LCD active? → `st7796_blit_region(...)`.
4. Backlight on only when LCD is an active sink; off in DVI-only.
5. A/V pacing (audio master clock) unchanged.

**Endianness summary:**

| Consumer | Wants | Satisfied by |
|----------|-------|--------------|
| HSTX/DVI | little-endian RGB565 | FB stored native-endian (decode writes `v`) |
| ST7796/LCD | big-endian RGB565 | DMA `bswap16` on the FB→panel blit |

**OSD / wait / buffering screens.** Drawn into the framebuffer region so they appear on
whichever sinks are live, then blitted (or drawn straight to the panel for LCD-only
states). Detailed in the plan.

## Output state machine & STAR

```c
typedef enum { OUT_BOTH = 0, OUT_LCD, OUT_DVI } out_mode_t;  // boots at OUT_BOTH
```

Cycle on STAR: **BOTH → LCD → DVI → BOTH**.

`apply_out_mode()` is the single source of truth for derived actions:

| Mode | DVI pins (`hstx_dvi_enable`) | LCD blit/frame | Backlight |
|------|------|------|------|
| BOTH | on  | yes | on  |
| LCD  | off | yes | on  |
| DVI  | on  | no  | off |

The scanout DMA keeps running in all modes; `hstx_dvi_enable(false)` just stops driving
the TMDS pins (blanking) — toggling is instant, no re-init.

**STAR mapping.** Add `IR_CMD_OUTPUT` to `ir_cmd_t`; map `IR_ROKU_STAR` to it in
`ir_roku_map`. Handle as a **stationary** command (like volume/mute) so it works in
every context — playing, paused, buffering, wait — via `handle_stationary`. Non-repeat
press: advance mode, `apply_out_mode()`, brief OSD (`OUTPUT: BOTH/LCD/DVI`). Repeats
swallowed (no auto-cycle on hold).

**Backlight ownership.** `apply_out_mode()` governs the backlight. POWER's existing
dark-pause / wait-screen backlight toggle becomes a temporary override that
`apply_out_mode()` re-asserts on the next mode change, so the two don't fight.

**Edge case — DVI-only, no monitor.** No HPD/EDID detection (those pins likely not
wired), so DVI-only with no monitor = dark LCD, nothing on screen. The mode-switch OSD
("OUTPUT: DVI") tells the user what happened. No hotplug detection unless the HPD pin
turns out to be connected.

## Clock strategy

Keep `clk_sys = 264 MHz` (decode/audio untouched). Derive the DVI pixel-domain clock on
`clk_hstx` from a PLL: 640×480p60 → 25.175 MHz pixel, HSTX serializing 10 TMDS bits/
pixel. The spike confirms whether a clean DVI clock is reachable at an integer divider
from the existing PLLs, or whether a PLL is added/retuned.

**Fallback:** if independent `clk_hstx` doesn't pan out, move `clk_sys` to 252 MHz —
audio's PIO divider is computed from `clk_sys` at runtime (self-adjusts) and decode
loses ~4.5% (negligible). The clock decision is made *in the spike*, not assumed.

## Phases

**Phase 0 — standalone HSTX spike (de-risk first).** Throwaway build
(`MOVIE_HSTX_SPIKE` CMake option or separate `main`):
1. `board_init` (264 MHz, vreg) + PSRAM up.
2. Allocate 640×480 FB in PSRAM; fill with a test pattern (color bars + centered
   480×320 box outline).
3. Port the Fruit Jam / pico-examples HSTX DVI encoder to GPIO 12–19.
4. On a real monitor: locks to 640×480, stable, correct colors (validates
   native-endian), no PSRAM-induced sparkle/tearing.
5. **Decision gate:** PSRAM-direct scanout holds sync → integrate as-is. Sparkles →
   add SRAM scanline double-buffer staging in `hstx_dvi.c`, re-test. Either way the
   integration API (`hstx_dvi_init/enable`) is unchanged.

**Phase 1 — framebuffer + decode-to-FB; LCD from FB.** Decode writes the PSRAM FB
native-endian; LCD fed via `st7796_blit_region` (bswap16). Verify LCD-only playback is
visually identical to today (pure refactor, no DVI yet).

**Phase 2 — wire HSTX into the player; default Both.** Verify a file plays on LCD and
DVI simultaneously, A/V sync intact, audio on speaker.

**Phase 3 — STAR cycling.** Mode cycle + OSD + backlight gating across all three modes,
in playing/paused/buffering/wait contexts.

**Phase 4 — soak.** Long playback per mode, mode-switch stress, seek/next/prev under
DVI; confirm PSRAM contention doesn't starve scanout, decode, or the audio ring.

## Testing

Existing gate style: RTT diagnostics + the bench IR-sender FreeWili driving the remote
autonomously, beep-and-wait before each interactive monitor capture. Pure logic
(mode-cycle, letterbox geometry) stays in the host `tests/` harness.

## Risks

- **PSRAM real-time scanout on this board** — the main unknown; Phase 0 spike addresses
  it before any integration, with the SRAM scanline-buffer fallback already scoped.
- **Clock derivation** — `clk_hstx` independence assumed; 252 MHz `clk_sys` fallback
  scoped.
- **PSRAM bandwidth contention** under Both + seek/refill — Phase 4 soak target.

---

## Phase 0 findings — REVISED ARCHITECTURE (2026-06-14, supersedes the PSRAM decisions above)

The Phase 0 spike (commit `08316f1`, `src/spike_hstx_main.c`) produced a stable,
correct-colour DVI picture on the FreeWili 2 monitor and **disproved the
PSRAM-scanout design.** Full details in memory `freewili-hstx-dvi`. The validated
architecture the player will use:

- **Framebuffer in SRAM, not PSRAM.** Direct full-frame RGB565 scanout from PSRAM
  underruns the HSTX FIFO (no signal); it also monopolises the QMI so the board
  can't be reflashed without BOOTSEL. SRAM scanout has neither problem. The video
  is ≤480×320 RGB565 (~307 KB) — it fits SRAM; the surrounding 640×480 borders are
  **generated by the HSTX command list** (`HSTX_CMD_TMDS_REPEAT`, one source word →
  N pixels, ~zero bandwidth), not stored. So we do NOT need a full 640×480 buffer.
- **Scanout = zero-IRQ baked-command DMA** (the vendor `dma_720p` design): per
  scanline, sync RAW commands + `TMDS_REPEAT` borders + a `TMDS` command for the
  video region whose pixels are read from SRAM. A SCREEN channel streams the whole
  buffer; a LOOPER channel restarts it. No interrupts.
- **Differential polarity (the colour fix):** drive each pair's **_P pin (odd GPIO
  13/15/17/19 → HSTX bit 1/3/5/7) NON-inverted, _N pin (even) INVERTED.** Clock
  `bit[1]=CLK, bit[0]=CLK|INV`; data `lane_to_output_bit={2,4,6}`, `bit[bit+1]=sel`,
  `bit[bit]=sel|INV`. (The vendor dma_720p had this reversed → scrambled colours.)
- **RGB565 encode** = MichaelBell/dvhstx MODE_RGB565: `expand_tmds` L2 nbits4 rot8 /
  L1 nbits5 rot3 / L0 nbits4 rot29; `expand_shift` 2/16/1/0. Pixels native
  little-endian uint16 (NO byte-swap). → the LCD blit keeps its `bswap16` to feed
  the big-endian ST7796.
- **Mode + clock:** spike validated 1280×720p30 @ `clk_sys`=150 MHz. For the player,
  the proposed target is **640×480p60** via `clk_sys`=252 MHz (decode, ~4.5% under
  264 — verify budget) with **`clk_hstx`=`clk_sys`/2=126 MHz → 25.2 MHz pixel** (the
  standard, universally-accepted 640×480p60). 640×480 also makes the 480×320 video
  nearly fill the frame. Fallback: 720p30 @ 150 MHz (already proven). The exact
  clk_hstx sourcing/divider is the key remaining **Phase 1 integration task/risk**
  (must keep clk_sys high for decode while clk_hstx yields a valid DVI pixel clock).
- **Reflash:** with the framebuffer in SRAM the scanout DMA does not touch the QMI,
  so the board reflashes normally (no BOOTSEL needed) — unlike a PSRAM-scanout build.

**Net effect on the plan:** the "unified 640×480 PSRAM framebuffer" is replaced by a
"≤480×320 SRAM video framebuffer with HSTX-generated borders." Decode writes the
video region (oblivious to borders); the framebuffer module owns the baked-command
layout. The dual-sink model (decode→FB; HSTX autonomous; LCD blits on demand) and the
output-mode/STAR/backlight/audio design are unchanged.

---

## Integration findings — Stage 6 DONE (2026-06-14, commits a8c6e14 / c19d56c / 750b641)

The full integration landed on `stage6-hstx-dvi` and was verified on hardware via RTT
(visual monitor confirmation still pending the human).

- **`hstx_dvi.c` consolidated the framebuffer role.** Rather than a separate
  `framebuffer.c`, the DVI driver owns the interleaved SRAM command buffer (the video
  pixels are physically interleaved with command words, so only the driver can lay them
  out) and exposes the video region as a strided framebuffer:
  `hstx_dvi_video_base()/_stride()/_w()/_h()` + `hstx_dvi_set_geometry(w,h)` (per file).
  `framebuffer.h` keeps only the host-tested `fb_origin_for` helper. DMA channels are
  claimed dynamically (the player already uses DMA 0/1).
- **Clock decision RESOLVED:** `clk_sys=252 MHz`, `clk_hstx=clk_sys/2=126 MHz` →
  exact 25.2 MHz pixel = standard 640×480p60. Confirmed at boot
  (`hstx: DVI up, clk_hstx=126000 kHz`). USB host (own 48 MHz PLL), PSRAM and audio
  (runtime-computed dividers) all fine at 252; the board reflashes normally.
- **decode signature** became `decode_mjpeg_stream(src,size,dst_base,dst_stride,w,h,lcd)`:
  writes native-LE into the strided FB for DVI **and**, when `lcd` is set, runs the
  proven overlapped ST7796 strip pipeline (byte-swapped) so the LCD transfer hides under
  decode. `st7796_blit_region` (a serial second-pass blit) was tried first and removed —
  it cost ~39 ms/frame and dropped Both mode to 10 fps with climbing audio underruns.
- **Performance:** Both mode (LCD+DVI simultaneously) measures **15–16 fps, underruns 0**,
  stable across movie-loop boundaries. (Also dropped the spike's `bus_ctrl` DMA-priority
  bump, which starved decode/LCD/audio DMA against the 60 Hz scanout.)
- **SRAM:** ~320 KB command buffer + 64 KB frame_buf + 16 KB core1 stack + 30 KB LCD
  strip buffers fit the 512 KB main bank with ~12 KB core-0 stack headroom (RTT
  up-buffer trimmed 8 KB→4 KB). A soak risk to watch.
- **Pending visual/human verification:** DVI colour+sync on the bench monitor;
  simultaneous LCD+DVI; STAR cycling Both→LCD→DVI (host-tested; the bench FW4989 IR
  sender did not deliver to the player — test with the real remote). Phases 3–4 OSD-on-DVI
  and full soak remain.
