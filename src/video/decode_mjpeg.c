// src/video/decode_mjpeg.c — TJpgDec: one JPEG frame -> big-endian RGB565 buffer.
#include "video/decoder.h"
#include "tjpgd.h"
#include <string.h>

typedef struct {
    const uint8_t *src; uint32_t src_size, src_pos;
    uint16_t *dst; int w, h;
} mj_ctx_t;

static size_t in_cb(JDEC *jd, uint8_t *buf, size_t len) {
    mj_ctx_t *c = (mj_ctx_t *)jd->device;
    uint32_t avail = c->src_size - c->src_pos;
    if (len > avail) len = avail;
    if (buf) memcpy(buf, c->src + c->src_pos, len);
    c->src_pos += len;
    return len;
}

static int out_cb(JDEC *jd, void *bitmap, JRECT *r) {
    mj_ctx_t *c = (mj_ctx_t *)jd->device;
    const uint16_t *px = (const uint16_t *)bitmap;   // native-endian RGB565 from TJpgDec
    for (int y = r->top; y <= r->bottom; y++) {
        if (y >= c->h) break;
        uint16_t *row = c->dst + (size_t)y * c->w + r->left;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            if (x < c->w) *row++ = (uint16_t)((v << 8) | (v >> 8)); // store big-endian
        }
    }
    return 1;
}

int decode_mjpeg_frame(const uint8_t *src, uint32_t src_size,
                       uint16_t *dst, int w, int h) {
    // ~3.1KB base + ~6.1KB for JD_FASTDECODE=2; 10KB static is comfortably enough.
    static uint8_t work[10240];
    mj_ctx_t ctx = { src, src_size, 0, dst, w, h };
    JDEC jd;
    if (jd_prepare(&jd, in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd.width != w || jd.height != h) return -3;   // clip must match header dims
    if (jd_decomp(&jd, out_cb, 0) != JDR_OK) return -2;   // scale 0 = 1:1
    return 0;
}

// ---- Streaming mode: decode into the HSTX video region, optionally also LCD. ----
// TJpgDec emits MCU blocks left-to-right, top-to-bottom. Each block's pixels are
// written native-endian into the strided HSTX framebuffer (DVI scanout). When the
// LCD is a live sink they are ALSO byte-swapped into one of two strip buffers
// (sized for the tallest MCU, 16 rows); the strip whose rightmost block just
// completed is handed to the LCD DMA while decode fills the other — so the LCD
// transfer overlaps decode rather than running as a serial second pass. (This is
// the proven Stage-4 strip pipeline, with the native FB write added for DVI.)

#include "display/st7796.h"
#include "display/hstx_arena.h"

#define MJS_MAX_STRIP_H 16
// The arena slot for mjs_buf is sized [2][480*16]; pin ST7796_W*MJS_MAX_STRIP_H to it.
_Static_assert(ST7796_W * MJS_MAX_STRIP_H == 480 * 16, "mjs_buf row size != arena slot");
_Static_assert(sizeof(uint16_t[2][ST7796_W * MJS_MAX_STRIP_H]) == 30720,
               "mjs_buf size != arena slot");

typedef struct {
    const uint8_t *src; uint32_t src_size, src_pos;
    uint16_t *fb; int fb_stride;     // DVI video region (native-endian, strided)
    int fb_w, fb_h, fb_cy;           // DVI region size + top crop ((h-fb_h)/2)
    int w, h;                        // real JPEG dims (LCD shows these in full)
    int lcd;                         // also stream to the LCD panel?
    int strip_top;                   // image y of the active strip's first row
    uint16_t *strip; int buf_idx;    // LCD strip double-buffer
} mjs_ctx_t;

// LCD strip double-buffer. Lives in the shared HSTX arena tail (hstx_arena.h): it is
// used ONLY on the LCD blit path, which is normal mode only (HDMI mode passes lcd=0
// and the tail then holds island command words). Assigned in decode_mjpeg_stream()
// when lcd is set, before first use. Size/indexing unchanged ([2][480*16]).
static uint16_t (*mjs_buf)[ST7796_W * MJS_MAX_STRIP_H];

static size_t mjs_in_cb(JDEC *jd, uint8_t *buf, size_t len) {
    mjs_ctx_t *c = (mjs_ctx_t *)jd->device;
    uint32_t avail = c->src_size - c->src_pos;
    if (len > avail) len = avail;
    if (buf) memcpy(buf, c->src + c->src_pos, len);
    c->src_pos += len;
    return len;
}

static int mjs_out_cb(JDEC *jd, void *bitmap, JRECT *r) {
    mjs_ctx_t *c = (mjs_ctx_t *)jd->device;
    const uint16_t *px = (const uint16_t *)bitmap;   // native-endian RGB565
    for (int y = r->top; y <= r->bottom; y++) {
        if (y >= c->h) break;
        int fy = y - c->fb_cy;                       // DVI row (center-cropped)
        uint16_t *fbrow = (fy >= 0 && fy < c->fb_h)
            ? c->fb + (size_t)fy * c->fb_stride : 0;
        uint16_t *strow = c->lcd
            ? c->strip + (size_t)(y - c->strip_top) * c->w : 0;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            if (x < c->w) {
                if (fbrow && x < c->fb_w) fbrow[x] = v;          // DVI: native LE
                if (c->lcd) strow[x] = (uint16_t)((v << 8) | (v >> 8)); // LCD: BE
            }
        }
    }
    if (c->lcd && r->right == c->w - 1) {                // strip row complete
        int bot = r->bottom < c->h ? r->bottom : c->h - 1;
        int rows = bot - c->strip_top + 1;
        st7796_stream_strip((const uint8_t *)c->strip, (size_t)rows * c->w * 2);
        c->buf_idx ^= 1;
        c->strip = mjs_buf[c->buf_idx];
        c->strip_top += rows;
    }
    return 1;
}

int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        uint16_t *fb_base, int fb_stride, int fb_w, int fb_h,
                        int w, int h, int lcd) {
    static uint8_t work[10240];
    int fb_cy = (h - fb_h) / 2;          // center-crop the frame into the DVI region
    if (fb_cy < 0) fb_cy = 0;
    // Point the LCD strip buffer at its arena-tail slot before first use (LCD path =
    // normal mode only; never reached in HDMI mode, which passes lcd=0).
    if (lcd) mjs_buf = HSTX_ARENA_MJS_BUF;
    mjs_ctx_t ctx = { src, src_size, 0, fb_base, fb_stride, fb_w, fb_h, fb_cy,
                      w, h, lcd, 0, lcd ? mjs_buf[0] : 0, 0 };
    JDEC jd;
    if (jd_prepare(&jd, mjs_in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd.width != w || jd.height != h) return -3;   // clip must match header dims
    if (jd.msy * 8 > MJS_MAX_STRIP_H) return -5;       // strip buffers sized msy<=2
    if (lcd) {
        int x0 = (ST7796_W - w) / 2, y0 = (ST7796_H - h) / 2;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        st7796_stream_begin(x0, y0, w, h);
    }
    int rc = (jd_decomp(&jd, mjs_out_cb, 0) == JDR_OK) ? 0 : -2;
    if (lcd) st7796_stream_end();   // always close the CS session, even on error
    return rc;
}
