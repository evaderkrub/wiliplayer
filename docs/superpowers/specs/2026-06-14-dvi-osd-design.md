# DVI OSD — Design

**Date:** 2026-06-14
**Goal:** Add an on-screen display (status text + progress bar) to the DVI/HSTX
output that matches the existing LCD OSD in content, lifecycle, and look.

## Background

The LCD OSD (`src/player/osd.c`) draws transient status text and a seek
progress bar into the bottom letterbox bar of the ST7796 panel. It is a single
core-0 state machine: `osd_show()` / `osd_show_progress()` draw on action,
`osd_tick()` auto-expires after a TTL, `osd_clear()` repaints the bar. Drawing
goes straight to panel GRAM over SPI (`st7796_draw_text`, `st7796_fill_rect`),
using the `font5x7` bitmap font, in big-endian RGB565. The OSD persists on the
panel because the decoder only writes the centered movie pixels and the
letterbox bars are painted separately; it is gated off when the video is
full-height (`bar_h() <= 0`).

The DVI path (`src/display/hstx_dvi.c`) scans a fixed 480×288 video region
centered in a 640×480 frame, via a zero-IRQ baked-command DMA that runs forever
on a SRAM command buffer. `hstx_dvi_set_geometry()` clears the **entire region
to black** at each file start and centers the movie within it; the decoder
thereafter writes **only the centered movie** (`g_movie_w × g_movie_h`).
Pixels are **native little-endian** RGB565 (no byte-swap, unlike the LCD), and
the framebuffer is **strided** — `g_video_stride` uint16 elements per row, which
includes the per-line command words interleaved with pixels. The surrounding
640×480 black border is HSTX-generated (not stored), so the OSD can only be
drawn inside the stored 480×288 region.

## Approach

**Margin-first, overlay-fallback.** The bottom margin within the 480×288 region
(rows below the centered movie) is persistent black space the scanout reads but
the decoder never overwrites — the exact DVI analogue of the LCD letterbox bar.
When a margin exists, draw the OSD there **once per state change** (zero
per-frame cost), matching the LCD's efficiency and behavior.

When the movie fills the region vertically (no bottom margin — e.g. 4:3 content
center-cropped to 288), fall back to **overlaying the OSD on the bottom rows of
the video**. Because the decoder rewrites the video region every frame, this
requires a once-per-frame repaint while the OSD is shown — but only in the
no-margin case, and only while shown. Clearing in overlay mode is free: stop
repainting and the next decoded frame restores the underlying video pixels.

This honors the stated priority (efficiency) for the common letterboxed case
while still showing the OSD in the no-margin case.

## Components

### 1. `osd.c` drives both sinks (unchanged state machine)

Keep the single state machine (`shown`, `has_ttl`, `expiry`) and the public API
(`osd_set_geometry`, `osd_show`, `osd_show_progress`, `osd_clear`, `osd_tick`).
Each draw/clear entry point performs its existing LCD draw **and** calls the new
DVI primitives. State stays unified, so both screens always agree on what is
shown and when it expires.

`osd.c` learns the DVI geometry from a new accessor and decides per-sink whether
to draw, where, and (for DVI) whether the draw is a persistent margin draw or an
overlay draw needing per-frame repaint.

New per-frame hook: `osd_dvi_frame_done()` — called once per decoded frame from
the player decode loop. No-op unless the OSD is shown in DVI **overlay** mode;
in that case it repaints the text/bar onto the just-decoded bottom rows.

### 2. New DVI draw primitives in `hstx_dvi.c`

`hstx_dvi.c` owns the framebuffer, the stride, and the native-endian encoding,
so the primitives live there:

- `int  hstx_dvi_osd_bar_h(void)` — returns the bottom-margin height
  `(HSTX_VID_H_MAX - g_movie_h) / 2`; lets `osd.c` compute geometry and decide
  margin vs overlay.
- `void hstx_dvi_osd_text(int x, int y, int scale, uint16_t color, const char *msg)`
- `void hstx_dvi_osd_fill_rect(int x, int y, int w, int h, uint16_t color)`
- `void hstx_dvi_osd_clear(int y0, int h)` — re-blacks rows `[y0, y0+h)` of the
  region (used in margin mode to erase; overlay mode does not call this).

All coordinates are in **region space** (origin at `g_region_base`, x in
`[0, HSTX_VID_W_MAX)`, y in `[0, HSTX_VID_H_MAX)`). Primitives clamp to the
region bounds, address rows via `g_region_base + y * g_video_stride`, and write
**native-endian** RGB565. Colors are passed as native uint16 (the caller uses
the same numeric constants as the LCD — `0xFFFF` white, `0x0C63` track — which
are interpreted natively here).

### 3. Font reuse

