// src/video/decoder.h — frame decoders.
#ifndef DECODER_H
#define DECODER_H
#include <stdint.h>

// MJPEG only: decode one w*h frame (w,h = the real JPEG dims). The pixels go to
// the strided native-endian HSTX DVI video region (rows `fb_stride` uint16 apart)
// clipped/centered to fb_w x fb_h — the DVI framebuffer can be shorter than the
// frame (center-cropped), so the same buffer fits SRAM. When `lcd` is nonzero the
// FULL frame is ALSO streamed to the ST7796 panel via the proven overlapped DMA
// strip pipeline (byte-swapped), so the LCD is never cropped and its transfer
// overlaps decode. Returns 0 on success, negative on error.
int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        uint16_t *fb_base, int fb_stride, int fb_w, int fb_h,
                        int w, int h, int lcd);

#endif
