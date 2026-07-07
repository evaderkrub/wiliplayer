# AGENTS.md — working on wiliplayer

Firmware for the FreeWili 2 handheld's RP2350B display processor: a movie
player streaming `.fwmv` files from a USB thumb drive to the LCD and/or
DVI/HDMI (see [README.md](README.md) for the human-facing overview). The
`.fwmv` format is produced by
[wiliplayerconvert](https://github.com/evaderkrub/wiliplayerconvert):
480×270 MJPEG @ 15 fps interleaved with IMA-ADPCM 16 kHz mono audio,
audio ~1 s ahead of video.

## Repo map

- `src/main.c` — boot, mode latch, core-1 launch. Two boot paths: normal
  (LCD + codec + mic) and HDMI-audio (no LCD/codec/mic; TERC4 islands).
- `src/player/` — play loop, home screen, OSD, IR command handling, seek
  tiers, output-mode cycle, config persistence (`config_store`).
- `src/display/` — ST7796 LCD, HSTX DVI/HDMI scanout (`hstx_dvi`), TERC4
  audio islands, software OSD rasterizer (`dvi_osd`, host-testable).
- `src/audio/` — codec engine, ADPCM decode, karaoke mix, PDM mic, HDMI
  audio chain (`audio_hdmi`: staging ring → decode → ×3 FIR upsampler).
- `src/stream/` — 4 MB PSRAM stream ring; `source_usb` (core 1) or
  `source_flash` (debug rig, `-SourceFlash`).
- `src/input/` — NEC IR capture (PIO) + Roku code map (`ir_roku.h`).
- `src/platform/` — board init (clocks, **flash QMI retime**), PSRAM, I/O
  expander, charger.
- `third_party/` — vendored deps, each with its own license.
- `tests/` — host tests: pure-logic C compiled with plain gcc via small
  `tests/host/*_harness.c` mains, driven by pytest.
- `docs/superpowers/` — the full design history: specs, implementation
  plans, and per-stage findings. Read the findings before re-deriving any
  hardware behavior; most "weird" code has a documented root cause there.

## Commands

- Build: `powershell -File tools/build.ps1` (add `-Clean` after CMake
  changes; `-SourceFlash` selects the flash-blob debug source). Output:
  `C:/buildfiles/movieplayer/movieplayer.uf2`. Never invoke cmake directly
  on Windows — the script wires up the extension-installed toolchain.
- Host tests: `python -m pytest tests -q` (no hardware needed; skips if no
  gcc on PATH).
- Flash: `powershell -File tools/flash.ps1` (OpenOCD over the on-board
  CMSIS-DAP probe). **Any direct openocd invocation needs
  `-c "cmsis-dap usb interface 0"`.**
- Logs: `powershell -File tools/rtt.ps1` — SEGGER RTT is the ONLY
  diagnostic channel (no UART; USB is host-mode). `DIAG()` printf goes
  there.

## Invariants — do not violate

- **Core/IRQ ownership:** core 1 runs the USB source loop; in HDMI mode it
  also owns the per-frame HSTX refresh IRQ (DMA_IRQ_0). In normal mode the
  codec engine owns DMA_IRQ_0 on core 0. Never let both claim it.
- **`hdmi_audio_mode()` is boot-latched** from the config flash sector
  (last 4 KB, CRC'd blob) and constant for program life. The two boot
  paths have no teardown; switching modes = persist + watchdog reboot
  (`config_save_and_reboot`, never returns).
- **HSTX region height is mode-dependent:** 272 rows plain DVI, 264 in
  HDMI mode. Always use `hstx_dvi_region_h()`; writing past it corrupts
  scanout command words and kills the TV signal.
- **Flash XIP timing:** the 252 MHz overclock requires
  `board_flash_qmi_retime()` after boot AND after any `flash_range_*`
  call. NEVER set `PICO_EMBED_XIP_SETUP=1` (boot-loops this board).
- **PSRAM layout:** 4 MB stream ring at `PSRAM_BASE`, 64 KB ADPCM staging
  ring directly above it. Ring capacities must stay powers of two.
- **Host-test purity:** files compiled by test harnesses must keep all SDK
  includes inside `#ifdef PICO_BUILD`.
- **Seeks are expensive** (~2 s USB rebuffer): coalesce them
  (tap-accumulate / idle-commit, see `seek_tier.h`) — never seek per tap.

## Hardware/bench notes

- IR: Roku extended-NEC, address `0xEAC7`; one press = a ~107 ms burst of
  frames with a per-frame toggle bit — repeats are detected by TIMING, not
  toggle (see `ir_roku.h`).
- The board can be driven remotely: OpenOCD flash + RTT capture + a real
  remote (or any NEC IR sender) covers full end-to-end tests.
- Identify a board by its RTT output (movie list, init lines), not by
  probe serial.

## Conventions

- Commits: `feat(scope): …` / `fix(scope): …` / `docs(scope): …`.
- New pure logic gets a host harness + pytest file (see `tests/test_outmode.py`
  for the minimal pattern).
- Comments state constraints the code can't show (why, not what).
