# FreeWili 2 Display Bring-Up (C-then-A) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Get a test pattern on the FreeWili 2 display processor's 480×320 panel — first by running the known-good reference test project on it (Phase C), then from this repo's own clean C driver (Phase A).

**Architecture:** Phase C vendors a snapshot of the proven `testprojects/display` + `rmpLib/st7789.cpp` C++ code into `experiments/fw2ref/` (preserving relative include layout), trims dev-rig-only peripherals, and flashes it over SWD to prove the hardware path. Phase A then makes `src/display/st7796.c` byte-for-byte equivalent to the proven init sequence with FreeWili 2 pins (no LCD reset GPIO exists — SWRESET only).

**Tech Stack:** Pico SDK 2.2.0 (`%USERPROFILE%\.pico-sdk`), RP2350, hardware SPI1 @ clk_sys/2, CMake/Ninja, OpenOCD + CMSIS-DAP (SWD → flash).

**Spec:** `docs/superpowers/specs/2026-06-11-fw2-display-port-design.md`

**Hardware facts the engineer must know:**
- FreeWili 2 display processor LCD pins: DC=GPIO8, CS=GPIO9, SCLK=GPIO10 (SPI1 SCK), MOSI=GPIO11 (SPI1 TX), backlight=GPIO25 (plain on/off), TE=GPIO33 (unused), LoRa radio CS=GPIO23 (must be parked HIGH).
- **There is NO LCD reset GPIO on FreeWili 2.** GPIO12 there is `DVI_CLK_N`. The panel's RESX is handled in hardware. Never add a reset pulse.
- Source of truth: `C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\FW2Display_pin_definitions.h`. The master Dropbox repo is READ-ONLY for this work — never modify anything under `C:\~prj\Dropbox\FreeWilli\`.
- Two tasks end in a **hardware verification gate**: the user must visually confirm the panel. STOP and ask the user; do not claim success without their confirmation.

---

### Task 1: Checkpoint-commit the current Pico 2 working tree

The working tree has uncommitted Pico-2-era changes to files Phase A will rewrite. Commit them first so Phase A diffs are clean and the Pico 2 state stays recoverable.

**Files:**
- Modify: none (git only)

- [ ] **Step 1: Confirm what is uncommitted**

Run: `git -C C:\~prj\Dropbox\vibeProjects\movieplayer status --short`
Expected: modified `CMakeLists.txt`, `src/display/st7796.c`, `src/platform/board.c`, `src/platform/board.h`, `tools/build.ps1`, `tools/flash.ps1`; untracked `docs/main_pinwalk.c.bak`.

- [ ] **Step 2: Commit everything as a checkpoint**

```powershell
git -C C:\~prj\Dropbox\vibeProjects\movieplayer add -A
git -C C:\~prj\Dropbox\vibeProjects\movieplayer commit -m @'
checkpoint: Pico 2 dev-board bring-up state before FreeWili 2 port

Working hardware-SPI1 driver state targeting the Pico 2 rig (RST=G12, BL=G18).
Committed as-is so the FW2 port diffs cleanly against it.

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

Run: `git -C C:\~prj\Dropbox\vibeProjects\movieplayer status --short`
Expected: empty output (clean tree).

---

### Task 2: Vendor the reference project snapshot into `experiments/fw2ref/`

Copy the known-good code, preserving the relative layout so `../../rmpLib` and `../FW2Display_pin_definitions.h` includes resolve identically.

**Files:**
- Create: `experiments/fw2ref/rmpLib/` (all `.h`/`.hpp` + 11 specific `.cpp` from the reference `rmpLib`)
- Create: `experiments/fw2ref/testprojects/display/` (main.cpp, CMakeLists.txt, displaytest_pin_def.h, pico_sdk_import.cmake)
- Create: `experiments/fw2ref/FW2Display_pin_definitions.h`, `experiments/fw2ref/FreeWilliMain_pin_definitions.h`
- Create: `experiments/fw2ref/README.md`

- [ ] **Step 1: Copy the files**

