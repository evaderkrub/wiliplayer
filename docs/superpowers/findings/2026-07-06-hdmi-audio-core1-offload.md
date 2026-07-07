# HDMI-audio core-1 offload — Task 5 on-device validation

**Status: COMPLETE 2026-07-07. All gates passed; user-confirmed video, sync, IR,
and clean audio on the TV. Branch `feat/hdmi-audio-core1` @ ee55042, ready to merge.**

## Validation results (final build)

- Video: full motion at the file's native 15 fps, pacing locked to the audio clock.
- Audio: exactly 48,000 samples/s delivered, **zero underruns during playback**
  (counter frozen across minutes; accumulation is boot/menu silence only).
- A/V sync: 17–100 ms bounded skew, converging to ~0 (was a constant ~0.87 s early).
- IR remote: volume/seek/next/prev all safe; OSD draws over live video.
- Seeks: instant, no stale audio, decode reseeds from the seek index.
- Multi-file auto-advance: clean transitions. `0:/movies/` scanned first, root fallback.
- Host tests: 121/121.

## What Task 5 actually found (six root causes, all fixed)

1. **`PICO_EMBED_XIP_SETUP=1` regression (d74b718)** — my earlier warm-reset "fix"
   boot-looped the board even from power-on (pico2's xip_setup blob vs this board's
   flash). Removed.
2. **Flash QMI timing at 252 MHz (4663f05)** — THE big one. The bootrom tunes flash
   timing for the boot clock; nothing retuned it after `set_sys_clock`, leaving XIP
   reads on a sampling knife-edge (84 MHz SCK, RXDELAY=2). Symptoms: wild-execution
   BusFaults on both cores with "impossible" register states (the refresh IRQ's BCH
   table lookups in uncached flash rodata were the biggest exposure), boot roulette,
   printf format strings truncating at their second 8-byte XIP cache line.
   `flash_qmi_retime()` (63 MHz, RXDELAY=3) in board_init. **Also killed the
   historical "dead until power-cycled after flash.ps1" wart** — warm resets boot
   reliably now (a small pre-main window remains: the SDK raises to 150 MHz before
   board_init; not observed to fail at 150 MHz).
3. **OSD wrote outside the HDMI region (2d5a917)** — osd.c used HSTX_VID_H_MAX (272)
   for row math; the HDMI region is 264 rows. Every OSD draw (any IR button) sprayed
   pixels over scanout command words → TV lost signal permanently while audio islands
   kept clocking. New `hstx_dvi_region_h()`.
4. **A/V clock + pacing (f805d29)** — `g_hdmi_samples_played` counted underrun holds
   (clock ran during silence) and was boot-cumulative vs segment-relative targets, so
   video pacing NEVER engaged (free-ran at decode speed). Seeks also never reseeded
   the HDMI decode chain (`audio_hdmi_reset_seeded`).
5. **The fwmv ~1 s audio lead played early (4135538)** — the 2 KB SRAM staging ring
   could not hold the packer's interleave lead, so backpressure played it out before
   frame 0 could display: constant 0.87 s audio-early skew. Fix: stream ring 8→4 MB,
   64 KB PSRAM staging ring at PSRAM_BASE+4MB, playout **arm gate** at the segment's
   first displayed frame (the HDMI twin of `audio_stream_go()`), flush-not-drain on
   skip/seek.
6. **Islands raced the beam (ee55042)** — running the decode/resample topup BEFORE
   the in-place island rewrite burned the scanout head start; the beam passed the
   early back-porch islands, which then carried the previous frame's samples: a
   metallic 60 Hz-comb noise. **This was the long-standing HDMI "crackle"** — mild
   with the cheap linear resampler, severe with the FIR. Islands rewrite first now.
   Plus: ×3 polyphase FIR upsampler (568e272) replaces linear interp (its >8 kHz
   images were audible hiss; measured −82 dBc after).

## Bench/debug lessons (beyond the overnight wrong-board saga)

- `cmsis-dap usb interface 0` selects the display CPU on the FreeWili 2 debug
  composite (user-provided).
- The whole board dropping off USB (incl. FTDI) = power/enumeration event, not
  firmware. A tripped PC USB port stays off until physically replugged.
- Non-invasive triage order: RTT magic (`_SEGGER_RTT`) → samples/underrun counters
  (no-halt `mdw`) → per-core CFSR/BFAR/DFSR → stack dump + exception-frame parse →
  live register file via manual DCRSR/DCRDR (`mww 0xE000EDF4 <n>` / `mdw 0xE000EDF8`)
  even when openocd's `reg` is broken.
- The fps DIAG line is a pacing oracle: locked 15 = gate engaged; 16–17 = free-run.
- BSS symbol addresses shift EVERY build — re-derive with nm before each session
  (one measurement read the ring's tail as "underrun" and cost an hour).

## Riding items for merge/cleanup

- HSTX_PLAIN_DWORDS redefinition warning (hstx_dvi.c:73 vs hstx_arena.h:64) — pre-existing.
- The charger BQ25896 reads fail on this board (reg 0x0B/0x0C/0x0E/0x11) — noise at
  boot, worth a quiet-fail.
- Warm-reset pre-main window (150 MHz + bootrom flash timing) — not observed failing,
  but the power-cycle habit is not 100% retired.
- Bystander board (probe E664B495073E8333? — the OTHER FreeWili from the overnight
  session) may still need its firmware restored; user to identify it.
