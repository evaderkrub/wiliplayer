# Stage 5 — IR remote control (Roku) design

Date: 2026-06-12
Status: approved in brainstorming; awaiting user spec review.
Remote: user's simple Roku IR remote (no voice button) — extended-NEC,
address 0xEAC7, code table proven in the vendor tree
(`experiments/fw2ref/rmpLib/rpIRComm.h`).

## Goal

Control the Stage 4 player from a Roku IR remote: play/pause, next/previous
file, volume up/down, mute, ±10 s seek within a file, and power (screen off).
On-screen feedback in the bottom letterbox bar. Decode must not disturb the
audio DMA (DMA_IRQ_0, core 0), the st7796 NOP guards, or the usbmsc transport.

## Hardware facts

- IR receiver (demodulated NEC) on **GPIO 24**; IR_TX on GPIO 20 (unused —
  TX is out of scope). Source: `experiments/fw2ref/FW2Display_pin_definitions.h`.
- Vendor library has the Roku code table but **no receiver implementation**
  in the snapshot (`rpIRComm.h` only — the .cpp and PIO program are absent),
  so the decoder is ours; the constants are vendored with attribution.
- Resource audit: PIO0 SM0 = I2S (only PIO user); display on SPI1; no GPIO
  IRQs in use anywhere; GPIO 24 free in our firmware.

## Architecture

One new driver module, one new producer hook, one packer/format addition.

### src/input/ir_nec.{c,h} — capture + decode (core 1)

- `ir_init()` called from core 1 entry (next to the source loop) so the GPIO
  IRQ binds to core 1. Both-edge IRQ on GPIO 24; ISR timestamps edges with
  `time_us_64()` and runs an NEC state machine on the deltas:
  9 ms AGC + 4.5 ms space = frame start; 562 µs mark then 562 µs/1.69 ms
  space = bit 0/1; 9 ms + 2.25 ms = repeat frame. Tolerance ±25 %.
- A complete 32-bit frame is validated (inverted-command check, address
  == 0xEAC7) and `{command_byte, is_repeat}` is pushed into an 8-deep SPSC
  queue (core 1 producer, core 0 consumer). ISR cost ~1 µs/edge, ~70 edges
  per press — harmless to the fully polled usbmsc driver (verified Gate A).
- `bool ir_poll(ir_event_t *out)` drains the queue on core 0.
- Raw-code → `ir_cmd_t` mapping is a flat table in `ir_roku.h`
  (PLAYPAUSE, NEXT, PREV, SEEK_FWD, SEEK_BACK, VOL_UP, VOL_DOWN, MUTE,
  POWER). Unknown codes are logged (DIAG) and dropped — remapping a
  different remote is table data, not code.

### Button map

| Button        | Command          |
|---------------|------------------|
| OK, Play      | play/pause toggle|
| Right         | next file        |
| Left          | previous file    |
| FastFwd       | seek +10 s       |
| Rewind        | seek −10 s       |
| Vol up/down   | volume step      |
| Star (*)      | mute toggle      |
| Power         | screen off toggle|

NEC repeat frames are honored for volume only (throttled ~200 ms/step);
all other commands act on the initial press only. Presses during an
in-flight seek are dropped.

### Player integration (core 0)

A `player_poll_ir()` helper is called everywhere the player already spins
or sleeps: the audio pacing spin, `buffer_up()`, the wait screen, between
records, and the new paused loop. Worst-case poll gap = one MJPEG decode
(~30 ms). Commands mutate small player-local state; all heavy work happens
between records, preserving the strictly sequential record loop.

## Control semantics

### Play/pause (instant-mute pause)

1. Press → apply mute gain immediately and stop reading records: sound cuts
   within one DMA buffer, video freezes on the current frame.
2. Drain fed-but-unplayed samples silently (existing 2 s-deadline wait),
   then `audio_stream_pause()` — media clock preserved, same invariant as
   the buffering pause (drain before pause, no samples lost).
3. Paused loop: poll IR; OSD "PAUSED" persists; `req_gen` changes (drive
   yank) abort out through the normal path; the producer may fill the ring
   to FULL — it never blocks on us while `files_done` is unsignaled.
4. Resume: `audio_stream_resume()` (self-guarded), restore gain, re-base
   the no-audio frame timer, continue. Video-only files pause by not pacing.

### Volume / mute

- Volume steps `audio_set_gain_shift` (6 dB/step), full scale → −36 dB →
  mute level. OSD block bar.
- Star toggles `user_mute`. Pause-mute and user-mute are independent flags;
  applied shift = max(user level, mute requests) so unpausing never unmutes.

### Next / previous file

- Next: existing skip path — clean audio stop, `g_source.skip_req++`,
  `files_done++`; producer resyncs forward.
- Prev: new `g_source.prev_req` counter; producer steps its playlist index
  back one (wrapping) instead of forward. Same abort-and-restart flow.

### Power (screen off)

Toggle: backlight 0 + the pause sequence. Any next button press wakes
(backlight + resume) and is consumed, not executed. On the wait screen,
Power toggles backlight only; other buttons are ignored.

