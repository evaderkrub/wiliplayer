# HDMI-audio core-1 offload — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Move the per-frame HDMI audio refresh IRQ and the ADPCM→48k pump off core 0 onto core 1, so core 0 is left with ≈ pure MJPEG decode — fixing both the slow-video and crackly-audio defects.

**Architecture:** Core 0 stages raw IMA-ADPCM bytes into a small SRAM SPSC ring. The per-frame HSTX refresh IRQ, now serviced on core 1, tops up the 48 kHz stereo ring from that byte ring (JIT) and drains it into the TERC4 data islands. No busy-spin anywhere; the 48k ring's producer and consumer are both the IRQ (single context).

**Tech Stack:** C11, Raspberry Pi Pico SDK 2.2.0, RP2350B, HSTX + DMA, vendored PicoHDMI encoder. Host unit tests are self-contained C compiled with `gcc` and driven by `pytest`.

## Global Constraints

- Branch: `feat/hdmi-audio-core1` (already created off `feat/hdmi-audio`).
- Build: `powershell -File tools/build.ps1` (add `-Clean` after CMake/source-list changes). HDMI bring-up is compile-forced — the on-device build needs `-HdmiAudioForce` (see the `build.ps1` flag; it defines `HDMI_AUDIO_FORCE`).
- Flash: `powershell -File tools/flash.ps1`, then **POWER-CYCLE the board** to actually boot (the OpenOCD reset does not re-run boot_stage2).
- No UART; on-device diagnostics are SWD register/counter peeks. **SWD counter reads halt core 0 (~1-2 s) — freeze video + silence audio; poll sparingly, judge steady state with the probe RELEASED.**
- Host tests must degrade gracefully with no `gcc` on PATH (the pytest wrapper `skipif`s). Compiler flags: `-Wall -Werror -I src`.
- SRAM is the binding constraint (~7.8 KB headroom on this branch). The new byte ring is a single static `uint8_t[4096]` — do not grow it.
- SPSC discipline: in every ring, `head` is written only by the producer and `tail` only by the consumer, with a barrier between the payload write and the index advance.
- Git trailers on real commits follow repo convention (`Co-Authored-By` / `Claude-Session`); the commit messages below show the subject line only.

## File Structure

**New files:**
- `src/audio/adpcm_byte_ring.h` / `.c` — SPSC byte FIFO (core 0 → core 1). One responsibility: buffer raw ADPCM bytes across the cores.
- `tests/host/adpcm_byte_ring_harness.c` + `tests/test_adpcm_byte_ring.py` — unit test for the byte ring.
- `tests/host/audio_hdmi_harness.c` + `tests/test_audio_hdmi.py` — unit test for the stage→topup pump pipeline.

**Modified files:**
- `src/audio/audio_hdmi.h` / `.c` — own the byte ring; split into a core-0 producer (`audio_hdmi_stage`) and a core-1 consumer (`audio_hdmi_topup`); drop the old core-0 `audio_hdmi_pump` / `audio_hdmi_ring_free`.
- `src/player/player.c` — `feed_audio` HDMI branch becomes a byte-ring push (no decode, no spin).
- `src/display/hstx_dvi.h` / `.c` — add a topup callback + a per-core IRQ-attach entry point; stop enabling `DMA_IRQ_0` on core 0.
- `src/main.c` — define/init the byte ring, wire the new `audio_hdmi_init` signature + topup callback, launch core 1 through a wrapper that attaches the IRQ.
- `CMakeLists.txt` — add `src/audio/adpcm_byte_ring.c` to the `movieplayer` target.

**Data flow (after):** stream ring (PSRAM, core-1 filled) → records → `feed_audio` push → `adpcm_byte_ring` (SRAM) → core-1 refresh IRQ: `audio_hdmi_topup` → 48k ring (SRAM) → drain → 200 TERC4 islands → HSTX DMA → HDMI.

---

### Task 1: `adpcm_byte_ring` SPSC byte FIFO

