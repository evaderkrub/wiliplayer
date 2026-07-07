// src/player/home_ui.h — pure home-screen browser logic (no Pico SDK, host-
// testable). Models a list = 2 pinned entries (Button Guide, Karaoke) followed
// by the movie files, plus selection/scroll state and the animated border
// palette. The SDK glue (home.c) owns rendering and input; this owns the math.
#ifndef HOME_UI_H
#define HOME_UI_H
#include <stdint.h>

#define HOME_PINNED_COUNT 2          // [0]=Button Guide, [1]=Karaoke Mode

typedef enum { HOME_KIND_GUIDE, HOME_KIND_KARAOKE, HOME_KIND_MOVIE } home_kind_t;

typedef enum { BORDER_RAINBOW, BORDER_HUE, BORDER_COMET, BORDER_MARCH,
               BORDER_COUNT } border_style_t;

typedef struct {
    uint32_t n_files;   // movie file count (excludes pinned entries)
    int sel;            // selected entry index, 0..total-1
    int top;            // first visible entry index (scroll window)
    int rows;           // visible rows in the list viewport
    int border;         // border_style_t
} home_ui_t;

void home_ui_init(home_ui_t *h, int rows);
int  home_ui_total(const home_ui_t *h);            // HOME_PINNED_COUNT + n_files
void home_ui_set_count(home_ui_t *h, uint32_t n_files); // clamp sel/top to fit
void home_ui_move(home_ui_t *h, int delta);        // move selection (wraps)
void home_ui_border_step(home_ui_t *h, int dir);   // change style (wraps)
home_kind_t home_ui_kind(const home_ui_t *h, int idx);
int  home_ui_movie_index(const home_ui_t *h, int idx);  // idx->file idx or -1

// Native-endian RGB565 color for perimeter cell `cell` of `n_cells` at animation
// `phase`, for border style `style`. Pure/integer (LUT-based; no float, no SDK).
// Requires n_cells > 0 (returns 0 otherwise); phase is assumed monotone (>= 0).
uint16_t home_ui_border_color(int style, int cell, int n_cells, int phase);

#endif // HOME_UI_H
