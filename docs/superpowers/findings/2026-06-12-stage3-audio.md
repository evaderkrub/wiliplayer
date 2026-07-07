# Stage 3 findings — audio playback + max-length clips

Date: 2026-06-12
Plan: `docs/superpowers/plans/2026-06-11-stage3-audio.md`
Spec: `docs/superpowers/specs/2026-06-11-stage3-audio-design.md`

## Result summary

- NAU88C10 audio path fully working on the FW2 display processor: PIO I2S
  (GPIO 5/6/7), PWM MCLK (GPIO 22), codec on I2C1 @ 26, ping-pong DMA with
  IRQ ADPCM refill, audio-master A/V pacing.
- Full-song clip at q10: **2104 frames = 140.3 s (2:20)** in the 15 MB region
  (15,726,787 bytes used — 1,853 spare), 4.7x the Stage 2 clip length.
  Byte split: 64 B header + 16.8 KB index + ~14.6 MB video + 1.12 MB ADPCM.
- Audio: IMA-ADPCM 16 kHz mono, 2,244,266 samples (1,122,133 bytes) — the
  pacing master clock.

## Gate A — boot beep (passed, after a hardware+software debug session)

Symptom chain and root causes, in the order found:

1. **Silence with a perfect digital chain.** Codec register readback verified
   every write landed; pads probed via `gpio_get` transition counting showed
   DATA/LRCK/BCLK/MCLK all toggling at exactly the right rates; sample counter
   advanced at 16,051/s with 0 underruns. Diagnosis path: digital exonerated,
   analog/power suspected.
2. **BQ25896 charger must be configured at boot** (`src/platform/charger_bq25896.c`,
   vendor `startCharging()` parity): its 5V boost rail is SPKVDD, the codec's
   speaker-driver supply. The vendor app does this at `Fw2Display.cpp:997`;
   we didn't.
3. **The final silence root cause was hardware: a missing power jumper on the
   codec** (found by Dave). With the jumper fitted, both speaker and 3.5 mm
   jack play cleanly.
4. **RP2350 does not replicate 16-bit DMA writes across the PIO TX FIFO word**
   (the RP2040-era vendor trick rpI2S relies on): one I2S slot carried garbage
   → buzz instead of tone. Fix: the engine builds explicit 32-bit frames
   (sample duplicated into both slots), DMA_SIZE_32.
5. **LRCK must be locked to MCLK/256 exactly.** The vendor's independent
   integer dividers leave ~0.4% slip; the MCLK-direct DAC drops/repeats a
   sample ~60x/s (audible buzz). Fix: PIO clkdiv = 4 x PWM MCLK ticks → both
   integer, zero slip. Actual fs = 264 MHz/16384 = **16,113 Hz** (0.7% above
   nominal — inaudible; video paces off the sample counter so A/V can't drift).
6. Intermittent I2C NAK bursts during codec init correlate with the IO
   expander's `I2C_PULL` (external bus pull-ups switched by a PCAL6524 the
   vendor app programs and we don't). With internal RP2350 pulls only, the
   400 kHz bus is marginal but functional. Not fixed in this stage — codec
   writes are verified by readback and have been clean since; worth vendor
   parity (expander defaults) if NAKs recur.
7. RTT up-buffer raised to 8 KB (`BUFFER_SIZE_UP`) — boot logs overflowed the
   1 KB default before the host attached, which cost one debugging round trip.

## Gate B — music only (passed)

10 s clip, `PLAYER_AUDIO_ONLY 1`: recognizable clean music looping from the
speaker, `underruns=0` over multiple loops, pacing from the sample clock
(fps reads 16 due to the 16,113 Hz actual rate + per-second rounding).

## Gate C — full A/V (passed)

- Clip: GiveYouUp @ 480x270, q10, 15 fps, 140.3 s + 16 kHz ADPCM.
- RTT over 60+ s: steady `fps=16` (sample-clock paced at 16,113 Hz),
  `avg_frame` 48-56 ms (within the 66.6 ms budget — q10 frames are heavier
  than the old q6 but 264 MHz absorbs it), `underruns=0` throughout.
- User verdict: sync holds start to end, loop restarts cleanly with audio and
  video together, q10 video quality acceptable. Ship it.

## Amendments vs the spec

Recorded in the spec's amendment block: 32-bit DMA frames, MCLK-locked
divider (fs 16,113 Hz), charger module, and one tightening — `player_init`
accepts only `audio_rate == 16000` (the engine's fixed rate); anything else
degrades to video-only rather than playing off-speed.

## Notes for later stages

- `audio_set_gain_shift()` is the volume knob (0 = full scale).
- Going past 140 s means lowering the quality floor (q12-14), resolution, or
  fps — the packer reports the trade automatically.
- The boot beep stays available behind `BOOT_BEEP` in `src/main.c` (shipped 0
  after Gate C) — it is the fastest audio-path smoke test.
