# Movie Playback Stage 1 Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** The MJPEG `clip.fwmv` plays looped, paced and letterboxed, on the FreeWili 2 panel — read memory-mapped from flash at `0x10100000`, decoded by TJpgDec into the single SRAM framebuffer, blitted blocking, with diagnostics over SEGGER RTT.

**Architecture:** Firmware stays flash-resident at `0x10000000`; the movie blob is openocd-programmed at `0x10100000` and read via XIP pointer (no init needed). Pipeline per frame: `fwmv_get_frame` → `decode_mjpeg_frame` (TJpgDec → big-endian RGB565) → `st7796_blit_centered` → `sleep_until` pacing. All status goes through `DIAG()` → RTT, served by openocd over the existing CMSIS-DAP probe.

**Tech Stack:** Pico SDK 2.2.0, RP2350, TJpgDec R0.03 (ChaN), SEGGER RTT, openocd 0.12 RTT server, ffmpeg/Python host tooling (existing).

**Spec:** `docs/superpowers/specs/2026-06-11-playback-stage1-design.md`
**Branch:** `feat/playback-stage1` (already checked out)

**Facts the engineer must know:**
- Working dir `C:\~prj\Dropbox\vibeProjects\movieplayer` — the `~` is a LITERAL character. Never modify anything under `C:\~prj\Dropbox\FreeWilli\` (read-only master repo).
- The display driver (`src/display/st7796.c`) is hardware-verified — do not alter its init sequence. The framebuffer convention is BIG-ENDIAN RGB565 (high byte first in memory).
- FW2 has no UART and its USB is host-mode: printf/USB-CDC is useless on target. RTT is the only text channel.
- Flash/run via `tools/flash.ps1` (firmware) and `tools/flash_movie.ps1` (movie, created in Task 2). Hardware gates need the user's eyes — STOP and ask at gates marked USER GATE. RTT gates can be verified by the controller via `tools/rtt.ps1`.
- Builds: `powershell -File tools/build.ps1` → `C:/buildfiles/movieplayer/movieplayer.elf`. Warnings ≠ errors.

---

### Task 1: RTT diagnostics foundation

**Files:**
- Create: `third_party/segger_rtt/SEGGER_RTT.c`, `SEGGER_RTT.h`, `SEGGER_RTT_Conf.h`, `SEGGER_RTT_printf.c`
- Create: `src/platform/diag.h`
- Create: `tools/rtt.ps1`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Vendor SEGGER RTT**

Download the four files from SEGGER's official GitHub into `third_party/segger_rtt/`:

```powershell
$dst = 'C:\~prj\Dropbox\vibeProjects\movieplayer\third_party\segger_rtt'
New-Item -ItemType Directory -Force $dst | Out-Null
$base = 'https://raw.githubusercontent.com/SEGGERMicro/RTT/master'
Invoke-WebRequest "$base/RTT/SEGGER_RTT.c"        -OutFile "$dst/SEGGER_RTT.c"
Invoke-WebRequest "$base/RTT/SEGGER_RTT.h"        -OutFile "$dst/SEGGER_RTT.h"
Invoke-WebRequest "$base/RTT/SEGGER_RTT_printf.c" -OutFile "$dst/SEGGER_RTT_printf.c"
Invoke-WebRequest "$base/Config/SEGGER_RTT_Conf.h" -OutFile "$dst/SEGGER_RTT_Conf.h"
```

Sanity-check each file starts with SEGGER's license banner and `SEGGER_RTT.h` defines `SEGGER_RTT_WriteString`. If the URLs 404 (repo layout moved), search GitHub for the official "SEGGERMicro/RTT" repo and adjust paths; if no network, report BLOCKED — do not hand-write RTT.

- [ ] **Step 2: Write `src/platform/diag.h`**

```c
// src/platform/diag.h — on-target diagnostics over SEGGER RTT (channel 0).
// FW2 has no UART and host-mode USB, so RTT via the debug probe is the only
// text channel. View with tools/rtt.ps1 (openocd RTT server).
// SEGGER_RTT_printf supports %d %u %x %s %c and field widths — NO floats.
#ifndef DIAG_H
#define DIAG_H
#include "SEGGER_RTT.h"

#define DIAG(...) SEGGER_RTT_printf(0, __VA_ARGS__)

#endif
```

- [ ] **Step 3: Update `CMakeLists.txt`** (replace entire contents)

```cmake
cmake_minimum_required(VERSION 3.13)

include(pico_sdk_import.cmake)

project(movieplayer C CXX ASM)
pico_sdk_init()

add_executable(movieplayer
    src/main.c
    src/platform/board.c
    src/display/st7796.c
    third_party/segger_rtt/SEGGER_RTT.c
    third_party/segger_rtt/SEGGER_RTT_printf.c
)

target_include_directories(movieplayer PRIVATE src third_party/segger_rtt)

target_link_libraries(movieplayer PRIVATE
    pico_stdlib
    hardware_clocks
    hardware_gpio
    hardware_spi
    hardware_dma
)

