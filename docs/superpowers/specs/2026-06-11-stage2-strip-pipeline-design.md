# Stage 2 — Strip-Pipelined DMA Playback + Overclock

**Date:** 2026-06-11
**Status:** Approved
**Scope:** Performance only: lock 15 fps at full 480×270 by overlapping panel transfer
with decode (strip pipeline) and shrinking decode time (overclock).
**Out of scope:** PSRAM (deferred — `PicoPlusPsram` exists in the master repo when
something needs it), audio, TE/vsync sync.

## Baseline (Stage 1 findings, hardware-measured)

Decode 64–70 ms/frame (bottleneck), blocking blit 24.6 ms, frame budget 66.7 ms
@ 15 fps → 10–12 fps achieved. Perfect overlap ⇒ frame time ≈ decode time ⇒ ~15 fps
ceiling at 200 MHz; overclocking the decode lowers that floor further.

## Architecture

Replace "decode whole frame into a 307 KB framebuffer, then blit" with a strip
pipeline: TJpgDec emits MCU blocks strictly left-to-right, top-to-bottom. Blocks
accumulate (byte-swapped to big-endian) into one of TWO strip buffers
(480 × MCU-height pixels; MCU height is 8 or 16 per the JPEG's chroma subsampling,
so worst case 480×16×2 = 15,360 B each). When a strip completes, it is handed to a
DMA stream while decode fills the other buffer. Per-strip DMA (~1.2 ms at ~66 MHz
SPI) hides entirely under per-strip decode (~3–4 ms).

SRAM effect: +30,720 B strips; the 307 KB framebuffer is retained for the
RAW565/fallback and red-screen paths (its removal lands when/if RAW565 streams).

## Components

### 1. `src/display/st7796.c/.h` — DMA strip streaming

```c
// Open a frame stream: set the window (x0,y0,w,h) and start ONE RAMWR/CS session
// that stays open for the whole frame (the reference-proven DMA write shape).
void st7796_stream_begin(int x0, int y0, int w, int h);
// Queue one strip: waits for the previous strip's DMA to finish, then starts DMA
// of `n` bytes from `bytes` (must stay valid until the next call or stream_end).
void st7796_stream_strip(const uint8_t *bytes, size_t n);
// Wait for the last DMA + SPI shift-out to drain, then close the CS session.
void st7796_stream_end(void);
```

- DMA: one claimed channel (`dma_claim_unused_channel`), `DMA_SIZE_8`, DREQ =
  `spi_get_dreq(spi1, true)`, destination `&spi_get_hw(spi1)->dr` — the reference
  driver's exact configuration.
- "Wait for previous DMA" = `dma_channel_wait_for_finish_blocking`; "SPI drain" before CS-high =
  poll the SPI BSY flag (DMA completion ≠ FIFO empty).
- CS stays LOW across the whole frame (reference-proven). NOP guards unchanged at
  session open/close; no CS/DC edges occur between strips.
- The proven blocking paths (`cmd`, `push_pixels`, `st7796_blit_full`,
  `st7796_blit_centered` incl. letterbox-bar block writes) remain untouched; bars
  are still painted by the existing blocking path on geometry change.

### 2. `src/video/decode_mjpeg.c` — streaming decode mode

New entry point (the existing buffer-mode `decode_mjpeg_frame` stays for fallback
and the RAW565 codec path stays unchanged):

```c
// Decode one JPEG straight to the panel through the strip pipeline.
// Caller must have painted letterbox bars; this opens/closes its own stream
// window at (x0,y0,w,h). Returns 0 on success, negative on decode error.
int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        int x0, int y0, int w, int h);
```

- Two static strip buffers; out_cb writes blocks into the active strip at
  `(x - 0, y % strip_h)`; when a block with `r->right == w-1` and
  `r->bottom` at a strip boundary (or image end) completes the strip, submit via
  `st7796_stream_strip` and flip buffers.
