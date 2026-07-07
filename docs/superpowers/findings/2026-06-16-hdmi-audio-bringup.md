# HDMI-Audio Production — On-Device Bring-Up Findings

**Date:** 2026-06-16
**Branch:** `feat/hdmi-audio` (NOT merged)
**Build under test:** forced-HDMI bring-up variant — `tools/build.ps1 -HdmiAudioForce` then `tools/flash.ps1`
**Hardware:** FreeWili 2 → HDMI → TV with speaker; CMSIS-DAP probe `E664B495074CA133`.

## Bottom line

**The feature works end-to-end on the real TV: a movie auto-plays its VIDEO and its
own AUDIO over HDMI.** The hard, uncertain part (island scanout + TERC4 framing accepted
by the sink, real movie audio resampled and delivered through data islands) is PROVEN on
hardware. Two **quality** defects remain, both rooted in core-0 overload, with a known
fix (offload audio to core 1). This was a clean stopping point chosen to avoid further
half-blind late-night iteration.

## What was built to get here (all committed)

Tasks 1–12 of the plan (`docs/superpowers/plans/2026-06-16-hdmi-audio-production.md`),
adapted for a **forced** first bring-up (`HDMI_AUDIO_FORCE` compile flag forces HDMI mode;
the persisted flash-flag + long-press-STAR toggle, plan Tasks 9/11, are deferred). The
island scanout + VSYNC-first reorder + per-frame refresh IRQ + the 16k→48k×3 resampler +
SPSC ring + decode→resample→ring pump + boot-branch + SRAM union all landed and the
forced build links within the **512 KB** RAM budget (note: 512 KB, NOT 520 — the top
8 KB are the SCRATCH_X/Y banks).

## Bugs found and fixed ON DEVICE (each was a hard lockup or hang; SWD-diagnosed)

1. **`audio_stop()` bus-fault → core-0 lockup (commit fde2f09).** HDMI mode skips
   `audio_init()`, so `dma_ch[]={-1,-1}`. The playback path calls `audio_stop()`, which
   ran `dma_channel_is_busy(-1)` → access to `dma_hw->ch[-1]` = **0x4FFFFFC0** → precise
   bus fault → HardFault → lockup (PC=0xeffffffe). HDMI stayed locked-but-black because
   the chained scanout DMA runs without the CPU. Fix: the established `if (dma_ch[0]<0)
   return;` guard on `audio_stop/start_tone/stream_start/go/pause/resume`.
   **Diagnosis recipe that worked:** read CFSR (0xE000ED28), HFSR (0xE000ED2C), BFAR
   (0xE000ED38); recover the faulting PC from the stacked exception frame at MSP (SP+0x18);
   `addr2line` it.

2. **`st7796` (LCD) hang on a disabled SPI (commit 6896146).** HDMI mode skips
   `st7796_init()` (SPI never enabled), but the buffering/OSD paint path still called
   `st7796_paint_bars`/`draw_text`. On a disabled PL022, `spi_write_blocking` fills the
   8-deep TX FIFO then spins forever waiting for space → core-0 hang in `spi_write_blocking`.
   Fix: an `s_inited` flag; every public `st7796_*` output entry no-ops until
   `st7796_init()` runs.

3. **The player boots to an LCD home screen (commit 6896146).** `player_loop` calls
   `home_run()` (file browser, LCD-only) and blocks on remote input — invisible over HDMI.
   Fix: in HDMI mode, **auto-play the first movie** (`movie=0`, after waiting for
   `g_source.list_count>0`) instead of `home_run()`.

4. **Audio feed reservation could never pass (commit 6896146).** `feed_audio` reserved
   `chunk*6` ring frames before pumping; with `HDMI_FEED_CHUNK=256` that's 1536 > the
   1024-frame ring → never feeds. Fix: `HDMI_FEED_CHUNK=128` (768 ≤ ring−1) + a
   `_Static_assert`.

5. **Arena-tail ring aliasing corrupted the scanout (commit f201698 reverts it).** An
   attempt to put a big ring in the arena tail "for free" was WRONG: in HDMI mode the
   **whole** arena (including the tail) is the live island command buffer. Overwriting it
   dropped HDMI lock periodically. The ring MUST be its own buffer.

## The two remaining defects (both = core-0 overload)

In **normal** mode the codec plays audio in hardware (I2S DMA, ~0 CPU). In **HDMI** mode
core 0 does ALL audio work itself: the per-frame island **refresh** (~8.3%/frame), the
**pump** (ADPCM-decode + ×3 resample per record), and **spins in `feed_audio`** waiting
for the small ring to drain. On top of MJPEG decode this:

- **Slows video below realtime** (decode starved). The 1 s FWMV audio lead makes it worse:
  the player reads audio far ahead, fills the small ring, then busy-waits instead of
  decoding.
- **Leaves the audio crackly.** Measured ring underrun: **~34% at a 1024-frame ring,
  ~20% at 2048**. The effective MJPEG inter-frame decode gap is ~50 ms, and the ring
  can't be made big enough in the remaining ~7.8 KB SRAM to bridge it (a power-of-two
  4096-frame ring won't fit; the island buffer + the normal-only-buffer union floor cap
  how far the HDMI height can be cropped to reclaim SRAM — current crop is 270→264).

SWD method note: **reading counters halts core 0 for ~1–2 s each time**, which itself
freezes video and silences audio — so poll sparingly and judge steady state with the
probe released, not while halting.

## Recommended next step (fresh session): offload audio to core 1

The spike findings already called this: **move the refresh IRQ (and ideally the pump) off
core 0 onto core 1.** Core 1 currently runs `source_run` (USB host/FatFs producer);
handing it `DMA_IRQ_0` + the pump needs care (USB-poll headroom, the SPSC ring stays
core-0-producer/…-consumer or flips). Also worth fixing the `feed_audio` busy-wait: stage
the 1 s audio lead as cheap **ADPCM bytes** (like normal mode's 16 KB `astream_ring`) and
pump→ring just-in-time, so the player never spins. With audio off the decode core, both
the slow-video and the crackle should resolve, and the ring can stay small.

## State of the tree

- 16 commits on `feat/hdmi-audio`; spec + plan + G0 + this doc under `docs/superpowers/`.
- 112 host tests green. Normal-mode build links and is behavior-unchanged (the audio/LCD
  guards only trip when uninitialized, which never happens in normal mode).
- The board is flash-resident on the forced-HDMI build (video + crackly audio + slow).
  Reflash the normal player with `tools/build.ps1` (no `-HdmiAudioForce`) + `tools/flash.ps1`.
- Deferred to the real (non-forced) feature: flash-flag + long-press-STAR toggle (plan
  Tasks 9/11), and the core-1 audio offload above.
