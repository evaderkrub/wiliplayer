# Stage 3 Audio + Max-Length Clips Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Synced mono audio (NAU88C10 codec, IMA-ADPCM 16 kHz) for the FWMV movie player, plus a converter that auto-fits the longest clip into the 15 MB flash movie region.

**Architecture:** A plain-C `src/audio/` module mirrors the proven FW2 recipe (PIO I2S on GPIO 5/6/7, MCLK via PWM on GPIO 22, codec on I2C1 @ addr 26) with ping-pong DMA refilled from a `DMA_IRQ_0` handler that ADPCM-decodes straight from the flash-mapped blob. The player paces video off `audio_samples_played()` (audio-master sync). The Python packer gains an ADPCM encoder and a byte-budget trimmer.

**Tech Stack:** Pico SDK 2.2.0 (PIO, DMA, PWM, I2C), RP2350B @ 264 MHz, Python 3.12 + pytest, ffmpeg, PowerShell tooling.

**Spec:** `docs/superpowers/specs/2026-06-11-stage3-audio-design.md`

**Build/flash/debug (no UART — RTT only):**
- Build: `powershell -File tools/build.ps1` (add `-Clean` after CMake changes)
- Flash firmware: `powershell -File tools/flash.ps1`
- Flash movie: `powershell -File tools/flash_movie.ps1`
- RTT capture: `powershell -File tools/rtt.ps1 -Seconds 10`
- Python tests: `python -m pytest tests/ -v` (run from repo root)

**Hardware gates need the user.** The executor cannot hear the speaker. Every gate task says exactly what to ask the user to confirm.

---

## Task 1: Firmware ADPCM decoder (`src/audio/adpcm.c`)

Standard IMA-ADPCM step-table decoder. Headerless nibble stream, **low nibble first**, initial predictor 0 / step index 0. The Python encoder (Task 7) mirrors this integer math exactly — if you change one, change both.

**Files:**
- Create: `src/audio/adpcm.h`
- Create: `src/audio/adpcm.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write `src/audio/adpcm.h`**

```c
// src/audio/adpcm.h — IMA-ADPCM (mono, 4-bit) streaming decoder.
// Stream format (matches tools/adpcm.py): headerless nibble stream, LOW nibble
// first, initial predictor 0 / step index 0. No block headers — playback only
// ever restarts from 0 (loop), so state just resets.
#ifndef ADPCM_H
#define ADPCM_H
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    const uint8_t *src;
    uint32_t size;       // bytes
    uint32_t pos;        // byte cursor
    bool high;           // next nibble is the high one of src[pos]
    int32_t predictor;
    int32_t step_index;
} adpcm_dec_t;

void adpcm_dec_init(adpcm_dec_t *d, const uint8_t *src, uint32_t size);

// Decode up to n samples into dst. Returns the number decoded (< n only when
// the stream is exhausted).
uint32_t adpcm_decode(adpcm_dec_t *d, int16_t *dst, uint32_t n);

#endif
```

- [ ] **Step 2: Write `src/audio/adpcm.c`**

```c
// src/audio/adpcm.c — IMA-ADPCM decoder. Integer math must stay identical to
// tools/adpcm.py (the encoder side); the pytest round-trip there is the test.
#include "audio/adpcm.h"

static const uint16_t step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499,
    2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
};
static const int8_t index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8,
};

void adpcm_dec_init(adpcm_dec_t *d, const uint8_t *src, uint32_t size) {
    d->src = src;
    d->size = size;
    d->pos = 0;
    d->high = false;
    d->predictor = 0;
    d->step_index = 0;
}

uint32_t adpcm_decode(adpcm_dec_t *d, int16_t *dst, uint32_t n) {
    uint32_t out = 0;
    while (out < n && d->pos < d->size) {
        uint8_t nib = d->high ? (uint8_t)(d->src[d->pos] >> 4)
                              : (uint8_t)(d->src[d->pos] & 0xF);
        if (d->high) d->pos++;
        d->high = !d->high;

        int32_t step = step_table[d->step_index];
        int32_t diff = step >> 3;
        if (nib & 1) diff += step >> 2;
        if (nib & 2) diff += step >> 1;
        if (nib & 4) diff += step;
        if (nib & 8) d->predictor -= diff;
        else         d->predictor += diff;
        if (d->predictor > 32767)  d->predictor = 32767;
        if (d->predictor < -32768) d->predictor = -32768;

        d->step_index += index_table[nib];
        if (d->step_index < 0)  d->step_index = 0;
        if (d->step_index > 88) d->step_index = 88;

        dst[out++] = (int16_t)d->predictor;
    }
    return out;
}
```

- [ ] **Step 3: Add to `CMakeLists.txt`**

In the `add_executable(movieplayer ...)` list, after `src/player/player.c`, add:

```cmake
    src/audio/adpcm.c
```

- [ ] **Step 4: Build**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2`

- [ ] **Step 5: Commit**

```bash
git add src/audio/adpcm.h src/audio/adpcm.c CMakeLists.txt
git commit -m "feat: IMA-ADPCM streaming decoder for audio playback"
```

---

## Task 2: Codec driver (`src/audio/codec_nau88c10.c`) + audio pins in board.h

Register sequence vendored from `freewili-firmware/freewilimain/rmpLib/rpAudioCodecnau88c10.cpp` (proven on this board), with one change: reg `0x07` = 16 kHz instead of 8 kHz.

**Files:**
- Create: `src/audio/codec_nau88c10.h`
- Create: `src/audio/codec_nau88c10.c`
- Modify: `src/platform/board.h` (add audio pins)
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Add audio pins to `src/platform/board.h`**

After the `// --- Bus hygiene ---` block, add:

```c
// --- Audio (NAU88C10 codec; pins from FW2Display_pin_definitions.h) ---
#define PIN_AUDIO_DATA 5    // SPK_DIN: I2S data into the codec (PIO out)
#define PIN_AUDIO_LRCK 6    // SPK_LRCK: I2S word clock (PIO sideset bit 0)
#define PIN_AUDIO_BCLK 7    // SPK_BCLK: I2S bit clock (PIO sideset bit 1)
#define PIN_AUDIO_MCLK 22   // SPK_MCLK: 256*fs square wave from PWM
#define PIN_I2C1_SDA   26   // codec control bus (I2C1)
#define PIN_I2C1_SCL   27
```

- [ ] **Step 2: Write `src/audio/codec_nau88c10.h`**

```c
// src/audio/codec_nau88c10.h — NAU88C10 codec bring-up over I2C1.
#ifndef CODEC_NAU88C10_H
#define CODEC_NAU88C10_H

// Init I2C1 (GPIO 26/27, 400 kHz) and write the full register sequence:
// I2S 16-bit slave, MCLK-direct (no PLL), 16 kHz filters, mono speaker out.
// I2C failures DIAG the failing register and continue (video must still play).
void codec_nau88c10_init(void);

// Bring-up diagnostic (the vendor readID() equivalent): DIAG-dump registers
// 0x00..0x41. Proves the codec answers on the bus; reg 0x3F should read
// nonzero (silicon revision) on a live part.
void codec_nau88c10_dump(void);

#endif
```

- [ ] **Step 3: Write `src/audio/codec_nau88c10.c`**