**Files:**
- Create: `src/audio/adpcm_byte_ring.h`
- Create: `src/audio/adpcm_byte_ring.c`
- Create: `tests/host/adpcm_byte_ring_harness.c`
- Create: `tests/test_adpcm_byte_ring.py`
- Modify: `CMakeLists.txt` (add the new `.c` to the `movieplayer` target's source list)

**Interfaces:**
- Consumes: nothing (leaf module).
- Produces:
  - `void adpcm_byte_ring_init(adpcm_byte_ring_t *q);`
  - `uint32_t adpcm_byte_ring_free(const adpcm_byte_ring_t *q);` — writable bytes
  - `uint32_t adpcm_byte_ring_avail(const adpcm_byte_ring_t *q);` — readable bytes
  - `uint32_t adpcm_byte_ring_push(adpcm_byte_ring_t *q, const uint8_t *src, uint32_t n);` — returns bytes accepted
  - `uint32_t adpcm_byte_ring_pop(adpcm_byte_ring_t *q, uint8_t *dst, uint32_t n);` — returns bytes delivered
  - `#define ADPCM_BYTE_RING_CAP 4096u`
  - struct `adpcm_byte_ring_t { uint8_t buf[ADPCM_BYTE_RING_CAP]; volatile uint32_t head, tail; }`

- [ ] **Step 1: Write the header**

Create `src/audio/adpcm_byte_ring.h`:

```c
// src/audio/adpcm_byte_ring.h — SPSC byte FIFO staging raw IMA-ADPCM bytes from
// core 0 (player feed_audio) to core 1 (the HDMI refresh IRQ pump). Small SRAM
// buffer: it only bridges the per-frame MJPEG decode-gap jitter; the ~1 s audio
// lead already lives in the 8 MiB PSRAM stream ring. Single producer (core 0),
// single consumer (core 1); lock-free via free-running 32-bit indices + a barrier.
#ifndef ADPCM_BYTE_RING_H
#define ADPCM_BYTE_RING_H
#include <stdint.h>

#define ADPCM_BYTE_RING_CAP  4096u                    // power of two; ~0.5 s of ADPCM
#define ADPCM_BYTE_RING_MASK (ADPCM_BYTE_RING_CAP - 1u)

typedef struct {
    uint8_t  buf[ADPCM_BYTE_RING_CAP];
    volatile uint32_t head;   // producer writes (core 0)
    volatile uint32_t tail;   // consumer reads  (core 1)
} adpcm_byte_ring_t;

void     adpcm_byte_ring_init(adpcm_byte_ring_t *q);
uint32_t adpcm_byte_ring_free(const adpcm_byte_ring_t *q);   // writable bytes
uint32_t adpcm_byte_ring_avail(const adpcm_byte_ring_t *q);  // readable bytes
// Producer (core 0): copy up to n bytes in; returns bytes accepted.
uint32_t adpcm_byte_ring_push(adpcm_byte_ring_t *q, const uint8_t *src, uint32_t n);
// Consumer (core 1): copy up to n bytes into dst; returns bytes delivered.
uint32_t adpcm_byte_ring_pop(adpcm_byte_ring_t *q, uint8_t *dst, uint32_t n);
#endif
```

- [ ] **Step 2: Write the failing test**

Create `tests/host/adpcm_byte_ring_harness.c`:

```c
#include <stdio.h>
#include <string.h>
#include "audio/adpcm_byte_ring.h"
#include "audio/adpcm_byte_ring.c"
static adpcm_byte_ring_t q;
int main(int argc, char **argv) {
    adpcm_byte_ring_init(&q);
    if (argc < 2) return 1;

    if (!strcmp(argv[1], "fifo")) {                 // push 1..5, pop 5 -> 1 2 3 4 5
        uint8_t in[5] = {1,2,3,4,5}, out[5] = {0};
        uint32_t p = adpcm_byte_ring_push(&q, in, 5);
        uint32_t g = adpcm_byte_ring_pop(&q, out, 5);
        for (uint32_t i = 0; i < g; i++) printf("%d\n", out[i]);
        printf("p=%u g=%u\n", p, g);
        return 0;
    }
    if (!strcmp(argv[1], "partial")) {              // push 10, pop 4 -> 4 delivered, 6 left
        uint8_t in[10], out[4] = {0};
        for (int i = 0; i < 10; i++) in[i] = (uint8_t)(100 + i);
        adpcm_byte_ring_push(&q, in, 10);
        uint32_t g = adpcm_byte_ring_pop(&q, out, 4);
        for (uint32_t i = 0; i < g; i++) printf("%d\n", out[i]);
        printf("avail=%u\n", adpcm_byte_ring_avail(&q));
        return 0;
    }
    if (!strcmp(argv[1], "full")) {                 // overfill -> accept exactly CAP, no corruption
        static uint8_t big[ADPCM_BYTE_RING_CAP * 2];
        for (uint32_t i = 0; i < ADPCM_BYTE_RING_CAP * 2; i++) big[i] = (uint8_t)i;
        uint32_t p = adpcm_byte_ring_push(&q, big, ADPCM_BYTE_RING_CAP * 2);
        static uint8_t out[ADPCM_BYTE_RING_CAP];
        uint32_t g = adpcm_byte_ring_pop(&q, out, ADPCM_BYTE_RING_CAP);
        int ok = (p == ADPCM_BYTE_RING_CAP) && (g == ADPCM_BYTE_RING_CAP);
        for (uint32_t i = 0; i < g; i++) if (out[i] != (uint8_t)i) { ok = 0; break; }
        printf(ok ? "ok\n" : "bad\n");
        return 0;
    }
    if (!strcmp(argv[1], "wrap")) {                 // push/pop across the CAP boundary keeps order
        static uint8_t a[ADPCM_BYTE_RING_CAP - 8], out[16] = {0};
        memset(a, 7, sizeof a);
        adpcm_byte_ring_push(&q, a, sizeof a);      // head near CAP
        adpcm_byte_ring_pop(&q, out, sizeof a > 16 ? 16 : (uint32_t)sizeof a); // move tail up
        uint8_t b[16];
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)(200 + i);
        adpcm_byte_ring_push(&q, b, 16);            // wraps past the buffer end
        // drain everything, then read the last 16 we pushed
        static uint8_t drain[ADPCM_BYTE_RING_CAP];
        uint32_t g = adpcm_byte_ring_pop(&q, drain, ADPCM_BYTE_RING_CAP);
        for (uint32_t i = g - 16; i < g; i++) printf("%d\n", drain[i]);
        return 0;
    }
    return 1;
}
```

Create `tests/test_adpcm_byte_ring.py`:

```python
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("br") / "br.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "adpcm_byte_ring_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_fifo(harness):
    assert run(harness, "fifo") == ["1", "2", "3", "4", "5", "p=5", "g=5"]

def test_partial(harness):
    assert run(harness, "partial") == ["100", "101", "102", "103", "avail=6"]

def test_full_accepts_cap_no_corruption(harness):
    assert run(harness, "full") == ["ok"]

def test_wrap_preserves_order(harness):
    assert run(harness, "wrap") == [str(200 + i) for i in range(16)]
```

- [ ] **Step 3: Run the test to verify it fails**

Run: `python -m pytest tests/test_adpcm_byte_ring.py -v`
Expected: FAIL — the harness fails to compile (`adpcm_byte_ring.c` does not exist yet).

- [ ] **Step 4: Write the implementation**

Create `src/audio/adpcm_byte_ring.c`:

```c
#include "audio/adpcm_byte_ring.h"
#include <string.h>

// On-device: a DMB orders the payload store before the index advance so the other
// core observes them in order. On the host unit build (no PICO_ON_DEVICE) a plain
// compiler barrier suffices — the test is single-threaded.
#ifdef PICO_ON_DEVICE
#include "hardware/sync.h"
#define BR_BARRIER() __dmb()
#else
#define BR_BARRIER() __asm volatile("" ::: "memory")
#endif

void adpcm_byte_ring_init(adpcm_byte_ring_t *q) { q->head = q->tail = 0; }

uint32_t adpcm_byte_ring_avail(const adpcm_byte_ring_t *q) { return q->head - q->tail; }
uint32_t adpcm_byte_ring_free(const adpcm_byte_ring_t *q) {
    return ADPCM_BYTE_RING_CAP - (q->head - q->tail);
}

uint32_t adpcm_byte_ring_push(adpcm_byte_ring_t *q, const uint8_t *src, uint32_t n) {
    uint32_t space = adpcm_byte_ring_free(q);
    if (n > space) n = space;
    if (!n) return 0;
    uint32_t h = q->head & ADPCM_BYTE_RING_MASK;
    uint32_t first = ADPCM_BYTE_RING_CAP - h;
    if (first > n) first = n;
    memcpy(q->buf + h, src, first);
    if (n - first) memcpy(q->buf, src + first, n - first);
    BR_BARRIER();                      // payload lands before head advances
    q->head += n;
    return n;
}

uint32_t adpcm_byte_ring_pop(adpcm_byte_ring_t *q, uint8_t *dst, uint32_t n) {
    uint32_t avail = adpcm_byte_ring_avail(q);
    if (n > avail) n = avail;
    if (!n) return 0;
    BR_BARRIER();                      // read index observed before payload read
    uint32_t t = q->tail & ADPCM_BYTE_RING_MASK;
    uint32_t first = ADPCM_BYTE_RING_CAP - t;
    if (first > n) first = n;
    memcpy(dst, q->buf + t, first);
    if (n - first) memcpy(dst + first, q->buf, n - first);
    BR_BARRIER();                      // payload consumed before tail advances
    q->tail += n;
    return n;
}
```

- [ ] **Step 5: Run the test to verify it passes**

Run: `python -m pytest tests/test_adpcm_byte_ring.py -v`
Expected: PASS (4 passed). If `gcc` is absent, expected SKIPPED — in that case compile-check manually: `gcc -Wall -Werror -I src -o /tmp/br tests/host/adpcm_byte_ring_harness.c && /tmp/br fifo`.

- [ ] **Step 6: Add the source file to the firmware build**

In `CMakeLists.txt`, in the `add_executable(movieplayer ...)` list, add the new file right after the existing `src/audio/hdmi_audio_ring.c` line:

```cmake
    src/audio/hdmi_audio_ring.c
    src/audio/adpcm_byte_ring.c
    src/audio/audio_hdmi.c
```

- [ ] **Step 7: Verify the firmware still builds**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2` (adding an unused-yet TU must not break the link).

- [ ] **Step 8: Commit**

```bash
git add src/audio/adpcm_byte_ring.h src/audio/adpcm_byte_ring.c \
        tests/host/adpcm_byte_ring_harness.c tests/test_adpcm_byte_ring.py CMakeLists.txt
git commit -m "feat(hdmi-audio): SPSC ADPCM byte ring (core0->core1) + host tests"
```

---

### Task 2: Split `audio_hdmi` into a core-0 producer and a core-1 pump

Refactor the pump so core 0 only *stages* ADPCM bytes and core 1 *consumes* them JIT. The decode+resample state moves to the consumer side (core-1-only), and the module gains the byte ring as a second injected dependency.

**Files:**
- Modify: `src/audio/audio_hdmi.h`
- Modify: `src/audio/audio_hdmi.c`
- Create: `tests/host/audio_hdmi_harness.c`
- Create: `tests/test_audio_hdmi.py`

**Interfaces:**
- Consumes: `adpcm_byte_ring_t` + its API (Task 1); `hdmi_audio_ring_t`, `hdmi_ring_free`, `hdmi_ring_push` (`audio/hdmi_audio_ring.h`); `adpcm_state_t`, `adpcm_state_reset`, `adpcm_decode_bytes` (`audio/adpcm.h`); `resample_state_t`, `resample_init`, `resample_16k_mono_to_48k_stereo` (`audio/resample.h`).
- Produces:
  - `void audio_hdmi_init(hdmi_audio_ring_t *ring48, adpcm_byte_ring_t *bytes);`
  - `uint32_t audio_hdmi_stage(const uint8_t *adpcm, uint32_t n);` — core-0 producer; pushes into the byte ring, returns bytes accepted.
  - `void audio_hdmi_topup(void);` — core-1 consumer (called from the refresh IRQ); pops ADPCM from the byte ring and fills the 48k ring, reserving 48k space per chunk so a decode is never lossy.

- [ ] **Step 1: Rewrite the header**

Replace the body of `src/audio/audio_hdmi.h` (keep the include guard name) with:

```c
// src/audio/audio_hdmi.h — HDMI-audio-mode pump, split across the cores. Core 0
// STAGES raw IMA-ADPCM bytes (audio_hdmi_stage) into an SPSC byte ring. Core 1's
// per-frame HDMI refresh IRQ CONSUMES them (audio_hdmi_topup): ADPCM -> 16 kHz mono
// -> x3 -> 48 kHz stereo, pushed into the HDMI audio ring the IRQ then drains. This
// is the codec-OFF counterpart to the I2S codec path.
#ifndef AUDIO_HDMI_H
#define AUDIO_HDMI_H
#include <stdint.h>
#include "audio/hdmi_audio_ring.h"
#include "audio/adpcm_byte_ring.h"

// Store both rings, reset the internal resample + ADPCM decoder state. Call once at
// boot on core 0, BEFORE core 1 starts topping up. ring48 is the 48 kHz stereo ring
// drained by the refresh IRQ; bytes is the core0->core1 ADPCM staging ring.
void audio_hdmi_init(hdmi_audio_ring_t *ring48, adpcm_byte_ring_t *bytes);

// Core-0 producer: copy up to n ADPCM bytes into the staging ring. Returns bytes
// accepted (< n only when the ring is full — genuine core-1 overload). No decode.
uint32_t audio_hdmi_stage(const uint8_t *adpcm, uint32_t n);

// Core-1 consumer (call from the refresh IRQ): drain the staging ring into the 48k
// ring until the 48k ring is full or the staging ring is empty. Reserves 48k space
// before each ADPCM chunk so the stateful decode is never lossy. Owns the decode +
// resample state; must run in a single context (the core-1 IRQ) only.
void audio_hdmi_topup(void);

#endif
```

- [ ] **Step 2: Write the failing test**

Create `tests/host/audio_hdmi_harness.c`:

```c
#include <stdio.h>
#include <string.h>
// Pull the units under test + their leaf deps into one host TU.
#include "audio/hdmi_audio_ring.c"
#include "audio/adpcm_byte_ring.c"
#include "audio/adpcm.c"
#include "audio/resample.c"
#include "audio/audio_hdmi.c"

static hdmi_audio_ring_t  ring48;
static adpcm_byte_ring_t  bytes;

static uint32_t ring48_avail(void) { return ring48.head - ring48.tail; }

int main(int argc, char **argv) {
    hdmi_ring_init(&ring48);
    adpcm_byte_ring_init(&bytes);
    audio_hdmi_init(&ring48, &bytes);
    if (argc < 2) return 1;

    if (!strcmp(argv[1], "count")) {
        // Stage 10 ADPCM bytes; 1 byte -> 2 mono 16k samples -> x3 = 6 stereo frames.
        // topup must move all 60 frames into the 48k ring (well under capacity).
        uint8_t in[10];
        for (int i = 0; i < 10; i++) in[i] = (uint8_t)(0x11 * (i & 7));
        uint32_t acc = audio_hdmi_stage(in, 10);
        audio_hdmi_topup();
        printf("acc=%u frames=%u byteleft=%u\n",
               acc, ring48_avail(), adpcm_byte_ring_avail(&bytes));
        return 0;
    }
    if (!strcmp(argv[1], "reserve")) {
        // Stage more audio than the 48k ring holds (400 bytes -> 2400 frames > ring).
        // topup must fill the ring WITHOUT overrunning it and leave the surplus ADPCM
        // in the staging ring (no loss, backpressure works).
        uint8_t in[400];
        for (int i = 0; i < 400; i++) in[i] = (uint8_t)(i * 3 + 1);
        audio_hdmi_stage(in, 400);
        audio_hdmi_topup();
        uint32_t frames = ring48_avail();
        uint32_t leftover = adpcm_byte_ring_avail(&bytes);
        int ok = (frames <= HDMI_RING_FRAMES - 1u) &&          // never overran
                 (frames >= HDMI_RING_FRAMES - 1u - 6u) &&     // filled to within one chunk
                 (leftover > 0u);                              // surplus preserved
        printf(ok ? "ok\n" : "bad f=%u left=%u\n", frames, leftover);
        return 0;
    }
    return 1;
}
```

Create `tests/test_audio_hdmi.py`:

```python
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("ah") / "ah.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "audio_hdmi_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_topup_moves_all_staged_frames(harness):
    # 10 bytes -> 60 stereo frames; nothing left in the byte ring
    assert run(harness, "count") == ["acc=10", "frames=60", "byteleft=0"]

def test_topup_reserves_and_never_overruns(harness):
    assert run(harness, "reserve") == ["ok"]
```

Note: the harness `#include`s `audio/adpcm.c` and `audio/resample.c` directly. Both are host-clean DSP (no Pico headers) — `resample.c` already compiles on the host via `tests/host/resample_harness.c`. If `adpcm.c` pulls a hardware header, hoist the pure decode into the harness include set the same way; do not add SDK deps to the host build.

- [ ] **Step 3: Run the test to verify it fails**

Run: `python -m pytest tests/test_audio_hdmi.py -v`
Expected: FAIL — `audio_hdmi.c` still has the old `audio_hdmi_init(ring)` / `audio_hdmi_pump` API, so the harness references (`audio_hdmi_init` two-arg, `audio_hdmi_stage`, `audio_hdmi_topup`) fail to compile.

- [ ] **Step 4: Rewrite the implementation**

Replace the body of `src/audio/audio_hdmi.c` with:

```c
// src/audio/audio_hdmi.c — HDMI-audio-mode pump, split across the cores (see the
// header). Core 0 stages ADPCM bytes; core 1's refresh IRQ decodes them JIT into the
// 48 kHz stereo ring it drains. The decode + resample state is core-1-only.
#include "audio/audio_hdmi.h"
#include "audio/adpcm.h"
#include "audio/resample.h"

// Per-topup chunk: <=64 ADPCM bytes -> 128 mono 16k samples -> up to 128*3 = 384
// interleaved L/R frames (768 int16s). We reserve room for a whole chunk in the 48k
// ring before decoding so the stateful decode is never lossy, then loop.
#define ADPCM_CHUNK_BYTES 64u
#define MONO_CHUNK_SAMPS  (ADPCM_CHUNK_BYTES * 2u)        // 128
#define STEREO_CHUNK_INTS (MONO_CHUNK_SAMPS * 3u * 2u)    // 768 (384 frames)
#define STEREO_CHUNK_FRAMES (MONO_CHUNK_SAMPS * 3u)       // 384

static hdmi_audio_ring_t *s_ring48;
static adpcm_byte_ring_t  *s_bytes;
static resample_state_t    s_rs;
static adpcm_state_t       s_adpcm;

void audio_hdmi_init(hdmi_audio_ring_t *ring48, adpcm_byte_ring_t *bytes) {
    s_ring48 = ring48;
    s_bytes  = bytes;
    resample_init(&s_rs);
    adpcm_state_reset(&s_adpcm);
}

uint32_t audio_hdmi_stage(const uint8_t *adpcm, uint32_t n) {
    return s_bytes ? adpcm_byte_ring_push(s_bytes, adpcm, n) : 0u;
}

void audio_hdmi_topup(void) {
    // Single-context (core-1 IRQ): static scratch keeps it off the IRQ stack.
    static int16_t mono[MONO_CHUNK_SAMPS];
    static int16_t stereo[STEREO_CHUNK_INTS];
    if (!s_ring48 || !s_bytes) return;

    for (;;) {
        uint32_t space = hdmi_ring_free(s_ring48);           // 48k frames free
        if (space < 6u) break;                               // < one ADPCM byte's output

        // Cap the chunk so its x6 output fits the reserved 48k space AND the scratch.
        uint32_t take = ADPCM_CHUNK_BYTES;
        uint32_t by_space = space / 6u;                      // frames -> bytes (6 frames/byte)
        if (take > by_space) take = by_space;
        if (take == 0u) break;

        uint8_t abytes[ADPCM_CHUNK_BYTES];
        uint32_t got = adpcm_byte_ring_pop(s_bytes, abytes, take);
        if (got == 0u) break;                                // staging ring empty

        uint32_t mono_n = adpcm_decode_bytes(&s_adpcm, abytes, got, mono);
        uint32_t st_ints = resample_16k_mono_to_48k_stereo(&s_rs, mono, mono_n,
                                                           stereo, STEREO_CHUNK_INTS);
        uint32_t frames = st_ints / 2u;
        hdmi_ring_push(s_ring48, stereo, frames);            // fits: space reserved above
    }
}
```

- [ ] **Step 5: Run the test to verify it passes**

Run: `python -m pytest tests/test_audio_hdmi.py -v`
Expected: PASS (2 passed), or SKIPPED with no host `gcc`.

- [ ] **Step 6: Commit** (player.c still calls the old API — it does not build yet; that is Task 3. Commit the module + tests now so the unit is reviewable in isolation.)

```bash
git add src/audio/audio_hdmi.h src/audio/audio_hdmi.c \
        tests/host/audio_hdmi_harness.c tests/test_audio_hdmi.py
git commit -m "feat(hdmi-audio): split audio_hdmi into core-0 stage + core-1 topup"
```

---

### Task 3: `feed_audio` (core 0) stages bytes — no decode, no spin

**Files:**
- Modify: `src/player/player.c` (the `feed_audio` function and its HDMI-specific `#define`s)

**Interfaces:**
- Consumes: `audio_hdmi_stage` (Task 2); existing `g_source.req_gen`, `acked_gen`.
- Produces: nothing new (behavioral change only).

- [ ] **Step 1: Remove the now-dead HDMI feed-chunk defines**

In `src/player/player.c`, delete the `HDMI_FEED_CHUNK` block and its static assert (the comment block above `feed_audio` that defines `HDMI_FEED_CHUNK` and `_Static_assert(HDMI_FEED_CHUNK * 6u <= HDMI_RING_FRAMES - 1u, ...)`). The byte ring, not the 48k ring, now bounds the feed, so the assert no longer applies.

- [ ] **Step 2: Rewrite the `feed_audio` HDMI branch**

Replace the current `feed_audio` function with:

```c
static bool feed_audio(uint32_t size) {
    uint8_t abuf[512];
    while (size) {
        uint32_t take = size < sizeof abuf ? size : (uint32_t)sizeof abuf;
        if (!read_exact(abuf, take)) return false;
        if (hdmi_audio_mode()) {
            // HDMI mode: STAGE raw ADPCM bytes for the core-1 pump. No decode and no
            // busy-spin on core 0 — the core-1 refresh IRQ drains this JIT. The small
            // byte ring only fills under genuine core-1 overload; back off briefly and
            // honour the session-abort so we never wedge (Gate D).
            uint32_t off = 0;
            while (off < take) {
                off += audio_hdmi_stage(abuf + off, take - off);
                if (off < take) {
                    if (g_source.req_gen != acked_gen) return false;
                    tight_loop_contents();
                }
            }
            size -= take;
            continue;
        }
        uint32_t off = 0;
        while (off < take) {
            uint32_t acc = audio_stream_feed(abuf + off, take - off);
            off += acc;
            if (off < take) {
                if (g_source.req_gen != acked_gen) return false;
                tight_loop_contents();
            }
        }
        size -= take;
    }
    return true;
}
```

(Keep the non-HDMI branch exactly as it was — shown here for context so the two share the `abuf`/`take`/`read_exact` scaffold.)

- [ ] **Step 3: Verify the firmware builds (forced-HDMI)**

Run: `powershell -File tools/build.ps1 -Clean -HdmiAudioForce`
Expected: `Build OK`. There must be no reference to `audio_hdmi_pump` or `audio_hdmi_ring_free` remaining — grep to confirm:

Run: `git grep -n "audio_hdmi_pump\|audio_hdmi_ring_free"`
Expected: no matches.

- [ ] **Step 4: Verify the normal (non-HDMI) build still links**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: `Build OK` (normal mode never calls the HDMI path; this confirms no accidental coupling).

- [ ] **Step 5: Commit**

```bash
git add src/player/player.c
git commit -m "feat(hdmi-audio): core-0 feed_audio stages ADPCM bytes, drops the pump+spin"
```

---

### Task 4: Move the refresh IRQ to core 1 + wire the topup callback

The refresh IRQ handler stays in `hstx_dvi.c`, but (a) it now calls a topup callback at the top of each frame, and (b) the `DMA_IRQ_0` NVIC enable moves from core-0 init to a per-core attach entry point that core 1 calls. `main.c` defines/inits the byte ring, injects it + the topup callback, and launches core 1 through a wrapper that attaches the IRQ.

**Files:**
- Modify: `src/display/hstx_dvi.h`
- Modify: `src/display/hstx_dvi.c`
- Modify: `src/main.c`

**Interfaces:**
- Consumes: `audio_hdmi_topup` (Task 2), `adpcm_byte_ring_init` (Task 1), `hdmi_audio_mode()` (`player/hdmi_mode.h`), `source_run` (`stream/source.h`), `multicore_launch_core1_with_stack`.
- Produces:
  - `void hstx_dvi_set_hdmi_topup(void (*cb)(void));` — inject the per-frame topup hook (call before `hstx_dvi_init_hdmi_audio`).
  - `void hstx_dvi_hdmi_irq_attach_this_core(void);` — enable `DMA_IRQ_0` on the *calling* core (call once from core 1).

- [ ] **Step 1: Extend the HDMI section of `hstx_dvi.h`**

In `src/display/hstx_dvi.h`, after `void hstx_dvi_set_hdmi_ring(hdmi_audio_ring_t *ring);`, add:

```c
// Inject the per-frame topup hook: the refresh IRQ calls this FIRST each frame (on the
// core that services DMA_IRQ_0) to refill the 48 kHz ring before draining it. Call
// before hstx_dvi_init_hdmi_audio(). NULL (default) = no topup (silence holds).
void hstx_dvi_set_hdmi_topup(void (*cb)(void));

// Enable DMA_IRQ_0 on the CALLING core so the per-frame refresh IRQ is serviced there.
// hstx_dvi_init_hdmi_audio() installs the handler + arms the DMA channel IRQ on core 0
// but deliberately does NOT enable the NVIC line; call this once from core 1 so the
// refresh (and its topup) runs off the video-decode core. No-op in plain-DVI mode.
void hstx_dvi_hdmi_irq_attach_this_core(void);
```

- [ ] **Step 2: Add the topup callback + call it in the refresh**

In `src/display/hstx_dvi.c`, near the other HDMI state (after `static volatile uint64_t g_hdmi_samples_played = 0;`), add:

```c
// Per-frame topup hook (refills the 48k ring from the ADPCM byte ring before the
// drain). Set via hstx_dvi_set_hdmi_topup; runs on whichever core services DMA_IRQ_0.
static void (*g_hdmi_topup)(void) = NULL;
```

Then in `hstx_hdmi_refresh(void)`, add the topup as the FIRST statement (before the `hstx_packet_t pkt;` / island loop):

```c
static void hstx_hdmi_refresh(void) {
    if (g_hdmi_topup) g_hdmi_topup();   // refill the 48k ring JIT (core-1 side)
    hstx_packet_t pkt;
    hstx_data_island_t di;
    /* ...unchanged island drain loop... */
```

- [ ] **Step 3: Stop enabling DMA_IRQ_0 on core 0; add the setter + per-core attach**

In `hstx_dma_start()`, in the `if (g_hdmi_audio) { ... }` block that installs the IRQ, remove the `irq_set_enabled(DMA_IRQ_0, true);` line. Leave the handler install and the channel-IRQ arm:

```c
    if (g_hdmi_audio) {
        // HDMI islands: one IRQ per frame on ch_screen completion (loop boundary)
        // drives the audio-island refresh. Install the handler + arm the DMA channel
        // IRQ here (core 0), but DO NOT enable the NVIC line on this core — core 1
        // enables it via hstx_dvi_hdmi_irq_attach_this_core() so the refresh + topup
        // run off the video-decode core. The plain DVI scanout stays zero-IRQ.
        dma_channel_set_irq0_enabled(ch_screen, true);
        irq_set_exclusive_handler(DMA_IRQ_0, hstx_frame_irq);
    }
```

Add the two new public functions (place them next to `hstx_dvi_set_hdmi_ring` / `hstx_dvi_hdmi_samples_played`):

```c
void hstx_dvi_set_hdmi_topup(void (*cb)(void)) { g_hdmi_topup = cb; }

void hstx_dvi_hdmi_irq_attach_this_core(void) {
    if (g_hdmi_audio) irq_set_enabled(DMA_IRQ_0, true);
}
```

Also add a cross-core note above `hstx_dvi_hdmi_samples_played` (the counter is now written on core 1, read on core 0):

```c
// NOTE: g_hdmi_samples_played is advanced by the refresh IRQ on CORE 1 and read here on
// core 0 (the A/V master clock). A 64-bit read can tear only across a low-word wrap,
// which at 48 kHz is ~24.8 h away — far longer than any movie — so the plain volatile
// read is safe for a session. (Add a hi/lo/hi seqlock read if that ever changes.)
uint64_t hstx_dvi_hdmi_samples_played(void) { return g_hdmi_samples_played; }
```

- [ ] **Step 4: Wire the byte ring + callback + core-1 attach in `main.c`**

In `src/main.c`:

Add the include near the audio includes:

```c
#include "audio/adpcm_byte_ring.h"
```

Add the byte-ring instance next to `static hdmi_audio_ring_t g_hdmi_ring;`:

```c
// Core0->core1 ADPCM staging ring (SRAM). Core 0 (feed_audio) stages raw ADPCM bytes;
// core 1's refresh IRQ decodes them JIT into g_hdmi_ring. Small: it only bridges the
// per-frame decode-gap jitter; the ~1 s audio lead lives in the PSRAM stream ring.
static adpcm_byte_ring_t g_adpcm_bytes;
```

Add the core-1 entry wrapper above `main()` (attaches the refresh IRQ on core 1, then runs the existing source loop):

```c
// Core-1 entry in HDMI mode: attach the per-frame refresh IRQ to THIS core (so the
// refresh + audio topup run off core 0), then run the normal USB/flash source loop.
static void core1_hdmi_entry(void) {
    hstx_dvi_hdmi_irq_attach_this_core();
    source_run();
}
```

In the HDMI branch of `main()`, change the ring/pump setup and the core-1 launch. Replace:

```c
        hdmi_ring_init(&g_hdmi_ring);
        hstx_dvi_set_hdmi_ring(&g_hdmi_ring);   // BEFORE hstx_dvi_init_hdmi_audio()
        audio_hdmi_init(&g_hdmi_ring);
        hstx_dvi_init_hdmi_audio(HSTX_VID_W_MAX, HSTX_HDMI_VID_H);
        DIAG("hstx: HDMI-audio up, clk_hstx=%u kHz\n",
             (unsigned)(clock_get_hz(clk_hstx) / 1000));

        multicore_launch_core1_with_stack(source_run, core1_stack,
                                          sizeof core1_stack);   // USB host / flash rig
```

with:

```c
        hdmi_ring_init(&g_hdmi_ring);
        adpcm_byte_ring_init(&g_adpcm_bytes);
        hstx_dvi_set_hdmi_ring(&g_hdmi_ring);          // BEFORE hstx_dvi_init_hdmi_audio()
        audio_hdmi_init(&g_hdmi_ring, &g_adpcm_bytes); // core0 stages, core1 tops up
        hstx_dvi_set_hdmi_topup(audio_hdmi_topup);     // refresh IRQ refills JIT (core 1)
        hstx_dvi_init_hdmi_audio(HSTX_VID_W_MAX, HSTX_HDMI_VID_H);
        DIAG("hstx: HDMI-audio up, clk_hstx=%u kHz\n",
             (unsigned)(clock_get_hz(clk_hstx) / 1000));

        multicore_launch_core1_with_stack(core1_hdmi_entry, core1_stack,
                                          sizeof core1_stack);   // attach IRQ + USB/flash
```

- [ ] **Step 5: Verify both builds link**

Run: `powershell -File tools/build.ps1 -Clean -HdmiAudioForce`
Expected: `Build OK`.

Run: `powershell -File tools/build.ps1 -Clean`
Expected: `Build OK` (normal mode: `core1_hdmi_entry`/topup are unused there but must not break the link; `hstx_dvi_hdmi_irq_attach_this_core` no-ops when `g_hdmi_audio` is false).

- [ ] **Step 6: Commit**

```bash
git add src/display/hstx_dvi.h src/display/hstx_dvi.c src/main.c
git commit -m "feat(hdmi-audio): service the refresh IRQ + topup on core 1"
```

---

### Task 5: On-device validation + findings writeup

The real acceptance gate. Tasks 3-4 have no host test; they are validated together here on hardware.

**Files:**
- Create: `docs/superpowers/findings/2026-07-06-hdmi-audio-core1-offload.md`
- Update memory: `hdmi-audio-production-status` (record the offload result).

- [ ] **Step 1: Build the forced-HDMI image**

Run: `powershell -File tools/build.ps1 -Clean -HdmiAudioForce`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2`.

- [ ] **Step 2: Flash and boot**

Run: `powershell -File tools/flash.ps1`
Then **power-cycle the board** (unplug/replug USB power). Connect HDMI to the TV and insert a USB drive with at least one `.fwmv` movie. Auto-play starts the first movie (HDMI home screen is LCD-only/invisible).

- [ ] **Step 3: Validate video is realtime**

Watch the movie on the TV. Expected: playback runs at natural speed — no slow-motion, no stutter. (Before this change it ran below realtime.) Judge with the SWD probe RELEASED — a connected halt freezes video and invalidates the observation.

- [ ] **Step 4: Validate audio underrun ≈ 0**

With steady-state playback, take a SINGLE brief SWD peek of the 48k ring's `underrun` counter (`hdmi_audio_ring_t.underrun` in `g_hdmi_ring`), then release the probe. Recipe per the dev workflow:
- `openocd ... -c "targets rp2350.cm0; halt; mdw <addr of g_hdmi_ring.underrun>; resume; exit"` (resolve the address from the `.elf` map / `arm-none-eabi-nm`).
Expected: `underrun` is ~0 and NOT climbing frame-over-frame at steady state (contrast: ~34 % of frames at a 1024-frame ring before the fix). A one-shot single-halt read perturbs the count by at most a couple of frames; that is fine. Do NOT poll it in a loop.

- [ ] **Step 5: Validate the USB stream never starves**

Let a movie play through to auto-advance (EOF handoff) and for ~1-2 minutes. Expected: no stall/rebuffer pauses, clean advance to the next file — the 8 MiB PSRAM stream ring absorbs the added 60 Hz core-1 IRQ load. If stalls appear, capture core-1's PC over SWD (probe the `req_gen`/`ack_gen` handshake and `sring_avail`) and diagnose before claiming done.

- [ ] **Step 6: Write the findings doc**

Create `docs/superpowers/findings/2026-07-06-hdmi-audio-core1-offload.md` recording: what was moved to core 1, the measured before/after (video pacing, `underrun` counts, any stream stalls), the exact SWD addresses/commands used, and anything surprising (e.g. IRQ latency, stack headroom on core 1). Keep it concrete — this is the on-device record the next session will trust.

- [ ] **Step 7: Commit + reflash the normal player**

```bash
git add docs/superpowers/findings/2026-07-06-hdmi-audio-core1-offload.md
git commit -m "docs(hdmi-audio): core-1 offload on-device findings"
```

Then restore the normal (LCD + codec) build so the bench board is not left in forced-HDMI mode:

Run: `powershell -File tools/build.ps1 -Clean` then `powershell -File tools/flash.ps1` and power-cycle.

- [ ] **Step 8: Update project memory**

Update the `hdmi-audio-production-status` memory: the two quality defects (slow video / crackly audio) are resolved by the core-1 offload; note the branch `feat/hdmi-audio-core1`, that the byte ring is SRAM (PSRAM was full), and that the flash-flag toggle (production Tasks 9/11) is still the remaining pre-merge work.

---

## Self-Review

**Spec coverage:**
- Component 1 (adpcm_byte_ring, SRAM, SPSC) → Task 1. ✔ (SRAM/4 KB per the corrected decision.)
- Component 2 (feed_audio → byte push, no spin/pump) → Task 3. ✔
- Component 3 (refresh IRQ relocated to core 1, per-core enable) → Task 4 Steps 1/3/4. ✔
- Component 4 (JIT pump inside the IRQ) → Task 2 (`audio_hdmi_topup`) + Task 4 Step 2 (called from `hstx_hdmi_refresh`). ✔
- Master-clock unchanged + cross-core 64-bit read note → Task 4 Step 3. ✔
- Testing (host unit + on-device gates) → Tasks 1, 2 (host) and Task 5 (device). ✔
- Out-of-scope items (ring size, height, flash-flag toggle, seek/pause) → untouched; noted in Task 5 Step 8. ✔

**Placeholder scan:** No TBD/TODO; every code step shows full code; on-device steps name exact commands and the counter to read. ✔

**Type consistency:** `audio_hdmi_init(hdmi_audio_ring_t*, adpcm_byte_ring_t*)`, `audio_hdmi_stage`, `audio_hdmi_topup`, `adpcm_byte_ring_{init,free,avail,push,pop}`, `hstx_dvi_set_hdmi_topup`, `hstx_dvi_hdmi_irq_attach_this_core` are used identically in the header, the .c, the harnesses, and the call sites across Tasks 1-4. ✔
