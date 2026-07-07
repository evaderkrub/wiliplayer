# Karaoke Mode — Design

**Date:** 2026-06-14
**Status:** Approved, pending implementation plan
**Depends on:** Home-screen feature (merged), Stage 3 audio engine, Stage 5 IR remote

## 1. Goal

Add a karaoke mode to the Wili Player: capture the FreeWili 2's built-in
microphone, mix it live into the movie's audio, and play the sum out the
speaker (or headphone) so the user can sing over any movie in the playlist.
Include a mic-volume control.

## 2. Interaction model

Karaoke is a **RAM-only on/off toggle** reachable from the existing
`KARAOKE MODE` pinned entry on the home screen (currently a placeholder).

- Selecting `KARAOKE MODE` flips the toggle; the row reflects state
  (`KARAOKE MODE: ON` / `OFF`). It does **not** launch anything by itself.
- With karaoke ON, picking any movie from the playlist plays it normally **and**
  powers the mic and mixes it live into the output. The toggle stays on across
  next/prev and auto-advance.
- During playback with karaoke on, **UP / DOWN** (unused during normal playback)
  raise/lower mic gain and pop a brief on-screen mic level + volume bar.
  `VOL+/-` still control the movie volume; all other buttons keep their meaning.
- **HOME** exits playback to the home screen, powers the mic down, and clears the
  karaoke toggle.
- The toggle does **not** persist across reboots (RAM only).

## 3. Hardware facts (verified in tree / reference)

