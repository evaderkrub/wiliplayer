// src/video/framebuffer.h — 640x480 native-endian RGB565 framebuffer in PSRAM,
// shared by the MJPEG decoder (writer), HSTX scanout, and the LCD blit.
#ifndef FRAMEBUFFER_H
#define FRAMEBUFFER_H
#include <stdint.h>
#include "display/hstx_dvi.h"   // HSTX_DVI_W / HSTX_DVI_H

// Centered letterbox origin for a w*h image in the 640x480 frame. Pure; host-testable.
static inline void fb_origin_for(int w, int h, int *x0, int *y0) {
    *x0 = (HSTX_DVI_W - w) / 2;
    *y0 = (HSTX_DVI_H - h) / 2;
}
#endif
