# Public Release Prep Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Prepare the repo locally for publication as `github.com/evaderkrub/wiliplayer` (MIT, README for humans, AGENTS.md for agents, two JPEGs) — WITHOUT creating or pushing anything on GitHub.

**Architecture:** Three local commits on `main`: (1) repo surgery — untrack `experiments/`, extend `.gitignore`, commit the two photos, add the missing pico_hdmi LICENSE; (2) LICENSE + README.md; (3) AGENTS.md + CLAUDE.md. The actual publish (squash → orphan branch → `gh repo create` → push) is documented at the end but is NOT a task: it runs only when the user explicitly says to publish.

**Tech Stack:** Markdown, git. No code changes.

## Global Constraints

- **NOTHING is created or pushed on GitHub in this plan.** Do not run `gh repo create`, `git push`, or add any remote. The publish procedure at the bottom is documentation only.
- All work happens directly on local `main` (docs-only changes; no feature branch needed).
- Photos: exactly the two existing files `assets/wiliplayer.jpeg` and `assets/wiliplayer_home.jpeg`. No videos, no GIFs, no new images.
- The converter link appears exactly as: `https://github.com/evaderkrub/wiliplayerconvert`.
- License: MIT, `Copyright (c) 2026 Dave Robins`.
- Host tests must still pass at the end: `python -m pytest tests -q` → 124 passed.

---

### Task 1: Repo surgery — untrack experiments/, gitignore, photos, pico_hdmi license

**Files:**
- Modify: `.gitignore`
- Delete (from index only, files stay on disk): `experiments/**` (186 tracked files)
- Create: `third_party/pico_hdmi/LICENSE`
- Add: `assets/wiliplayer.jpeg`, `assets/wiliplayer_home.jpeg` (already on disk, untracked)

**Interfaces:**
- Produces: a tree where `git ls-files experiments/` is empty, the two JPEGs are tracked (Task 2's README references them), and `third_party/pico_hdmi/LICENSE` exists (Task 2's third-party table references it).

- [ ] **Step 1: Extend .gitignore**

Append to the end of `.gitignore`:

```gitignore

# Not for publication: vendor-app reference code with unclear redistribution rights
experiments/

# SDD scratch (progress ledgers, task briefs, review packages)
.superpowers/

# IDE build dir
cmake-build-debug/
```

- [ ] **Step 2: Untrack experiments/ (files stay on disk)**

```bash
git rm -r --cached experiments/
```

Expected: 186 `rm 'experiments/...'` lines.

- [ ] **Step 3: Add the missing pico_hdmi LICENSE**

`third_party/pico_hdmi` was vendored from `https://github.com/fliperama86/pico_hdmi` (Unlicense) but the LICENSE file was never copied. Create `third_party/pico_hdmi/LICENSE` with exactly:

```
Vendored from https://github.com/fliperama86/pico_hdmi (Unlicense):

This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or
distribute this software, either in source code form or as a compiled
binary, for any purpose, commercial or non-commercial, and by any
means.

In jurisdictions that recognize copyright laws, the author or authors
of this software dedicate any and all copyright interest in the
software to the public domain. We make this dedication for the benefit
of the public at large and to the detriment of our heirs and
successors. We intend this dedication to be an overt act of
relinquishment in perpetuity of all present and future rights to this
software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY
CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <https://unlicense.org>
```

- [ ] **Step 4: Track the two photos**

```bash
git add assets/wiliplayer.jpeg assets/wiliplayer_home.jpeg .gitignore third_party/pico_hdmi/LICENSE
```

- [ ] **Step 5: Verify the index state**

Run: `git ls-files experiments/ | wc -l` — Expected: `0`
Run: `git ls-files assets/` — Expected: exactly the two `.jpeg` files
Run: `git status --short | grep -v "^D \|^A \|^M "` — Expected: no surprise entries (`.superpowers/` and `experiments/` no longer listed as untracked/tracked)

- [ ] **Step 6: Commit**

```bash
git commit -m "chore(release): untrack experiments/, add photos + pico_hdmi license, extend gitignore"
```

---

### Task 2: LICENSE + README.md

**Files:**
- Create: `LICENSE`
- Create: `README.md`

