#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "platform/board.h"
#include "platform/charger_bq25896.h"
#include "platform/diag.h"
#include "display/st7796.h"
#include "display/hstx_dvi.h"
#include "platform/ioexp_pcal6524.h"
#include "audio/audio.h"
#include "audio/mic.h"
#include "audio/audio_hdmi.h"
#include "audio/hdmi_audio_ring.h"
#include "audio/adpcm_byte_ring.h"
#include "platform/psram.h"
#include "player/player.h"
#include "player/hdmi_mode.h"
#include "player/config_store.h"
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "input/ir_nec.h"
#include "hardware/clocks.h"

// Core 1 runs FatFs -> disk_read -> usb_msc_read/usb_msc_task() nested. The
// default 4 KB scratch_y stack overflows during the first directory scan
// (observed: SP 552 bytes past the bottom, core 1 wedged in f_readdir) — give
// it a real stack in main SRAM.
static uint32_t core1_stack[4096];   // 16 KB

// Boot-latched output mode, read from the persisted config sector (STAR + OK
// at runtime rewrites it via config_save_and_reboot). Latched on the first
// call — which happens in main() on core 0 before core 1 launches — and
// constant for program life. Invalid/absent sector -> normal mode.
bool hdmi_audio_mode(void) {
    static bool latched, mode;
    if (!latched) { mode = config_load_hdmi_audio() != 0; latched = true; }
    return mode;
}

// The 48 kHz stereo ring drained by the HDMI refresh IRQ. File scope (defined once)
// so it outlives main(); only touched in HDMI mode. It must be its OWN buffer — it
// CANNOT share the HSTX arena, because in HDMI mode the whole arena is the live island
// command buffer (an earlier attempt to alias it into the arena tail corrupted the
// scanout and dropped HDMI lock). Sized (2048 frames ~= 43 ms) to ride through the
// ~32 ms MJPEG inter-frame decode gap without underrunning.
static hdmi_audio_ring_t g_hdmi_ring;

// The core0->core1 ADPCM byte staging ring. Core 0 (feed_audio) stages raw bytes here;
// core 1's refresh IRQ calls audio_hdmi_topup() to drain them into the 48k ring.
static adpcm_byte_ring_t g_adpcm_byte_ring;

// Shared PSRAM bring-up: identical in both modes. On fault paints the red
// PSRAM-FAULT screen and spins forever (LCD only — HDMI mode has no LCD, but the
// stream ring is dead either way, so we still park here).
static void psram_bringup_or_die(void) {
    size_t psram_bytes = psram_init();
    DIAG("psram: %u bytes\n", (unsigned)psram_bytes);
    int mt = psram_bytes ? psram_memtest(psram_bytes) : -1;
    DIAG("psram: memtest %s\n", mt == 0 ? "PASS" : "FAIL");
    if (psram_bytes < STREAM_RING_SIZE || mt != 0) {
        // The stream buffer lives in PSRAM: without it the player is dead.
        st7796_fill_screen(0x00F8);   // red (big-endian RGB565)
        st7796_draw_text(60, 150, 3, 0xFFFF, 0x00F8, "PSRAM FAULT");
        board_backlight_set(255);
        for (;;) tight_loop_contents();
    }
}

// Core-1 entry in HDMI mode: attach the per-frame refresh IRQ to THIS core (so the
// refresh + audio topup run off core 0), then run the normal USB/flash source loop.
static void core1_hdmi_entry(void) {
    hstx_dvi_hdmi_irq_attach_this_core();
    source_run();
}

int main(void) {
    board_init();
    DIAG("FreeWili movie player: boot (stage 4)\n");
    DIAG("clk_sys=%u kHz\n", (unsigned)(clock_get_hz(clk_sys) / 1000));

    ioexp_init();   // PCAL6524 defaults: MIC_PWR + IR_PWR on, SCREEN_nRST released

    if (hdmi_audio_mode()) {
        // HDMI-audio mode: NO LCD, NO codec, NO mic. The movie's video scans out
        // of the HSTX island buffer and its audio rides the TERC4 data islands.
        // audio_init() is skipped so the codec never claims DMA_IRQ_0 (the HDMI
        // refresh IRQ owns it instead).
        DIAG("mode: HDMI-AUDIO (config)\n");
        ir_init();                       // PIO+DMA IR capture (pio1); core-0 polled
        charger_bq25896_dump_status();   // one-line battery/rail snapshot at boot

        psram_bringup_or_die();

        hdmi_ring_init(&g_hdmi_ring);
        // ADPCM staging buffer: 64 KB of PSRAM directly above the (4 MB) stream
        // ring — big enough to hold the fwmv ~1 s audio interleave lead (~8 KB)
        // while playout is held for the first video frame. Both cores reach it
        // through the shared XIP cache (same mechanism as the stream ring).
        adpcm_byte_ring_init(&g_adpcm_byte_ring,
                             (uint8_t *)(PSRAM_BASE + STREAM_RING_SIZE),
                             64u * 1024u);
        hstx_dvi_set_hdmi_ring(&g_hdmi_ring);   // BEFORE hstx_dvi_init_hdmi_audio()
        audio_hdmi_init(&g_hdmi_ring, &g_adpcm_byte_ring);
        hstx_dvi_set_hdmi_topup(audio_hdmi_topup);     // refresh IRQ refills JIT (core 1)
        hstx_dvi_init_hdmi_audio(HSTX_VID_W_MAX, HSTX_HDMI_VID_H);
        DIAG("hstx: HDMI-audio up, clk_hstx=%u kHz\n",
             (unsigned)(clock_get_hz(clk_hstx) / 1000));

        multicore_launch_core1_with_stack(core1_hdmi_entry, core1_stack,
                                          sizeof core1_stack);   // attach IRQ + USB/flash
        player_loop();                   // never returns
    } else {
        st7796_init();
        audio_init();
        mic_init();
        ir_init();                       // PIO+DMA IR capture (pio1); core-0 polled
        charger_bq25896_dump_status();   // one-line battery/rail snapshot at boot

        psram_bringup_or_die();

        // Start the DVI scanout (default output = Both). clk_hstx = clk_sys/2 = 126
        // MHz inside; the framebuffer scans out of SRAM, so this does not touch the
        // QMI (board reflashes normally). Video region is black until the first frame.
        hstx_dvi_init(HSTX_VID_W_MAX, HSTX_VID_H_MAX);
        DIAG("hstx: DVI up, clk_hstx=%u kHz\n", (unsigned)(clock_get_hz(clk_hstx) / 1000));

        multicore_launch_core1_with_stack(source_run, core1_stack,
                                          sizeof core1_stack);   // USB host / flash rig
        player_loop();                   // never returns
    }
}