```c
// src/audio/codec_nau88c10.c — register sequence vendored from the proven FW2
// driver (rpAudioCodecnau88c10.cpp). One change: reg 0x07 SMPLR = 16 kHz
// (vendor ran 8 kHz = 0x000a). Codec is an I2S slave clocked MCLK-direct
// (reg 0x06 = 0x0000): we must supply MCLK = 256*fs (PWM, see audio_i2s.c).
#include "audio/codec_nau88c10.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include "pico/stdlib.h"

#define CODEC_ADDR 26   // 0x1A, from the vendor driver

static void codec_write(uint8_t reg, uint16_t val) {
    // NAU88C10 register write: 7-bit register + 9-bit value packed as
    // byte0 = reg<<1 | val[8], byte1 = val[7:0] (vendor CODEC_IO_Write).
    uint8_t msg[2] = { (uint8_t)((reg << 1) | ((val >> 8) & 1)), (uint8_t)(val & 0xFF) };
    int rc = i2c_write_blocking(i2c1, CODEC_ADDR, msg, 2, false);
    if (rc != 2) DIAG("codec: i2c write reg 0x%02x failed (%d)\n", reg, rc);
}

void codec_nau88c10_init(void) {
    gpio_set_function(PIN_I2C1_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C1_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C1_SDA);
    gpio_pull_up(PIN_I2C1_SCL);
    i2c_init(i2c1, 400 * 1000);

    codec_write(0x00, 0x0000);   // software reset
    sleep_ms(10);
    // Power management
    codec_write(0x01, 0x015d);
    codec_write(0x02, 0x0015);
    codec_write(0x03, 0x00ED);
    // Audio control: I2S 16-bit, slave, MCLK direct
    codec_write(0x04, 0x0010);
    codec_write(0x05, 0x0000);
    codec_write(0x06, 0x0000);
    codec_write(0x07, 0x0006);   // SMPLR = 16 kHz (vendor 8 kHz was 0x000a)
    codec_write(0x08, 0x0000);
    codec_write(0x09, 0x0000);
    codec_write(0x0a, 0x0000);
    codec_write(0x0b, 0x00ff);   // DAC volume full scale
    codec_write(0x0c, 0x0000);
    codec_write(0x0d, 0x0000);
    codec_write(0x0e, 0x0108);
    codec_write(0x0f, 0x01ff);
    // Equalizer
    codec_write(0x12, 0x012c);
    codec_write(0x13, 0x002c);
    codec_write(0x14, 0x002c);
    codec_write(0x15, 0x002c);
    codec_write(0x16, 0x002c);
    // DAC limiter
    codec_write(0x18, 0x0032);
    codec_write(0x19, 0x0000);
    // Notch filter
    codec_write(0x1b, 0x0000);
    codec_write(0x1c, 0x0000);
    codec_write(0x1d, 0x0000);
    codec_write(0x1e, 0x0000);
    // ALC control
    codec_write(0x20, 0x0038);
    codec_write(0x21, 0x000b);
    codec_write(0x22, 0x0032);
    codec_write(0x23, 0x0000);
    // PLL (configured like the vendor but unused: reg 0x06 selects MCLK direct)
    codec_write(0x24, 0x0008);
    codec_write(0x25, 0x000c);
    codec_write(0x26, 0x0093);
    codec_write(0x27, 0x00e9);
    // Bypass
    codec_write(0x28, 0x0000);
    // Input/output mixer
    codec_write(0x2c, 0x0003);
    codec_write(0x2d, 0x0010);
    codec_write(0x2e, 0x0000);
    codec_write(0x2f, 0x0100);
    codec_write(0x30, 0x0000);
    codec_write(0x31, 0x0002);
    codec_write(0x32, 0x0001);
    codec_write(0x33, 0x0000);
    codec_write(0x34, 0x0040);
    codec_write(0x35, 0x0040);
    codec_write(0x36, 0x003F);   // speaker volume
    codec_write(0x37, 0x0040);
    codec_write(0x38, 0x0001);   // output: speaker
    codec_write(0x45, 0x0005);   // 5V speaker override (vendor: "should be automatic")

    DIAG("codec: nau88c10 init done (16 kHz, speaker)\n");
}

void codec_nau88c10_dump(void) {
    // Vendor readID(): register N is read by addressing byte N<<1 (9-bit regs).
    for (uint8_t reg = 0; reg <= 0x41; reg++) {
        uint8_t addr_byte = (uint8_t)(reg << 1);
        uint8_t val[2] = { 0, 0 };
        int rc = i2c_write_blocking(i2c1, CODEC_ADDR, &addr_byte, 1, true);
        if (rc == 1) rc = i2c_read_blocking(i2c1, CODEC_ADDR, val, 2, false);
        if (rc < 0) { DIAG("codec: dump read 0x%02x failed (%d)\n", reg, rc); return; }
        DIAG("codec: reg 0x%02x = 0x%03x\n", reg, (unsigned)((val[0] << 8) | val[1]));
    }
}
```

- [ ] **Step 4: Add `src/audio/codec_nau88c10.c` to `CMakeLists.txt`** (next to `adpcm.c`) and add `hardware_i2c` to `target_link_libraries`.

- [ ] **Step 5: Build**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`

- [ ] **Step 6: Commit**

```bash
git add src/audio/codec_nau88c10.h src/audio/codec_nau88c10.c src/platform/board.h CMakeLists.txt
git commit -m "feat: NAU88C10 codec init over I2C1 (16 kHz, speaker out)"
```

---

## Task 3: PIO I2S + MCLK (`src/audio/audio_i2s.c`)

The 8-instruction PIO program is vendored byte-for-byte from `rpI2S.cpp` (`audio_i2s_program_instructions`). It sends 16 bits per channel MSB-first, LRCK on sideset bit 0, BCLK on sideset bit 1, 2 PIO cycles per bit → PIO clock = 64 × fs. The clock divider is **integer-only** exactly like the reference (fraction dropped for jitter). MCLK is a PWM square wave at 256 × fs (the vendor's `Generate(2048000.0, 50.0)` scaled from 8 kHz to 16 kHz → 4.096 MHz nominal; at 264 MHz the closest integer wrap gives 4.125 MHz, same ~0.5 % class of error the vendor shipped with).

**Files:**
- Create: `src/audio/audio_i2s.h`
- Create: `src/audio/audio_i2s.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write `src/audio/audio_i2s.h`**

```c
// src/audio/audio_i2s.h — I2S output via PIO0 SM0 + MCLK via PWM.
#ifndef AUDIO_I2S_H
#define AUDIO_I2S_H
#include <stdint.h>
#include "hardware/pio.h"

// Load the I2S program (PIO0 SM0), configure pins/divider for sample_rate,
// start the MCLK PWM (256*fs), and enable the state machine. The SM stalls
// (clocks freeze) whenever the TX FIFO is empty — harmless.
void audio_i2s_init(uint32_t sample_rate);

// DMA plumbing: destination register and DREQ for the I2S TX FIFO.
volatile void *audio_i2s_txf(void);
uint audio_i2s_dreq(void);

#endif
```

- [ ] **Step 2: Write `src/audio/audio_i2s.c`**

