#include "player/osd.h"
#include "display/st7796.h"
#include "display/hstx_dvi.h"
#include "display/dvi_osd.h"
#include "pico/time.h"
#include <stdbool.h>
#include <string.h>

static int vid_w, vid_h;
static bool shown, has_ttl;
static absolute_time_t expiry;

// DVI overlay-repaint state: when the movie fills the region there is no margin,
// so the OSD is overlaid on the bottom video rows and must be redrawn each frame
// (the decoder overwrites those rows). In margin mode the OSD persists and these
// are unused.
enum { DK_NONE, DK_TEXT, DK_PROG };
static int dvi_kind;
static bool dvi_overlay;
static char dvi_text[96];   // sized to match the player's progress label buffer
static uint32_t dvi_cur, dvi_total;

static int bar_h(void) { return (ST7796_H - vid_h) / 2; }

// DVI movie height (center-cropped to the region); 0 before geometry is set.
static int dvi_mh(void) { return hstx_dvi_video_h(); }

void osd_set_geometry(int video_w, int video_h) {
    // paint_bars is cached: if the next file has identical bars, the caller's
    // repaint is a no-op and would leave a stale sticky message on screen.
    // Erase it ourselves in that case; for different geometry the caller's
    // bar repaint wipes it. (The DVI region clear in hstx_dvi_set_geometry
    // wipes any stale DVI OSD regardless.)
    if (shown && video_w == vid_w && video_h == vid_h) osd_clear();
    vid_w = video_w;
    vid_h = video_h;
    shown = false;
    dvi_kind = DK_NONE;
    dvi_overlay = false;
}

// Home screen uses the whole display: LCD 480x320, DVI region at its max.
void osd_geometry_for_home(void) {
    st7796_bars_invalidate();
    hstx_dvi_set_geometry(HSTX_VID_W_MAX, HSTX_VID_H_MAX);
    osd_set_geometry(ST7796_W, ST7796_H);
}

void osd_show(const char *msg, uint32_t ttl_ms) {
    if (shown) osd_clear();                     // wipe the previous overlay
    if (vid_h > 0 && bar_h() > 0) {             // LCD: only when letterboxed
        int scale = bar_h() >= 18 ? 2 : 1;
        st7796_draw_text(8, ST7796_H - bar_h() / 2 - 4 * scale, scale,
                         0xFFFF, 0x0000, msg);
    }
    if (dvi_mh() > 0) {                          // DVI: margin or overlay
        // Region height is MODE-DEPENDENT (272 plain / 264 HDMI): rows past it
        // land on scanout command words in the HDMI layout and kill the signal.
        dvi_osd_text_msg(hstx_dvi_region_base(), hstx_dvi_video_stride(),
                         HSTX_VID_W_MAX, hstx_dvi_region_h(), dvi_mh(), msg);
        dvi_osd_strip_h(hstx_dvi_region_h(), dvi_mh(), &dvi_overlay);
        dvi_kind = DK_TEXT;                      // only when a DVI draw happened
        strncpy(dvi_text, msg, sizeof dvi_text - 1);
        dvi_text[sizeof dvi_text - 1] = 0;
    }
    shown = true;
    has_ttl = ttl_ms != 0;
    if (has_ttl) expiry = make_timeout_time_ms(ttl_ms);
}

void osd_clear(void) {
    if (!shown) return;
    shown = false;
    st7796_bars_invalidate();
    st7796_paint_bars(vid_w, vid_h, 0x0000);
    // Margin mode: re-black the DVI strip (nothing else writes there). Overlay
    // mode: the next decoded frame restores the video rows, so do nothing.
    if (!dvi_overlay && dvi_mh() > 0)
        dvi_osd_clear_strip(hstx_dvi_region_base(), hstx_dvi_video_stride(),
                            HSTX_VID_W_MAX, hstx_dvi_region_h(), dvi_mh());
    dvi_kind = DK_NONE;
    dvi_overlay = false;
}

void osd_show_progress(uint32_t cur, uint32_t total, const char *text,
                       uint32_t ttl_ms) {
    if (shown) osd_clear();
    if (vid_h > 0 && bar_h() > 0) {             // LCD: only when letterboxed
        int bh = bar_h();
        int y0 = ST7796_H - bh;
        st7796_draw_text(8, y0 + 1, 1, 0xFFFF, 0x0000, text);
        int bar_x = 8, bar_w = ST7796_W - 16;
        int bar_y = y0 + 11, bar_height = bh - 13;
        if (bar_height < 4) {
            bar_height = bh >= 8 ? 6 : bh - 2;
            bar_y = ST7796_H - bar_height - 1;
        }
        uint32_t fill = total ? (uint32_t)((uint64_t)bar_w * cur / total) : 0;
        if (fill > (uint32_t)bar_w) fill = (uint32_t)bar_w;
        st7796_fill_rect(bar_x, bar_y, bar_w, bar_height, 0x0C63);
        if (fill) st7796_fill_rect(bar_x, bar_y, (int)fill, bar_height, 0xFFFF);
    }
    if (dvi_mh() > 0) {                          // DVI: margin or overlay
        dvi_osd_progress(hstx_dvi_region_base(), hstx_dvi_video_stride(),
                         HSTX_VID_W_MAX, hstx_dvi_region_h(), dvi_mh(),
                         cur, total, text);
        dvi_osd_strip_h(hstx_dvi_region_h(), dvi_mh(), &dvi_overlay);
        dvi_kind = DK_PROG;                      // only when a DVI draw happened
        dvi_cur = cur;
        dvi_total = total;
        strncpy(dvi_text, text, sizeof dvi_text - 1);
        dvi_text[sizeof dvi_text - 1] = 0;
    }
    shown = true;
    has_ttl = ttl_ms != 0;
    if (has_ttl) expiry = make_timeout_time_ms(ttl_ms);
}

void osd_dvi_frame_done(void) {
    if (!shown || !dvi_overlay || dvi_mh() <= 0) return;
    uint16_t *b = hstx_dvi_region_base();
    int st = hstx_dvi_video_stride();
    if (dvi_kind == DK_TEXT)
        dvi_osd_text_msg(b, st, HSTX_VID_W_MAX, hstx_dvi_region_h(), dvi_mh(),
                         dvi_text);
    else if (dvi_kind == DK_PROG)
        dvi_osd_progress(b, st, HSTX_VID_W_MAX, hstx_dvi_region_h(), dvi_mh(),
                         dvi_cur, dvi_total, dvi_text);
}

void osd_tick(void) {
    if (shown && has_ttl && time_reached(expiry)) osd_clear();
}

int osd_visible(void) { return shown; }

void osd_home_repaint(int lcd, int dvi) {
    if (!shown || dvi_kind != DK_TEXT) return;   // progress never shows on home
    if (lcd) st7796_draw_text(8, ST7796_H - 28, 2, 0xFFFF, 0x0000, dvi_text);
    if (dvi) dvi_osd_text(hstx_dvi_region_base(), hstx_dvi_video_stride(),
                          HSTX_VID_W_MAX, hstx_dvi_region_h(),
                          8, hstx_dvi_region_h() - 28, 2, 0xFFFF, 0x0000,
                          dvi_text);
}
