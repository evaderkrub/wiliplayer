// src/display/hstx_audio_islands.c
#include "display/hstx_audio_islands.h"
// Shared 640x480p60 control symbols, sync words, HDMI preamble/guard band, HSTX
// command opcodes, and H timing — same defines hstx_dvi.c uses (identical values),
// extracted into hstx_modes.h so both share ONE definition (DRY).
#include "display/hstx_modes.h"

unsigned audio_build_island_border_line(uint32_t *buf, const uint32_t *di_words) {
    const uint32_t border2 = 0u;   // black RGB565, both pixels
    unsigned k = 0;
    // front porch (hsync inactive)
    buf[k++] = HSTX_CMD_RAW_REPEAT | MODE_H_FRONT_PORCH; buf[k++] = SYNC_V1_H1;
    // data-island preamble (8 px, hsync region)
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_PREAMBLE;         buf[k++] = PREAMBLE_V1_H0;
    // the 36-word data island (each word = one pixel of raw TERC4 symbols)
    buf[k++] = HSTX_CMD_RAW | W_DATA_ISLAND;
    for (int i = 0; i < W_DATA_ISLAND; i++) buf[k++] = di_words[i];
    // remainder of the 96-px hsync pulse
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_SYNC_WIDTH - W_PREAMBLE - W_DATA_ISLAND);
    buf[k++] = SYNC_V1_H0;
    // back porch (shortened) + HDMI video preamble + guard band before the border
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_BACK_PORCH - W_VIDEO_PREAMBLE - W_VIDEO_GUARD_BAND);
    buf[k++] = SYNC_V1_H1;
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_VIDEO_PREAMBLE;   buf[k++] = VIDEO_PREAMBLE_V1_H1;
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_VIDEO_GUARD_BAND; buf[k++] = VIDEO_GUARD_BAND;
    // full-width black border (this is a video data period in HDMI mode)
    buf[k++] = HSTX_CMD_TMDS_REPEAT | MODE_H_ACTIVE_PIXELS; buf[k++] = border2;
    return k;
}

unsigned audio_build_island_blank_line(uint32_t *buf, const uint32_t *di_words) {
    unsigned k = 0;
    // front porch (hsync inactive, vsync inactive)
    buf[k++] = HSTX_CMD_RAW_REPEAT | MODE_H_FRONT_PORCH; buf[k++] = SYNC_V1_H1;
    // data-island preamble (8 px, hsync region)
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_PREAMBLE;         buf[k++] = PREAMBLE_V1_H0;
    // the 36-word data island (each word = one pixel of raw TERC4 symbols)
    buf[k++] = HSTX_CMD_RAW | W_DATA_ISLAND;
    for (int i = 0; i < W_DATA_ISLAND; i++) buf[k++] = di_words[i];
    // remainder of the 96-px hsync pulse
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_SYNC_WIDTH - W_PREAMBLE - W_DATA_ISLAND);
    buf[k++] = SYNC_V1_H0;
    // back porch + (where active would be): all blanking control. A vblank line has
    // no video data period, so NO video preamble/guard band/pixels here.
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_BACK_PORCH + MODE_H_ACTIVE_PIXELS);
    buf[k++] = SYNC_V1_H1;
    return k;   // 2 + 2 + 1 + 36 + 2 + 2 = 45
}

unsigned audio_build_island_video_line(uint32_t *buf, const uint32_t *di_words,
                                       int vid_w, int hborder_l, int hborder_r,
                                       uint16_t **video_px_out) {
    const uint32_t border2 = 0u;   // black RGB565, both pixels
    unsigned k = 0;
    // front porch (hsync inactive)
    buf[k++] = HSTX_CMD_RAW_REPEAT | MODE_H_FRONT_PORCH; buf[k++] = SYNC_V1_H1;
    // data-island preamble (8 px, hsync region)
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_PREAMBLE;         buf[k++] = PREAMBLE_V1_H0;
    // the 36-word data island (each word = one pixel of raw TERC4 symbols)
    buf[k++] = HSTX_CMD_RAW | W_DATA_ISLAND;
    for (int i = 0; i < W_DATA_ISLAND; i++) buf[k++] = di_words[i];
    // remainder of the 96-px hsync pulse
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_SYNC_WIDTH - W_PREAMBLE - W_DATA_ISLAND);
    buf[k++] = SYNC_V1_H0;
    // back porch (shortened) + HDMI video preamble + guard band before the pixels
    buf[k++] = HSTX_CMD_RAW_REPEAT | (MODE_H_BACK_PORCH - W_VIDEO_PREAMBLE - W_VIDEO_GUARD_BAND);
    buf[k++] = SYNC_V1_H1;
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_VIDEO_PREAMBLE;   buf[k++] = VIDEO_PREAMBLE_V1_H1;
    buf[k++] = HSTX_CMD_RAW_REPEAT | W_VIDEO_GUARD_BAND; buf[k++] = VIDEO_GUARD_BAND;
    // left black border (TMDS_REPEAT: one word -> N pixels)
    buf[k++] = HSTX_CMD_TMDS_REPEAT | hborder_l; buf[k++] = border2;
    // the stored video run: vid_w RGB565 pixels (two per dword), initialised black
    buf[k++] = HSTX_CMD_TMDS | vid_w;
    uint16_t *px = (uint16_t *)&buf[k];
    if (video_px_out) *video_px_out = px;
    for (int x = 0; x < vid_w; x++) px[x] = 0x0000;
    k += (unsigned)vid_w / 2;
    // right black border
    buf[k++] = HSTX_CMD_TMDS_REPEAT | hborder_r; buf[k++] = border2;
    return k;
}
