# Stage 3 design — audio playback + max-length clips

Date: 2026-06-11
Status: approved (design review with user); SHIPPED 2026-06-12 with amendments

> **AMENDMENTS (2026-06-12, from Gate A hardware debugging — see
> `docs/superpowers/findings/2026-06-12-stage3-audio.md` for the full story):**
> 1. DMA into the PIO FIFO is **32-bit with the sample duplicated into both
>    I2S slots** — RP2350 does not replicate 16-bit narrow writes the way the
>    RP2040-era vendor code assumes (§3's DMA_SIZE_16 is superseded).
> 2. The PIO divider is **locked to the MCLK divider** (clkdiv = 4 × PWM
>    ticks): actual fs = 264 MHz/16384 = **16,113 Hz** (not 16,051). The
>    independent-divider slip made the MCLK-direct DAC drop samples (buzz).
> 3. New module `src/platform/charger_bq25896.c`: the BQ25896's 5V boost rail
>    is SPKVDD and must be configured at boot (vendor startCharging parity).
> 4. Player validation is stricter than §4: `audio_rate` must equal the
>    engine's 16000, else video-only (off-speed playback rejected).
> 5. The packer prints duration/size/dropped-frames but not the per-stream
>    byte split §2 mentions — accepted as shipped.

## Goal

Add a synced mono audio track to the FWMV movie player on the FreeWili 2 display
processor (RP2350B @ 264 MHz), played through the NAU88C10 codec, and extend the
conversion toolchain so a clip is automatically packed to the longest duration
that fits the 15 MB flash movie region at a chosen video quality floor.

Decisions made with the user:

- Scope: audio **and** longer clips in this stage.
- Audio format: **IMA-ADPCM, 16 kHz, mono, 16-bit reconstruction** (~8 KB/s).
- Clip length: "as long as fits at good quality" — quality floor parameterized,
  default ffmpeg mjpeg `-q:v 10`; packer trims to the flash budget.

## Proven hardware recipe (source of all magic numbers)

Everything below is copied from firmware that already makes sound on the FW2
display processor (`freewili-firmware/freewilimain`, vendor tree):

- `Fw2Display.cpp:959-961` — codec bring-up is `obAudioCodec.pI2C = &obI2C;
  obAudioCodec.init(); obAudioCodec.readID();` on hardware **I2C1, GPIO 26
  (SDA) / GPIO 27 (SCL), 400 kHz**, device address **26** (0x1A).
- `rmpLib/rpAudioCodecnau88c10.cpp` — full register init sequence (I2S 16-bit
  slave, speaker out, reg `0x45 = 0x0005` 5V-speaker override). The example
  configures 8 kHz (reg `0x07 = 0x000a`); we set the 16 kHz filter value
  instead. Codec runs MCLK-direct (reg `0x06 = 0x0000`, PLL unused); registers
  are 7-bit address + 9-bit data packed as `reg<<1 | data[8]`, `data[7:0]`.
- `rmpLib/rpI2S.cpp` — 8-instruction PIO I2S program (`audio_i2s_program_instructions`),
  out 1 data pin, 2 sideset pins (LRCK = base, BCLK = base+1), 16 bits per
  channel, autopull at 32. Clock divider is **integer-only** (fractional removed
  for jitter): `divider = clk_sys * 4 / fs; clkdiv_int = divider >> 8`.
  Two DMA channels chained to each other (ping-pong), 16-bit transfers,
  DREQ = PIO TX.
- `Fw2Display.cpp:985-988` — wiring on this board:
  `initI2S(SPK_DIN, SPK_LRCK, pio0, sm1, ...)` and **MCLK from PWM**:
  `Generate(2048000.0, 50.0)` = 256 × 8 kHz at 50 % duty.
- `FW2Display_pin_definitions.h` — pins: **data = GPIO 5 (SPK_DIN), LRCK =
  GPIO 6, BCLK = GPIO 7, MCLK = GPIO 22 (SPK_MCLK)**. (GPIO 4 SPK_DOUT is the
  codec's output back to the chip; unused here.)

Scaled values for this design: fs = 16000 Hz → **MCLK = 4.096 MHz PWM, 50 %
duty**; codec reg `0x07` set to the 16 kHz SMPLR value `0x0006` (SMPLR bits
`011`; the vendor 8 kHz value `0x000a` is SMPLR `101` — verify against the
NAU88C10 datasheet at Gate A). With the integer-only
divider at 264 MHz the true fs lands ~0.3 % off nominal — harmless for pitch,
fatal for timer-based A/V sync over minutes, hence audio-master pacing (§4).

## 1. FWMV format extension

Header version stays 1; struct stays exactly 64 bytes (static assert
unchanged). Carve four fields out of `reserved[]`, valid when
`flags & FWMV_FLAG_AUDIO`:

| field           | type | meaning                          |
|-----------------|------|----------------------------------|
| `audio_codec`   | u16  | 1 = IMA-ADPCM mono               |
| `audio_rate`    | u16  | sample rate, Hz (16000)          |
| `audio_size`    | u32  | audio blob size in bytes         |
| `audio_samples` | u32  | total PCM sample count           |

Audio blob lives at `audio_offset` (field already existed), after the video
data. Format: **headerless IMA-ADPCM nibble stream**, low nibble first,
initial predictor 0 / step index 0. No block headers: playback never seeks,
only restarts from 0 on loop, so the decoder simply resets its state.
Old players ignore the flag — video-only behavior unchanged.

## 2. Conversion toolchain ("as long as fits")

- `tools/convert.ps1`: encode the **full source** as JPEG frames at `-Quality`
  (default 10) and extract the full audio track as 16 kHz mono s16le PCM
  (`ffmpeg -ac 1 -ar 16000 -f s16le`); pass both to the packer. Duration is no
  longer a manual input; the script reports the achieved duration.
- `tools/pack_fwmv.py`: new args `--audio <pcm>`, `--audio-rate`,
  `--max-bytes` (default 15728640). Budget fit: walk frames in order,
  accumulating header + index table + video bytes + ADPCM bytes for the
  matching duration (`ceil(n_frames / fps * rate) / 2` data bytes); stop at the
  last whole frame that fits. Trim audio to exactly `n_frames / fps` seconds,
  ADPCM-encode, write blob, set header fields + flag. Print duration and byte
  split (video/audio/index).
- `tools/adpcm.py`: IMA-ADPCM encoder **and** decoder (shared step tables) used
  by the packer and by tests.
- Tests (`tests/test_fwmv_pack.py` extended): encode→decode round-trip SNR
  threshold on a sine sweep; header field correctness; budget-trim edge cases
  (audio+video exactly at / one frame over the limit; no-audio path
  regression).

## 3. Firmware audio module (`src/audio/`)

Plain C, mirroring the proven recipe.

- **`codec_nau88c10.c/h`** — `i2c1` init on GPIO 26/27 @ 400 kHz; register
  sequence from the vendor driver with reg `0x07` at 16 kHz; DIAG-gated
  register dump (the `readID()` equivalent) for bring-up.
- **`audio_i2s.c/h`** — vendored PIO program on **PIO0 SM0**; data GPIO 5,
  sideset base GPIO 6 (LRCK), GPIO 7 (BCLK); integer-only divider per the
  reference; **MCLK = PWM GPIO 22 @ 4.096 MHz 50 %** started before codec
  init. Two chained DMA channels (ping-pong), DMA_SIZE_16 into the PIO TX
  FIFO. Refill in a `DMA_IRQ_0` handler: ADPCM-decode the next buffer
  (2 × 2048 samples = 8 KB SRAM total, 128 ms per buffer) straight from the
  flash-mapped blob. The display driver claims one DMA channel dynamically and
  uses no PIO and no DMA IRQ, so there is no resource conflict.
- **`adpcm.c/h`** — standard IMA step-table decoder, explicit state struct,
  `adpcm_decode(state, src_nibbles, dst, n)`.
- **Public API (`audio.h`)**: `audio_init()` (codec + PIO + MCLK + DMA),
  `audio_start(blob, hdr)`, `audio_restart()` (loop wrap: reset decoder state
  and counters, restart DMA), `audio_samples_played()`, `audio_underruns()`.
  `audio_samples_played()` = samples submitted at last IRQ minus the active
  DMA channel's remaining transfer count — sample-accurate, not
  buffer-quantized.
- Volume: codec register defaults from the proven sequence (full scale, DAC
  vol `0x0b/0x0c` as vendored). A compile-time `AUDIO_GAIN_SHIFT` attenuation
  hook in the decoder, default 0.

## 4. Player integration & A/V sync

When `FWMV_FLAG_AUDIO` is set (and codec/rate are supported), **audio is the
master clock**: after decoding frame *i* the player waits until
`audio_samples_played() >= (i+1) * audio_rate * fps_den / fps_num`
(64-bit math), instead of `sleep_until`. On loop wrap call `audio_restart()`.
Files without audio keep the existing timer pacing untouched. The per-second
DIAG line gains the underrun counter. `player_init` validates the audio header
fields (codec known, rate non-zero, blob in bounds) and falls back to
video-only on mismatch.

## 5. Hardware verification gates

RTT/SWD workflow as usual (no UART).

1. **Gate A — beep**: generated sine through codec + PIO + MCLK + DMA, before
   any container work. Proves the entire hardware path.
2. **Gate B — music only**: ADPCM track from a flashed FWMV, video disabled.
   Listen for artifacts; underruns must be 0.
3. **Gate C — full A/V**: full-length q10 clip; 15 fps stats hold at 264 MHz;
   underruns 0; lip-sync by eye over a full loop. Record achieved duration.

Findings note per gate in `docs/superpowers/findings/`.

## Error handling

- Bad/unknown audio header fields → DIAG + video-only fallback (never halt).
- DMA underrun (IRQ refill not ready) → count it, output silence buffer,
  keep running; counter surfaces in the per-second DIAG line.
- Codec I2C write failure during init → DIAG the failing register, continue
  video-only.

## Risks

- Audio path risk is low — every number comes from firmware that makes sound
  on this exact board.
- DMA IRQ latency vs long JPEG strips: covered by 128 ms of buffering;
  underrun counter verifies.
- XIP flash contention (decoder + IRQ ADPCM reads): ~8 KB/s extra flash
  traffic, negligible vs the MJPEG stream.
- Full-song quality at q10 is an estimate (~45–90 s was the q-range
  discussion; full 3:33 likely needs lower res/quality). The packer makes the
  trade explicit by reporting achieved duration; the quality floor is a knob.
