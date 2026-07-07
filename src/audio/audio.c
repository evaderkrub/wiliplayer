// src/audio/audio.c — ping-pong DMA into the I2S PIO FIFO, refilled from the
// DMA_IRQ_0 handler. Sources: a fed ADPCM byte stream (FWMV v2) or a test tone.
#include "audio/audio.h"
#include "audio/audio_i2s.h"
#include "audio/adpcm.h"
#include "audio/codec_nau88c10.h"
#include "audio/mic.h"
#include "audio/karaoke_mix.h"
#include "platform/charger_bq25896.h"
#include "platform/diag.h"
#include "display/hstx_arena.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include <string.h>

#define AUDIO_BUF_SAMPLES 2048   // per buffer: 128 ms at 16 kHz, 8 KB SRAM (u32 frames)
#define AUDIO_BUF_KARAOKE 256    // ~16 ms at 16 kHz: low-latency mic monitoring
static volatile uint32_t active_buf_samples = AUDIO_BUF_SAMPLES;  // <= AUDIO_BUF_SAMPLES
static volatile bool karaoke_on;
#ifndef AUDIO_GAIN_SHIFT
#define AUDIO_GAIN_SHIFT 0       // compile-time attenuation: sample >> shift
#endif

typedef enum { SRC_NONE, SRC_TONE, SRC_STREAM } audio_src_t;

// One 32-bit FIFO word per sample: the 16-bit sample duplicated into both I2S
// slots. Explicit duplication via 32-bit DMA — relying on the bus to replicate
// 16-bit DMA writes across the FIFO word (the RP2040-era vendor trick) puts
// garbage in one channel slot on RP2350 (Gate A: buzz instead of tone).
// These three live in the shared HSTX arena tail (hstx_arena.h): they are used ONLY
// in normal mode, where audio_init() runs and assigns them. In HDMI mode audio_init()
// is skipped, they stay NULL, and the arena tail holds island command words. Sizes /
// indexing are unchanged from the prior static arrays (buf[b][i], scratch[i], ...).
static uint32_t (*buf)[AUDIO_BUF_SAMPLES];   // -> HSTX_ARENA_AUDIO_BUF: [2][2048]
static int16_t *scratch;                     // -> HSTX_ARENA_SCRATCH:  [2048] decode staging
static int16_t *mic_mix;                     // -> HSTX_ARENA_MIC_MIX:  [2048] mic-mix staging
static int dma_ch[2] = { -1, -1 };
static volatile audio_src_t src = SRC_NONE;
static volatile int cur;                  // buffer index the DMA is reading now
static volatile uint64_t samples_done;    // whole completed buffers, in samples
static volatile uint32_t underrun_count;

// ---- fed-stream source (FWMV v2): SPSC byte ring, core0 feeds, IRQ drains ----
#define ASTREAM_RING_SIZE 16384u                 // 2 s at 8 KB/s; power of two
#define ASTREAM_MASK (ASTREAM_RING_SIZE - 1u)
// Fed ADPCM byte ring — also in the HSTX arena tail; assigned in audio_init() (normal
// mode only). Size/indexing unchanged (astream_ring[i & ASTREAM_MASK]).
static uint8_t *astream_ring;
static volatile uint32_t astream_head, astream_tail;   // free-running indices
static volatile bool astream_started, astream_ended;
static volatile bool astream_paused;             // true between pause and resume
static uint64_t astream_fed_samples;             // core0-only (feed side)
static adpcm_state_t astream_dec;
static uint8_t astream_chunk[AUDIO_BUF_SAMPLES / 2];   // refill staging

// Tone source: 32-entry sine, Q16 phase accumulator.
static const int16_t sine32[32] = {
    0, 2341, 4592, 6667, 8485, 9977, 11087, 11772,
    12000, 11772, 11087, 9977, 8485, 6667, 4592, 2341,
    0, -2341, -4592, -6667, -8485, -9977, -11087, -11772,
    -12000, -11772, -11087, -9977, -8485, -6667, -4592, -2341,
};
static uint32_t tone_phase, tone_step;
static volatile int gain_shift = AUDIO_GAIN_SHIFT;   // runtime attenuation: x >> gain_shift

void audio_set_gain_shift(int shift) {
    // Written from core 0 (player), read from the DMA IRQ's refill. A 32-bit
    // aligned store is atomic on Cortex-M33, so the IRQ sees the old or new
    // shift, never a torn value; a refill straddling the change just uses the
    // stale shift for one <=128 ms buffer. No lock needed.
    gain_shift = shift;
}