```c
// src/audio/audio_i2s.c — vendored from the proven FW2 rpI2S.cpp recipe.
#include "audio/audio_i2s.h"
#include "platform/board.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

#define I2S_PIO pio0
#define I2S_SM  0

// 16 bits/channel I2S: out 1 data pin, sideset bit0 = LRCK, bit1 = BCLK,
// MSB first, autopull at 32. Two PIO cycles per bit -> PIO clock = 64 * fs.
// Vendored from rpI2S.cpp audio_i2s_program_instructions (jmp targets are
// program-relative; pio_add_program relocates them at load).
static const uint16_t i2s_instructions[] = {
    0x6801, //  0: out pins,1  side 1
    0x1840, //  1: jmp x--,0   side 3
    0x6001, //  2: out pins,1  side 0
    0xf02e, //  3: set x,14    side 2
    0x6001, //  4: out pins,1  side 0
    0x1044, //  5: jmp x--,4   side 2
    0x6801, //  6: out pins,1  side 1
    0xf82e, //  7: set x,14    side 3
};
static const struct pio_program i2s_program = {
    .instructions = i2s_instructions,
    .length = 8,
    .origin = -1,
};
#define I2S_ENTRY 7   // entry point: the final "set x,14" seeds the bit loop

void audio_i2s_init(uint32_t sample_rate) {
    // MCLK: PWM square wave at 256*fs, 50% duty (codec is MCLK-direct).
    // 264 MHz / 64 = 4.125 MHz vs 4.096 MHz nominal — same error class the
    // proven vendor setup runs with; the codec only uses MCLK internally.
    gpio_set_function(PIN_AUDIO_MCLK, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_AUDIO_MCLK);
    uint32_t ticks = clock_get_hz(clk_sys) / (256u * sample_rate);
    pwm_set_wrap(slice, ticks - 1);
    pwm_set_gpio_level(PIN_AUDIO_MCLK, ticks / 2);
    pwm_set_enabled(slice, true);

    uint offset = pio_add_program(I2S_PIO, &i2s_program);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + 7);
    sm_config_set_sideset(&c, 2, false, false);
    sm_config_set_out_pins(&c, PIN_AUDIO_DATA, 1);
    sm_config_set_sideset_pins(&c, PIN_AUDIO_LRCK);  // bit0=LRCK(6), bit1=BCLK(7)
    sm_config_set_out_shift(&c, false, true, 32);    // MSB first, autopull 32

    pio_gpio_init(I2S_PIO, PIN_AUDIO_DATA);
    pio_gpio_init(I2S_PIO, PIN_AUDIO_LRCK);
    pio_gpio_init(I2S_PIO, PIN_AUDIO_BCLK);
    pio_sm_init(I2S_PIO, I2S_SM, offset, &c);
    uint pin_mask = (1u << PIN_AUDIO_DATA) | (3u << PIN_AUDIO_LRCK);
    pio_sm_set_pindirs_with_mask(I2S_PIO, I2S_SM, pin_mask, pin_mask);
    pio_sm_set_pins(I2S_PIO, I2S_SM, 0);

    // Integer-only divider exactly like the proven reference (update_pio_frequency:
    // fraction dropped for jitter). divider/256 = clk_sys / (64 * fs).
    uint32_t divider = clock_get_hz(clk_sys) * 4 / sample_rate;
    pio_sm_set_clkdiv_int_frac(I2S_PIO, I2S_SM, divider >> 8, 0);

    pio_sm_exec(I2S_PIO, I2S_SM, pio_encode_jmp(offset + I2S_ENTRY));
    pio_sm_set_enabled(I2S_PIO, I2S_SM, true);
}

volatile void *audio_i2s_txf(void) {
    return (volatile void *)&I2S_PIO->txf[I2S_SM];
}

uint audio_i2s_dreq(void) {
    return pio_get_dreq(I2S_PIO, I2S_SM, true);
}
```

- [ ] **Step 3: Add `src/audio/audio_i2s.c` to `CMakeLists.txt`** and add `hardware_pio` and `hardware_pwm` to `target_link_libraries`.

- [ ] **Step 4: Build**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`

- [ ] **Step 5: Commit**

```bash
git add src/audio/audio_i2s.h src/audio/audio_i2s.c CMakeLists.txt
git commit -m "feat: PIO I2S output + PWM MCLK (vendored proven FW2 recipe)"
```

---

## Task 4: Playback engine (`src/audio/audio.c`) — ping-pong DMA + IRQ refill

Two DMA channels chained to each other stream 16-bit samples into the PIO TX FIFO. **Narrow-write note:** the RP2350 bus replicates a 16-bit write across the 32-bit FIFO word, so one mono sample fills both I2S channels — this is how the vendor's mono playback works; don't "fix" it to 32-bit transfers. A `DMA_IRQ_0` handler refills the just-finished buffer (ADPCM decode or test tone). DMA `TRANS_COUNT` auto-reloads on retrigger; only the read address needs resetting (same as the vendor's `process()`).

**Files:**
- Create: `src/audio/audio.h`
- Create: `src/audio/audio.c`
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Write `src/audio/audio.h`**

```c
// src/audio/audio.h — audio playback engine (codec + I2S + DMA + decode).
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>
#include <stdbool.h>

#define AUDIO_SAMPLE_RATE 16000

// One-time bring-up: codec registers, PIO I2S + MCLK, DMA channels + IRQ.
// Call once after board_init(); safe with no audio track (engine stays idle).
void audio_init(void);

// Start the ADPCM track (flash-mapped blob). Returns immediately; playback
// runs entirely on DMA + IRQ.
void audio_start(const uint8_t *adpcm_data, uint32_t size, uint32_t total_samples);

// Restart the current track from sample 0 (loop wrap).
void audio_restart(void);

// Stop playback (DMA aborted; I2S clocks freeze on empty FIFO).
void audio_stop(void);

// Gate A diagnostic: endless test tone.
void audio_start_tone(uint32_t freq_hz);

// Samples handed to the I2S FIFO since (re)start — the playback master clock.
// Keeps advancing through end-of-track silence, so pacing waits never hang.
uint64_t audio_samples_played(void);

// Refill-too-late events since (re)start (0 = healthy).
uint32_t audio_underruns(void);

#endif
```

- [ ] **Step 2: Write `src/audio/audio.c`**

```c
// src/audio/audio.c — ping-pong DMA into the I2S PIO FIFO, refilled from the
// DMA_IRQ_0 handler. Sources: IMA-ADPCM track (flash-mapped) or a test tone.
#include "audio/audio.h"
#include "audio/audio_i2s.h"
#include "audio/adpcm.h"
#include "audio/codec_nau88c10.h"
#include "platform/diag.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include <string.h>

#define AUDIO_BUF_SAMPLES 2048   // per buffer: 128 ms at 16 kHz, 4 KB SRAM
#ifndef AUDIO_GAIN_SHIFT
#define AUDIO_GAIN_SHIFT 0       // compile-time attenuation: sample >> shift
#endif

typedef enum { SRC_NONE, SRC_TONE, SRC_ADPCM } audio_src_t;

static int16_t buf[2][AUDIO_BUF_SAMPLES];
static int dma_ch[2] = { -1, -1 };
static volatile audio_src_t src = SRC_NONE;
static volatile int cur;                  // buffer index the DMA is reading now
static volatile uint64_t samples_done;    // whole completed buffers, in samples
static volatile uint32_t underrun_count;

static adpcm_dec_t dec;
static const uint8_t *track;
static uint32_t track_size;

// Tone source: 32-entry sine, Q16 phase accumulator.
static const int16_t sine32[32] = {
    0, 2341, 4592, 6667, 8485, 9977, 11087, 11772,
    12000, 11772, 11087, 9977, 8485, 6667, 4592, 2341,
    0, -2341, -4592, -6667, -8485, -9977, -11087, -11772,
    -12000, -11772, -11087, -9977, -8485, -6667, -4592, -2341,
};
static uint32_t tone_phase, tone_step;

