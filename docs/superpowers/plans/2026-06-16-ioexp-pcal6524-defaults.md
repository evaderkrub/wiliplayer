# FreeWili 2 IO-Expander Boot Defaults (PCAL6524) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Drive the FreeWili 2 display-side PCAL6524 IO expander to known-good values at power-up so the mic (`MIC_PWR`) and IR receiver (`IR_PWR`) come up from the movie-player firmware itself, not from floating power-on defaults.

**Architecture:** A new `platform/ioexp_pcal6524` module holds the pure pin table + bit-packing in a host-testable header (like `out_mode.h`) and the I²C glue in a `.c`. `ioexp_init()` runs once at boot, before `st7796_init()`, writing outputs-then-directions (glitch-free) to apply the faithful C port of `fw2IOExpanderDisplay::setAllDefault()`. The placeholder `mic_power.c` is repointed at the new module.

**Tech Stack:** C (Pico SDK, `hardware/i2c`), host unit tests via gcc + pytest, on-device flash via OpenOCD (`tools/build.ps1`, `tools/flash.ps1`).

**Reference (read first):** spec `docs/superpowers/specs/2026-06-15-ioexp-pcal6524-defaults-design.md`; source-of-truth `C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\rmpLib\fw2IOExpanderDisplay.cpp`.

**Golden bitmap (the whole point — every task must preserve this):**
- Output ports (reg `0x04`, 3 bytes): `0xDB, 0xFC, 0x85`
- Direction ports (reg `0x0C`, 3 bytes, 1 = input): `0x00, 0x00, 0x06`

---

## File Structure

| File | Responsibility |
|------|----------------|
| `src/platform/ioexp_pcal6524.h` (create) | `ioexp_pin_t` enum (index = bit position), pure `ioexp_pack()` + `ioexp_defaults()` (host-safe `static inline`), and the hardware API decls. |
| `src/platform/ioexp_pcal6524.c` (create) | I²C1 bring-up + `ioexp_init()` / `ioexp_set_value()` / `ioexp_commit()`. Only file with SDK deps. |
| `tests/host/ioexp_harness.c` (create) | Prints the packed default output + direction bytes (and a MIC_PWR-off variant). |
| `tests/test_ioexp.py` (create) | Compiles the harness with gcc, asserts the golden bitmap. |
| `CMakeLists.txt` (modify) | Add `ioexp_pcal6524.c` to the firmware sources. |
| `src/main.c` (modify) | Call `ioexp_init()` before `st7796_init()`. |
| `src/audio/mic_power.c` (modify) | Delegate `mic_power_enable()` to the new module. |

---

## Task 1: Pure pin table + bit-packing (host-tested)

**Files:**
- Create: `tests/test_ioexp.py`
- Create: `tests/host/ioexp_harness.c`
- Create: `src/platform/ioexp_pcal6524.h`

- [ ] **Step 1: Write the failing test**

Create `tests/test_ioexp.py`:

```python
# tests/test_ioexp.py — host test of the PCAL6524 default bit-packing.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("ioexp") / "ioexp.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "ioexp_harness.c")],
                   check=True)
    return exe

def test_default_bitmap(harness):
    out = subprocess.run([str(harness)], capture_output=True, text=True,
                         check=True).stdout.splitlines()
    # Golden bitmap from fw2IOExpanderDisplay::setAllDefault(); MIC_PWR-off
    # clears output-port-1 bit 7 (0xFC -> 0x7C), proving pack flips one pin.
    assert out == ["out db fc 85", "dir 00 00 06", "nomic db 7c 85"]
```

Create `tests/host/ioexp_harness.c`:

```c
#include <stdio.h>
#include "platform/ioexp_pcal6524.h"
int main(void) {
    uint8_t values[IOEXP_PIN_COUNT], dir[IOEXP_PIN_COUNT], out[3], dout[3];
    ioexp_defaults(values, dir);
    ioexp_pack(values, out);
    ioexp_pack(dir, dout);
    printf("out %02x %02x %02x\n", out[0], out[1], out[2]);
    printf("dir %02x %02x %02x\n", dout[0], dout[1], dout[2]);
    values[IOEXP_MIC_PWR] = 0;          // flip one pin; repack
    ioexp_pack(values, out);
    printf("nomic %02x %02x %02x\n", out[0], out[1], out[2]);
    return 0;
}
```

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m pytest tests/test_ioexp.py -v`
Expected: FAIL — gcc errors out, `platform/ioexp_pcal6524.h: No such file or directory`.

- [ ] **Step 3: Write the header (pure logic)**

Create `src/platform/ioexp_pcal6524.h`:

```c
// src/platform/ioexp_pcal6524.h — FW2 display-side PCAL6524 IO expander.
// Pure pin table + bit-packing (host-testable, like out_mode.h) plus the
// hardware driver API. Faithful to fw2IOExpanderDisplay::setAllDefault().
#ifndef IOEXP_PCAL6524_H
#define IOEXP_PCAL6524_H
#include <stdint.h>
#include <stdbool.h>