# FreeWili 2 display processor: flash-resident binary at 0x10000000, movie blob
# at 0x10100000 (see tools/flash_movie.ps1). No UART; USB is host-mode — all
# diagnostics go over SEGGER RTT (src/platform/diag.h, view with tools/rtt.ps1).
pico_enable_stdio_usb(movieplayer 0)
pico_enable_stdio_uart(movieplayer 0)

pico_add_extra_outputs(movieplayer)
```

(Drops `hardware_pwm` — no PWM code remains — and turns off USB stdio per spec.)

- [ ] **Step 4: Replace `src/main.c`** (printf/stdio → DIAG; keep the proven checkerboard for now)

```c
#include "pico/stdlib.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "display/st7796.h"

int main(void) {
    board_init();
    DIAG("FreeWili movie player: boot\n");

    st7796_init();

    // 307200 bytes (480*320*2) — fits internal SRAM for bring-up; Stage 2 moves to PSRAM.
    static uint16_t fb[ST7796_W * ST7796_H];
    for (int y = 0; y < ST7796_H; y++)
        for (int x = 0; x < ST7796_W; x++) {
            uint16_t c = ((x >> 4) ^ (y >> 4)) & 1 ? 0xF800 : 0x001F; // red/blue checker
            uint16_t be = (uint16_t)((c << 8) | (c >> 8));            // big-endian for SPI byte order
            fb[y*ST7796_W + x] = be;
        }

    st7796_blit_full(fb, true);
    sleep_ms(100);
    board_backlight_set(255);
    DIAG("checkerboard up\n");

    while (true) { tight_loop_contents(); }
}
```

- [ ] **Step 5: Write `tools/rtt.ps1`**

```powershell
# tools/rtt.ps1 — live RTT console over the CMSIS-DAP probe via OpenOCD.
# Starts an attached (no-flash) OpenOCD with an RTT server on TCP 9090 and
# bridges it to this console. Ctrl+C to stop (kills the OpenOCD it spawned).
#
# Usage: powershell -File tools/rtt.ps1 [-Seconds 0]   # 0 = run until Ctrl+C
param(
    [int]$Port = 9090,
    [int]$Seconds = 0,       # >0: capture for N seconds then exit (for scripted checks)
    [int]$AdapterKHz = 5000
)
$ErrorActionPreference = 'Stop'

$PicoRoot   = "$env:USERPROFILE/.pico-sdk"
$OpenOcd    = "$PicoRoot/openocd/0.12.0+dev/openocd.exe"
$OcdScripts = "$PicoRoot/openocd/0.12.0+dev/scripts"
foreach ($p in @($OpenOcd, $OcdScripts)) { if (-not (Test-Path $p)) { throw "Missing: $p" } }

# RP2350 SRAM is 0x20000000..0x20082000; the RTT control block lives somewhere in it.
$ocdArgs = @(
    '-s', $OcdScripts,
    '-f', 'interface/cmsis-dap.cfg',
    '-c', "adapter speed $AdapterKHz",
    '-f', 'target/rp2350.cfg',
    '-c', 'init',
    '-c', 'rtt setup 0x20000000 0x82000 "SEGGER RTT"',
    '-c', 'rtt start',
    '-c', "rtt server start $Port 0"
)
$ocd = Start-Process -FilePath $OpenOcd -ArgumentList $ocdArgs -PassThru -WindowStyle Hidden
try {
    Start-Sleep -Seconds 2   # let openocd attach and find the control block
    if ($ocd.HasExited) { throw "openocd exited early (code $($ocd.ExitCode)) - is the probe connected?" }
    $client = New-Object System.Net.Sockets.TcpClient('127.0.0.1', $Port)
    $stream = $client.GetStream()
    $buf = New-Object byte[] 4096
    $deadline = if ($Seconds -gt 0) { (Get-Date).AddSeconds($Seconds) } else { [datetime]::MaxValue }
    Write-Host "--- RTT connected (port $Port) ---"
    while ((Get-Date) -lt $deadline) {
        if ($stream.DataAvailable) {
            $n = $stream.Read($buf, 0, $buf.Length)
            if ($n -le 0) { break }
            Write-Host -NoNewline ([System.Text.Encoding]::ASCII.GetString($buf, 0, $n))
        } else {
            Start-Sleep -Milliseconds 50
        }
    }
} finally {
    if ($client) { $client.Close() }
    if (-not $ocd.HasExited) { Stop-Process -Id $ocd.Id -Force }
}
Write-Host "`n--- RTT closed ---"
```

- [ ] **Step 6: Build, flash, verify RTT end-to-end**

```powershell
powershell -File tools/build.ps1
powershell -File tools/flash.ps1
powershell -File tools/rtt.ps1 -Seconds 8
```

Expected: build OK; flash `Verified OK`; the RTT capture prints `FreeWili movie player: boot` and `checkerboard up`. NOTE: those lines are emitted once at boot — flash.ps1 resets the target, and openocd attaches a couple of seconds later, so the boot lines may already be gone. If the capture is empty, re-run `tools/flash.ps1` (resetting the target) ~1 second after starting `tools/rtt.ps1` in another shell — or simply accept seeing no boot lines but verify `rtt setup` found the control block (openocd logs "Control block found"). To make this deterministic, main.c above prints nothing periodic — so the canonical check is: start rtt.ps1 with `-Seconds 15`, then immediately run flash.ps1 from a second shell; the capture must show both lines.

- [ ] **Step 7: Commit**

```powershell
git add third_party/segger_rtt src/platform/diag.h tools/rtt.ps1 CMakeLists.txt src/main.c
git commit -m @'
feat: SEGGER RTT diagnostics over the debug probe (DIAG macro + rtt.ps1)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 2: Movie asset + flash_movie.ps1 (host side, TDD)

