// src/display/hstx_modes.h — shared HSTX 640x480p60 mode constants.
//
// Pure refactor: these #defines were duplicated between hstx_dvi.c and the spike's
// hstx_audio_islands.c (identical values in both). Extracted here verbatim so both
// the plain-DVI scanout builder and the TERC4 data-island line builders share ONE
// definition (DRY). No values changed.
//
// NOTE: third_party/pico_hdmi/include/pico_hdmi/video_output.h defines its OWN
// MODE_H_*/MODE_V_* macros (same 640x480 values). That header is included ONLY by
// the vendored hstx_packet.c / hstx_data_island_queue.c, which do NOT include this
// header — so the two definition sites never collide in a single translation unit.
#ifndef HSTX_MODES_H
#define HSTX_MODES_H

// ----------------------------------------------------------------------------
// DVI/HDMI control symbols (10-bit TMDS control characters, one per lane).
#define TMDS_CTRL_00 0x354u
#define TMDS_CTRL_01 0x0abu
#define TMDS_CTRL_10 0x154u
#define TMDS_CTRL_11 0x2abu

// Per-line sync words (lane0 = ctrl, lanes1&2 = blanking). V/H = vsync/hsync active.
#define SYNC_V0_H0 (TMDS_CTRL_00 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V0_H1 (TMDS_CTRL_01 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H0 (TMDS_CTRL_10 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))
#define SYNC_V1_H1 (TMDS_CTRL_11 | (TMDS_CTRL_00 << 10) | (TMDS_CTRL_00 << 20))

// HDMI data-island preamble, vsync inactive / hsync asserted: lane0=CTRL_10,
// lanes1&2=CTRL_01 (precedes a data island inside the HSYNC pulse).
#define PREAMBLE_V1_H0 (TMDS_CTRL_10 | (TMDS_CTRL_01 << 10) | (TMDS_CTRL_01 << 20))

// HDMI video preamble + guard band, emitted before the active pixels in HDMI mode
// (required once any data island is present). Vsync+hsync inactive (back porch).
#define VIDEO_PREAMBLE_V1_H1 (TMDS_CTRL_11 | (TMDS_CTRL_01 << 10) | (TMDS_CTRL_00 << 20))
#define VIDEO_GUARD_BAND     (0x2CCu | (0x133u << 10) | (0x2CCu << 20))
#define W_VIDEO_PREAMBLE   8
#define W_VIDEO_GUARD_BAND 2

// HDMI data-island framing widths (preamble + 36-word TERC4 island). Guarded so a
// translation unit that ALSO includes pico_hdmi/hstx_packet.h (which defines the
// identical W_DATA_ISLAND = 2+32+2 = 36) does not trip a -Werror redefinition warning.
#ifndef W_PREAMBLE
#define W_PREAMBLE           8
#endif
#ifndef W_DATA_ISLAND
#define W_DATA_ISLAND        36
#endif

// ----------------------------------------------------------------------------
// 640x480p60 VESA timing.
#define MODE_H_FRONT_PORCH   16
#define MODE_H_SYNC_WIDTH    96
#define MODE_H_BACK_PORCH    48
#define MODE_H_ACTIVE_PIXELS 640
#define MODE_V_FRONT_PORCH   10
#define MODE_V_SYNC_WIDTH    2
#define MODE_V_BACK_PORCH    33
#define MODE_V_ACTIVE_LINES  480
#define MODE_V_TOTAL (MODE_V_FRONT_PORCH + MODE_V_SYNC_WIDTH + MODE_V_BACK_PORCH + MODE_V_ACTIVE_LINES)
// Framebuf "line slot" index where the active region begins (after FP+VSYNC+BP). The
// island provider / payload-offset table are indexed by this whole-frame line number.
#define MODE_V_ACTIVE_BASE (MODE_V_FRONT_PORCH + MODE_V_SYNC_WIDTH + MODE_V_BACK_PORCH)

// ----------------------------------------------------------------------------
// HSTX command-word opcodes (top nibble of a command dword).
#define HSTX_CMD_RAW         (0x0u << 12)
#define HSTX_CMD_RAW_REPEAT  (0x1u << 12)
#define HSTX_CMD_TMDS        (0x2u << 12)
#define HSTX_CMD_TMDS_REPEAT (0x3u << 12)

#endif // HSTX_MODES_H