static void refill(int b) {
    int16_t *d = buf[b];
    switch (src) {
    case SRC_TONE:
        for (uint32_t i = 0; i < AUDIO_BUF_SAMPLES; i++) {
            d[i] = (int16_t)(sine32[(tone_phase >> 16) & 31] >> AUDIO_GAIN_SHIFT);
            tone_phase += tone_step;
        }
        break;
    case SRC_ADPCM: {
        uint32_t got = adpcm_decode(&dec, d, AUDIO_BUF_SAMPLES);
        // Track exhausted: pad with silence until the player loops + restarts.
        if (got < AUDIO_BUF_SAMPLES)
            memset(d + got, 0, (AUDIO_BUF_SAMPLES - got) * sizeof(int16_t));
#if AUDIO_GAIN_SHIFT > 0
        for (uint32_t i = 0; i < got; i++) d[i] >>= AUDIO_GAIN_SHIFT;
#endif
        break;
    }
    default:
        memset(d, 0, sizeof buf[0]);
        break;
    }
}

static void dma_irq0_handler(void) {
    for (int b = 0; b < 2; b++) {
        if (dma_channel_get_irq0_status(dma_ch[b])) {
            dma_channel_acknowledge_irq0(dma_ch[b]);
            cur = b ^ 1;                  // the chain already started the other one
            samples_done += AUDIO_BUF_SAMPLES;
            // TRANS_COUNT auto-reloads on the chained retrigger; only the read
            // address must be reset (vendor process() does exactly this).
            dma_channel_set_read_addr(dma_ch[b], buf[b], false);
            refill(b);
            // If the other channel ALSO finished while we were refilling, the
            // chain re-ran a stale buffer: that's an underrun.
            if (dma_channel_get_irq0_status(dma_ch[b ^ 1])) underrun_count++;
        }
    }
}

void audio_init(void) {
    codec_nau88c10_init();
    audio_i2s_init(AUDIO_SAMPLE_RATE);

    dma_ch[0] = dma_claim_unused_channel(true);
    dma_ch[1] = dma_claim_unused_channel(true);
    for (int b = 0; b < 2; b++) {
        dma_channel_config c = dma_channel_get_default_config(dma_ch[b]);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
        channel_config_set_dreq(&c, audio_i2s_dreq());
        channel_config_set_chain_to(&c, dma_ch[b ^ 1]);
        dma_channel_configure(dma_ch[b], &c, audio_i2s_txf(), buf[b],
                              AUDIO_BUF_SAMPLES, false);
        dma_channel_set_irq0_enabled(dma_ch[b], true);
    }
    // The display driver claims a DMA channel but uses no DMA interrupt, so
    // the exclusive handler is safe.
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq0_handler);
    irq_set_enabled(DMA_IRQ_0, true);
    DIAG("audio: init done (fs=%u, buf=2x%u samples)\n",
         (unsigned)AUDIO_SAMPLE_RATE, (unsigned)AUDIO_BUF_SAMPLES);
}

void audio_stop(void) {
    irq_set_enabled(DMA_IRQ_0, false);
    src = SRC_NONE;
    dma_channel_abort(dma_ch[0]);
    dma_channel_abort(dma_ch[1]);
    dma_channel_acknowledge_irq0(dma_ch[0]);
    dma_channel_acknowledge_irq0(dma_ch[1]);
    irq_set_enabled(DMA_IRQ_0, true);
}

static void prime_and_go(void) {
    refill(0);
    refill(1);
    cur = 0;
    samples_done = 0;
    underrun_count = 0;
    dma_channel_set_read_addr(dma_ch[0], buf[0], false);
    dma_channel_set_read_addr(dma_ch[1], buf[1], false);
    dma_channel_start(dma_ch[0]);
}

void audio_start(const uint8_t *adpcm_data, uint32_t size, uint32_t total_samples) {
    (void)total_samples;   // counter free-runs past the end; player never waits on it
    audio_stop();
    track = adpcm_data;
    track_size = size;
    adpcm_dec_init(&dec, track, track_size);
    src = SRC_ADPCM;
    prime_and_go();
}

void audio_restart(void) {
    audio_stop();
    adpcm_dec_init(&dec, track, track_size);
    src = SRC_ADPCM;
    prime_and_go();
}

void audio_start_tone(uint32_t freq_hz) {
    audio_stop();
    tone_phase = 0;
    tone_step = (uint32_t)(((uint64_t)freq_hz << 16) * 32 / AUDIO_SAMPLE_RATE);
    src = SRC_TONE;
    prime_and_go();
}

uint64_t audio_samples_played(void) {
    uint32_t save = save_and_disable_interrupts();
    uint64_t done = samples_done;
    uint32_t remaining = dma_channel_hw_addr(dma_ch[cur])->transfer_count;
    restore_interrupts(save);
    return done + (AUDIO_BUF_SAMPLES - remaining);
}

uint32_t audio_underruns(void) {
    return underrun_count;
}
```

- [ ] **Step 3: Add `src/audio/audio.c` to `CMakeLists.txt`**. The `add_executable` block should now contain all four audio sources; `target_link_libraries` should now include `hardware_i2c`, `hardware_pio`, `hardware_pwm` (added in Tasks 2-3) alongside the existing libs.

- [ ] **Step 4: Build**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`

- [ ] **Step 5: Commit**

```bash
git add src/audio/audio.h src/audio/audio.c CMakeLists.txt
git commit -m "feat: audio engine - ping-pong DMA into I2S, IRQ refill, tone + ADPCM sources"
```

---

## Task 5: Gate A — boot beep on hardware

**Files:**
- Modify: `src/main.c`

- [ ] **Step 1: Add the beep to `src/main.c`**

Add includes + define near the top (after the existing includes):

```c
#include "audio/audio.h"

#define BOOT_BEEP 1   // Gate A diagnostic: 2 s of 440 Hz at boot. Set 0 to silence.
```

In `main()`, right after `st7796_init();`:

```c
    audio_init();
#if BOOT_BEEP
    DIAG("boot beep (gate A)\n");
    audio_start_tone(440);
    sleep_ms(2000);
    audio_stop();
#endif
```

- [ ] **Step 2: Build + flash**

Run: `powershell -File tools/build.ps1`
Run: `powershell -File tools/flash.ps1`
Expected: `Flashed + reset via OpenOCD`

- [ ] **Step 3: Capture RTT**

Run: `powershell -File tools/rtt.ps1 -Seconds 8`
Expected lines: `codec: nau88c10 init done (16 kHz, speaker)`, `audio: init done (fs=16000, buf=2x2048 samples)`, `boot beep (gate A)` — and no `codec: i2c write reg ... failed` lines. (I2C failures here mean wrong bus/address/pulls — stop and debug before proceeding. First debug step: call `codec_nau88c10_dump()` after init and re-check RTT — a live codec echoes back the written values and reg 0x3F reads nonzero.)

- [ ] **Step 4: ASK THE USER (blocking):** "Gate A: did you hear a ~2-second steady beep from the speaker right after reset? (Re-run tools/flash.ps1 to repeat it.)" Do not proceed until the user confirms. If no sound but RTT is clean, debug order: MCLK present (scope GPIO 22), BCLK/LRCK toggling (GPIO 7/6), codec reg 0x07 value, speaker enable regs 0x36/0x38/0x45.

- [ ] **Step 5: Commit**

```bash
git add src/main.c
git commit -m "feat: audio bring-up + Gate A boot beep (codec+PIO+MCLK+DMA verified on hardware)"
```

---

## Task 6: FWMV header — audio fields (Python + C, TDD)

