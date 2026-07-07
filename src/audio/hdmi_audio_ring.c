#include "audio/hdmi_audio_ring.h"

void hdmi_ring_init(hdmi_audio_ring_t *q) {
    q->head = q->tail = 0; q->last_l = q->last_r = 0; q->underrun = 0;
}
uint32_t hdmi_ring_free(const hdmi_audio_ring_t *q) {
    return HDMI_RING_FRAMES - 1u - (q->head - q->tail);
}
uint32_t hdmi_ring_push(hdmi_audio_ring_t *q, const int16_t *lr, uint32_t n) {
    uint32_t pushed = 0, h = q->head;
    while (pushed < n && (h - q->tail) < (HDMI_RING_FRAMES - 1u)) {
        q->l[h & HDMI_RING_MASK] = lr[2*pushed];
        q->r[h & HDMI_RING_MASK] = lr[2*pushed + 1];
        h++; pushed++;
    }
    __asm volatile ("" ::: "memory");
    q->head = h;
    return pushed;
}
void hdmi_ring_pop1(hdmi_audio_ring_t *q, int16_t *l, int16_t *r) {
    uint32_t t = q->tail;
    if (q->head - t == 0) { *l = q->last_l; *r = q->last_r; q->underrun++; return; }
    *l = q->last_l = q->l[t & HDMI_RING_MASK];
    *r = q->last_r = q->r[t & HDMI_RING_MASK];
    __asm volatile ("" ::: "memory");
    q->tail = t + 1;
}