Both paths use the existing `font5x7` table (`src/display/font5x7.{h,c}`). The
DVI glyph blit is a small static helper in `hstx_dvi.c` that rasterizes a glyph
cell into the framebuffer. The LCD path streams glyph cells over SPI block
windows — a fundamentally different backend (no RAM framebuffer, big-endian) —
so a ~15-line framebuffer blit is the right amount of duplication, not a shared
abstraction.

## Geometry (per-sink, independent)

Each sink computes its own bar from its own dimensions:

- **LCD:** `bar_h = (ST7796_H - vid_h) / 2` (unchanged; full-frame height clamped
  to 320).
- **DVI:** `bar_h = (HSTX_VID_H_MAX - g_movie_h) / 2` (center-cropped-to-288
  movie height).

These can differ (the LCD shows full height; the DVI crops to 288). Each draws
in whatever margin it has. The LCD layout math in `osd.c` is reused for the DVI
draw with `HSTX_VID_H_MAX`/`HSTX_VID_W_MAX` and the DVI `bar_h` substituted:
text scale `bar_h >= 18 ? 2 : 1`, label/track/fill rects positioned the same way
relative to the bar.

### Overlay mode geometry

When DVI `bar_h <= 0`: reserve a fixed bottom strip of the **video** as the OSD
area — height `OSD_OVERLAY_H` (e.g. 18 px, enough for scale-1 text + a thin
progress bar), at region rows `[HSTX_VID_H_MAX - OSD_OVERLAY_H, HSTX_VID_H_MAX)`.
The text/bar are drawn with a black-background box so they are readable over the
movie. This strip is repainted every frame by `osd_dvi_frame_done()` while shown.

## Data flow & lifecycle

- **File start:** `osd_set_geometry(w, h)` + `hstx_dvi_set_geometry(w, h)` run.
  The region clear in `set_geometry` wipes any stale DVI OSD automatically;
  `osd.c` resets `shown = false`.
- **Action (volume/mute/output/buffering):** `osd_show("…", ttl)` draws to LCD
  GRAM and to the DVI margin (or arms overlay mode). `osd_tick()` reaching the
  TTL calls `osd_clear()`.
- **Seek/pause:** `osd_show_progress(cur, total, text, ttl)` draws label + track
  + fill into both sinks' bars.
- **Per frame (decode loop):** after `decode_and_show()` writes the DVI
  framebuffer, `osd_dvi_frame_done()` repaints the overlay if (and only if) the
  OSD is shown in overlay mode.
- **Clear:**
  - Margin mode: `hstx_dvi_osd_clear()` re-blacks the margin strip (nothing else
    writes there).
  - Overlay mode: just stop repainting; the next decoded frame restores video.
  - LCD: unchanged (`st7796_bars_invalidate` + `st7796_paint_bars`).

## Edge cases

- **No DVI bottom margin:** overlay-on-video fallback (per decision above).
- **Strided framebuffer:** primitives use `g_video_stride` (uint16 elements,
  includes interleaved command words) for row addressing — never assume a
  contiguous `width`-element stride.
- **Bounds:** clamp x to `[0, HSTX_VID_W_MAX)` and y to `[0, HSTX_VID_H_MAX)`;
  partial glyphs at the right edge are clipped, not wrapped.
- **Endianness:** DVI writes native LE; LCD writes big-endian. Kept explicit per
  backend.
- **Even width:** the region width (`HSTX_VID_W_MAX = 480`) is even; OSD draws
  are pixel-addressed within it, so no even-alignment constraint on text.
- **DVI disabled (`OUT_LCD` mode):** still draw into the DVI framebuffer (cheap,
  sits in SRAM); it simply isn't scanned out. Mirrors the LCD, which is drawn
  even when its backlight is off. Keeps both paths unconditional and simple.

## Testing

Hardware-in-the-loop via the existing RTT + IR-sender flow (see memory
`freewili-ir-sender`, `hardware-test-signaling`):

1. Beep + wait-for-OK, then drive volume up/down, mute, and output-cycle via IR;
   confirm on the DVI monitor that status text appears in the bottom margin,
   matches the LCD, and auto-expires after the TTL.
2. Trigger a seek; confirm the progress bar + time label render in the DVI bar
   and track the LCD.
3. Play a file that fills the region vertically (no margin) and confirm the
   overlay fallback renders over the bottom of the video and disappears cleanly
   on expiry (video self-heals).
4. Cycle output modes (BOTH/LCD/DVI) while an OSD is shown; confirm no stale
   artifacts and correct behavior in each mode.

## Out of scope (YAGNI)

- A shared LCD/DVI rasterizer abstraction (the backends differ enough that
  sharing the font table is sufficient).
- Per-frame compositing in the common (margin) case.
- Alpha blending / translucency for the overlay (a black-box label is enough).
- OSD on the HSTX-generated 640×480 border (not stored; cannot be drawn).
