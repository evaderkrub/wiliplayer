#include <stdio.h>
#include <string.h>
#include "audio/hdmi_audio_ring.h"
#include "audio/hdmi_audio_ring.c"
static hdmi_audio_ring_t q;
int main(int argc, char **argv) {
    hdmi_ring_init(&q);
    int16_t l, r;
    if (!strcmp(argv[1], "fifo")) {
        int16_t lr[8] = {1,1,2,2,3,3,4,4};
        hdmi_ring_push(&q, lr, 4);
        for (int i = 0; i < 4; i++) { hdmi_ring_pop1(&q, &l, &r); printf("%d\n", l); }
        return 0;
    }
    if (!strcmp(argv[1], "underrun")) {
        int16_t lr[4] = {10,10,20,20};
        hdmi_ring_push(&q, lr, 2);
        for (int i = 0; i < 4; i++) { hdmi_ring_pop1(&q, &l, &r); printf("%d\n", l); }
        printf("uc=%u\n", q.underrun);
        return 0;
    }
    if (!strcmp(argv[1], "full")) {
        static int16_t big[HDMI_RING_FRAMES*4];
        for (uint32_t i = 0; i < HDMI_RING_FRAMES*2; i++) big[i] = 1;
        uint32_t pushed = hdmi_ring_push(&q, big, HDMI_RING_FRAMES*2); // > capacity
        if (pushed == HDMI_RING_FRAMES - 1u) printf("ok\n"); else printf("bad %u\n", pushed);
        return 0;
    }
    return 1;
}
