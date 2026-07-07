// src/audio/mic.c — see mic.h. PDM-in PIO program is hand-assembled inline,
// matching the audio_i2s.c style. Decimation is done by the vendored ST OpenPDM
// filter, run from a DMA completion IRQ (DMA_IRQ_1) so it preempts the ~60 ms
// MJPEG decode on core 0 and never loses PDM samples (the two 8 ms ping-pong
// buffers would overflow if drained only by core-0 polling). The audio refill
// (DMA_IRQ_0, audio.c) pulls filtered PCM via mic_read().
#include "audio/mic.h"
#include "audio/pcm_ring.h"
#include "audio/karaoke_mix.h"
#include "platform/diag.h"
#include "OpenPDMFilter.h"
#include "display/hstx_arena.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/sync.h"
#include <string.h>

#define MIC_PIO       pio0
#define MIC_SM        1
#define MIC_CLK_PIN   28   // FW2 PDM mic clock (ref FW2Display MIC_CLK)
#define MIC_DATA_PIN  29   // FW2 PDM mic data  (ref FW2Display MIC_SIG_1; MIC_SIG_2 = 30)

// Decimation 64: PDM bit rate = 64 * 16000 = 1.024 MHz. The 2-instruction
// program emits one PDM clock per loop (2 PIO cycles/loop), so PIO clock =
// 2 * 1.024 MHz = 2.048 MHz. autopush 8 -> one byte per 8 PDM bits.
#define MIC_DECIMATION   64
#define MIC_PDM_HZ       (MIC_DECIMATION * 16000u)     // 1.024 MHz
#define MIC_PIO_HZ       (2u * MIC_PDM_HZ)             // 2.048 MHz

// One DMA half delivers 128 PCM samples (8 ms at 16 kHz); /64 => 8 PDM bytes
// per PCM sample => 1024 PDM bytes per half buffer.
#define MIC_PCM_PER_HALF 128
#define MIC_PDM_BYTES    (MIC_PCM_PER_HALF * (MIC_DECIMATION / 8))   // 1024

// Open_PDM_Filter_64 emits Fs/1000 samples and consumes (Fs/1000)*8 bytes/call.
#define MIC_SAMPLES_PER_CALL (16000u / 1000u)                       // 16
#define MIC_BYTES_PER_CALL   (MIC_SAMPLES_PER_CALL * (MIC_DECIMATION / 8))  // 128

// Nominal OpenPDM output volume (filter-internal scale). EMPIRICAL, on-device:
// the FW2 MEMS mics are very hot when close-talked (held like a handheld karaoke
// mic), so the monitor level must be low. NOTE: the earlier 16 (and 192/96/48)
// were tuned while the mic was effectively dead (RP2350 pad-ISO trap — see
// mic_init), so they read a constant DC, not real audio. With the mic genuinely
// live (2026-06-16), 16 clips/overpowers the movie; 8 is the on-device level. The
// kmix user gain (UP/DOWN) trims around this. MIC_PWR on via ioexp_init() at boot.
#define MIC_FILTER_VOLUME 8

// Noise gate: mute any 8 ms block whose peak is below MIC_GATE_PEAK, with a short
// release hold so vocal tails are not chopped. EMPIRICAL at MIC_FILTER_VOLUME=8;
// 500 is a starting point for a fairly noisy room (tune by ear: raise if room
// noise leaks through between vocals, lower if quiet speech onsets get clipped).
// Set MIC_GATE_PEAK to 0 to disable the gate entirely.
#define MIC_GATE_PEAK 500
#define MIC_GATE_HOLD 25       // blocks to stay open after the last loud one (~200 ms)

// PDM-in program: side-set bit 0 drives MIC_CLK; `in pins,1` samples MIC_DATA.
//   0: nop          side 1     ; clock high
//   1: in pins, 1   side 0     ; sample on the falling edge, clock low
// autopush at 8 packs PDM bits into bytes in the RX FIFO.
static const uint16_t pdm_instructions[] = {
    0xb042, // 0: nop          side 1   (mov y,y | side 1)
    0x4001, // 1: in pins, 1   side 0
};
static const struct pio_program pdm_program = {
    .instructions = pdm_instructions,
    .length = 2,
    .origin = -1,
};

