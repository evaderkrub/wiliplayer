// src/player/home_ui.c — see home_ui.h. Pure/integer; no SDK, no float.
#include "player/home_ui.h"

// Native-endian RGB565 spectrum LUT (red->yellow->green->cyan->blue->magenta).
#define RAINBOW_N 12
static const uint16_t RAINBOW_LUT[RAINBOW_N] = {
    0xF800, 0xFC00, 0xFFE0, 0x87E0, 0x07E0, 0x07F0,
    0x07FF, 0x041F, 0x001F, 0x781F, 0xF81F, 0xF810,
};
#define COMET_BRIGHT 0xFFFF
#define COMET_DIM    0x0841
#define MARCH_A      0xF81F   // magenta
#define MARCH_B      0x07FF   // cyan
#define MARCH_DASH   2

static int wrap(int v, int n) { return ((v % n) + n) % n; }

void home_ui_init(home_ui_t *h, int rows) {
    h->n_files = 0; h->sel = 0; h->top = 0; h->rows = rows;
    h->border = BORDER_RAINBOW;
}

int home_ui_total(const home_ui_t *h) {
    return HOME_PINNED_COUNT + (int)h->n_files;
}

static void fix_window(home_ui_t *h) {
    int total = home_ui_total(h);
    int maxtop = total - h->rows; if (maxtop < 0) maxtop = 0;
    if (h->sel < h->top)               h->top = h->sel;
    else if (h->sel >= h->top + h->rows) h->top = h->sel - h->rows + 1;
    if (h->top > maxtop) h->top = maxtop;
    if (h->top < 0)      h->top = 0;
}

void home_ui_set_count(home_ui_t *h, uint32_t n_files) {
    h->n_files = n_files;
    int total = home_ui_total(h);
    if (h->sel >= total) h->sel = total - 1;
    if (h->sel < 0)      h->sel = 0;
    fix_window(h);
}

void home_ui_move(home_ui_t *h, int delta) {
    int total = home_ui_total(h);
    h->sel = wrap(h->sel + delta, total);
    fix_window(h);
}

void home_ui_border_step(home_ui_t *h, int dir) {
    h->border = wrap(h->border + dir, BORDER_COUNT);
}

home_kind_t home_ui_kind(const home_ui_t *h, int idx) {
    (void)h;
    if (idx == 0) return HOME_KIND_GUIDE;
    if (idx == 1) return HOME_KIND_KARAOKE;
    return HOME_KIND_MOVIE;
}

int home_ui_movie_index(const home_ui_t *h, int idx) {
    (void)h;
    return idx >= HOME_PINNED_COUNT ? idx - HOME_PINNED_COUNT : -1;
}

uint16_t home_ui_border_color(int style, int cell, int n_cells, int phase) {
    if (n_cells <= 0) return 0;
    switch (style) {
    case BORDER_HUE:
        return RAINBOW_LUT[wrap(phase, RAINBOW_N)];
    case BORDER_COMET:
        return wrap(cell - phase, n_cells) == 0 ? COMET_BRIGHT : COMET_DIM;
    case BORDER_MARCH:
        return (((cell + phase) / MARCH_DASH) & 1) ? MARCH_A : MARCH_B;
    case BORDER_RAINBOW:
    default:
        return RAINBOW_LUT[wrap(cell + phase, RAINBOW_N)];
    }
}
