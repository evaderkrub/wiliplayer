# Stage 4 findings — USB Gates B/B1/C (bring-up + root causes)

Date: 2026-06-12
Status: Gate B1 PASS, Gate B PASS-with-redesign, Gate C IN PROGRESS
(paused: battery recharge; see "Open items").

## Hardware/topology facts established

- The thumb drive (SanDisk Cruzer Blade, vid 0781 pid 5567, 8 GB FAT32) on
  FW2 "port 1" enumerates DIRECTLY on the display proc's native USB root port
  (daddr=1, no hub hop visible). Hub power needed no intervention.
- GPIO 42/43 (`USB_SEC_P/N`) do NOT route to a usable port on this board rev
  (user-confirmed) — PIO-USB host is not an option here.
- **PSRAM: 8 MB APS6404 on QMI CS1 (GPIO 47), KGD 0x5D, EID 0x53.** Brought up
  at 66 MHz QPI (div 4 @ 264 MHz, RXDELAY 2, conservative), memory-mapped at
  0x11000000, boot memtest PASS. Init adapted from SparkFun sfe_psram.c.
- PSRAM-backed stream ring costs ~2-4 ms/frame extra decode time (shared XIP
  cache contention): avg_frame 58-62 ms vs 57-59 ms from SRAM. Still inside
  the 66.7 ms budget.

## THE architectural finding: native USB host caps at ~61 KB/s

Measured on-device: 2 MB f_read = 61 KB/s; a SINGLE 32-sector (16 KB) raw
read10 takes 258 ms = 8.06 ms/sector = exactly one 64-byte packet per 1 ms
full-speed frame. Mechanism (hcd_rp2040.c:281-295, stock TinyUSB 0.18):
**bulk endpoints are allocated to the RP2040-family host hardware's polled
"interrupt" endpoint slots, serviced at most once per frame.** Community
corroboration: rppicomidi's MSC demo ("a bit less than 64 KB/s", "probably
not" for video), tinyusb discussions #1261/#1721 (EPX/double-buffer attempts
fail). Stock Pico-PIO-USB host is ALSO one-transaction-per-frame
(pio_usb_host_frame, verified in source) — PIO-USB would NOT have been
faster without scheduler patches.

**Design response (user decision): stream-to-PSRAM pause-and-buffer player.**
Producer fills the 8 MB PSRAM ring at ~61-70 KB/s; player pauses (clean
audio drain, clock-preserving) when the ring runs low and resumes after
refill; per-file prebuffer target = `file_size − 55 KB/s × duration` (+8%,
clamped to ring) makes files with deficit ≤ ~8 MB play GAPLESS after one
up-front buffering phase (~2 min for the 15.7 MB test clip).

## Root causes found and fixed (each verified on hardware unless noted)

1. **Core-1 stack overflow** (`8998ca3`): FatFs → disk_read → tuh_task()
   nesting + USB IRQ blew the default 4 KB scratch_y stack (SP observed 552
   bytes past the bottom, core 1 wedged in f_readdir, USB service dead).
   Fix: 16 KB dedicated stack via `multicore_launch_core1_with_stack`.
2. **FatFs R0.15b upstream regression** (`65d0259`): `get_fileinfo` no longer
   clears `fno->fname` at end-of-directory, so the canonical
   `while (f_readdir()==FR_OK && fname[0])` loop spins forever on the last
   entry's stale name (observed: one file listed exactly MAX_FILES=32 times,
   dir cursor frozen at the end marker; raw sector dump proved the FAT bytes
   correct). One-line local patch restores the documented contract; noted in
   third_party/fatfs/README.md. Re-check on FatFs upgrades.
3. **Data path verified byte-perfect**: 256 KB on-device checksum == PC
   ground truth, repeat-stable. USB MSC reads are trustworthy.
4. **Gate-A loop click (carried forward)**: DAC soft-mute across all I2S
   clock stalls (`293c66c`); pause/resume reuse it.
5. **Pause clock-fold race** (`6cc9053`, review-caught, code-walk verified):
   folding the in-flight DMA partial BEFORE the abort left a ~3 ms window
   (the mute ramp) where a buffer-completion IRQ double-credits the media
   clock (~128 ms cumulative lip-sync drift per hit). Fold now happens after
   the abort with IRQs masked.
6. **End-of-file buffering deadlock** (`7fd89e0`, observed at Gate C as
   "BUFFERING 0% forever" at movie end): the player's low-water pause waited
   for ring refill while the producer (whole file already delivered) waited
   for the player's files_done. Fix: `eof_pushed` ctrl flag — when the file
   is fully in the ring the player never parks; it plays the tail out.
   NOT yet hardware-verified.
7. **Wedged MSC transfer** (`7fd89e0`, observed: core 1 stuck forever in
   disk_read's tuh_task pump, completion never fired, mid-prebuffer):
   intermittent rp2040-family host driver hang under sustained streaming.
   Fix: 2 s transfer timeout (sequence-guarded against late completions) +
   full `tuh_deinit/tuh_init` recovery and rescan. NOT yet hardware-verified.

## Open items (need hardware + charged battery)

- **Silence during Gate C playback**: video paced perfectly (proves I2S/DMA
  digital chain live + unmute executed) → suspicion is the analog side:
  **BQ25896 5V boost = SPKVDD sagging on a low battery** (user suspects low
  battery; drive adds bus load). One-shot codec register + charger
  status/fault/VBAT dump now fires at first unmute (`7fd89e0`) — check
  `BOOST_FAULT` and vbat in the next run, on charger.
- Gate C re-run end-to-end: prebuffer → gapless playback → verify deadlock
  fix at the loop wrap (re-buffer cycle, not 0%-hang) → audio present.
- USB-hang recovery has not yet been observed end-to-end (needs a natural
  occurrence or a long soak).
- Gate D (playlist, yank/re-insert, no-drive boot) untouched.
- TEMPORARY still in tree: −6 dB bench volume (`ca85694`), codec/charger
  one-shot probe in audio_stream_go (`7fd89e0`). Remove/decide at Gate D.

## Workflow lessons

- `tools/build.ps1 -Clean` wipes `C:\buildfiles\movieplayer` INCLUDING the
  converted movie (bit us 3×) — fixed by moving the movie output out of the
  build dir (see tooling commit).
- SWD PC-sampling (`halt; reg pc; resume` + addr2line) localized both the
  stack overflow and the USB hang in minutes — use it first for any core-1
  silence.
- The debug probe wedges (CMD_INFO failures) after mid-transaction unplugs;
  a probe replug fixes it. Kill stale openocd processes before suspecting
  hardware.
