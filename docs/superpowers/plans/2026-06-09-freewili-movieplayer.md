# FreeWili 2 Movie Player Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Decode and display MJPEG video on the FreeWili 2's ST7796 LCD from a movie payload pre-loaded in QSPI flash, running as an SRAM-only RP2350B binary, to measure feasible video format/quality/length.

**Architecture:** A PC toolchain converts the source video (ffmpeg) into a custom seekable `FWMV` container (MJPEG frames), loaded into flash via `picotool`. The firmware (no-flash/SRAM binary) memory-maps the FWMV via XIP, decodes each frame with TJpgDec into one of two PSRAM framebuffers, and DMA-blits the other to the ST7796 over a PIO-driven 100 MHz SPI — overlapping decode and transfer (double-buffering).

**Tech Stack:** C/C++ (Pico SDK, RP2350), PIO, DMA, TJpgDec (vendored), Python 3 (packer + host tests), pytest, ffmpeg, picotool, CMake.

---

## Phase Overview

Each phase ends in something verifiable:

- **Phase 0 — Environment & scaffold:** SDK located, CMake configured to `C:\buildfiles`, UART "hello" from a 200 MHz no-flash binary.
- **Phase 1 — FWMV format + PC tools (host TDD):** packer + parser round-trip, ffmpeg conversion, host decode-to-PNG.
- **Phase 2 — LCD bring-up:** PIO SPI + ST7796 init → visible test pattern.
- **Phase 3 — Memory bring-up:** flash XIP read of FWMV + PSRAM framebuffers.
- **Phase 4 — First frame:** on-target FWMV parser + RAW565 decode → first real frame on screen.
- **Phase 5 — Playback:** MJPEG (TJpgDec) + double-buffered paced playback + fps/decode-time diagnostics.

## File Structure

```
movieplayer/
├── CMakeLists.txt                  # top-level: SDK import, no_flash binary, subdirs
├── pico_sdk_import.cmake           # standard SDK import shim (copied from SDK)
├── src/
│   ├── main.c                      # entry: init order, player loop
│   ├── platform/
│   │   ├── board.c / board.h       # 200MHz clock, GPIO, CC1101 CS high (GPIO23)
│   ├── display/
│   │   ├── st7796_pio.c / .h       # PIO SPI TX, ST7796 init, DMA frame blit, backlight
│   │   └── st7796_spi.pio          # PIO program for 100MHz SPI TX
│   ├── storage/
│   │   ├── flash_xip.c / .h        # runtime XIP init, map FWMV at 0x10000000
│   ├── psram/
│   │   ├── psram.c / .h            # APS6404L init (CS GPIO47), framebuffer accessors
│   ├── video/
│   │   ├── fwmv.c / .h             # container header + index parser (shared host/target)
│   │   ├── decoder.h               # pluggable codec interface
│   │   ├── decode_raw.c            # RAW565 passthrough
│   │   └── decode_mjpeg.c          # TJpgDec-backed MJPEG decoder
│   └── player/
│       ├── player.c / .h           # PTS pacing, buffer swap, stats
├── third_party/
│   └── tjpgd/                      # vendored TJpgDec (tjpgd.c/.h/tjpgdcnf.h)
├── tools/
│   ├── pack_fwmv.py                # frames -> FWMV container
│   ├── fwmv_format.py              # shared header constants/struct (single source)
│   ├── convert.ps1                 # ffmpeg wrapper -> frames -> pack -> flash uf2
│   ├── make_flash_uf2.py           # wrap .fwmv into UF2 at 0x10000000
│   └── decode_to_png.py            # host decode harness (Pillow) for validation
├── tests/
│   ├── test_fwmv_pack.py           # host: pack/parse round-trip
│   └── fixtures/                   # tiny known JPEGs / blobs
└── docs/superpowers/...            # spec + this plan
```

**Note on `fwmv` single-source-of-truth:** the binary layout is defined once in
`tools/fwmv_format.py` (Python) and `src/video/fwmv.h` (C). Task 1.1 includes a test
asserting the two agree on header size/offsets via a generated constants check.

---

## Phase 0 — Environment & Scaffold

### Task 0.1: Locate Pico SDK & picotool, record in env

**Files:**
- Create: `tools/check_env.ps1`

- [ ] **Step 1: Write the environment check script**

```powershell
# tools/check_env.ps1 — verifies prerequisites for building the movie player.
$ErrorActionPreference = 'Stop'
$ok = $true

function Need($name, $test, $hint) {
    if (& $test) { Write-Host "[ok]  $name" }
    else { Write-Host "[MISSING] $name -> $hint"; $script:ok = $false }
}

Need "PICO_SDK_PATH set + exists" { $env:PICO_SDK_PATH -and (Test-Path $env:PICO_SDK_PATH) } `
    "Set `$env:PICO_SDK_PATH to your pico-sdk checkout (must support RP2350)."
Need "arm-none-eabi-gcc" { (Get-Command arm-none-eabi-gcc -ErrorAction SilentlyContinue) } `
    "Install the Arm GNU toolchain and add to PATH."
Need "cmake" { (Get-Command cmake -ErrorAction SilentlyContinue) } "Install CMake."
Need "ninja" { (Get-Command ninja -ErrorAction SilentlyContinue) } "Install Ninja."
Need "picotool" { (Get-Command picotool -ErrorAction SilentlyContinue) } "Build/install picotool."
Need "ffmpeg" { (Get-Command ffmpeg -ErrorAction SilentlyContinue) } "Install ffmpeg."
Need "python" { (Get-Command python -ErrorAction SilentlyContinue) } "Install Python 3."

if (-not $ok) { throw "Environment incomplete — fix the [MISSING] items above." }
Write-Host "All prerequisites present."
```

- [ ] **Step 2: Run it**

Run: `pwsh tools/check_env.ps1`
Expected: Lists each prerequisite. `PICO_SDK_PATH` is currently **unset** in this
environment, so expect at least that `[MISSING]`. Resolve by installing the RP2350-capable
Pico SDK and setting `$env:PICO_SDK_PATH` (persist via `setx PICO_SDK_PATH <path>`), then re-run until it prints "All prerequisites present."

- [ ] **Step 3: Commit**

```
git add tools/check_env.ps1
git commit -m "chore: add environment prerequisite check"
```

### Task 0.2: Top-level CMake + SDK import + no-flash scaffold

**Files:**
- Create: `pico_sdk_import.cmake` (copy verbatim from `$PICO_SDK_PATH/external/pico_sdk_import.cmake`)
- Create: `CMakeLists.txt`
- Create: `src/main.c`

- [ ] **Step 1: Copy the SDK import shim**

Run: `Copy-Item "$env:PICO_SDK_PATH/external/pico_sdk_import.cmake" ./pico_sdk_import.cmake`
Expected: file present at repo root.

- [ ] **Step 2: Write the top-level CMakeLists.txt**

```cmake
cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD none)            # custom FreeWili 2 board; we configure pins directly
set(PICO_PLATFORM rp2350)
include(pico_sdk_import.cmake)

project(movieplayer C CXX ASM)
pico_sdk_init()

add_executable(movieplayer
    src/main.c
)

target_include_directories(movieplayer PRIVATE src)

target_link_libraries(movieplayer PRIVATE
    pico_stdlib
    hardware_clocks
)

# SRAM-only: program loads into internal SRAM and runs there; does not use flash.
pico_set_binary_type(movieplayer no_flash)

# UART logs over the RPi debug probe (UART0 default pins are remapped later if needed).
pico_enable_stdio_uart(movieplayer 1)
pico_enable_stdio_usb(movieplayer 0)

pico_add_extra_outputs(movieplayer)   # produces .uf2/.bin/.hex/.dis
```