// pdm_buf + pcm_storage live in the shared HSTX arena tail (hstx_arena.h): they are
// used ONLY in normal mode, where mic_init() runs and assigns them. In HDMI mode
// mic_init() is skipped, they stay NULL, and the arena tail holds island command
// words. Sizes/indexing are unchanged ([2][1024] and [2048]).
static uint8_t (*pdm_buf)[MIC_PDM_BYTES];
static int dma_ch[2] = { -1, -1 };
static uint pdm_offset;

#define MIC_PCM_RING_CAP 2048        // power of two, ~128 ms at 16 kHz
static int16_t *pcm_storage;
static pcm_ring_t pcm;

// The arena slots for pcm_storage / pdm_buf are sized [2048] i16 / [2][1024] u8.
_Static_assert(MIC_PDM_BYTES == 1024, "pdm_buf row size != arena slot");
_Static_assert(sizeof(uint8_t[2][MIC_PDM_BYTES]) == 2048, "pdm_buf size != arena slot");
_Static_assert(MIC_PCM_RING_CAP == 2048, "pcm_storage size != arena slot");
_Static_assert(sizeof(int16_t[MIC_PCM_RING_CAP]) == 4096, "pcm_storage size != arena slot");

static TPDMFilter_InitStruct filt;
static volatile bool running;
static volatile int gain_level = KMIX_GAIN_DEFAULT;
static volatile uint16_t peak_latch;
static int gate_hold;            // noise-gate release counter (core-1 IRQ only)

// Forward decl: mic_init() installs this handler before its definition below.
// Non-static because irq_set_exclusive_handler takes its address.
void mic_dma_irq_handler(void);

static void mic_filter_init(void) {
    filt.Fs = 16000;
    filt.LP_HZ = 8000;
    filt.HP_HZ = 10;
    filt.In_MicChannels = 1;
    filt.Out_MicChannels = 1;
    filt.Decimation = MIC_DECIMATION;
    filt.MaxVolume = 64;
    filt.Gain = 16;
    Open_PDM_Filter_Init(&filt);
}

void mic_init(void) {
    // Point the mic buffers at their arena-tail slots before first use. mic_init()
    // runs ONLY in normal mode, so this aliasing is safe (HDMI mode skips it; the tail
    // then holds island command words).
    pcm_storage = HSTX_ARENA_PCM_STORAGE;
    pdm_buf     = HSTX_ARENA_PDM_BUF;

    pcm_ring_init(&pcm, pcm_storage, MIC_PCM_RING_CAP);

    pdm_offset = pio_add_program(MIC_PIO, &pdm_program);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, pdm_offset, pdm_offset + 1);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, MIC_CLK_PIN);
    sm_config_set_in_pins(&c, MIC_DATA_PIN);
    sm_config_set_in_shift(&c, false, true, 8);        // MSB-first, autopush @ 8
    float div = (float)clock_get_hz(clk_sys) / (float)MIC_PIO_HZ;
    sm_config_set_clkdiv(&c, div);

    pio_gpio_init(MIC_PIO, MIC_CLK_PIN);
    // MIC_DATA is an input. On RP2350 a pad powers up with BOTH the input buffer
    // disabled AND the pad-isolation latch (PADS ISO, bit 8) engaged. Enabling the
    // input buffer alone is not enough — while ISO=1 the pad stays isolated and the
    // PIO reads a stuck-0, so the PDM line looks static and the filter emits pure
    // DC (silence). pio_gpio_init() clears ISO for the CLK pin; the data pin is not
    // funcsel'd to PIO, so we must clear its input enable AND its ISO latch by hand.
    gpio_set_input_enabled(MIC_DATA_PIN, true);
    hw_clear_bits(&pads_bank0_hw->io[MIC_DATA_PIN], PADS_BANK0_GPIO0_ISO_BITS);
    pio_sm_set_consecutive_pindirs(MIC_PIO, MIC_SM, MIC_CLK_PIN, 1, true);   // clk = output
    pio_sm_set_consecutive_pindirs(MIC_PIO, MIC_SM, MIC_DATA_PIN, 1, false); // data = input
    pio_sm_init(MIC_PIO, MIC_SM, pdm_offset, &c);

    dma_ch[0] = dma_claim_unused_channel(true);
    dma_ch[1] = dma_claim_unused_channel(true);

    // Filter (16 kHz mono, decimation 64) is (re)initialized here and on every
    // mic_start() so the delay line starts clean each karaoke session.
    mic_filter_init();

    // NOTE: the DMA_IRQ_1 handler is NOT installed here. The OpenPDM filter is
    // ~10% of a core; running it in an IRQ on core 0 preempts the MJPEG decode
    // and pushes it past the realtime budget (audio underruns/crackle). Instead
    // core 1 (the stream producer, which has spare CPU) services the IRQ — see
    // mic_core1_irq_init(), called from source_run(). Core 0 only does the cheap
    // mix (mic_read) in the audio refill.
    DIAG("mic: init (pio0 sm1, clk=%u data=%u, pdm=%u Hz)\n",
         MIC_CLK_PIN, MIC_DATA_PIN, (unsigned)MIC_PDM_HZ);
}

