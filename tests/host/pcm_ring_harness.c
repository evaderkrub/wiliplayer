// Host harness for pcm_ring: exercise write/read/wrap, print results.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio/pcm_ring.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: pcm_ring <cmd> ...\n"); return 1; }
    static int16_t storage[8];
    pcm_ring_t r; pcm_ring_init(&r, storage, 8);   // capacity 8

    if (!strcmp(argv[1], "space_empty")) {
        printf("%u %u\n", pcm_ring_avail(&r), pcm_ring_space(&r));   // 0 7
    } else if (!strcmp(argv[1], "write_read")) {
        int16_t in[5] = {10, 20, 30, 40, 50};
        uint32_t w = pcm_ring_write(&r, in, 5);
        int16_t out[5] = {0};
        uint32_t got = pcm_ring_read(&r, out, 5);
        printf("%u %u %d %d %d %d %d\n", w, got,
               out[0], out[1], out[2], out[3], out[4]);
    } else if (!strcmp(argv[1], "overfill")) {
        int16_t in[10] = {1,2,3,4,5,6,7,8,9,10};
        uint32_t w = pcm_ring_write(&r, in, 10);   // capacity-1 = 7 max
        printf("%u %u\n", w, pcm_ring_avail(&r));
    } else if (!strcmp(argv[1], "wrap")) {
        int16_t a[6] = {1,2,3,4,5,6};
        pcm_ring_write(&r, a, 6);
        int16_t tmp[4]; pcm_ring_read(&r, tmp, 4);   // tail advances past 0..3
        int16_t b[4] = {7,8,9,10};
        uint32_t w = pcm_ring_write(&r, b, 4);       // wraps around the buffer
        int16_t out[8]; uint32_t got = pcm_ring_read(&r, out, 8);
        printf("%u %u", w, got);
        for (uint32_t i = 0; i < got; i++) printf(" %d", out[i]);
        printf("\n");
    } else if (!strcmp(argv[1], "read_empty")) {
        int16_t out[3]; uint32_t got = pcm_ring_read(&r, out, 3);
        printf("%u\n", got);
    } else if (!strcmp(argv[1], "reset")) {
        int16_t in[5] = {1, 2, 3, 4, 5};
        pcm_ring_write(&r, in, 5);
        pcm_ring_reset(&r);
        printf("%u %u\n", pcm_ring_avail(&r), pcm_ring_space(&r));   // 0 7
    } else {
        fprintf(stderr, "unknown cmd: %s\n", argv[1]);
        return 1;
    }
    return 0;
}
