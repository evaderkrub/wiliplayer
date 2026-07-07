// src/player/home.c — home screen glue. Pure layout/selection/border math lives
// in home_ui.c; this draws it on the LCD (st7796, big-endian) and the DVI video
// region (dvi_osd, native-endian) per out_mode, and runs the IR loop. Border is
// drawn as color-cycling perimeter cells; only the border repaints per tick.
#include "player/home.h"
#include "player/home_ui.h"
#include "player/player.h"
#include "player/hdmi_mode.h"
#include "player/out_mode.h"
#include "player/osd.h"
#include "stream/source.h"
#include "display/st7796.h"
#include "display/hstx_dvi.h"
#include "display/dvi_osd.h"
#include "input/ir_nec.h"
#include "input/ir_roku.h"
#include "platform/board.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>

#define HOME_ROWS      8
#define BORDER_T       6           // border thickness (px)
#define ANIM_MS        80          // border animation tick
#define ROW_H          26          // list row pitch (px) on the LCD
#define LIST_X         16
#define LIST_Y0        58          // first row y
#define TITLE_SCALE    2
#define ROW_SCALE      2

static int s_border = BORDER_RAINBOW;       // persists across HOME visits

// Sink flags, HDMI-mode aware: HDMI mode has no LCD (st7796 never initialized —
// touching it wedges the SPI) and ALWAYS shows the home screen on the TV,
// regardless of the persisted out_mode. Region height must come from
// hstx_dvi_region_h() (272 plain DVI / 264 HDMI): rows past the region land on
// scanout command words in the HDMI layout (same bug class as the OSD fix).
static int home_lcd(void) {
    return !hdmi_audio_mode() && out_mode_lcd_active(player_out_mode());
}
static int home_dvi(void) {
    return hdmi_audio_mode() || out_mode_dvi_active(player_out_mode());
}

static uint16_t be(uint16_t native) { return (uint16_t)((native >> 8) | (native << 8)); }

// Repaint the active OSD banner after a full home redraw (which wipes the DVI
// copy) and tick its TTL (nothing else runs osd_tick on the home screen). The
// LCD draw ignores out_mode: arming the mode-switch prompt forces the
// backlight on precisely so a DVI-only user can see it on the handheld too.
static void home_osd_repaint(void) {
    osd_home_repaint(!hdmi_audio_mode(), home_dvi());
}

