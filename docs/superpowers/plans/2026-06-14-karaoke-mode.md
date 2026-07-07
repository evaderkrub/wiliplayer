# Karaoke Mode Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a karaoke mode that captures the FreeWili 2's PDM microphone, mixes it live into the playing movie's audio, and plays the sum out the speaker/headphone, with an UP/DOWN mic-volume control.

**Architecture:** A pure, host-tested mix core (`karaoke_mix`, `pcm_ring`) does the gain/clamp/peak math and buffers filtered mic PCM. A firmware `mic` module captures PDM on PIO0 SM1 + a free-running ping-pong DMA (the IR/audio robustness pattern), decimates it to 16 kHz mono via the vendored ST OpenPDM filter, and exposes `mic_read()`. The audio engine gains a runtime-switchable output buffer size (256 samples ≈ 16 ms while karaoke is on, for ~30 ms monitoring latency) and a one-line mix hook inside `refill()`. The home screen `KARAOKE MODE` entry becomes an ON/OFF toggle; with it on, starting any movie powers the mic and mixes it; UP/DOWN adjust mic gain; HOME exits and powers the mic down.

**Tech Stack:** RP2350B, Pico SDK, PIO + DMA, ST OpenPDM filter (Apache-2.0), NAU88C10 codec (DAC out only), pytest-driven host C harnesses (gcc).

**Spec:** `docs/superpowers/specs/2026-06-14-karaoke-mode-design.md`

**Branch:** `feat/karaoke-mode` (already created; spec already committed).

---

## Deviations applied during execution (Tasks 1–8 done, reviewed, merged-ready pending on-device)

Three intentional changes vs the task text below, decided while implementing:

