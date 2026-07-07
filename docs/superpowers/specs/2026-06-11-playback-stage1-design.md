# Movie Playback Stage 1 — Design

**Date:** 2026-06-11
**Status:** Approved
**Scope:** A movie plays looped on the FreeWili 2 from flash — single SRAM framebuffer,
blocking blits. **Out of scope (Stage 2):** PSRAM, DMA blits, double buffering, audio.

## Goal

The MJPEG `clip.fwmv` produced by `tools/convert.ps1` plays continuously on the
FreeWili 2 panel: paced to the clip's fps, letterboxed 480×270 centered on 480×320,
read memory-mapped from flash. Expected throughput ~10–18 fps (decode-bound, blocking
SPI at ~100 MHz) — sufficient to prove the full pipeline before Stage 2 optimizes.

## Why this replaces the old plan's Phases 3–5

The 2026-06-09 plan assumed: a PIO display driver (`st7796_pio.c`), a no_flash SRAM
binary requiring manual XIP re-init, picotool/BOOTSEL loading, and UART diagnostics.
Reality after display bring-up: hardware-SPI driver (`st7796.c`), flash-resident binary
(XIP already active), openocd/SWD delivery, and no usable UART or USB device mode
(the FW2's USB is a host-mode hub). This spec re-baselines; the old plan's task content
is reused where still valid.

## Flash layout

| Region | Address | Contents |
|---|---|---|
| Program | `0x10000000` | movieplayer firmware (flash binary, currently ~tens of KB; 1 MB reserved) |
| Movie | `0x10100000` (`FWMV_FLASH_OFFSET` = 1 MB) | raw FWMV blob, openocd-programmed |
| Free | above movie | clip can grow to 15 MB |

- New `tools/flash_movie.ps1`: openocd `program {clip.fwmv} 0x10100000 verify` over the
  CMSIS-DAP probe (mirrors `tools/flash.ps1`). No UF2 wrapping needed for the SWD path;
  `tools/make_flash_uf2.py` is retained (future BOOTSEL use) but updated to take the
  base address as a parameter (default now `0x10100000`).
- Firmware reads the blob at `XIP_BASE + 0x100000` via plain pointer — no XIP init code.
- `fwmv_open` is given a max size of 15 MB and validates magic/bounds before use.

## Diagnostics: RTT

- Vendor SEGGER RTT (`third_party/segger_rtt/`: `SEGGER_RTT.c`, `SEGGER_RTT.h`,
  `SEGGER_RTT_Conf.h`, plus `SEGGER_RTT_printf.c`).
- `src/platform/diag.h` defines `DIAG(...)` → `SEGGER_RTT_printf(0, ...)`. All on-target
  status (header readback, per-second player stats, errors) goes through `DIAG`.
- New `tools/rtt.ps1`: starts openocd attached (no flash), runs `rtt setup`/`rtt start`,
  serves channel 0 on TCP 9090, and bridges it to the console so output is visible live.
- `printf`/USB-CDC stdio is removed from the firmware (`pico_enable_stdio_usb 0`) — the
  FW2's USB is host-mode; CDC can never enumerate there.

## Firmware units (new or changed)

| Unit | Responsibility | Source of truth |
|---|---|---|
| `src/video/fwmv.c` | Validate header, expose index + per-frame data pointers over the mapped blob | old plan Task 3.2 code, minus `flash_xip.*` |
| `third_party/tjpgd/` | TJpgDec (ChaN, public domain), `JD_FORMAT 1` (RGB565), `JD_USE_SCALE 1`, `JD_FASTDECODE 2` | old plan Task 5.1 |
| `src/video/decoder.h`, `decoder.c` | `decode_frame_fn decoder_for_codec(int)` selector | old plan Tasks 4.1/5.2 |
| `src/video/decode_raw.c` | RAW565 passthrough (frames are already big-endian) | old plan Task 4.1 |
| `src/video/decode_mjpeg.c` | TJpgDec wrapper; out-callback byte-swaps to big-endian RGB565 | old plan Task 5.2 |
| `src/display/st7796.c/.h` | add `st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait)`: paints letterbox bars (only on first call or when geometry changes), then window-blits w×h | old Task 4.2, reworked for blocking hardware SPI |
| `src/player/player.h/.c` | `player_init` (open blob), `player_run(p)`: loop frames forever; per-frame: decode → centered blit → pace via `sleep_until(next_frame_time)`; per-second `DIAG` stats (fps achieved, decode ms, blit ms) | old Task 5.3, single-buffer variant |
| `src/main.c` | board_init → st7796_init → first frame → backlight → `player_run` | — |

The single framebuffer is the existing `static uint16_t fb[480*320]` (307,200 bytes in
SRAM). Decoder writes into it; blit reads from it; strictly sequential, so no tearing
beyond normal single-buffer artifacts.

## Data flow

```
clip.fwmv @0x10100000 (XIP, memory-mapped)
  └─ fwmv_open → header(480x270 @ fps, MJPEG) + index[]
       └─ per frame i: fwmv_get_frame → (jpeg ptr, size)
            └─ decode_mjpeg_frame → fb (big-endian RGB565, 480x270)
                 └─ st7796_blit_centered(fb, 480, 270, black, true)
                      └─ sleep_until(t0 + i/fps)
```

## Error handling

- `fwmv_open` failure (no/garbage blob): `DIAG` the return code, paint the screen solid
  red, halt. Distinguishes "no movie flashed" from a dead display at a glance.
- Per-frame decode failure: `DIAG` frame number + code, skip the frame, continue.
- Clip end: loop to frame 0, reset pacing clock.

## Testing & verification gates

- Host: existing pytest suite must stay green; `make_flash_uf2.py` base-address change
  gets a test update.
- Asset: `tools/convert.ps1` regenerates `clip.fwmv` (4 s, 480×270, MJPEG) — host-side
  `tools/decode_to_png.py` sanity-checks it before flashing.
- **Gate 1 (plumbing):** RTT shows `fwmv_open rc=0` with correct frame count/dimensions.
- **Gate 2 (first frame):** first MJPEG frame renders letterboxed on the panel.
- **Gate 3 (playback):** clip plays looped; RTT reports steady fps; user confirms motion
  looks right.

## Implementation process

Plan via writing-plans; execution via subagent-driven development (standing preference).
Hardware gates pause for user confirmation as in the display bring-up.