**Files:**
- Modify: `tools/fwmv_format.py`
- Modify: `src/video/fwmv.h`
- Test: `tests/test_fwmv_pack.py`

- [ ] **Step 1: Write the failing tests** (append to `tests/test_fwmv_pack.py`)

```python
def test_header_audio_fields_roundtrip():
    h = F.pack_header(version=1, flags=F.FLAG_AUDIO, codec=1, width=480, height=270,
                      fps_num=15, fps_den=1, frame_count=10, index_offset=64,
                      data_offset=144, audio_offset=5000,
                      audio_codec=F.AUDIO_IMA_ADPCM, audio_rate=16000,
                      audio_size=1234, audio_samples=2468)
    assert len(h) == 64
    d = F.parse_header(h)
    assert d["audio_codec"] == F.AUDIO_IMA_ADPCM
    assert d["audio_rate"] == 16000
    assert d["audio_size"] == 1234
    assert d["audio_samples"] == 2468


def test_header_audio_fields_default_zero():
    h = F.pack_header(version=1, flags=0, codec=1, width=480, height=270,
                      fps_num=15, fps_den=1, frame_count=1, index_offset=64,
                      data_offset=72, audio_offset=0)
    d = F.parse_header(h)
    assert d["audio_codec"] == 0 and d["audio_rate"] == 0
    assert d["audio_size"] == 0 and d["audio_samples"] == 0


def test_c_header_has_audio_fields():
    c = (pathlib.Path(__file__).parent.parent / "src" / "video" / "fwmv.h").read_text()
    assert re.search(r'FWMV_AUDIO_IMA_ADPCM\s+1\b', c)
    for field in ["audio_codec", "audio_rate", "audio_size", "audio_samples"]:
        assert field in c, f"fwmv.h missing {field}"
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `python -m pytest tests/test_fwmv_pack.py -v`
Expected: 3 new tests FAIL (`AUDIO_IMA_ADPCM` not defined / unexpected kwarg), 4 old tests PASS.

- [ ] **Step 3: Update `tools/fwmv_format.py`**

Add after `FLAG_AUDIO`:

```python
AUDIO_IMA_ADPCM = 1
```

Replace the struct-layout block (from the `# 4s magic...` comment through the `assert`) with:

```python
# 4s magic, then little-endian fields, padded to 64 bytes.
#  version u16, flags u16, codec u16, width u16, height u16,
#  fps_num u16, fps_den u16, frame_count u32,
#  index_offset u32, data_offset u32, audio_offset u32,
#  audio_codec u16, audio_rate u16, audio_size u32, audio_samples u32
_base = struct.calcsize("<4sHHHHHHHIIIIHHII")   # = 46
_remaining = HEADER_SIZE - _base                # = 18
_pad_words = _remaining // 4                    # = 4
_pad_leftover = _remaining % 4                  # = 2

HEADER_STRUCT = "<4sHHHHHHHIIIIHHII" + ("I" * _pad_words) + ("x" * _pad_leftover)

assert struct.calcsize(HEADER_STRUCT) == HEADER_SIZE, (
    f"HEADER_STRUCT size is {struct.calcsize(HEADER_STRUCT)}, expected {HEADER_SIZE}"
)
```

Replace `pack_header` and `parse_header` with:

```python
def pack_header(*, version, flags, codec, width, height, fps_num, fps_den,
                frame_count, index_offset, data_offset, audio_offset,
                audio_codec=0, audio_rate=0, audio_size=0, audio_samples=0):
    pad = [0] * _pad_words
    return struct.pack(HEADER_STRUCT, MAGIC, version, flags, codec, width, height,
                       fps_num, fps_den, frame_count, index_offset, data_offset,
                       audio_offset, audio_codec, audio_rate, audio_size,
                       audio_samples, *pad)


def parse_header(buf):
    vals = struct.unpack(HEADER_STRUCT, buf[:HEADER_SIZE])
    keys = ["magic", "version", "flags", "codec", "width", "height", "fps_num", "fps_den",
            "frame_count", "index_offset", "data_offset", "audio_offset",
            "audio_codec", "audio_rate", "audio_size", "audio_samples"]
    return dict(zip(keys, vals[:16]))
```

- [ ] **Step 4: Update `src/video/fwmv.h`**

Add after `#define FWMV_FLAG_AUDIO (1u << 0)`:

```c
#define FWMV_AUDIO_IMA_ADPCM 1
```

Replace the `audio_offset` + `reserved` struct lines with:

```c
    uint32_t audio_offset;  // 0 if none
    uint16_t audio_codec;   // FWMV_AUDIO_* (valid when FWMV_FLAG_AUDIO set)
    uint16_t audio_rate;    // sample rate, Hz
    uint32_t audio_size;    // audio blob bytes at audio_offset
    uint32_t audio_samples; // total PCM sample count
    uint8_t  reserved[FWMV_HEADER_SIZE - 4 - 2*7 - 4*4 - 12];
```

(The `_Static_assert(sizeof == 64)` already in the file will catch any slip.)

- [ ] **Step 5: Run tests + build firmware**

Run: `python -m pytest tests/test_fwmv_pack.py -v` — Expected: ALL PASS.
Run: `powershell -File tools/build.ps1` — Expected: `Build OK` (static assert proves the C layout).

- [ ] **Step 6: Commit**

```bash
git add tools/fwmv_format.py src/video/fwmv.h tests/test_fwmv_pack.py
git commit -m "feat: FWMV header audio fields (codec/rate/size/samples) in Python and C"
```

---

## Task 7: Python IMA-ADPCM codec (`tools/adpcm.py`, TDD)

Mirror of `src/audio/adpcm.c` — same tables, same integer math, low nibble first.

**Files:**
- Create: `tools/adpcm.py`
- Test: `tests/test_fwmv_pack.py`

- [ ] **Step 1: Write the failing tests** (append to `tests/test_fwmv_pack.py`)

```python
def test_adpcm_roundtrip_sine_snr():
    import math
    from tools import adpcm
    n = 8000
    pcm = [int(8000 * math.sin(2 * math.pi * 440 * i / 16000)) for i in range(n)]
    enc = adpcm.encode(pcm)
    assert len(enc) == (n + 1) // 2          # 4 bits per sample, low nibble first
    dec = adpcm.decode(enc, n)
    assert len(dec) == n
    sig = sum(s * s for s in pcm)
    err = sum((s - d) ** 2 for s, d in zip(pcm, dec))
    snr_db = 10 * math.log10(sig / err)
    assert snr_db > 20, f"ADPCM SNR too low: {snr_db:.1f} dB"


def test_adpcm_silence_stays_quiet():
    from tools import adpcm
    dec = adpcm.decode(adpcm.encode([0] * 100), 100)
    assert all(abs(s) <= 2 for s in dec)


def test_adpcm_decode_stops_at_data_end():
    from tools import adpcm
    enc = adpcm.encode([100] * 10)           # 5 bytes
    assert len(adpcm.decode(enc, 999)) == 10
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `python -m pytest tests/test_fwmv_pack.py -k adpcm -v`
Expected: FAIL with `ModuleNotFoundError: No module named 'tools.adpcm'`

- [ ] **Step 3: Write `tools/adpcm.py`**

```python
# tools/adpcm.py - IMA-ADPCM (mono, 4-bit) encoder/decoder.
# Stream format (mirror of src/audio/adpcm.c - change both or neither):
# headerless nibble stream, LOW nibble first, initial predictor 0 / step index 0.

STEP_TABLE = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499,
    2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
]
INDEX_TABLE = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]


