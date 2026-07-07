# Stage 2 Findings — Strip Pipeline + Overclock

**Date:** 2026-06-11
**Result:** Locked 15 fps at 480×270, user-verified smooth and clean. Both gates passed
first try; the overclock ladder stuck at its top rung.

## Measured

| Configuration | fps | avg_frame | Notes |
|---|---|---|---|
| Stage 1 (buffered, 200 MHz) | 10–12 | 90 ms (64–70 decode + 24.6 blit, serial) | baseline |
| Strip pipeline, 200 MHz (Gate 1) | 14–16 | 63–70 ms | blit fully hidden under decode |
| Strip pipeline, 264 MHz (Gate 2) | 15–16 (pacing-capped) | **49–52 ms** | ~25% decode speedup, ∝ clock |

- Overclock: 264 MHz at VREG 1.15 V, first rung, zero decode errors over multi-minute
  observation (JPEG-from-XIP is a continuous QMI stress test). SPI stays ≤100 MHz by
  explicit request (`spi_init(…, 100 MHz)` → 66 MHz actual at 264 MHz clk_peri — and
  even the slower wire is invisible, hidden under decode).
- Headroom: 50 ms frames support ~20 fps decode; the 15 fps clip leaves ~25% margin.
  Higher-fps clips (`convert.ps1 -Fps 20`) are now feasible if wanted.

## Architecture notes

- The strip pipeline runs decode and panel transfer concurrently with just two
  480×16 strip buffers (30 KB): TJpgDec MCU rows → byte-swap into strip A → DMA
  strip A inside the frame's single CS/RAMWR session while decode fills strip B.
  `st7796_stream_strip` waits for the previous DMA before retargeting, which is the
  entire buffer-ownership protocol — no flags, no IRQs.
- One CS session per frame (no CS/DC edges between strips) is the same write shape
  the reference driver proved; the panel accepted it at both clock rungs.
- NOP guard counts were doubled BEFORE the clock change and verified neutral at
  200 MHz; at 264 MHz the absolute margins are ≈ the original proven ones.
- The 307 KB framebuffer remains only for the RAW565/fallback and red-screen paths.

## What's next (Stage 3 candidates)

- Audio (FWMV `audio_offset` reserved; speaker on this processor, SPK pins 4–7).
- Longer clips (15 MB region ≈ 2.5 min at current bitrate; just `convert.ps1 -Duration`).
- RAW565 streaming (drops the 307 KB framebuffer) — only if RAW565 is ever used.
- PSRAM still untouched and unneeded; `PicoPlusPsram` in the master repo when wanted.
