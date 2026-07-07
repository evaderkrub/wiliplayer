# Stage 4 findings — Gates C/D final (usbmsc transport + ship state)

Date: 2026-06-12
Result: **GATES C AND D PASS** (user-verified on FW2 hardware).

## The transport plot twist

Mid-Gate-C, the board turned out to be running the user's own MSC bench
firmware reporting **1.12 MiB/s** sequential reads — 19× the TinyUSB ceiling
we had designed around. Source: **github.com/evaderkrub/usbmsc** (MIT, the
user's from-scratch RP2350 USB host: bare-register, EPX hardware
double-buffering primed back-to-back, 32 KiB SCSI commands, fully polled,
single hub tier, three-tier self-recovery, hotplug). Vendored at commit
13ad9c4 into `third_party/usbmsc/`, unmodified.

Swap (`cae88bf`): TinyUSB host + tusb_config + msc_vols/diskio timeout
machinery all deleted; FatFs diskio now sits on `usb_msc_read()` (with one
retry for the documented post-recovery UNIT ATTENTION); source_usb hotplug =
edges on `usb_msc_ready()`; the prebuffer rate constant became 1000 KiB/s.
Architecture above the block layer (PSRAM ring, pause/buffer machinery,
start_target/files_done/eof_pushed handoff) unchanged — the buffering player
remains as a safety net that no longer triggers in normal use.

## Measured end state (RTT, user-verified)

- Prebuffer floors at 256 KB → **playback starts ~1 s after insert**.
- `b_full` (15.7 MB): the 8 MB PSRAM ring refills to FULL in ~6 s *while
  playing*; ring sawtooths; `underruns=0`; fps locked.
- Playlist `a_short` → `b_full` → wrap: gapless handoffs; the eof_pushed
  tail path verified twice (ring drains through LOW_WATER to ~20 KB at each
  file tail and plays out — the old deadlock is gone).
- Yank mid-play → `read error` → clean abort → wait screen (mute covers the
  abort; no squeal). Re-insert → re-enumeration → rescan → playlist restarts.
- No-drive boot → wait screen; insert → auto-start. (Gate D complete.)

## The silence saga (closed)

Symptom: video paced perfectly (proving the whole digital chain + unmute),
speaker silent. Software exonerated step by step: codec register dump at
first unmute was byte-perfect (0x0A unmuted, speaker path configured);
BQ25896 dump showed no BOOST_FAULT, VBAT 4124 mV. Root cause: **the codec
power jumper had come loose** — exactly the failure mode the Stage 3 notes
documented ("perfect digital chain, total silence — check the jumper
first"). Reseated; sound restored. The interim low-battery theory was wrong,
but the charger status snapshot it produced was kept as a permanent one-line
boot diagnostic (`charger_bq25896_dump_status`).

## Ship state

- Full volume restored (the temporary −6 dB bench cut removed).
- One-shot codec dump probe removed; charger snapshot stays at boot.
- Final firmware = USB flavor, flashed and auto-playing from the drive.
- pytest 19/19; both build flavors green.

## Notes for the future

- `b_full` showed one transient producer stall (ring dipped to ~2 MB then
  refilled; no underruns) — the usbmsc driver's internal recovery at work;
  nothing user-visible. Watch for frequency on long soaks.
- The pause/buffer machinery is now exercised only by the file-tail path;
  if a future source is slower than the movie bitrate (network?), it's
  already there and hardware-proven.
- The PIO-USB/EPX research in the Gate B findings is superseded by usbmsc
  but kept for the record.