def _step(predictor, step_index, nibble):
    """Shared decoder-side state update; integer math mirrors adpcm.c exactly."""
    step = STEP_TABLE[step_index]
    diff = step >> 3
    if nibble & 1:
        diff += step >> 2
    if nibble & 2:
        diff += step >> 1
    if nibble & 4:
        diff += step
    predictor = predictor - diff if (nibble & 8) else predictor + diff
    predictor = max(-32768, min(32767, predictor))
    step_index = max(0, min(88, step_index + INDEX_TABLE[nibble]))
    return predictor, step_index


def encode(pcm):
    """pcm: iterable of int16 -> ADPCM bytes (low nibble first)."""
    predictor, step_index = 0, 0
    out = bytearray()
    low = True
    for sample in pcm:
        delta = sample - predictor
        nib = 8 if delta < 0 else 0
        if delta < 0:
            delta = -delta
        step = STEP_TABLE[step_index]
        if delta >= step:
            nib |= 4
            delta -= step
        if delta >= step >> 1:
            nib |= 2
            delta -= step >> 1
        if delta >= step >> 2:
            nib |= 1
        predictor, step_index = _step(predictor, step_index, nib)
        if low:
            out.append(nib)
        else:
            out[-1] |= nib << 4
        low = not low
    return bytes(out)


def decode(data, n):
    """ADPCM bytes -> list of up to n int16 samples (fewer if data runs out)."""
    predictor, step_index = 0, 0
    out = []
    for i in range(min(n, len(data) * 2)):
        byte = data[i >> 1]
        nib = (byte >> 4) if (i & 1) else (byte & 0xF)
        predictor, step_index = _step(predictor, step_index, nib)
        out.append(predictor)
    return out
```

- [ ] **Step 4: Run tests to verify they pass**

Run: `python -m pytest tests/test_fwmv_pack.py -v`
Expected: ALL PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/adpcm.py tests/test_fwmv_pack.py
git commit -m "feat: Python IMA-ADPCM encoder/decoder (mirror of firmware adpcm.c)"
```

---

## Task 8: Packer — audio mux + flash-budget trim (TDD)

**Files:**
- Modify: `tools/pack_fwmv.py`
- Test: `tests/test_fwmv_pack.py`

- [ ] **Step 1: Write the failing tests** (append to `tests/test_fwmv_pack.py`)

```python
def test_pack_with_audio_layout(tmp_path):
    import math
    from tools import adpcm
    frames = [b"x" * 50] * 30                                    # 2 s at 15 fps
    pcm = [int(1000 * math.sin(i / 10)) for i in range(32000)]   # 2 s at 16 kHz
    out = tmp_path / "a.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    assert hdr["flags"] & F.FLAG_AUDIO
    assert hdr["audio_codec"] == F.AUDIO_IMA_ADPCM
    assert hdr["audio_rate"] == 16000
    assert hdr["audio_samples"] == 32000
    assert hdr["audio_size"] == 16000                            # 4 bits/sample
    audio = blob[hdr["audio_offset"]:hdr["audio_offset"] + hdr["audio_size"]]
    assert audio == adpcm.encode(pcm)
    assert len(blob) == hdr["audio_offset"] + hdr["audio_size"]


def test_pack_budget_trims_whole_frames(tmp_path):
    frames = [b"f" * 1000] * 100                  # uniform frames, 15 fps
    pcm = [0] * (100 * 16000 // 15 + 100)
    # budget sized to exactly 20 frames of header+index+video+audio
    budget = 64 + 8 * 20 + 1000 * 20 + ((20 * 16000 // 15) + 1) // 2
    out = tmp_path / "b.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000,
                   max_bytes=budget)
    hdr = F.parse_header(out.read_bytes())
    assert hdr["frame_count"] == 20
    assert out.stat().st_size <= budget
    out2 = tmp_path / "c.fwmv"                    # one byte less -> one frame less
    pack_fwmv.pack(frames, out2, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000,
                   max_bytes=budget - 1)
    assert F.parse_header(out2.read_bytes())["frame_count"] == 19


def test_pack_audio_shorter_than_video_pads_silence(tmp_path):
    frames = [b"x" * 10] * 15                     # 1 s of video
    pcm = [500] * 8000                            # only 0.5 s of audio
    out = tmp_path / "d.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    hdr = F.parse_header(out.read_bytes())
    assert hdr["audio_samples"] == 16000          # padded to full video length
    assert hdr["audio_size"] == 8000


def test_pack_no_audio_unchanged(tmp_path):
    frames = [b"\x01\x02", b"\x03"]
    out = tmp_path / "e.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    hdr = F.parse_header(out.read_bytes())
    assert hdr["flags"] == 0 and hdr["audio_offset"] == 0
    assert hdr["audio_codec"] == 0 and hdr["audio_size"] == 0
```

- [ ] **Step 2: Run tests to verify they fail**

Run: `python -m pytest tests/test_fwmv_pack.py -k pack -v`
Expected: new tests FAIL with `TypeError: pack() got an unexpected keyword argument 'audio_pcm'`; `test_pack_roundtrip` and `test_pack_no_audio_unchanged`-style existing behavior still PASS where applicable.

- [ ] **Step 3: Replace `tools/pack_fwmv.py`**

