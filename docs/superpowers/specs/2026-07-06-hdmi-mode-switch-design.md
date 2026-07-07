# HDMI-audio as a runtime output mode (STAR cycle + OK confirm)

**Date:** 2026-07-06
**Status:** approved design
**Replaces:** the `-HdmiAudioForce` compile flag (`HDMI_AUDIO_FORCE` define)

## Goal

One firmware image serves both output families. STAR cycles a 4th slot — HDMI
AUDIO — into the existing output cycle; selecting it persists a flag and
reboots into the HDMI-audio stack. In HDMI mode, STAR offers the way back.

## Why reboot instead of live switch

The two stacks diverge at boot in ways that have no teardown paths: DMA_IRQ_0
ownership (codec engine vs HDMI refresh IRQ on core 1), HSTX region geometry
(272 vs 264 rows), core 1 entry point, and whether LCD/codec/mic are inited at
all. A persisted-flag + watchdog reboot (~2 s back to the home menu) keeps each
mode on its proven boot path. This is what `config_store.h` was scaffolded for.

## UX

### Normal (LCD/DVI) mode

STAR cycle: **BOTH → LCD → DVI → HDMI(pending) → BOTH → …**

Landing on the HDMI slot changes no live outputs — the previous sinks stay on
so the OSD is visible. OSD shows `HDMI AUDIO - PRESS OK`. Then:

- **OK** (`IR_CMD_PLAYPAUSE`; the Roku OK and Play buttons are the same
  command) → save `hdmi_audio=1`, watchdog reboot into HDMI mode.
- **STAR again** → continue the cycle to BOTH (this is how you pass through
  the slot without committing).
