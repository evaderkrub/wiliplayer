# HDMI Data-Island Audio Spike — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Prove on the FreeWili board that audio can ride the HDMI/DVI connector to a TV's speakers (TERC4 data islands) via the PicoHDMI library, and measure the scanline-callback CPU cost — as a standalone spike, not wired into the player.

**Architecture:** Vendor `fliperama86/pico_hdmi` (Unlicense) into `third_party/`. Build a separate spike executable (`src/spike_hdmi_audio_main.c`) selected by a new CMake option `MOVIE_HDMI_AUDIO_SPIKE`, modeled on the existing `MOVIE_HSTX_SPIKE` pattern. The spike brings up HSTX HDMI at 640×480@60 on GPIO 12–19, renders color bars via a scanline callback, and emits a steady 440 Hz tone through the data-island audio queue. We stage it: first prove video+audio at PicoHDMI's native **126 MHz** sysclock, then reconcile to the player's **252 MHz**, then measure callback cost. LCD and codec are never initialized (HDMI = sole output).

**Tech Stack:** RP2350, pico-sdk 2.2.0, HSTX peripheral, PicoHDMI library, SEGGER RTT over SWD (`DIAG()`), CMake/Ninja via `tools/build.ps1`, OpenOCD flash via `tools/flash.ps1`.

**Spec:** `docs/superpowers/specs/2026-06-15-hdmi-audio-spike-design.md`

---

## A note on testing in this plan

This is on-device firmware for an HDMI signalling path. The only host-unit-testable
piece is the pure-C **tone generator** (a phase-accumulator sine sampler), which we
TDD in Task 2. Everything else — TMDS output, pins, polarity, data-island audio — can
only be validated on real hardware against a TV. Those tasks therefore end in an
**ON-DEVICE GATE**: a flash + observe step the operator (with the TV connected)
must confirm. Where a gate needs human observation, the step says so explicitly.

Validation hardware: FreeWili → HDMI cable → a TV with a built-in speaker. A DVI-only
monitor will show the picture but silently drop the audio — do not validate audio on one.

---

## File Structure

**Vendored library (new):**
- `third_party/pico_hdmi/include/pico_hdmi/*.h` — 5 headers (verbatim copy)
- `third_party/pico_hdmi/src/*.c` — 4 sources (verbatim copy)
- `third_party/pico_hdmi/LICENSE` — Unlicense (verbatim copy)

**Spike code (new):**
- `src/spike_hdmi_audio_main.c` — the spike `main()`: clock, video init, scanline callback (color bars), tone push loop, RTT logging
- `src/spike/tone_gen.h` / `src/spike/tone_gen.c` — pure-C 440 Hz sine sample generator (host-testable)

**Tests (new):**
- `tests/host/tone_gen_harness.c` — stdin/stdout harness around `tone_gen`
- `tests/test_tone_gen.py` — pytest validating tone period/amplitude

**Build glue (modified):**
- `CMakeLists.txt` — add `MOVIE_HDMI_AUDIO_SPIKE` option + executable + include dirs
- `tools/build.ps1` — add `-HdmiAudioSpike` switch → `-DMOVIE_HDMI_AUDIO_SPIKE=ON`

**Possibly patched in the vendored lib (Tasks 4 & 5):**
- `third_party/pico_hdmi/src/video_output.c` — HSTX pin **polarity** to match FreeWili2 wiring; `clk_hstx` sourcing for 252 MHz

**Findings (new):**
- `docs/superpowers/findings/2026-06-15-hdmi-audio-spike-results.md`

---

## Task 1: Vendor the PicoHDMI library

**Files:**
- Create: `third_party/pico_hdmi/` (copy of the upstream `include/`, `src/`, `LICENSE`)

- [ ] **Step 1: Clone upstream to a temp dir and copy the needed files**

PicoHDMI repo: `https://github.com/fliperama86/pico_hdmi` (Unlicense / public domain).