```powershell
$src  = 'C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain'
$dst  = 'C:\~prj\Dropbox\vibeProjects\movieplayer\experiments\fw2ref'
New-Item -ItemType Directory -Force "$dst\rmpLib" | Out-Null
New-Item -ItemType Directory -Force "$dst\testprojects\display" | Out-Null

# All headers from rmpLib (cheap, guarantees includes resolve) — root level only.
Copy-Item "$src\rmpLib\*.h"   "$dst\rmpLib\"
Copy-Item "$src\rmpLib\*.hpp" "$dst\rmpLib\"

# Exactly the 11 .cpp files the test project's CMakeLists compiles.
foreach ($f in 'st7789','rpGPIO','rpCanvas','rpCanvasWili8','rpDMA','rpTimer','rpLoopTime','rpI2C','rpNeoPixel','rpPIO','rpPWM') {
    Copy-Item "$src\rmpLib\$f.cpp" "$dst\rmpLib\"
}

# The test project itself (sources only — no .idea, no cmake-build-*).
foreach ($f in 'main.cpp','CMakeLists.txt','displaytest_pin_def.h','pico_sdk_import.cmake') {
    Copy-Item "$src\testprojects\display\$f" "$dst\testprojects\display\"
}

# Pin headers included as ../FW2Display_pin_definitions.h etc. from rmpLib.
Copy-Item "$src\FW2Display_pin_definitions.h"      "$dst\"
Copy-Item "$src\FreeWilliMain_pin_definitions.h"   "$dst\"
```

Run: `Get-ChildItem -Recurse C:\~prj\Dropbox\vibeProjects\movieplayer\experiments\fw2ref -File | Measure-Object | Select-Object Count`
Expected: roughly 60–90 files (header count varies; must include `rmpLib\st7789.cpp`, `rmpLib\st7789.hpp`, `testprojects\display\main.cpp`, both pin headers at the root).

- [ ] **Step 2: Write `experiments/fw2ref/README.md`**

```markdown
# fw2ref — vendored known-good display test (reference snapshot)

Snapshot of `freewili-firmware/freewilimain/testprojects/display` + the subset of
`rmpLib` it compiles, taken 2026-06-11. Proves the FreeWili 2 display processor's
panel works before porting the driver into `src/`.

- Layout preserved so `../../rmpLib` and `../FW2Display_pin_definitions.h` resolve.
- `main.cpp` is trimmed for FW2: no cap-touch I2C, no NeoPixels, no haptic, no GPIO12
  reset pulse (GPIO12 is DVI_CLK_N on FW2 — there is no LCD reset GPIO), and the
  LoRa CS (GPIO23) is parked high.
- Build: `tools/build_fw2ref.ps1` → `C:\buildfiles\fw2ref\display.elf`
- Flash: `tools/flash.ps1 -Elf C:/buildfiles/fw2ref/display.elf`

Throwaway diagnostic — not part of the movie player. Do not extend it.
```

- [ ] **Step 3: Commit**

```powershell
git -C C:\~prj\Dropbox\vibeProjects\movieplayer add experiments/fw2ref
git -C C:\~prj\Dropbox\vibeProjects\movieplayer commit -m @'
feat: vendor known-good FW2 display test project snapshot (fw2ref)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 3: Trim `experiments/fw2ref/testprojects/display/main.cpp` for FreeWili 2

Remove dev-rig-only peripherals (cap-touch I2C — a hang risk on floating pins — NeoPixels, haptic, GPIO12 reset pulse) and park the LoRa CS high. The screen pin assignment block is kept verbatim (it is already FW2-correct). Touch ONLY the vendored copy.

**Files:**
- Modify: `experiments/fw2ref/testprojects/display/main.cpp` (replace entire contents)

- [ ] **Step 1: Replace main.cpp with the trimmed version**

```cpp


#include <cstdio>
#include <ctime>
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <pico/time.h>

#include "displaytest_pin_def.h"

#include "../../rmpLib/st7789.hpp"
#include "../../rmpLib/rpGPIO.h"
#include "../../rmpLib/rpCanvas.h"
#include "../../rmpLib/rpTimer.h"
#include "../../rmpLib/rpLoopTime.h"

rpLoopTime obLoopTime;
pimoroni::ST7789 obScreen(480,320);

