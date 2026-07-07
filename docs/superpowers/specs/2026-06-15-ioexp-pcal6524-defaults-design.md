# FreeWili 2 IO-Expander Boot Defaults (PCAL6524) — Design

**Date:** 2026-06-15
**Branch:** `feat/ioexp-defaults` (off `main`)
**Reference:** `C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\rmpLib\fw2IOExpanderDisplay.{h,cpp}`

## Goal

Drive the FreeWili 2 **display-side IO expander** to known-good values at power-up so
the **mic** (`MIC_PWR`) and **IR receiver** (`IR_PWR`) are enabled by the movie-player
firmware itself — not by side-loaded code, and not by relying on floating power-on
defaults. Replicate the reference `fw2IOExpanderDisplay::setAllDefault()` faithfully.

## Background / current state

- The part is an **NXP PCAL6524** (24-bit I²C IO expander) at address **0x23 (35)** on
  **I²C1** (GPIO `PIN_I2C1_SDA`/`PIN_I2C1_SCL`, shared with the NAU88C10 codec).
- **The movie player never writes this expander today.** `src/audio/mic_power.c` is a
  no-op (`MIC_POWER_DRIVE 0`); `board.c` does not touch it. The mic, IR receiver, and the
  LCD's `SCREEN_nRST` all currently work only because the **PCAL6524 powers up with all
  24 pins as inputs**, and board pull resistors leave those nets in a usable state.
- The user previously proved the correct expander settings by side-loading separate code.
  This feature bakes those settings in as power-up defaults.

## Key constraint (why a full faithful port, not a minimal poke)

PCAL6524 power-on default = **all pins are inputs (high-Z)**. The instant we flip a port
from input to output, **every pin in that port actively drives its latched output value**.
So we cannot safely drive only `MIC_PWR`/`IR_PWR` — we must define all 24 pins, exactly as
the reference `setAllDefault()` does (otherwise e.g. `SCREEN_nRST`, which shares a port,
could be driven low and hold the LCD in reset).

## Design

### 1. New module `src/platform/ioexp_pcal6524.{c,h}`

A C port of the reference's shadow-register model — named pins, not magic bytes (the same
expander will be reused later for HDMI `HOTPLUG_DET` sensing):

- `enum ioexp_pin` — the 24 pins in the reference enum order; **enum index = bit position**
  (byte = index / 8, bit = index % 8). Names mirror `fw2IOExDisplayIOpin`.
- `bool ioexp_init(void)` — brings up I²C1 (400 kHz, matching the codec), loads the default
  shadow, and writes **outputs first, then directions**. Returns `false` on I²C NAK.
  - **Write order is outputs-then-directions** so the transition is glitch-free: writing
    the output register while a pin is still an input only latches the value (no pin
    activity); the pin starts driving the *already-correct* value the moment its direction
    flips to output. (Writing directions first could transiently drive default-high pins.)
  - **Graceful failure:** if the expander does not ACK, pins remain inputs — i.e. exactly
    today's working behavior. `ioexp_init` logs via `DIAG` and returns `false`; boot
    continues.
- `void ioexp_set_value(ioexp_pin pin, bool on)` + `bool ioexp_commit(void)` — update the
  shadow and re-write the output ports. For future dynamic use (mic toggling, hotplug).

I²C register convention (per the reference / PCAL6524 auto-increment): write the starting
register byte followed by 3 data bytes in one transaction
(`i2c_write_blocking(i2c1, 0x23, {reg, b0, b1, b2}, 4, false)`).

Relevant PCAL6524 registers:
- Output ports: `0x04, 0x05, 0x06` (write base `0x04`, 3 bytes, auto-increment)
- Config/direction ports: `0x0C, 0x0D, 0x0E` (write base `0x0C`, 3 bytes); **1 = input**

### 2. Default bitmap (golden output, derived from `setAllDefault`)

The pure bit-packing from the pin table must produce exactly these bytes — this is the
host-tested unit (mirrors the repo's pattern of host-testing pure logic like `out_mode`,
`seek_tier`):

