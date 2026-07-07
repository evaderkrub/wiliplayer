# HDMI-Audio Output — Production Feature Design

**Date:** 2026-06-16
**Status:** Design approved, ready for implementation plan
**Type:** Production feature (follows the proven `feat/hdmi-audio-spike` feasibility spike)

## Goal

Let a movie selected on the player output **both its video and its own audio** over
the HDMI connector to a TV, on a single cable. In this mode the TV's speakers play
the movie's sound; the on-device LCD and the NAU88C10 codec/speaker are off.

Feasibility is already proven end-to-end by the spike (clean continuous 440 Hz tone +
color bars on a real TV, sourced from our zero-IRQ `hstx_dvi.c` scanout with PicoHDMI's
pure TERC4 encoder grafted in). This document specifies the **production integration**,
not a re-proof of feasibility.

**Primary references (read first):**
- `docs/superpowers/findings/2026-06-15-hdmi-audio-graft-results.md` (G5 findings — the
  authoritative results, costs, conflicts, and 6-point production recommendation; on
  branch `feat/hdmi-audio-spike`).
- `docs/superpowers/specs/2026-06-15-hdmi-audio-spike-design.md` (spike spec).
- Working spike code: `src/display/hstx_dvi.c` under `#ifdef SPIKE_HDMI_AUDIO_ISLANDS`
  and `src/spike/hstx_audio_islands.c`, built with `tools/build.ps1 -HdmiAudioSpike`,
  on `feat/hdmi-audio-spike`.
- Memory: `hdmi-audio-spike-status`, `freewili-hstx-dvi`, `freewili-dev-workflow`,
  `freewili-movieplayer-status`.

## What the spike already proved (do not redo)

- Grafting PicoHDMI's **pure-computation** TERC4 encoder (`third_party/pico_hdmi/src/
  hstx_packet.c`: `hstx_encode_data_island`, `hstx_packet_set_audio_samples`, ACR /
  BCH / infoframe builders — zero hardware claims) into our zero-IRQ static-command
  scanout produces clean, continuous audio on a real TV. **Use the graft; discard
  PicoHDMI's `video_output*.c` runtime** (it crashes core 1 on this board).
- The clean-audio fix is the **VSYNC-first command-buffer reorder** (VSYNC → back porch
  → active → front porch). It is **required** and must not be lost.
- Measured cost: per-frame refresh ~1.37 ms (~8.3 % of a 16.67 ms 60 Hz frame), one
  DMA IRQ per frame; command buffer ~+83 KB vs plain DVI.
- Standard 640×480p60: H 16+96+48+640=800, V 10+2+33+480=525, 25.2 MHz pixel → exactly
  60.0 Hz → 60×800 = 48000 samples/s. ACR for 48 kHz: **N=6144, CTS=25200** (verified
  exact). clk_sys 252 MHz, clk_hstx = clk_sys/2 = 25.2 MHz pixel.

## Current system (what this integrates into)

- **Video:** `src/display/hstx_dvi.c` — 640×480p60 over HSTX, **zero-IRQ** baked-command
  DMA, fixed 480×288 video region in a static `framebuf[]` command buffer, HSTX-
  generated border. Built once and looped forever; never rebuilt at runtime (rebuilding
  the chained DMA caused the Stage-6 black-video bug).
- **Audio:** `src/audio/audio.c` — 16 kHz mono IMA-ADPCM decoded to PCM, played via
  PIO-I2S into the NAU88C10 codec, ping-pong DMA on **`DMA_IRQ_0` (exclusive handler)**.
  The audio sample counter is today's A/V master clock.
- **Output routing:** `src/player/out_mode.h` (`OUT_BOTH/OUT_LCD/OUT_DVI`) +
  `apply_out_mode()` in `src/player/player.c`; STAR cycles them. Today "DVI" means video
  over HDMI with **audio still on the speaker** (no data islands).
- **Cores:** core 0 = MJPEG decode + audio feed + IR/UI; core 1 = USB host / FatFs
  streaming. Firmware is flash-resident (survives reset).
- **SRAM:** RP2350B 520 KB main bank. Stage 6 was TIGHT — DVI video height capped at
  288 px to fit the full USB build, leaving ~24 KB headroom.

## Mode model & lifecycle

One firmware binary. A **persisted flag in flash** selects the mode, read **once at
boot, before any LCD/codec init**:

- **Normal mode** (flag clear): today's behavior, byte-for-byte. LCD + codec, STAR
  cycles BOTH/LCD/DVI, audio on speaker. The plain-DVI scanout stays **zero-IRQ**.
- **HDMI-audio mode** (flag set): HSTX drives HDMI video + TERC4 data-island audio;
  **LCD off, codec off, speaker silent**; movie audio comes out the TV.

**No mid-playback switching.** Toggling the flag always reboots. This is what makes the
shared-buffer union (below) safe: in any given boot only one mode's buffers are ever
touched.

## Components

### A. Flash config store (`src/player/config_store.*` — new)

- Reserve the **top 4 KB flash sector** of the 16 MB part for a config blob:
  `magic + version + mode byte + CRC`. Read at boot via XIP.
- Write path: park the other core / disable IRQs, `flash_range_erase` +
  `flash_range_program` the sector, then `watchdog_reboot`. (Standard RP2350 XIP-safe
  write; mirror the SDK pattern.)
- Keep the store **generic** (key/value or a small struct with room to grow) so future
  persisted settings can join it — but this feature only adds the one mode flag.
- Boot reads the flag into a global consumed by the mode branch in `main()`.

### B. Toggle UX (IR + OSD confirm)

- A currently-**unmapped** Roku button triggers the toggle (candidate: **Home** or
  **Back**; exact pick finalized in the plan after auditing the live IR map — must not
  collide with play/pause, next/prev, vol, mute, power, STAR, or FF/RW seek).
- First press shows an OSD confirm (*"Switch to HDMI audio? Press again to reboot"* in
  normal mode; the inverse in HDMI mode). Second press of the same button within a
  timeout writes the flag and reboots; any other key / timeout cancels.
- Normal-mode confirm renders on the **LCD OSD** (existing path). HDMI-mode confirm
  renders as a simple text/overlay line on the **HDMI video** (minimal — a centered
  message band is sufficient; full OSD parity is not required).
- **STAR keeps** its BOTH/LCD/DVI job in normal mode. The HDMI-audio toggle is a
  separate control so the common STAR path never reboots.

### C. SRAM strategy — shared union arena (the #1 risk)

The island command buffer is **~+83 KB** over plain DVI, and `framebuf[]` / the LCD
strip buffers are **static link-time arrays** that cannot be freed at runtime.

- **Union arena.** The island-only extension of the HSTX command buffer overlaps in
  memory with the buffers that are dead in HDMI mode — LCD strip buffers (~30 KB),
  codec/ADPCM ring (~16 KB), LCD-only OSD scratch. At boot we point **either** the
  normal-mode buffers **or** the HDMI island region at the arena; never both live.
  Net SRAM over today's player ≈ `max(0, island_extra − freed_LCD_codec_SRAM)`.
- Mechanism: a single `static` arena `union`/byte array sized to
  `max(normal_mode_overlay_bytes, hdmi_mode_overlay_bytes)`, with typed accessors that
  the boot mode selects. Buffers shared by both modes (the base plain-DVI command words,
  PSRAM ring descriptor, decoder state) stay outside the union.
- **The HDMI video-region height may need to shrink below 288 px** to fit; the exact
  value falls out of the G0 measurement. All real content is 480×270, so a modest
  HDMI-region crop is acceptable (same rationale as the Stage-6 288 cap).

### D. HDMI-audio scanout (fold the spike into `hstx_dvi.c`)

Promote the proven `SPIKE_HDMI_AUDIO_ISLANDS` path from `#ifdef` spike to a first-class
**mode** of `hstx_dvi.c`, selected by the boot flag:

