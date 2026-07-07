# HDMI-Audio Output — Production Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A movie selected on the player outputs its video AND its own audio over HDMI to a TV (continuous, gap-free, lip-sync OK), with the on-device LCD + codec/speaker off, MJPEG decode still realtime, and total SRAM within the 520 KB ceiling.

**Architecture:** Fold the proven `feat/hdmi-audio-spike` TERC4-island graft into production `hstx_dvi.c` as a boot-latched mode. A persisted flash flag (toggled by a long-press-STAR + on-screen confirm, applied on reboot) selects Normal mode (today's LCD+codec, untouched) vs HDMI-audio mode (HSTX video + data-island audio, LCD+codec never inited). Movie audio = decoder's 16 kHz mono PCM resampled ×3 to 48 kHz + duped to stereo, drained by the per-frame refresh IRQ. The +83 KB island command buffer shares SRAM (via a union) with the normal-mode-only LCD/audio buffers, since only one mode's buffers are ever live per boot.

**Tech Stack:** C / Raspberry Pi Pico SDK 2.2.0, RP2350B (PICO_BOARD=freewili2), HSTX, ARM GCC 14.2, CMake+Ninja, host unit tests in pytest-driving-gcc harnesses. clk_sys 252 MHz, clk_hstx = clk_sys/2 = 25.2 MHz pixel.

**Spec:** `docs/superpowers/specs/2026-06-16-hdmi-audio-production-design.md`
**Spike findings (authoritative):** `docs/superpowers/findings/2026-06-15-hdmi-audio-graft-results.md` (branch `feat/hdmi-audio-spike`)
**Working branch:** `feat/hdmi-audio` (already created off `main`).

---

## Conventions & key facts (read once)

- **Build:** `powershell -File tools/build.ps1` (add `-Clean` after CMake changes). ELF → `C:/buildfiles/movieplayer/movieplayer.elf`. **Flash:** `powershell -File tools/flash.ps1`.
- **Host tests:** `python -m pytest tests/ -q` (expect the existing 19 to keep passing). Pattern: a `tests/host/<name>_harness.c` compiled with `gcc -Wall -Werror -I src`, driven by `tests/test_<name>.py`. Pure-logic modules only (no SDK headers).
- **No UART.** On-device diagnosis = SWD register/memory reads or RTT (see `freewili-dev-workflow` memory). Probe wedges (CMD_INFO failed) → power-cycle board + replug debug USB; `Get-Process openocd | Stop-Process -Force` before flashing.
- **SRAM budget (the #1 risk):** plain-DVI `framebuf` ≈ 289 KB; island version ≈ 372 KB used (array sized 100160 dwords ≈ 391 KB). Stage 6 left ~24 KB headroom with the 480×288 plain build. Net HDMI cost over today ≈ `island_extra(+83 KB) − freed_LCD_codec(~70 KB)`. Projected ~11 KB headroom WITH the union — verify at G0 before union surgery.
- **Spike source to port (read via `git show feat/hdmi-audio-spike:<path>`):**
  - `src/display/hstx_dvi.c` — island build path + VSYNC-first reorder + `g_island_payload_off[]` + `hstx_frame_irq()` (all under `#ifdef SPIKE_HDMI_AUDIO_ISLANDS`).
  - `src/spike/hstx_audio_islands.{c,h}` — `audio_build_island_{border,blank,video}_line()`, `AUDIO_ISLAND_PAYLOAD_OFFSET`.
  - `src/spike/tone_gen.{c,h}` — sine LUT (reference only; replaced by the ring in production).
  - `src/spike_hdmi_audio_main.c` — `frame_refresh()` (the island-fill loop), the static AVI/audio-infoframe/ACR seeding, 200-island distribution. This is the reference for the production refresh.
  - `third_party/pico_hdmi/{include,src}` — `hstx_packet.{c,h}` (pure encoder) + `hstx_data_island_queue.c`.
- **A/V master clock:** today `audio_samples_played()` (`src/audio/audio.c:234`) reads `samples_done` (`audio.c:37`), advanced in `dma_irq0_handler()` (`audio.c:130`). The player's sync loop waits on it at `src/player/player.c:751`. In HDMI mode the codec is OFF, so this counter must be re-sourced to the refresh-IRQ drain.
- **Init order (`src/main.c:24-57`):** `board_init` → `ioexp_init` → `st7796_init` → `audio_init` → `mic_init` → `ir_init` → charger → PSRAM → `hstx_dvi_init` → core1 launch (`source_run`) → `player_loop`. The boot-flag branch gates `st7796_init` + `audio_init` + `mic_init`.
- **`DMA_IRQ_0`:** claimed exclusively by `audio.c` (`audio.c:177`) AND by the HDMI refresh. Mutually exclusive by mode; HDMI mode must NOT call `audio_init` so audio never claims it.
- **Toggle control decision:** there is **no unmapped Roku button** (all 16 are mapped in `src/input/ir_roku.h`). Resolution: **long-press (hold) STAR** triggers the HDMI-audio toggle+confirm; short-press STAR keeps the BOTH/LCD/DVI output cycle. Uses the existing `is_repeat` hold detection in `player_global_cmd()` (`player.c:138`).

---

## File structure

**New files:**
- `src/player/config_store.h` / `src/player/config_store.c` — persisted flash config (mode flag), XIP-safe write + reboot. Generic key/struct with room to grow.
- `src/audio/resample.h` / `src/audio/resample.c` — pure 16 kHz mono → 48 kHz stereo ×3 upsampler. Host-testable.
- `src/audio/hdmi_audio_ring.h` / `src/audio/hdmi_audio_ring.c` — SPSC 48 kHz stereo ring drained by the refresh IRQ. Host-testable.
- `src/display/hstx_audio_islands.h` / `src/display/hstx_audio_islands.c` — ported from `src/spike/`, the island line builders.
- `src/player/hdmi_mode.h` — small shared header: `bool hdmi_audio_mode(void)` boot-latched accessor + mode enum.
- `tests/host/config_store_harness.c`, `tests/test_config_store.py`
- `tests/host/resample_harness.c`, `tests/test_resample.py`
- `tests/host/hdmi_audio_ring_harness.c`, `tests/test_hdmi_audio_ring.py`

**Modified files:**
- `CMakeLists.txt` — add `third_party/pico_hdmi/src/{hstx_packet,hstx_data_island_queue}.c`, `src/display/hstx_audio_islands.c`, the new `src/audio/*` and `src/player/config_store.c`; add include dir; (no spike main).
- `src/display/hstx_dvi.c` / `src/display/hstx_dvi.h` — island build path, VSYNC-first reorder, offset table, per-frame refresh IRQ, all selected at runtime by the boot flag; `hstx_dvi_init_hdmi_audio()` entry.
- `src/main.c` — boot-flag branch.
- `src/player/player.c` — long-press-STAR toggle + confirm; A/V master-clock source switch in HDMI mode.
- `src/audio/audio.c` — expose a small "feed PCM to HDMI path" tap + HDMI-mode samples-played counter (no codec).
- `src/video/decode_mjpeg.c` — (union only) point strip buffers into the shared arena.
- `tools/build.ps1` — add a `-HdmiAudioMeasure` switch for the G0 sizing build (compile define only).

---

## Phase A — De-risk SRAM first (Gate G0)

> Rationale: the union surgery (Phase E) is invasive. Measure the real overflow BEFORE doing it, so we know exactly how much SRAM to reclaim (and whether the HDMI video height must drop below 288).

### Task 1: G0 sizing build — measure island-framebuf overflow with the full player

**Files:**
- Modify: `src/display/hstx_dvi.c` (framebuf sizing), `tools/build.ps1`, `CMakeLists.txt`

- [ ] **Step 1: Add a measure-only compile switch**

In `tools/build.ps1` param block add `[switch]$HdmiAudioMeasure`, and in the cmake invocation add:
```powershell
"-DMOVIE_HDMI_AUDIO_MEASURE=$(if ($HdmiAudioMeasure) { 'ON' } else { 'OFF' })"
```
In `CMakeLists.txt` after the existing `option(...)` lines add:
```cmake
option(MOVIE_HDMI_AUDIO_MEASURE "size the HSTX command buffer for HDMI islands (G0 SRAM probe)" OFF)
```
and in the `else()` (full player) branch, after `target_compile_definitions(movieplayer PRIVATE BUFFER_SIZE_UP=4096 PICO_BUILD=1)`:
```cmake
if (MOVIE_HDMI_AUDIO_MEASURE)
    target_compile_definitions(movieplayer PRIVATE MOVIE_HDMI_AUDIO_MEASURE=1)
endif()
```

- [ ] **Step 2: Size the framebuf to the island layout under the measure flag**

In `src/display/hstx_dvi.c`, locate the `HSTX_CMDBUF_DWORDS` definition. Add a measure-mode arm that uses the spike's island sizing formula (copy the exact expression from `git show feat/hdmi-audio-spike:src/display/hstx_dvi.c`, the `#ifdef SPIKE_HDMI_AUDIO_ISLANDS` branch — the `1600u + 4096 + VID_H_MAX*(54+VID_W_MAX/2) + (480-VID_H_MAX)*51` form):
```c
#if defined(MOVIE_HDMI_AUDIO_MEASURE)
#define HSTX_CMDBUF_DWORDS \
    (1600u + 4096u + \
     (unsigned)HSTX_VID_H_MAX * (54u + HSTX_VID_W_MAX / 2u) + \
     (unsigned)(MODE_V_ACTIVE_LINES - HSTX_VID_H_MAX) * 51u)
#else
/* ...existing plain-DVI sizing unchanged... */
#endif
```
(This only enlarges the static array; no behavior change. `MODE_V_ACTIVE_LINES` = 480; if not defined in main's hstx_dvi.c, add `#define MODE_V_ACTIVE_LINES 480` near the other mode constants.)

- [ ] **Step 3: Build the measure variant**

Run: `powershell -File tools/build.ps1 -Clean -HdmiAudioMeasure`
Expected: either it links (capture `size`) OR the linker prints `region 'RAM' overflowed by N bytes`. Both are valid G0 data.

- [ ] **Step 4: Record the budget**

Run: `& "$env:USERPROFILE/.pico-sdk/toolchain/14_2_Rel1/bin/arm-none-eabi-size.exe" -A C:/buildfiles/movieplayer/movieplayer.elf` (use `size -A`; data+bss is the real RAM figure — see `freewili-hstx-dvi` memory).
Compute headroom vs 520 KB (532480 bytes) main SRAM. Record:
- bytes over/under budget with the island-sized framebuf and the FULL player (USB/FatFs/PSRAM-ring/decoder/LCD/codec) resident.
- This is **Gate G0**. If it fits with margin → union may be unnecessary (note it, Phase E becomes optional). If it overflows by `≤ ~70 KB` → the union (which frees ~70 KB of LCD/audio buffers) is the fix. If it overflows by `> ~70 KB` → **STOP and reduce `HSTX_VID_H_MAX`** for HDMI mode (each line dropped saves ~`(54+240)`≈294 dwords ≈ 1.15 KB) until it fits; record the required height.

- [ ] **Step 5: Commit the measurement harness + findings note**

Write the numbers into a short `docs/superpowers/findings/2026-06-16-hdmi-audio-g0-sram.md` (overflow bytes, chosen HDMI height, whether union is required).
```bash
git add tools/build.ps1 CMakeLists.txt src/display/hstx_dvi.c docs/superpowers/findings/2026-06-16-hdmi-audio-g0-sram.md
git commit -m "chore(hdmi-audio): G0 SRAM sizing probe + measurement"
```

---

## Phase B — Pure host-testable units (TDD)

### Task 2: Flash config store (CRC + serialize)

**Files:**
- Create: `src/player/config_store.h`, `src/player/config_store.c`, `tests/host/config_store_harness.c`, `tests/test_config_store.py`

The pure (host-testable) part is the blob format + CRC + validate/parse. The flash read/write+reboot is RP2350-only and added in Task 9 (guarded so the host build excludes it).

- [ ] **Step 1: Write the failing test**

`tests/test_config_store.py`:
```python
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("cs") / "cs.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "config_store_harness.c")],
                   check=True)
    return exe

def run(h, *args):
    return subprocess.run([str(h), *args], capture_output=True, text=True, check=True).stdout.strip()

def test_roundtrip_hdmi_on(harness):
    # serialize hdmi=1 -> parse back -> expect "valid hdmi=1"
    assert run(harness, "roundtrip", "1") == "valid hdmi=1"

def test_roundtrip_hdmi_off(harness):
    assert run(harness, "roundtrip", "0") == "valid hdmi=0"

def test_bad_magic_is_invalid(harness):
    # corrupt magic -> parse -> safe default (invalid -> hdmi=0)
    assert run(harness, "badmagic") == "invalid"

def test_bad_crc_is_invalid(harness):
    assert run(harness, "badcrc") == "invalid"
```

- [ ] **Step 2: Run it, verify it fails**

Run: `python -m pytest tests/test_config_store.py -q`
Expected: FAIL (harness/source missing → gcc compile error).

- [ ] **Step 3: Write the module**

`src/player/config_store.h`:
```c
// src/player/config_store.h — persisted player config (one flash sector).
// Pure format/CRC logic is host-tested; flash I/O is RP2350-only (PICO_BUILD).
#ifndef CONFIG_STORE_H
#define CONFIG_STORE_H
#include <stdint.h>
#include <stdbool.h>

#define CONFIG_MAGIC   0x4657434Du  /* "MCWF" */
#define CONFIG_VERSION 1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  hdmi_audio;   // 0 = normal, 1 = HDMI-audio mode
    uint8_t  _reserved;    // room to grow; keep struct 4-byte aligned
    uint32_t crc;          // crc32 over the preceding bytes
} config_blob_t;

// Pure helpers (host-testable):
uint32_t config_crc32(const void *data, uint32_t len);   // standard CRC-32 (poly 0xEDB88320)
void     config_blob_init(config_blob_t *b, uint8_t hdmi_audio); // fills magic/version/crc
bool     config_blob_valid(const config_blob_t *b);      // magic+version+crc check

// Device-side (PICO_BUILD only; defined in config_store.c under #ifdef PICO_BUILD):
uint8_t  config_load_hdmi_audio(void);   // read flash sector; 0 if absent/invalid
void     config_save_and_reboot(uint8_t hdmi_audio); // write sector + watchdog_reboot
#endif
```
`src/player/config_store.c` (pure portion always compiled; flash portion guarded):
```c
#include "player/config_store.h"
#include <string.h>

uint32_t config_crc32(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

void config_blob_init(config_blob_t *b, uint8_t hdmi_audio) {
    b->magic = CONFIG_MAGIC;
    b->version = CONFIG_VERSION;
    b->hdmi_audio = hdmi_audio;
    b->_reserved = 0;
    b->crc = config_crc32(b, (uint32_t)(sizeof *b - sizeof b->crc));
}

bool config_blob_valid(const config_blob_t *b) {
    if (b->magic != CONFIG_MAGIC) return false;
    if (b->version != CONFIG_VERSION) return false;
    return b->crc == config_crc32(b, (uint32_t)(sizeof *b - sizeof b->crc));
}

#ifdef PICO_BUILD
/* Flash I/O added in Task 9. */
#endif
```
`tests/host/config_store_harness.c`:
```c
#include <stdio.h>
#include <string.h>
#include "player/config_store.h"
#include "player/config_store.c"   /* pull in pure functions for host test */

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "roundtrip") == 0) {
        config_blob_t b; config_blob_init(&b, (uint8_t)(argv[2][0] - '0'));
        if (config_blob_valid(&b)) printf("valid hdmi=%d\n", b.hdmi_audio);
        else printf("invalid\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "badmagic") == 0) {
        config_blob_t b; config_blob_init(&b, 1); b.magic = 0xDEADBEEFu;
        printf(config_blob_valid(&b) ? "valid hdmi=%d\n" : "invalid\n", b.hdmi_audio);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "badcrc") == 0) {
        config_blob_t b; config_blob_init(&b, 1); b.crc ^= 0xFFu;
        printf(config_blob_valid(&b) ? "valid hdmi=%d\n" : "invalid\n", b.hdmi_audio);
        return 0;
    }
    return 1;
}
```
(Note: harness `#include`s the `.c` so the host build needs no separate link; `PICO_BUILD` is undefined on host so the flash section is excluded.)

- [ ] **Step 4: Run tests, verify pass**

Run: `python -m pytest tests/test_config_store.py -q`
Expected: 4 passed.

- [ ] **Step 5: Commit**
```bash
git add src/player/config_store.h src/player/config_store.c tests/host/config_store_harness.c tests/test_config_store.py
git commit -m "feat(hdmi-audio): persisted config blob (magic/version/crc) + host tests"
```

### Task 3: 16 kHz mono → 48 kHz stereo ×3 resampler

**Files:**
- Create: `src/audio/resample.h`, `src/audio/resample.c`, `tests/host/resample_harness.c`, `tests/test_resample.py`

Decision: **linear interpolation** between consecutive 16 kHz samples for the two intermediate ×3 phases (cheap, no soft-float — integer math), output interleaved L/R (duplicated). Phase 0 = the input sample itself; phases 1,2 = lerp at 1/3, 2/3.

- [ ] **Step 1: Failing test**

`tests/test_resample.py`:
```python
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("rs") / "rs.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "resample_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_count_3x_stereo(harness):
    # feed 4 mono samples -> expect 4*3 frames * 2 chans = 24 int16 outputs
    assert run(harness, "count", "4") == ["24"]

def test_constant_input_constant_output(harness):
    # feed [1000,1000,1000] -> all outputs == 1000 (lerp of equal endpoints), L==R
    out = run(harness, "values", "1000", "1000", "1000")
    assert all(v == "1000" for v in out)

def test_linear_ramp_midpoints(harness):
    # feed [0, 300] across one interval: phases at 0, 100, 200 then next base 300
    # output frames (L only): 0,100,200, 300,... -> check first 4 left channels
    out = run(harness, "left", "0", "300", "600")
    assert out[:6] == ["0", "100", "200", "300", "400", "500"]
```

- [ ] **Step 2: Run, verify fail**

Run: `python -m pytest tests/test_resample.py -q` → FAIL (missing source).

- [ ] **Step 3: Implement**

`src/audio/resample.h`:
```c
// src/audio/resample.h — 16 kHz mono -> 48 kHz stereo (x3 linear upsample).
#ifndef RESAMPLE_H
#define RESAMPLE_H
#include <stdint.h>

typedef struct { int16_t prev; int have_prev; } resample_state_t;

void resample_init(resample_state_t *s);
// Upsample `n` mono 16k samples to 48k stereo. Writes up to n*3 interleaved L/R
// pairs into `out` (capacity out_cap int16s). Returns int16s written.
uint32_t resample_16k_mono_to_48k_stereo(resample_state_t *s,
                                         const int16_t *in, uint32_t n,
                                         int16_t *out, uint32_t out_cap);
#endif
```
`src/audio/resample.c`:
```c
#include "audio/resample.h"

void resample_init(resample_state_t *s) { s->prev = 0; s->have_prev = 0; }

uint32_t resample_16k_mono_to_48k_stereo(resample_state_t *s,
                                         const int16_t *in, uint32_t n,
                                         int16_t *out, uint32_t out_cap) {
    uint32_t w = 0;
    for (uint32_t i = 0; i < n; i++) {
        int32_t a = s->have_prev ? s->prev : in[i];
        int32_t b = in[i];
        // 3 phases between a (t=0) and b (t=1): t=0, 1/3, 2/3 -> sample at base.
        for (int p = 0; p < 3; p++) {
            int32_t v = a + (b - a) * p / 3;   // integer lerp
            if (w + 2 > out_cap) return w;
            out[w++] = (int16_t)v;             // L
            out[w++] = (int16_t)v;             // R
        }
        s->prev = in[i];
        s->have_prev = 1;
    }
    return w;
}
```
`tests/host/resample_harness.c`:
```c
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "audio/resample.h"
#include "audio/resample.c"

int main(int argc, char **argv) {
    resample_state_t s; resample_init(&s);
    int16_t in[64], out[64*6]; 
    if (strcmp(argv[1], "count") == 0) {
        int n = atoi(argv[2]);
        for (int i = 0; i < n; i++) in[i] = 0;
        printf("%u\n", resample_16k_mono_to_48k_stereo(&s, in, n, out, sizeof out/2));
        return 0;
    }
    int n = argc - 2;
    for (int i = 0; i < n; i++) in[i] = (int16_t)atoi(argv[2 + i]);
    uint32_t w = resample_16k_mono_to_48k_stereo(&s, in, n, out, sizeof out/2);
    if (strcmp(argv[1], "values") == 0)
        for (uint32_t i = 0; i < w; i++) printf("%d\n", out[i]);
    else if (strcmp(argv[1], "left") == 0)
        for (uint32_t i = 0; i < w; i += 2) printf("%d\n", out[i]);
    return 0;
}
```
Note the ramp test expects the FIRST base sample's phases to use `prev==in[0]` (have_prev starts 0 → a=b=in[0] → 0,0,0?). Adjust expectation: with `have_prev=0`, first sample emits 0,0,0 (a=b=0). Then sample 300 with prev 0 → 0,100,200. Then 600 with prev 300 → 300,400,500. So `left[:6]` after the first three zeros = indices 3..8 = `0,100,200,300,400,500`. **Fix the test** to read `out[3:9]` left-channels or seed prev. Simplest: change `test_linear_ramp_midpoints` to feed `["0","0","300","600"]` and assert `out[3:9]==["0","100","200","300","400","500"]`. Make the test match the implementation; do not special-case the first sample.

- [ ] **Step 4: Run, verify pass** — `python -m pytest tests/test_resample.py -q` → passed.

- [ ] **Step 5: Commit**
```bash
git add src/audio/resample.h src/audio/resample.c tests/host/resample_harness.c tests/test_resample.py
git commit -m "feat(hdmi-audio): 16k mono -> 48k stereo x3 linear resampler + host tests"
```

### Task 4: 48 kHz stereo SPSC ring buffer

**Files:**
- Create: `src/audio/hdmi_audio_ring.h`, `src/audio/hdmi_audio_ring.c`, `tests/host/hdmi_audio_ring_harness.c`, `tests/test_hdmi_audio_ring.py`

Single-producer (decode/core0 feed) / single-consumer (refresh IRQ). Stores interleaved L/R int16. Underrun → consumer repeats last frame and bumps a counter.

- [ ] **Step 1: Failing test**

`tests/test_hdmi_audio_ring.py`:
```python
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("hr") / "hr.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "hdmi_audio_ring_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_push_then_pop_fifo(harness):
    # push frames (L=R=1..4), pop 4 -> get 1 2 3 4
    assert run(harness, "fifo") == ["1", "2", "3", "4"]

def test_underrun_repeats_last(harness):
    # push 2 frames (10,20), pop 4 -> 10 20 20 20 ; underrun_count == 2
    assert run(harness, "underrun") == ["10", "20", "20", "20", "uc=2"]

def test_full_drops_not_corrupts(harness):
    # capacity small; overfill; ensure pop returns a clean prefix, no wrap corruption
    assert run(harness, "full") == ["ok"]
```

- [ ] **Step 2: Run, verify fail.**

- [ ] **Step 3: Implement**

`src/audio/hdmi_audio_ring.h`:
```c
// src/audio/hdmi_audio_ring.h — SPSC 48 kHz stereo (interleaved L/R int16) ring.
#ifndef HDMI_AUDIO_RING_H
#define HDMI_AUDIO_RING_H
#include <stdint.h>

#define HDMI_RING_FRAMES 4096u   /* power of two; ~85 ms of 48k stereo */
#define HDMI_RING_MASK   (HDMI_RING_FRAMES - 1u)

typedef struct {
    int16_t  l[HDMI_RING_FRAMES];
    int16_t  r[HDMI_RING_FRAMES];
    volatile uint32_t head;      // producer writes
    volatile uint32_t tail;      // consumer reads
    int16_t  last_l, last_r;     // for underrun hold
    volatile uint32_t underrun;  // frames synthesized on empty
} hdmi_audio_ring_t;

void     hdmi_ring_init(hdmi_audio_ring_t *q);
uint32_t hdmi_ring_free(const hdmi_audio_ring_t *q);   // frames of space
// Producer: push up to n interleaved L/R pairs; returns frames pushed.
uint32_t hdmi_ring_push(hdmi_audio_ring_t *q, const int16_t *lr, uint32_t n);
// Consumer (IRQ): pop one L/R frame; on empty, repeats last + bumps underrun.
void     hdmi_ring_pop1(hdmi_audio_ring_t *q, int16_t *l, int16_t *r);
#endif
```
`src/audio/hdmi_audio_ring.c`:
```c
#include "audio/hdmi_audio_ring.h"

void hdmi_ring_init(hdmi_audio_ring_t *q) {
    q->head = q->tail = 0; q->last_l = q->last_r = 0; q->underrun = 0;
}
uint32_t hdmi_ring_free(const hdmi_audio_ring_t *q) {
    return HDMI_RING_FRAMES - 1u - (q->head - q->tail);
}
uint32_t hdmi_ring_push(hdmi_audio_ring_t *q, const int16_t *lr, uint32_t n) {
    uint32_t pushed = 0, h = q->head;
    while (pushed < n && (h - q->tail) < (HDMI_RING_FRAMES - 1u)) {
        q->l[h & HDMI_RING_MASK] = lr[2*pushed];
        q->r[h & HDMI_RING_MASK] = lr[2*pushed + 1];
        h++; pushed++;
    }
    __asm volatile ("" ::: "memory");
    q->head = h;
    return pushed;
}
void hdmi_ring_pop1(hdmi_audio_ring_t *q, int16_t *l, int16_t *r) {
    uint32_t t = q->tail;
    if (q->head - t == 0) { *l = q->last_l; *r = q->last_r; q->underrun++; return; }
    *l = q->last_l = q->l[t & HDMI_RING_MASK];
    *r = q->last_r = q->r[t & HDMI_RING_MASK];
    __asm volatile ("" ::: "memory");
    q->tail = t + 1;
}
```
`tests/host/hdmi_audio_ring_harness.c`:
```c
#include <stdio.h>
#include <string.h>
#include "audio/hdmi_audio_ring.h"
#include "audio/hdmi_audio_ring.c"
static hdmi_audio_ring_t q;
int main(int argc, char **argv) {
    hdmi_ring_init(&q);
    int16_t l, r;
    if (!strcmp(argv[1], "fifo")) {
        int16_t lr[8] = {1,1,2,2,3,3,4,4};
        hdmi_ring_push(&q, lr, 4);
        for (int i = 0; i < 4; i++) { hdmi_ring_pop1(&q, &l, &r); printf("%d\n", l); }
        return 0;
    }
    if (!strcmp(argv[1], "underrun")) {
        int16_t lr[4] = {10,10,20,20};
        hdmi_ring_push(&q, lr, 2);
        for (int i = 0; i < 4; i++) { hdmi_ring_pop1(&q, &l, &r); printf("%d\n", l); }
        printf("uc=%u\n", q.underrun);
        return 0;
    }
    if (!strcmp(argv[1], "full")) {
        static int16_t big[HDMI_RING_FRAMES*4];
        for (uint32_t i = 0; i < HDMI_RING_FRAMES*2; i++) big[i] = 1;
        uint32_t pushed = hdmi_ring_push(&q, big, HDMI_RING_FRAMES*2); // > capacity
        if (pushed == HDMI_RING_FRAMES - 1u) printf("ok\n"); else printf("bad %u\n", pushed);
        return 0;
    }
    return 1;
}
```

- [ ] **Step 4: Run, verify pass.**
- [ ] **Step 5: Commit**
```bash
git add src/audio/hdmi_audio_ring.h src/audio/hdmi_audio_ring.c tests/host/hdmi_audio_ring_harness.c tests/test_hdmi_audio_ring.py
git commit -m "feat(hdmi-audio): SPSC 48k stereo ring (underrun-holds-last) + host tests"
```

---

## Phase C — Port the graft into production `hstx_dvi.c`

### Task 5: Vendor the PicoHDMI encoder + island builders into the production build

**Files:**
- Create: `src/display/hstx_audio_islands.c`, `src/display/hstx_audio_islands.h` (ported)
- Add to tree: `third_party/pico_hdmi/include/**`, `third_party/pico_hdmi/src/{hstx_packet.c,hstx_data_island_queue.c}` (cherry-pick from spike branch)
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Bring the vendored encoder + islands onto this branch**

```bash
git checkout feat/hdmi-audio-spike -- third_party/pico_hdmi/include third_party/pico_hdmi/src/hstx_packet.c third_party/pico_hdmi/src/hstx_data_island_queue.c
git checkout feat/hdmi-audio-spike -- src/spike/hstx_audio_islands.c src/spike/hstx_audio_islands.h
git mv src/spike/hstx_audio_islands.c src/display/hstx_audio_islands.c
git mv src/spike/hstx_audio_islands.h src/display/hstx_audio_islands.h
```
Fix the include path inside `hstx_audio_islands.c/.h` if it referenced `spike/` headers; point at `display/hstx_audio_islands.h` and the mode constants in `hstx_dvi.c` (or a shared `hstx_modes.h` — extract the `MODE_*`, `SYNC_*`, `VIDEO_PREAMBLE_*`, `HSTX_CMD_*` defines into `src/display/hstx_modes.h` and include from both, to avoid duplication/DRY).

- [ ] **Step 2: Wire CMake (compile, don't yet call)**

In `CMakeLists.txt` full-player `add_executable`/`target_sources`, add:
```cmake
    src/display/hstx_audio_islands.c
    src/audio/resample.c
    src/audio/hdmi_audio_ring.c
    src/player/config_store.c
    third_party/pico_hdmi/src/hstx_packet.c
    third_party/pico_hdmi/src/hstx_data_island_queue.c
```
and the include dir:
```cmake
target_include_directories(movieplayer PRIVATE third_party/pico_hdmi/include)
```

- [ ] **Step 3: Build (must still link as plain player — new code unreferenced is fine)**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: links OK (the new TUs compile; unused functions may warn — ensure `-Werror` doesn't trip on unused; if it does, the functions are non-static API so they won't be flagged unused). Record `size -A`.

- [ ] **Step 4: Host tests still green** — `python -m pytest tests/ -q`.

- [ ] **Step 5: Commit**
```bash
git add -A
git commit -m "feat(hdmi-audio): vendor PicoHDMI encoder + island builders into production build"
```

### Task 6: Island command-buffer build + VSYNC-first reorder (runtime-selected)

**Files:**
- Modify: `src/display/hstx_dvi.c`, `src/display/hstx_dvi.h`, `src/display/hstx_modes.h`

Goal: `hstx_dvi.c` can build EITHER the existing plain-DVI command buffer (Normal mode) OR the island/HDMI buffer (VSYNC-first reorder + offset table), chosen by the boot flag. Normal-mode code path stays byte-identical (zero-IRQ).

- [ ] **Step 1: Port the island build + reorder + offset table**

From `git show feat/hdmi-audio-spike:src/display/hstx_dvi.c`, port (NOT under `#ifdef SPIKE_*` but behind a runtime `g_hdmi_audio` bool set at init):
- `static uint32_t g_island_payload_off[MODE_V_TOTAL];` and `MODE_V_TOTAL`/`MODE_V_*` constants (move to `hstx_modes.h`).
- `emit_vblank_island_line()` helper and the reordered build (VSYNC band first, then back-porch island lines, then active island lines via `audio_build_island_{video,border}_line()`, then front-porch island lines) — quoted reference in the spike file lines ~159-283.
- The island framebuf sizing (the `HSTX_CMDBUF_DWORDS` island arm) — but **drop the `4096u` margin** (G0: it's slack we can't afford) and size active video lines for `HSTX_HDMI_VID_H = 270`, not 288. Since the array is shared with the union arena (Task 12), its real size is `HSTX_ARENA_DWORDS`; size it for height 270 + a small fixed margin (≤256 dwords).
Keep the plain build path as the `else` branch of `if (g_hdmi_audio) { ...islands... } else { ...today's build... }` inside the existing build function.

- [ ] **Step 2: Add the HDMI init entry**

In `hstx_dvi.h` add:
```c
void hstx_dvi_init_hdmi_audio(int vid_w, int vid_h);  // HDMI mode: islands + refresh IRQ
```
In `hstx_dvi.c` implement it: set `g_hdmi_audio = true`, configure clk_hstx identically, build the island buffer, seed the static AVI/audio-infoframe/ACR islands IN PLACE (port the seeding from `spike_hdmi_audio_main.c` — `hstx_packet_set_avi_infoframe(VIC=1)`, `hstx_packet_set_audio_infoframe(48000,2,16)`, `hstx_packet_set_acr(6144,25200)`), then start the scanout DMA. (The refresh IRQ is wired in Task 7.) `hstx_dvi_init()` (normal) stays unchanged with `g_hdmi_audio = false`.

- [ ] **Step 3: Build + size**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: links (HDMI path compiled but only reached via the new entry; main still calls plain `hstx_dvi_init`). Record `size -A` — this now carries the island-sized array permanently; compare to G0.

- [ ] **Step 4: Commit**
```bash
git add src/display/hstx_dvi.c src/display/hstx_dvi.h src/display/hstx_modes.h
git commit -m "feat(hdmi-audio): island command buffer + VSYNC-first reorder in hstx_dvi (runtime-selected)"
```

### Task 7: Per-frame refresh IRQ fed from the ring

**Files:**
- Modify: `src/display/hstx_dvi.c`, `src/audio/hdmi_audio_ring.h` (extern the ring), `src/display/hstx_dvi.h`

- [ ] **Step 1: Port the refresh handler, feed from the ring (not the tone LUT)**

Port `hstx_frame_irq()` (spike `hstx_dvi.c:359`) and the `frame_refresh()` fill loop (spike `spike_hdmi_audio_main.c:110-131`) INTO `hstx_dvi.c`. Replace the `tone_gen_next()` source with `hdmi_ring_pop1()`:
```c
static hdmi_audio_ring_t *g_hdmi_ring;     // set by hstx_dvi_set_hdmi_ring()
static volatile uint64_t  g_hdmi_samples_played;  // A/V master clock in HDMI mode

static void hstx_hdmi_refresh(void) {       // called from hstx_frame_irq()
    hstx_packet_t pkt;
    hstx_data_island_t di;
    for (uint32_t k = 0; k < g_n_audio_off; k++) {
        audio_sample_t s[4];
        for (int j = 0; j < 4; j++) {
            int16_t l, r; hdmi_ring_pop1(g_hdmi_ring, &l, &r);
            s[j].left = l; s[j].right = r;
        }
        g_frame_count = hstx_packet_set_audio_samples(&pkt, s, 4, g_frame_count);
        hstx_encode_data_island(&di, &pkt, false, true);
        memcpy(&framebuf[g_audio_off[k]], di.words, sizeof di.words);
    }
    g_hdmi_samples_played += (uint64_t)g_n_audio_off * 4u;  // 4 samples/island
}
```
Wire `hstx_frame_irq()` to clear `dma_hw->ints0` and call `hstx_hdmi_refresh()`; install it on `DMA_IRQ_0` (`dma_channel_set_irq0_enabled(ch_screen,true); irq_set_exclusive_handler(DMA_IRQ_0, hstx_frame_irq); irq_set_enabled(DMA_IRQ_0,true);`) ONLY inside `hstx_dvi_init_hdmi_audio()`. The `g_audio_off[]`/`g_n_audio_off` distribution (200 audio islands over BP+active+FP in ascending framebuf order) is ported from `spike_hdmi_audio_main.c`.

- [ ] **Step 2: Add the ring + samples-played hooks to the header**
```c
void     hstx_dvi_set_hdmi_ring(hdmi_audio_ring_t *ring);
uint64_t hstx_dvi_hdmi_samples_played(void);   // A/V master clock when in HDMI mode
```

- [ ] **Step 3: Build + size** — `powershell -File tools/build.ps1 -Clean`; links. Record size.

- [ ] **Step 4: Commit**
```bash
git add src/display/hstx_dvi.c src/display/hstx_dvi.h
git commit -m "feat(hdmi-audio): per-frame refresh IRQ drains the 48k stereo ring + samples-played clock"
```

### Task 8: Tap decoder PCM → resample → ring; A/V master-clock switch

**Files:**
- Modify: `src/audio/audio.c`, `src/audio/audio.h`, `src/player/player.c`

In HDMI mode the codec engine is OFF (no `audio_init`). The ADPCM byte stream still arrives via `audio_stream_feed()` (`player.c:489`). We decode it to 16 kHz mono PCM on the core-0 player side and push resampled stereo into the ring.

- [ ] **Step 1: Add an HDMI audio pump**

Add `src/audio/audio_hdmi.c`/`.h` (or a section in audio.c guarded by mode) exposing:
```c
void audio_hdmi_init(hdmi_audio_ring_t *ring);          // sets ring + resampler state
// Decode pending ADPCM bytes to 16k mono, resample to 48k stereo, push to ring.
// Called from the player feed path in HDMI mode instead of audio_stream_*.
void audio_hdmi_pump(const uint8_t *adpcm, uint32_t n_bytes);
```
Implementation reuses the existing `adpcm_decode_bytes()` (`audio.c`) → `int16_t mono[]`, then `resample_16k_mono_to_48k_stereo()` → push via `hdmi_ring_push()`. Pace pushing to ring free space (`hdmi_ring_free()`), so the core-0 feed naturally throttles to realtime (the refresh drains 48000/s).

- [ ] **Step 2: Re-source the A/V master clock in HDMI mode**

In `player.c`, the sync wait (`player.c:749-751`) calls `audio_samples_played()`. Add an indirection:
```c
static uint64_t master_samples_played(void) {
    return hdmi_audio_mode() ? hstx_dvi_hdmi_samples_played() : audio_samples_played();
}
```
and use `master_samples_played()` in the sync loop. The decoder's existing target math (`player.c:741-743`, based on `audio_rate`/fps) is unchanged — both counters are samples at the stream's audio rate cadence. NOTE: `hstx_dvi_hdmi_samples_played()` counts 48 kHz samples, but the sync target is computed in 16 kHz stream samples. Convert: the HDMI clock advances 48000/s = 3× the 16 kHz stream; divide by 3 in `master_samples_played()` for HDMI (`return hstx_dvi_hdmi_samples_played() / 3u;`) so it matches the 16 kHz `target`. Add a host test if the conversion logic is extracted to a pure helper.

- [ ] **Step 3: Build** — `powershell -File tools/build.ps1 -Clean`; links. Host tests green.

- [ ] **Step 4: Commit**
```bash
git add src/audio/ src/player/player.c
git commit -m "feat(hdmi-audio): decode->resample->ring pump + A/V master clock re-source (48k/3)"
```

---

## Phase D — Mode plumbing

### Task 9: Flash read/write + reboot (device side of config_store)

**Files:**
- Modify: `src/player/config_store.c`

- [ ] **Step 1: Implement the flash section (PICO_BUILD only)**

Reserve the TOP 4 KB sector of the 16 MB part. Use `XIP_BASE`, `PICO_FLASH_SIZE_BYTES`, `hardware/flash.h`:
```c
#ifdef PICO_BUILD
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/multicore.h"
#define CONFIG_FLASH_OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)  /* top 4K */

uint8_t config_load_hdmi_audio(void) {
    const config_blob_t *b = (const config_blob_t *)(XIP_BASE + CONFIG_FLASH_OFFSET);
    return config_blob_valid(b) ? b->hdmi_audio : 0;
}
void config_save_and_reboot(uint8_t hdmi_audio) {
    config_blob_t b; config_blob_init(&b, hdmi_audio);
    uint8_t page[FLASH_PAGE_SIZE];
    for (unsigned i = 0; i < sizeof page; i++) page[i] = 0xFF;
    __builtin_memcpy(page, &b, sizeof b);
    uint32_t ints = save_and_disable_interrupts();
    multicore_lockout_start_blocking();      // park core1 (it's running source_run)
    flash_range_erase(CONFIG_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(CONFIG_FLASH_OFFSET, page, FLASH_PAGE_SIZE);
    multicore_lockout_end_blocking();
    restore_interrupts(ints);
    watchdog_reboot(0, 0, 0);                // reboot into the new mode
    for (;;) tight_loop_contents();
}
#endif
```
CAUTION (verify on-device at G1): core1 must support `multicore_lockout_victim_init()` for `multicore_lockout_start_blocking()` to work — if `source_run` doesn't init the victim, either add `multicore_lockout_victim_init()` at the top of `source_run`, OR stop core1 another way before the flash write. Confirm the QMI is idle (no PSRAM/flash DMA in flight) before erase. Reboot is via watchdog so the new boot re-reads the flag.

- [ ] **Step 2: Build** — links (device build). Host build still excludes this (no PICO_BUILD).

- [ ] **Step 3: Commit**
```bash
git add src/player/config_store.c
git commit -m "feat(hdmi-audio): XIP-safe flash config write + watchdog reboot"
```

### Task 10: Boot-flag branch in main()

**Files:**
- Modify: `src/main.c`, `src/player/hdmi_mode.h` (new)

- [ ] **Step 1: Latch the mode at boot**

`src/player/hdmi_mode.h`:
```c
#ifndef HDMI_MODE_H
#define HDMI_MODE_H
#include <stdbool.h>
bool hdmi_audio_mode(void);          // boot-latched; valid after hdmi_mode_latch()
void hdmi_mode_latch(bool on);
#endif
```
Define the storage in `main.c` (or a tiny `hdmi_mode.c`): a `static bool g_hdmi_mode;` with the two accessors.

- [ ] **Step 2: Branch the init sequence**

In `src/main.c` after `board_init()` + `ioexp_init()`:
```c
hdmi_mode_latch(config_load_hdmi_audio() != 0);
...
if (hdmi_audio_mode()) {
    // HDMI-audio mode: NO LCD, NO codec, NO mic. Audio goes out HDMI islands.
    // (skip st7796_init(); skip audio_init(); skip mic_init();)
    ir_init();
    charger_bq25896_dump_status();
    /* PSRAM init (unchanged) */
    static hdmi_audio_ring_t hdmi_ring;
    hdmi_ring_init(&hdmi_ring);
    hstx_dvi_set_hdmi_ring(&hdmi_ring);
    audio_hdmi_init(&hdmi_ring);
    hstx_dvi_init_hdmi_audio(HSTX_VID_W_MAX, HSTX_HDMI_VID_H);  // HDMI height per G0
    multicore_launch_core1_with_stack(source_run, core1_stack, sizeof core1_stack);
    player_loop();
} else {
    st7796_init(); audio_init(); mic_init(); ir_init();
    charger_bq25896_dump_status();
    /* PSRAM init (unchanged) */
    hstx_dvi_init(HSTX_VID_W_MAX, HSTX_VID_H_MAX);
    multicore_launch_core1_with_stack(source_run, core1_stack, sizeof core1_stack);
    player_loop();
}
```
`HSTX_HDMI_VID_H` = **270** (chosen at G0 — matches real 480×270 content, no crop). Keep the PSRAM init block identical in both arms (factor to a helper to stay DRY).

- [ ] **Step 3: player_loop must respect HDMI mode**

In `player.c`, guard codec/LCD calls with `hdmi_audio_mode()`: skip `apply_out_mode()`'s `board_backlight_set` / LCD blits, skip `codec_nau88c10_*`, route the audio feed to `audio_hdmi_pump()` instead of `audio_stream_feed()`. Decode still writes pixels to the HSTX video region (now the island buffer's video slots). The LCD strip pipeline (`decode_mjpeg`) must be told to skip the panel blit in HDMI mode (pass a flag or check `hdmi_audio_mode()`).

- [ ] **Step 4: Build (BOTH arms)** — `powershell -File tools/build.ps1 -Clean`. Links. This is the first full integrated build; record `size -A` — **this is the real Gate G0 number** (island array + full player). If overflow, proceed to Phase E (union) / reduce `HSTX_HDMI_VID_H`.

- [ ] **Step 5: Commit**
```bash
git add src/main.c src/player/ 
git commit -m "feat(hdmi-audio): boot-flag init branch (HDMI mode skips LCD/codec/mic)"
```

### Task 11: Long-press-STAR toggle + on-screen confirm

**Files:**
- Modify: `src/player/player.c`

- [ ] **Step 1: Add the toggle to the global command handler**

In `player_global_cmd()` (`player.c:138`), change the `IR_CMD_OUTPUT` (STAR) case:
```c
case IR_CMD_OUTPUT:
    if (is_repeat) {                       // STAR HELD -> HDMI-audio toggle w/ confirm
        if (!hdmi_toggle_armed) {
            hdmi_toggle_armed = true;
            hdmi_toggle_at = make_timeout_time_ms(4000);
            // show confirm on the active sink:
            if (hdmi_audio_mode())
                hstx_hdmi_banner("Exit HDMI audio? hold STAR again");
            else
                osd_show("Switch to HDMI audio? hold STAR again", 4000);
        } else if (!time_reached(hdmi_toggle_at)) {
            config_save_and_reboot(hdmi_audio_mode() ? 0 : 1);  // writes + reboots
        }
        return true;
    }
    // short press: unchanged output cycle (only meaningful in Normal mode)
    if (hdmi_audio_mode()) return true;     // no LCD/DVI cycle in HDMI mode
    out_mode = out_mode_next(out_mode);
    apply_out_mode();
    osd_show(out_mode == OUT_BOTH ? "OUTPUT: BOTH"
           : out_mode == OUT_LCD  ? "OUTPUT: LCD" : "OUTPUT: DVI", 2000);
    return true;
```
Add file-scope state: `static bool hdmi_toggle_armed; static absolute_time_t hdmi_toggle_at;` and clear `hdmi_toggle_armed` when a non-STAR command arrives or the timeout lapses (add a check at the top of the dispatch). The "hold again" two-stage avoids an accidental single-hold reboot.

- [ ] **Step 2: Minimal HDMI banner**

Add `void hstx_hdmi_banner(const char *msg);` to `hstx_dvi.c` — draw a centered text band into the HDMI video region (reuse `dvi_osd_text()` from `src/display/dvi_osd.*` if present; it rasterizes into the strided RGB565 video region — confirm it exists on main, else a minimal blocky text writer). TTL handled by the player clearing it after the timeout.

- [ ] **Step 3: Build** — links. (`dvi_osd` reuse keeps this small.)

- [ ] **Step 4: Commit**
```bash
git add src/player/player.c src/display/
git commit -m "feat(hdmi-audio): long-press-STAR toggle + on-screen confirm + reboot"
```

---

## Phase E — SRAM union (MANDATORY — G0 measured a 101,292 B overflow)

> G0 (`docs/superpowers/findings/2026-06-16-hdmi-audio-g0-sram.md`) proved the island layout
> overflows RAM by **101,292 B**, and the union alone (~70 KB) does NOT close it. Fitting
> requires ALL THREE: this union **+** dropping the spike's 4096-dword island margin **+**
> `HSTX_HDMI_VID_H = 270` (set in Task 6/10). Net ≈ +105.6 KB reclaimed → ~4.3 KB headroom.
> If a later build needs more, shrink `HDMI_RING_FRAMES` 4096→2048 (saves 16 KB).

### Task 12: Union the framebuf with the normal-only LCD/audio buffers

**Files:**
- Modify: `src/display/hstx_dvi.c`, `src/audio/audio.c`, `src/video/decode_mjpeg.c`

- [ ] **Step 1: Define the shared arena**

The island command buffer MUST stay one contiguous array (the scanout DMA reads it linearly). Make the framebuf the union's largest member, and carve the normal-mode-only buffers out of its tail region (the bytes only written when islands are present). Create `src/display/hstx_arena.h`:
```c
// One physical SRAM arena. HDMI mode uses the whole thing as the island command
// buffer; Normal mode uses a smaller command-buffer prefix and reuses the tail for
// the LCD strip + audio buffers (never live simultaneously — mode is boot-latched).
#include <stdint.h>
#define HSTX_ARENA_DWORDS <island_size_from_G0>
extern uint32_t g_hstx_arena[HSTX_ARENA_DWORDS];
```
Define `g_hstx_arena` once in `hstx_dvi.c`; `framebuf` becomes `g_hstx_arena`. The normal-only buffers (`mjs_buf[2][480*16]` 30 KB, audio `buf[2][2048]` 16 KB, `astream_ring` 16 KB, `scratch`+`mic_mix` 8 KB) become pointers into `&g_hstx_arena[PLAIN_DVI_DWORDS]` assigned at init in Normal mode only.

- [ ] **Step 2: Repoint audio.c + decode_mjpeg.c buffers**

Replace the static arrays in `audio.c` (`buf`, `astream_ring`, `scratch`, `mic_mix`) and `decode_mjpeg.c` (`mjs_buf`) with `static <type> *name;` pointers, assigned from the arena tail in `audio_init()`/decode init (Normal mode only — these inits never run in HDMI mode, so the tail is free for islands then). Keep byte offsets non-overlapping within the tail; add `_Static_assert` that `PLAIN_DVI_DWORDS*4 + sum(normal_buffers) <= HSTX_ARENA_DWORDS*4`.

- [ ] **Step 3: Build BOTH arms + size** — `powershell -File tools/build.ps1 -Clean`. Confirm `size -A` now fits 520 KB with stack headroom (target ≥ the Stage-6 ~24 KB, accept ≥ ~10 KB). This satisfies **Gate G0**.

- [ ] **Step 4: Host tests green; commit**
```bash
git add src/display/ src/audio/ src/video/
git commit -m "feat(hdmi-audio): shared SRAM arena (island buffer unions normal-only LCD/audio buffers)"
```

---

## Phase F — On-device validation gates (HARDWARE — needs the TV + user)

> These require a real HDMI TV with a speaker (a DVI-only monitor silently drops audio) and human perception of picture/sound. Drive IR via the bench [[freewili-ir-sender]] where possible; read counters via SWD. Signal + wait-for-OK before each interactive capture (see `hardware-test-signaling` memory). Probe wedges → power-cycle + replug.

### Gate G1 — Mode plumbing round-trips
- [ ] Flash the integrated build (`tools/flash.ps1`). In Normal mode, hold STAR → confirm OSD → hold STAR again → board reboots. After reboot, SWD-read `config_load_hdmi_audio()`'s sector (`mdw <XIP_BASE+top-4K>`) shows the blob with `hdmi_audio=1` and valid CRC. Verify the board comes up in HDMI mode (TV re-acquires HDMI; LCD stays dark). Repeat the hold-STAR to return to Normal (LCD comes back).
- [ ] Confirm corrupt/blank sector → boots Normal (safe default).

### Gate G2 — Movie audio over HDMI
- [ ] In HDMI mode, select/play a movie. **User confirms on the TV:** video plays AND the movie's own audio plays through the TV speaker, continuous and gap-free (no periodic dropouts — the VSYNC-first reorder is doing its job). SWD-read the ring `underrun` counter mid-playback: should be ~0 (occasional single counts at file boundaries acceptable).

### Gate G3 — Realtime + lip-sync
- [ ] Play a multi-minute movie and cross a playlist boundary. **User confirms:** lip-sync acceptable, no video stutter, no audio underrun/garble. SWD-sample decode timing (DWT) + the refresh cost; confirm decode stays realtime alongside the ~8.3 %/frame refresh. If decode is starved, move the refresh to core 1 (the handler is self-contained/lock-free) — re-measure.

### Gate G4 — Normal-mode regression
- [ ] Reboot to Normal mode. **User confirms:** LCD video + speaker audio + STAR cycling BOTH/LCD/DVI + seek/volume/mute all behave exactly as before the feature. Host tests still 19+ passing.

---

## Self-review notes
- Spec coverage: §1 mode model → Tasks 9,10; §2 flash+toggle → Tasks 2,9,11; §3 SRAM union → Tasks 1,12; §4 scanout fold → Tasks 5,6,7; §5 real audio → Tasks 3,4,8; §6 init/DMA_IRQ_0 → Task 10; §7 core placement → G3; §8 gates → Phase F. All covered.
- Deviation from spec (documented): no unmapped Roku button exists → toggle is **long-press STAR** (Task 11), not a separate dedicated button.
- Type consistency: `hdmi_audio_ring_t`, `hdmi_ring_push/pop1`, `resample_16k_mono_to_48k_stereo`, `config_blob_t`, `hstx_dvi_init_hdmi_audio`, `hstx_dvi_hdmi_samples_played`, `hdmi_audio_mode()` used consistently across tasks.
- G0 is measured at Task 1 (probe) and re-confirmed at Task 10/12 (real integrated build) BEFORE claiming SRAM fit.