```python
# tools/pack_fwmv.py
import struct, pathlib
from tools import fwmv_format as F
from tools import adpcm


def _audio_samples_for(n_frames, fps_num, fps_den, audio_rate):
    return n_frames * fps_den * audio_rate // fps_num


def fit_frame_count(frames, fps_num, fps_den, audio_rate, max_bytes, has_audio):
    """Largest n so header + index + video[:n] + matching audio fits max_bytes."""
    video = 0
    best = 0
    for n in range(1, len(frames) + 1):
        video += len(frames[n - 1])
        abytes = 0
        if has_audio:
            abytes = (_audio_samples_for(n, fps_num, fps_den, audio_rate) + 1) // 2
        if F.HEADER_SIZE + 8 * n + video + abytes <= max_bytes:
            best = n
        else:
            break
    return best


def pack(frames, out_path, *, codec, width, height, fps_num, fps_den,
         version=1, flags=0, audio_pcm=None, audio_rate=16000, max_bytes=None):
    """frames: list of bytes (already-encoded per codec).
    audio_pcm: mono int16 samples (list/array) or None.
    max_bytes: if set, keep only the largest whole-frame prefix that fits
    (audio is trimmed to the same duration). Writes an FWMV file."""
    has_audio = audio_pcm is not None
    if max_bytes is not None:
        n = fit_frame_count(frames, fps_num, fps_den, audio_rate, max_bytes, has_audio)
        if n == 0:
            raise ValueError(f"not even one frame fits in {max_bytes} bytes")
        frames = frames[:n]

    audio_blob = b""
    audio_samples = 0
    if has_audio:
        flags |= F.FLAG_AUDIO
        audio_samples = _audio_samples_for(len(frames), fps_num, fps_den, audio_rate)
        pcm = list(audio_pcm[:audio_samples])
        pcm += [0] * (audio_samples - len(pcm))   # pad if source audio is short
        audio_blob = adpcm.encode(pcm)

    index_offset = F.HEADER_SIZE
    index_size = len(frames) * 8
    data_offset = index_offset + index_size

    index = bytearray()
    data = bytearray()
    for fr in frames:
        index += struct.pack("<II", len(data), len(fr))  # offset rel. to data_offset
        data += fr
    audio_offset = data_offset + len(data) if has_audio else 0

    header = F.pack_header(version=version, flags=flags, codec=codec, width=width,
                           height=height, fps_num=fps_num, fps_den=fps_den,
                           frame_count=len(frames), index_offset=index_offset,
                           data_offset=data_offset, audio_offset=audio_offset,
                           audio_codec=F.AUDIO_IMA_ADPCM if has_audio else 0,
                           audio_rate=audio_rate if has_audio else 0,
                           audio_size=len(audio_blob), audio_samples=audio_samples)
    pathlib.Path(out_path).write_bytes(
        bytes(header) + bytes(index) + bytes(data) + audio_blob)
    return len(frames)


def main(argv=None):
    import argparse, array, glob, os
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames-dir", required=True, help="dir of frameNNNNN.jpg")
    ap.add_argument("--out", required=True)
    ap.add_argument("--codec", type=int, default=F.CODEC_MJPEG)
    ap.add_argument("--width", type=int, required=True)
    ap.add_argument("--height", type=int, required=True)
    ap.add_argument("--fps-num", type=int, default=15)
    ap.add_argument("--fps-den", type=int, default=1)
    ap.add_argument("--audio", help="mono s16le PCM file (from ffmpeg -f s16le)")
    ap.add_argument("--audio-rate", type=int, default=16000)
    ap.add_argument("--max-bytes", type=int, default=None,
                    help="trim to the largest whole-frame prefix that fits")
    a = ap.parse_args(argv)
    files = sorted(glob.glob(os.path.join(a.frames_dir, "frame*.jpg")))
    if not files:
        ap.error(f"No frame*.jpg files found in {a.frames_dir!r}")
    frames = [pathlib.Path(f).read_bytes() for f in files]

    audio_pcm = None
    if a.audio:
        pcm = array.array("h")
        raw = pathlib.Path(a.audio).read_bytes()
        pcm.frombytes(raw[: len(raw) // 2 * 2])
        audio_pcm = pcm

    n = pack(frames, a.out, codec=a.codec, width=a.width, height=a.height,
             fps_num=a.fps_num, fps_den=a.fps_den,
             audio_pcm=audio_pcm, audio_rate=a.audio_rate, max_bytes=a.max_bytes)

    size = os.path.getsize(a.out)
    dur = n * a.fps_den / a.fps_num
    dropped = len(frames) - n
    print(f"packed {n} frames ({dur:.1f} s) -> {a.out} ({size} bytes)"
          + (f", dropped {dropped} frames to fit budget" if dropped else ""))


if __name__ == "__main__":
    main()
```

- [ ] **Step 4: Run all tests**

Run: `python -m pytest tests/ -v`
Expected: ALL PASS (including the original `test_pack_roundtrip`).

- [ ] **Step 5: Commit**

```bash
git add tools/pack_fwmv.py tests/test_fwmv_pack.py
git commit -m "feat: packer muxes ADPCM audio and auto-trims to the flash budget"
```

---

## Task 9: `convert.ps1` — full-song encode + audio extraction

**Files:**
- Modify: `tools/convert.ps1`

- [ ] **Step 1: Replace `tools/convert.ps1`**

```powershell
# tools/convert.ps1 - source video -> letterboxed JPEG frames + 16 kHz mono PCM
# -> FWMV (auto-trimmed to the flash budget) -> flash UF2.
param(
    [string]$In       = "assets/GiveYouUp.mp4",
    [string]$OutDir   = "C:/buildfiles/movieplayer/movie",
    [int]$Width       = 480,
    [int]$Height      = 270,
    [int]$Fps         = 15,
    [int]$Quality     = 10,       # ffmpeg mjpeg -q:v (2=best .. 31=worst); quality floor
    [string]$Start    = "0",      # -ss
    [string]$Duration = "",       # -t seconds; empty = whole source (packer trims to budget)
    [int]$AudioRate   = 16000,
    [int]$MaxBytes    = 15728640  # 15MB movie region (16MB flash minus 1MB program)
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path "$OutDir/frames" | Out-Null
Remove-Item -Force "$OutDir/frames/frame*.jpg" -ErrorAction SilentlyContinue

$durArgs = @()
if ($Duration -ne "") { $durArgs = @("-t", $Duration) }

$vf = "scale=${Width}:${Height}:force_original_aspect_ratio=decrease," +
      "pad=${Width}:${Height}:(ow-iw)/2:(oh-ih)/2,fps=${Fps}"
ffmpeg -y -ss $Start @durArgs -i $In -vf $vf -q:v $Quality `
    "$OutDir/frames/frame%05d.jpg"
if ($LASTEXITCODE -ne 0) { throw "ffmpeg video failed (exit $LASTEXITCODE)" }

ffmpeg -y -ss $Start @durArgs -i $In -vn -ac 1 -ar $AudioRate -f s16le `
    "$OutDir/audio.pcm"
if ($LASTEXITCODE -ne 0) { throw "ffmpeg audio failed (exit $LASTEXITCODE)" }

python -m tools.pack_fwmv --frames-dir "$OutDir/frames" --out "$OutDir/clip.fwmv" `
    --width $Width --height $Height --fps-num $Fps --fps-den 1 --codec 1 `
    --audio "$OutDir/audio.pcm" --audio-rate $AudioRate --max-bytes $MaxBytes
if ($LASTEXITCODE -ne 0) { throw "pack_fwmv failed (exit $LASTEXITCODE)" }

$bytes = (Get-Item "$OutDir/clip.fwmv").Length
Write-Host "clip.fwmv = $bytes bytes (budget $MaxBytes)"
if ($bytes -gt $MaxBytes) { throw "FWMV exceeds movie region - packer budget bug?" }

python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
Write-Host "Wrote $OutDir/clip.fwmv (flash with tools/flash_movie.ps1; UF2 kept for BOOTSEL use)."
```

- [ ] **Step 2: Smoke test with a short clip (fast)**

Run: `powershell -File tools/convert.ps1 -Duration 10`
Expected: ffmpeg writes ~150 frames + `audio.pcm` (~320 KB), packer prints `packed 150 frames (10.0 s) ...`, no budget drop, UF2 written.

- [ ] **Step 3: Commit**

```bash
git add tools/convert.ps1
git commit -m "feat: convert.ps1 extracts audio and packs to the flash budget"
```

---

## Task 10: Player integration — audio-master pacing

**Files:**
- Modify: `src/player/player.h`
- Modify: `src/player/player.c`

- [ ] **Step 1: Add `has_audio` to `src/player/player.h`**

In the `player_t` struct, after `const fwmv_index_entry_t *index;`:

```c
    bool has_audio;     // validated audio track present (see player_init)
```

Add `#include <stdbool.h>` after `#include <stdint.h>`.

- [ ] **Step 2: Update `src/player/player.c`**

Add include near the top (after `"platform/diag.h"`):

```c
#include "audio/audio.h"
```

Add below the includes:

```c
#define PLAYER_AUDIO_ONLY 0   // 1 = Gate B: skip video decode; audio + pacing only
```

In `player_init`, after the dims/fps validation `return -4;` block, add:

```c
    // Audio is optional: bad/unknown audio info degrades to video-only, never fails.
    const fwmv_header_t *h = p->hdr;
    p->has_audio = (h->flags & FWMV_FLAG_AUDIO) &&
                   h->audio_codec == FWMV_AUDIO_IMA_ADPCM &&
                   h->audio_rate > 0 && h->audio_size > 0 && h->audio_samples > 0 &&
                   h->audio_offset >= h->data_offset &&
                   (uint64_t)h->audio_offset + h->audio_size <= blob_size;
```