- **Any other key, or ~10 s without one (TVs need 2-3 s to re-sync after the cycle's LCD-only step drops the DVI pins)** → pending expires; the live mode is
  unchanged. Expiry is deadline-checked lazily on the next key press — no
  polling loop. The other key then acts normally (it is not swallowed).

### HDMI-audio mode

STAR shows `NORMAL OUTPUT - PRESS OK` (no 4-cycle; there is only one other
family). OK → save `hdmi_audio=0`, reboot to normal mode (which boots to BOTH,
as today). STAR again, any other key, or ~10 s cancels. This replaces the
current HDMI-mode behavior where STAR cycles an invisible LCD/DVI mode.

### Confirm reachability

The pending/confirm state machine lives in `player_global_cmd()` (player.c),
which the home screen and the play loop both call **before** their own key
handling — so the switch works from the home menu, while playing, and while
buffering. The **paused** path handles `IR_CMD_PLAYPAUSE` (resume) before
calling `player_global_cmd`; it must check the pending state first (or route
through `player_global_cmd` first) so OK confirms instead of resuming.
While pending is active, OK is consumed by the state machine and does NOT also
select/pause/resume.

## Persistence: config_store flash I/O

Implements the `#ifdef PICO_BUILD` placeholder in `config_store.c`:

- **Location:** the last 4 KB flash sector, `XIP_BASE + PICO_FLASH_SIZE_BYTES
  - FLASH_SECTOR_SIZE` (4 MB build → 0x103FF000). The CRC'd `config_blob_t`
  (magic `MCWF`, version 1) sits at the sector start.
- **`config_load_hdmi_audio()`** — reads the blob via XIP; returns 0 unless
  `config_blob_valid()` passes. Called once, on core 0, before core 1 launch.
- **`config_save_and_reboot(v)`** — only ever called when the value CHANGES
  (no-op cycles never touch flash). Sequence:
  1. `multicore_reset_core1()` — core 1 executes from XIP (USB source loop);
     it must be stopped before the flash is taken out of XIP mode.
  2. `save_and_disable_interrupts()`.
  3. `flash_range_erase` + `flash_range_program` (SDK RAM-resident routines).
  4. `watchdog_reboot(0, 0, 0)` immediately — never returns.

  After the program step the bootrom restores conservative XIP timing —
  unvalidated at 252 MHz on this board, so `board_flash_qmi_retime()` (the
  boot-time retime, exported from board.c) is re-asserted before the
  flash-resident `watchdog_reboot` call is fetched (final-review fix).
- **Wear:** one erase/program per user-initiated mode switch. Negligible.
- **`-SourceFlash` collision:** the debug flash-rig movie blob starts at
  0x10100000; a blob big enough to reach the last sector clobbers the config →
  CRC fails → boots normal mode. Documented, acceptable for a debug rig.

## Boot latch

`hdmi_audio_mode()` in main.c changes from `#ifdef HDMI_AUDIO_FORCE` to a
static bool latched from `config_load_hdmi_audio()` at first call (first call
happens in `main()` before core 1 launch and before any IRQ users). Still
constant for program life — every existing call site keeps its semantics.

The `HDMI_AUDIO_FORCE` define, the `-HdmiAudioForce` switch in
`tools/build.ps1`, and the matching CMake plumbing are removed. `hdmi_mode.h`'s
comment updates to describe the persisted flag.

## Cycle logic

`out_mode.h` gains `OUT_HDMI = 3`:

- `out_mode_next`: BOTH → LCD → DVI → HDMI → BOTH.
- `out_mode_lcd_active` / `out_mode_dvi_active` are false for OUT_HDMI, but
  **`apply_out_mode()` is never called with OUT_HDMI** — the pending state
  keeps `out_mode` at its previous live value and tracks the slot separately,
  so live sinks never change until the reboot. (Rationale: OUT_HDMI is a
  cycle position, not a live output state.)

Pending state in player.c: `{ active: bool, deadline: absolute_time_t }`.
STAR when the *next* slot is HDMI → set pending, show OSD, do not change
`out_mode`. STAR while pending → clear pending, advance `out_mode` to BOTH,
`apply_out_mode()`. OK while pending (and before deadline) →
`config_save_and_reboot(!hdmi_audio_mode())`. Anything else, or deadline
passed → clear pending, then handle the key normally.

The home screen's Button Guide text for STAR updates to mention the HDMI slot.

## Testing

**Host (pytest + gcc harnesses, existing pattern):**
- out_mode cycle covers all 4 modes and wraps.
- config blob round-trip: init → valid; flipped byte → invalid; wrong
  magic/version → invalid. (Extends the existing config_store host tests.)
- Pending state machine as a pure unit if it factors cleanly; otherwise its
  behavior is covered on-device.

**On-device (with user at bench):**
- From home menu and mid-movie: STAR ×3 → OK → reboots into HDMI, movie plays
  on TV with audio.
- In HDMI mode: STAR → OK → reboots to normal, LCD home menu up.
- STAR ×4 in normal mode passes through the HDMI slot back to BOTH, no reboot.
- Pending + other key (e.g. VOL) → cancels, key acts normally.
- Power-cycle after switching → mode persists.
- Corrupt/absent config sector → boots normal.

## On-device findings (2026-07-07, all fixed on-branch)

Validation surfaced three visibility defects that had made the confirm UX
unusable, plus the timing hardening above:

1. **Prompt invisible in DVI-only mode** — arming now forces the LCD
   backlight on; cancel/expiry restore it via `apply_out_mode()`.
2. **Home screen never showed ANY banner** — its full-height geometry
   suppresses the LCD letterbox OSD path and the arming keypress's own
   redraw wiped the DVI copy. Home now repaints the active text banner after
   every redraw (`osd_home_repaint`) and ticks the OSD TTL.
3. **Playback OSD invisible on the TV in normal mode (pre-existing)** — a
   270-tall movie in the 272-row region leaves a 1 px letterbox bar;
   `dvi_osd_strip_h` treated any positive bar as margin mode and the
   centered text clipped to nothing. Margin mode now requires >= 8 px;
   thinner bars use the per-frame overlay (as HDMI mode always did).

Known cosmetic edge (accepted): if the prompt expires with no keypress in
DVI-only mode, the forced backlight stays on until the next remote press.

## Out of scope

- Persisting the LCD/DVI/BOTH sub-mode or volume across boots (config blob has
  a `_reserved` byte for later).
- Live (rebootless) mode switching.
- Auto-detecting an HDMI display.