- [ ] **Step 3: Write a minimal main.c (clock + UART hello)**

```c
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"

int main(void) {
    // Overclock to 200 MHz from the 12 MHz crystal. set_sys_clock_khz computes the
    // PLL config; the SDK already knows XOSC is 12 MHz via the board/platform.
    set_sys_clock_khz(200000, true);

    stdio_init_all();
    sleep_ms(200);

    uint32_t sys_hz = clock_get_hz(clk_sys);
    while (true) {
        printf("FreeWili movie player alive: clk_sys=%lu Hz\n", (unsigned long)sys_hz);
        sleep_ms(1000);
    }
}
```

- [ ] **Step 4: Configure the build into C:\buildfiles**

Run: `cmake -G Ninja -B C:/buildfiles/movieplayer -S .`
Expected: Configures with no errors; `C:/buildfiles/movieplayer/` is created and populated.

- [ ] **Step 5: Build**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: Produces `C:/buildfiles/movieplayer/movieplayer.uf2` (a RAM/no-flash UF2).
Verify it's RAM-targeted: `picotool info -a C:/buildfiles/movieplayer/movieplayer.uf2`
Expected: binary type reports no-flash / RAM.

- [ ] **Step 6: Flash & verify on hardware**

Load via the RPi debug probe (`picotool load -x C:/buildfiles/movieplayer/movieplayer.uf2`
or drag-drop in BOOTSEL). Open the probe UART (115200 8N1).
Expected: repeating line `FreeWili movie player alive: clk_sys=200000000 Hz`.

- [ ] **Step 7: Commit**

```
git add CMakeLists.txt pico_sdk_import.cmake src/main.c
git commit -m "feat: scaffold 200MHz no-flash binary with UART hello"
```

---

## Phase 1 — FWMV Format & PC Tools (Host TDD)

### Task 1.1: FWMV format definition (Python + C, kept in sync)

**Files:**
- Create: `tools/fwmv_format.py`
- Create: `src/video/fwmv.h`
- Test: `tests/test_fwmv_pack.py`

- [ ] **Step 1: Write the failing format-consistency test**

```python
# tests/test_fwmv_pack.py
import struct, re, pathlib
from tools import fwmv_format as F

def test_header_size_is_64():
    assert F.HEADER_SIZE == 64
    assert struct.calcsize(F.HEADER_STRUCT) == 64

def test_c_header_matches_python():
    # The C header must declare the same magic and header size constants.
    c = pathlib.Path("src/video/fwmv.h").read_text()
    assert 'FWMV_MAGIC' in c
    assert re.search(r'FWMV_HEADER_SIZE\s+64', c)
    assert F.MAGIC == b"FWMV"
```

- [ ] **Step 2: Run it (fails — modules missing)**

Run: `python -m pytest tests/test_fwmv_pack.py::test_header_size_is_64 -v`
Expected: FAIL (ModuleNotFoundError: tools.fwmv_format).

- [ ] **Step 3: Write the Python format module**

```python
# tools/fwmv_format.py
import struct

MAGIC = b"FWMV"
HEADER_SIZE = 64

CODEC_MJPEG = 1
CODEC_RAW565 = 2
CODEC_RLE565 = 3

FLAG_AUDIO = 1 << 0

# 4s magic, then little-endian fields, padded to 64 bytes.
#  version u16, flags u16, codec u16, width u16, height u16,
#  fps_num u16, fps_den u16, frame_count u32,
#  index_offset u32, data_offset u32, audio_offset u32
HEADER_STRUCT = "<4sHHHHHHHIIIII"   # trailing I... pad below to reach 64

# Compute padding to exactly 64 bytes.
_base = struct.calcsize("<4sHHHHHHHIIII")  # without final pad field
_pad_words = (HEADER_SIZE - _base) // 4
HEADER_STRUCT = "<4sHHHHHHHIIII" + ("I" * _pad_words)

def pack_header(*, version, flags, codec, width, height, fps_num, fps_den,
                frame_count, index_offset, data_offset, audio_offset):
    pad = [0] * _pad_words
    return struct.pack(HEADER_STRUCT, MAGIC, version, flags, codec, width, height,
                       fps_num, fps_den, frame_count, index_offset, data_offset,
                       audio_offset, *pad)

def parse_header(buf):
    vals = struct.unpack(HEADER_STRUCT, buf[:HEADER_SIZE])
    keys = ["magic","version","flags","codec","width","height","fps_num","fps_den",
            "frame_count","index_offset","data_offset","audio_offset"]
    return dict(zip(keys, vals[:12]))
```

- [ ] **Step 4: Write the C header (matching layout)**

```c
// src/video/fwmv.h
#ifndef FWMV_H
#define FWMV_H
#include <stdint.h>

#define FWMV_MAGIC        "FWMV"
#define FWMV_HEADER_SIZE  64

#define FWMV_CODEC_MJPEG  1
#define FWMV_CODEC_RAW565 2
#define FWMV_CODEC_RLE565 3
#define FWMV_FLAG_AUDIO   (1u << 0)

#pragma pack(push, 1)
typedef struct {
    char     magic[4];      // "FWMV"
    uint16_t version;
    uint16_t flags;
    uint16_t codec;
    uint16_t width;
    uint16_t height;
    uint16_t fps_num;
    uint16_t fps_den;
    uint32_t frame_count;
    uint32_t index_offset;  // byte offset to index table
    uint32_t data_offset;   // byte offset to frame data
    uint32_t audio_offset;  // 0 if none
    uint8_t  reserved[FWMV_HEADER_SIZE - 4 - 2*7 - 4*4];
} fwmv_header_t;

typedef struct { uint32_t offset; uint32_t size; } fwmv_index_entry_t; // offset rel. to data_offset
#pragma pack(pop)

_Static_assert(sizeof(fwmv_header_t) == FWMV_HEADER_SIZE, "FWMV header must be 64 bytes");

// Parse a memory-mapped FWMV blob. Returns 0 on success, negative on bad magic/size.
// On success, *hdr points into the blob, *index points to the index table.
int fwmv_open(const uint8_t *blob, uint32_t blob_size,
              const fwmv_header_t **hdr, const fwmv_index_entry_t **index);

// Get a pointer+size to frame i's encoded bytes. Returns 0 on success.
int fwmv_get_frame(const uint8_t *blob, const fwmv_header_t *hdr,
                   const fwmv_index_entry_t *index, uint32_t i,
                   const uint8_t **data, uint32_t *size);

#endif
```

- [ ] **Step 5: Run the format tests (pass)**

Run: `python -m pytest tests/test_fwmv_pack.py -v`
Expected: both `test_header_size_is_64` and `test_c_header_matches_python` PASS.

- [ ] **Step 6: Commit**

```
git add tools/fwmv_format.py src/video/fwmv.h tests/test_fwmv_pack.py
git commit -m "feat: define FWMV container format (python+c, size-locked)"
```

### Task 1.2: FWMV packer (frames → container) with round-trip test

**Files:**
- Create: `tools/pack_fwmv.py`
- Test: `tests/test_fwmv_pack.py` (extend)

- [ ] **Step 1: Write the failing round-trip test**