In `player_run`:

1. After `st7796_paint_bars(...)`, add:

```c
    if (p->has_audio) {
        DIAG("audio: track %u bytes, %u samples @ %u Hz\n",
             (unsigned)h->audio_size, (unsigned)h->audio_samples, h->audio_rate);
        audio_start(p->blob + h->audio_offset, h->audio_size, h->audio_samples);
    } else if (h->flags & FWMV_FLAG_AUDIO) {
        DIAG("audio: header flag set but fields invalid - video only\n");
    }
```

2. Wrap the decode block for Gate B. Replace:

```c
            absolute_time_t t0 = get_absolute_time();
            int rc;
            if (streamed) {
```

with:

```c
            absolute_time_t t0 = get_absolute_time();
            int rc;
#if PLAYER_AUDIO_ONLY
            rc = 0;   // Gate B: no decode, no blit - audio + pacing only
            (void)dec; (void)fdata; (void)fsize;
#else
            if (streamed) {
```

and close the `#else` after the existing buffered-path `}`:

```c
            }
#endif
```

3. Replace the pacing at the end of the frame loop:

```c
            next = delayed_by_us(next, frame_us);       // pace to source fps
            sleep_until(next);
```

with:

```c
            if (p->has_audio) {
                // Audio is the master clock: the integer-only PIO divider runs
                // ~0.3% off nominal, so timer pacing would drift ~0.6 s over a
                // 3-minute clip. Sample counter free-runs past end-of-track
                // (silence), so this never hangs.
                uint64_t target = (uint64_t)(i + 1) * h->audio_rate
                                  * h->fps_den / h->fps_num;
                while (audio_samples_played() < target) tight_loop_contents();
            } else {
                next = delayed_by_us(next, frame_us);   // pace to source fps
                sleep_until(next);
            }
```

4. Extend the per-second DIAG:

```c
                DIAG("fps=%u avg_frame=%u us underruns=%u\n",
                     (unsigned)shown, (unsigned)(frame_us_acc / shown),
                     (unsigned)audio_underruns());
```

5. After the frame `for` loop (inside `while(true)`), add:

```c
        if (p->has_audio) audio_restart();              // loop wrap: A/V from 0
```

(`audio_init()` is already called from `main.c` since Task 5. The unused-variable
warnings for `next`/`frame_us` in the audio path don't occur because the no-audio
branch still uses them.)

- [ ] **Step 3: Build**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`

- [ ] **Step 4: Commit**

```bash
git add src/player/player.h src/player/player.c
git commit -m "feat: player plays the FWMV audio track and paces video off the sample clock"
```

---

## Task 11: Gate B — music only (video decode disabled)

Isolates audio + pacing from decode CPU load. Uses the 10-second clip from Task 9 (already at `C:/buildfiles/movieplayer/movie/clip.fwmv`).

- [ ] **Step 1:** In `src/player/player.c`, set `#define PLAYER_AUDIO_ONLY 1`. Build (`powershell -File tools/build.ps1`).

- [ ] **Step 2:** Flash both images:

Run: `powershell -File tools/flash_movie.ps1` (10 s clip ≈ 2-3 MB; takes a couple of minutes over SWD)
Run: `powershell -File tools/flash.ps1`

- [ ] **Step 3:** Capture RTT: `powershell -File tools/rtt.ps1 -Seconds 15`
Expected: `audio: track ... samples @ 16000 Hz`, then `fps=15 avg_frame=... underruns=0` lines (fps ≈ 15 ± 1 — pacing comes from the sample counter now). Nonzero underruns here = refill bug; stop and fix before Gate C.

- [ ] **Step 4: ASK THE USER (blocking):** "Gate B: do you hear ~10 seconds of recognizable music looping from the speaker (screen shows only black bars — that's expected)? Any crackle/static/gaps?" Do not proceed until confirmed clean.

- [ ] **Step 5:** Set `PLAYER_AUDIO_ONLY` back to `0`. Build again (expected `Build OK`).

- [ ] **Step 6: Commit** (records the gate; the define ships as 0)

```bash
git add src/player/player.c
git commit -m "test: Gate B passed - ADPCM music playback clean with video disabled"
```

---

## Task 12: Gate C — full-length clip, A/V sync, findings, memory

- [ ] **Step 1: Convert the full song**

Run: `powershell -File tools/convert.ps1`
(Encodes all ~3200 frames at q10 — takes a few minutes.) Note the packer line: `packed N frames (D s) ..., dropped M frames to fit budget`. Record N and D.

- [ ] **Step 2: Flash movie + firmware**

Run: `powershell -File tools/flash_movie.ps1` (≈15 MB over SWD — expect 10+ minutes; be patient, don't kill it)
Run: `powershell -File tools/flash.ps1`

- [ ] **Step 3: Capture RTT for a full loop**

Run: `powershell -File tools/rtt.ps1 -Seconds 60`
Expected: steady `fps=15 avg_frame=... underruns=0`. Failure modes: `fps` sagging below 15 → decode can't keep up with q10 frames (raise `-Quality` number = smaller frames); `underruns>0` → IRQ refill starved (investigate before shipping).

- [ ] **Step 4: ASK THE USER (blocking):** "Gate C: over a full play-through — (a) does the music stay in sync with the video (mouth movement / beat) from start to end, (b) does the loop restart cleanly with audio and video together, (c) how does q10 video look to you?" Record their answers.

- [ ] **Step 5: Write findings** to `docs/superpowers/findings/2026-06-11-stage3-audio.md`: gates A/B/C results, achieved clip duration at q10, final flash byte split (video/audio/index from the packer output), measured fps/underruns, any user-reported quality notes. Follow the style of `docs/superpowers/findings/2026-06-11-stage2-pipeline.md`.

- [ ] **Step 6:** Set `BOOT_BEEP 0` in `src/main.c` (bring-up diagnostic no longer needed at every boot). Build: expected `Build OK`.

- [ ] **Step 7: Commit**

```bash
git add docs/superpowers/findings/2026-06-11-stage3-audio.md src/main.c
git commit -m "docs: Stage 3 findings - audio playback + max-length clip results (Gate C)"
```

- [ ] **Step 8: Update memory** (outside the repo): edit
`C:\Users\dave\.claude\projects\C---prj-Dropbox-vibeProjects-movieplayer\memory\freewili-movieplayer-status.md`
— Stage 3 audio done (NAU88C10 + PIO I2S + PWM MCLK proven), achieved clip duration, next steps if any. Update the `MEMORY.md` index hook line to match.

---

## Self-review notes

- Spec coverage: header fields (Task 6), ADPCM tools (Task 7), budget packer (Task 8), converter (Task 9), firmware decoder/codec/I2S/engine (Tasks 1-4), audio-master pacing + validation + fallback (Task 10), gates A/B/C (Tasks 5, 11, 12), findings + memory (Task 12). Error handling: codec I2C failure DIAGs and continues (Task 2); invalid audio header → video-only (Task 10); end-of-track silence keeps the sample clock running (Task 4).
- The C decoder (Task 1) and Python codec (Task 7) must stay in lockstep; both files carry a mirror warning comment. The pytest round-trip is the codec's correctness test; the firmware side is covered by Gate B listening.
- Vendor faithfulness: PIO program words, integer-only divider, DMA chain/re-arm pattern, codec register values, I2C address 26, pins 5/6/7/22/26/27, PWM MCLK — all traced to `rpI2S.cpp` / `rpAudioCodecnau88c10.cpp` / `Fw2Display.cpp` in the spec.
