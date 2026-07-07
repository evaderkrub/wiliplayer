# Stage 5 Gate A findings — IR code capture (Roku remote)

Date: 2026-06-13
Result: **GATE A PASS** (user-verified on FW2 hardware, drive removed, wait screen).

## What was tested

The NEC GPIO-IRQ decoder (GPIO 24, core 1) + Roku command map, with a
temporary probe in `player_loop()` logging every decoded event over RTT.
Every button on the user's simple Roku IR remote was pressed; one button
(Vol+) was held to probe auto-repeat.

## The toggle-bit discovery

> **CORRECTION (Gate B, 2026-06-13):** the "on each successive **press**" claim
> below is WRONG and cost three failed pause fixes. An instrumented capture
> showed the toggle flips on each successive **frame**: one physical press
> transmits the command as a burst of full NEC frames ~107 ms apart with the
> toggle flipping every frame, so a single press emits *both* phases. The
> press/repeat classifier must therefore key on inter-frame timing of the 7-bit
> command and **ignore the toggle**. See
> `2026-06-13-stage5-gate-b.md`.

The first capture showed each button emitting **two** distinct valid NEC
frames in alternation — e.g. RIGHT = `0xD22DC7EA` (cmd byte `0x2D`) and
`0x52ADC7EA` (cmd byte `0xAD` = `0x2D | 0x80`). The Roku remote **toggles
bit 7 of the command byte on each successive press** (a standard anti-auto-
repeat marker). The vendored table (`ir_roku.h`, from the FreeWili vendor
app) captured only one phase per button, so the alternate press of every
button originally mapped to `IR_CMD_NONE`.

Fix (commit `b2b57cd`): `ir_roku_map` now verifies the `0xC7EA` address and
matches on the **7-bit command** `(code >> 16) & 0x7F`, so both toggle
phases map identically. The 7-bit commands are collision-free across all 14
vendor buttons (verified), and a host test (`tests/test_ir_roku.py`) locks
both phases in. The full 32-bit named constants were kept for provenance.

## Verified mapping (both toggle phases, confirmation capture)

ir_cmd_t: NONE=0 PLAYPAUSE=1 NEXT=2 PREV=3 SEEK_FWD=4 SEEK_BACK=5
VOL_UP=6 VOL_DOWN=7 MUTE=8 POWER=9.

| Button   | Phase A / Phase B       | cmd | Command     |
|----------|-------------------------|-----|-------------|
| OK       | D52AC7EA / 55AAC7EA     | 1   | PLAYPAUSE   |
| Play     | B34CC7EA / 33CCC7EA     | 1   | PLAYPAUSE   |
| Right    | D22DC7EA / 52ADC7EA     | 2   | NEXT        |
| Left     | E11EC7EA / 619EC7EA     | 3   | PREV        |
| FastFwd  | AA55C7EA / 2AD5C7EA     | 4   | SEEK_FWD    |
| Rewind   | CB34C7EA / 4BB4C7EA     | 5   | SEEK_BACK   |
| Vol+     | F00FC7EA / 708FC7EA     | 6   | VOL_UP      |
| Vol−     | EF10C7EA / 6F90C7EA     | 7   | VOL_DOWN    |
| Star (*) | 9E61C7EA / 1EE1C7EA     | 8   | MUTE        |
| Power    | E817C7EA / 6897C7EA     | 9   | POWER       |
| Up       | E619C7EA / 6699C7EA     | 0   | (unmapped)  |
| Down     | CC33C7EA / 4CB3C7EA     | 0   | (unmapped)  |
| Home     | FC03C7EA / 7C83C7EA     | 0   | (unmapped)  |
| Back     | 9966C7EA / 19E6C7EA     | 0   | (unmapped)  |

All nine mapped commands verified on BOTH toggle phases. Address filtering
rejects foreign frames; unmapped navigation buttons return NONE as intended.

> **Addendum (2026-06-13):** Gate A's press list omitted the remote's dedicated
> **Mute** button, so MUTE was parked on Star (*). The real Mute button is
> `DF20C7EA / 5FA0C7EA` (cmd7 `0x20`, collision-free). MUTE was remapped to it
> and Star unmapped (commit later this day, hardware-verified). The Star row
> above is therefore stale — Star now returns NONE.

## Vendor table error caught

The vendor STAR constant is `0x9361C7EA`, whose top byte `0x93` is NOT the
NEC complement of the command `0x61` (`~0x61 = 0x9E`). The real remote sends
`0x9E61C7EA` (valid checksum). Because the map matches on the 7-bit command
`0x61`, STAR still maps to MUTE correctly — the normalization made us robust
to the vendor's own typo. The constant was left as-is for provenance; a
comment could note the discrepancy.

## Auto-repeat is repeated full frames, NOT NEC repeat frames

Holding Vol+ produced a continuous stream of the **same full frame**
(`708FC7EA`, toggle bit fixed) at the ~108 ms NEC frame cadence. No NEC
repeat frames (the `0xFFFF…`-style short frames the decoder flags as
`repeat`) appeared at any point in the session — the `(rpt)` marker never
printed.

Implication for Task 5: the plan assumed held buttons arrive as NEC repeat
frames and that `is_repeat` distinguishes hold from press. It does not for
Roku. Without handling, holding OK would rapid-fire play/pause and holding
Right would skip many files. The correct signal is the **toggle bit**: it
flips on each new press and stays fixed while held. A toggle+timing
classifier (`ir_roku_is_repeat`: same 7-bit command AND same toggle AND
within ~200 ms ⇒ auto-repeat) was added to the IR layer so the player's
`is_repeat` means "held" reliably. (Commit follows this doc.)

## usbmsc interaction

Not stress-tested here (drive removed for the wait-screen probe). The full
playing-while-mashing check moves to Gate B, where the probe drains during
playback. Boot and idle showed the IR ISR on core 1 with no effect on the
USB enumeration or PSRAM bring-up.

## Notes

- Board battery drifted 4064 → 3524 mV across the session (vbus present, so
  powered); unrelated to IR.
- The internal debug probe wedged twice (CMSIS-DAP not found / RTT server not
  up); cured by replugging the debug USB cable and killing stale openocd —
  matches the Stage 4 workflow note. A fresh `flash.ps1` (which resets the
  board) is the most reliable way to get a clean RTT attach.
