# Stage 5 Gate D — soak findings (remote-abuse stress)

Date: 2026-06-13/14
Method: randomized weighted remote commands driven from the [FreeWili-1 IR
sender] (pause/seek/nav/vol/mute/power), every 0.4–2.5 s, monitored over RTT.
Yank/replug and "no squeal" parts still need the user.

## Result: CPU hard-wedge FIXED; an extreme-abuse audio limitation remains (accepted)

### What the soak found

Under **sub-second seek/nav spam** (commands arriving faster than each seek/nav
completes — faster than a human can press), the player hard-locked within
~1–2 min. SWD core-sampling at the wedge localized **two deadlocks**, both
rooted in the audio DMA chain getting stuck:

1. **Pacing-loop spin** — `play_file`'s audio-clock wait
   (`while (audio_samples_played() < target)`) had no time bound, so when the
   audio engine stalled (samples frozen) core 0 spun forever while the producer
   waited on `files_done`. (core0 @ `audio_samples_played`/`play_file:625`,
   core1 @ `stream_file` EOF-wait.)
2. **DMA-abort spin** — `audio_stop`/`audio_stream_pause`'s
   `while (dma_channel_is_busy(...))` abort-wait also had no bound; a stuck DMA
   abort (RP2350 chained-channel hazard under rapid abort/restart) spun forever.
   (core0 @ `dma_channel_is_busy`, reached via `show_wait_screen → audio_stop`.)

### Fixes (committed)

- **0aed635** — audio-stall watchdog: the pacing wait bails (`audio_stop` →
  `PLAY_ERR` → recover) if `samples_played` stops advancing for 2 s.
- **373cb6a** — bounded DMA-abort waits: `audio_stop`/`audio_stream_pause` time
  out at 20 ms (normal aborts clear in µs) and force-disable the channels.

Verified on a **180 s aggressive soak** (same pattern that locked it before):
RTT grew continuously (no CPU wedge), the board stayed responsive and recovered
from **77 watchdog stalls + 1 stuck-abort**, 0 errors, alive at the end.
Previously it hard-wedged in ~1–2 min.

### Known limitation (ACCEPTED 2026-06-14, user's call)

The bound stops the **CPU** from spinning, but the underlying **audio DMA chain
hardware-wedges** under that extreme abuse: `samples_played` freezes on every
subsequent file, so the player abort-loops with **no audio** (video keeps
cycling, system stays responsive). Critically this stuck state **survives a
reset/reflash — only a power-cycle clears it** (same class as the IR-receiver
stuck-low gotcha). The proper fix (a full DMA + PIO-I2S tear-down/rebuild on
stall, or avoiding the chained-abort hazard — "option b") was **deferred**:

- It only triggers under **unrealistic sustained sub-second command spam**, which
  a human cannot produce.
- **Normal/realistic use is completely unaffected** — every control, seek, and
  the 4-min `rick_full` A/V-sync test passed clean in hands-on testing; 0 stalls.

If extreme-abuse audio resilience ever matters: the cheaper alternative is a
**command-rate debounce** (drop seek/nav arriving faster than the prior op can
finish) to prevent the trigger; the proper one is the DMA/PIO reset on stall.

## Still needs the user (not done)
Sustained listen for squeal/pop; yank-the-drive mid-playback + replug recovery.