void audio_set_karaoke(bool on) {
    // The buffer size is consumed at the next prime_and_go(); changing it while
    // a segment is already playing would desync the media clock (the live DMA
    // keeps its old transfer count). The karaoke flow toggles this between files
    // (after audio_stream_start(), before audio_stream_go(), so the engine is
    // armed but not yet running). Ignore a stray mid-playback toggle.
    if (audio_stream_running()) {
        DIAG("audio: set_karaoke(%d) ignored mid-stream\n", on);
        return;
    }
    karaoke_on = on;
    active_buf_samples = on ? AUDIO_BUF_KARAOKE : AUDIO_BUF_SAMPLES;
}

static void refill(int b) {
    uint32_t *d = buf[b];
    uint32_t n = 0;
    switch (src) {
    case SRC_TONE:
        for (uint32_t i = 0; i < active_buf_samples; i++) {
            scratch[i] = (int16_t)(sine32[(tone_phase >> 16) & 31] >> gain_shift);
            tone_phase += tone_step;
        }
        n = active_buf_samples;
        break;
    case SRC_STREAM: {
        uint32_t avail = astream_head - astream_tail;
        uint32_t want = active_buf_samples / 2;           // bytes for a full buffer
        uint32_t take = avail < want ? avail : want;
        uint32_t t = astream_tail;
        for (uint32_t i = 0; i < take; i++)
            astream_chunk[i] = astream_ring[(t + i) & ASTREAM_MASK];
        __dmb();
        astream_tail = t + take;
        n = adpcm_decode_bytes(&astream_dec, astream_chunk, take, scratch);
        if (gain_shift > 0)
            for (uint32_t i = 0; i < n; i++) scratch[i] >>= gain_shift;
        if (take < want && astream_started && !astream_ended) underrun_count++;
        if (karaoke_on && n > 0) {
            uint32_t got = mic_read(mic_mix, n);
            for (uint32_t i = got; i < n; i++) mic_mix[i] = 0;   // no mic data for these samples — pad with silence
            kmix_block(scratch, mic_mix, n, kmix_gain_scale(mic_gain()));
        }
        break;
    }
    default:
        break;
    }
    for (uint32_t i = 0; i < n; i++) {
        uint16_t s = (uint16_t)scratch[i];
        d[i] = ((uint32_t)s << 16) | s;      // same sample in both I2S slots
    }
    // Track exhausted (or idle): pad with silence until the player restarts.
    for (uint32_t i = n; i < active_buf_samples; i++) d[i] = 0;
}

static void dma_irq0_handler(void) {
    for (int b = 0; b < 2; b++) {
        if (dma_channel_get_irq0_status(dma_ch[b])) {
            dma_channel_acknowledge_irq0(dma_ch[b]);
            cur = b ^ 1;                  // the chain already started the other one
            samples_done += active_buf_samples;
            // TRANS_COUNT auto-reloads on the chained retrigger; only the read
            // address must be reset (vendor process() does exactly this).
            dma_channel_set_read_addr(dma_ch[b], buf[b], false);
            refill(b);
            // If the other channel ALSO finished while we were refilling, its
            // chain retriggered this one before READ_ADDR was reset - audio
            // replayed garbage: count it as an underrun.
            if (dma_channel_get_irq0_status(dma_ch[b ^ 1])) underrun_count++;
        }
    }
}

// (Re)configure both ping-pong channels from scratch: full CTRL (EN, chain-to,
// DREQ, transfer size), read address reset to the buffer start, and the
// buffer-completion IRQ re-armed. Called at init AND before every (re)start.
// Why on restart too: audio_stop's bounded-abort force-disable (RP2350 stuck-
// abort hazard) clears the channel EN bit, and dma_channel_start is only a
// trigger — it cannot re-enable a disabled channel. Without a full reconfigure
// the engine stays dead after the first stop (silent, samples_played frozen ->
// player watchdog skips every file) until the next reset. Touches only the
// hardware channels, never the software sample counters — the caller owns clock
// continuity (e.g. resume must keep samples_done).
static void dma_configure_channels(void) {
    for (int b = 0; b < 2; b++) {
        dma_channel_config c = dma_channel_get_default_config(dma_ch[b]);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_dreq(&c, audio_i2s_dreq());
        channel_config_set_chain_to(&c, dma_ch[b ^ 1]);
        dma_channel_configure(dma_ch[b], &c, audio_i2s_txf(), buf[b],
                              active_buf_samples, false);
        dma_channel_set_irq0_enabled(dma_ch[b], true);
    }
}