```powershell
git clone --depth 1 https://github.com/fliperama86/pico_hdmi $env:TEMP/pico_hdmi_src
New-Item -ItemType Directory -Force "third_party/pico_hdmi/include/pico_hdmi"
New-Item -ItemType Directory -Force "third_party/pico_hdmi/src"
Copy-Item "$env:TEMP/pico_hdmi_src/include/pico_hdmi/*.h" "third_party/pico_hdmi/include/pico_hdmi/"
Copy-Item "$env:TEMP/pico_hdmi_src/src/*.c" "third_party/pico_hdmi/src/"
Copy-Item "$env:TEMP/pico_hdmi_src/LICENSE" "third_party/pico_hdmi/LICENSE"
```

- [ ] **Step 2: Confirm the expected files are present**

Run: `Get-ChildItem -Recurse third_party/pico_hdmi | Select-Object FullName`

Expected to include exactly these source/header files:
- `include/pico_hdmi/hstx_data_island_queue.h`
- `include/pico_hdmi/hstx_packet.h`
- `include/pico_hdmi/hstx_pins.h`
- `include/pico_hdmi/video_output.h`
- `include/pico_hdmi/video_output_rt.h`
- `src/hstx_data_island_queue.c`
- `src/hstx_packet.c`
- `src/video_output.c`
- `src/video_output_rt.c`
- `LICENSE`

(We vendor `video_output_rt.*` too even though the spike uses the non-`_rt` path, so the library compiles as shipped. If the build later complains about a missing symbol from `_rt`, it is still added to CMake in Task 3.)

- [ ] **Step 3: Read the upstream README's pin/polarity and clock notes once**

Read `$env:TEMP/pico_hdmi_src/src/video_output.c` and locate (a) where it writes `hstx_ctrl_hw->bit[...]` (pin polarity) and (b) where it configures the HSTX clock (`clk_hstx` / `set_sys_clock` / `MODE_HSTX_CSR_CLKDIV`). Note the line numbers in your task notes — Tasks 4 and 5 patch these. No code change in this step.

- [ ] **Step 4: Commit**

```powershell
git add third_party/pico_hdmi
git commit -m "vendor(pico_hdmi): import fliperama86/pico_hdmi (Unlicense) for HDMI audio spike"
```

---

## Task 2: Pure-C tone generator (host-tested, TDD)

A self-contained 440 Hz sine sampler using a 32-bit phase accumulator, independent of
any hardware so it can be unit-tested on the host. The spike's audio loop will call it.

**Files:**
- Create: `src/spike/tone_gen.h`
- Create: `src/spike/tone_gen.c`
- Test: `tests/host/tone_gen_harness.c`, `tests/test_tone_gen.py`

- [ ] **Step 1: Write the header**

```c
// src/spike/tone_gen.h — pure-C sine tone sampler for the HDMI audio spike.
// 32-bit phase accumulator; no hardware dependency (host-testable).
#ifndef SPIKE_TONE_GEN_H
#define SPIKE_TONE_GEN_H
#include <stdint.h>

typedef struct {
    uint32_t phase;     // 0..2^32 wraps once per cycle
    uint32_t phase_inc; // added per sample
    int16_t  amplitude; // peak amplitude
} tone_gen_t;

// freq_hz: tone frequency; sample_rate_hz: e.g. 48000; amplitude: peak (e.g. 6000).
void tone_gen_init(tone_gen_t *g, uint32_t freq_hz, uint32_t sample_rate_hz, int16_t amplitude);

// Returns the next signed 16-bit sample and advances the phase.
int16_t tone_gen_next(tone_gen_t *g);

#endif
```

- [ ] **Step 2: Write the failing test harness (host)**

```c
// tests/host/tone_gen_harness.c — reads "freq rate amp count" from stdin,
// prints `count` samples (one per line) to stdout.
#include "spike/tone_gen.h"
#include <stdio.h>

int main(void) {
    unsigned freq, rate, count; int amp;
    if (scanf("%u %u %d %u", &freq, &rate, &amp, &count) != 4) return 1;
    tone_gen_t g;
    tone_gen_init(&g, freq, rate, (int16_t)amp);
    for (unsigned i = 0; i < count; i++) printf("%d\n", tone_gen_next(&g));
    return 0;
}
```

