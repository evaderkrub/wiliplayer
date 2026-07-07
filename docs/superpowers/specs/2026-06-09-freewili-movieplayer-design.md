# FreeWili 2 Movie Player — Design

**Date:** 2026-06-09
**Status:** Approved for planning
**Goal:** Explore what video format/quality/length the FreeWili 2 (RP2350B) can play on its ST7796 LCD, as a self-contained on-device demo.

## 1. Objective & Scope

Build a movie player firmware that decodes and displays video on the FreeWili 2's
480×320 ST7796 LCD, to evaluate feasible video formats on a 200 MHz RP2350B. This
first version is **video only** (no audio), with the container designed to carry
audio later without rework.

The driving question is *"what video format can we support?"* — so the decoder is
**pluggable** and the format is measured (decode time, achieved fps) on-target.

### In scope (v1)
- ST7796 LCD output (480×320), PIO-driven SPI @ 100 MHz.
- MJPEG primary codec via TJpgDec; a cheap RAW565 codec for A/B comparison.
- Movie pre-loaded into the 16 MB QSPI flash; player is an SRAM-only binary.
- PC-side conversion + packing tools (ffmpeg + Python packer).
- On-target diagnostics (per-frame decode time, fps) over the RPi debug-probe UART.

### Out of scope (v1, deferred)
- Audio (I2S NAU88C10) — container reserves an audio section for later.
- DVI/HSTX output.
- USB streaming, on-device file browsing, UI/controls.

## 2. Hardware Constraints (relevant subset)

- **CPU:** RP2350B, 12 MHz main oscillator, overclocked to **200 MHz**.
- **Internal SRAM:** 520 KB (holds code + JPEG decode scratch).
- **PSRAM:** 8 MB APS6404L on QSPI, **chip select GPIO47** (holds framebuffers).
- **Flash:** 16 MB QSPI XIP @ `0x10000000` (holds the movie payload).
- **LCD:** ST7796, 480×320. DC=GPIO8, CS=GPIO9, SCLK=GPIO10, MOSI=GPIO11.
  Backlight=GPIO25. SPI target **100 MHz**.
- **Shared SPI bus gotcha:** The LCD SPI bus is shared with a CC1101 radio
  (CS=GPIO23). Critically, **CC1101 MISO is wired to LCD_DC (GPIO8)**. We must hold
  CC1101 CS (GPIO23) **high/deasserted** at boot so the radio never drives the DC line.
- **Debug:** Internal RaspberryPi debug probe (SWD + UART) for flashing and logs.

## 3. Architecture

### 3.1 Pipeline (Approach A — PSRAM double-buffer)

```
flash XIP (FWMV)  ->  decoder (TJpgDec)  ->  framebuffer B (PSRAM)
        ^                                          |
        |                                    (swap on vsync/pace)
   index/PTS pacing                                v
                          DMA  framebuffer A (PSRAM)  ->  PIO SPI  ->  ST7796
```

Decode frame N+1 into one PSRAM framebuffer while the previous frame DMAs from the
other PSRAM framebuffer to the LCD. Overlapping decode and transfer maximizes fps and
keeps internal SRAM free for code + decode scratch.

**Fallback (Approach B):** if PSRAM+DMA proves troublesome, stream TJpgDec MCU blocks
directly to the LCD via windowed writes (no full framebuffer, fits in internal SRAM).
Documented as a fallback, not the primary path.

### 3.2 Throughput budget

- Full 480×320×16 frame over 100 MHz SPI ≈ **24.6 ms** → ~40 fps transfer ceiling.
- With JPEG decode, realistic target **~12–18 fps**.
- Conversion therefore targets **15 fps** source so the device isn't starved.

## 4. Components

