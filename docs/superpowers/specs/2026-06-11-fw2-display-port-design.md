# FreeWili 2 Display Bring-Up — C-then-A Port Design

**Date:** 2026-06-11
**Status:** Approved
**Scope:** Display bring-up only. PSRAM, DMA blits, TE sync, touch, and video playback are out of scope.

## Goal

The movieplayer repo's own C driver (`src/display/st7796.c`) drawing a test pattern on the
FreeWili 2 display processor's 480×320 panel, flashed over SWD to the processor's flash.

## Background

- Prior bring-up attempts on FreeWili 2 failed; we suspected a missing LCD reset (RESX).
- A known-working display test project exists at
  `C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\testprojects\display`.
  It ran on a Pico 2 dev rig (Screen_nRST on GPIO 12, backlight on GPIO 18), **not** on
  FreeWili 2 — but its driver (`rmpLib/st7789.cpp`, built with `WILI_TWO_DISPLAY`) defaults
  to the FreeWili 2 display-processor pinout.
- This FreeWili 2 unit's display is **known good** — it works under other firmware. This is
  a pure software port, not hardware debugging.

## Hardware facts (from `FW2Display_pin_definitions.h`, authored 2026-01-30)

| Signal | GPIO | Note |
|---|---|---|
| LCD_DC | 8 | shared concern: radio MISO historically wired here |
| LCD_CS | 9 | active low |
| LCD_SCLK | 10 | SPI1 SCK |
| LCD_MOSI | 11 | SPI1 TX |
| Backlight EN | 25 | plain on/off in the working driver (PWM disabled there) |
| LCD_TE | 33 | unused for now |
| LORA_SPI_CS | 23 | must be held HIGH so the radio never drives shared lines |
| SRAMD_CS (PSRAM) | 47 | out of scope |

**There is no LCD reset GPIO on FreeWili 2.** GPIO 12 there is `DVI_CLK_N`. The panel's
RESX is handled in hardware; the driver must rely on SWRESET (0x01) only.

Display controller: ST7789-class, 480×320, SPI1 at clk_sys/2 (~100 MHz with the 200 MHz
overclock), RGB565, byte-swapped (big-endian) pixel data on the wire.

## Phase C — prove the known-good code on FW2 hardware

1. **Vendor a snapshot** of the working test project into this repo under
   `experiments/fw2ref/`, preserving relative layout so `../../rmpLib` includes resolve:
   - `experiments/fw2ref/testprojects/display/` (main.cpp, CMakeLists.txt, pin stub header)
   - `experiments/fw2ref/rmpLib/` (st7789.cpp/.hpp, rpGPIO, rpCanvas, rpDMA, rpTimer,
     rpLoopTime, rpI2C, rpNeoPixel, rpPIO, rpPWM, pimoroni_common.hpp, and any headers they pull in)
   - `experiments/fw2ref/FW2Display_pin_definitions.h` and
     `experiments/fw2ref/FreeWilliMain_pin_definitions.h`
   The master Dropbox repo is never modified.
2. **Minimal tweaks to the copy's `main.cpp` only:** remove dev-rig-only code — cap-touch
   I2C init/bus-scan (hang risk on floating pins), NeoPixels, haptic, and the GPIO 12
   reset pulse (meaningless on FW2). Keep: 200 MHz clock + `clk_peri` re-source, screen
   pin assignment (already FW2-correct), init, and the rectangles/lines/ms-counter loop.
   Additionally hold LORA_SPI_CS (GPIO 23) high before display init.
3. **Build** out-of-tree to `C:\buildfiles\fw2ref` with the `.pico-sdk` 2.2.0 toolchain
   (same settings as the project's own CMakeLists: `PICO_PLATFORM=rp2350`, `PICO_BOARD=pico2`).
4. **Flash** the ELF via `tools/flash.ps1` (parameterized ELF path), CMSIS-DAP SWD → flash.
   This overwrites the display processor's stock firmware (recoverable by reflashing stock).

**Success gate C:** random rectangles + moving white lines + ms counter visible on the
FW2 panel. Any failure here is environmental (SWD target, build config, power), not
driver logic — debug that before writing any port code.

## Phase A — port into the movieplayer driver

1. **`src/platform/board.h`:** restore FW2 pinout — backlight → GPIO 25, delete
   `PIN_LCD_RST`, TE → GPIO 33, add `PIN_LORA_CS` 23. DC/CS/SCLK/MOSI stay 8/9/10/11.
2. **`src/platform/board.c`:** keep 200 MHz overclock + `clk_peri` re-source from
   `clk_sys` (proven critical for SPI1). Init `PIN_LORA_CS` as output, driven HIGH.
   Backlight as plain GPIO on/off, exactly like the reference (PWM restored in a later
   phase — one fewer variable).
3. **`src/display/st7796.c`:** remove the hardware-reset pulse. Make the init sequence
   byte-for-byte the reference path that actually executes at 480x320:
   - SWRESET (0x01), 300 ms delay
   - TEON (0x35)
   - COLMOD (0x3A) = 0x05 (RGB565)
   - INVON (0x21)
   - SLPOUT (0x11), then DISPON (0x29), 200 ms delay
   - CASET (0x2A) = 0..479, RASET (0x2B) = 0..319, MADCTL (0x36) = 0x2C
   - push one cleared frame, 100 ms delay, backlight on
   Keep the blocking-SPI full-frame blit; DMA is a later phase.

   > **Correction (2026-06-11, after Gate C passed):** this spec originally listed a
   > power/porch/gamma block (PORCTRL/GCTRL/VCOMS/LCMCTRL/VDVVRHEN/VRHS/VDVS/FRCTRL2/
   > PWCTRL1/GMCTRP1/GMCTRN1) based on a misreading of the reference. In
   > `st7789.cpp` that block is commented out for 480x320 and the 320x240 block is
   > size-gated off, so the code proven on hardware at Gate C sends NO power/gamma
   > commands. The reference's `mySleepa(n)` also sleeps `2n` ms, so the proven
   > delays are 300/200/100 ms, not 150/100/50. The minimal sequence above is
   > authoritative; the earlier black screen is attributed to the missing clk_peri
   > re-source, not the init sequence.
4. **CMakeLists.txt:** unchanged (flash binary, `rp2350`/`pico2` — same as the working
   project builds with).
5. **`src/main.c`:** test pattern stays as-is.

**Success gate A:** same test pattern rendered by our clean C driver on the FW2 panel.
If A fails while C's binary works on the same board, bisect the diff between the two
drivers — a working baseline on identical hardware makes this mechanical.

## Verification

Visual at both gates (user confirms the panel shows the pattern). Fallback diagnostic:
the pin-walk helper (`docs/main_pinwalk.c.bak`) drives each LCD line for metering at the
panel connector. No automated tests for this phase; hardware-in-the-loop only.

## Implementation process

Plan written with the writing-plans skill; execution via subagent-driven development per
standing user preference.