- HDMI video framing: 8 px video preamble + 2 px video guard band before active pixels
  on **every** active line (required once any island is present).
- The vblank island lines, the per-island **payload-offset table** indexed by whole-
  frame line 0..524 (`MODE_V_TOTAL`), and the island builders (border/video/blank-line
  variants) from `src/spike/hstx_audio_islands.c`, moved into the production tree
  (e.g. `src/display/hstx_audio_islands.*`).
- **The VSYNC-first command-buffer reorder (VSYNC → back porch → active → front porch)
  — REQUIRED, non-negotiable.** It shrinks the per-frame audio gap to ~2 lines and is
  the reason the tone is clean.
- The **single per-frame refresh IRQ** on `DMA_IRQ_0`, fired at the scanout loop
  boundary (`ch_screen` completion), refills the ~200 audio islands in-place with the
  next ~800 stereo samples + an advancing IEC frame_count (cycles every 192 frames).
  Race-safe because it writes islands in ascending framebuf = DMA-emission order and the
  CPU lead only widens (per spike analysis).
- Encoder = grafted PicoHDMI `hstx_packet.c` (pure). Seed islands encoded **in place**
  into `framebuf` at build time so the spike's `frame_islands[525][36]` ~74 KB seed
  scratch is **not** carried in production.
- **Normal mode keeps today's zero-IRQ plain-DVI path bit-for-bit.** The refresh IRQ and
  island framing exist only when the boot flag selects HDMI mode.

### E. Real movie audio path (replace the tone LUT)

- The decoder already produces **16 kHz mono PCM**. Resample **×3 to 48 kHz** (clean
  integer ratio; choose the cheapest of linear-interp / sample-hold that sounds clean
  on-device) and duplicate to **L/R stereo**, pushed into a **ring buffer**
  (single-producer decode side / single-consumer refresh IRQ).
