# Stage 1 Playback — Findings

**Date:** 2026-06-11
**Hardware:** FreeWili 2 display processor (RP2350 @ 200 MHz), 480×320 panel, SPI1 @ ~100 MHz
**Clip:** GiveYouUp.mp4 → 480×270 @ 15 fps MJPEG, q=6, 4 s, 60 frames, 418,455 bytes (`tools/convert.ps1 -Duration 4`)

## Result

The clip plays, looping, letterboxed, from flash at `0x10100000`. User-verified on the panel.

## Measured (RTT per-second stats, steady state)

| Metric | Value |
|---|---|
| Achieved fps | **10–12** (target 15) |
| avg decode (TJpgDec, 480×270) | **64–70 ms/frame** |
| avg blit (blocking SPI, 480×270 window) | **24.6 ms/frame** |
| Frame budget @15 fps | 66.7 ms |

**Bottleneck: decode-bound.** Decode alone consumes roughly the whole 15 fps budget;
decode + blit ≈ 90 ms ⇒ ~11 fps. The blit time matches theory exactly
(480×270×16 bits at ~100 MHz ≈ 21 ms + command overhead). Pacing (`sleep_until`)
never sleeps — the loop runs flat out.

## Stage 2 implications

1. **Overlap blit with decode** (PSRAM double-buffer + DMA blit): hides the 24.6 ms
   blit behind the next frame's decode ⇒ ~14-15 fps with zero decode work. This is
   the single highest-value change and was already the planned Stage 2 scope.
2. If 15 fps must be guaranteed after overlap, reduce decode cost: smaller frames
   (400×224 ≈ −31% pixels), lower-entropy encodes (higher `-q:v`), or accept 12 fps
   clips (re-encode with `-Fps 12`, looks fine for this content).
3. TJpgDec is already configured for speed (`JD_FASTDECODE 2`, `JD_TBLCLIP 1`).
   Remaining decode headroom would need RP2350-specific optimization (e.g. moving
   TJpgDec's hot tables/code to SRAM, `__not_in_flash_func`) — measure before
   assuming XIP fetch stalls matter.

## Hardware lessons (hard-won, also in the driver comments)

- **The panel drops commands without CS/DC timing margin.** The reference driver's
  `asm volatile("nop")` guards around every CS/DC edge are load-bearing at
  200 MHz core / 100 MHz SPI. Omitting them caused deterministic-per-binary,
  code-path-dependent command loss (full-screen blits failing while small windowed
  writes landed) — a maddening symptom set. Fixed in `0befd44`.
- **Rapid per-row writes are a shape this panel drops** even with NOP guards
  (320 back-to-back set_window+RAMWR cycles). Letterbox bars are painted as one
  block write per bar instead (`ce6c430`). The proven write shapes are: full-window
  and block-window RAMWR bursts.
- **GRAM persists across everything except power-off** (no reset line, SWRESET
  doesn't clear GRAM). Stale images from previous firmware are expected during
  bring-up and were a recurring red herring while debugging.
- The reference init's `mySleepa()` doubles its argument; the minimal init
  (no power/gamma block) is correct for this panel — confirmed working from a
  cold power-on, which also disproved the "stock firmware pre-config" theory.