- The FW2 **display processor** (this firmware's RP2350B) has two PDM mics:
  `MIC_CLK` = GPIO28, `MIC_SIG_1` = GPIO29, `MIC_SIG_2` = GPIO30 (stereo pair on
  a shared clock). Source: `experiments/fw2ref/FW2Display_pin_definitions.h`.
- These are **digital PDM mics wired to the RP2350**, *not* to the NAU88C10's
  analog mic input — so the codec's analog mic→DAC sidetone path is unavailable.
  Mixing must be done in software.
- GPIO28/29/30 are **free** in the current firmware (DVI HSTX uses GPIO12–19,
  codec I²C1 on GPIO26/27, I2S on GPIO5–7/22).
- `MIC_PWR` is a pin on the **display IO-expander at I²C address 0x23**
  (`experiments/fw2ref/rmpLib/fw2IOExpanderDisplay.h`, also gates `IR_PWR`,
  `HP1/2_EN`, `EXT_VREF`, `I2C_PULL`). The current firmware never touches this
  expander, yet IR and headphone already work — so its power-on defaults are
  usable, but **mic power may need explicit assertion** (on-device Gate M1).
- The reference lib ships a PDM driver (`pdm_microphone.h`) and the ST OpenPDM
  decimation filter (`OpenPDMFilter.h`).

## 4. The central constraint: monitoring latency

The audio engine plays ping-pong DMA buffers of **2048 samples = 128 ms each**
(`src/audio/audio.c`, `AUDIO_BUF_SAMPLES`). There is one mono DAC, so the mic
must be mixed into these same buffers — a second independent output stream is not
possible. A refilled buffer does not start playing until the current one drains,
so anything mixed in is heard **128–256 ms later**. For karaoke that is an
unusable echo (target monitoring latency is < ~30 ms).

**Chosen approach (Approach A):** while karaoke is active, shrink the I2S output
buffer to **256 samples (16 ms)**, giving ~16–32 ms monitoring latency; restore
2048 on exit. The refill runs in the DMA IRQ, which preempts MJPEG decode, so
smaller buffers only mean more (still microsecond-cheap) refills — they do **not**
raise underrun risk, which is governed by the producer feeding the ADPCM ring,
not by output buffer size. DVI is zero-IRQ and does not contend.

Rejected: keeping 128 ms buffers (unusable slapback); analog codec sidetone
(mics are not wired to the codec).

## 5. Components

### 5.1 `mic` module — `src/audio/mic.c`, `src/audio/mic.h`

Self-contained PDM capture → 16 kHz mono PCM.

- **Capture:** one PIO state machine (PIO0 SM1 — SM0 is I2S, pio1 is IR) drives
  ~1.024 MHz on `MIC_CLK` (GPIO28) and shifts in `MIC_SIG_1` (GPIO29). A
  free-running ring DMA streams raw PDM bytes into a RAM buffer. PIO+DMA (not
  GPIO-IRQ) so it survives usbmsc bulk transfers, per the Stage 5 IR lesson.
- **Decimation:** vendored ST OpenPDM filter (`/64` → 16 kHz mono), run by
  `mic_service()` from the core-0 player loop: drain available PDM bytes →
  filter → push PCM into a small SPSC mic-PCM ring. If profiling shows it steals
  decode time (frame-rate dip), it moves to core 1 — a tunable, not a redesign.
- **Gain:** integer mic gain applied at filter or mix time; `mic_set_gain(level)`.
- **API:**
  - `void mic_init(void)` — claim PIO SM + DMA, load program (no capture yet).
  - `void mic_start(void)` / `void mic_stop(void)` — assert/deassert MIC_PWR,
    start/stop PIO+DMA + ring.
  - `void mic_service(void)` — drain PDM → filter → mic-PCM ring (core 0 loop).
  - `uint32_t mic_read(int16_t *dst, uint32_t n)` — pull up to n PCM samples for
    the mixer; shortfall is the caller's to treat as silence.
  - `void mic_set_gain(int level)` / `int mic_gain(void)`.
  - `uint16_t mic_level(void)` — recent peak for the VU bar.

### 5.2 IO-expander mic power (minimal)

A tiny helper to set `MIC_PWR` (and `EXT_VREF` / `I2C_PULL` only if Gate M1
proves them necessary) on the IO-expander at I²C addr 0x23, over the codec's
existing I²C1 bus. Scope limited to what mic power needs — not a general expander
driver.

### 5.3 Audio-engine changes — `src/audio/audio.c`

- **Runtime buffer size:** keep the static 2048-sample buffers; add
  `active_buf_samples` (default 2048; 256 in karaoke). DMA `TRANS_COUNT` and
  `refill()` use it. Changed only inside the `audio_stream_start → go` path,
  which is already inside the DAC soft-mute bracket — no pop.
- **Mix hook in `refill()`:** when karaoke is active on a `SRC_STREAM` file,
  after decoding into `scratch[]`, pull `n` mic PCM samples and add with
  saturation: `scratch[i] = clamp16(scratch[i] + ((mic[i]*gain) >> shift))`.
  Cheap and IRQ-safe; PDM filtering stays out of the IRQ.
- **`audio_set_karaoke(bool)`** — set the karaoke flag and target buffer size;
  applied at the next stream prime (karaoke is toggled before a movie starts).

### 5.4 Player / home glue

- Karaoke flag in player state.
- Home `KARAOKE MODE` entry toggles the flag and shows `ON`/`OFF`.
- On movie start with karaoke on: `mic_start()`, `audio_set_karaoke(true)`.
- During playback: `UP`/`DOWN` → `mic_set_gain(±)` + show mic OSD bar.
- `HOME`: `mic_stop()`, `audio_set_karaoke(false)`, clear flag, restore 2048.
- Speaker/headphone (SLEEP) and STAR/output behavior unchanged.

### 5.5 OSD

Mic level + mic-volume bar via existing `src/player/osd.c` patterns,
**LCD-only** — consistent with the current OSD; DVI OSD stays deferred.

### 5.6 Vendoring

Bring `OpenPDMFilter.c/.h` (ST, Apache-2.0) and a PDM PIO program from
`experiments/fw2ref/rmpLib` into the tree, attributed like other vendored code
(`third_party/` or `src/audio/` as fits the build).

## 6. Data flow

```
PDM mic (GPIO29) --PIO0 SM1--> ring DMA --> raw PDM bytes (RAM ring)
   --mic_service() [core 0]--> OpenPDM /64 filter --> 16 kHz PCM --> mic-PCM SPSC ring
   --mic_read() [DMA IRQ refill]--> + movie PCM (scratch[]) --clamp--> I2S buffer --> DAC --> speaker/HP
```

Movie audio path (ADPCM ring → decode → `scratch[]`) is unchanged up to the mix
point inside `refill()`.

## 7. Testing

**Host tests** (pure functions, like `home_ui.c`):
- mix + saturation math (`clamp16(movie + mic*gain>>shift)`),
- gain-level → shift/scale mapping,
- VU/peak computation,
- mic-PCM SPSC ring (single-producer/single-consumer correctness).

**On-device gates:**
- **M1 — mic signal:** capture PDM, filter, print RMS over RTT. Determines
  whether `MIC_PWR` (and VREF/pull) must be asserted. First hardware step.
- **M2 — latency/load:** 256-sample buffers give acceptable monitoring latency
  with no underruns under simultaneous decode + USB streaming + DVI.
- **M3 — full karaoke:** sing over a movie; `UP`/`DOWN` gain + OSD; `HOME` exit;
  no pops on buffer-size switch; speaker and headphone (SLEEP) both intact.

## 8. Risks / deferred

- **Pop on buffer-size switch** — mitigated by the existing DAC soft-mute bracket
  around stream start/stop.
- **PDM-filter CPU cost** on core 0 — movable to core 1 if it dips frame rate.
- **Clipping** when mic sums with loud movie audio — hard-clamped for now; an
  optional gentle movie-duck while the mic is hot is deferred.
- **Both mics** (sum GPIO29+GPIO30 for more pickup) — deferred; mic 1 only first.
- **DVI mic OSD** — deferred (OSD stays LCD-only).
- **Persisting the karaoke toggle / mic gain to flash** — deferred (RAM only).