**Files:**
- Modify: `tools/make_flash_uf2.py` (default base → 0x10100000)
- Modify: `tests/test_fwmv_pack.py` (cover the new default)
- Modify: `tools/convert.ps1` (message + base)
- Create: `tools/flash_movie.ps1`

- [ ] **Step 1: Write the failing test**

In `tests/test_fwmv_pack.py`, find `test_make_flash_uf2_blocks` and add after it:

```python
def test_make_flash_uf2_default_base_is_movie_offset(tmp_path):
    # Stage 1 flash layout: program at 0x10000000, movie at 0x10100000.
    src = tmp_path / "blob.bin"
    src.write_bytes(b"\xAB" * 1000)
    out = tmp_path / "blob.uf2"
    from tools.make_flash_uf2 import convert
    convert(str(src), str(out))
    first_block = out.read_bytes()[:32]
    import struct
    addr = struct.unpack("<I", first_block[12:16])[0]
    assert addr == 0x10100000
```

- [ ] **Step 2: Run it — must FAIL**

Run: `python -m pytest tests/test_fwmv_pack.py::test_make_flash_uf2_default_base_is_movie_offset -v`
Expected: FAIL with `assert 268435456 == 269484032` (0x10000000 != 0x10100000).

- [ ] **Step 3: Change the default base**

In `tools/make_flash_uf2.py` change both defaults:
- `def convert(in_path, out_path, base_addr=0x10000000, ...)` → `base_addr=0x10100000`
- `ap.add_argument("--base", default="0x10000000")` → `default="0x10100000"`

- [ ] **Step 4: Run the full suite — must PASS**

Run: `python -m pytest tests/ -v`
Expected: 5 passed. (If `test_make_flash_uf2_blocks` asserted the old base, update that assertion to `0x10100000` too — read it first.)

- [ ] **Step 5: Update `tools/convert.ps1` last line block**

Replace:
```powershell
python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
Write-Host "Wrote $OutDir/clip_flash.uf2 (load to flash with picotool)."
```
with:
```powershell
python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
Write-Host "Wrote $OutDir/clip.fwmv (flash with tools/flash_movie.ps1; UF2 kept for BOOTSEL use)."
```
Also change the budget line `if ($bytes -gt 16777216)` to `if ($bytes -gt 15728640)` and its message to `"FWMV exceeds 15MB movie region (flash 16MB minus 1MB program) - reduce duration/quality/res."`

- [ ] **Step 6: Write `tools/flash_movie.ps1`**

```powershell
# tools/flash_movie.ps1 — program the FWMV movie blob into flash at 0x10100000
# (1MB reserved for the firmware at 0x10000000) over the debug probe via OpenOCD.
#
# Usage: powershell -File tools/flash_movie.ps1 [-Fwmv path]
param(
    [string]$Fwmv      = "C:/buildfiles/movieplayer/movie/clip.fwmv",
    [string]$Offset    = "0x10100000",
    [int]$AdapterKHz   = 5000
)
$ErrorActionPreference = 'Stop'

$PicoRoot   = "$env:USERPROFILE/.pico-sdk"
$OpenOcd    = "$PicoRoot/openocd/0.12.0+dev/openocd.exe"
$OcdScripts = "$PicoRoot/openocd/0.12.0+dev/scripts"
foreach ($p in @($OpenOcd, $OcdScripts)) { if (-not (Test-Path $p)) { throw "Missing: $p" } }
if (-not (Test-Path $Fwmv)) { throw "FWMV not found: $Fwmv (run tools/convert.ps1 first)" }

$fwd = $Fwmv -replace '\\','/'
& $OpenOcd -s $OcdScripts `
    -f "interface/cmsis-dap.cfg" `
    -c "adapter speed $AdapterKHz" `
    -f "target/rp2350.cfg" `
    -c "program {$fwd} $Offset verify reset exit"
if ($LASTEXITCODE -ne 0) { throw "openocd movie program failed ($LASTEXITCODE)" }
Write-Host "Movie flashed at $Offset -> $Fwmv"
```

- [ ] **Step 7: Generate and validate the clip, then flash it**

```powershell
powershell -File tools/convert.ps1 -Duration 4
python -m tools.decode_to_png --in C:/buildfiles/movieplayer/movie/clip.fwmv --out C:/buildfiles/movieplayer/movie/png --count 2
powershell -File tools/flash_movie.ps1
```

