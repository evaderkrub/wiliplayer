# Stage 5 seek (Tasks 9-10) — functional verification

Date: 2026-06-13
Result: **implemented, builds clean, 50 host tests pass, functionally verified
on hardware (FW1), and A/V-SYNC USER-VERIFIED on the real remote 2026-06-13 —
"seek lands in the right spot, audio in sync."** The seeded-ADPCM-snapshot +
segment-clock machinery works. Remaining Gate C edge cases (NO-INDEX path,
yank-mid-seek) and Gate D soak still pending before merge.

## What was implemented

Tasks 9 (producer seek) and 10 (player seek + seeded audio) per the plan. The
packer seek index (Task 8) was already committed. Producer loads the index at
file open into `g_seek_index`, keeps the file open through the EOF wait, and
services a `seek_req`/`seek_ack` reposition handshake (the player parks on the
ack, so the ring is safe to `sring_reset` + `f_lseek`). The player's `do_seek`
picks the index entry covering target second T, asks the producer to
reposition, re-arms the audio segment with the entry's ADPCM snapshot
(`audio_stream_start_seeded`), sets a video skip window so display resumes at
frame(T), and makes the A/V pacing clock segment-relative.

Implemented by a subagent; the one non-trivial merge was integrating Task 9's
delivery-loop restructure with the pre-existing record-region `stream_len` cap
(so the trailing index is never streamed) and the nav responsive-prebuffer
path — `pushed` is re-based to `seek_offset` after each `handle_seek` so the cap
stays correct; seek offsets are always < `stream_len` (index entries precede
the index), so the cap arithmetic can't underflow.

## Verified on hardware (FW1-driven FastFwd/Rewind, RTT)

- **Mid-file seek lands at the right frame:** `seek +10s -> T=10 frame=135
  skip_until=150`, `T=5 frame=60 skip_until=75`; producer logs `seek -> offset
  N`; playback continues, `underruns=0`.
- **Near-end FastFwd rolls to the next file** (T clamps to duration → EOF → advance).
- **Near-start Rewind restarts the file from 0** (`T=0 frame=0`, offset = data_offset).
- **Seek-spam: 6 rapid FastFwd presses** — no wedge, no `bad header`, no ABORT,
  `underruns=0`, player still running.
- **Each press's second NEC frame is correctly ignored** (repeat) — one seek per press.
- **No regression:** normal playback, the seek-index load (`seek index: 15
  entries`), and NEXT/PREV all still behave; the producer delivery-loop
  restructure did not disturb streaming.

## Full-length verification (rick_full, 252 s / 3785 frames / 253 index entries)

User-verified seek + lip-sync on the 4-minute `rick_full` too — RTT shows
arbitrary deep mid-file landings, not just boundary cases:
`seek +10s -> T=93 frame=1380`, `T=50 -> f735`, `T=27 -> f390`, `T=12 -> f165`,
etc., with `c1: seek index: 253 entries` loaded. Playback stays healthy
afterward (fps 16-18, ring stays full at 8 MB since rick_full is low-bitrate
~108 KB/s << USB feed). Each seek bumps `underruns` by ~1 (the reposition
audio-drain gap) — benign and expected; A/V re-syncs immediately.

## Still needs the user (full Gate C)

RTT confirms the *mechanics* (correct frame/offset, no crash) but not the
*perception*:
- Does the video VISUALLY land ~10 s away at the right spot?
- Is audio in **lip-sync** after the seek (the seeded ADPCM state + segment
  clock)? — the whole point of the snapshot machinery; only ears can confirm.
- The **NO INDEX** degradation path (`do_seek` shows "NO INDEX") — untested
  because every movie on the test drive is indexed; needs one old un-indexed
  file on the drive.

**Do not merge seek to main until the A/V sync is confirmed on hardware.**
