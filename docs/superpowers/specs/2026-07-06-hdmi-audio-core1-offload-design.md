# HDMI-audio core-1 offload — design spec

**Date:** 2026-07-06
**Branch:** `feat/hdmi-audio-core1` (off `feat/hdmi-audio`)
**Status:** approved design, pending implementation plan

## Problem

In HDMI-audio mode (`hdmi_audio_mode()` == true), a movie plays its own video and
audio out HDMI with the LCD and codec OFF. The feature works end-to-end on a real TV
(proven on `feat/hdmi-audio`, 2026-06-16), but two quality defects remain:

1. **Video is slow** — MJPEG decode runs below realtime.
2. **Audio crackles** — the 48 kHz stereo ring underruns (~34 % at a 1024-frame ring,
   ~20 % at 2048).

### Root cause (confirmed in code)

Core 0 does the video decode **and** all per-frame audio work, serialized in one loop
(`play_file` → alternating `decode_and_show` / `feed_audio`):

| Core-0 cost | Location | Weight |
|---|---|---|
| MJPEG decode (must be realtime) | `decode_and_show` | heavy |
| Refresh IRQ — re-encodes 200 TERC4 data islands every frame | `hstx_hdmi_refresh` (DMA_IRQ_0, enabled on core 0) | ~8.3 %/frame, fixed tax |
| Busy-spin waiting for the 43 ms ring to drain | `feed_audio`: `while (audio_hdmi_ring_free() < worst) tight_loop_contents();` | starves decode directly |
| ADPCM→16k→×3→48k pump | `audio_hdmi_pump` | cheap (<1 %) |

The busy-spin is the video killer: the packer puts a ~1 s audio lead before the first
video frame, so core 0 spins ~1 real second up front and re-stalls on every audio
record, stealing time from decode. The refresh IRQ is the second tax. The pump itself
is negligible.

Core 1 (`source_run`) only streams USB → PSRAM stream ring and has spare capacity.

### Key enabler

The `third_party/usbmsc` host driver is **fully polled — no DMA, no IRQs** (verified:
no `dma_channel`/`dma_claim`/`DMA_IRQ`/`irq_set` references). So `DMA_IRQ_0` is free and
moving the refresh IRQ onto core 1 cannot collide with USB streaming.

## Approach

Mirror what normal mode gets for free from the codec (I2S DMA drains PCM in hardware,
~0 CPU): stage the audio as cheap ADPCM bytes on core 0 and move **both** the pump and
the refresh IRQ onto core 1, paced by the frame clock. Core 0 becomes ≈ pure decode.

Design forks resolved during brainstorming:

- **Pump runs inside the refresh IRQ** (not a separate core-1 poll loop) — DMA-paced,
  deterministic, and it makes the 48k ring single-context (producer + consumer both in
  the IRQ), removing any cross-core hazard on it.
- **The new ADPCM byte ring is small (~4 KB) and lives in SRAM.** (Revised from an
  earlier "~16 KB in PSRAM": PSRAM is exactly full — the chip is 8 MiB and the stream
  ring is 8 MiB at `PSRAM_BASE`, so there is no free PSRAM without shrinking the proven
  power-of-two stream ring. And the byte ring does *not* need to hold the 1 s audio
  lead — that already lives in the 8 MiB stream ring. The byte ring only bridges
  core-0's bursty byte pushes against core-1's steady per-frame drain, i.e. the worst
  MJPEG decode gap (~50 ms → ~400 bytes at ~8 KB/s). ~4 KB (~0.5 s) is ample margin and
  fits the ~7.8 KB SRAM headroom, leaving the stream ring untouched.)
- **Scope is offload-only** — no ring-size or HDMI-height changes in this plan.

## Components

### 1. `adpcm_byte_ring` (new, SRAM buffer)

SPSC byte FIFO between the cores.

- **Producer:** core 0, `feed_audio` (HDMI branch).
- **Consumer:** core 1, the refresh IRQ pump.
- **Capacity:** 2048 bytes (power of two; ~0.25 s of ADPCM). Sized to bridge the worst
  ~50 ms MJPEG decode gap (~400 bytes) with >5x margin — NOT to hold the 1 s audio
  lead, which already lives in the 8 MiB PSRAM stream ring. (Amended during
  implementation from 4096: wiring `audio_hdmi_topup` into the firmware made its
  ~1.8 KB static decode scratch live for the first time — `--gc-sections` had been
  dropping it — overflowing SRAM by 1032 bytes; halving the ring reclaimed 2 KB.)
- **Buffer placement:** a plain static `uint8_t[ADPCM_BYTE_RING_CAP]` (2048) in SRAM.
  PSRAM is full (8 MiB chip = 8 MiB stream ring), so PSRAM placement is not available
  and not needed. SRAM headroom after this branch is ~1 KB — far tighter than the
  ~7.8 KB estimate this design started from.
- **Discipline:** single-producer/single-consumer with memory barriers; `head` written
  only by the producer, `tail` only by the consumer — same pattern as
  `src/audio/hdmi_audio_ring.c` (`__dmb()` / free-running 32-bit indices).
- **API (sketch):** `init(ring, buf, cap)`, `free(ring)`, `push(ring, bytes, n)` →
  bytes accepted, `pop(ring, out, n)` → bytes delivered (partial on near-empty).
- **Host test:** new `tests/host/adpcm_byte_ring_harness.c` + `tests/test_adpcm_byte_ring.py`
  covering fill, drain, wrap, and full-backpressure, mirroring the existing
  `hdmi_audio_ring` test.

### 2. `feed_audio` HDMI branch (core 0, `src/player/player.c`)

Gut the HDMI branch to a single byte-ring push:

