// src/display/hstx_audio_islands.h — build a border scanline carrying a TERC4 data island.
#ifndef HSTX_AUDIO_ISLANDS_H
#define HSTX_AUDIO_ISLANDS_H
#include <stdint.h>

// Within-line dword offset of the 36-word data-island payload (right after the
// HSTX_CMD_RAW|36 command word): front porch cmd+sync (2) + preamble cmd+sync (2)
// + RAW cmd (1) = 5. Identical in both builders, so a refresh can locate an
// island's payload as line_base_offset + AUDIO_ISLAND_PAYLOAD_OFFSET.
#define AUDIO_ISLAND_PAYLOAD_OFFSET 5u

// Emit ONE complete non-video (black-border) scanline that carries a data island
// (36 words from hstx_encode_data_island) inside its HSYNC, into buf[]. Matches
// hstx_dvi.c's command/sync conventions (no HSTX_CMD_NOP). Returns dwords written.
unsigned audio_build_island_border_line(uint32_t *buf, const uint32_t *di_words);

// Emit ONE complete VIDEO scanline that ALSO carries a 36-word data island in its
// HSYNC, into buf[]. Layout: front porch + island-in-HSYNC + shortened back porch +
// HDMI video preamble + guard band + left black border + a TMDS run of vid_w pixels
// (initialised black) + right black border. Identical command/sync conventions to
// hstx_dvi.c so the uniform per-line island slot keeps every active line the same
// length. *video_px_out (if non-NULL) is set to the pixel(0) pointer of the vid_w
// TMDS run so the caller can record g_region_base. Returns dwords written
// (= 54 + vid_w/2).
unsigned audio_build_island_video_line(uint32_t *buf, const uint32_t *di_words,
                                       int vid_w, int hborder_l, int hborder_r,
                                       uint16_t **video_px_out);

// Emit ONE complete VERTICAL-BLANKING scanline (no active video) carrying a 36-word
// data island in its HSYNC, into buf[]. vsync INACTIVE (for front/back-porch lines).
// Layout: front porch + island-in-HSYNC + the remaining back-porch+active width as
// blanking control (no video preamble/guard band, since a blanking line has no video
// data period). Used to spread audio islands through the back porch so audio delivery
// stays uniform across the frame (no per-frame audio gap). Payload at
// AUDIO_ISLAND_PAYLOAD_OFFSET, same as the other builders. Returns dwords written (= 45).
unsigned audio_build_island_blank_line(uint32_t *buf, const uint32_t *di_words);

#endif