// 24 expander pins; enum index = bit position (byte = index/8, bit = index%8).
// Order/names mirror the reference fw2IOExDisplayIOpin enum.
typedef enum {
    IOEXP_HP1_EN = 0, IOEXP_UART1_RTS_DIR, IOEXP_UART1_RX_DIR, IOEXP_UART1_TX_DIR,
    IOEXP_SPI1_TX_DIR, IOEXP_SPI1_RX_DIR, IOEXP_SPI1_CS_DIR, IOEXP_SPI1_SCLK_DIR,
    IOEXP_UART1_CTS_DIR, IOEXP_V2_1, IOEXP_SCREEN_NRST, IOEXP_V1_1,
    IOEXP_HP2_EN, IOEXP_GPIO25_RP_DIR, IOEXP_I2C_PULL, IOEXP_MIC_PWR,
    IOEXP_IR_PWR, IOEXP_HOTPLUG_DET, IOEXP_MCLR, IOEXP_EXT_VREF,
    IOEXP_INT_VREF, IOEXP_P5V_VREF, IOEXP_P3V3_VREF, IOEXP_LED3,
    IOEXP_PIN_COUNT
} ioexp_pin_t;

// Pack 24 booleans LSB-first into 3 bytes (bit = pin%8, byte = pin/8). Pure.
static inline void ioexp_pack(const uint8_t flags[IOEXP_PIN_COUNT], uint8_t out[3]) {
    out[0] = out[1] = out[2] = 0;
    for (int i = 0; i < IOEXP_PIN_COUNT; i++)
        if (flags[i]) out[i / 8] |= (uint8_t)(1u << (i % 8));
}

// Fill the default output-value shadow and direction shadow (1 = input),
// faithfully matching fw2IOExpanderDisplay::setAllDefault(). Pure.
// Produces output {0xDB,0xFC,0x85}, direction {0x00,0x00,0x06}.
static inline void ioexp_defaults(uint8_t values[IOEXP_PIN_COUNT],
                                  uint8_t dir_input[IOEXP_PIN_COUNT]) {
    for (int i = 0; i < IOEXP_PIN_COUNT; i++) { values[i] = 0; dir_input[i] = 0; }
    values[IOEXP_HP1_EN] = 1;
    values[IOEXP_UART1_RTS_DIR] = 1;
    values[IOEXP_UART1_TX_DIR] = 1;
    values[IOEXP_SPI1_TX_DIR] = 1;
    values[IOEXP_SPI1_CS_DIR] = 1;
    values[IOEXP_SPI1_SCLK_DIR] = 1;
    values[IOEXP_SCREEN_NRST] = 1;          // release LCD reset
    values[IOEXP_V1_1] = 1;                  // antenna select 1
    values[IOEXP_HP2_EN] = 1;
    values[IOEXP_GPIO25_RP_DIR] = 1;
    values[IOEXP_I2C_PULL] = 1;              // enable bus pulls
    values[IOEXP_MIC_PWR] = 1;               // mic power on
    values[IOEXP_IR_PWR] = 1;                // IR receiver power on
    values[IOEXP_MCLR] = 1;                  // value set but pin is an input
    values[IOEXP_LED3] = 1;
    dir_input[IOEXP_HOTPLUG_DET] = 1;        // input
    dir_input[IOEXP_MCLR] = 1;               // input
}

// ---- Hardware driver (ioexp_pcal6524.c) ----
// Bring up I2C1 and apply the defaults: writes outputs THEN directions so a pin
// only starts driving once its direction flips (no transient on SCREEN_nRST).
// Always-on boot policy: MIC_PWR and IR_PWR are enabled here. Returns false on
// I2C NAK (pins stay inputs = pre-driver behavior); boot continues.
bool ioexp_init(void);

// Update one output pin's shadow value; call ioexp_commit() to write it out.
void ioexp_set_value(ioexp_pin_t pin, bool on);

// Re-write the 3 output ports from the current shadow. Returns false on NAK.
bool ioexp_commit(void);

#endif // IOEXP_PCAL6524_H
```

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m pytest tests/test_ioexp.py -v`
Expected: PASS (`test_default_bitmap`).

- [ ] **Step 5: Commit**