```python
# tests/test_tone_gen.py
import pathlib, shutil, subprocess, math
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("tone") / "tone_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "tone_gen_harness.c"),
                    str(ROOT / "src" / "spike" / "tone_gen.c")], check=True)
    return exe

def samples(exe, freq, rate, amp, count):
    out = subprocess.run([str(exe)], input=f"{freq} {rate} {amp} {count}\n",
                         capture_output=True, text=True, check=True)
    return [int(x) for x in out.stdout.split()]

def test_first_sample_is_zero(harness):
    # phase starts at 0 -> sin(0) == 0
    assert samples(harness, 440, 48000, 6000, 1)[0] == 0

def test_amplitude_bounded(harness):
    s = samples(harness, 440, 48000, 6000, 48000)
    assert max(s) <= 6000 and min(s) >= -6000
    assert max(s) > 5800 and min(s) < -5800   # reaches near peak

def test_period_matches_frequency(harness):
    # 440 Hz at 48 kHz -> ~109.09 samples/cycle; count zero-up-crossings over 1 s.
    s = samples(harness, 440, 48000, 6000, 48000)
    ups = sum(1 for i in range(1, len(s)) if s[i-1] <= 0 < s[i])
    assert abs(ups - 440) <= 2
```

- [ ] **Step 3: Run the test to verify it fails**

Run: `pytest tests/test_tone_gen.py -v`
Expected: FAIL (compile error — `tone_gen.c` not yet written / undefined `tone_gen_init`).

- [ ] **Step 4: Write the implementation**

```c
// src/spike/tone_gen.c
#include "spike/tone_gen.h"
#include <math.h>

void tone_gen_init(tone_gen_t *g, uint32_t freq_hz, uint32_t sample_rate_hz, int16_t amplitude) {
    g->phase = 0;
    g->phase_inc = (uint32_t)(((uint64_t)freq_hz << 32) / sample_rate_hz);
    g->amplitude = amplitude;
}

int16_t tone_gen_next(tone_gen_t *g) {
    // phase as a turn fraction in [0,1); sin over a full turn.
    double turn = (double)g->phase / 4294967296.0;        // 2^32
    double v = sin(turn * 2.0 * 3.14159265358979323846);
    g->phase += g->phase_inc;                              // wraps naturally at 2^32
    return (int16_t)(v * (double)g->amplitude);
}
```

- [ ] **Step 5: Run the test to verify it passes**

Run: `pytest tests/test_tone_gen.py -v`
Expected: PASS (3 passed).

- [ ] **Step 6: Commit**

```powershell
git add src/spike/tone_gen.h src/spike/tone_gen.c tests/host/tone_gen_harness.c tests/test_tone_gen.py
git commit -m "feat(hdmi-spike): host-tested 440Hz tone generator"
```

---

## Task 3: Build a video-only spike (solid color) at 126 MHz

Prove the HSTX video path + pins through PicoHDMI on this board, with **no audio yet**.
This isolates the pin/polarity question before adding audio.

**Files:**
- Create: `src/spike_hdmi_audio_main.c`
- Modify: `CMakeLists.txt`
- Modify: `tools/build.ps1`

- [ ] **Step 1: Add the CMake option + executable**

In `CMakeLists.txt`, alongside the existing `MOVIE_HSTX_SPIKE` block, add a new option and target. Place this `elseif` branch into the existing target-selection `if/elseif/endif` chain (do NOT add a second `add_executable(movieplayer ...)` outside it):

```cmake
option(MOVIE_HDMI_AUDIO_SPIKE "build the HDMI data-island audio spike" OFF)
```

In the target-selection chain, add (before the full-player `else`):