- **Delete** the `audio_hdmi_pump` call, the `audio_hdmi_ring_free` reservation, and the
  `while (audio_hdmi_ring_free() < worst) tight_loop_contents();` spin.
- **Replace** with `adpcm_byte_ring_push(abuf, take)`, looping only on the (rare)
  full-ring case with a brief yield that still honours the existing
  `g_source.req_gen != acked_gen` abort check. Full only happens under genuine core-1
  overload — never the routine 1 s block that exists today.
- `HDMI_FEED_CHUNK` and the `_Static_assert` tying it to `HDMI_RING_FRAMES` become moot
  for the byte path (the byte ring is sized independently); remove or repurpose.
- After this change, `audio_hdmi_pump` / `audio_hdmi_ring_free` are no longer called
  from core 0.

### 3. Refresh IRQ relocated to core 1 (`src/display/hstx_dvi.c`)

- The handler is installed via `irq_set_exclusive_handler(DMA_IRQ_0, hstx_frame_irq)`
  — the vector table is shared, so the install may stay in `hstx_dma_start` (core 0).
- **`irq_set_enabled(DMA_IRQ_0, true)` moves off core 0 and onto core 1.** In HDMI mode,
  `hstx_dma_start` must NOT enable the NVIC line on core 0. Video scanout is
  DMA-driven and needs no CPU, so leaving DMA_IRQ_0 disabled on core 0 is fine.
- New entry point, e.g. `void hstx_dvi_hdmi_irq_attach_this_core(void)`, that does the
  per-core `irq_set_enabled(DMA_IRQ_0, true)` (and any `dma_channel_set_irq0_enabled`
  that must run on the servicing core). Called by `source_run` on core-1 startup, after
  `hstx_dvi_set_hdmi_ring` / `audio_hdmi_init` have run on core 0 and the DMA is up.
- Ordering: core 0 finishes `hstx_dvi_init_hdmi_audio` and launches core 1; core 1
  attaches the IRQ before or as it enters its stream loop. A brief pre-attach window
  where no refresh fires is harmless (islands hold their seeded-silent contents; the
  DMA keeps scanning).

### 4. JIT pump inside the refresh IRQ (`hstx_hdmi_refresh`, core 1)

- At the **top** of each frame IRQ, before the drain loop, pump from `adpcm_byte_ring`
  into the 48k ring until the ring is full (bounded: ~133 ADPCM bytes → ~800 stereo
  frames per 60 Hz frame).
- `audio_hdmi`'s resample + ADPCM decoder state is now owned and driven exclusively by
  core 1. `audio_hdmi_init` still sets it up on core 0 at boot (no concurrent access
  before core 1 starts pumping).
- The 48k ring's producer and consumer are now both this IRQ → no cross-core hazard;
  it stays at `HDMI_RING_FRAMES = 2048`.
- `g_hdmi_samples_played` is still bumped here (now on core 1); the master clock
  `hstx_dvi_hdmi_samples_played()/3` is unchanged.

## Data flow (after)

```
core-1 USB host ─► stream ring (PSRAM) ─► records ─► [core 0] feed_audio
                                                          │ push ADPCM bytes
                                                          ▼
                                          adpcm_byte_ring (SRAM, ~4 KB)
                                                          │ pop (JIT, in IRQ)
                                          [core 1] refresh IRQ:
                                             pump ─► 48k stereo ring (SRAM) ─► drain
                                                          │ encode 200 TERC4 islands
                                                          ▼
                                                    HSTX DMA scanout ─► HDMI
```

Core 0's only audio touch is a cheap byte copy into the PSRAM byte ring.

## Out of scope (unchanged)

- 48k ring size (2048) and HDMI height crop (264/270). A follow-up may shrink the now
  single-context ring and hand the SRAM back to video height.
- `-HdmiAudioForce` compile-forced bring-up; the persisted flash-flag store +
  long-press-STAR toggle + reboot (production plan Tasks 9/11).
- Seek / pause in HDMI mode (guard-protected but inert).
- Normal (LCD + codec) mode — untouched; the plain-DVI path stays zero-IRQ.

## Testing & acceptance

- **Host unit test** for `adpcm_byte_ring` (fill / drain / wrap / full-backpressure).
- **On-device (the real gate)** — build `-HdmiAudioForce`, flash, power-cycle:
  1. **Video realtime** — playback pacing keeps up; no slow-motion.
  2. **Underrun ≈ 0** — the `hdmi_audio_ring` `underrun` counter stays at/near zero at
     steady state (SWD peek with the probe RELEASED; the counter read halts core 0).
  3. **USB stream ring never starves** — the 8 MB PSRAM stream ring gives seconds of
     slack; confirm no stream stalls under the added 60 Hz core-1 IRQ load.
- Existing host tests (config_store, resample, hdmi_audio_ring) still pass.

## Risks

- **Core-1 IRQ latency vs USB polling** — TERC4-encode-200 + pump in a 60 Hz IRQ; the
  8 MB stream-ring slack absorbs it. Verify on-device (risk 3 above).
- **Cross-core byte ring correctness** — straightforward SPSC with barriers; proven
  template in `hdmi_audio_ring.c`.
- **NVIC enable-on-core-1 split** — standard pico-sdk per-core pattern (set handler on
  one core, enable on the servicing core).

## References

- Branch `feat/hdmi-audio`; production design
  `docs/superpowers/specs/2026-06-16-hdmi-audio-production-design.md`.
- Bring-up findings `docs/superpowers/findings/2026-06-16-hdmi-audio-bringup.md`.
- G0 SRAM sizing `docs/superpowers/findings/2026-06-16-hdmi-audio-g0-sram.md`.
- Build/flash/debug workflow: SRAM-tight flash-XIP image; after flash.ps1
  **power-cycle** to boot; SWD counter reads halt core 0 (poll sparingly, probe
  released).