| Module | Responsibility |
|---|---|
| `platform/` | 200 MHz clock from 12 MHz xosc; GPIO init; **hold GPIO23 high** (CC1101 CS) before any LCD activity. |
| `display/st7796_pio.{c,h}` | PIO SPI TX program @100 MHz; ST7796 init sequence; full-frame DMA blit; backlight PWM on GPIO25. |
| `storage/flash_xip.{c,h}` | Runtime XIP init for the 16 MB flash (bootrom won't do it for a RAM binary); memory-map FWMV payload at `0x10000000`. |
| `psram/psram.{c,h}` | APS6404L init on QSPI CS GPIO47; expose two RGB565 framebuffers. |
| `video/fwmv.{c,h}` | Parse FWMV header + index; iterate frames by PTS. |
| `video/decoder.{c,h}` | Pluggable codec interface (`init/decode_frame`). |
| `video/decode_mjpeg.c` | TJpgDec-backed MJPEG → RGB565 decoder. |
| `video/decode_raw.c` | RAW565 passthrough for A/B comparison. |
| `player/player.c` | Main loop: PTS pacing, double-buffer swap, UART fps/decode-time stats. |
| `tools/pack_fwmv.py` | Assemble JPEG frames into an FWMV container. |
| `tools/convert.ps1` | ffmpeg wrapper: 4K AV1 → letterbox 480×270 @ 15 fps → frames → packer. |
| `tools/decode_to_png.*` | Host harness running the exact decode path to validate frames pre-flash. |

## 5. FWMV Container Format

```
Header (64 B, little-endian):
  char     magic[4]      "FWMV"
  u16      version       = 1
  u16      flags         bit0 = audio present
  u16      codec_id      1=MJPEG, 2=RAW565, 3=RLE565
  u16      width
  u16      height
  u16      fps_num
  u16      fps_den
  u32      frame_count
  u32      index_offset  byte offset to index table
  u32      data_offset   byte offset to frame data
  u32      audio_offset  0 if none (forward-compat)
  u8       reserved[...] pad to 64 B

Index table (at index_offset): frame_count × { u32 offset, u32 size }
  offset is relative to data_offset.

Frame data (at data_offset): concatenated codec frames per the index.
```

Player reads the header, walks the index, and decodes/displays each frame paced to its
PTS (`frame_index / fps`).

## 6. Build & Load Mechanics

- **Out-of-source build at `C:\buildfiles`**: configure with
  `cmake -B C:/buildfiles/movieplayer -S .` so all build artifacts land there.
- **SRAM-only player binary**: `pico_set_binary_type(movieplayer no_flash)` →
  program loads entirely into internal SRAM and runs there; emits a RAM-target `.uf2`.
  It does not program or erase flash.
- **Movie payload loaded separately into flash**: `convert.ps1` → `.fwmv` →
  wrapped to flash `.bin`/`.uf2` at XIP base `0x10000000` and written via `picotool`.
  Because the player is no-flash, the movie **persists across player reloads** →
  iterate by reflashing only the small SRAM player.
- **Runtime init responsibility**: since the bootrom won't set up XIP/PSRAM for a RAM
  binary, firmware initializes flash XIP and the PSRAM chip-select (GPIO47) at startup.

## 7. Testing Strategy

On-target TDD is impractical, so verification is layered:

1. **Host unit tests** for `pack_fwmv` and the `fwmv` parser (round-trip a known blob).
2. **Host decode-to-PNG harness** running the exact decode path on PC; compare output
   frames to expectations before flashing.
3. **On-target diagnostics**: an overlay / UART report of per-frame decode time and
   achieved fps via the RPi debug probe, to measure each codec/resolution/fps combo.

## 8. Conversion Target (tunable knobs in `convert.ps1`)

- Source: 3840×2160 AV1, 25 fps, 213 s, AAC stereo (audio dropped in v1).
- Default output: **letterbox 16:9 → 480×270, 15 fps, MJPEG**, quality set so a
  ~30–60 s clip fits within 16 MB flash.
- Knobs: resolution, fps, JPEG quality, clip start/length, codec id.

## 9. Open Risks / Things to Validate Early

- **100 MHz LCD SPI** likely requires PIO (PL022 hardware SPI tops out near clk_peri/2
  with marginal SI); validate the PIO SPI TX timing first.
- **PSRAM + DMA to LCD** path — validate APS6404L init and DMA-from-PSRAM before
  committing; Approach B is the fallback.
- **XIP runtime init for a no-flash binary** — confirm flash is readable via XIP after
  loading the RAM player (may need explicit QMI/XIP setup).
- **Decode throughput** — confirm TJpgDec hits the ~12–18 fps target at 480×270; if
  not, reduce resolution/fps or try RAW565/RLE.