```cmake
elseif (MOVIE_HDMI_AUDIO_SPIKE)
    add_executable(movieplayer
        src/spike_hdmi_audio_main.c
        src/spike/tone_gen.c
        third_party/pico_hdmi/src/video_output.c
        third_party/pico_hdmi/src/video_output_rt.c
        third_party/pico_hdmi/src/hstx_data_island_queue.c
        third_party/pico_hdmi/src/hstx_packet.c
        third_party/segger_rtt/SEGGER_RTT.c
        third_party/segger_rtt/SEGGER_RTT_printf.c
    )
    target_include_directories(movieplayer PRIVATE
        src third_party/segger_rtt third_party/pico_hdmi/include)
    target_link_libraries(movieplayer PRIVATE
        pico_stdlib pico_multicore hardware_clocks hardware_gpio
        hardware_dma hardware_pwm hardware_hstx)
    target_compile_definitions(movieplayer PRIVATE BUFFER_SIZE_UP=4096 PICO_BUILD=1)
    pico_enable_stdio_usb(movieplayer 0)
    pico_enable_stdio_uart(movieplayer 0)
    pico_add_extra_outputs(movieplayer)
```

> Note: if the existing CMake structure links libraries / sets outputs once *after* the
> `if/elseif/endif` for all branches, fold the above into that shared section instead of
> repeating it — match the file's existing structure. The essential additions are: the 4
> `pico_hdmi/src/*.c` sources, the `third_party/pico_hdmi/include` include dir, and the
> `hardware_hstx` link library.

- [ ] **Step 2: Add the build switch**

In `tools/build.ps1`, add a `[switch]$HdmiAudioSpike` parameter and, where it maps switches to CMake `-D` flags (next to the existing `-Spike` → `MOVIE_HSTX_SPIKE`), add:

```powershell
if ($HdmiAudioSpike) { $cmakeArgs += "-DMOVIE_HDMI_AUDIO_SPIKE=ON" }
```

- [ ] **Step 3: Write the video-only spike main**

```c
// src/spike_hdmi_audio_main.c — HDMI data-island audio spike.
// Stage gates: (T3) solid color, (T4) color bars + 440Hz tone, (T5) at 252 MHz.
#include "pico_hdmi/video_output.h"
#include "pico_hdmi/hstx_data_island_queue.h"
#include "pico_hdmi/hstx_packet.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "platform/diag.h"

#define FRAME_WIDTH  640
#define FRAME_HEIGHT 480
#define SOLID_COLOR  0x07E0u   // green (RGB565), proves the panel lights up

static void __scratch_x("") scanline_callback(uint32_t v_scanline, uint32_t active_line, uint32_t *dst) {
    (void)v_scanline; (void)active_line;
    uint32_t two = SOLID_COLOR | (SOLID_COLOR << 16);
    for (int i = 0; i < FRAME_WIDTH / 2; i++) dst[i] = two;
}

int main(void) {
    set_sys_clock_khz(126000, true);   // PicoHDMI 480p native clock (Task 5 moves to 252)
    DIAG("HDMI audio spike: boot, clk_sys=%u kHz\n", (unsigned)(clock_get_hz(clk_sys)/1000));

    hstx_di_queue_init();
    video_output_init(FRAME_WIDTH, FRAME_HEIGHT);
    video_output_set_scanline_callback(scanline_callback);
    multicore_launch_core1(video_output_core1_run);

    uint32_t last = 0;
    while (1) {
        while (video_frame_count == last) tight_loop_contents();
        last = video_frame_count;
        if ((last % 60) == 0) DIAG("frame %u\n", (unsigned)last);
    }
}
```

- [ ] **Step 4: Build**

Run: `powershell -File tools/build.ps1 -HdmiAudioSpike -Clean`
Expected: configures and links cleanly; produces `C:/buildfiles/movieplayer/movieplayer.elf` and `.uf2`.
If link fails on an HSTX symbol, confirm `hardware_hstx` is in `target_link_libraries`. If it fails on a `video_output_rt` symbol, confirm that source is listed.

- [ ] **Step 5: Commit (pre-flash)**

```powershell
git add CMakeLists.txt tools/build.ps1 src/spike_hdmi_audio_main.c
git commit -m "feat(hdmi-spike): video-only solid-color spike target at 126 MHz"
```

- [ ] **Step 6: ON-DEVICE GATE — flash and observe (operator + TV)**