- Strip height = the JPEG's MCU height, discovered from TJpgDec (`jd.msy * 8`).
  Both 8 and 16 must work; the last strip may be short (h % strip_h).
- On decode error mid-frame: call `st7796_stream_end()` to close the session
  cleanly, return negative; player skips the frame (panel shows a partial frame
  for one frame time — acceptable).

### 3. `src/player/player.c` — stream the frame

- Per frame: `decode_mjpeg_stream(...)` replaces decode-then-blit when codec is
  MJPEG (RAW565 keeps buffer + `st7796_blit_centered`).
- Letterbox bars: painted once per geometry via the existing blocking bar path
  (extracted as `st7796_paint_bars(w, h, bar_be)` or by calling blit_centered once
  on the first frame — implementation's choice, but bars must not repaint per frame).
- Stats line becomes: `fps=N avg_frame=NNNN us` where avg_frame is the full
  stream-decode duration per frame (decode and transfer are now one overlapped
  operation, so separate decode/blit numbers no longer exist).
- Pacing unchanged (`sleep_until` to source fps).

### 4. Overclock (separate task, measured, fallback ladder)

- `vreg_set_voltage(VREG_VOLTAGE_1_15); sleep_ms(10);` then
  `set_sys_clock_khz(264000, true)` in `board_init` (constants in `board.h`).
  Fallback ladder if unstable: 240 MHz, then 200 MHz (current).
- **SPI decoupling:** after the clock change, SPI baud is set explicitly via
  `spi_set_baudrate(spi1, 100*MHZ)` — the SSP divider will land at the nearest
  achievable value ≤ requested only if the divider math allows; the driver DIAGs
  the actual returned baud rate. At 264 MHz clk_peri the achievable rate is
  132 MHz (div 2) or 66 MHz (div 4); the driver must pick ≤ 100 MHz (i.e. 66 MHz).
  With the strip overlap, the slower SPI is hidden under decode and costs nothing.
- **NOP guards:** counts double (10 before CS-low, 4 around each edge) — at
  264 MHz each NOP is 3.8 ns vs 5 ns and this panel punishes thin margins. This
  change lands BEFORE the clock change and must be hardware-verified at 200 MHz
  first (guards are pure margin; behavior must be identical).
- **Flash/XIP stability watch:** JPEG decode from XIP is a natural stress test;
  decode-error DIAGs or wrong pixels indicate QMI instability → step down the
  ladder. (W25Q128 is rated 133 MHz; QMI divider at 264 MHz lands at 132 MHz —
  at spec edge, hence the watch.)
- Expected: decode 66 ms × 200/264 ≈ 50 ms ⇒ 15 fps locked with ~25% headroom.

## Verification gates

- **G1 (strip pipeline, 200 MHz):** clip plays via streaming path; image visually
  identical to Stage 1 (no shear/missing strips); RTT `avg_frame` ≈ Stage 1's
  decode-only 64–70 ms — i.e. the 24.6 ms blit has vanished into the overlap —
  and `fps` rises to ~14–15. User confirms.
- **G2 (overclock):** RTT steady `fps=15`, no decode errors over several loops;
  user confirms smooth motion.

## Risks & mitigations

| Risk | Mitigation |
|---|---|
| TJpgDec block order assumption wrong | Verified against TJpgDec source during planning; G1 catches visually (scrambled strips) |
| DMA vs decode bus contention | Strips are SRAM-resident; XIP (decode input) and SRAM (DMA source) are different ports; G1 measures |
| Long CS-low session breaks panel | Same shape the reference used for whole-frame DMA — proven at Gate C |
| 264 MHz unstable (core or QMI flash) | Voltage bump + fallback ladder + decode-error watch; each step hardware-gated |
| Source buffer lifetime bug (strip reused while DMA in flight) | stream_strip waits for previous DMA before returning the buffer to decode |

## Testing

Host pytest untouched (no host-visible changes). On-target: RTT stats + the two
user gates. The Stage 1 blocking path remains compiled (RAW565 + fallback), so a
regression escape hatch exists at runtime.