**Interfaces:**
- Consumes: `assets/wiliplayer.jpeg`, `assets/wiliplayer_home.jpeg`, `third_party/pico_hdmi/LICENSE` (Task 1).
- Produces: the repo's front page; AGENTS.md (Task 3) links to `README.md` for the human-facing overview.

- [ ] **Step 1: Create LICENSE**

Standard MIT text, exactly:

```
MIT License

Copyright (c) 2026 Dave Robins

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

- [ ] **Step 2: Create README.md**

Exactly this content:

````markdown
# wiliplayer

A movie player for the [FreeWili 2](https://freewili.com/) handheld. Drop
converted movies on a USB thumb drive, plug it in, and watch them on the
built-in LCD, on a TV over HDMI — including HDMI audio — or both, driven
entirely from a Roku IR remote.

![wiliplayer playing a movie](assets/wiliplayer.jpeg)

## Features

- **USB thumb-drive playlists** — FAT-formatted drive, hot-pluggable; files
  stream through a from-scratch USB MSC host driver at ~1.1 MiB/s into an
  8 MB PSRAM ring.
- **Three-and-a-half outputs** — LCD, DVI (TV video with audio on the
  speaker/headphone jack), both at once, and a full **HDMI-audio mode** that
  sends video *and* audio to the TV. Switch at runtime with the STAR button;
  the choice persists across power cycles.
- **Roku remote control** — play/pause, next/prev, volume/mute, and
  escalating seek (tap FWD/REW repeatedly: ±10 s → 30 s → 60 s → 5 min per
  tap, committed as one seek).
- **Karaoke mode** — mix the built-in PDM microphone over the movie audio.
- **Home screen** — file browser with a button guide, drawn on whichever
  outputs are live.

## Hardware

The [FreeWili 2](https://freewili.com/)'s display processor: an RP2350B
(dual Cortex-M33, overclocked to 252 MHz) with a 480×320 ST7796 LCD, an HSTX
DVI/HDMI output, 8 MB QSPI PSRAM, a NAU88C10 audio codec, a PDM microphone,
and an IR receiver. No hardware modifications are needed.

## Quick start

1. Convert your videos with
   **[wiliplayerconvert](https://github.com/evaderkrub/wiliplayerconvert)** —
   it produces `.fwmv` files (480×270 MJPEG at 15 fps + IMA-ADPCM 16 kHz
   audio, interleaved for single-pass streaming).
2. Put the `.fwmv` files in a `movies/` folder on a FAT-formatted USB drive
   (files in the drive root also work).
3. Flash `movieplayer.uf2` (see *Building* below), plug the drive into the
   FreeWili's USB host port, and pick a movie from the home screen.

![wiliplayer home screen](assets/wiliplayer_home.jpeg)

## The remote

Any Roku IR remote (extended-NEC, address `0xEAC7`):

| Button | Action |
| --- | --- |
| OK / Play | Select / play–pause |
| Up / Down | Move selection (karaoke: mic level) |
| Left / Right | Prev / next movie; border style on home |
| FWD / REW | Escalating seek (±10/30/60/300 s per tap) |
| Vol +/− , Mute | Volume (6 dB steps) / mute |
| **STAR (\*)** | Cycle output: BOTH → LCD → DVI → **HDMI AUDIO** (press OK within 10 s to confirm — the board saves the mode and reboots into it; in HDMI mode, STAR + OK switches back) |
| Sleep | Speaker ↔ headphone |
| Power | Screen on/off |
| Home / Back | Home screen |

## Building

Developed on Windows against **pico-sdk 2.2.0** with the toolchain the
[Raspberry Pi Pico VS Code extension](https://marketplace.visualstudio.com/items?itemName=raspberry-pi.raspberry-pi-pico)
installs under `~/.pico-sdk` (ARM GCC 14.2, CMake 3.31, Ninja):

```powershell
powershell -File tools/build.ps1          # → C:/buildfiles/movieplayer/movieplayer.uf2
```

On other platforms, configure directly:
`cmake -G Ninja -B build -DPICO_SDK_PATH=<sdk> -DPICO_PLATFORM=rp2350 -DPICO_BOARD=pico2`.

Host-side unit tests (pure-logic modules compiled with plain gcc, driven by
pytest) run with `python -m pytest tests -q`.

## Flashing & diagnostics

The FreeWili 2 has no UART wired to the display processor and its USB port
runs in host mode, so everything goes over SWD via the on-board CMSIS-DAP
debug probe:

```powershell
powershell -File tools/flash.ps1          # program + verify + reset via OpenOCD
powershell -File tools/rtt.ps1            # live SEGGER RTT console (DIAG logs)
```

## Architecture

Core 0 decodes MJPEG (TJpgDec) into the HSTX scanout framebuffer, blits the
LCD, mixes/decodes audio, and runs the UI. Core 1 is the USB MSC host,
streaming the current file into a 4 MB PSRAM ring. The HSTX peripheral scans
the framebuffer out as 640×480@60 DVI from a baked DMA command list with no
per-pixel CPU work. In HDMI-audio mode the scanout gains TERC4 data islands
carrying 48 kHz stereo audio (upsampled from 16 kHz by a 90-tap polyphase
FIR), the per-frame refresh IRQ moves to core 1, and video pacing locks to
the audio clock. The output mode is persisted in the last 4 KB flash sector
and selected at boot. The design history — specs, plans, and detailed
findings for every stage — lives in [`docs/superpowers/`](docs/superpowers/).

## Third-party code

| Component | Origin | License |
| --- | --- | --- |
| `third_party/usbmsc` | from-scratch RP2350 USB MSC host (same author) | MIT |
| `third_party/fatfs` | [FatFs](http://elm-chan.org/fsw/ff/) (ChaN) | BSD-style (see `ff.c`) |
| `third_party/tjpgd` | [TJpgDec](http://elm-chan.org/fsw/tjpgd/) (ChaN) | BSD-style (see `tjpgd.c`) |
| `third_party/pico_hdmi` | [fliperama86/pico_hdmi](https://github.com/fliperama86/pico_hdmi) | Unlicense |
| `third_party/pico_pdm` | OpenPDMFilter (STMicroelectronics) | Apache-2.0 |
| `third_party/segger_rtt` | [SEGGER RTT](https://github.com/SEGGERMicro/RTT) | SEGGER license (see headers) |

## License

MIT — see [LICENSE](LICENSE).
````

- [ ] **Step 3: Verify the image links resolve**

Run: `grep -o "assets/[a-z_]*\.jpeg" README.md | sort -u` — Expected: both filenames, and both exist per `ls assets/*.jpeg`.

- [ ] **Step 4: Commit**

```bash
git add LICENSE README.md
git commit -m "docs(release): MIT license + public README"
```

---

### Task 3: AGENTS.md + CLAUDE.md

**Files:**
- Create: `AGENTS.md`
- Create: `CLAUDE.md`

**Interfaces:**
- Consumes: README.md (Task 2) for the human-facing overview link.
- Produces: agent onboarding docs at the repo root.

- [ ] **Step 1: Create AGENTS.md**

Exactly this content:

````markdown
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
  audio chain (`audio_hdmi`: staging ring → decode → ×3 FIR upsample).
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
````

- [ ] **Step 2: Create CLAUDE.md**

Exactly:

```markdown
@AGENTS.md
```

- [ ] **Step 3: Sanity-check the suite still passes**

Run: `python -m pytest tests -q`
Expected: `124 passed`

- [ ] **Step 4: Commit**

```bash
git add AGENTS.md CLAUDE.md
git commit -m "docs(release): AGENTS.md agent onboarding + CLAUDE.md import"
```

---

## Publish procedure — DOCUMENTATION ONLY, DO NOT EXECUTE

Runs only when the user explicitly says to publish:

```bash
git branch pre-release-history main        # keep full dev history locally
git checkout --orphan release
git commit -m "wiliplayer: FreeWili 2 movie player"   # single root commit, current tree
git branch -M release main-public          # or force main after backing up
gh repo create evaderkrub/wiliplayer --public --source . --push
```

(Exact branch shuffle to be finalized at publish time; the invariant is:
public repo gets ONE root commit of the prepared tree; `pre-release-history`
stays local.)