## Seek (±10 s)

### Format: index table (additive, version stays 2)

`tools/pack_fwmv.py` appends an index after the END record and sets the
already-reserved `index_offset` header field. One entry per second of media
time, 16 bytes: `{u32 frame_no, u32 file_offset, u32 audio_bytes_before,
s16 adpcm_predictor, u8 adpcm_step_index, u8 pad}`. `file_offset` is a
record-header boundary (absolute, from file start); `audio_bytes_before` =
ADPCM bytes appearing in records before that offset; the ADPCM fields are
the decoder state after those bytes. The state snapshot makes the headerless
stateful ADPCM stream enterable mid-file with zero glitch — no resync mute
needed. `index_offset == 0` (pre-Stage-5 files) → seek disabled, OSD
"NO INDEX", playback otherwise unaffected.

Index size: 1 entry/s ⇒ 960 B/min. The producer reads it into a static
buffer at file open; buffer sized for 10 min (9.6 KB) — longer files get
proportionally coarser entries so the table always fits.

### The audio-lead rule

The packer interleaves audio ~1 s ahead of video, so the records following
any offset hold video for time t but audio for ~t+1 s. Jumping to target
second T therefore lands at index entry **T−1**: its audio covers T onward;
the player reads-and-discards (no decode) the ≤1 s of video records before
frame(T) (~150 KB ≈ 0.15 s at the measured 1.1 MiB/s). Playback resumes at
T with A/V in sync from the first shown frame. T−1 clamps to entry 0 (where
entry 0 behaves like a file restart).

### Producer handshake

New `g_source` fields: `seek_offset` (u32, absolute file offset) +
`seek_req`/`seek_ack` counters, mirroring the existing generation
discipline. Player writes offset, bumps `seek_req`, parks; producer notices
between 32 KiB reads (≤30 ms), parks delivery, resets the ring, `f_lseek`s
(flash source: pointer arithmetic), acks, resumes delivering raw records —
no header resend, no wait screen. Drive yank mid-handshake degrades into
the existing generation abort. Seek during the eof-pushed tail re-opens the
already-finished file (replay of the same playlist slot, prev_req-style).
Seek clamps to [0, last entry].

### A/V clock after seek

Each seek starts a fresh audio segment: `audio_stream_start()` gains a
seeded variant accepting `{predictor, step_index}` from the index, and the
pacing target becomes segment-relative — the index supplies the
(frame ↔ cumulative-sample) correspondence at the entry point, adding one
base offset to the existing target formula. Audio remains the master clock;
the Stage 3 invariant is untouched.

(Noted, not required: a +10 s target already buffered in the ring could be
consumed in place without a producer round-trip. Optimization only.)

## OSD

Bottom letterbox bar, the BUFFERING pattern verbatim: `st7796_draw_text`
on action, expiry timestamp, cleared by repainting the bar between records
(~2 s lifetime). "PAUSED" persists for the whole pause. Messages: PAUSED,
VOL ████··, MUTE/UNMUTE, NEXT/PREV, +10s/−10s, NO INDEX. Full-height video
(no letterbox) → no OSD, matching the BUFFERING precedent. All drawing on
core 0 between records; core 1 never touches the display.

## Testing

### Host (pytest, alongside the existing 19)

- NEC state machine compiled host-side; synthetic edge-delta sequences:
  clean frames, repeats, address mismatch, truncation, glitch noise.
- Packer index round-trip: every `file_offset` lands on a record header;
  ADPCM snapshot equals reference decode up to `audio_bytes_before`;
  entry/second alignment; coarsening for long files.
- Seek pacing math (base-offset arithmetic) as pure functions.

### Hardware gates (RTT, same regime as Stages 1–4)

- **Gate A — capture:** log raw codes + repeat flags; press every button on
  the actual remote; verify against the vendor table; confirm usbmsc
  throughput is unchanged while mashing buttons.
- **Gate B — controls:** pause/resume across buffering and file boundaries
  (underruns=0, clock intact); volume/mute; next/prev across the playlist
  wrap; power; yank-while-paused → clean abort.
- **Gate C — seek:** repacked movies; ±10 s jumps mid-file with clean
  fps/underrun telemetry; seeks near 0/end; rapid-press storms; seek during
  the eof tail; un-indexed file degrades gracefully.
- **Gate D — soak:** full playlist loop under sustained remote abuse plus
  yank/replug during pause and immediately after seek.

## Risks (ranked)

1. Actual remote codes differ from the vendor table — Gate A first; fix is
   table data.
2. Receiver polarity/idle level unknown — Gate A shows it instantly.
3. Seek edge cases around the eof-pushed tail — Gate C hammers them.
4. Core-1 ISR vs usbmsc interaction — measured in Gate A; PIO pulse capture
   is the designed fallback (a PIO SM measuring pulse widths into its FIFO,
   decoded at leisure — RP2350 has 11 free SMs).

## Out of scope

IR transmit (GPIO 20), hold-to-scrub seeking, non-Roku remotes (table-only
change), finer-than-6 dB volume, seeking in files without an index.
