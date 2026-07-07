// src/player/osd.h — transient status text in the bottom letterbox bar (the
// proven BUFFERING pattern): draw on action, auto-clear after a timeout.
// Core 0 only. Drives both sinks: the LCD draw is suppressed when the video is
// full-height (no letterbox bar), but the DVI draw (margin or overlay) and the
// TTL timer still run.
#ifndef OSD_H
#define OSD_H
#include <stdint.h>

void osd_set_geometry(int video_w, int video_h);  // call at file start
void osd_geometry_for_home(void);                 // full-screen LCD + max DVI region
void osd_show(const char *msg, uint32_t ttl_ms);  // ttl 0 = until osd_clear
void osd_clear(void);                             // repaint the bar
void osd_tick(void);                              // expire stale text (cheap)
int  osd_visible(void);                           // a banner is currently shown

// Home-screen banner repaint: the home screen's full redraws wipe the DVI
// strip the same keypress drew, and its full-height geometry suppresses the
// LCD letterbox path — so home re-draws the active text banner itself after
// painting, on a fixed bottom line per sink. Text banners only.
void osd_home_repaint(int lcd, int dvi);

// Repaint the DVI OSD over the just-decoded frame, but only when the current
// OSD is in overlay mode (movie fills the region, no margin). Cheap no-op
// otherwise. Call once per decoded frame from the player. Core 0 only.
void osd_dvi_frame_done(void);

// Position bar (filled = cur/total) with a `text` label/time line above it, in
// the bottom letterbox bar. ttl 0 = until osd_clear (pause); else auto-expires.
void osd_show_progress(uint32_t cur, uint32_t total, const char *text,
                       uint32_t ttl_ms);

#endif