// Sizes of the unioned buffers MUST match the slots carved in hstx_arena.h, or a
// normal-mode access would run past its slot into the neighbouring buffer.
_Static_assert(sizeof(uint32_t[2][AUDIO_BUF_SAMPLES]) == 16384, "audio buf size != arena slot");
_Static_assert(ASTREAM_RING_SIZE == 16384u, "astream_ring size != arena slot");
_Static_assert(sizeof(int16_t[AUDIO_BUF_SAMPLES]) == 4096, "scratch/mic_mix size != arena slot");
_Static_assert(HSTX_OFF_ASTREAM - HSTX_OFF_AUDIO_BUF >= sizeof(uint32_t[2][AUDIO_BUF_SAMPLES]),
               "audio buf overruns into astream_ring slot");
_Static_assert(HSTX_OFF_SCRATCH - HSTX_OFF_ASTREAM >= ASTREAM_RING_SIZE,
               "astream_ring overruns into scratch slot");
_Static_assert(HSTX_OFF_MIC_MIX - HSTX_OFF_SCRATCH >= sizeof(int16_t[AUDIO_BUF_SAMPLES]),
               "scratch overruns into mic_mix slot");
_Static_assert(HSTX_OFF_MJS_BUF - HSTX_OFF_MIC_MIX >= sizeof(int16_t[AUDIO_BUF_SAMPLES]),
               "mic_mix overruns into mjs_buf slot");

void audio_init(void) {
    // Point the normal-only buffers at their fixed, non-overlapping slots in the HSTX
    // arena tail. audio_init() runs ONLY in normal mode, so this aliasing is safe
    // (HDMI mode never reaches here; the tail then holds island command words).
    buf         = HSTX_ARENA_AUDIO_BUF;
    astream_ring = HSTX_ARENA_ASTREAM;
    scratch     = HSTX_ARENA_SCRATCH;
    mic_mix     = HSTX_ARENA_MIC_MIX;

    codec_nau88c10_init();
    charger_bq25896_init();     // 5V boost rail = SPKVDD; silent speaker without it
    audio_i2s_init(AUDIO_SAMPLE_RATE);

    dma_ch[0] = dma_claim_unused_channel(true);
    dma_ch[1] = dma_claim_unused_channel(true);
    dma_configure_channels();
    // The display driver claims a DMA channel but uses no DMA interrupt, so
    // the exclusive handler is safe.
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq0_handler);
    irq_set_enabled(DMA_IRQ_0, true);
    DIAG("audio: init done (fs=%u, buf=2x%u samples)\n",
         (unsigned)AUDIO_SAMPLE_RATE, (unsigned)AUDIO_BUF_SAMPLES);
}

void audio_stop(void) {
    if (dma_ch[0] < 0) return;   // engine not initialized (e.g. HDMI-audio mode): no-op
    // Mute before freezing the I2S clocks: the DAC pops if its bit clocks
    // stall mid-waveform while live (Gate A loop-wrap click, both edges).
    codec_nau88c10_dac_mute(true);
    sleep_ms(3);                 // let the soft-mute ramp finish on live clocks
    irq_set_enabled(DMA_IRQ_0, false);
    src = SRC_NONE;
    // Abort both channels atomically: aborting them one at a time lets a chain
    // re-trigger slip in between and leave a channel secretly running.
    dma_hw->abort = (1u << dma_ch[0]) | (1u << dma_ch[1]);
    // Bounded wait: a normal abort clears in microseconds, but under rapid
    // abort/restart the chained channels can get stuck "busy" (RP2350 abort
    // hazard) and this would otherwise spin core 0 forever (Gate D hard wedge).
    // Force-disable the channels and move on if they don't clear; the next
    // prime_and_go reconfigures them from scratch.
    absolute_time_t deadline = make_timeout_time_ms(20);
    while ((dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1])) &&
           !time_reached(deadline))
        tight_loop_contents();
    if (dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1])) {
        DIAG("audio: DMA abort stuck - force-disabling channels\n");
        for (int i = 0; i < 2; i++)
            hw_clear_bits(&dma_hw->ch[dma_ch[i]].al1_ctrl,
                          DMA_CH0_CTRL_TRIG_EN_BITS);
    }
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
    dma_configure_channels();    // restore EN/config (a prior stop may have force-disabled)
    dma_channel_start(dma_ch[0]);
}

void audio_start_tone(uint32_t freq_hz) {
    if (dma_ch[0] < 0) return;   // engine not initialized (HDMI-audio mode): no-op
    audio_stop();
    astream_paused = false;          // re-arming via the tone path clears any stale pause
    tone_phase = 0;
    tone_step = (uint32_t)(((uint64_t)freq_hz << 16) * 32 / AUDIO_SAMPLE_RATE);
    src = SRC_TONE;
    prime_and_go();
    sleep_ms(2);                 // clocks running again before the unmute ramp
    codec_nau88c10_dac_mute(false);
}