```bash
git add tests/test_ioexp.py tests/host/ioexp_harness.c src/platform/ioexp_pcal6524.h
git commit -m "test(ioexp): host-tested PCAL6524 default bitmap (db fc 85 / 00 00 06)"
```

---

## Task 2: I²C driver glue (`.c`) — compiles + links

**Files:**
- Create: `src/platform/ioexp_pcal6524.c`
- Modify: `CMakeLists.txt:29` (add source after `src/platform/board.c`)

- [ ] **Step 1: Write the driver**

Create `src/platform/ioexp_pcal6524.c`:

```c
// src/platform/ioexp_pcal6524.c — FW2 display-side PCAL6524 IO expander glue.
// Drives all 24 pins to the boot defaults in ioexp_defaults() (MIC_PWR, IR_PWR,
// SCREEN_nRST released, ...) so the mic and IR receiver come up without relying
// on the PCAL6524's floating power-on-input defaults. Port of the reference
// fw2IOExpanderDisplay. See docs/superpowers/specs/2026-06-15-ioexp-...-design.md
#include "platform/ioexp_pcal6524.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include "pico/stdlib.h"

#define IOEXP_I2C     i2c1
#define IOEXP_ADDR    0x23   // display-side expander (decimal 35)
#define REG_OUTPUT0   0x04   // output ports 0x04..0x06 (auto-increment)
#define REG_CONFIG0   0x0C   // direction ports 0x0C..0x0E (1 = input)

// Shadow of the 24 output-pin values, so set_value/commit can re-pack + rewrite.
static uint8_t s_values[IOEXP_PIN_COUNT];

// Write a 3-byte port group at `base` in one auto-increment transaction.
static bool write_ports(uint8_t base, const uint8_t bytes[3]) {
    uint8_t msg[4] = { base, bytes[0], bytes[1], bytes[2] };
    return i2c_write_blocking(IOEXP_I2C, IOEXP_ADDR, msg, 4, false) == 4;
}

void ioexp_set_value(ioexp_pin_t pin, bool on) {
    if ((unsigned)pin < IOEXP_PIN_COUNT) s_values[pin] = on ? 1 : 0;
}

bool ioexp_commit(void) {
    uint8_t packed[3];
    ioexp_pack(s_values, packed);
    bool ok = write_ports(REG_OUTPUT0, packed);
    if (!ok) DIAG("ioexp: output write NAK (0x%02x)\n", IOEXP_ADDR);
    return ok;
}

bool ioexp_init(void) {
    // Bring up I2C1 (idempotent with the codec's later i2c_init).
    gpio_set_function(PIN_I2C1_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C1_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C1_SDA);
    gpio_pull_up(PIN_I2C1_SCL);
    i2c_init(IOEXP_I2C, 400 * 1000);

    uint8_t dir_input[IOEXP_PIN_COUNT], out[3], dir[3];
    ioexp_defaults(s_values, dir_input);
    ioexp_pack(s_values, out);
    ioexp_pack(dir_input, dir);

    // Outputs FIRST, then directions: glitch-free (the pin starts driving the
    // already-latched value the moment its direction flips to output).
    bool ok = write_ports(REG_OUTPUT0, out);
    ok = write_ports(REG_CONFIG0, dir) && ok;

    DIAG("ioexp: init %s out=%02x%02x%02x dir=%02x%02x%02x\n",
         ok ? "ok" : "FAILED", out[0], out[1], out[2], dir[0], dir[1], dir[2]);
    return ok;
}
```

- [ ] **Step 2: Add the source to the build**

In `CMakeLists.txt`, in the `add_executable(movieplayer ...)` list, add a line right after `src/platform/board.c` (currently line 27):

```cmake
    src/platform/board.c
    src/platform/ioexp_pcal6524.c
    src/platform/charger_bq25896.c
```

- [ ] **Step 3: Build to verify it compiles and links**

Run: `./tools/build.ps1`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2` (no warnings/errors for `ioexp_pcal6524.c`).

- [ ] **Step 4: Re-run host tests (ensure nothing regressed)**

Run: `python -m pytest tests/test_ioexp.py -v`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add src/platform/ioexp_pcal6524.c CMakeLists.txt
git commit -m "feat(ioexp): PCAL6524 driver (I2C1, outputs-then-directions)"
```

---

## Task 3: Wire into boot + retire the placeholder

**Files:**
- Modify: `src/main.c:7` (include) and `src/main.c:28` (call before `st7796_init()`)
- Modify: `src/audio/mic_power.c` (whole file — delegate to the module)

- [ ] **Step 1: Include the module and call `ioexp_init()` before the LCD**