// One row's display text into buf (uppercased, ".fwmv" stripped, truncated).
static void entry_text(const home_ui_t *ui, int idx, char *buf, int cap) {
    if (idx == 0) { snprintf(buf, cap, "> BUTTON GUIDE"); return; }
    if (idx == 1) {
        snprintf(buf, cap, "> KARAOKE MODE: %s",
                 player_karaoke_enabled() ? "ON" : "OFF");
        return;
    }
    int fi = home_ui_movie_index(ui, idx);
    char name[64];
    snprintf(name, sizeof name, "%s", (const char *)g_source.list_names[fi]);
    size_t n = strlen(name);
    if (n > 5 && strcasecmp(name + n - 5, ".fwmv") == 0) name[n - 5] = 0;
    for (char *p = name; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    snprintf(buf, cap, "%s", name);
}

// ---- border: walk the perimeter in BORDER_T-sized cells, color each ----
static void draw_border(int style, int phase) {
    int lcd = home_lcd();
    int dvi = home_dvi();
    uint16_t *db = hstx_dvi_region_base();
    int dstride = hstx_dvi_video_stride();
    int dW = HSTX_VID_W_MAX, dH = hstx_dvi_region_h();

    int cx = ST7796_W / BORDER_T, cy = ST7796_H / BORDER_T;
    int ncells = 2 * cx + 2 * cy;
    int cell = 0;
    // top edge (horizontal — cx*BORDER_T == ST7796_W exactly, no gap)
    for (int i = 0; i < cx; i++, cell++) {
        uint16_t c = home_ui_border_color(style, cell, ncells, phase);
        if (lcd) st7796_fill_rect(i*BORDER_T, 0, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   i*BORDER_T*dW/ST7796_W, 0, BORDER_T, BORDER_T, c);
    }
    // right edge: last cell extends to panel bottom to close the 2px remainder
    for (int i = 0; i < cy; i++, cell++) {
        uint16_t c = home_ui_border_color(style, cell, ncells, phase);
        int h = (i == cy-1) ? ST7796_H - i*BORDER_T : BORDER_T;
        int dh = (i == cy-1) ? dH - i*BORDER_T*dH/ST7796_H : BORDER_T;
        if (lcd) st7796_fill_rect(ST7796_W-BORDER_T, i*BORDER_T, BORDER_T, h, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   dW-BORDER_T, i*BORDER_T*dH/ST7796_H, BORDER_T, dh, c);
    }
    // bottom edge (horizontal — exact, no gap)
    for (int i = 0; i < cx; i++, cell++) {
        uint16_t c = home_ui_border_color(style, cell, ncells, phase);
        int x = (cx-1-i)*BORDER_T;
        if (lcd) st7796_fill_rect(x, ST7796_H-BORDER_T, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   x*dW/ST7796_W, dH-BORDER_T, BORDER_T, BORDER_T, c);
    }
    // left edge: last cell extends to panel top to close the 2px remainder
    for (int i = 0; i < cy; i++, cell++) {
        uint16_t c = home_ui_border_color(style, cell, ncells, phase);
        int y = (cy-1-i)*BORDER_T;
        int h = (i == cy-1) ? y + BORDER_T : BORDER_T;
        int dy = y*dH/ST7796_H;
        int dh = (i == cy-1) ? dy + BORDER_T : BORDER_T;
        if (lcd) st7796_fill_rect(0, y, BORDER_T, h, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   0, dy, BORDER_T, dh, c);
    }
}

// draw both sinks: clear interior, title, accent rule, list rows, scroll hint
static void draw_screen(const home_ui_t *ui) {
    int lcd = home_lcd();
    int dvi = home_dvi();
    uint16_t *db = hstx_dvi_region_base();
    int ds = hstx_dvi_video_stride();
    int dW = HSTX_VID_W_MAX, dH = hstx_dvi_region_h();

    if (lcd) st7796_fill_rect(BORDER_T, BORDER_T, ST7796_W-2*BORDER_T,
                              ST7796_H-2*BORDER_T, be(0x0000));
    if (dvi) dvi_osd_fill_rect(db, ds, dW, dH, BORDER_T, BORDER_T,
                               dW-2*BORDER_T, dH-2*BORDER_T, 0x0000);

    if (lcd) {
        st7796_draw_text(LIST_X, 16, TITLE_SCALE, be(0xFFFF), be(0x0000),
                         "THE WILI PLAYER");
        st7796_fill_rect(LIST_X, 44, ST7796_W-2*LIST_X, 2, be(0x2104));
    }
    if (dvi) {
        dvi_osd_text(db, ds, dW, dH, LIST_X, 14, TITLE_SCALE, 0xFFFF, 0x0000,
                     "THE WILI PLAYER");
        dvi_osd_fill_rect(db, ds, dW, dH, LIST_X, 40, dW-2*LIST_X, 2, 0x2104);
    }

    // No media: the only list entry is the insert-USB prompt. The pinned Button
    // Guide / Karaoke rows are hidden (and made inert in home_run) until a drive
    // is present, so the screen reads as a clean "insert USB drive".
    if (g_source.list_count == 0) {
        if (lcd) st7796_draw_text(LIST_X, LIST_Y0, ROW_SCALE, be(0xFD20),
                                  be(0x0000), "INSERT USB DRIVE");
        if (dvi) dvi_osd_text(db, ds, dW, dH, LIST_X, LIST_Y0, ROW_SCALE,
                              0xFD20, 0x0000, "INSERT USB DRIVE");
        return;
    }

    int total = home_ui_total(ui);
    char buf[40];
    for (int r = 0; r < ui->rows; r++) {
        int idx = ui->top + r;
        if (idx >= total) break;
        entry_text(ui, idx, buf, sizeof buf);
        int y = LIST_Y0 + r * ROW_H;
        int selrow = (idx == ui->sel);
        uint16_t fg = selrow ? 0x0000 : 0x9CD3;
        uint16_t bg = selrow ? 0x07FF : 0x0000;
        if (lcd) {
            if (selrow) st7796_fill_rect(LIST_X-6, y-3, ST7796_W-2*LIST_X+12,
                                         ROW_H-4, be(bg));
            st7796_draw_text(LIST_X, y, ROW_SCALE, be(fg), be(bg), buf);
        }
        if (dvi) {
            int dy = y;
            if (dy + 16 < dH - BORDER_T) {
                if (selrow) dvi_osd_fill_rect(db, ds, dW, dH, LIST_X-6, dy-3,
                                              dW-2*LIST_X+12, ROW_H-4, bg);
                dvi_osd_text(db, ds, dW, dH, LIST_X, dy, ROW_SCALE, fg, bg, buf);
            }
        }
    }

    if (total > ui->rows) {
        char sc[16];
        snprintf(sc, sizeof sc, "%d/%d", ui->sel + 1, total);
        if (lcd) st7796_draw_text(ST7796_W-90, ST7796_H-26, 1, be(0x6B4D),
                                  be(0x0000), sc);
        if (dvi) dvi_osd_text(db, ds, dW, dH, dW-90, dH-22, 1, 0x6B4D, 0x0000, sc);
    }
}

// a simple text page (Button Guide / Karaoke) until BACK/HOME
// Note: does not refresh the border style on USB hotplug (static page).
static void text_page(const char *const *lines, int nlines) {
    int phase = 0;
    absolute_time_t next = get_absolute_time();
    int redraw = 1;
    bool lit = true;
    for (;;) {
        if (lit && redraw) {
            int lcd = home_lcd();
            int dvi = home_dvi();
            uint16_t *db = hstx_dvi_region_base();
            int ds = hstx_dvi_video_stride();
            int dH = hstx_dvi_region_h();
            if (lcd) st7796_fill_rect(BORDER_T, BORDER_T, ST7796_W-2*BORDER_T,
                                      ST7796_H-2*BORDER_T, be(0x0000));
            if (dvi) dvi_osd_fill_rect(db, ds, HSTX_VID_W_MAX, dH,
                                       BORDER_T, BORDER_T, HSTX_VID_W_MAX-2*BORDER_T,
                                       dH-2*BORDER_T, 0x0000);
            for (int i = 0; i < nlines; i++) {
                int y = 14 + i * 20;
                if (lcd) st7796_draw_text(LIST_X, y, 1, be(0xFFFF), be(0x0000), lines[i]);
                if (dvi) dvi_osd_text(db, ds, HSTX_VID_W_MAX, dH,
                                      LIST_X, y, 1, 0xFFFF, 0x0000, lines[i]);
            }
            home_osd_repaint();
            redraw = 0;
        }
        if (lit && time_reached(next)) { draw_border(s_border, ++phase); next = make_timeout_time_ms(ANIM_MS); }
        if (osd_visible()) {
            osd_tick();                        // expire the banner...
            if (!osd_visible()) redraw = 1;    // ...and repaint over its pixels
        }
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (player_global_cmd(c, ev.repeat)) { redraw = 1; continue; }
            if (ev.repeat) continue;
            if (c == IR_CMD_POWER) {
                lit = !lit;
                board_backlight_set((lit && home_lcd()) ? 255 : 0);
                if (lit) redraw = 1;
                continue;
            }
            if (c == IR_CMD_BACK || c == IR_CMD_HOME) return;
        }
        tight_loop_contents();
    }
}