uint64_t audio_samples_played(void) {
    if (dma_ch[0] < 0) return 0;   // not initialized yet
    uint32_t save = save_and_disable_interrupts();
    uint64_t done = samples_done;
    uint32_t remaining = dma_channel_hw_addr(dma_ch[cur])->transfer_count;
    restore_interrupts(save);
    return done + (active_buf_samples - remaining);
}

uint32_t audio_underruns(void) {
    return underrun_count;
}

void audio_stream_start(void) {
    if (dma_ch[0] < 0) return;   // engine not initialized (HDMI-audio mode): no-op
    audio_stop();
    astream_head = astream_tail = 0;
    astream_started = false;
    astream_ended = false;
    astream_paused = false;          // stale pause must not survive into a new file
    astream_fed_samples = 0;
    adpcm_state_reset(&astream_dec);
    src = SRC_STREAM;
}

void audio_stream_start_seeded(int16_t predictor, uint8_t step_index) {
    audio_stream_start();
    astream_dec.predictor = predictor;
    astream_dec.step_index = step_index;
}

uint32_t audio_stream_space(void) {
    return ASTREAM_RING_SIZE - (astream_head - astream_tail);
}

uint32_t audio_stream_feed(const uint8_t *data, uint32_t len) {
    uint32_t space = audio_stream_space();
    if (len > space) len = space;
    uint32_t h = astream_head;
    for (uint32_t i = 0; i < len; i++)
        astream_ring[(h + i) & ASTREAM_MASK] = data[i];
    __dmb();
    astream_head = h + len;
    astream_fed_samples += 2ull * len;
    return len;
}

void audio_stream_go(void) {
    if (dma_ch[0] < 0) return;   // engine not initialized (HDMI-audio mode): no-op
    if (astream_started || src != SRC_STREAM) return;
    astream_started = true;
    prime_and_go();
    sleep_ms(2);                 // clocks running again before the unmute ramp
    codec_nau88c10_dac_mute(false);
}

bool audio_stream_running(void) {
    return src == SRC_STREAM && astream_started;
}

void audio_stream_end(void) {
    astream_ended = true;
}

uint64_t audio_stream_samples_fed(void) {
    return astream_fed_samples;
}

void audio_stream_pause(void) {
    if (dma_ch[0] < 0) return;   // engine not initialized (HDMI-audio mode): no-op
    if (src != SRC_STREAM || !astream_started) return;
    // Inlined stop with the clock fold inside the frozen region: folding
    // before the abort leaves a window (the mute ramp) where a buffer
    // completion IRQ double-credits the in-flight buffer and steps the
    // media clock forward permanently (~128 ms of lip-sync drift per hit).
    codec_nau88c10_dac_mute(true);
    sleep_ms(3);                 // let the soft-mute ramp finish on live clocks
    irq_set_enabled(DMA_IRQ_0, false);
    src = SRC_NONE;
    dma_hw->abort = (1u << dma_ch[0]) | (1u << dma_ch[1]);
    // Bounded (see audio_stop): never spin forever on a stuck DMA abort.
    absolute_time_t deadline = make_timeout_time_ms(20);
    while ((dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1])) &&
           !time_reached(deadline))
        tight_loop_contents();
    if (dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1])) {
        DIAG("audio: DMA abort stuck (pause) - force-disabling channels\n");
        for (int i = 0; i < 2; i++)
            hw_clear_bits(&dma_hw->ch[dma_ch[i]].al1_ctrl,
                          DMA_CH0_CTRL_TRIG_EN_BITS);
    }
    // Channels frozen, IRQ masked: fold the aborted buffer's played part
    // into samples_done exactly once. Any buffer that completed before the
    // freeze was already fully credited by the IRQ handler; `cur` then
    // points at the successor whose residual we read here.
    uint32_t remaining = dma_channel_hw_addr(dma_ch[cur])->transfer_count;
    samples_done += active_buf_samples - remaining;
    dma_channel_acknowledge_irq0(dma_ch[0]);
    dma_channel_acknowledge_irq0(dma_ch[1]);
    irq_set_enabled(DMA_IRQ_0, true);
    astream_paused = true;
}

void audio_stream_resume(void) {
    if (dma_ch[0] < 0) return;   // engine not initialized (HDMI-audio mode): no-op
    if (!astream_paused) return;
    astream_paused = false;
    src = SRC_STREAM;
    // Re-prime WITHOUT prime_and_go(): that would zero samples_done and
    // break clock continuity. Decoder/ring/fed state carried across the
    // pause, so refill continues the byte stream exactly where it stopped.
    refill(0);
    refill(1);
    cur = 0;
    dma_configure_channels();    // pause's force-disable may have cleared EN; reconfigure (keeps samples_done)
    dma_channel_start(dma_ch[0]);
    sleep_ms(2);                   // clocks running before the unmute ramp
    codec_nau88c10_dac_mute(false);
}
