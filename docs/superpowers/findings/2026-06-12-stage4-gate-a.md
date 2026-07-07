# Stage 4 Gate A findings — FWMV v2 streams from flash

Date: 2026-06-12
Result: **PASS** (user-verified on FW2 hardware) after one root-caused fix.

## Setup

- Clip: `tools/convert.ps1` defaults → v2 `clip.fwmv`, 2101 frames / 140.1 s /
  15,723,916 bytes (110 KB/s avg), flashed at 0x10100000.
- Firmware: `tools/build.ps1 -Clean -SourceFlash` → core 1 `source_flash.c`
  pushes the blob through the 128 KB stream ring; core 0 plays v2 records.

## Observed (RTT + user)

- `c1: flash source, stream=15723916 bytes`; header parsed
  (480x270, 15/1, 2101 frames, audio).
- Steady `fps=16 avg_frame=~57000 us underruns=0 ring_low=131072` — decode
  ~57 ms inside the 66 ms budget; the ring never dipped below full (flash
  producer is far faster than the consumer).
- Movie plays with audio, loops; RAM (data+bss) 292 KB of 520 KB.

## Bug found and fixed: loop-wrap click (both edges)

**Symptom:** short audio noise at every loop wrap (new vs Stage 3, which used
the same stop→prime→restart mechanics and was verified clean).

**Localization:** probe build inserted 1 s of silence into the seam — user
heard noise at BOTH edges (music-stop and music-resume). Data content ruled
out (new track opens with ≥10 ms of literal zeros, yet the resume edge still
clicked; tail/head amplitudes checked on PC).

**Root cause:** the v2 seam (`audio_stop()` → header parse → lead feed →
`audio_stream_go()`) is longer than the PIO TX FIFO's ~500 µs cushion, so
BCLK/LRCK freeze mid-waveform and resume later. The live, MCLK-direct
NAU88C10 DAC holds an arbitrary level across the stall and steps at both
edges. Stage 3's sub-millisecond swap stayed inside the FIFO cushion, masking
the same latent mechanism.

**Fix (`293c66c`):** DAC soft-mute (DACMT, reg 0x0A bit 6) across every clock
stall — mute + 3 ms ramp at the top of `audio_stop()` (while clocks still
run), unmute 2 ms after `prime_and_go()` in `audio_stream_go()` /
`audio_start_tone()`; codec init now starts muted (also de-pops boot). User
confirmed the wrap is clean.

**Rule of thumb recorded:** on this codec, never let the I2S bit clocks stop
or start while the DAC is unmuted.

## Deviations / notes

- `ca85694`: TEMPORARY −6 dB (`audio_set_gain_shift(1)` in main.c) for bench
  testing at the user's request — revisit at Gate D.
- Known cosmetic: the end-of-track refill can count one spurious "underrun"
  ~128 ms before END (the player flags `audio_stream_end()` only at the END
  record, after the tail refill already ran dry). Invisible in per-second
  stats today; revisit if Gate C diagnostics get noisy.
- `tools/build.ps1 -Clean` wipes `C:\buildfiles\movieplayer` INCLUDING the
  converted movie in `movie/` — re-run `tools/convert.ps1` after clean builds.
