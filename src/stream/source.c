// src/stream/source.c — shared source control block + session handshake.
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "pico/stdlib.h"

source_ctrl_t g_source;
seek_index_t g_seek_index;

void source_abort_session(void) {
    g_source.state = SRC_NO_MEDIA;
    g_source.req_gen++;
}

void source_begin_session(void) {
    while (g_source.ack_gen != g_source.req_gen) tight_loop_contents();
    sring_reset();
    g_source.state = SRC_STREAMING;
}
