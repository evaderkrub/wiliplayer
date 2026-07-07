// src/player/out_mode.h — output selection state. Pure cycle logic is host-tested.
#ifndef OUT_MODE_H
#define OUT_MODE_H
typedef enum { OUT_BOTH = 0, OUT_LCD = 1, OUT_DVI = 2, OUT_HDMI = 3 } out_mode_t;

// STAR cycle: BOTH -> LCD -> DVI -> HDMI -> BOTH. OUT_HDMI is a cycle SLOT,
// not a live output state: the player never applies it (landing there arms the
// OK-to-reboot pending switch; live sinks keep the previous mode).
static inline out_mode_t out_mode_next(out_mode_t m) {
    switch (m) {
    case OUT_BOTH: return OUT_LCD;
    case OUT_LCD:  return OUT_DVI;
    case OUT_DVI:  return OUT_HDMI;
    default:       return OUT_BOTH;
    }
}
static inline int out_mode_lcd_active(out_mode_t m) { return m == OUT_BOTH || m == OUT_LCD; }
static inline int out_mode_dvi_active(out_mode_t m) { return m == OUT_BOTH || m == OUT_DVI; }
#endif