| Port group | Register base | Bytes |
|------------|---------------|-------|
| **Output** | `0x04` | `0xDB, 0xFC, 0x85` |
| **Direction** (1 = input) | `0x0C` | `0x00, 0x00, 0x06` |

Output decode (true = high):
- Byte0 `0xDB`: HP1_EN, UART1_RTS_DIR, UART1_TX_DIR, SPI1_TX_DIR, SPI1_CS_DIR, SPI1_SCLK_DIR = 1; UART1_RX_DIR, SPI1_RX_DIR = 0.
- Byte1 `0xFC`: SCREEN_nRST, V1_1, HP2_EN, GPIO25_RP_DIR, I2C_PULL, **MIC_PWR** = 1; UART1_CTS_DIR, V2_1 = 0.
- Byte2 `0x85`: **IR_PWR**, MCLR, LED3 = 1; HOTPLUG_DET, EXT_VREF, INT_VREF, P5V_VREF, P3V3_VREF = 0.

Direction decode: all outputs except **HOTPLUG_DET** (pin 17) and **MCLR** (pin 18), which
are inputs → byte2 = `0x06`.

No internal pull-up/down registers are written (the reference Display `setAllDefault`
configures none; `I2C_PULL` is itself an *output pin* set high, included in the output
bytes above).

### 3. Init ordering (`src/main.c`)

Insert `ioexp_init()` **before `st7796_init()`**:

```
board_init();
ioexp_init();        // NEW: drive expander defaults (SCREEN_nRST released, MIC_PWR, IR_PWR)
st7796_init();
audio_init();        // codec_nau88c10_init still does its own i2c_init (idempotent)
mic_init();
...
```

Rationale: the expander gates `SCREEN_nRST`. Driving it before LCD bring-up releases the
panel reset explicitly instead of relying on the floating-input default. `ioexp_init`
brings up I²C1 itself; the codec's later `i2c_init(i2c1, ...)` is harmlessly idempotent.
`SCREEN_nRST` is held **high** (no reset pulse) to match current working behavior.

### 4. Retire the placeholder

Replace `src/audio/mic_power.c`'s no-op read-modify-write:
`mic_power_enable(on)` → `ioexp_set_value(IOEXP_MIC_PWR, on); ioexp_commit();`.
Power policy is **always-on at boot** (set by `ioexp_init`), so `mic.c`'s existing
`mic_power_enable(true)` at mic start merely re-asserts — harmless, and now real.
`mic_power.h` keeps its current one-function API.

## Testing

### Host-tested (pure logic)
- Build the default shadow from the pin table; assert the packed output bytes ==
  `{0xDB, 0xFC, 0x85}` and direction bytes == `{0x00, 0x00, 0x06}`.
- `ioexp_set_value` + re-pack flips exactly the expected bit.

### On-device gates (hardware-in-the-loop — needs the user + remote/mic)
- **G1 — Regression:** LCD still displays a frame (proves explicit `SCREEN_nRST` drive +
  the `ioexp_init`-before-`st7796_init` reorder did not break the panel).
- **G2 — Feature:** with no side-loaded code, the **mic** works (karaoke sings) **and** the
  **IR remote** controls the player — both on the baked-in expander defaults.

## Cost / risk

- **SRAM/flash:** negligible (~24-byte shadow + small module).
- **Primary risk:** a bitmap or init-order error that drives `SCREEN_nRST` low and blanks
  the LCD. Mitigated by the host-tested golden bitmap, outputs-before-directions ordering,
  and G1.
- The user already validated these exact settings via side-loaded code, so the hardware
  behavior is known-good; risk is confined to the port's correctness.

## Out of scope

- Dynamic per-feature power gating beyond the always-on default (the `set_value`/`commit`
  API is provided but the boot policy is always-on).
- HDMI `HOTPLUG_DET` reads / the main-side expander (`fw2IOExpanderMain`) — future work.
- Any LCD hardware-reset pulse via `SCREEN_nRST` (kept released, matching today).