Flash: `powershell -File tools/flash.ps1 -Elf "C:/buildfiles/movieplayer/movieplayer.elf"`
Watch RTT: `powershell -File tools/rtt.ps1` → expect `boot, clk_sys=126000 kHz` then `frame N` ticks.

**Operator confirms on the TV:** a **stable, full-screen solid green** image.

- If the screen is **garbled, tinted wrong, torn, or blank** while RTT shows frames advancing, the HSTX **pin polarity** is wrong for this board → proceed to Task 4 (polarity patch) before continuing.
- If green and stable, the polarity already matches; you may skip the *patch* in Task 4 (still do the color-bar step).

---

## Task 4: Match FreeWili2 pin polarity, render color bars

PicoHDMI assumes a default HSTX pin polarity. This board (per `src/display/hstx_dvi.c`)
needs the **odd** GPIO of each pair (`_P`) non-inverted and the **even** GPIO (`_N`)
inverted. Apply that mapping to the vendored library if Task 3 showed a bad image.

**Files:**
- Modify (conditional): `third_party/pico_hdmi/src/video_output.c`
- Modify: `src/spike_hdmi_audio_main.c` (color-bar callback)

- [ ] **Step 1: Patch polarity (only if Task 3's image was bad)**

In `third_party/pico_hdmi/src/video_output.c`, find where it configures `hstx_ctrl_hw->bit[...]`
(noted in Task 1 Step 3). Replace the clock + lane polarity setup so it matches this board's
known-good arrangement from `src/display/hstx_dvi.c:165-173`:

```c
    // FreeWili2 polarity: odd gpio (_P) non-inverted, even gpio (_N) inverted.
    hstx_ctrl_hw->bit[1] = HSTX_CTRL_BIT0_CLK_BITS;                            // GP13 CLK_P
    hstx_ctrl_hw->bit[0] = HSTX_CTRL_BIT0_CLK_BITS | HSTX_CTRL_BIT0_INV_BITS;  // GP12 CLK_N
    for (unsigned lane = 0; lane < 3; ++lane) {
        static const int lane_to_output_bit[3] = {2, 4, 6};
        int b = lane_to_output_bit[lane];
        uint32_t sel = (lane * 10)     << HSTX_CTRL_BIT0_SEL_P_LSB |
                       (lane * 10 + 1) << HSTX_CTRL_BIT0_SEL_N_LSB;
        hstx_ctrl_hw->bit[b + 1] = sel;                            // odd (_P): non-inv
        hstx_ctrl_hw->bit[b    ] = sel | HSTX_CTRL_BIT0_INV_BITS;  // even (_N): inv
    }
```

Keep PicoHDMI's `expand_tmds` / `expand_shift` (its RGB565 encoder) untouched — only the
per-pin `bit[]` polarity/selection changes.

- [ ] **Step 2: Switch the spike to a color-bar pattern**

In `src/spike_hdmi_audio_main.c`, replace the solid-color `scanline_callback` with 8 vertical bars (kept cheap — precomputed per-pixel-pair words):

```c
#define BARS 8
static const uint16_t bar_rgb565[BARS] = {
    0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000
};  // white, yellow, cyan, green, magenta, red, blue, black

static void __scratch_x("") scanline_callback(uint32_t v_scanline, uint32_t active_line, uint32_t *dst) {
    (void)v_scanline; (void)active_line;
    const int bar_w = FRAME_WIDTH / BARS;   // 80 px
    for (int i = 0; i < FRAME_WIDTH / 2; i++) {
        int x = i * 2;
        uint16_t c = bar_rgb565[x / bar_w];
        dst[i] = (uint32_t)c | ((uint32_t)c << 16);  // both pixels in a bar share color
    }
}
```

- [ ] **Step 3: Build**

Run: `powershell -File tools/build.ps1 -HdmiAudioSpike`
Expected: clean build.

- [ ] **Step 4: Commit**

```powershell
git add third_party/pico_hdmi/src/video_output.c src/spike_hdmi_audio_main.c
git commit -m "feat(hdmi-spike): FreeWili2 polarity + color-bar test pattern"
```

- [ ] **Step 5: ON-DEVICE GATE — flash and observe (operator + TV)**

Flash + RTT as in Task 3 Step 6.
**Operator confirms on the TV:** 8 clean, correctly-ordered vertical color bars (white→black left to right), stable and full-screen. This confirms the video path and pins are correct before audio is added.

---

## Task 5: Add the 440 Hz data-island tone (feasibility core)

The decisive step: push audio sample packets into the data-island queue and hear the tone
on the TV. Audio is 48 kHz stereo (mono tone duplicated to L/R), matching PicoHDMI's default.

**Files:**
- Modify: `src/spike_hdmi_audio_main.c`

- [ ] **Step 1: Add the tone-feeding loop**

Add includes/state and a `feed_audio()` modeled on PicoHDMI's `bouncing_box` example,
sourcing samples from our tested `tone_gen`:

```c
#include "spike/tone_gen.h"

#define AUDIO_SAMPLE_RATE 48000u
#define TONE_FREQ_HZ      440u
#define TONE_AMPLITUDE    6000

static tone_gen_t g_tone;
static int g_audio_frame_counter = 0;

static void feed_audio(void) {
    // Keep the data-island queue topped up (same threshold as the upstream example).
    while (hstx_di_queue_get_level() < 200) {
        audio_sample_t samples[4];
        for (int i = 0; i < 4; i++) {
            int16_t s = tone_gen_next(&g_tone);
            samples[i].left = s;
            samples[i].right = s;
        }
        hstx_packet_t packet;
        g_audio_frame_counter = hstx_packet_set_audio_samples(&packet, samples, 4, g_audio_frame_counter);
        hstx_data_island_t island;
        hstx_encode_data_island(&island, &packet, false, DI_HSYNC_ACTIVE);
        hstx_di_queue_push(&island);
    }
}
```

- [ ] **Step 2: Wire it into `main()`**

Before launching core 1, init the tone and set the audio sample rate; prime and then keep
feeding in the frame loop:

```c
    tone_gen_init(&g_tone, TONE_FREQ_HZ, AUDIO_SAMPLE_RATE, TONE_AMPLITUDE);
    pico_hdmi_set_audio_sample_rate(AUDIO_SAMPLE_RATE);

    hstx_di_queue_init();
    video_output_init(FRAME_WIDTH, FRAME_HEIGHT);
    video_output_set_scanline_callback(scanline_callback);
    feed_audio();                                  // prime before core1 starts
    multicore_launch_core1(video_output_core1_run);

    uint32_t last = 0;
    while (1) {
        feed_audio();
        while (video_frame_count == last) { feed_audio(); tight_loop_contents(); }
        last = video_frame_count;
        if ((last % 60) == 0) DIAG("frame %u q=%u\n", (unsigned)last, (unsigned)hstx_di_queue_get_level());
    }
```

(Remove the old audio-free frame loop; this replaces it. Ensure `hstx_di_queue_init()` is
called exactly once.)

- [ ] **Step 3: Build**

Run: `powershell -File tools/build.ps1 -HdmiAudioSpike`
Expected: clean build. If `DI_HSYNC_ACTIVE` is undefined, confirm `video_output.h` is included (it defines it from the mode's hsync width).

- [ ] **Step 4: Commit**

```powershell
git add src/spike_hdmi_audio_main.c
git commit -m "feat(hdmi-spike): 440Hz tone via TERC4 data-island audio at 126 MHz"
```

- [ ] **Step 5: ON-DEVICE GATE — flash and listen (operator + TV)**

Flash + RTT as before. RTT should show `frame N q=...` with the queue level staying healthy (non-zero, not pinned at 0).
**Operator confirms on the TV:** color bars **and an audible steady 440 Hz tone from the TV speaker**.

This is the spike's central success criterion. If the picture shows but there is **no sound**:
- Confirm the sink is a real **HDMI TV with a speaker** (not a DVI monitor).
- Check the TV input's audio isn't muted / is set to the HDMI source.
- In RTT, confirm the queue level is being maintained (if it sits at 0, `feed_audio` isn't keeping up or the queue/ACR isn't configured — note this for the findings doc).

---

## Task 6: Reconcile to 252 MHz (the player's clock)

The player runs `clk_sys = 252 MHz` (for MJPEG decode headroom). PicoHDMI's 480p mode
expects a 25.2 MHz pixel clock; at 126 MHz sys it gets that via `CSR_CLKDIV=5` sourcing HSTX
from `clk_sys`. At 252 MHz we must source `clk_hstx = clk_sys/2 = 126 MHz` (exactly as
`src/display/hstx_dvi.c` does) so the pixel clock stays 25.2 MHz.

**Files:**
- Modify: `src/spike_hdmi_audio_main.c` (clock + vreg)
- Modify (likely): `third_party/pico_hdmi/src/video_output.c` (HSTX clock sourcing)

- [ ] **Step 1: Raise core voltage and set 252 MHz in the spike main**

Replace the `set_sys_clock_khz(126000, true);` line with:

```c
    vreg_set_voltage(VREG_VOLTAGE_1_15);   // required headroom for 252 MHz
    sleep_ms(10);
    set_sys_clock_khz(252000, true);
```

- [ ] **Step 2: Make PicoHDMI source clk_hstx from clk_sys/2**

In `third_party/pico_hdmi/src/video_output.c`, locate the HSTX clock configuration (noted in
Task 1 Step 3). If it sources HSTX directly from `clk_sys` (divide 1), change it to divide by
2 so `clk_hstx = clk_sys / 2`, matching `src/display/hstx_dvi.c:214-219`:

```c
    uint32_t fsys = clock_get_hz(clk_sys);
    clock_configure(clk_hstx, 0, CLOCKS_CLK_HSTX_CTRL_AUXSRC_VALUE_CLK_SYS,
                    fsys, fsys / 2);   // 252 MHz -> 126 MHz HSTX; CSR_CLKDIV 5 -> 25.2 MHz pixel
```

Leave `MODE_HSTX_CSR_CLKDIV` (=5) unchanged. Net pixel clock: 252/2/5 = 25.2 MHz. ✓

> If instead PicoHDMI already derives a fixed HSTX divider from `clk_sys` such that 252 MHz
> yields 25.2 MHz pixel without change, no patch is needed — verify by computing
> `clk_hstx / (CSR_CLKDIV+? )` and confirming 25.2 MHz. Record what you found.

- [ ] **Step 3: Build**

Run: `powershell -File tools/build.ps1 -HdmiAudioSpike`
Expected: clean build.

- [ ] **Step 4: Commit**

```powershell
git add src/spike_hdmi_audio_main.c third_party/pico_hdmi/src/video_output.c
git commit -m "feat(hdmi-spike): run at 252 MHz (clk_hstx = clk_sys/2)"
```

- [ ] **Step 5: ON-DEVICE GATE — flash and observe (operator + TV)**

Flash + RTT. RTT should show `clk_sys=252000 kHz`.
**Operator confirms on the TV:** color bars **and** the 440 Hz tone are both still correct and stable at 252 MHz. (If the picture loses sync or the tone pitch shifts, the pixel/audio clock derivation at 252 MHz is off — capture the RTT and note it; this is exactly the kind of fact the spike exists to find.)

---

## Task 7: Measure scanline-callback CPU cost; write findings

Quantify how expensive PicoHDMI's per-scanline callback is on core 0, so the follow-on
design can judge whether MJPEG decode can coexist with it.

**Files:**
- Modify: `src/spike_hdmi_audio_main.c` (cycle instrumentation)
- Create: `docs/superpowers/findings/2026-06-15-hdmi-audio-spike-results.md`

- [ ] **Step 1: Add cycle counting around the callback body**

Use the Cortex-M DWT cycle counter to measure the callback's own duration. Add near the top
of the file:

```c
#include "hardware/structs/systick.h"
#include "RP2350.h"   // CMSIS: DWT, CoreDebug

static volatile uint32_t g_cb_cycles_max = 0;
static volatile uint32_t g_cb_cycles_last = 0;

static inline void dwt_cycles_enable(void) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}
```

Wrap the color-bar fill in the callback:

```c
static void __scratch_x("") scanline_callback(uint32_t v_scanline, uint32_t active_line, uint32_t *dst) {
    uint32_t t0 = DWT->CYCCNT;
    (void)v_scanline; (void)active_line;
    const int bar_w = FRAME_WIDTH / BARS;
    for (int i = 0; i < FRAME_WIDTH / 2; i++) {
        int x = i * 2;
        uint16_t c = bar_rgb565[x / bar_w];
        dst[i] = (uint32_t)c | ((uint32_t)c << 16);
    }
    uint32_t dt = DWT->CYCCNT - t0;
    g_cb_cycles_last = dt;
    if (dt > g_cb_cycles_max) g_cb_cycles_max = dt;
}
```

Call `dwt_cycles_enable();` once in `main()` before launching core 1, and log periodically:

```c
        if ((last % 60) == 0)
            DIAG("frame %u q=%u cb_cyc last=%u max=%u\n", (unsigned)last,
                 (unsigned)hstx_di_queue_get_level(),
                 (unsigned)g_cb_cycles_last, (unsigned)g_cb_cycles_max);
```

> If the `RP2350.h`/CMSIS DWT path isn't readily available in this SDK setup, fall back to
> the SWD PC-sampling technique from the dev-workflow notes (sample the PC over the probe and
> attribute time to the callback symbol). Record whichever method you used.

- [ ] **Step 2: Build, flash, capture**

Build + flash as before. Watch RTT for several seconds and record steady-state
`cb_cyc max` (worst-case cycles per scanline) and the queue level.

- [ ] **Step 3: Compute headroom and record**

At 252 MHz, one 640×480@60 scanline is `MODE_H_TOTAL_PIXELS / 25.2e6` seconds of pixel time,
but the callback runs during the line buffer fill window. Convert `cb_cyc max` to microseconds
(`cycles / 252`), and compare against the ~6 µs h-blank window PicoHDMI documents. Note the
remaining cycles a co-resident MJPEG decode would have.

- [ ] **Step 4: Write the findings doc**

Create `docs/superpowers/findings/2026-06-15-hdmi-audio-spike-results.md` capturing:
- **Result:** did the TV show bars + play the tone? At 126 MHz? At 252 MHz?
- **Polarity:** did the board need the polarity patch, or did PicoHDMI's default work?
- **Clock:** what change (if any) was needed for 252 MHz; resulting pixel clock.
- **Callback cost:** `cb_cyc max` cycles and µs at 252 MHz; estimated headroom for decode.
- **Resource map:** which DMA channels / PIO / HSTX PicoHDMI claims vs. what `audio.c` and
  `hstx_dvi.c` claim — list any conflicts the real integration must resolve.
- **Recommendation:** reuse PicoHDMI wholesale (replace the static DVI scanout) vs. borrow
  only its TERC4 data-island encoder into the existing zero-IRQ command buffer — with the
  measured reasoning. (This decision was explicitly deferred from the spec to here.)

- [ ] **Step 5: Commit**

```powershell
git add src/spike_hdmi_audio_main.c docs/superpowers/findings/2026-06-15-hdmi-audio-spike-results.md
git commit -m "spike(hdmi-audio): measure scanline-callback cost; record findings + recommendation"
```

---

## Done criteria

The spike is complete when the findings doc answers all four spec success criteria:
1. ✅/❌ TV shows the test pattern **and** plays the tone.
2. Measured callback CPU cost (cycles + µs at 252 MHz) and decode headroom estimate.
3. 252 MHz confirmed workable (and what it took).
4. PicoHDMI vs. existing DMA/PIO/HSTX resource-conflict map.

…and ends with a **reuse-vs-borrow recommendation** for the follow-on feature design. No
player integration, resampling, mono→stereo, hot-plug, or codec/LCD mode-switching is done
here — those belong to that follow-on design.