- The per-frame refresh **drains ~800 stereo samples/frame** from the ring (it replaces
  the spike's `tone_gen`/sine-LUT read). Ring sized for a few frames of slack against
  decode jitter; underrun policy = repeat last sample (brief) and count it.
- ACR fixed **N=6144 / CTS=25200** (48 kHz @ 25.2 MHz pixel).
- **A/V master-clock re-sourcing:** today the codec I2S sample counter is the A/V
  master. In HDMI mode the codec is off, so the master becomes **samples drained by the
  refresh IRQ** (also exactly 48000/s). The decoder's existing "samples played" sync
  hook reads this counter in HDMI mode instead of the I2S counter. A/V sync logic is
  otherwise unchanged.

### F. Init ordering & DMA_IRQ_0

`DMA_IRQ_0` is claimed **exclusively** by both the HDMI refresh and `audio.c`'s codec
engine. Because mode is latched at boot and the two are mutually exclusive, `main()`
**branches on the boot flag**:

- **HDMI mode:** skip LCD init and skip codec/I2S init entirely (so audio never claims
  `DMA_IRQ_0`); `hstx_dvi` HDMI-mode bring-up installs the refresh handler on
  `DMA_IRQ_0`. Mic/karaoke (`DMA_IRQ_1`, needs the codec) stays off.
- **Normal mode:** today's init path, unchanged.

The branch must be early enough that no skipped peripheral has already claimed its IRQ /
DMA channel / buffers.

### G. Refresh core placement (decide by measurement)

Core 0 refresh is simple and ~8.3 %/frame but shares core 0 with MJPEG decode. The plan
**measures decode headroom in the integrated build** and, if tight, moves the refresh
(self-contained, lock-free, single-writer) to **core 1**. Default to core 0 unless the
measurement shows it crowds decode.

## Data flow (HDMI mode)

```
USB/FatFs (core1) → PSRAM stream ring → MJPEG decode (core0)
        ├─ video: native-LE pixels → framebuf video region (HSTX scanout → HDMI)
        └─ audio: 16kHz mono PCM → ×3 resample + mono→stereo → 48kHz ring
                                                  │
              per-frame refresh IRQ (DMA_IRQ_0) ──┘ drains ~800 stereo samples/frame
                  → re-encodes ~200 TERC4 audio islands in framebuf (in place)
                  → advances IEC frame_count
                  → also advances the A/V master "samples played" counter
```

## Error handling

- **Audio ring underrun:** hold last sample, increment an underrun counter (diagnosable
  over SWD/RTT); never block the refresh IRQ.
- **Flash config corrupt / bad CRC:** treat as Normal mode (safe default); rewrite a
  clean blob on next valid toggle.
- **Toggle confirm timeout / wrong key:** cancel, no flash write, no reboot.
- **SRAM doesn't fit at G0:** stop and decide trims (smaller HDMI region, drop more
  normal-only buffers from the union) before writing scanout code — do not proceed on a
  build that doesn't link.

## On-device validation gates

Each gated on the real TV + the **full** player (USB/FatFs/PSRAM-ring/decoder resident):

- **G0 — SRAM fit (before feature code):** full player + island-sized command buffer
  resident links within 520 KB with adequate stack headroom (union sized; HDMI region
  height chosen). The #1 risk — verified first.
- **G1 — Mode plumbing:** flash config store + boot-flag branch + dedicated-button OSD
  confirm + `watchdog_reboot` round-trips cleanly (Normal ↔ HDMI, both directions).
- **G2 — Movie audio over HDMI:** a selected movie plays **video over HDMI with its own
  audio**, continuous and gap-free, on the test TV.
- **G3 — Realtime + sync:** lip-sync acceptable; MJPEG decode stays realtime (no video
  stutter, no audio underrun) across a multi-minute movie **and** a playlist boundary.
- **G4 — Normal-mode regression:** Normal mode unchanged — LCD, codec/speaker, STAR
  BOTH/LCD/DVI cycling all behave exactly as before.

## Risks & open items

- **SRAM (dominant):** the union may force an HDMI video-region height < 288 px. Known
  at G0. If even the union can't fit, trims are decided before scanout code.
- **Single sink tested:** the spike's sink-quirk list is necessary-but-maybe-not-
  sufficient. G2/G3 should run on the actual target sink(s); other sinks may need
  continuous channel-status / island presence the test TV didn't.
- **Resampler CPU:** ×3 + stereo dup adds to the ~8.3 %/frame refresh; verified within
  decode headroom at G3 (drives the core-placement decision in §G).
- **Flash-write while running:** must be XIP-safe (cores parked, IRQs off) or it can
  wedge the QMI; follow the SDK pattern and reboot immediately after.

## Out of scope (this feature)

- Mid-playback / live mode switching (reboot is intentional).
- Full HDMI OSD parity (HDMI-mode confirm is a minimal text band).
- HDMI EDID parsing / audio-format negotiation (fixed 48 kHz stereo).
- Sample-rate options other than 48 kHz; >2 channels.
- Karaoke/mic over HDMI (codec-dependent, off in this mode).

## Validation workflow

Build/flash/diagnose per `freewili-dev-workflow`: `powershell -File tools/build.ps1`
then `tools/flash.ps1`; no UART — diagnose via SWD register/memory reads or RTT. Probe
wedges (CMD_INFO failed) → power-cycle the board + replug the debug USB. Hardware:
FreeWili 2 → HDMI cable → TV with a speaker (a DVI-only monitor silently drops the
audio islands — validate on the HDMI TV).