// Called ONCE from core 1 (source_run) at startup. Services the mic DMA
// half-completion IRQ on core 1 so the OpenPDM filter never steals core-0 decode
// time. Safe to enable permanently: the IRQ only fires while mic capture is
// active (mic_start/mic_stop on core 0 gate the DMA). DMA_IRQ_0 is core 0's
// audio engine; this is the independent DMA_IRQ_1.
void mic_core1_irq_init(void) {
    irq_set_exclusive_handler(DMA_IRQ_1, mic_dma_irq_handler);
    irq_set_priority(DMA_IRQ_1, 0x80);     // default; preempts core-1 USB polling
    irq_set_enabled(DMA_IRQ_1, true);
}

// Decimate one full PDM half-buffer (1024 bytes -> 128 PCM samples) and push to
// the ring. Runs in the DMA IRQ; OpenPDM /64 over 8 chunks of 128 bytes.
static void mic_filter_half(const uint8_t *src) {
    int16_t out[MIC_PCM_PER_HALF];
    uint16_t tmp[MIC_SAMPLES_PER_CALL];
    uint32_t outn = 0;
    for (uint32_t off = 0; off < MIC_PDM_BYTES; off += MIC_BYTES_PER_CALL) {
        Open_PDM_Filter_64((uint8_t *)(src + off), tmp, MIC_FILTER_VOLUME, &filt);
        for (uint32_t i = 0; i < MIC_SAMPLES_PER_CALL; i++)
            out[outn++] = (int16_t)tmp[i];
    }
    uint16_t pk = kmix_peak(out, MIC_PCM_PER_HALF);
    if (pk > peak_latch) peak_latch = pk;
#if MIC_GATE_PEAK
    // Open on a loud block, hold open through the release window, else mute so
    // the gaps between singing carry no hiss.
    if (pk >= MIC_GATE_PEAK)     gate_hold = MIC_GATE_HOLD;
    else if (gate_hold > 0)      gate_hold--;
    if (gate_hold == 0) memset(out, 0, sizeof out);
#endif
    pcm_ring_write(&pcm, out, MIC_PCM_PER_HALF);   // drop silently if ring full
}

// Per-channel: ack, reset write_addr so the chained re-trigger refills the same
// buffer (RP2350 chained DMA does NOT auto-reload write_addr), then filter it.
void mic_dma_irq_handler(void) {
    for (int b = 0; b < 2; b++) {
        if (dma_channel_get_irq1_status(dma_ch[b])) {
            dma_channel_acknowledge_irq1(dma_ch[b]);   // always clear the latch
            if (!running) continue;                    // core-0 stopped us: drop
            dma_channel_set_write_addr(dma_ch[b], pdm_buf[b], false);
            mic_filter_half(pdm_buf[b]);
        }
    }
}

