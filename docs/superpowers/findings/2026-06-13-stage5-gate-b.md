# Stage 5 Gate B findings — IR controls (play/pause classifier)

Date: 2026-06-13
Scope: **play/pause and next/prev press classification** — fixed and verified
on FW2 hardware. Remaining Gate B items (volume/mute audible check, power
screen-off/wake, yank-while-paused) not re-run on this build; see "Remaining".

## The discovery that unblocked everything

Gate A recorded that the Roku remote "toggles bit 7 of the command byte on
each successive **press**." That is **wrong**, and it caused three successive
failed pause fixes this session. An instrumented capture (a temporary
`ir-dbg` line in `ir_poll` logging `code / toggle / inter-frame-gap / repeat`
for every decoded frame) showed the truth:

**One physical Roku press transmits the command as a burst of full NEC frames
~107 ms apart, flipping the toggle bit on EVERY frame.**

So a single Play tap emits e.g. `B34CC7EA` (toggle 0) then `33CCC7EA`
(toggle 1) 107 ms later — same 7-bit command `0x4C`, opposite toggle. The
107 ms spacing was rock-steady across every button (Play, Vol±, others) and
every capture; deliberate re-presses were ≥190 ms apart and, for pause,
seconds apart.

### Why each earlier attempt failed

| Scheme | Failure | Mechanism |
|--------|---------|-----------|
| toggle + 1 s window (orig) | single press auto-resumes | the 2nd frame's flipped toggle reads as a new press → pause then immediately resume |
| pure toggle (no time) | press sometimes ignored | a press whose toggle matched a *stale* previous frame read as a repeat (seen: `gap=179496ms rpt=1`) |
| **command + 250 ms window** | — | works |

The toggle bit is per-**frame** noise, useless as a press/repeat signal.

## The fix (`src/input/ir_roku.h`, commit 21abd57)

`ir_roku_is_repeat` now classifies purely on inter-frame timing of the 7-bit
command, ignoring the toggle: a same-command frame within
`IR_ROKU_BURST_GAP_US` (250 ms) is part of the same press burst or hold
(repeat); a longer gap is a new press. 250 ms sits well above the 107 ms
intra-press cadence and well below deliberate re-presses. The same change
stops NEXT/PREV from double-firing (one Right press = two frames = two skips
under the old logic).

Host tests (`tests/test_ir_roku_repeat.py`) rewritten around the measured
model — toggle phases of one press collapse to one action; stale same-command
frames are fresh presses; different commands always act. 50 host tests pass.

## Verification method — FreeWili-1 as a scriptable IR transmitter

The user has a FreeWili-1 on the bench whose `freewili` Python API exposes
`send_ir(data: bytes)` (first 4 bytes = a 32-bit NEC command, **big-endian**
packing — sending `D52AC7EA` decodes as `D52AC7EA`). This made verification
autonomous (no human pressing a remote). Device `FW4989` is the transmitter;
scratch tool at `C:\buildfiles\ir_send.py`. Emulating a real press as the
two toggle phases ~107 ms apart:

- **3 distinct presses, 3 s apart** → pause / resume / pause; each press's 2nd
  frame logged `rpt=1`; fps telemetry halted for the full pause (no
  auto-resume).
- **1 press + 6 s idle** → fps halts for 6 s (pause holds).
- **1 Right press** → exactly one file skip; 2nd frame `rpt=1`.

Caveat: FW1+USB latency inflates the scripted intra-press gap to ~150–250 ms
(vs the real remote's 107 ms), so don't read absolute gaps off FW1 sends — the
real remote has far more margin under the 250 ms window.

## NEXT/PREV slowness — measured breakdown (commit 13aad10)

Instrumented nav timing (FW1-driven NEXT, RTT timestamps) **disproved** the
assumed cause (the gapless prebuffer). For the short test clips the cost splits:

| Phase | Cost | Notes |
|-------|------|-------|
| press → producer abort acked | ~130–640ms | handshake + where the producer was |
| producer `f_open` + header read | **~2ms + ~14ms** | not a factor |
| "waiting for source" (producer push) | 0 – ~2s | variable, the largest chunk |
| `buffer_up(256KB)` | **~16–36ms** | NOT the bottleneck — ring already filling |
| play_file → first frame | ~350–900ms | 2× `st7796_paint_bars` (~270ms) + audio lead + first decode |

So short-clip nav latency (~1–2s) is **structural** (producer streaming
handshake + screen repaints + the 1 s audio lead), not the prebuffer.

What WAS fixed (13aad10): `compute_start_target` returns a *multi-megabyte*
gapless prebuffer for long, dense movies, and the player waits for all of it
before the first frame — the real "very slow" on full-length files. User jumps
now cap it to 256KB; natural advances keep the gapless target; the mid-play
low-water resume (≥1MB) is the safety net. Short clips already floor at 256KB so
they are unchanged — the structural costs above remain and are a deliberate
follow-up (touching the tuned producer/player handshake or the st7796 paint
flow was judged too risky to do unattended).

## Control surface verified via FW1 (2026-06-13)

Drove every mapped button from the FreeWili-1 (muted, per the user's request)
and read RTT. **All 10 commands map correctly** through the fixed classifier:
OK/Play→PLAYPAUSE(1), Right→NEXT(2), Left→PREV(3), FastFwd→SEEK_FWD(4),
Rewind→SEEK_BACK(5), Vol+→6, Vol−→7, Star→MUTE(8), Power→POWER(9). Each
press's second frame is correctly absorbed as a repeat.

Behavior confirmed in RTT:
- **Play/pause**: pause holds (fps halts), resume in step, no auto-resume.
- **NEXT/PREV**: exactly one file jump per press, correct wrap.
- **Power**: playback parks (fps halts), any key wakes (fps resumes).
- **Vol±/Mute**: commands received + mapped; gain/OSD logic runs.

**Still needs the user (not observable over RTT / requires muted-off or hands):**
audible volume step/ramp and mute, the on-screen OSD bars + BUFFERING text, the
physical screen-off/backlight on Power, and yank-while-paused (needs physical
drive removal). FF/RW currently decode to SEEK_* but are no-ops until seek
(Tasks 9–10) lands.