static void show_guide(void) {
    static const char *const L[] = {
        "BUTTON GUIDE",
        "",
        "UP / DOWN     MOVE SELECTION",
        "LEFT / RIGHT  BORDER ANIMATION",
        "OK / PLAY     SELECT / PLAY-PAUSE",
        "HOME / BACK   HOME SCREEN",
        "FWD / REW     SEEK +/- 10S",
        "VOL +/- MUTE  VOLUME",
        "STAR (*)      OUTPUT (4TH = HDMI, OK)",
        "SLEEP         AUDIO: SPK / HP",
        "POWER         SCREEN ON/OFF",
        "",
        "PRESS BACK OR HOME TO RETURN",
    };
    text_page(L, (int)(sizeof L / sizeof L[0]));
}

int home_run(void) {
    osd_geometry_for_home();          // set bars + DVI geometry for the home screen
    home_ui_t ui; home_ui_init(&ui, HOME_ROWS);
    ui.border = s_border;
    home_ui_set_count(&ui, g_source.list_count);
    uint32_t seen_gen = g_source.list_gen;
    int phase = 0;
    int redraw = 1;
    bool lit = true;
    absolute_time_t next = get_absolute_time();
    board_backlight_set(home_lcd() ? 255 : 0);
    for (;;) {
        if (g_source.list_gen != seen_gen) {          // hotplug refresh
            seen_gen = g_source.list_gen;
            home_ui_set_count(&ui, g_source.list_count);
            redraw = 1;
        }
        if (lit && redraw) { draw_screen(&ui); home_osd_repaint(); redraw = 0; }
        if (lit && time_reached(next)) { draw_border(ui.border, ++phase); next = make_timeout_time_ms(ANIM_MS); }
        if (osd_visible()) {
            osd_tick();                        // expire the banner...
            if (!osd_visible()) redraw = 1;    // ...and repaint over its pixels
        }
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (player_global_cmd(c, ev.repeat)) { redraw = 1; continue; }
            if (ev.repeat) continue;
            switch (c) {
            // No media: the list is just the inert "INSERT USB DRIVE" prompt, so
            // selection/open do nothing. LEFT/RIGHT (border) and POWER stay live.
            case IR_CMD_UP:   if (g_source.list_count) { home_ui_move(&ui, -1); redraw = 1; } break;
            case IR_CMD_DOWN: if (g_source.list_count) { home_ui_move(&ui, +1); redraw = 1; } break;
            case IR_CMD_PREV: home_ui_border_step(&ui, -1); s_border = ui.border; break;
            case IR_CMD_NEXT: home_ui_border_step(&ui, +1); s_border = ui.border; break;
            case IR_CMD_PLAYPAUSE: {
                if (g_source.list_count == 0) break;     // nothing selectable
                home_kind_t k = home_ui_kind(&ui, ui.sel);
                if (k == HOME_KIND_GUIDE)        { show_guide();   redraw = 1; }
                else if (k == HOME_KIND_KARAOKE) {
                    player_set_karaoke(!player_karaoke_enabled());
                    redraw = 1;
                }
                else return home_ui_movie_index(&ui, ui.sel);
                break;
            }
            case IR_CMD_POWER:
                lit = !lit;
                board_backlight_set((lit && home_lcd()) ? 255 : 0);
                if (lit) redraw = 1;
                break;
            default: break;
            }
        }
        tight_loop_contents();
    }
}