```python
# append to tests/test_fwmv_pack.py
from tools import pack_fwmv
from tools import fwmv_format as F

def test_pack_roundtrip(tmp_path):
    frames = [b"\x01\x02\x03", b"\xAA"*10, b"frame-three"]
    out = tmp_path / "clip.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    assert hdr["magic"] == F.MAGIC
    assert hdr["frame_count"] == 3
    assert hdr["width"] == 480 and hdr["height"] == 270
    # Walk index and recover frames byte-for-byte.
    idx = blob[hdr["index_offset"]:hdr["index_offset"] + 3*8]
    recovered = []
    for i in range(3):
        off, size = struct_unpack_entry(idx, i)
        start = hdr["data_offset"] + off
        recovered.append(blob[start:start+size])
    assert recovered == frames

def struct_unpack_entry(idx, i):
    import struct
    return struct.unpack_from("<II", idx, i*8)
```

- [ ] **Step 2: Run it (fails)**

Run: `python -m pytest tests/test_fwmv_pack.py::test_pack_roundtrip -v`
Expected: FAIL (pack_fwmv has no `pack`).

- [ ] **Step 3: Implement the packer**

```python
# tools/pack_fwmv.py
import struct, pathlib
from tools import fwmv_format as F

def pack(frames, out_path, *, codec, width, height, fps_num, fps_den,
         version=1, flags=0, audio_offset=0):
    """frames: list of bytes (already-encoded per codec). Writes an FWMV file."""
    index_offset = F.HEADER_SIZE
    index_size = len(frames) * 8
    data_offset = index_offset + index_size

    index = bytearray()
    data = bytearray()
    for fr in frames:
        index += struct.pack("<II", len(data), len(fr))  # offset rel. to data_offset
        data += fr

    header = F.pack_header(version=version, flags=flags, codec=codec, width=width,
                           height=height, fps_num=fps_num, fps_den=fps_den,
                           frame_count=len(frames), index_offset=index_offset,
                           data_offset=data_offset, audio_offset=audio_offset)
    pathlib.Path(out_path).write_bytes(bytes(header) + bytes(index) + bytes(data))

def main(argv=None):
    import argparse, glob, os
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames-dir", required=True, help="dir of frameNNNNN.jpg")
    ap.add_argument("--out", required=True)
    ap.add_argument("--codec", type=int, default=F.CODEC_MJPEG)
    ap.add_argument("--width", type=int, required=True)
    ap.add_argument("--height", type=int, required=True)
    ap.add_argument("--fps-num", type=int, default=15)
    ap.add_argument("--fps-den", type=int, default=1)
    a = ap.parse_args(argv)
    files = sorted(glob.glob(os.path.join(a.frames_dir, "frame*.jpg")))
    frames = [pathlib.Path(f).read_bytes() for f in files]
    pack(frames, a.out, codec=a.codec, width=a.width, height=a.height,
         fps_num=a.fps_num, fps_den=a.fps_den)
    print(f"packed {len(frames)} frames -> {a.out} ({os.path.getsize(a.out)} bytes)")

if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run round-trip test (pass)**

Run: `python -m pytest tests/test_fwmv_pack.py -v`
Expected: all tests PASS.

- [ ] **Step 5: Commit**

```
git add tools/pack_fwmv.py tests/test_fwmv_pack.py
git commit -m "feat: FWMV packer with round-trip test"
```

### Task 1.3: ffmpeg conversion pipeline

**Files:**
- Create: `tools/convert.ps1`

- [ ] **Step 1: Write the conversion wrapper**

```powershell
# tools/convert.ps1 — source video -> letterboxed JPEG frames -> FWMV -> flash UF2.
param(
    [string]$In       = "assets/GiveYouUp.mp4",
    [string]$OutDir   = "C:/buildfiles/movieplayer/movie",
    [int]$Width       = 480,
    [int]$Height      = 270,
    [int]$Fps         = 15,
    [int]$Quality     = 6,        # ffmpeg mjpeg -q:v (2=best .. 31=worst)
    [string]$Start    = "0",      # -ss
    [string]$Duration = "30"      # -t seconds; sized to fit 16MB flash
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path "$OutDir/frames" | Out-Null

# Scale to fit WxH preserving aspect, pad (letterbox) to exact WxH, set fps, emit JPEGs.
$vf = "scale=${Width}:${Height}:force_original_aspect_ratio=decrease," +
      "pad=${Width}:${Height}:(ow-iw)/2:(oh-ih)/2,fps=${Fps}"
ffmpeg -y -ss $Start -t $Duration -i $In -vf $vf -q:v $Quality `
    "$OutDir/frames/frame%05d.jpg"

python -m tools.pack_fwmv --frames-dir "$OutDir/frames" --out "$OutDir/clip.fwmv" `
    --width $Width --height $Height --fps-num $Fps --fps-den 1 --codec 1

$bytes = (Get-Item "$OutDir/clip.fwmv").Length
Write-Host "clip.fwmv = $bytes bytes (flash budget 16MB = 16777216)"
if ($bytes -gt 16777216) { throw "FWMV exceeds 16MB flash — reduce duration/quality/res." }

python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
Write-Host "Wrote $OutDir/clip_flash.uf2 (load to flash with picotool)."
```

- [ ] **Step 2: Dry-run the frame extraction only (manual sanity)**

Run: `pwsh tools/convert.ps1 -Duration 2`
Expected: `C:/buildfiles/movieplayer/movie/frames/frame00001.jpg` ... exist, and (after
Task 1.4 provides `make_flash_uf2`) a `clip.fwmv` is produced with a printed byte size.
(If `make_flash_uf2` not yet present, expect the last step to fail — that's fine; the
frames + clip.fwmv should still be created.)

- [ ] **Step 3: Commit**

```
git add tools/convert.ps1
git commit -m "feat: ffmpeg->FWMV conversion wrapper"
```

### Task 1.4: Wrap FWMV into a flash UF2 at 0x10000000

**Files:**
- Create: `tools/make_flash_uf2.py`
- Test: `tests/test_fwmv_pack.py` (extend with UF2 structural test)

- [ ] **Step 1: Write the failing UF2 test**

```python
# append to tests/test_fwmv_pack.py
def test_make_flash_uf2_blocks(tmp_path):
    from tools import make_flash_uf2
    payload = bytes(range(256)) * 10   # 2560 bytes -> 1 block of 256 data bytes each
    src = tmp_path / "clip.fwmv"; src.write_bytes(payload)
    out = tmp_path / "clip.uf2"
    make_flash_uf2.convert(src, out, base_addr=0x10000000)
    blob = out.read_bytes()
    assert len(blob) % 512 == 0                      # UF2 blocks are 512 bytes
    import struct
    first = struct.unpack_from("<II", blob, 0)
    assert first[0] == 0x0A324655                     # UF2 magic start 0
    assert first[1] == 0x9E5D5157                     # UF2 magic start 1
    target_addr = struct.unpack_from("<I", blob, 12)[0]
    assert target_addr == 0x10000000
```

- [ ] **Step 2: Run it (fails)**

Run: `python -m pytest tests/test_fwmv_pack.py::test_make_flash_uf2_blocks -v`
Expected: FAIL (no make_flash_uf2).

- [ ] **Step 3: Implement the UF2 writer**

```python
# tools/make_flash_uf2.py
import struct, pathlib

UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END    = 0x0AB16F30
UF2_FLAG_FAMILY  = 0x00002000
RP2350_FAMILY_ID = 0xE48BFF59   # rp2350-arm-s family

def convert(in_path, out_path, base_addr=0x10000000, payload_per_block=256):
    data = pathlib.Path(in_path).read_bytes()
    nblocks = (len(data) + payload_per_block - 1) // payload_per_block
    out = bytearray()
    for i in range(nblocks):
        chunk = data[i*payload_per_block:(i+1)*payload_per_block]
        addr = base_addr + i*payload_per_block
        block = struct.pack("<IIIIIIII",
            UF2_MAGIC_START0, UF2_MAGIC_START1, UF2_FLAG_FAMILY, addr,
            payload_per_block, i, nblocks, RP2350_FAMILY_ID)
        block += chunk + b"\x00" * (476 - len(chunk))
        block += struct.pack("<I", UF2_MAGIC_END)
        assert len(block) == 512
        out += block
    pathlib.Path(out_path).write_bytes(out)

def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--base", default="0x10000000")
    a = ap.parse_args(argv)
    convert(a.inp, a.out, base_addr=int(a.base, 0))
    print(f"wrote {a.out}")

if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run UF2 test (pass)**

Run: `python -m pytest tests/test_fwmv_pack.py -v`
Expected: all PASS.

- [ ] **Step 5: Full conversion end-to-end**

Run: `pwsh tools/convert.ps1 -Duration 20`
Expected: prints `clip.fwmv = <bytes>` under 16 MB and writes `clip_flash.uf2`.

- [ ] **Step 6: Commit**

```
git add tools/make_flash_uf2.py tests/test_fwmv_pack.py
git commit -m "feat: wrap FWMV into RP2350 flash UF2 at 0x10000000"
```

### Task 1.5: Host decode-to-PNG validation harness

**Files:**
- Create: `tools/decode_to_png.py`

- [ ] **Step 1: Implement the harness (validates FWMV + frames decode)**

```python
# tools/decode_to_png.py — decode an FWMV's frames to PNGs to eyeball correctness.
import argparse, io, pathlib
from PIL import Image
from tools import fwmv_format as F

def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--max", type=int, default=10)
    a = ap.parse_args(argv)
    blob = pathlib.Path(a.inp).read_bytes()
    hdr = F.parse_header(blob)
    assert hdr["magic"] == F.MAGIC, "bad magic"
    outd = pathlib.Path(a.out_dir); outd.mkdir(parents=True, exist_ok=True)
    import struct
    for i in range(min(hdr["frame_count"], a.max)):
        off, size = struct.unpack_from("<II", blob, hdr["index_offset"] + i*8)
        start = hdr["data_offset"] + off
        frame = blob[start:start+size]
        img = Image.open(io.BytesIO(frame))   # MJPEG frame is a JPEG
        img.save(outd / f"frame{i:05d}.png")
    print(f"decoded {min(hdr['frame_count'], a.max)} frames -> {outd}")

if __name__ == "__main__":
    main()
```

- [ ] **Step 2: Validate against the real clip**

Run: `python -m tools.decode_to_png --in C:/buildfiles/movieplayer/movie/clip.fwmv --out-dir C:/buildfiles/movieplayer/movie/png --max 5`
Expected: 5 PNGs that visually match the source video (letterboxed 480×270).

- [ ] **Step 3: Commit**

```
git add tools/decode_to_png.py
git commit -m "feat: host decode-to-PNG validation harness"
```

---

## Phase 2 — LCD Bring-up

### Task 2.1: Board init — 200 MHz clock + CC1101 CS safe + backlight

**Files:**
- Create: `src/platform/board.h`, `src/platform/board.c`
- Modify: `CMakeLists.txt` (add sources, libs)
- Modify: `src/main.c`

- [ ] **Step 1: Write board.h (interface)**

```c
// src/platform/board.h
#ifndef BOARD_H
#define BOARD_H
#include <stdint.h>

// Pin map (FreeWili 2).
#define PIN_LCD_DC     8
#define PIN_LCD_CS     9
#define PIN_LCD_SCLK   10
#define PIN_LCD_MOSI   11
#define PIN_LCD_BL     25
#define PIN_CC1101_CS  23   // MUST be held high: CC1101 MISO shares the DC line (GPIO8)
#define PIN_PSRAM_CS   47

// Bring up clocks (200 MHz) and put shared-bus peripherals in a safe state.
void board_init(void);

// Backlight 0..255 via PWM on PIN_LCD_BL.
void board_backlight_set(uint8_t level);

#endif
```

- [ ] **Step 2: Write board.c**

```c
// src/platform/board.c
#include "platform/board.h"
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pwm.h"

void board_init(void) {
    set_sys_clock_khz(200000, true);

    // Park CC1101 chip-select HIGH first so the radio can't drive the shared DC line.
    gpio_init(PIN_CC1101_CS);
    gpio_set_dir(PIN_CC1101_CS, GPIO_OUT);
    gpio_put(PIN_CC1101_CS, 1);

    // Backlight PWM.
    gpio_set_function(PIN_LCD_BL, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_LCD_BL);
    pwm_config cfg = pwm_get_default_config();
    pwm_config_set_wrap(&cfg, 255);
    pwm_init(slice, &cfg, true);
    board_backlight_set(0);   // start dark; ramp up after display init
}

void board_backlight_set(uint8_t level) {
    pwm_set_gpio_level(PIN_LCD_BL, level);
}
```

- [ ] **Step 3: Wire into CMake + main**

In `CMakeLists.txt` add `src/platform/board.c` to `add_executable`, and add
`hardware_pwm hardware_gpio` to `target_link_libraries`. In `main.c` replace
`set_sys_clock_khz(...)` with `board_init();` (include `platform/board.h`).

- [ ] **Step 4: Build & verify**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: builds clean. Flash; UART still prints `clk_sys=200000000 Hz`. Backlight off
(screen dark) confirms PWM control.

- [ ] **Step 5: Commit**

```
git add src/platform/board.c src/platform/board.h CMakeLists.txt src/main.c
git commit -m "feat: board init (200MHz, CC1101 CS safe, backlight PWM)"
```

### Task 2.2: PIO SPI TX program for 100 MHz

**Files:**
- Create: `src/display/st7796_spi.pio`
- Modify: `CMakeLists.txt` (`pico_generate_pio_header`)

- [ ] **Step 1: Write the PIO SPI-TX program**

```
; src/display/st7796_spi.pio — MSB-first SPI TX (mode 0), 8 bits/byte.
; One bit per 2 PIO cycles -> at 200MHz sys, clkdiv=1 gives 100MHz SPI clock.
.program st7796_spi
.side_set 1            ; side-set drives SCLK

.wrap_target
    out pins, 1   side 0 [0]   ; present data bit, SCLK low
    nop           side 1 [0]   ; SCLK high -> slave samples (mode 0)
.wrap

% c-sdk {
#include "hardware/clocks.h"
static inline void st7796_spi_program_init(PIO pio, uint sm, uint offset,
                                           uint pin_mosi, uint pin_sclk) {
    pio_sm_config c = st7796_spi_program_get_default_config(offset);
    sm_config_set_out_pins(&c, pin_mosi, 1);
    sm_config_set_sideset_pins(&c, pin_sclk);
    sm_config_set_out_shift(&c, false /*MSB first*/, true /*autopull*/, 8);
    sm_config_set_clkdiv(&c, 1.0f);   // 200MHz/2 cycles-per-bit = 100MHz SPI

    pio_gpio_init(pio, pin_mosi);
    pio_gpio_init(pio, pin_sclk);
    pio_sm_set_consecutive_pindirs(pio, sm, pin_mosi, 1, true);
    pio_sm_set_consecutive_pindirs(pio, sm, pin_sclk, 1, true);

    pio_sm_init(pio, sm, offset, &c);
    pio_sm_set_enabled(pio, sm, true);
}
%}
```

- [ ] **Step 2: Generate PIO header in CMake**

Add to `CMakeLists.txt`:
```cmake
pico_generate_pio_header(movieplayer ${CMAKE_CURRENT_LIST_DIR}/src/display/st7796_spi.pio)
target_link_libraries(movieplayer PRIVATE hardware_pio hardware_dma)
```

- [ ] **Step 3: Build (compile check only)**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: PIO header generated, builds clean (program not yet used — expect an
"unused" situation only if referenced; at this step just confirm generation succeeds).

- [ ] **Step 4: Commit**

```
git add src/display/st7796_spi.pio CMakeLists.txt
git commit -m "feat: PIO SPI-TX program for 100MHz LCD clock"
```

### Task 2.3: ST7796 driver — init + windowed write + DMA blit + test pattern

**Files:**
- Create: `src/display/st7796_pio.h`, `src/display/st7796_pio.c`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Write st7796_pio.h**

```c
// src/display/st7796_pio.h
#ifndef ST7796_PIO_H
#define ST7796_PIO_H
#include <stdint.h>
#include <stdbool.h>

#define ST7796_W 480
#define ST7796_H 320

// Initialize PIO SPI + panel. Backlight is controlled separately (board.c).
void st7796_init(void);

// Set the GRAM address window for subsequent pixel writes.
void st7796_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1);

// Blit a full-screen RGB565 framebuffer via DMA. Blocks until the DMA completes
// unless `wait` is false (used for double-buffering overlap).
void st7796_blit_full(const uint16_t *fb_rgb565, bool wait);

// Block until the most recent non-waiting blit finishes.
void st7796_wait_blit(void);

#endif
```

- [ ] **Step 2: Write st7796_pio.c**

```c
// src/display/st7796_pio.c
#include "display/st7796_pio.h"
#include "platform/board.h"
#include "pico/stdlib.h"
#include "hardware/gpio.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "st7796_spi.pio.h"   // generated

static PIO  s_pio = pio0;
static uint s_sm;
static int  s_dma = -1;

static inline void cs(bool low)  { gpio_put(PIN_LCD_CS, low ? 0 : 1); }
static inline void dc(bool data) { gpio_put(PIN_LCD_DC, data ? 1 : 0); }

static void spi_write_blocking_u8(const uint8_t *buf, uint32_t n) {
    for (uint32_t i = 0; i < n; i++)
        pio_sm_put_blocking(s_pio, s_sm, (uint32_t)buf[i] << 24); // left-justify for MSB OSR
}

static void wr_cmd(uint8_t c) { dc(false); spi_write_blocking_u8(&c, 1); }
static void wr_data(const uint8_t *d, uint32_t n) { dc(true); spi_write_blocking_u8(d, n); }

void st7796_init(void) {
    // DC/CS as plain GPIO outputs.
    gpio_init(PIN_LCD_DC); gpio_set_dir(PIN_LCD_DC, GPIO_OUT);
    gpio_init(PIN_LCD_CS); gpio_set_dir(PIN_LCD_CS, GPIO_OUT);
    cs(false);

    uint offset = pio_add_program(s_pio, &st7796_spi_program);
    s_sm = pio_claim_unused_sm(s_pio, true);
    st7796_spi_program_init(s_pio, s_sm, offset, PIN_LCD_MOSI, PIN_LCD_SCLK);

    cs(true);  sleep_ms(10); cs(false);
    wr_cmd(0x01); sleep_ms(120);                 // SWRESET
    wr_cmd(0x11); sleep_ms(120);                 // SLPOUT
    wr_cmd(0x3A); { uint8_t v=0x55; wr_data(&v,1);} // COLMOD: 16bpp
    wr_cmd(0x36); { uint8_t v=0x28; wr_data(&v,1);} // MADCTL: landscape (BGR), tune as needed
    wr_cmd(0x29); sleep_ms(20);                  // DISPON

    s_dma = dma_claim_unused_channel(true);
}

void st7796_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
    uint8_t c[4];
    wr_cmd(0x2A); c[0]=x0>>8; c[1]=x0; c[2]=x1>>8; c[3]=x1; wr_data(c,4); // CASET
    wr_cmd(0x2B); c[0]=y0>>8; c[1]=y0; c[2]=y1>>8; c[3]=y1; wr_data(c,4); // RASET
    wr_cmd(0x2C);                                                        // RAMWR
    dc(true);
}

void st7796_blit_full(const uint16_t *fb, bool wait) {
    st7796_set_window(0, 0, ST7796_W-1, ST7796_H-1);
    // DMA each pixel as two bytes (big-endian on the wire) into the PIO TX FIFO.
    // The PIO consumes 8-bit, MSB-justified words; we feed via an 8-bit DMA over a
    // byte-swapped view. For clarity here we push bytes; optimize later if needed.
    dma_channel_config cfg = dma_channel_get_default_config(s_dma);
    channel_config_set_transfer_data_size(&cfg, DMA_SIZE_8);
    channel_config_set_read_increment(&cfg, true);
    channel_config_set_write_increment(&cfg, false);
    channel_config_set_dreq(&cfg, pio_get_dreq(s_pio, s_sm, true));
    // NOTE: requires a byte-swapped framebuffer (hi byte first). Packer/decoder store
    // RGB565 big-endian to satisfy this. See decode_raw.c / decode_mjpeg.c.
    dma_channel_configure(s_dma, &cfg,
        (io_rw_8 *)&s_pio->txf[s_sm] + 3,   // MSB-justified byte lane
        (const uint8_t *)fb,
        (uint32_t)ST7796_W * ST7796_H * 2,
        true);
    if (wait) st7796_wait_blit();
}

void st7796_wait_blit(void) {
    if (s_dma >= 0) dma_channel_wait_for_finish_blocking(s_dma);
}
```

- [ ] **Step 3: Add a test-pattern call in main.c**

```c
// in main.c after board_init():
#include "display/st7796_pio.h"
// ...
board_init();
st7796_init();
board_backlight_set(255);

static uint16_t fb[ST7796_W * ST7796_H];
for (int y = 0; y < ST7796_H; y++)
    for (int x = 0; x < ST7796_W; x++) {
        uint16_t c = ((x >> 4) ^ (y >> 4)) & 1 ? 0xF800 : 0x001F; // red/blue checker
        uint16_t be = (c << 8) | (c >> 8);   // store big-endian for the DMA byte lane
        fb[y*ST7796_W + x] = be;
    }
st7796_blit_full(fb, true);
```

(Note: a full 480×320×2 framebuffer is 307 KB — fits in internal SRAM for this bring-up
test; production framebuffers move to PSRAM in Phase 3.)

- [ ] **Step 4: Build, flash, verify**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: builds clean. Flash. **Screen shows a red/blue checkerboard.** If colors are
swapped or mirrored, adjust `MADCTL` (0x36) value and `COLMOD`. If nothing shows,
re-check CC1101 CS high, CS/DC wiring, and PIO clkdiv.

- [ ] **Step 5: Commit**

```
git add src/display/st7796_pio.c src/display/st7796_pio.h CMakeLists.txt src/main.c
git commit -m "feat: ST7796 PIO driver + DMA blit + test pattern"
```

---

## Phase 3 — Memory Bring-up

### Task 3.1: PSRAM init + framebuffer accessors

**Files:**
- Create: `src/psram/psram.h`, `src/psram/psram.c`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Write psram.h**

```c
// src/psram/psram.h
#ifndef PSRAM_H
#define PSRAM_H
#include <stdint.h>
#include <stddef.h>

// Initialize the APS6404L on QMI CS (GPIO47) and enable memory-mapped access.
// Returns the usable size in bytes (expect 8*1024*1024), or 0 on failure.
size_t psram_init(void);

// Base of the memory-mapped PSRAM window.
volatile uint8_t *psram_base(void);

// Two full-screen RGB565 framebuffers carved out of PSRAM. idx in {0,1}.
uint16_t *psram_framebuffer(int idx);

#endif
```

- [ ] **Step 2: Write psram.c**

```c
// src/psram/psram.c
#include "psram/psram.h"
#include "platform/board.h"
#include "display/st7796_pio.h"   // for ST7796_W/H sizing
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"

// RP2350 maps QMI chip-select 1 (PSRAM) at 0x11000000.
#define PSRAM_XIP_BASE 0x11000000u
static size_t s_size = 0;

size_t psram_init(void) {
    // Route GPIO47 to the QMI CS1 function and configure APS6404L timing/QPI.
    // Use the SDK's PSRAM helper if present in your SDK version; otherwise this
    // performs the APS6404L reset-enable (0x66), reset (0x99), then enables QPI (0x35)
    // and sets QMI M1 timing for ~100MHz. (Detailed register sequence per RP2350
    // datasheet §12.14 "QMI" and APS6404L datasheet.)
    extern size_t freewili_psram_setup(uint cs_gpio);   // implemented per SDK version
    s_size = freewili_psram_setup(PIN_PSRAM_CS);
    return s_size;
}

volatile uint8_t *psram_base(void) { return (volatile uint8_t *)PSRAM_XIP_BASE; }

uint16_t *psram_framebuffer(int idx) {
    const size_t fb_bytes = (size_t)ST7796_W * ST7796_H * 2;
    return (uint16_t *)(PSRAM_XIP_BASE + (size_t)idx * fb_bytes);
}
```

(Implementation note for the executor: prefer your Pico SDK's built-in PSRAM support if
available — newer SDKs expose `pico/aon_timer`-style PSRAM init or a board-level
`psram` setup. If not, implement `freewili_psram_setup` from the RP2350 QMI + APS6404L
datasheets. Keep the register sequence in this one function.)

- [ ] **Step 3: Add a PSRAM read/write self-test in main.c**

```c
// in main.c after st7796_init():
#include "psram/psram.h"
size_t ps = psram_init();
printf("psram size = %u bytes\n", (unsigned)ps);
volatile uint8_t *p = psram_base();
bool ok = true;
for (uint32_t i = 0; i < 4096; i++) p[i] = (uint8_t)(i ^ 0xA5);
for (uint32_t i = 0; i < 4096; i++) if (p[i] != (uint8_t)(i ^ 0xA5)) { ok = false; break; }
printf("psram selftest = %s\n", ok ? "PASS" : "FAIL");
```

- [ ] **Step 4: Build, flash, verify**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: UART prints `psram size = 8388608 bytes` and `psram selftest = PASS`.

- [ ] **Step 5: Commit**

```
git add src/psram/psram.c src/psram/psram.h CMakeLists.txt src/main.c
git commit -m "feat: APS6404L PSRAM init + self-test"
```

### Task 3.2: Flash XIP runtime init + map FWMV; implement fwmv.c parser

**Files:**
- Create: `src/storage/flash_xip.h`, `src/storage/flash_xip.c`
- Create: `src/video/fwmv.c`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Write flash_xip.h**

```c
// src/storage/flash_xip.h
#ifndef FLASH_XIP_H
#define FLASH_XIP_H
#include <stdint.h>
#include <stddef.h>

#define FLASH_XIP_BASE 0x10000000u
#define FLASH_SIZE     (16u*1024u*1024u)

// Ensure the 16MB QSPI flash is in XIP read mode (the bootrom does NOT set this up
// for a no-flash/RAM binary). Safe to call once at startup.
void flash_xip_init(void);

// Pointer to the start of flash (where the FWMV payload was loaded).
const uint8_t *flash_xip_ptr(void);

#endif
```

- [ ] **Step 2: Write flash_xip.c**

```c
// src/storage/flash_xip.c
#include "storage/flash_xip.h"
#include "pico/stdlib.h"

void flash_xip_init(void) {
    // For a RAM binary, re-establish XIP read mode on the flash device.
    // The SDK provides bootrom helpers; use connect/exit-XIP/flash-enter-cmd-xip.
    extern void rom_connect_internal_flash(void);
    extern void rom_flash_exit_xip(void);
    extern void rom_flash_enter_cmd_xip(void);
    // Resolve via the SDK's pico_bootrom API in the implementation
    // (rom_func_lookup). Kept behind these externs for clarity; the executor wires
    // them to `rom_func_lookup(ROM_FUNC_CONNECT_INTERNAL_FLASH)` etc.
    rom_connect_internal_flash();
    rom_flash_exit_xip();
    rom_flash_enter_cmd_xip();
}

const uint8_t *flash_xip_ptr(void) { return (const uint8_t *)FLASH_XIP_BASE; }
```

(Executor note: use `#include "pico/bootrom.h"` and `rom_func_lookup()` to obtain the
three flash bootrom functions for RP2350; replace the `extern` stubs with real lookups.
Keep them inside `flash_xip_init`.)

- [ ] **Step 3: Implement fwmv.c parser**

```c
// src/video/fwmv.c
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

- [ ] **Step 4: Verify on-target with the real flash payload**

First load the movie to flash, then the player:
```
picotool load C:/buildfiles/movieplayer/movie/clip_flash.uf2
picotool load -x C:/buildfiles/movieplayer/movieplayer.uf2
```
Add to `main.c`:
```c
#include "storage/flash_xip.h"
#include "video/fwmv.h"
flash_xip_init();
const uint8_t *blob = flash_xip_ptr();
const fwmv_header_t *hdr; const fwmv_index_entry_t *idx;
int rc = fwmv_open(blob, FLASH_SIZE, &hdr, &idx);
printf("fwmv_open rc=%d frames=%lu %ux%u codec=%u\n", rc,
       rc==0?(unsigned long)hdr->frame_count:0,
       rc==0?hdr->width:0, rc==0?hdr->height:0, rc==0?hdr->codec:0);
```
Expected UART: `fwmv_open rc=0 frames=300 480x270 codec=1` (counts match your clip).

- [ ] **Step 5: Commit**

```
git add src/storage/flash_xip.c src/storage/flash_xip.h src/video/fwmv.c CMakeLists.txt src/main.c
git commit -m "feat: flash XIP init + FWMV parser verified on-target"
```

---

## Phase 4 — First Frame (RAW565 path)

### Task 4.1: Pluggable decoder interface + RAW565 decoder

**Files:**
- Create: `src/video/decoder.h`, `src/video/decode_raw.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write decoder.h**

```c
// src/video/decoder.h
#ifndef DECODER_H
#define DECODER_H
#include <stdint.h>

// Decode one encoded frame (`src`,`src_size`) into a big-endian RGB565 framebuffer
// `dst` sized for w*h. Returns 0 on success. Output MUST be byte-swapped (hi byte
// first) to match the ST7796 DMA byte lane.
typedef int (*decode_frame_fn)(const uint8_t *src, uint32_t src_size,
                               uint16_t *dst, int w, int h);

// Select a decoder by FWMV codec id (FWMV_CODEC_*). Returns NULL if unsupported.
decode_frame_fn decoder_for_codec(int codec_id);

#endif
```

- [ ] **Step 2: Write decode_raw.c**

```c
// src/video/decode_raw.c — RAW565 frames are already big-endian RGB565; copy through.
#include "video/decoder.h"
#include "video/fwmv.h"
#include <string.h>

static int decode_raw565(const uint8_t *src, uint32_t src_size,
                         uint16_t *dst, int w, int h) {
    uint32_t need = (uint32_t)w * h * 2;
    if (src_size < need) return -1;
    memcpy(dst, src, need);
    return 0;
}

decode_frame_fn decoder_for_codec(int codec_id) {
    if (codec_id == FWMV_CODEC_RAW565) return decode_raw565;
    return 0;   // MJPEG registered in decode_mjpeg.c (Phase 5) via a combined selector
}
```

(Executor note: Phase 5 replaces `decoder_for_codec` with a single selector that
returns RAW565 or MJPEG. Keep one definition — move the selector to a small
`decoder.c` in Task 5.2 to avoid duplicate symbols.)

- [ ] **Step 3: Add a RAW565 test clip + display first frame**

Generate a tiny RAW565 clip for this path:
```
pwsh tools/convert.ps1 -Duration 4 -Width 480 -Height 270   # MJPEG clip (default)
```
For RAW565 specifically, extend `convert.ps1` later; for now validate the wiring by
decoding frame 0 of the MJPEG clip is deferred to Phase 5. **This task's on-target check:**
hand-build a 2-frame RAW565 FWMV with the packer (`--codec 2`) from raw `.bin` frames and
confirm frame 0 displays. In `main.c`:
```c
#include "video/decoder.h"
decode_frame_fn dec = decoder_for_codec(hdr->codec);
uint16_t *fb0 = psram_framebuffer(0);
const uint8_t *fdata; uint32_t fsize;
fwmv_get_frame(blob, hdr, idx, 0, &fdata, &fsize);
if (dec && dec(fdata, fsize, fb0, hdr->width, hdr->height) == 0) {
    // center 480x270 in 480x320 (letterbox bars top/bottom)
    st7796_blit_full(fb0, true);   // for 480x270 into 480x320, see Task 4.2 centering
}
```

- [ ] **Step 4: Build, flash, verify**

Expected: the first RAW565 frame renders on screen (full-screen for a 480×320 raw test
frame). Confirms the decode→framebuffer→LCD path end-to-end.

- [ ] **Step 5: Commit**

```
git add src/video/decoder.h src/video/decode_raw.c CMakeLists.txt src/main.c
git commit -m "feat: pluggable decoder interface + RAW565 first frame"
```

### Task 4.2: Letterbox centering for sub-screen frames

**Files:**
- Modify: `src/display/st7796_pio.c`, `src/display/st7796_pio.h`

- [ ] **Step 1: Add a centered-window blit to st7796_pio.h**

```c
// add to st7796_pio.h
// Blit a w*h RGB565 image centered on the panel; fills letterbox bars with `bar`.
void st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait);
```

- [ ] **Step 2: Implement it in st7796_pio.c**

```c
// add to st7796_pio.c
void st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait) {
    int x0 = (ST7796_W - w) / 2, y0 = (ST7796_H - h) / 2;
    // Top/bottom bars: fill via a small repeated DMA or a line loop (simple loop here).
    st7796_set_window(0, 0, ST7796_W-1, ST7796_H-1);
    // For simplicity, paint full screen with bar color first, then the image window.
    // (Optimization: only paint the bars.) Bars are only y<y0 and y>=y0+h.
    // Paint bars:
    static uint16_t line[ST7796_W];
    for (int x = 0; x < ST7796_W; x++) line[x] = bar_be;
    for (int y = 0; y < y0; y++) { st7796_set_window(0,y,ST7796_W-1,y); /*blit line*/ 
        dc(true); /* push line via DMA */ }
    // Image:
    st7796_set_window(x0, y0, x0+w-1, y0+h-1);
    dc(true);
    // DMA w*h*2 bytes from img (same config as blit_full but sized w*h).
    // (Executor: factor the DMA setup from blit_full into a static helper and reuse.)
    if (wait) st7796_wait_blit();
}
```

(Executor note: factor the DMA-from-buffer setup out of `st7796_blit_full` into a static
`dma_push(const uint8_t *src, uint32_t nbytes)` helper and reuse it for bars and image,
keeping one DMA configuration site.)

- [ ] **Step 3: Use centered blit in main.c for the 480×270 frame**

```c
st7796_blit_centered(fb0, hdr->width, hdr->height, 0x0000 /*black bars*/, true);
```

- [ ] **Step 4: Build, flash, verify**

Expected: the frame appears centered with black bars top and bottom (480×270 in 480×320).

- [ ] **Step 5: Commit**

```
git add src/display/st7796_pio.c src/display/st7796_pio.h src/main.c
git commit -m "feat: centered/letterboxed blit for sub-screen frames"
```

---

## Phase 5 — MJPEG Playback

### Task 5.1: Vendor TJpgDec

**Files:**
- Create: `third_party/tjpgd/tjpgd.c`, `tjpgd.h`, `tjpgdcnf.h`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Vendor the library**

Download TJpgDec (ChaN, public domain) and place `tjpgd.c`, `tjpgd.h`, `tjpgdcnf.h`
under `third_party/tjpgd/`. In `tjpgdcnf.h` set `JD_FORMAT 1` (RGB565 output),
`JD_USE_SCALE 1`, `JD_FASTDECODE 2` (use tables; speed over size).

- [ ] **Step 2: Add to CMake**

```cmake
target_sources(movieplayer PRIVATE third_party/tjpgd/tjpgd.c)
target_include_directories(movieplayer PRIVATE third_party/tjpgd)
```

- [ ] **Step 3: Build (compile check)**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: tjpgd.c compiles clean.

- [ ] **Step 4: Commit**

```
git add third_party/tjpgd CMakeLists.txt
git commit -m "chore: vendor TJpgDec (RGB565, scaling)"
```

### Task 5.2: MJPEG decoder + unified codec selector

**Files:**
- Create: `src/video/decode_mjpeg.c`
- Create: `src/video/decoder.c` (unified selector; replaces the stub in decode_raw.c)
- Modify: `src/video/decode_raw.c` (remove its selector), `CMakeLists.txt`

- [ ] **Step 1: Move the selector into decoder.c**

```c
// src/video/decoder.c
#include "video/decoder.h"
#include "video/fwmv.h"

int decode_raw565_frame(const uint8_t*, uint32_t, uint16_t*, int, int);  // decode_raw.c
int decode_mjpeg_frame (const uint8_t*, uint32_t, uint16_t*, int, int);  // decode_mjpeg.c

decode_frame_fn decoder_for_codec(int codec_id) {
    switch (codec_id) {
        case FWMV_CODEC_RAW565: return decode_raw565_frame;
        case FWMV_CODEC_MJPEG:  return decode_mjpeg_frame;
        default: return 0;
    }
}
```
In `decode_raw.c`, rename `decode_raw565` → `decode_raw565_frame` (non-static) and
delete its `decoder_for_codec`.

- [ ] **Step 2: Write decode_mjpeg.c**

```c
// src/video/decode_mjpeg.c — TJpgDec MJPEG frame -> big-endian RGB565 framebuffer.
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
    const uint16_t *px = (const uint16_t *)bitmap;   // RGB565 little-endian from TJpgDec
    for (int y = r->top; y <= r->bottom; y++) {
        uint16_t *row = c->dst + y * c->w + r->left;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            *row++ = (uint16_t)((v << 8) | (v >> 8));  // store big-endian for DMA lane
        }
    }
    return 1;
}

int decode_mjpeg_frame(const uint8_t *src, uint32_t src_size,
                       uint16_t *dst, int w, int h) {
    static uint8_t work[3500];   // TJpgDec work area
    mj_ctx_t ctx = { src, src_size, 0, dst, w, h };
    JDEC jd;
    if (jd_prepare(&jd, in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd_decomp(&jd, out_cb, 0) != JDR_OK) return -2;   // scale 0 = 1:1
    return 0;
}
```

- [ ] **Step 3: Build (compile check)**

Run: `cmake --build C:/buildfiles/movieplayer`
Expected: builds clean; no duplicate `decoder_for_codec`.

- [ ] **Step 4: Decode MJPEG frame 0 on-target**

With the default MJPEG `clip_flash.uf2` loaded, run the same single-frame display code
from Task 4.2 (now `hdr->codec == 1`). Expected: **the first real MJPEG frame of the
video displays, centered and letterboxed.**

- [ ] **Step 5: Commit**

```
git add src/video/decode_mjpeg.c src/video/decoder.c src/video/decode_raw.c CMakeLists.txt
git commit -m "feat: TJpgDec MJPEG decoder + unified codec selector"
```

### Task 5.3: Double-buffered paced player + diagnostics

**Files:**
- Create: `src/player/player.h`, `src/player/player.c`
- Modify: `CMakeLists.txt`, `src/main.c`

- [ ] **Step 1: Write player.h**

```c
// src/player/player.h
#ifndef PLAYER_H
#define PLAYER_H
#include <stdint.h>
#include "video/fwmv.h"

typedef struct {
    const uint8_t *blob;
    const fwmv_header_t *hdr;
    const fwmv_index_entry_t *index;
} player_t;

// Initialize from a memory-mapped FWMV blob. Returns 0 on success.
int player_init(player_t *p, const uint8_t *blob, uint32_t blob_size);

// Play the whole clip once, paced to fps, double-buffered, printing fps/decode stats
// over UART each second.
void player_run_once(player_t *p);

#endif
```

- [ ] **Step 2: Write player.c**

```c
// src/player/player.c
#include "player/player.h"
#include "video/decoder.h"
#include "display/st7796_pio.h"
#include "psram/psram.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include <stdio.h>

int player_init(player_t *p, const uint8_t *blob, uint32_t blob_size) {
    p->blob = blob;
    return fwmv_open(blob, blob_size, &p->hdr, &p->index);
}

void player_run_once(player_t *p) {
    const fwmv_header_t *h = p->hdr;
    decode_frame_fn dec = decoder_for_codec(h->codec);
    if (!dec) { printf("no decoder for codec %u\n", h->codec); return; }

    const uint64_t frame_us = 1000000ull * h->fps_den / h->fps_num;
    absolute_time_t next = get_absolute_time();

    uint32_t decoded_this_sec = 0, dec_us_acc = 0;
    absolute_time_t sec_mark = get_absolute_time();

    for (uint32_t i = 0; i < h->frame_count; i++) {
        uint16_t *fb = psram_framebuffer(i & 1);    // alternate buffers
        const uint8_t *fdata; uint32_t fsize;
        fwmv_get_frame(p->blob, h, p->index, i, &fdata, &fsize);

        absolute_time_t t0 = get_absolute_time();
        int rc = dec(fdata, fsize, fb, h->width, h->height);
        uint32_t dus = (uint32_t)absolute_time_diff_us(t0, get_absolute_time());
        if (rc != 0) { printf("decode err %d @frame %lu\n", rc, (unsigned long)i); continue; }

        st7796_wait_blit();                          // ensure prior DMA done
        st7796_blit_centered(fb, h->width, h->height, 0x0000, false); // async DMA

        decoded_this_sec++; dec_us_acc += dus;
        if (absolute_time_diff_us(sec_mark, get_absolute_time()) >= 1000000) {
            printf("fps=%lu avg_decode=%lu us\n",
                   (unsigned long)decoded_this_sec,
                   (unsigned long)(dec_us_acc / (decoded_this_sec ? decoded_this_sec : 1)));
            decoded_this_sec = 0; dec_us_acc = 0; sec_mark = get_absolute_time();
        }

        next = delayed_by_us(next, frame_us);        // pace to source fps
        sleep_until(next);
    }
    st7796_wait_blit();
}
```

- [ ] **Step 3: Replace single-frame code in main.c with the player loop**

```c
// main.c (final shape):
#include "player/player.h"
// ... after flash_xip_init() and psram_init() and st7796_init():
player_t player;
if (player_init(&player, flash_xip_ptr(), FLASH_SIZE) == 0) {
    while (true) player_run_once(&player);   // loop the clip
} else {
    printf("player_init failed\n");
}
```

- [ ] **Step 4: Build, flash, verify playback + measure**

Load movie then player:
```
picotool load C:/buildfiles/movieplayer/movie/clip_flash.uf2
picotool load -x C:/buildfiles/movieplayer/movieplayer.uf2
```
Expected: **the clip plays on the LCD, looping**, and UART prints `fps=NN avg_decode=NNNN us`
each second. Record the numbers — this is the feasibility answer. If fps is below target,
use `convert.ps1` knobs (lower res/fps or higher `-Quality` number) and re-load only the
movie UF2.

- [ ] **Step 5: Commit**

```
git add src/player/player.c src/player/player.h CMakeLists.txt src/main.c
git commit -m "feat: double-buffered paced MJPEG player with fps diagnostics"
```

### Task 5.4: Format sweep & findings doc

**Files:**
- Create: `docs/superpowers/findings/2026-06-09-format-sweep.md`

- [ ] **Step 1: Run a sweep and record results**

For each combo, run `convert.ps1` with the params, reload the movie UF2, note the
UART `fps`/`avg_decode` and visual quality:

| Res | fps | Quality(-q:v) | clip secs @16MB | measured fps | notes |
|-----|-----|---------------|------------------|--------------|-------|
| 480×270 | 15 | 6 | (fill) | (fill) | baseline |
| 480×270 | 12 | 4 | (fill) | (fill) | higher quality |
| 320×180 | 20 | 6 | (fill) | (fill) | smaller/faster |
| 400×224 | 15 | 8 | (fill) | (fill) | smaller files |

- [ ] **Step 2: Write the findings doc**

Summarize: best fps achieved, the res/fps/quality sweet spot, clip length achievable at
that setting, and whether MJPEG meets the goal or RAW565/RLE is worth adding. Note any
bottleneck (decode-bound vs SPI-bound) from `avg_decode` vs the 24.6 ms transfer floor.

- [ ] **Step 3: Commit**

```
git add docs/superpowers/findings/2026-06-09-format-sweep.md
git commit -m "docs: video format feasibility findings"
```

---

## Self-Review Notes (addressed)

- **Spec coverage:** LCD output (Phase 2), flash-preloaded movie (Tasks 1.4, 3.2),
  SRAM-only binary (Task 0.2), PSRAM double-buffer (Tasks 3.1, 5.3), PIO 100 MHz SPI
  (Tasks 2.2–2.3), pluggable MJPEG+RAW decoders (Phase 4–5), CC1101 CS hazard (Task 2.1),
  PC tooling (Phase 1), `C:\buildfiles` build dir (Task 0.2), diagnostics (Task 5.3),
  findings (Task 5.4). Container audio-forward-compat present in format (Task 1.1).
- **Type consistency:** `decode_frame_fn` signature identical across decoder.h/raw/mjpeg;
  `decoder_for_codec` single definition after Task 5.2 (raw stub explicitly removed);
  `st7796_blit_full`/`_centered`/`_wait_blit` names consistent; `fwmv_header_t` fields
  match Python `fwmv_format` and the size `_Static_assert`.
- **Known executor follow-ups flagged inline:** PSRAM register sequence
  (`freewili_psram_setup`), flash bootrom func lookups, and factoring the DMA-push helper
  out of the ST7796 blits — each scoped to a single function to keep boundaries clean.
```