Expected: ffmpeg emits ~60 frames; `clip.fwmv` ~2-4 MB; decode_to_png writes 2 PNGs (open one with the Read tool to eyeball it: should be a recognizable video frame, 480x270); openocd ends `Verified OK`. (Check `tools/decode_to_png.py` flags first with `python -m tools.decode_to_png --help` and adapt the command if its arguments differ.)

- [ ] **Step 8: Commit**

```powershell
git add tools/make_flash_uf2.py tests/test_fwmv_pack.py tools/convert.ps1 tools/flash_movie.ps1
git commit -m @'
feat: movie flash layout at 0x10100000 + flash_movie.ps1 (SWD path)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 3: FWMV parser + header readback — GATE 1 (RTT, controller-verifiable)

**Files:**
- Create: `src/video/fwmv.c`
- Modify: `CMakeLists.txt` (add source), `src/main.c`

- [ ] **Step 1: Write `src/video/fwmv.c`**

```c
// src/video/fwmv.c — header/index parser over a memory-mapped FWMV blob.
#include "video/fwmv.h"
#include <string.h>

int fwmv_open(const uint8_t *blob, uint32_t blob_size,
              const fwmv_header_t **hdr_out, const fwmv_index_entry_t **index_out) {
    if (blob_size < FWMV_HEADER_SIZE) return -1;
    const fwmv_header_t *h = (const fwmv_header_t *)blob;
    if (memcmp(h->magic, FWMV_MAGIC, 4) != 0) return -2;
    if (h->index_offset + (uint64_t)h->frame_count * sizeof(fwmv_index_entry_t) > blob_size)
        return -3;
    *hdr_out = h;
    *index_out = (const fwmv_index_entry_t *)(blob + h->index_offset);
    return 0;
}

int fwmv_get_frame(const uint8_t *blob, const fwmv_header_t *hdr,
                   const fwmv_index_entry_t *index, uint32_t i,
                   const uint8_t **data, uint32_t *size) {
    if (i >= hdr->frame_count) return -1;
    *data = blob + hdr->data_offset + index[i].offset;
    *size = index[i].size;
    return 0;
}
```

- [ ] **Step 2: Add to CMake**

In `CMakeLists.txt` `add_executable(movieplayer ...)` add a line `    src/video/fwmv.c` after `src/display/st7796.c`.

- [ ] **Step 3: Header readback in `src/main.c`**

Add includes after the existing ones:
```c
#include "video/fwmv.h"
#include "hardware/regs/addressmap.h"   // XIP_BASE
```
Add before `int main(void)`:
```c
#define FWMV_FLASH_OFFSET 0x100000u                   // movie at 1MB (tools/flash_movie.ps1)
#define FWMV_MAX_SIZE     (15u * 1024u * 1024u)       // 16MB flash minus 1MB program
```
Add inside main, after `st7796_init();` and before the checkerboard block:
```c
    const uint8_t *blob = (const uint8_t *)(XIP_BASE + FWMV_FLASH_OFFSET);
    const fwmv_header_t *hdr; const fwmv_index_entry_t *idx;
    int rc = fwmv_open(blob, FWMV_MAX_SIZE, &hdr, &idx);
    if (rc == 0) {
        DIAG("fwmv_open rc=0 frames=%u %ux%u codec=%u fps=%u/%u\n",
             (unsigned)hdr->frame_count, hdr->width, hdr->height,
             hdr->codec, hdr->fps_num, hdr->fps_den);
    } else {
        DIAG("fwmv_open rc=%d (no movie at 0x10100000?)\n", rc);
    }
```

- [ ] **Step 4: Build, flash, GATE 1 over RTT**

```powershell
powershell -File tools/build.ps1
# start RTT capture first, then reset via flash in a second shell (boot lines are one-shot):
powershell -File tools/rtt.ps1 -Seconds 20    # in background / separate shell
powershell -File tools/flash.ps1
```
Expected in the RTT capture: `fwmv_open rc=0 frames=60 480x270 codec=1 fps=15/1` (frame count matches the 4-second 15fps clip). The controller verifies this — no user needed. If rc=-2: movie not flashed or wrong offset — re-run `tools/flash_movie.ps1` and check its `Verified OK`.

- [ ] **Step 5: Commit**

```powershell
git add src/video/fwmv.c CMakeLists.txt src/main.c
git commit -m @'
feat: FWMV parser + header readback over RTT (movie mapped at 0x10100000)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 4: Vendor TJpgDec + decoders