1. **Decimation runs in a DMA-completion IRQ, not core-0 polling.** Reading the vendored `Open_PDM_Filter_64` showed it emits a *block* of `Fs/1000 = 16` samples per call (consuming 128 PDM bytes), and that MJPEG decode blocks core 0 for ~60 ms while the two 8 ms ping-pong buffers overflow in 16 ms — so core-0 `mic_service()` polling would lose data and corrupt memory. Filtering now happens in a **`DMA_IRQ_1`** handler (`mic_dma_irq_handler` → `mic_filter_half`), priority `0x40` (above audio's `DMA_IRQ_0` at `0x80`) so the short mic ISR preempts the long audio refill. `mic_service()` is now a no-op; nothing calls it. `mic_read()` is called from the audio refill (`DMA_IRQ_0`).
2. **Mic lifecycle:** `mic_start()` is idempotent and called per-file at karaoke playback (seamless across auto-advance); `audio_set_karaoke(karaoke)` is called at *every* file start (256 vs 2048 buffers); the mic is stopped and the toggle cleared only on returning to the home screen. `audio_set_karaoke()` ignores mid-stream calls (media-clock safety).
3. **GPIO29 pad input buffer is explicitly enabled** (`gpio_set_input_enabled`) — the RP2350 PIO-input stuck-0 trap the IR driver already hit.

---

## File structure

**New (pure, host-tested):**
- `src/audio/pcm_ring.h` / `pcm_ring.c` — SPSC `int16_t` ring (single producer = mic filter, single consumer = audio IRQ).
- `src/audio/karaoke_mix.h` / `karaoke_mix.c` — gain-level→scale table, saturating mix-block, peak/VU.
- `tests/host/karaoke_mix_harness.c`, `tests/test_karaoke_mix.py`
- `tests/host/pcm_ring_harness.c`, `tests/test_pcm_ring.py`

**New (firmware):**
- `src/audio/mic.h` / `mic.c` — PDM PIO+DMA capture, OpenPDM decimation, gain/level/peak, MIC_PWR.
- `third_party/pico_pdm/OpenPDMFilter.h` / `OpenPDMFilter.c` — vendored ST filter.
- `third_party/pico_pdm/LICENSE`, `third_party/pico_pdm/README.md` — attribution.

**Modified:**
- `src/audio/audio.h` / `audio.c` — runtime buffer size + mic mix hook + `audio_set_karaoke`.
- `src/player/player.h` / `player.c` — karaoke flag accessors, mic start/stop, UP/DOWN mic gain, OSD.
- `src/player/home.c` — `KARAOKE MODE` row toggles the flag and shows ON/OFF.
- `CMakeLists.txt` — new sources + include dir.

**On-device validation:**
- `docs/superpowers/findings/2026-06-15-karaoke-gates.md` — M1/M2/M3 results.

---

## Task 1: Pure SPSC int16 ring (`pcm_ring`)

**Files:**
- Create: `src/audio/pcm_ring.h`, `src/audio/pcm_ring.c`
- Test: `tests/host/pcm_ring_harness.c`, `tests/test_pcm_ring.py`

- [ ] **Step 1: Write the header**

Create `src/audio/pcm_ring.h`:

```c
// src/audio/pcm_ring.h — single-producer/single-consumer int16 PCM ring.
// Producer = mic filter (core 0 service); consumer = audio DMA-IRQ refill.
// Capacity must be a power of two. Lock-free: free-running head/tail indices,
// a __dmb() (real firmware) orders the payload before the index publish.
#ifndef PCM_RING_H
#define PCM_RING_H
#include <stdint.h>

typedef struct {
    int16_t *buf;
    uint32_t mask;            // capacity-1 (capacity is a power of two)
    volatile uint32_t head;   // producer writes
    volatile uint32_t tail;   // consumer reads
} pcm_ring_t;

// Bind a caller-owned buffer of `capacity` int16 samples (power of two).
void pcm_ring_init(pcm_ring_t *r, int16_t *buf, uint32_t capacity);

// Drop all buffered samples (head=tail). Producer side.
void pcm_ring_reset(pcm_ring_t *r);

uint32_t pcm_ring_avail(const pcm_ring_t *r);   // samples available to read
uint32_t pcm_ring_space(const pcm_ring_t *r);   // free sample slots

// Append up to n samples; returns how many were accepted (ring may fill).
uint32_t pcm_ring_write(pcm_ring_t *r, const int16_t *src, uint32_t n);

// Pop up to n samples; returns how many were produced (may be < n if dry).
uint32_t pcm_ring_read(pcm_ring_t *r, int16_t *dst, uint32_t n);

#endif // PCM_RING_H
```

- [ ] **Step 2: Write the failing test harness + pytest**

Create `tests/host/pcm_ring_harness.c`:

```c
// Host harness for pcm_ring: exercise write/read/wrap, print results.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio/pcm_ring.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: pcm_ring <cmd> ...\n"); return 1; }
    static int16_t storage[8];
    pcm_ring_t r; pcm_ring_init(&r, storage, 8);   // capacity 8

    if (!strcmp(argv[1], "space_empty")) {
        printf("%u %u\n", pcm_ring_avail(&r), pcm_ring_space(&r));   // 0 7
    } else if (!strcmp(argv[1], "write_read")) {
        int16_t in[5] = {10, 20, 30, 40, 50};
        uint32_t w = pcm_ring_write(&r, in, 5);
        int16_t out[5] = {0};
        uint32_t got = pcm_ring_read(&r, out, 5);
        printf("%u %u %d %d %d %d %d\n", w, got,
               out[0], out[1], out[2], out[3], out[4]);
    } else if (!strcmp(argv[1], "overfill")) {
        int16_t in[10] = {1,2,3,4,5,6,7,8,9,10};
        uint32_t w = pcm_ring_write(&r, in, 10);   // capacity-1 = 7 max
        printf("%u %u\n", w, pcm_ring_avail(&r));
    } else if (!strcmp(argv[1], "wrap")) {
        int16_t a[6] = {1,2,3,4,5,6};
        pcm_ring_write(&r, a, 6);
        int16_t tmp[4]; pcm_ring_read(&r, tmp, 4);   // tail advances past 0..3
        int16_t b[4] = {7,8,9,10};
        uint32_t w = pcm_ring_write(&r, b, 4);       // wraps around the buffer
        int16_t out[8]; uint32_t got = pcm_ring_read(&r, out, 8);
        printf("%u %u", w, got);
        for (uint32_t i = 0; i < got; i++) printf(" %d", out[i]);
        printf("\n");
    } else if (!strcmp(argv[1], "read_empty")) {
        int16_t out[3]; uint32_t got = pcm_ring_read(&r, out, 3);
        printf("%u\n", got);
    }
    return 0;
}
```

Create `tests/test_pcm_ring.py`:

```python
# tests/test_pcm_ring.py — SPSC int16 ring, compiled and run on host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("pcm_ring") / "pcm_ring.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "pcm_ring_harness.c"),
                    str(ROOT / "src" / "audio" / "pcm_ring.c")], check=True)
    return exe

def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True,
                          text=True, check=True).stdout.split()

def test_space_empty(harness):
    assert run(harness, "space_empty") == ["0", "7"]   # cap 8 -> usable 7

def test_write_read(harness):
    assert run(harness, "write_read") == ["5", "5", "10", "20", "30", "40", "50"]

def test_overfill_caps_at_capacity_minus_one(harness):
    assert run(harness, "overfill") == ["7", "7"]

def test_wrap_preserves_order(harness):
    # wrote 6, read 4, wrote 4 more (wraps): remaining = 5,6 then 7,8,9,10
    assert run(harness, "wrap") == ["4", "6", "5", "6", "7", "8", "9", "10"]

def test_read_empty_returns_zero(harness):
    assert run(harness, "read_empty") == ["0"]
```

- [ ] **Step 3: Run tests, verify they fail**

Run: `python -m pytest tests/test_pcm_ring.py -v`
Expected: FAIL (link error — `pcm_ring.c` does not exist yet).

- [ ] **Step 4: Write the implementation**

Create `src/audio/pcm_ring.c`:

```c
// src/audio/pcm_ring.c — see pcm_ring.h. Lock-free SPSC; the __dmb() barrier
// is a no-op off-target (host build) and orders payload-before-index on the M33.
#include "audio/pcm_ring.h"
#ifdef PICO_BUILD
#include "hardware/sync.h"
#define RING_DMB() __dmb()
#else
#define RING_DMB() ((void)0)
#endif

void pcm_ring_init(pcm_ring_t *r, int16_t *buf, uint32_t capacity) {
    r->buf = buf;
    r->mask = capacity - 1u;       // capacity must be a power of two
    r->head = 0;
    r->tail = 0;
}

void pcm_ring_reset(pcm_ring_t *r) { r->head = r->tail = 0; }

uint32_t pcm_ring_avail(const pcm_ring_t *r) { return r->head - r->tail; }

uint32_t pcm_ring_space(const pcm_ring_t *r) {
    return r->mask - (r->head - r->tail);   // keep one slot empty (full==empty guard)
}

uint32_t pcm_ring_write(pcm_ring_t *r, const int16_t *src, uint32_t n) {
    uint32_t space = pcm_ring_space(r);
    if (n > space) n = space;
    uint32_t h = r->head;
    for (uint32_t i = 0; i < n; i++) r->buf[(h + i) & r->mask] = src[i];
    RING_DMB();
    r->head = h + n;
    return n;
}

uint32_t pcm_ring_read(pcm_ring_t *r, int16_t *dst, uint32_t n) {
    uint32_t avail = pcm_ring_avail(r);
    if (n > avail) n = avail;
    uint32_t t = r->tail;
    for (uint32_t i = 0; i < n; i++) dst[i] = r->buf[(t + i) & r->mask];
    RING_DMB();
    r->tail = t + n;
    return n;
}
```

- [ ] **Step 5: Run tests, verify they pass**

Run: `python -m pytest tests/test_pcm_ring.py -v`
Expected: PASS (5 passed).

- [ ] **Step 6: Commit**

```bash
git add src/audio/pcm_ring.h src/audio/pcm_ring.c tests/host/pcm_ring_harness.c tests/test_pcm_ring.py
git commit -m "feat(karaoke): add host-tested SPSC int16 PCM ring"
```

---

## Task 2: Pure mix core (`karaoke_mix`)

**Files:**
- Create: `src/audio/karaoke_mix.h`, `src/audio/karaoke_mix.c`
- Test: `tests/host/karaoke_mix_harness.c`, `tests/test_karaoke_mix.py`

- [ ] **Step 1: Write the header**

Create `src/audio/karaoke_mix.h`:

```c
// src/audio/karaoke_mix.h — pure (host-testable) mic mixing math: gain-level
// table, saturating add-mix of mic PCM into movie PCM, and peak/VU. No SDK.
#ifndef KARAOKE_MIX_H
#define KARAOKE_MIX_H
#include <stdint.h>

// Mic gain is a small integer level the user nudges with UP/DOWN.
#define KMIX_GAIN_LEVELS 8       // valid levels 0..8 (0 = mic off)
#define KMIX_GAIN_MAX    8
#define KMIX_GAIN_DEFAULT 4      // ~1.0x at boot

// Q8 multiplier for a gain level (level 0 -> 0, 4 -> 256 == 1.0x, 8 -> 512 == 2x).
// Levels above range clamp to the endpoints.
uint16_t kmix_gain_scale(int level);

// In place: movie[i] = clamp16(movie[i] + ((mic[i]*scale_q8) >> 8)) for i<n.
// `scale_q8` is from kmix_gain_scale(). Saturates to int16 range.
void kmix_block(int16_t *movie, const int16_t *mic, uint32_t n, uint16_t scale_q8);

// Peak absolute value over n samples (for the VU bar). 0 for n==0.
uint16_t kmix_peak(const int16_t *pcm, uint32_t n);

#endif // KARAOKE_MIX_H
```

- [ ] **Step 2: Write the failing test harness + pytest**

Create `tests/host/karaoke_mix_harness.c`:

```c
// Host harness for karaoke_mix: gain table, mix+clamp, peak.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio/karaoke_mix.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: kmix <cmd> ...\n"); return 1; }
    if (!strcmp(argv[1], "scale")) {                 // scale <level>
        printf("%u\n", kmix_gain_scale(atoi(argv[2])));
    } else if (!strcmp(argv[1], "mix")) {            // mix <movie> <mic> <level>
        int16_t movie = (int16_t)atoi(argv[2]);
        int16_t mic = (int16_t)atoi(argv[3]);
        kmix_block(&movie, &mic, 1, kmix_gain_scale(atoi(argv[4])));
        printf("%d\n", movie);
    } else if (!strcmp(argv[1], "peak")) {           // peak <s0> <s1> ...
        int n = argc - 2;
        int16_t pcm[16];
        for (int i = 0; i < n && i < 16; i++) pcm[i] = (int16_t)atoi(argv[2 + i]);
        printf("%u\n", kmix_peak(pcm, n));
    }
    return 0;
}
```

Create `tests/test_karaoke_mix.py`:

```python
# tests/test_karaoke_mix.py — pure mic mixing math, host-compiled.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("kmix") / "kmix.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "karaoke_mix_harness.c"),
                    str(ROOT / "src" / "audio" / "karaoke_mix.c")], check=True)
    return exe

def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True,
                          text=True, check=True).stdout.split()

def test_gain_scale_endpoints(harness):
    assert run(harness, "scale", 0) == ["0"]       # level 0 = mic off
    assert run(harness, "scale", 4) == ["256"]     # 1.0x
    assert run(harness, "scale", 8) == ["512"]     # 2.0x
    assert run(harness, "scale", 99) == ["512"]    # clamp high
    assert run(harness, "scale", -5) == ["0"]      # clamp low

def test_mix_unity(harness):
    # movie 1000 + mic 2000 at 1.0x = 3000
    assert run(harness, "mix", 1000, 2000, 4) == ["3000"]

def test_mix_level_zero_is_passthrough(harness):
    # mic off: movie unchanged
    assert run(harness, "mix", 1000, 30000, 0) == ["1000"]

def test_mix_saturates_high(harness):
    # 30000 + 30000 at 1.0x clamps to int16 max 32767
    assert run(harness, "mix", 30000, 30000, 4) == ["32767"]

def test_mix_saturates_low(harness):
    assert run(harness, "mix", -30000, -30000, 4) == ["-32768"]

def test_peak_abs_max(harness):
    assert run(harness, "peak", 10, -200, 50, -30) == ["200"]
    assert run(harness, "peak", 0) == ["0"]
```

- [ ] **Step 3: Run tests, verify they fail**

Run: `python -m pytest tests/test_karaoke_mix.py -v`
Expected: FAIL (link error — `karaoke_mix.c` missing).

- [ ] **Step 4: Write the implementation**

Create `src/audio/karaoke_mix.c`:

```c
// src/audio/karaoke_mix.c — see karaoke_mix.h. Integer-only, no SDK.
#include "audio/karaoke_mix.h"

// Q8 scale per gain level. Index 4 == 256 (1.0x). Gentle low end, 2x ceiling.
static const uint16_t SCALE_Q8[KMIX_GAIN_MAX + 1] = {
    0, 64, 128, 192, 256, 320, 384, 448, 512,
};

uint16_t kmix_gain_scale(int level) {
    if (level < 0) level = 0;
    if (level > KMIX_GAIN_MAX) level = KMIX_GAIN_MAX;
    return SCALE_Q8[level];
}

static int16_t clamp16(int32_t v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

void kmix_block(int16_t *movie, const int16_t *mic, uint32_t n, uint16_t scale_q8) {
    if (scale_q8 == 0) return;                       // mic off: leave movie as-is
    for (uint32_t i = 0; i < n; i++) {
        int32_t m = ((int32_t)mic[i] * scale_q8) >> 8;
        movie[i] = clamp16((int32_t)movie[i] + m);
    }
}

uint16_t kmix_peak(const int16_t *pcm, uint32_t n) {
    int32_t peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        int32_t a = pcm[i] < 0 ? -(int32_t)pcm[i] : pcm[i];
        if (a > peak) peak = a;
    }
    return (uint16_t)peak;
}
```

- [ ] **Step 5: Run tests, verify they pass**

Run: `python -m pytest tests/test_karaoke_mix.py -v`
Expected: PASS (6 passed).

- [ ] **Step 6: Commit**

```bash
git add src/audio/karaoke_mix.h src/audio/karaoke_mix.c tests/host/karaoke_mix_harness.c tests/test_karaoke_mix.py
git commit -m "feat(karaoke): add host-tested mic gain/mix/peak core"
```

---

## Task 3: Vendor the ST OpenPDM filter

**Files:**
- Create: `third_party/pico_pdm/OpenPDMFilter.h`, `third_party/pico_pdm/OpenPDMFilter.c`, `third_party/pico_pdm/README.md`, `third_party/pico_pdm/LICENSE`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Copy the header from the in-tree reference**

The header already exists in the reference snapshot. Copy it verbatim:

```bash
mkdir -p third_party/pico_pdm
cp experiments/fw2ref/rmpLib/OpenPDMFilter.h third_party/pico_pdm/OpenPDMFilter.h
```

This header (ST, Apache-2.0) declares `Open_PDM_Filter_Init`, `Open_PDM_Filter_64`, `Open_PDM_Filter_128`, and `TPDMFilter_InitStruct`. It already has the `#ifdef PICO_BUILD` hooks (`FILTER_GAIN`, `Gain` field) used by the pico-microphone port.

- [ ] **Step 2: Vendor the matching `.c` from pico-microphone**

The reference snapshot did not include `OpenPDMFilter.c`. Vendor the implementation that matches this exact header — the Arm `pico-microphone` port (the same project the in-tree `pdm_microphone.h` header came from: "Copyright (c) 2021 Arm Limited", Apache-2.0):

- Source: `https://github.com/ArmDeveloperEcosystem/microphone-library-for-pico`
- File: `src/OpenPDMFilter.c`
- Pin to a specific commit and record it in the README (below).

Copy that file to `third_party/pico_pdm/OpenPDMFilter.c` **unmodified**. It must `#include "OpenPDMFilter.h"` (adjust the include path only if needed to `#include "OpenPDMFilter.h"`).

- [ ] **Step 3: Write attribution**

Create `third_party/pico_pdm/README.md`:

```markdown
# pico_pdm — vendored ST OpenPDM decimation filter

`OpenPDMFilter.c/.h` decode a 1-bit PDM microphone stream to 16-bit PCM.

- Origin: STMicroelectronics OpenPDM (Apache-2.0), as ported by Arm's
  `microphone-library-for-pico` (https://github.com/ArmDeveloperEcosystem/microphone-library-for-pico).
- Vendored UNMODIFIED at commit <PIN_THE_COMMIT_SHA_HERE>.
- The header matches `experiments/fw2ref/rmpLib/OpenPDMFilter.h` (the FreeWili
  vendor app uses the same filter), so the FW2 mic setup is known-compatible.
- Built with `-DPICO_BUILD` so the runtime `Gain` field is honored.
```

Create `third_party/pico_pdm/LICENSE` containing the Apache-2.0 license text (copy from the upstream repo's LICENSE).

- [ ] **Step 4: Wire into CMake**

In `CMakeLists.txt`, add the source to the non-spike `add_executable(movieplayer ...)` list (next to the other `src/audio/*.c`):

```cmake
    src/audio/pcm_ring.c
    src/audio/karaoke_mix.c
    src/audio/mic.c
    third_party/pico_pdm/OpenPDMFilter.c
```

(`mic.c` is created in Task 5; add all four lines now and create a stub in Step 5 so the build links — or add `mic.c` in Task 5. To keep this task building, add only `pcm_ring.c`, `karaoke_mix.c`, and `OpenPDMFilter.c` here, and add `mic.c` in Task 5's CMake step.)

Add the include directory to the existing `target_include_directories(movieplayer PRIVATE ...)` line:

```cmake
target_include_directories(movieplayer PRIVATE src src/usb third_party/fatfs third_party/segger_rtt third_party/tjpgd third_party/usbmsc third_party/pico_pdm)
```

Add the `PICO_BUILD` define to the existing `target_compile_definitions(movieplayer PRIVATE ...)` (so the filter honors its runtime `Gain` field):

```cmake
target_compile_definitions(movieplayer PRIVATE BUFFER_SIZE_UP=4096 PICO_BUILD=1)
```

- [ ] **Step 5: Build the firmware (no behavior change yet)**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS. `pcm_ring.c`, `karaoke_mix.c`, and `OpenPDMFilter.c` compile and link; the binary still behaves exactly as before (nothing calls them yet).

- [ ] **Step 6: Commit**

```bash
git add third_party/pico_pdm CMakeLists.txt
git commit -m "build(karaoke): vendor ST OpenPDM filter + wire mix core into firmware"
```

---

## Task 4: `mic` module — PDM capture skeleton (no filter yet)

**Files:**
- Create: `src/audio/mic.h`, `src/audio/mic.c`
- Modify: `CMakeLists.txt`

Pins (from `experiments/fw2ref/FW2Display_pin_definitions.h`): `MIC_CLK`=GPIO28, `MIC_SIG_1`=GPIO29. PIO0 SM0 is I2S, pio1 is IR — use **PIO0 SM1**. DMA: a free-running ping-pong pair (the audio/IR robustness pattern), polled by `mic_service()` — no IRQ.

- [ ] **Step 1: Write the header**

Create `src/audio/mic.h`:

```c
// src/audio/mic.h — PDM microphone capture + decimation to 16 kHz mono PCM.
// PIO0 SM1 clocks MIC_CLK (GPIO28) and shifts in MIC_SIG_1 (GPIO29); a
// free-running ping-pong DMA fills raw PDM byte buffers; mic_service() (core 0)
// drains a completed half, runs the ST OpenPDM /64 filter, and pushes PCM into
// an internal SPSC ring that mic_read() drains from the audio refill.
#ifndef MIC_H
#define MIC_H
#include <stdint.h>
#include <stdbool.h>

// One-time: claim PIO SM + 2 DMA channels, load the PDM program (idle, no power).
void mic_init(void);

// Power the mic (MIC_PWR via the display IO-expander — Task 6) and start the
// PIO+DMA capture + reset the PCM ring. Idempotent.
void mic_start(void);

// Stop capture and power the mic down. Idempotent.
void mic_stop(void);

bool mic_running(void);

// Drain any completed PDM half-buffer -> OpenPDM filter -> PCM ring. Call often
// from the core-0 player loop. Cheap no-op when no half has completed.
void mic_service(void);

// Pop up to n filtered 16 kHz mono PCM samples for the mixer; returns the count
// produced (shortfall = the caller mixes silence). Safe from the audio IRQ.
uint32_t mic_read(int16_t *dst, uint32_t n);

// Mic gain level 0..KMIX_GAIN_MAX (UP/DOWN). Applied at mix time via the scale.
void mic_set_gain(int level);
int  mic_gain(void);

// Recent capture peak (0..32767) for the VU bar; cleared as it is read.
uint16_t mic_peak(void);

#endif // MIC_H
```

- [ ] **Step 2: Write the capture skeleton**

Create `src/audio/mic.c`:

```c
// src/audio/mic.c — see mic.h. PDM-in PIO program is hand-assembled inline,
// matching the audio_i2s.c style (no .pio files in this tree).
#include "audio/mic.h"
#include "audio/pcm_ring.h"
#include "audio/karaoke_mix.h"
#include "audio/mic_power.h"
#include "platform/diag.h"
#include "OpenPDMFilter.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include <string.h>

#define MIC_PIO       pio0
#define MIC_SM        1
#define MIC_CLK_PIN   28
#define MIC_DATA_PIN  29

// Decimation 64: PDM bit rate = 64 * 16000 = 1.024 MHz. The 2-instruction
// program emits one PDM clock per loop (2 PIO cycles/loop), so PIO clock =
// 2 * 1.024 MHz = 2.048 MHz. autopush 8 -> one byte per 8 PDM bits.
#define MIC_DECIMATION   64
#define MIC_PDM_HZ       (MIC_DECIMATION * 16000u)     // 1.024 MHz
#define MIC_PIO_HZ       (2u * MIC_PDM_HZ)             // 2.048 MHz

// One DMA half delivers MIC_PDM_BYTES of PDM = MIC_PDM_BYTES/8 * (something);
// with /64, 64 PDM bits (8 bytes) -> 1 PCM sample. 128 PCM samples per half
// (8 ms at 16 kHz) -> 128*8 = 1024 PDM bytes per half buffer.
#define MIC_PCM_PER_HALF 128
#define MIC_PDM_BYTES    (MIC_PCM_PER_HALF * (MIC_DECIMATION / 8))   // 1024

// PDM-in program: side-set bit 0 drives MIC_CLK; `in pins,1` samples MIC_DATA.
//   0: nop          side 1     ; clock high
//   1: in pins, 1   side 0     ; sample on the falling edge, clock low
// autopush at 8 packs PDM bits into bytes in the RX FIFO.
static const uint16_t pdm_instructions[] = {
    0xb042, // 0: nop          side 1   (mov y,y | side 1)
    0x4001, // 1: in pins, 1   side 0
};
static const struct pio_program pdm_program = {
    .instructions = pdm_instructions,
    .length = 2,
    .origin = -1,
};

static uint8_t pdm_buf[2][MIC_PDM_BYTES];
static int dma_ch[2] = { -1, -1 };
static int next_half;                // the half mic_service() will consume next
static uint pdm_offset;

#define MIC_PCM_RING_CAP 2048        // power of two, ~128 ms at 16 kHz
static int16_t pcm_storage[MIC_PCM_RING_CAP];
static pcm_ring_t pcm;

static TPDMFilter_InitStruct filt;
static volatile bool running;
static int gain_level = KMIX_GAIN_DEFAULT;
static volatile uint16_t peak_latch;

void mic_init(void) {
    pcm_ring_init(&pcm, pcm_storage, MIC_PCM_RING_CAP);

    pdm_offset = pio_add_program(MIC_PIO, &pdm_program);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, pdm_offset, pdm_offset + 1);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, MIC_CLK_PIN);
    sm_config_set_in_pins(&c, MIC_DATA_PIN);
    sm_config_set_in_shift(&c, false, true, 8);        // MSB-first, autopush @ 8
    float div = (float)clock_get_hz(clk_sys) / (float)MIC_PIO_HZ;
    sm_config_set_clkdiv(&c, div);

    pio_gpio_init(MIC_PIO, MIC_CLK_PIN);
    // MIC_DATA is an input; the SM reads it regardless of funcsel, but set the
    // direction explicitly (pull config is handled by the mic hardware bias).
    pio_sm_set_consecutive_pindirs(MIC_PIO, MIC_SM, MIC_CLK_PIN, 1, true);   // clk = output
    pio_sm_set_consecutive_pindirs(MIC_PIO, MIC_SM, MIC_DATA_PIN, 1, false); // data = input
    pio_sm_init(MIC_PIO, MIC_SM, pdm_offset, &c);

    dma_ch[0] = dma_claim_unused_channel(true);
    dma_ch[1] = dma_claim_unused_channel(true);

    // OpenPDM filter: 16 kHz mono, decimation 64.
    filt.Fs = 16000;
    filt.LP_HZ = 8000;
    filt.HP_HZ = 10;
    filt.In_MicChannels = 1;
    filt.Out_MicChannels = 1;
    filt.Decimation = MIC_DECIMATION;
    filt.MaxVolume = 64;
    filt.Gain = 16;
    Open_PDM_Filter_Init(&filt);

    DIAG("mic: init (pio0 sm1, clk=%u data=%u, pdm=%u Hz)\n",
         MIC_CLK_PIN, MIC_DATA_PIN, (unsigned)MIC_PDM_HZ);
}

// Configure both ping-pong DMA channels: PIO RX FIFO -> pdm_buf[b], chained.
static void mic_dma_configure(void) {
    for (int b = 0; b < 2; b++) {
        dma_channel_config dc = dma_channel_get_default_config(dma_ch[b]);
        channel_config_set_read_increment(&dc, false);
        channel_config_set_write_increment(&dc, true);
        channel_config_set_transfer_data_size(&dc, DMA_SIZE_8);
        channel_config_set_dreq(&dc, pio_get_dreq(MIC_PIO, MIC_SM, false));
        channel_config_set_chain_to(&dc, dma_ch[b ^ 1]);
        dma_channel_configure(dma_ch[b], &dc, pdm_buf[b],
                              &MIC_PIO->rxf[MIC_SM], MIC_PDM_BYTES, false);
    }
}

void mic_start(void) {
    if (running) return;
    mic_power_enable(true);            // MIC_PWR via IO-expander (Task 6)
    pcm_ring_reset(&pcm);
    next_half = 0;
    peak_latch = 0;
    pio_sm_set_enabled(MIC_PIO, MIC_SM, false);
    pio_sm_clear_fifos(MIC_PIO, MIC_SM);
    pio_sm_restart(MIC_PIO, MIC_SM);
    pio_sm_exec(MIC_PIO, MIC_SM, pio_encode_jmp(pdm_offset));
    mic_dma_configure();
    dma_channel_start(dma_ch[0]);      // chain keeps both running forever
    pio_sm_set_enabled(MIC_PIO, MIC_SM, true);
    running = true;
    DIAG("mic: start\n");
}

void mic_stop(void) {
    if (!running) return;
    running = false;
    pio_sm_set_enabled(MIC_PIO, MIC_SM, false);
    dma_hw->abort = (1u << dma_ch[0]) | (1u << dma_ch[1]);
    while (dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1]))
        tight_loop_contents();
    mic_power_enable(false);
    DIAG("mic: stop\n");
}

bool mic_running(void) { return running; }

void mic_set_gain(int level) {
    if (level < 0) level = 0;
    if (level > KMIX_GAIN_MAX) level = KMIX_GAIN_MAX;
    gain_level = level;
}
int mic_gain(void) { return gain_level; }

uint16_t mic_peak(void) {
    uint16_t p = peak_latch;
    peak_latch = 0;
    return p;
}

// Filter wiring is added in Task 5.
void mic_service(void) { }
uint32_t mic_read(int16_t *dst, uint32_t n) { (void)dst; (void)n; return 0; }
```

- [ ] **Step 3: Add a temporary `mic_power` stub so it links**

Create `src/audio/mic_power.h`:

```c
// src/audio/mic_power.h — assert MIC_PWR for the PDM mics (display IO-expander).
#ifndef MIC_POWER_H
#define MIC_POWER_H
#include <stdbool.h>
// Enable/disable mic power. Implementation is finalized against on-device Gate
// M1 (the exact IO-expander chip/bitmap at I2C addr 0x23). Until then this is a
// no-op: IR and headphone already work on the expander's power-on defaults, so
// the mics may already be powered.
void mic_power_enable(bool on);
#endif // MIC_POWER_H
```

Create `src/audio/mic_power.c`:

```c
// src/audio/mic_power.c — MIC_PWR control. NO-OP placeholder until Gate M1
// proves whether the display IO-expander (I2C 0x23) must assert MIC_PWR.
#include "audio/mic_power.h"
#include "platform/diag.h"
void mic_power_enable(bool on) {
    DIAG("mic_power: %s (no-op until Gate M1)\n", on ? "on" : "off");
}
```

- [ ] **Step 4: Wire into CMake**

Add to the `add_executable(movieplayer ...)` source list:

```cmake
    src/audio/mic.c
    src/audio/mic_power.c
```

- [ ] **Step 5: Build the firmware**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS. (Nothing calls `mic_*` yet; behavior unchanged.)

- [ ] **Step 6: Commit**

```bash
git add src/audio/mic.h src/audio/mic.c src/audio/mic_power.h src/audio/mic_power.c CMakeLists.txt
git commit -m "feat(karaoke): PDM capture skeleton (PIO0 SM1 + ping-pong DMA)"
```

---

## Task 5: `mic_service` / `mic_read` — decimate PDM to PCM

**Files:**
- Modify: `src/audio/mic.c`

- [ ] **Step 1: Implement the filter drain in `mic_service`**

Replace the two stub functions at the bottom of `src/audio/mic.c` with:

```c
// Which half just completed = the one whose DMA channel is NOT currently busy
// writing AND that we haven't consumed yet. We track next_half and check that
// the OTHER channel is now active (meaning next_half's buffer is full).
void mic_service(void) {
    if (!running) return;
    // A half is ready when its sibling channel is the one now writing.
    while (!dma_channel_is_busy(dma_ch[next_half])) {
        // dma_ch[next_half] finished (chained to the sibling). Filter it.
        const uint8_t *src = pdm_buf[next_half];
        int16_t out[MIC_PCM_PER_HALF];
        // OpenPDM /64: 8 PDM bytes -> 1 PCM sample. Filter per output sample.
        uint16_t tmp[MIC_PCM_PER_HALF];
        for (int i = 0; i < MIC_PCM_PER_HALF; i++) {
            // Filter_64 consumes 8 bytes and yields one sample into tmp[i].
            Open_PDM_Filter_64((uint8_t *)(src + i * (MIC_DECIMATION / 8)),
                               &tmp[i], 1, &filt);
            out[i] = (int16_t)tmp[i];
        }
        uint16_t pk = kmix_peak(out, MIC_PCM_PER_HALF);
        if (pk > peak_latch) peak_latch = pk;
        pcm_ring_write(&pcm, out, MIC_PCM_PER_HALF);   // drop if ring is full

        // Re-arm this channel for the next round and advance.
        dma_channel_set_write_addr(dma_ch[next_half], pdm_buf[next_half], false);
        next_half ^= 1;
    }
}

uint32_t mic_read(int16_t *dst, uint32_t n) {
    return pcm_ring_read(&pcm, dst, n);
}
```

> **Note on the filter call:** `Open_PDM_Filter_64`'s exact output count per call depends on the vendored implementation. If profiling/Gate M1 shows it expects to emit a block of samples per call (not one), adapt the loop to call it once over the whole half-buffer into `tmp[MIC_PCM_PER_HALF]`. Validate the produced sample count on-device (M1 prints RMS).

- [ ] **Step 2: Build the firmware**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS.

- [ ] **Step 3: Commit**

```bash
git add src/audio/mic.c
git commit -m "feat(karaoke): decimate PDM to 16 kHz PCM in mic_service"
```

---

## Task 6: Audio engine — runtime buffer size + mic mix hook

**Files:**
- Modify: `src/audio/audio.h`, `src/audio/audio.c`

- [ ] **Step 1: Add the karaoke control to `audio.h`**

In `src/audio/audio.h`, after `audio_set_gain_shift`, add:

```c
// Karaoke: when enabled, the engine shrinks its I2S output buffer to ~16 ms so
// mic monitoring latency is ~16-32 ms, and refill() mixes live mic PCM
// (mic_read) into the movie audio. The buffer-size change takes effect at the
// next stream prime (audio_stream_start/go), so toggle BEFORE starting a file.
void audio_set_karaoke(bool on);
```

- [ ] **Step 2: Add the runtime buffer size + mix hook to `audio.c`**

In `src/audio/audio.c`:

(a) Add an include near the top (after `#include "audio/codec_nau88c10.h"`):

```c
#include "audio/mic.h"
#include "audio/karaoke_mix.h"
```

(b) After the `#define AUDIO_BUF_SAMPLES 2048` line, add the karaoke buffer size and runtime state:

```c
#define AUDIO_BUF_KARAOKE 256    // ~16 ms at 16 kHz: low-latency mic monitoring
static volatile uint32_t active_buf_samples = AUDIO_BUF_SAMPLES;  // <= AUDIO_BUF_SAMPLES
static volatile bool karaoke_on;
```

(c) Add the setter (near `audio_set_gain_shift`):

```c
void audio_set_karaoke(bool on) {
    karaoke_on = on;
    // Applied at the next prime_and_go(): a live segment keeps its current
    // buffer size until the next file/seek re-primes (karaoke is toggled at the
    // home screen before a movie starts, so this is always a fresh prime).
    active_buf_samples = on ? AUDIO_BUF_KARAOKE : AUDIO_BUF_SAMPLES;
}
```

(d) In `refill()`, in the `SRC_STREAM` case, after the gain-shift loop and BEFORE the `for` loop that writes `d[i]`, insert the mic mix over the decoded `scratch[0..n)`:

```c
        if (take < want && astream_started && !astream_ended) underrun_count++;
        if (karaoke_on && n > 0) {                       // <-- ADD THIS BLOCK
            int16_t mic[AUDIO_BUF_SAMPLES];
            uint32_t got = mic_read(mic, n);
            for (uint32_t i = got; i < n; i++) mic[i] = 0;   // dry = silence
            kmix_block(scratch, mic, n, kmix_gain_scale(mic_gain()));
        }
        break;
```

(e) Replace every use of `AUDIO_BUF_SAMPLES` that refers to the *current playable length* with `active_buf_samples`. Specifically:
- In `refill()` `SRC_TONE`: change the loop bound `i < AUDIO_BUF_SAMPLES` to `i < active_buf_samples`, and `n = AUDIO_BUF_SAMPLES;` to `n = active_buf_samples;`.
- In `refill()` `SRC_STREAM`: change `uint32_t want = AUDIO_BUF_SAMPLES / 2;` to `uint32_t want = active_buf_samples / 2;`.
- In `refill()` trailing silence pad: `for (uint32_t i = n; i < active_buf_samples; i++) d[i] = 0;`
- In `dma_irq0_handler()`: `samples_done += active_buf_samples;`
- In `dma_configure_channels()`: pass `active_buf_samples` as the transfer count to `dma_channel_configure(...)`.
- In `audio_samples_played()`: `return done + (active_buf_samples - remaining);`
- In `audio_stream_pause()`: `samples_done += active_buf_samples - remaining;`

Leave the static array dimension `buf[2][AUDIO_BUF_SAMPLES]`, `scratch[AUDIO_BUF_SAMPLES]`, and `astream_chunk[AUDIO_BUF_SAMPLES / 2]` at the full 2048 (they are the max; `active_buf_samples` only ever shrinks below it).

> **Why this is safe:** `active_buf_samples` is only changed by `audio_set_karaoke()` while the engine is stopped (between files), then read by the IRQ. A 32-bit aligned access is atomic on the M33, same pattern as `gain_shift`. The mic-read in the IRQ is a lock-free ring pop (`pcm_ring_read`) — bounded and non-blocking.

- [ ] **Step 3: Build the firmware**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS.

- [ ] **Step 4: Verify the existing audio tests still pass (no host test for audio.c; rely on build + the existing suite)**

Run: `python -m pytest tests/ -q`
Expected: PASS (all existing host tests green — audio.c is firmware-only and unaffected when `karaoke_on` is false).

- [ ] **Step 5: Commit**

```bash
git add src/audio/audio.h src/audio/audio.c
git commit -m "feat(karaoke): runtime I2S buffer size + mic mix hook in refill"
```

---

## Task 7: Finalize `mic_power` against the IO-expander (Gate M1 prep)

**Files:**
- Modify: `src/audio/mic_power.c`

This task adds the *capability* to assert MIC_PWR; whether it is needed (and the exact bit) is confirmed on-device in Task 9 (Gate M1). Keep the no-op default until M1, then fill the register write.

- [ ] **Step 1: Add the IO-expander write scaffold (compiled, off by default)**

Replace `src/audio/mic_power.c` with:

```c
// src/audio/mic_power.c — MIC_PWR control via the FW2 display IO-expander.
//
// The display-side IO-expander lives at I2C addr 0x23 (decimal 35) on I2C1 (the
// same bus as the codec, GPIO26/27). It gates MIC_PWR (and IR_PWR, HP enables).
// IR and headphone already work on the expander's power-on defaults, so MIC_PWR
// MAY already be asserted. Gate M1 decides: if the mics are silent until this
// write, enable MIC_POWER_DRIVE and fill in the exact register/bit for the part.
#include "audio/mic_power.h"
#include "platform/diag.h"
#include "hardware/i2c.h"

#define IOEXP_I2C        i2c1
#define IOEXP_ADDR       0x23
// TODO(Gate M1): confirm the expander part and its output-register layout, then
// set MIC_POWER_DRIVE=1 and the correct register/bit below. MIC_PWR is logical
// pin index 15 in fw2IOExpanderDisplay.h's enum (output-port byte 1, bit 7).
#define MIC_POWER_DRIVE  0

void mic_power_enable(bool on) {
#if MIC_POWER_DRIVE
    // Read-modify-write the output port byte that holds MIC_PWR, then write back.
    // Exact register addresses depend on the confirmed part (M1). Placeholder
    // shape for a TCA6424-class 24-bit expander (output port 1 = reg 0x05):
    uint8_t reg = 0x05;                 // CONFIRM on M1
    uint8_t val = 0;
    i2c_write_blocking(IOEXP_I2C, IOEXP_ADDR, &reg, 1, true);
    i2c_read_blocking(IOEXP_I2C, IOEXP_ADDR, &val, 1, false);
    if (on) val |= (1u << 7); else val &= ~(1u << 7);   // MIC_PWR = bit 7
    uint8_t out[2] = { reg, val };
    i2c_write_blocking(IOEXP_I2C, IOEXP_ADDR, out, 2, false);
    DIAG("mic_power: %s (ioexp 0x%02x reg 0x%02x = 0x%02x)\n",
         on ? "on" : "off", IOEXP_ADDR, reg, val);
#else
    DIAG("mic_power: %s (no-op; MIC_POWER_DRIVE off)\n", on ? "on" : "off");
#endif
}
```

- [ ] **Step 2: Build the firmware**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS (no behavior change; `MIC_POWER_DRIVE` is 0).

- [ ] **Step 3: Commit**

```bash
git add src/audio/mic_power.c
git commit -m "feat(karaoke): scaffold MIC_PWR IO-expander write (off until Gate M1)"
```

---

## Task 8: Player + home glue — toggle, mic lifecycle, UP/DOWN, OSD

**Files:**
- Modify: `src/player/player.h`, `src/player/player.c`, `src/player/home.c`, `src/main.c`

- [ ] **Step 1: Add karaoke flag accessors to `player.h`**

In `src/player/player.h`, after `player_out_mode`, add:

```c
// Karaoke toggle (RAM only). Set from the home screen; read when a movie starts.
bool player_karaoke_enabled(void);
void player_set_karaoke(bool on);
```

- [ ] **Step 2: Implement the flag + mic includes in `player.c`**

In `src/player/player.c`:

(a) Add includes after `#include "audio/codec_nau88c10.h"`:

```c
#include "audio/mic.h"
#include "audio/karaoke_mix.h"
```

(b) After `static out_mode_t out_mode = OUT_BOTH;`, add:

```c
static bool karaoke_enabled;        // home toggle; gates mic start at file play

bool player_karaoke_enabled(void) { return karaoke_enabled; }
void player_set_karaoke(bool on)  { karaoke_enabled = on; }
```

(c) Add a mic OSD helper next to `osd_show_vol()`:

```c
// Mic level/volume bar: "MIC ####----" (filled = gain level out of the max).
static void osd_show_mic(void) {
    char msg[20] = "MIC ";
    int bars = mic_gain();                       // 0..KMIX_GAIN_MAX
    for (int i = 0; i < KMIX_GAIN_MAX; i++)
        msg[4 + i] = i < bars ? '#' : '-';
    msg[4 + KMIX_GAIN_MAX] = 0;
    osd_show(msg, 2000);
}
```

- [ ] **Step 3: Start/stop the mic around playback in `play_file()`**

In `play_file()`, immediately after the existing `if (has_audio) audio_stream_start();` line (~line 519), add:

```c
    bool karaoke = karaoke_enabled && has_audio;
    if (karaoke) {
        audio_set_karaoke(true);     // shrink buffers BEFORE the first go()
        mic_start();
    }
```

At EVERY `return` in `play_file()` that ends the file (PLAY_END, PLAY_NEXT, PLAY_PREV, PLAY_HOME, PLAY_ERR, PLAY_ABORT), the mic must be stopped and karaoke buffers restored. The cleanest single chokepoint: wrap the body so all exits funnel through cleanup. Implement by adding a helper and replacing the `return PLAY_*;` sites — but to keep edits local and explicit, add this cleanup at the two structural exits that already exist:

- The audio teardown is centralized at the loop's terminal points. Add immediately **before** `return PLAY_END;` (after `audio_stop();` in the END branch), and rely on the caller for the rest:

Instead of editing every return, stop the mic in the **caller** (`player_loop`), which already calls `audio_stop()` on every home/abort path and after each file. In `player_loop()`'s file loop, after `play_result_t r = play_file();` (~line 745), add:

```c
            if (karaoke_enabled) { mic_stop(); audio_set_karaoke(false); }
```

> This stops the mic after each file. If karaoke is still enabled and the next file auto-advances, `play_file()` re-starts it. HOME clears the flag (Step 5) so it won't restart.

- [ ] **Step 4: UP/DOWN mic gain during playback in `poll_controls()`**

In `poll_controls()` (the `switch (c)` block, after the `IR_CMD_SEEK_BACK` case), add:

```c
        case IR_CMD_UP:
            if (karaoke_enabled) { mic_set_gain(mic_gain() + 1); osd_show_mic(); }
            break;
        case IR_CMD_DOWN:
            if (karaoke_enabled) { mic_set_gain(mic_gain() - 1); osd_show_mic(); }
            break;
```

Also call `mic_service()` once per control poll so the filter keeps draining. At the top of `poll_controls()`, right after `osd_tick();`, add:

```c
    if (karaoke_enabled) mic_service();
```

> `mic_service()` is also needed during the pacing wait. Add `if (karaoke_enabled) mic_service();` inside the audio pacing `while` loop in `play_file()` (the `while (target > 0 && ...)` loop), right after `tight_loop_contents();` is reached — i.e. add `mic_service();` as the first statement inside that while body, guarded by `if (karaoke_enabled)`. This keeps the PCM ring fed (~8 ms cadence) even while paced.

- [ ] **Step 5: HOME clears the toggle**

In `player_loop()`, at the top of the `for (;;)` (the `// ---- HOME ----` section), after `audio_stop();`, add:

```c
        if (karaoke_enabled) { mic_stop(); audio_set_karaoke(false); }
```

This guarantees the mic is off and buffers are restored whenever we land on the home screen (HOME/BACK, unplug, or error). The toggle itself stays as the user set it; it is the user's choice to turn it off via the home entry (Step 6). (If the spec's "HOME turns karaoke off" should also clear the toggle, additionally set `karaoke_enabled = false;` here.)

> **Decision:** per the spec ("HOME exits and powers the mic down ... clears the karaoke toggle"), set `karaoke_enabled = false;` here as well.

So the block is:

```c
        if (karaoke_enabled) {
            mic_stop();
            audio_set_karaoke(false);
            karaoke_enabled = false;     // spec: HOME clears the toggle
        }
```

- [ ] **Step 6: Home entry toggles karaoke + shows ON/OFF**

In `src/player/home.c`:

(a) Add the include (after `#include "player/player.h"`):

```c
// (player.h already included; provides player_set_karaoke / player_karaoke_enabled)
```

(b) In `entry_text()`, change the Karaoke row to reflect state:

```c
    if (idx == 1) {
        snprintf(buf, cap, "> KARAOKE MODE: %s",
                 player_karaoke_enabled() ? "ON" : "OFF");
        return;
    }
```

(c) In `home_run()`'s `IR_CMD_PLAYPAUSE` handler, replace the `show_karaoke()` branch with a toggle:

```c
                else if (k == HOME_KIND_KARAOKE) {
                    player_set_karaoke(!player_karaoke_enabled());
                    redraw = 1;
                }
```

(d) Delete the now-unused `show_karaoke()` function (and its `static const char *const L[]`) to avoid a `-Werror` unused-function warning.

- [ ] **Step 7: Initialize the mic at boot**

In `src/main.c`, find where `audio_init()` is called and add `mic_init();` immediately after it (so the PIO SM + DMA channels are claimed once at startup). Add `#include "audio/mic.h"` to `main.c`'s includes.

- [ ] **Step 8: Build the firmware + run host tests**

Run: `pwsh -File tools/build.ps1`
Expected: SUCCESS.

Run: `python -m pytest tests/ -q`
Expected: PASS (all existing + new host tests; the glue is firmware-only).

- [ ] **Step 9: Commit**

```bash
git add src/player/player.h src/player/player.c src/player/home.c src/main.c
git commit -m "feat(karaoke): home toggle, mic lifecycle, UP/DOWN gain, OSD"
```

---

## Task 9: On-device bring-up — Gates M1 / M2 / M3

**Files:**
- Create: `docs/superpowers/findings/2026-06-15-karaoke-gates.md`
- Possibly modify: `src/audio/mic_power.c` (M1 result), `src/audio/mic.c` (filter tuning)

> Hardware-in-the-loop. Use `tools/build.ps1` → `tools/flash.ps1` (kill stale openocd first) → `tools/rtt.ps1 -Seconds N`. Drive the remote with the bench FreeWili IR sender (autonomous). Beep + wait-for-OK before each interactive capture (per the hardware-test-signaling memory).

- [ ] **Step 1: Gate M1 — mic produces signal**

Add a temporary RTT diagnostic in the **filter path** (`mic_filter_half` in `mic.c`, which runs in the `DMA_IRQ_1` handler — `mic_service()` is a no-op now), throttled to ~once/250 ms via a static counter: `DIAG("mic: rms=%u peak=%u avail=%u\n", ...)` over the just-filtered 128-sample block (compute RMS inline, reuse `kmix_peak`). Keep ISR work minimal (don't DIAG every half). Build, flash. With the mic capturing (force `mic_start()` at boot temporarily, or enter karaoke + play), tap/speak at the mic and watch RTT:
- If RMS rises with sound → mics are powered on defaults; **leave `MIC_POWER_DRIVE` at 0**.
- If RMS is flat/zero → set `MIC_POWER_DRIVE=1` in `mic_power.c`, confirm the expander part + the MIC_PWR register/bit (probe I2C 0x23; cross-check against the FW2 vendor `fw2IOExpanderDisplay` mapping: MIC_PWR is enum index 15 = output port 1, bit 7), rebuild, retry.
- Confirm the filtered output isn't garbage (silence floor low, speech raises RMS). Tune `filt.Gain` / `MIC_PCM_PER_HALF` / decimation if the level is too low/clipped or the sample count per `Open_PDM_Filter_64` call differs from the assumed 1.

Record the answer (power needed? gain? sample-rate sanity) in the findings doc. Remove the temporary boot-time `mic_start()` and trim the RMS DIAG to once/sec.

- [ ] **Step 2: Gate M2 — latency + load**

Enable karaoke, play a movie. Confirm via RTT `fps=`/`underruns=`/`ring_low=` that 256-sample buffers do not raise underruns under decode + USB streaming + DVI. Listen: monitoring latency should feel immediate (~tens of ms), not a slapback echo. If underruns appear, bump `AUDIO_BUF_KARAOKE` to 512 (still ~32 ms) and re-measure. Record numbers.

- [ ] **Step 3: Gate M3 — full karaoke UX**

With the IR sender:
- Home: select `KARAOKE MODE` → row shows `ON`; select again → `OFF` (toggle works, redraws).
- With ON, pick a movie → mic mixes into the speaker; sing/tap and hear it live.
- UP/DOWN change the mic level (OSD `MIC ####----` updates, audible level change).
- `VOL+/-` still change the movie volume independently.
- SLEEP routes speaker↔headphone with the mic mix intact; no pop on the buffer-size switch at file start (DAC mute bracket covers it).
- HOME exits to the home screen, mic powers down (RTT `mic: stop`), and the `KARAOKE MODE` row reads `OFF` again (toggle cleared).
- Auto-advance with karaoke still on (don't press HOME, let a movie end): next movie re-starts the mic.

Record pass/fail per item in the findings doc. File any follow-ups (e.g. optional movie-duck if clipping is harsh; both-mic summing) as deferred.

- [ ] **Step 4: Commit findings (+ any M1/M2 tuning)**

```bash
git add docs/superpowers/findings/2026-06-15-karaoke-gates.md src/audio/mic_power.c src/audio/mic.c src/audio/audio.c
git commit -m "test(karaoke): on-device gates M1/M2/M3 + tuning"
```

---

## Task 10: Finish the branch

- [ ] **Step 1: Full regression**

Run: `python -m pytest tests/ -q` — Expected: all PASS.
Run: `pwsh -File tools/build.ps1` (USB build) and `pwsh -File tools/build.ps1 -Flash`-equivalent flash; also build the flash source variant if part of CI (`-DMOVIE_SOURCE_FLASH=ON`). Expected: both green.

- [ ] **Step 2: Invoke `superpowers:finishing-a-development-branch`**

Use the skill to merge `feat/karaoke-mode` into `main` (matching how the home-screen and stage branches were merged), update the FreeWili movie-player status memory, and delete the branch.

---

## Self-review notes (addressed)

- **Spec §2 (toggle + pick-a-movie + UP/DOWN + HOME-off):** Tasks 8.3–8.6.
- **Spec §3 (MIC_PWR IO-expander unknown):** Tasks 7 + 9.1 (Gate M1).
- **Spec §4 (256-sample buffers, mix in refill):** Task 6; validated Task 9.2 (M2).
- **Spec §5.1 (mic module, PIO0 SM1, OpenPDM /64, one mic):** Tasks 3–5.
- **Spec §5.5 (LCD-only OSD):** Task 8.2 reuses `osd_show` (LCD letterbox pattern).
- **Spec §7 (host tests for mix/gain/peak/ring):** Tasks 1–2.
- **Spec §8 gates M1/M2/M3:** Task 9.
- **Type consistency:** `mic_read`, `mic_service`, `mic_set_gain`, `mic_gain`, `mic_peak`, `kmix_block`, `kmix_gain_scale`, `kmix_peak`, `pcm_ring_*`, `audio_set_karaoke`, `player_karaoke_enabled`/`player_set_karaoke` are used with identical signatures across tasks.
- **Deferred (spec §9):** movie-duck, both-mic summing, DVI mic OSD, flash persistence — not in this plan by design.