rpCanvas obRpCanvas;

/*
FreeWili 2 display processor (FW2Display_pin_definitions.h):
LCD_DC ->  G8
LCD_CS -> G9
LCD_SCK  ->G10
LCD_MOSI  -> G11
LCD_TE -> G33 (unused)
BackLight_EN -> G25 (driver default)
LORA_SPI_CS -> G23 (parked HIGH)
NO LCD reset GPIO on this board — panel RESX is handled in hardware.
*/
#define FW2_LORA_SPI_CS 23

int main() {

    char szOutput[128];
    set_sys_clock_khz(200'000, true);
    uint32_t sysClk = clock_get_hz(clk_sys);
    clock_configure(clk_peri,0,CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS,sysClk,sysClk);

    // Park the LoRa radio's SPI CS high so it never drives lines shared with the LCD.
    gpio_init(FW2_LORA_SPI_CS);
    gpio_set_dir(FW2_LORA_SPI_CS, GPIO_OUT);
    gpio_put(FW2_LORA_SPI_CS, 1);

    obScreen.cs = 9;
    obScreen.dc = 8;
    obScreen.mosi = 11;
    obScreen.sck = 10;

    obScreen.init(  true,false); //, 50'000'000

    volatile int iY = 0;
    volatile int iX = 0;
    obRpCanvas.setFont(mono,s50);
    while (true) {


        if (obScreen.spiWriteDMAAvailable()) {
            obLoopTime.timerStop();
            int64_t m_iCurrentTimeMs =obLoopTime.m_iCurrentTimeUs / 1000;
            obLoopTime.timerStart();
            obRpCanvas.clear(0);
            ///*
            for (int iCount=0;iCount<250;iCount++) {
                int iSize = rand() % 10 + 1;
                 obRpCanvas.m_iCurrentColor565 = rand() % 65535;
                obRpCanvas.drawRectangle(rand() % (480-iSize-1),rand() % (320-iSize-1),iSize,iSize);
            }
            //*/
            obRpCanvas.m_iCurrentColor565 = RPCOLOR_565_WHITE;
            obRpCanvas.drawLineV(iX,0, 319); // test vertical tearing
            obRpCanvas.drawLineH(0,iY, 479); // test vertical tearing

            obRpCanvas.setFont(mono,s50);
            sprintf(szOutput, "%d",(int)m_iCurrentTimeMs);
            obRpCanvas.drawText2(szOutput,240-(obRpCanvas.measureText(szOutput)/2),160-38);
            obScreen.writePixels(obRpCanvas.btPixelData, 0, 0, 480 - 1, 320 - 1);

            iX+=2;
            if (iX >= 480)
                iX = 0;

            iY+=2;
            if (iY >= 320)
                iY = 0;
        }


    };


    return 0;
}
```

What changed vs the original (for the reviewer): deleted `obLCDReset(12)` + its pulse (GPIO12 is DVI_CLK_N on FW2), deleted `obSDA`/`obSCLK`/`obI2C` + bus scan + cap-touch writes (hang risk, hardware absent), deleted `obPixels` NeoPixel block, deleted `obHap` haptic + its 3-second sleep, deleted the dead `while(0)` clearScreen loop and the commented touch-read block, added `FW2_LORA_SPI_CS` parking, added `<hardware/gpio.h>`. Everything kept is character-identical to the original, including the clock setup and screen pin assignment.

- [ ] **Step 2: Commit**

```powershell
git -C C:\~prj\Dropbox\vibeProjects\movieplayer add experiments/fw2ref/testprojects/display/main.cpp
git -C C:\~prj\Dropbox\vibeProjects\movieplayer commit -m @'
feat: trim fw2ref main.cpp for FreeWili 2 (no dev-rig peripherals, park LoRa CS)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 4: Build script + build the fw2ref binary

**Files:**
- Create: `tools/build_fw2ref.ps1`

- [ ] **Step 1: Write `tools/build_fw2ref.ps1`**

Mirror of `tools/build.ps1`, pointed at the vendored project. The project's own CMakeLists already sets `PICO_PLATFORM=rp2350` / `PICO_BOARD=pico2`; we pass them anyway for parity.

```powershell
# tools/build_fw2ref.ps1 — build the vendored known-good display test (experiments/fw2ref)
# with the Pico VS Code extension's toolchain. No global env changes.
#
# Usage:
#   powershell -File tools/build_fw2ref.ps1            # incremental build
#   powershell -File tools/build_fw2ref.ps1 -Clean     # wipe build dir first
param(
    [string]$BuildDir = "C:/buildfiles/fw2ref",
    [switch]$Clean
)
$ErrorActionPreference = 'Stop'

# --- Locate the extension-installed toolchain (versions discovered 2026-06) ---
$PicoRoot    = "$env:USERPROFILE/.pico-sdk"
$SdkPath     = "$PicoRoot/sdk/2.2.0"
$Toolchain   = "$PicoRoot/toolchain/14_2_Rel1"
$NinjaDir    = "$PicoRoot/ninja/v1.12.1"
$CMakeBin    = "$PicoRoot/cmake/v3.31.5/bin"
$PicotoolDir = "$PicoRoot/picotool/2.2.0-a4/picotool"

foreach ($p in @($SdkPath, $Toolchain, $NinjaDir, $CMakeBin, $PicotoolDir)) {
    if (-not (Test-Path $p)) { throw "Missing Pico tool path: $p (check .pico-sdk versions)" }
}

$RepoRoot = Split-Path -Parent $PSScriptRoot
$SrcDir   = "$RepoRoot/experiments/fw2ref/testprojects/display"

$env:Path = "$CMakeBin;$NinjaDir;$Toolchain/bin;$PicotoolDir;$env:Path"
$env:PICO_SDK_PATH = $SdkPath
$env:PICO_TOOLCHAIN_PATH = $Toolchain

if ($Clean -and (Test-Path $BuildDir)) { Remove-Item -Recurse -Force $BuildDir }

cmake -G Ninja -B $BuildDir -S $SrcDir `
    -DCMAKE_BUILD_TYPE=Release `
    -DPICO_SDK_PATH="$SdkPath" `
    -DPICO_TOOLCHAIN_PATH="$Toolchain" `
    -DPICO_PLATFORM=rp2350 `
    -DPICO_BOARD=pico2 `
    -Dpicotool_DIR="$PicotoolDir"
if ($LASTEXITCODE -ne 0) { throw "cmake configure failed ($LASTEXITCODE)" }

cmake --build $BuildDir
if ($LASTEXITCODE -ne 0) { throw "cmake build failed ($LASTEXITCODE)" }

Write-Host "Build OK -> $BuildDir/display.elf"
```

- [ ] **Step 2: Build**

Run: `powershell -File C:\~prj\Dropbox\vibeProjects\movieplayer\tools\build_fw2ref.ps1 -Clean`
Expected: configure + ninja build succeed; final line `Build OK -> C:/buildfiles/fw2ref/display.elf`.

Troubleshooting (likely failure modes — fix in the VENDORED copy only):
- *Missing header `X.h` included by an rmpLib file*: copy it from `C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\rmpLib\` (or `freewilimain\` for `../`-prefixed includes) into the matching `experiments/fw2ref/` location, `git add` it, and note it in the commit.
- *Warnings* from `-Wall -Wextra -Wpedantic` are expected (the original builds with warnings); only errors matter.

- [ ] **Step 3: Verify the ELF exists**

Run: `Test-Path C:/buildfiles/fw2ref/display.elf`
Expected: `True`

- [ ] **Step 4: Commit**

```powershell
git -C C:\~prj\Dropbox\vibeProjects\movieplayer add tools/build_fw2ref.ps1 experiments/fw2ref
git -C C:\~prj\Dropbox\vibeProjects\movieplayer commit -m @'
feat: build script for fw2ref reference display test

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 5: Flash fw2ref to the FreeWili 2 — HARDWARE GATE C

**Files:** none (flash + visual check only)

- [ ] **Step 1: Confirm probe wiring with the user**

Ask the user to confirm the CMSIS-DAP debug probe is connected to the FreeWili 2 **display processor's** SWD port and the board is powered. Do not proceed until confirmed.

- [ ] **Step 2: Flash over SWD**

Run: `powershell -File C:\~prj\Dropbox\vibeProjects\movieplayer\tools\flash.ps1 -Elf "C:/buildfiles/fw2ref/display.elf"`
Expected: OpenOCD output ending `Programming Finished`, `Verified OK`, then `Flashed + reset via OpenOCD -> C:/buildfiles/fw2ref/display.elf`.

Note: this overwrites the display processor's stock firmware (user pre-approved; recoverable by reflashing stock).

- [ ] **Step 3: HARDWARE GATE C — user confirms the panel**

Ask the user: *"Does the FreeWili 2 screen show ~250 random colored rectangles redrawn each frame, a white vertical line sweeping right, a white horizontal line sweeping down, and a large millisecond counter in the center?"*

- **YES** → Phase C passed. Continue to Task 6.
- **NO / black screen** → STOP. Do not write port code. Use superpowers:systematic-debugging; suspects are environmental in this order: wrong SWD target (main vs display processor), OpenOCD flashed the wrong chip, board power, panel connector. The driver logic itself is proven.

---

### Task 6: Port Phase A — rewrite `src/platform/board.h` for FreeWili 2 pins

**Files:**
- Modify: `src/platform/board.h` (replace entire contents)

- [ ] **Step 1: Replace board.h**

```c
// src/platform/board.h — pin map + board bring-up.
//
// Target (2026-06): FreeWili 2 display processor (RP2350B) + 480x320 panel.
// Pin map source of truth: freewili-firmware/freewilimain/FW2Display_pin_definitions.h.
// There is NO LCD reset GPIO on this board (GPIO12 is DVI_CLK_N) — the panel's RESX
// is handled in hardware, so the driver relies on SWRESET only.
#ifndef BOARD_H
#define BOARD_H
#include <stdint.h>

// --- LCD (ST7789-class panel, 480x320, over SPI1) ---
#define PIN_LCD_DC     8    // LCD_DC_D: data/command
#define PIN_LCD_CS     9    // LCD_CS_D: chip select, active low
#define PIN_LCD_SCLK   10   // LCD_SCLK_D: SPI1 SCK
#define PIN_LCD_MOSI   11   // LCD_MOSI_D: SPI1 TX
#define PIN_LCD_TE     33   // LCD_TE: tearing-effect output from panel (unused for now)
#define PIN_LCD_BL     25   // BLACKLIGHT_EN: plain on/off, like the working reference

// --- Bus hygiene ---
#define PIN_LORA_CS    23   // LORA_SPI_CS: park HIGH so the radio never drives shared lines

// Bring up clocks (200 MHz + clk_peri re-source), park LoRa CS, backlight off.
void board_init(void);

// Backlight: 0 = off, nonzero = on (plain GPIO; PWM dimming returns in a later phase).
void board_backlight_set(uint8_t level);

#endif
```

- [ ] **Step 2: Continue to Task 7 before building/committing** (board.c references `PIN_LCD_RST`-free pins; the tree won't compile until both are updated — Tasks 6–8 commit together in Task 8).

---

### Task 7: Port Phase A — rewrite `src/platform/board.c`

**Files:**
- Modify: `src/platform/board.c` (replace entire contents)

- [ ] **Step 1: Replace board.c**

```c
// src/platform/board.c
#include "platform/board.h"
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

void board_init(void) {
    set_sys_clock_khz(200000, true);

    // After overclocking sys, re-source the peripheral clock from clk_sys so the
    // hardware SPI peripheral has a valid clock. WITHOUT this the SPI clock is dead
    // and the LCD shows nothing — the working reference driver does exactly this.
    uint32_t f = clock_get_hz(clk_sys);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, f, f);

    // Park the LoRa radio's SPI CS high before any LCD traffic so it never drives
    // lines shared with the LCD.
    gpio_init(PIN_LORA_CS);
    gpio_set_dir(PIN_LORA_CS, GPIO_OUT);
    gpio_put(PIN_LORA_CS, 1);

    // Backlight as a plain GPIO, matching the working reference (its PWM path is
    // disabled). PWM dimming returns in a later phase — one fewer bring-up variable.
    gpio_init(PIN_LCD_BL);
    gpio_set_dir(PIN_LCD_BL, GPIO_OUT);
    board_backlight_set(0);   // start dark; on after display init pushes a frame
}

void board_backlight_set(uint8_t level) {
    gpio_put(PIN_LCD_BL, level != 0);
}
```

- [ ] **Step 2: Continue to Task 8** (commit happens there after the tree builds).

---

### Task 8: Port Phase A — reference-exact init in `src/display/st7796.c`, main.c ordering, build, commit

**Files:**
- Modify: `src/display/st7796.c` (replace entire contents)
- Modify: `src/main.c` (replace entire contents)

- [ ] **Step 1: Replace st7796.c**

The init sequence below is byte-for-byte the proven reference path (`rmpLib/st7789.cpp`, 480x320 with `WILI_TWO_DISPLAY`): SWRESET → TEON → COLMOD → power/porch/gamma block → INVON → SLPOUT → DISPON → 100 ms → CASET/RASET/MADCTL. No hardware reset — FW2 has no reset GPIO.

```c
// src/display/st7796.c
//
// HARDWARE-SPI driver for the FreeWili 2 panel (a Sitronix ST7789-class controller
// run at 480x320). Byte-for-byte the known-good reference init
// (freewili-firmware/rmpLib/st7789.cpp, WILI_TWO_DISPLAY 480x320 path):
//   - SPI1 on SCLK=GPIO10 / MOSI=GPIO11, clocked at clk_sys/2 (~100 MHz)
//   - DC=GPIO8, CS=GPIO9 as SIO; all four signals at 12 mA drive
//   - NO hardware reset: FW2 exposes no LCD reset GPIO; panel RESX is handled in
//     hardware and the controller is reset with SWRESET (0x01) only.
//
// REQUIRES board_init() to have re-sourced clk_peri from clk_sys after the 200 MHz
// overclock — otherwise the SPI peripheral has no clock and the panel stays dark.

#include "display/st7796.h"
#include "platform/board.h"
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

#define LCD_SPI spi1

// Command byte (DC=0) then optional params (DC=1), framed by CS, over hardware SPI.
static void cmd(uint8_t c, const uint8_t *params, size_t nparams) {
    gpio_put(PIN_LCD_CS, 0);
    gpio_put(PIN_LCD_DC, 0);
    spi_write_blocking(LCD_SPI, &c, 1);
    if (params && nparams) {
        gpio_put(PIN_LCD_DC, 1);
        spi_write_blocking(LCD_SPI, params, nparams);
    }
    gpio_put(PIN_LCD_CS, 1);
}

void st7796_init(void) {
    // Hardware SPI on SCLK/MOSI at clk_sys/2 (~100 MHz), 8-bit mode-0 MSB-first (default).
    spi_init(LCD_SPI, clock_get_hz(clk_sys) / 2);
    gpio_set_function(PIN_LCD_SCLK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_LCD_MOSI, GPIO_FUNC_SPI);
    gpio_set_drive_strength(PIN_LCD_SCLK, GPIO_DRIVE_STRENGTH_12MA);
    gpio_set_drive_strength(PIN_LCD_MOSI, GPIO_DRIVE_STRENGTH_12MA);

    // DC / CS as SIO outputs at 12 mA (reference drives these hard too).
    gpio_init(PIN_LCD_DC); gpio_set_dir(PIN_LCD_DC, GPIO_OUT);
    gpio_set_drive_strength(PIN_LCD_DC, GPIO_DRIVE_STRENGTH_12MA);
    gpio_init(PIN_LCD_CS); gpio_set_dir(PIN_LCD_CS, GPIO_OUT);
    gpio_set_drive_strength(PIN_LCD_CS, GPIO_DRIVE_STRENGTH_12MA);
    gpio_put(PIN_LCD_CS, 1);   // CS idle high

    // Init sequence — byte-for-byte the working reference's 480x320 path.
    cmd(0x01, NULL, 0); sleep_ms(150);                                  // SWRESET
    cmd(0x35, NULL, 0);                                                 // TEON
    cmd(0x3A, (const uint8_t[]){0x05}, 1);                              // COLMOD: 16bpp

    // Power / porch / gamma block (the reference sends this; omitting it was a
    // suspected cause of the earlier black screen on FW2).
    cmd(0xB2, (const uint8_t[]){0x0C, 0x0C, 0x00, 0x33, 0x33}, 5);      // PORCTRL
    cmd(0xB7, (const uint8_t[]){0x35}, 1);                              // GCTRL
    cmd(0xBB, (const uint8_t[]){0x1F}, 1);                              // VCOMS
    cmd(0xC0, (const uint8_t[]){0x2C}, 1);                              // LCMCTRL
    cmd(0xC2, (const uint8_t[]){0x01}, 1);                              // VDVVRHEN
    cmd(0xC3, (const uint8_t[]){0x12}, 1);                              // VRHS
    cmd(0xC4, (const uint8_t[]){0x20}, 1);                              // VDVS
    cmd(0xC6, (const uint8_t[]){0x0F}, 1);                              // FRCTRL2
    cmd(0xD0, (const uint8_t[]){0xA4, 0xA1}, 2);                        // PWCTRL1
    cmd(0xE0, (const uint8_t[]){0xD0, 0x08, 0x11, 0x08, 0x0C, 0x15, 0x39, 0x33,
                                0x50, 0x36, 0x13, 0x14, 0x29, 0x2D}, 14); // GMCTRP1
    cmd(0xE1, (const uint8_t[]){0xD0, 0x08, 0x10, 0x08, 0x06, 0x06, 0x39, 0x44,
                                0x51, 0x0B, 0x16, 0x14, 0x2F, 0x31}, 14); // GMCTRN1

    cmd(0x21, NULL, 0);                                                 // INVON
    cmd(0x11, NULL, 0);                                                 // SLPOUT
    cmd(0x29, NULL, 0); sleep_ms(100);                                  // DISPON
    cmd(0x2A, (const uint8_t[]){0x00, 0x00, 0x01, 0xDF}, 4);            // CASET 0..479
    cmd(0x2B, (const uint8_t[]){0x00, 0x00, 0x01, 0x3F}, 4);            // RASET 0..319
    cmd(0x36, (const uint8_t[]){0x2C}, 1);                              // MADCTL
}

void st7796_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    cmd(0x2A, (const uint8_t[]){x0 >> 8, x0, x1 >> 8, x1}, 4);
    cmd(0x2B, (const uint8_t[]){y0 >> 8, y0, y1 >> 8, y1}, 4);
}

void st7796_blit_full(const uint16_t *fb, bool wait) {
    st7796_set_window(0, 0, ST7796_W - 1, ST7796_H - 1);
    gpio_put(PIN_LCD_CS, 0);
    gpio_put(PIN_LCD_DC, 0);
    uint8_t ramwr = 0x2C;
    spi_write_blocking(LCD_SPI, &ramwr, 1);   // RAMWR
    gpio_put(PIN_LCD_DC, 1);
    // fb is pre-byte-swapped by main (big-endian on the wire); send raw, MSB-first,
    // exactly as the reference does with its pre-swapped uint16 buffer.
    spi_write_blocking(LCD_SPI, (const uint8_t *)fb, (size_t)ST7796_W * ST7796_H * 2);
    gpio_put(PIN_LCD_CS, 1);
    (void)wait;
}

void st7796_wait_blit(void) { /* synchronous blocking SPI; nothing to wait for */ }
```

Diff vs the committed Pico 2 version, for the reviewer: removed the `PIN_LCD_RST` pulse block; inserted the power/porch/gamma block; removed the 120 ms sleep between SLPOUT and DISPON (reference sends them back-to-back, then waits 100 ms); header comment updated. `cmd()`, `set_window`, `blit_full` unchanged.

- [ ] **Step 2: Replace main.c** (reference ordering: push the first frame BEFORE backlight on, +50 ms)

```c
#include <stdio.h>
#include "pico/stdlib.h"
#include "platform/board.h"
#include "display/st7796.h"

int main(void) {
    board_init();
    stdio_init_all();
    sleep_ms(200);
    printf("FreeWili movie player: LCD test pattern\n");

    st7796_init();

    // 307200 bytes (480*320*2) — fits internal SRAM for bring-up; Phase 3 moves to PSRAM.
    static uint16_t fb[ST7796_W * ST7796_H];
    for (int y = 0; y < ST7796_H; y++)
        for (int x = 0; x < ST7796_W; x++) {
            uint16_t c = ((x >> 4) ^ (y >> 4)) & 1 ? 0xF800 : 0x001F; // red/blue checker
            uint16_t be = (uint16_t)((c << 8) | (c >> 8));            // big-endian for SPI byte order
            fb[y*ST7796_W + x] = be;
        }

    // Reference ordering: first frame into GRAM, brief settle, then backlight on —
    // the panel never shows uninitialized GRAM.
    st7796_blit_full(fb, true);
    sleep_ms(50);
    board_backlight_set(255);

    while (true) { tight_loop_contents(); }
}
```

- [ ] **Step 3: Build**

Run: `powershell -File C:\~prj\Dropbox\vibeProjects\movieplayer\tools\build.ps1 -Clean`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2` (the .elf lands beside it). If `PIN_LCD_RST` or `pwm_` references error, a file from Tasks 6–7 wasn't fully replaced — re-check those tasks.

- [ ] **Step 4: Commit Tasks 6–8 together**

```powershell
git -C C:\~prj\Dropbox\vibeProjects\movieplayer add src/platform/board.h src/platform/board.c src/display/st7796.c src/main.c
git -C C:\~prj\Dropbox\vibeProjects\movieplayer commit -m @'
feat: port display driver to FreeWili 2 (no reset GPIO, full reference init)

FW2 pins (BL=25, LoRa CS=23 parked high, no LCD reset — RESX is hardware-handled),
plain-GPIO backlight, and the byte-for-byte reference init sequence including the
power/porch/gamma block the earlier attempt omitted.

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 9: Flash the movieplayer build — HARDWARE GATE A

**Files:** none (flash + visual check only)

- [ ] **Step 1: Flash over SWD**

Run: `powershell -File C:\~prj\Dropbox\vibeProjects\movieplayer\tools\flash.ps1`
Expected: OpenOCD `Programming Finished`, `Verified OK`, `Flashed + reset via OpenOCD -> C:/buildfiles/movieplayer/movieplayer.elf`.

- [ ] **Step 2: HARDWARE GATE A — user confirms the panel**

Ask the user: *"Does the FreeWili 2 screen now show a static red/blue checkerboard (16-pixel squares)?"*

- **YES** → Phase A passed. Continue to Task 10.
- **NO while Task 5's fw2ref binary worked on this same board** → the bug is in our port, and it's bisectable. Use superpowers:systematic-debugging. Mechanical bisection: re-flash `C:/buildfiles/fw2ref/display.elf` to re-confirm the baseline still works, then diff our driver against the reference one difference at a time (init byte order, CS framing per command vs reference's `command()`, SPI mode/baud, MADCTL, missing delays). Do NOT guess-and-stack changes; change one thing per flash.

---

### Task 10: Wrap up — memory + status notes

**Files:**
- Modify: `C:\Users\dave\.claude\projects\C---prj-Dropbox-vibeProjects-movieplayer\memory\freewili-movieplayer-status.md`
- Modify: `C:\Users\dave\.claude\projects\C---prj-Dropbox-vibeProjects-movieplayer\memory\MEMORY.md`

- [ ] **Step 1: Update the project-status memory**

Rewrite the "Current plan" paragraph of `freewili-movieplayer-status.md` to record: Phase C and Phase A both verified on FreeWili 2 hardware (date), display bring-up COMPLETE, next milestone is Phase 3 (PSRAM + DMA blits + video playback per the original plan in `docs/superpowers/plans/2026-06-09-freewili-movieplayer.md`). Update the matching index line in `MEMORY.md`.

- [ ] **Step 2: Verify the full task list is checked off and the tree is clean**

Run: `git -C C:\~prj\Dropbox\vibeProjects\movieplayer status --short`
Expected: empty output.

- [ ] **Step 3: Hand off**

Invoke superpowers:finishing-a-development-branch to decide merge/PR/keep-branch with the user.