**Files:**
- Create: `third_party/tjpgd/tjpgd.c`, `tjpgd.h`, `tjpgdcnf.h`
- Create: `src/video/decoder.h`, `src/video/decoder.c`, `src/video/decode_raw.c`, `src/video/decode_mjpeg.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Vendor TJpgDec R0.03**

Preferred: download pristine ChaN sources:
```powershell
$dst = 'C:\~prj\Dropbox\vibeProjects\movieplayer\third_party\tjpgd'
New-Item -ItemType Directory -Force $dst | Out-Null
Invoke-WebRequest 'http://elm-chan.org/fsw/tjpgd/arc/tjpgd3.zip' -OutFile "$env:TEMP\tjpgd3.zip"
Expand-Archive "$env:TEMP\tjpgd3.zip" "$env:TEMP\tjpgd3" -Force
Copy-Item "$env:TEMP\tjpgd3\src\tjpgd.c" $dst
Copy-Item "$env:TEMP\tjpgd3\src\tjpgd.h" $dst
```
(Adjust inner zip paths if the archive layout differs — find `tjpgd.c` inside it.)

Fallback if elm-chan.org is unreachable: copy the LVGL-vendored copy from the master repo and strip its LVGL wrapper:
```powershell
$src = 'C:\~prj\Dropbox\FreeWilli\master\freewili-firmware\freewilimain\lvgl\src\libs\tjpgd'
Copy-Item "$src\tjpgd.c" $dst
Copy-Item "$src\tjpgd.h" $dst
```
then in BOTH copied files delete the line `#include "../../lv_conf_internal.h"`, delete the `#if LV_USE_TJPGD` line and its matching final `#endif /*LV_USE_TJPGD*/`, and in tjpgd.c delete any `#include "lv_..."` lines. The result must compile standalone. Either way, do NOT copy LVGL's `tjpgdcnf.h` — write ours next.

- [ ] **Step 2: Write `third_party/tjpgd/tjpgdcnf.h`**

```c
/* tjpgdcnf.h — TJpgDec configuration for the FreeWili 2 movie player. */

#define JD_SZBUF        512   /* input stream read unit (bytes) */
#define JD_FORMAT       1     /* output: 1 = RGB565 */
#define JD_USE_SCALE    1     /* enable output scaling (jd_decomp scale arg) */
#define JD_TBLCLIP      1     /* faster saturation via 1KB table */
#define JD_FASTDECODE   2     /* table-driven huffman decode (needs ~6KB more work area) */
```

- [ ] **Step 3: Write `src/video/decoder.h`**

```c
// src/video/decoder.h — pluggable per-codec frame decoders.
#ifndef DECODER_H
#define DECODER_H
#include <stdint.h>

// Decode one encoded frame (`src`,`src_size`) into a BIG-ENDIAN RGB565 buffer
// `dst` sized w*h (high byte first in memory, matching the ST7796 byte lane).
// Returns 0 on success, negative on error.
typedef int (*decode_frame_fn)(const uint8_t *src, uint32_t src_size,
                               uint16_t *dst, int w, int h);

// Select a decoder by FWMV codec id (FWMV_CODEC_*). Returns NULL if unsupported.
decode_frame_fn decoder_for_codec(int codec_id);

#endif
```

- [ ] **Step 4: Write `src/video/decoder.c`**

```c
// src/video/decoder.c — codec id -> decoder selector.
#include "video/decoder.h"
#include "video/fwmv.h"

int decode_raw565_frame(const uint8_t *src, uint32_t src_size, uint16_t *dst, int w, int h);
int decode_mjpeg_frame (const uint8_t *src, uint32_t src_size, uint16_t *dst, int w, int h);

decode_frame_fn decoder_for_codec(int codec_id) {
    switch (codec_id) {
        case FWMV_CODEC_RAW565: return decode_raw565_frame;
        case FWMV_CODEC_MJPEG:  return decode_mjpeg_frame;
        default:                return 0;
    }
}
```

- [ ] **Step 5: Write `src/video/decode_raw.c`**

```c
// src/video/decode_raw.c — RAW565 frames are stored big-endian already; copy through.
#include "video/decoder.h"
#include <string.h>

int decode_raw565_frame(const uint8_t *src, uint32_t src_size,
                        uint16_t *dst, int w, int h) {
    uint32_t need = (uint32_t)w * h * 2;
    if (src_size < need) return -1;
    memcpy(dst, src, need);
    return 0;
}
```

- [ ] **Step 6: Write `src/video/decode_mjpeg.c`**

```c
// src/video/decode_mjpeg.c — TJpgDec: one JPEG frame -> big-endian RGB565 buffer.
#include "video/decoder.h"
#include "tjpgd.h"
#include <string.h>

typedef struct {
    const uint8_t *src; uint32_t src_size, src_pos;
    uint16_t *dst; int w, h;
} mj_ctx_t;

static size_t in_cb(JDEC *jd, uint8_t *buf, size_t len) {
    mj_ctx_t *c = (mj_ctx_t *)jd->device;
    uint32_t avail = c->src_size - c->src_pos;
    if (len > avail) len = avail;
    if (buf) memcpy(buf, c->src + c->src_pos, len);
    c->src_pos += len;
    return len;
}

static int out_cb(JDEC *jd, void *bitmap, JRECT *r) {
    mj_ctx_t *c = (mj_ctx_t *)jd->device;
    const uint16_t *px = (const uint16_t *)bitmap;   // native-endian RGB565 from TJpgDec
    for (int y = r->top; y <= r->bottom; y++) {
        if (y >= c->h) break;
        uint16_t *row = c->dst + (size_t)y * c->w + r->left;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            if (x < c->w) *row++ = (uint16_t)((v << 8) | (v >> 8)); // store big-endian
        }
    }
    return 1;
}

int decode_mjpeg_frame(const uint8_t *src, uint32_t src_size,
                       uint16_t *dst, int w, int h) {
    // ~3.1KB base + ~6.1KB for JD_FASTDECODE=2; 10KB static is comfortably enough.
    static uint8_t work[10240];
    mj_ctx_t ctx = { src, src_size, 0, dst, w, h };
    JDEC jd;
    if (jd_prepare(&jd, in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd.width != w || jd.height != h) return -3;   // clip must match header dims
    if (jd_decomp(&jd, out_cb, 0) != JDR_OK) return -2;   // scale 0 = 1:1
    return 0;
}
```