In `src/main.c`, add the include alongside the other display/platform includes (after line 7, `#include "display/hstx_dvi.h"`):

```c
#include "display/hstx_dvi.h"
#include "platform/ioexp_pcal6524.h"
```

Then insert the init call immediately before `st7796_init();`. The block becomes:

```c
    board_init();
    DIAG("FreeWili movie player: boot (stage 4)\n");
    DIAG("clk_sys=%u kHz\n", (unsigned)(clock_get_hz(clk_sys) / 1000));

    ioexp_init();   // PCAL6524 defaults: MIC_PWR + IR_PWR on, SCREEN_nRST released
    st7796_init();
```

- [ ] **Step 2: Repoint `mic_power.c` at the module**

Replace the entire contents of `src/audio/mic_power.c` with:

```c
// src/audio/mic_power.c — MIC_PWR via the FW2 display IO expander.
// Boot-time ioexp_init() already enables MIC_PWR (always-on policy); this hook
// lets mic.c (re-)assert or drop it dynamically through the same expander.
#include "audio/mic_power.h"
#include "platform/ioexp_pcal6524.h"

void mic_power_enable(bool on) {
    ioexp_set_value(IOEXP_MIC_PWR, on);
    ioexp_commit();
}
```

- [ ] **Step 3: Build to verify**

Run: `./tools/build.ps1`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2`.

- [ ] **Step 4: Commit**

```bash
git add src/main.c src/audio/mic_power.c
git commit -m "feat(ioexp): apply expander defaults at boot; mic_power via module"
```

---

## Task 4: On-device validation (hardware-in-the-loop)

> Per `hardware-test-signaling`: beep/announce and wait for the user's OK before each capture; per `freewili-dev-workflow`, have the user replug the CMSIS-DAP debug USB before flashing (it wedges with "CMD_INFO failed"). If RTT goes silent, confirm fresh firmware via SWD (`verify_image`, `reg pc`) before trusting any on-device symptom.

**Files:** none (validation only).

- [ ] **Step 1: Flash the firmware**

Ask the user to replug the debug USB, then run: `./tools/flash.ps1`
Expected: `** Verified OK **` and `** Resetting Target **` (clean program; no "CMD_INFO failed").

- [ ] **Step 2: Gate G1 — LCD regression**

Confirm with the user: the LCD still lights and shows the home screen / a video frame. This proves the explicit `SCREEN_nRST` drive + the `ioexp_init()`-before-`st7796_init()` reorder did not hold the panel in reset.
Expected: screen works exactly as before. If blank → suspect the bitmap/`SCREEN_nRST` bit or write order; check the `ioexp: init ...` DIAG line reads `out=dbfc85 dir=000006`.

- [ ] **Step 3: Gate G2 — mic + IR on baked-in defaults**

With no side-loaded code: have the user (a) press remote keys and confirm the player responds (IR receiver powered via `IR_PWR`), and (b) enable karaoke and confirm the mic sings (mic powered via `MIC_PWR`).
Expected: both work. The `ioexp: init ok out=dbfc85 dir=000006` DIAG line confirms the writes ACKed.

- [ ] **Step 4: Record the result**

Note the G1/G2 outcome in the commit / findings. If both pass, the feature is complete.

```bash
git commit --allow-empty -m "test(ioexp): G1 LCD + G2 mic/IR validated on-device"
```

---

## Self-Review

**Spec coverage:**
- Module `ioexp_pcal6524.{c,h}` with named pins + `init`/`set_value`/`commit` → Tasks 1–2. ✓
- Golden bitmap `{0xDB,0xFC,0x85}` / `{0x00,0x00,0x06}` host-tested → Task 1. ✓
- Outputs-then-directions glitch-free order → Task 2 (`ioexp_init`). ✓
- Graceful I²C-NAK failure (pins stay inputs) → Task 2 (`write_ports` returns false, boot continues). ✓
- `ioexp_init()` before `st7796_init()` → Task 3 Step 1. ✓
- Retire `mic_power.c` no-op, delegate to module, always-on policy → Task 3 Step 2. ✓
- On-device G1 (LCD regression) + G2 (mic/IR) → Task 4. ✓

**Placeholder scan:** No TBD/TODO/"handle errors"; every code step shows complete content. ✓

**Type consistency:** `ioexp_pin_t`, `ioexp_pack(flags[24], out[3])`, `ioexp_defaults(values[24], dir_input[24])`, `ioexp_init/set_value/commit`, `IOEXP_PIN_COUNT`, `IOEXP_MIC_PWR` used identically across header, `.c`, harness, and `mic_power.c`. ✓
