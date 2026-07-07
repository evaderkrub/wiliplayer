# Escalating Seek — On-Device Findings (2026-06-15)

Branch `feat/escalating-seek`. Validated on FW2 with `mack.fwmv` (29.5 min,
224 MB, USB-streamed), RTT over SWD, bench FreeWili-1 IR sender + the real Roku
remote.

## The original "seek per tap" design failed — and why

Rapid FastFwd tapping stayed at `+10s`; no escalation. Instrumented RTT
(temporary `DBG` lines) measured the cause:

```
c1: seek -> offset ...
DBG do_seek dur=12ms              ← the seek itself is fast (12–30 ms)
player: buffering (ring=9012)     ← but the ring is now ~empty
player: resumed (ring=1057588)    ← it refills ~1 MB over USB before resuming
DBG seektap gap=1407ms inflight=1 ← so consecutive taps are processed
DBG seektap gap=2907ms inflight=0    1.4–2.9 s apart → tier always resets to 10
```

**Root cause (architectural):** every `do_seek` drains the stream ring and
forces a full ~1 MB rebuffer (~1.4–2.9 s at the 1.12 MiB/s USB rate) before
playback resumes. Tier escalation was keyed to *processing* time, so the
rebuffer stall always exceeded the 0.8 s window and the tier reset on every tap.
Tapping faster didn't help — fast taps (measured 380/505 ms apart) landed during
the rebuffer/catch-up and were dropped by the in-flight guard. "Seek per tap"
also meant one ~2 s stall *per press* — unusable for skipping far regardless.

A secondary confound during testing: the remote was at one point resting on its
rewind button (RTT showed `4BB4C7EA (rpt) cmd=5` streaming), and a stray BACK
(`9966C7EA cmd=14`) bounced playback home. Cleared by picking the remote up.

## The fix: tap-accumulate / idle-commit (validated)

Taps accumulate a pending signed-seconds offset (escalating 10/30/60/300s
ladder), shown live on the OSD; ONE `do_seek` commits ~0.8 s after the last tap.

RTT confirmation — each line is a single committed seek of the accumulated total:

```
player: seek +100s   ← 3 quick taps (10+30+60)
player: seek +400s   ← 4 quick taps (10+30+60+300)
player: seek -40s    ← 2 back taps (-10-30)
player: seek +40s    ← 2 taps
```

User verdict at the bench: "seems to work really well now."

- Escalation reliably reaches +400s and beyond (caps the per-tap step at 300s). ✓
- One rebuffer per burst instead of one per tap. ✓
- Direction change resets the ladder; net-zero bursts commit nothing. ✓
- OSD shows the live pending jump (`+10s → +40s → +1:40 → +6:40`) + projected
  landing; DIAG logs the committed total in seconds. ✓

## Notes

- Validated build: commit `4fe7eed`. A follow-up review fix (`9de3ccc`, don't
  rebase no-audio frame pacing on a net-zero commit) does not change the
  validated behavior (test file has audio; accumulate/commit logic unchanged).
- The debug probe wedged once mid-flash (`error submitting USB write` /
  `cannot read IDR`); recovered by killing openocd + replugging the probe USB
  cable, per the dev-workflow notes.
- Host unit tests: `tests/test_seek_tier.py` 9/9.