- [ ] **Step 7: Add all of it to CMake**

In `CMakeLists.txt`:
- In `add_executable(...)` add after `src/video/fwmv.c`:
```
    src/video/decoder.c
    src/video/decode_raw.c
    src/video/decode_mjpeg.c
    third_party/tjpgd/tjpgd.c
```
- In `target_include_directories(...)` add `third_party/tjpgd` after `third_party/segger_rtt`.

- [ ] **Step 8: Build (compile check)**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`. TJpgDec is C89-ish and may warn under `-Wall`; warnings are fine. If `in_cb`'s `size_t` signature clashes with the vendored TJpgDec version (R0.01 used `uint16_t` lengths), match the prototypes in the vendored `tjpgd.h` exactly.

- [ ] **Step 9: Commit**

```powershell
git add third_party/tjpgd src/video/decoder.h src/video/decoder.c src/video/decode_raw.c src/video/decode_mjpeg.c CMakeLists.txt
git commit -m @'
feat: vendor TJpgDec + MJPEG/RAW565 decoders into big-endian RGB565

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 5: Centered (letterbox) blit in the display driver

**Files:**
- Modify: `src/display/st7796.c`, `src/display/st7796.h`

- [ ] **Step 1: Factor a pixel-push helper and add the centered blit in `st7796.c`**

Replace `st7796_blit_full` and add the new function so the file's blit section reads:

```c
// RAMWR + raw pixel bytes for the previously set window. CS/DC framed here.
static void push_pixels(const uint8_t *bytes, size_t n) {
    gpio_put(PIN_LCD_CS, 0);
    gpio_put(PIN_LCD_DC, 0);
    uint8_t ramwr = 0x2C;
    spi_write_blocking(LCD_SPI, &ramwr, 1);
    gpio_put(PIN_LCD_DC, 1);
    spi_write_blocking(LCD_SPI, bytes, n);
    gpio_put(PIN_LCD_CS, 1);
}

void st7796_blit_full(const uint16_t *fb, bool wait) {
    st7796_set_window(0, 0, ST7796_W - 1, ST7796_H - 1);
    // fb is pre-byte-swapped (big-endian on the wire); send raw, MSB-first.
    push_pixels((const uint8_t *)fb, (size_t)ST7796_W * ST7796_H * 2);
    (void)wait;
}

void st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait) {
    static int painted_w = -1, painted_h = -1;
    if (painted_w != w || painted_h != h) {
        // Geometry changed: paint the whole panel in the bar color once; afterwards
        // only the image window is rewritten each frame.
        static uint16_t line[ST7796_W];
        for (int x = 0; x < ST7796_W; x++) line[x] = bar_be;
        for (int y = 0; y < ST7796_H; y++) {
            st7796_set_window(0, y, ST7796_W - 1, y);
            push_pixels((const uint8_t *)line, sizeof line);
        }
        painted_w = w; painted_h = h;
    }
    int x0 = (ST7796_W - w) / 2, y0 = (ST7796_H - h) / 2;
    st7796_set_window(x0, y0, x0 + w - 1, y0 + h - 1);
    push_pixels((const uint8_t *)img, (size_t)w * h * 2);
    (void)wait;
}
```

- [ ] **Step 2: Declare it in `st7796.h`**

Add before the `st7796_wait_blit` declaration:

```c
// Blit a w*h big-endian RGB565 image centered on the panel. On the first call (or
// when w/h change) the surrounding letterbox bars are painted in `bar_be`
// (a big-endian RGB565 color); subsequent calls rewrite only the image window.
// Currently always blocking; `wait` is ignored (kept for the future DMA version).
void st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait);
```

- [ ] **Step 3: Build (compile check)**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`, no new warnings.

- [ ] **Step 4: Commit**

```powershell
git add src/display/st7796.c src/display/st7796.h
git commit -m @'
feat: centered letterbox blit (shared pixel-push helper)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 6: First MJPEG frame on the panel — USER GATE 2

**Files:**
- Modify: `src/main.c`

- [ ] **Step 1: Decode and show frame 0** (replace the checkerboard block in main with this; keep the fwmv_open readback)