// Configure both ping-pong DMA channels: PIO RX FIFO -> pdm_buf[b], chained,
// each raising DMA_IRQ_1 on completion.
static void mic_dma_configure(void) {
    for (int b = 0; b < 2; b++) {
        dma_channel_config dc = dma_channel_get_default_config(dma_ch[b]);
        channel_config_set_read_increment(&dc, false);
        channel_config_set_write_increment(&dc, true);
        channel_config_set_transfer_data_size(&dc, DMA_SIZE_8);
        channel_config_set_dreq(&dc, pio_get_dreq(MIC_PIO, MIC_SM, false));
        channel_config_set_chain_to(&dc, dma_ch[b ^ 1]);
        dma_channel_configure(dma_ch[b], &dc, pdm_buf[b],
                              &MIC_PIO->rxf[MIC_SM], MIC_PDM_BYTES, false);
        dma_channel_set_irq1_enabled(dma_ch[b], true);
    }
}

void mic_start(void) {
    if (running) return;
    // MIC_PWR is asserted once at boot by ioexp_init() and never toggled (the
    // MEMS mic rail draws negligible power; power-cycling it costs settle time).
    mic_filter_init();                 // clean filter delay line each session
    pcm_ring_reset(&pcm);
    peak_latch = 0;
    gate_hold = 0;
    pio_sm_set_enabled(MIC_PIO, MIC_SM, false);
    pio_sm_clear_fifos(MIC_PIO, MIC_SM);
    pio_sm_restart(MIC_PIO, MIC_SM);
    pio_sm_exec(MIC_PIO, MIC_SM, pio_encode_jmp(pdm_offset));
    mic_dma_configure();
    dma_channel_acknowledge_irq1(dma_ch[0]);    // clear any stale latch
    dma_channel_acknowledge_irq1(dma_ch[1]);
    // DMA_IRQ_1 is enabled permanently on core 1 (mic_core1_irq_init); we just
    // start the DMA here. Publish running=true + the DMA config before the first
    // completion fires on core 1.
    running = true;
    __dmb();
    dma_channel_start(dma_ch[0]);      // chain keeps both running forever
    pio_sm_set_enabled(MIC_PIO, MIC_SM, true);
    DIAG("mic: start\n");
}

void mic_stop(void) {
    if (!running) return;
    running = false;       // core-1 IRQ handler checks this and drops in-flight halves
    __dmb();
    // DMA_IRQ_1 stays enabled on core 1 (it only fires on a DMA completion, and
    // we abort the DMA below so no more completions occur).
    pio_sm_set_enabled(MIC_PIO, MIC_SM, false);
    dma_hw->abort = (1u << dma_ch[0]) | (1u << dma_ch[1]);
    while (dma_channel_is_busy(dma_ch[0]) || dma_channel_is_busy(dma_ch[1]))
        tight_loop_contents();
    dma_channel_acknowledge_irq1(dma_ch[0]);
    dma_channel_acknowledge_irq1(dma_ch[1]);
    DIAG("mic: stop\n");
}

bool mic_running(void) { return running; }

void mic_set_gain(int level) {
    if (level < 0) level = 0;
    if (level > KMIX_GAIN_MAX) level = KMIX_GAIN_MAX;
    gain_level = level;
}
int mic_gain(void) { return gain_level; }

uint16_t mic_peak(void) {
    uint16_t p = peak_latch;
    peak_latch = 0;
    return p;
}

// Filtering is DMA_IRQ_1-driven (mic_dma_irq_handler), so there is no core-0
// work to do per poll. Kept as a no-op so callers need not special-case it.
void mic_service(void) { }

// Pull filtered PCM for the mixer (called from the audio refill, DMA_IRQ_0).
uint32_t mic_read(int16_t *dst, uint32_t n) {
    return pcm_ring_read(&pcm, dst, n);
}
