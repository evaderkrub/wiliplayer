// src/video/fwmv.c — v2 header/stream validators.
#include "video/fwmv.h"
#include <string.h>

int fwmv_header_check(const fwmv_header_t *h) {
    if (memcmp(h->magic, FWMV_MAGIC, 4) != 0) return -2;
    if (h->version != FWMV_VERSION_2) return -5;
    if (h->codec != FWMV_CODEC_MJPEG) return -6;
    if (h->fps_num == 0 || h->fps_den == 0) return -4;
    if (h->data_offset < FWMV_HEADER_SIZE) return -7;
    return 0;
}

uint32_t fwmv_v2_stream_length(const uint8_t *blob, uint32_t max_size) {
    if (max_size < FWMV_HEADER_SIZE) return 0;
    const fwmv_header_t *h = (const fwmv_header_t *)blob;
    if (fwmv_header_check(h) != 0) return 0;
    uint32_t off = h->data_offset;
    while (off + sizeof(fwmv_record_hdr_t) <= max_size) {
        const fwmv_record_hdr_t *r = (const fwmv_record_hdr_t *)(blob + off);
        off += sizeof *r;
        if (r->type == FWMV_REC_END) return off;
        if (r->size > FWMV_MAX_RECORD) return 0;
        uint32_t pad = (FWMV_REC_ALIGN - r->size % FWMV_REC_ALIGN) % FWMV_REC_ALIGN;
        off += r->size + pad;
    }
    return 0;
}