```c
    if (rc == 0) {
        static uint16_t fb[ST7796_W * ST7796_H];
        decode_frame_fn dec = decoder_for_codec(hdr->codec);
        const uint8_t *fdata; uint32_t fsize;
        if (dec && fwmv_get_frame(blob, hdr, idx, 0, &fdata, &fsize) == 0) {
            int drc = dec(fdata, fsize, fb, hdr->width, hdr->height);
            DIAG("frame0 decode rc=%d size=%u\n", drc, (unsigned)fsize);
            if (drc == 0) {
                st7796_blit_centered(fb, hdr->width, hdr->height, 0x0000, true);
                sleep_ms(100);
                board_backlight_set(255);
                DIAG("frame0 up\n");
            }
        }
    } else {
        // No movie: solid red + backlight so the failure is visible at a glance.
        static uint16_t fb[ST7796_W * ST7796_H];
        for (size_t i = 0; i < (size_t)ST7796_W * ST7796_H; i++) fb[i] = 0x00F8; // red, BE
        st7796_blit_full(fb, true);
        sleep_ms(100);
        board_backlight_set(255);
    }

    while (true) { tight_loop_contents(); }
```

Add `#include "video/decoder.h"` with the other includes. Note both branches define a local static `fb` — to keep ONE 307KB buffer, declare `static uint16_t fb[ST7796_W * ST7796_H];` once at file scope instead and use it in both branches (do it that way).

- [ ] **Step 2: Build + flash**

```powershell
powershell -File tools/build.ps1
powershell -File tools/flash.ps1
```

- [ ] **Step 3: USER GATE 2**

Ask the user: *"Does the screen show the first frame of the clip — a real video image, centered, with black bars top and bottom?"* Also capture RTT (`tools/rtt.ps1 -Seconds 15` + reflash) and confirm `frame0 decode rc=0`.
- YES → continue.
- Garbled colors/position → decode or byte-order bug: check `out_cb` byte swap and MADCTL untouched; debug with superpowers:systematic-debugging before proceeding.

- [ ] **Step 4: Commit**

```powershell
git add src/main.c
git commit -m @'
feat: first MJPEG frame decoded from flash and letterboxed on panel

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 7: Paced looping player — USER GATE 3

**Files:**
- Create: `src/player/player.h`, `src/player/player.c`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Write `src/player/player.h`**

```c
// src/player/player.h — paced, looping FWMV playback (single buffer, blocking blits).
#ifndef PLAYER_H
#define PLAYER_H
#include <stdint.h>
#include "video/fwmv.h"

typedef struct {
    const uint8_t *blob;
    const fwmv_header_t *hdr;
    const fwmv_index_entry_t *index;
} player_t;

// Bind to a memory-mapped FWMV blob (validates it). Returns 0 on success.
int player_init(player_t *p, const uint8_t *blob, uint32_t blob_size);

// Play the clip forever (loops). `fb` is the caller's full-screen framebuffer.
// Turns the backlight on after the first frame is up. Per-second stats via DIAG.
// Returns only on fatal error (no decoder for codec).
void player_run(player_t *p, uint16_t *fb);

#endif
```

- [ ] **Step 2: Write `src/player/player.c`**

```c
// src/player/player.c
#include "player/player.h"
#include "video/decoder.h"
#include "display/st7796.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "pico/stdlib.h"
#include "pico/time.h"

int player_init(player_t *p, const uint8_t *blob, uint32_t blob_size) {
    p->blob = blob;
    return fwmv_open(blob, blob_size, &p->hdr, &p->index);
}

void player_run(player_t *p, uint16_t *fb) {
    const fwmv_header_t *h = p->hdr;
    decode_frame_fn dec = decoder_for_codec(h->codec);
    if (!dec) { DIAG("no decoder for codec %u\n", h->codec); return; }

    const uint64_t frame_us = 1000000ull * h->fps_den / h->fps_num;
    bool backlight_on = false;

    while (true) {                                      // loop the clip forever
        absolute_time_t next = get_absolute_time();
        uint32_t shown = 0, dec_us_acc = 0, blit_us_acc = 0;
        absolute_time_t sec_mark = get_absolute_time();

        for (uint32_t i = 0; i < h->frame_count; i++) {
            const uint8_t *fdata; uint32_t fsize;
            fwmv_get_frame(p->blob, h, p->index, i, &fdata, &fsize);

            absolute_time_t t0 = get_absolute_time();
            int rc = dec(fdata, fsize, fb, h->width, h->height);
            absolute_time_t t1 = get_absolute_time();
            if (rc != 0) { DIAG("decode err %d @frame %u\n", rc, (unsigned)i); continue; }

            st7796_blit_centered(fb, h->width, h->height, 0x0000, true);
            absolute_time_t t2 = get_absolute_time();

            if (!backlight_on) {
                sleep_ms(100);
                board_backlight_set(255);
                backlight_on = true;
                DIAG("playback started: %u frames @ %u/%u fps\n",
                     (unsigned)h->frame_count, h->fps_num, h->fps_den);
            }

            shown++;
            dec_us_acc  += (uint32_t)absolute_time_diff_us(t0, t1);
            blit_us_acc += (uint32_t)absolute_time_diff_us(t1, t2);
            if (absolute_time_diff_us(sec_mark, get_absolute_time()) >= 1000000) {
                DIAG("fps=%u avg_decode=%u us avg_blit=%u us\n",
                     (unsigned)shown,
                     (unsigned)(dec_us_acc / (shown ? shown : 1)),
                     (unsigned)(blit_us_acc / (shown ? shown : 1)));
                shown = 0; dec_us_acc = 0; blit_us_acc = 0;
                sec_mark = get_absolute_time();
            }

            next = delayed_by_us(next, frame_us);       // pace to source fps
            sleep_until(next);
        }
    }
}
```

- [ ] **Step 3: Final `src/main.c`** (replace entire contents)

```c
#include "pico/stdlib.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "display/st7796.h"
#include "video/fwmv.h"
#include "player/player.h"
#include "hardware/regs/addressmap.h"   // XIP_BASE

