# HDMI Data-Island Audio — Feasibility Spike

**Date:** 2026-06-15
**Status:** Design approved, ready for implementation plan
**Type:** Feasibility spike (de-risk before full feature design)

## Goal

Support **audio out of the DVI/HDMI connector** so a TV plugged into the player
shows the picture *and* plays the movie's sound through its own speakers, over a
single cable. In this mode no other audio output is needed.

This document specifies a **feasibility spike only**. It proves the hardware path
works on this board and measures its cost, so the real feature design can be
written with facts instead of guesses. The spike is intentionally standalone and
is **not** wired into the player.

## Background

Today the player emits **plain DVI** — video pixels and TMDS control (sync)
symbols only, no audio. Audio reaches the user through the onboard NAU88C10 codec
(speaker / headphone). Key facts about the current implementation:

- **Video:** `src/display/hstx_dvi.c` — 640×480p60, 25.2 MHz pixel clock derived
  from a 126 MHz HSTX clock (clk_sys = 252 MHz). Uses a **zero-IRQ static
  baked-command DMA** architecture: the HSTX command buffer is built once per
  file and looped forever by a chained DMA, with borders *generated* by HSTX
  commands to save SRAM. MODE_RGB565 TMDS encoding via `hstx_ctrl_hw->expand_tmds`.
  Pins GPIO 12–19, with an odd/even polarity fix.
- **Audio:** `src/audio/` — 16 kHz mono IMA-ADPCM decoded into a 16 KB ring,
  played via I2S (PIO0 SM0) into the NAU88C10 codec. Ping-pong DMA.
- **Cores:** Core 0 = MJPEG video decode + ADPCM feed + IR/UI; Core 1 = USB host
  / FatFs streaming. Audio sample counter is the A/V master clock.
- **HDMI audio support: absent.** No TERC4, no data islands, no guard bands, no
  audio sample/clock-regeneration packets.

To put audio on the connector the board must speak **HDMI**, not DVI: audio is
carried in **TERC4-encoded data islands** injected into the blanking intervals,
clocked to a continuous audio sample rate, with the mandatory guard bands and
ACR (audio clock regeneration) packets.

## Prior art: PicoHDMI

`fliperama86/pico_hdmi` ("PicoHDMI", **Unlicense / public domain**) is a strong
match for this board:

- **HSTX-native, RP2350-only** — same peripheral we already drive.
- **640×480 @ 25.2 MHz pixel clock is its default mode**, and it supports a
  **252 MHz sysclock** (our exact clock; ~1600 CPU cycles per h-blank).
- **HDMI audio via TERC4 data islands**, 48 kHz stereo default (also 32 / 44.1 /
  88.2 / 96 / 176.4 / 192 kHz), ACR N/CTS per HDMI spec tables.
- **Lock-free data-island queue** for posting audio packets from another core —
  a natural fit for our core split.
- Public-domain license means we can vendor and adapt it freely.

**The central unknown (why we spike):** PicoHDMI uses a **scanline-callback +
double-buffered DMA** model, where a per-scanline callback (running in h-blank)
feeds pre-computed data into the DMA buffer. This is a departure from our
**zero-IRQ static command buffer**. Adopting it likely means giving up the static
design and taking on a per-scanline callback that **competes with MJPEG decode
for core-0 CPU**. PicoHDMI's own docs warn the callback budget is tight
(~800 cycles at 126 MHz; a 320→640 pixel double alone can cost ~400–600). At our
252 MHz the budget roughly doubles, but whether decode + callback truly coexist
is exactly what the spike must measure.

## Operating model (decided)

HDMI audio mode is **mutually exclusive with the on-device LCD**:

- **Normal mode:** LCD + codec audio. Today's behavior, untouched.
- **HDMI mode:** HSTX video + HDMI data-island audio; **LCD off, codec off**.

Disabling the LCD in HDMI mode is deliberate: not pushing the framebuffer over
SPI to the ST7796 frees core-0 cycles and DMA — the same headroom the PicoHDMI
callback needs. The spike does not initialize the LCD or codec at all.

## Spike scope — what it builds

A **standalone firmware target** (its own `main`, separate from the player; not
linked into normal playback):

1. **Vendor PicoHDMI** (`fliperama86/pico_hdmi`, Unlicense) into the tree and
   build it for this board.
2. **Bring up HDMI** at 640×480@60, **252 MHz sysclock**, on our **GPIO 12–19**
   pinout, applying our known odd/even polarity arrangement.
3. **Video proof:** display a **static color-bar test pattern** from a
   framebuffer — confirms video works through PicoHDMI's scanline-callback model
   on our pins/polarity.
4. **Audio proof:** emit a **continuous 440 Hz test tone**, 48 kHz stereo, via the
   TERC4 data-island audio path.
5. **Instrument the scanline callback** (SWD PC-sampling / cycle counting) to
   measure **worst-case cycles per line** and headroom at 252 MHz.

## Success criteria — the questions the spike answers

- ✅ A TV connected to the player's display connector **shows the test pattern
  AND plays the tone** (confirms HDMI signalling + audio data islands work on
  this physical hardware).
- ✅ We have a **measured CPU cost** for the scanline callback, enough to judge
  whether MJPEG decode + this callback can coexist on core 0.
- ✅ **252 MHz is confirmed workable**, leaving the rest of the system clocking
  undisturbed (or we learn what must change).
- ✅ PicoHDMI's **DMA / PIO / HSTX resource claims** are mapped against what
  `audio.c` and `hstx_dvi.c` already claim, surfacing any channel/SM conflicts.

## Out of scope (deferred to the real feature design, post-spike)

- Real movie audio over HDMI (the spike uses a synthetic tone).
- 16 kHz → 48 kHz resampling and mono → stereo conversion.
- HDMI sink hot-plug detection / EDID parsing.
- Switching the codec and LCD off/on as a runtime mode.
- Any integration with the player, seek, karaoke, or A/V sync.
- Replacing the production zero-IRQ DVI path. (The spike informs whether the real
  feature reuses PicoHDMI wholesale or borrows just its data-island encoder.)

## Validation

- **Setup:** FreeWili → HDMI cable → a TV with a built-in speaker.
- **Pass:** picture (color bars) visible **and** the 440 Hz tone audible.
- **Workflow:** existing build / flash / RTT workflow for bring-up; **SWD
  PC-sampling** for the callback CPU measurement (no UART on this board).
- **Risk note:** a DVI-only monitor would show the picture but silently discard
  the audio islands — validation must use the HDMI TV with a speaker.

## Decision after the spike

With the measured callback cost, confirmed clocking, and resource-conflict map in
hand, the follow-on design chooses between:

- **Reuse PicoHDMI wholesale** (replace the static DVI scanout with PicoHDMI's
  scanline-callback model), or
- **Borrow only its TERC4 data-island encoder** and graft audio islands into our
  existing zero-IRQ command buffer.

That decision is explicitly *not* made here — it depends on the spike's numbers.
