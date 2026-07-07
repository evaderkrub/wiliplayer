// src/stream/source_flash.c — Gate A source: pushes the FWMV v2 blob at
// 0x10100000 (tools/flash_movie.ps1) through the stream ring forever, looping.
// Exercises the full ring/player/audio pipeline with zero USB variables.
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "input/ir_nec.h"
#include "video/fwmv.h"
#include "platform/diag.h"
#include "audio/mic.h"
#include "hardware/regs/addressmap.h"
#include "hardware/sync.h"
#include "pico/stdlib.h"
#include <stdio.h>

#define FWMV_FLASH_OFFSET 0x100000u
#define FWMV_FLASH_MAX    (15u * 1024u * 1024u)
#define FLASH_MOVIE_NAME  "MOVIE.FWMV"

void source_run(void) {
    mic_core1_irq_init();   // service the mic decimation IRQ on core 1, not core 0
    const uint8_t *blob = (const uint8_t *)(XIP_BASE + FWMV_FLASH_OFFSET);
    uint32_t len = fwmv_v2_stream_length(blob, FWMV_FLASH_MAX);
    if (!len) {
        DIAG("c1: no FWMV v2 movie at 0x10100000 (re-run tools/convert.ps1 + flash_movie.ps1)\n");
        for (;;) tight_loop_contents();    // player shows the wait screen
    }
    DIAG("c1: flash source, stream=%u bytes\n", (unsigned)len);

    // Publish a one-entry playlist so the consumer boots into the home screen
    // (the flash blob carries no filename, so use a literal). list_gen bumps
    // LAST — names complete before the gen the consumer keys off (see source.h).
    snprintf((char *)g_source.list_names[0], sizeof g_source.list_names[0], "%s", FLASH_MOVIE_NAME);
    g_source.list_count = 1;
    __dmb();
    g_source.list_gen++;
    snprintf((char *)g_source.cur_name, sizeof g_source.cur_name, "%s", FLASH_MOVIE_NAME);
    __dmb();                             // publish payload before gen/state are visible

    for (;;) {
        // Idle at home until the consumer picks the (only) movie.
        g_source.state = SRC_HOME;
        uint32_t play_seen = g_source.play_req;
        while (g_source.play_req == play_seen) tight_loop_contents();

        uint32_t skip_seen = g_source.skip_req;
        uint32_t home_seen = g_source.home_req;
        source_begin_session();
        bool home = false;
        while (!home) {
            uint32_t off = 0;
            while (off < len) {
                if (g_source.home_req != home_seen) {   // user pressed HOME -> idle
                    home = true;
                    break;
                }
                if (g_source.skip_req != skip_seen) {   // player choked: restart blob
                    skip_seen = g_source.skip_req;
                    source_abort_session();
                    source_begin_session();
                    break;
                }
                uint32_t w = sring_write(blob + off, len - off);
                off += w;
                if (!w) tight_loop_contents();
            }
            // whole file pushed (or resync): loop — next header follows in-stream
        }
        // HOME: park the consumer's session and return to the SRC_HOME idle above.
        source_abort_session();
    }
}