#define FWMV_FLASH_OFFSET 0x100000u                   // movie at 1MB (tools/flash_movie.ps1)
#define FWMV_MAX_SIZE     (15u * 1024u * 1024u)       // 16MB flash minus 1MB program

// 307200 bytes (480*320*2) — single framebuffer in SRAM; Stage 2 adds PSRAM + DMA.
static uint16_t fb[ST7796_W * ST7796_H];

int main(void) {
    board_init();
    DIAG("FreeWili movie player: boot\n");

    st7796_init();

    const uint8_t *blob = (const uint8_t *)(XIP_BASE + FWMV_FLASH_OFFSET);
    player_t player;
    int rc = player_init(&player, blob, FWMV_MAX_SIZE);
    if (rc == 0) {
        const fwmv_header_t *h = player.hdr;
        DIAG("fwmv_open rc=0 frames=%u %ux%u codec=%u fps=%u/%u\n",
             (unsigned)h->frame_count, h->width, h->height,
             h->codec, h->fps_num, h->fps_den);
        player_run(&player, fb);                       // never returns on success
        DIAG("player_run returned (unsupported codec?)\n");
    } else {
        DIAG("fwmv_open rc=%d (no movie at 0x10100000?)\n", rc);
    }

    // Fatal: solid red + backlight so the failure is visible at a glance.
    for (size_t i = 0; i < (size_t)ST7796_W * ST7796_H; i++) fb[i] = 0x00F8; // red, BE
    st7796_blit_full(fb, true);
    sleep_ms(100);
    board_backlight_set(255);
    while (true) { tight_loop_contents(); }
}
```

- [ ] **Step 4: Add player.c to CMake**

In `add_executable(...)` add `    src/player/player.c` after `src/video/decode_mjpeg.c`.

- [ ] **Step 5: Build, flash, capture stats**

```powershell
powershell -File tools/build.ps1
powershell -File tools/rtt.ps1 -Seconds 25   # separate shell / background
powershell -File tools/flash.ps1
```
Expected RTT: the `fwmv_open` line, `playback started`, then `fps=… avg_decode=… avg_blit=…` once per second. Record the numbers — they go in the wrap-up findings note.

- [ ] **Step 6: USER GATE 3**

Ask the user: *"Is the clip playing on the FreeWili 2 — smooth-ish motion, looping back to the start, letterboxed?"*
- YES → Stage 1 complete.
- Plays but stutters → fine for Stage 1 if fps ≈ the RTT-reported decode budget; note it for Stage 2.
- Frozen/garbled → superpowers:systematic-debugging; bisect against the Task 6 single-frame state.

- [ ] **Step 7: Commit**

```powershell
git add src/player/player.h src/player/player.c CMakeLists.txt src/main.c
git commit -m @'
feat: paced looping MJPEG player with RTT stats (Stage 1 complete)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 8: Wrap-up

**Files:**
- Create: `docs/superpowers/findings/2026-06-11-stage1-playback.md`
- Modify (outside repo): memory files

- [ ] **Step 1: Findings note**

Write `docs/superpowers/findings/2026-06-11-stage1-playback.md` recording: measured fps, avg decode µs, avg blit µs (from Task 7's RTT capture), clip parameters (res/fps/quality/duration/size), whether playback is decode-bound or blit-bound (compare avg_decode vs avg_blit vs the frame budget), and what that implies for Stage 2 (PSRAM double-buffer + DMA overlap + possible clock headroom). Commit it.

- [ ] **Step 2: Update memory**

Update `freewili-movieplayer-status.md` (and its MEMORY.md index line): Stage 1 playback complete (date), measured fps + bottleneck, movie-flash workflow (`convert.ps1` → `flash_movie.ps1` @0x10100000), RTT workflow (`tools/rtt.ps1`), next = Stage 2 (PSRAM/DMA/double-buffer).

- [ ] **Step 3: Final verification + handoff**

Run `python -m pytest tests/ -q` (expect 5 passed) and `git status --short` (clean). Then invoke superpowers:finishing-a-development-branch.
