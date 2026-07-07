# Public GitHub release: `wiliplayer`

**Date:** 2026-07-07
**Status:** approved design
**Hard constraint:** NOTHING is created or pushed on GitHub until the user
explicitly says to publish. All prep is local.

## Goal

Publish the movie player as a public MIT-licensed repo
`github.com/evaderkrub/wiliplayer` with documentation for humans (README)
and agents (AGENTS.md), two JPEG photos, and a clean single-commit history.

## Repo surgery (local commits on main)

- `git rm -r --cached experiments/` — FreeWili vendor-app reference code and
  an ELECHOUSE CC1101 header have unclear redistribution rights. Files stay
  on disk; `experiments/` is added to `.gitignore`.
- `.gitignore` additions: `experiments/`, `.superpowers/`, `cmake-build-debug/`.
- Commit `assets/wiliplayer.jpeg` and `assets/wiliplayer_home.jpeg` (the two
  photos already staged by the user; no videos anywhere).
- All release files (below) land as normal commits on local `main`.

## Publish step (deferred until the user says go)

1. `git branch pre-release-history main` — full dev history kept LOCAL only,
   never pushed.
2. Squash: `git checkout --orphan release && git commit` with the current
   tree as one root commit; that branch becomes the public `main`.
3. `gh repo create evaderkrub/wiliplayer --public`, push.

`docs/superpowers/` (specs/plans/findings) stays IN the public tree — with a
squashed history it reads as a curated design-history corpus and is the deep
documentation-for-agents.

## LICENSE

MIT, `Copyright (c) 2026 Dave Robins` — matches the existing
`third_party/usbmsc/LICENSE`.

## README.md (humans)

Order: title + one-line pitch; `assets/wiliplayer.jpeg` hero image; features;
hardware (FreeWili 2 handheld: RP2350B @ 252 MHz dual-core, 480x320 LCD,
HSTX DVI/HDMI out, 8 MB PSRAM, NAU88C10 codec, PDM mic, IR receiver); quick
start — convert media with **wiliplayerconvert**
(https://github.com/evaderkrub/wiliplayerconvert) into `.fwmv` files, put
them in `movies/` on a FAT-formatted USB drive, plug into the FreeWili;
`assets/wiliplayer_home.jpeg` beside the home-screen/UI description; remote
button map (from the Button Guide: OK/Play, arrows, FWD/REW escalating seek,
VOL/MUTE, STAR output cycle incl. the 4th HDMI-audio slot with OK confirm,
SLEEP speaker/headphone, POWER screen, HOME/BACK); building (pico-sdk 2.2.0
toolchain via the Pico VS Code extension, `tools/build.ps1`, flash over SWD
with `tools/flash.ps1`, diagnostics via RTT `tools/rtt.ps1` — no UART);
short architecture section (core 0 decode/play, core 1 USB streaming, PSRAM
ring, HSTX scanout, TERC4 HDMI audio); third-party licenses table; MIT
footer.

Third-party table rows: FatFs and TJpgDec (ChaN, BSD-style), pico_hdmi
(fliperama86/pico_hdmi, Unlicense), OpenPDMFilter (ST, Apache-2.0), SEGGER
RTT (SEGGER's permissive embed license), usbmsc (MIT, same author).

## AGENTS.md (agents) + CLAUDE.md

AGENTS.md sections: what this is (one paragraph); repo map (src subsystems,
third_party, tools, tests, docs); commands verbatim (build, host tests
`python -m pytest tests -q`, flash, RTT — openocd always needs
`-c "cmsis-dap usb interface 0"`); invariants that must not be violated
(core/IRQ ownership: codec engine vs HDMI refresh on DMA_IRQ_0, core 1 owns
the USB source; HSTX region height 272 plain / 264 HDMI via
`hstx_dvi_region_h()`; PSRAM layout: 4 MB stream ring + 64 KB ADPCM staging;
`flash_qmi_retime` after any clock/flash change and NEVER
`PICO_EMBED_XIP_SETUP=1`; config sector = last 4 KB of flash;
`hdmi_audio_mode()` is boot-latched); host-test conventions (gcc harness +
pytest, pure logic only, no SDK headers outside `PICO_BUILD`); where the
design history lives (`docs/superpowers/`); the fwmv format comes from
wiliplayerconvert (link). CLAUDE.md is one line importing AGENTS.md
(`@AGENTS.md`).

## Out of scope (YAGNI)

CI workflows, CONTRIBUTING.md, issue templates, badges, GitHub Pages,
releases/tags, README GIFs or videos.
