#include <stdio.h>
#include <string.h>
#include "audio/adpcm_byte_ring.h"
#include "audio/adpcm_byte_ring.c"
#define CAP 2048u                    // test capacity (power of two, like the device's)
static uint8_t qbuf[CAP];
static adpcm_byte_ring_t q;
int main(int argc, char **argv) {
    adpcm_byte_ring_init(&q, qbuf, CAP);
    if (argc < 2) return 1;

    if (!strcmp(argv[1], "fifo")) {                 // push 1..5, pop 5 -> 1 2 3 4 5
        uint8_t in[5] = {1,2,3,4,5}, out[5] = {0};
        uint32_t p = adpcm_byte_ring_push(&q, in, 5);
        uint32_t g = adpcm_byte_ring_pop(&q, out, 5);
        for (uint32_t i = 0; i < g; i++) printf("%d\n", out[i]);
        printf("p=%u g=%u\n", p, g);
        return 0;
    }
    if (!strcmp(argv[1], "partial")) {              // push 10, pop 4 -> 4 delivered, 6 left
        uint8_t in[10], out[4] = {0};
        for (int i = 0; i < 10; i++) in[i] = (uint8_t)(100 + i);
        adpcm_byte_ring_push(&q, in, 10);
        uint32_t g = adpcm_byte_ring_pop(&q, out, 4);
        for (uint32_t i = 0; i < g; i++) printf("%d\n", out[i]);
        printf("avail=%u\n", adpcm_byte_ring_avail(&q));
        return 0;
    }
    if (!strcmp(argv[1], "full")) {                 // overfill -> accept exactly CAP, no corruption
        static uint8_t big[CAP * 2];
        for (uint32_t i = 0; i < CAP * 2; i++) big[i] = (uint8_t)i;
        uint32_t p = adpcm_byte_ring_push(&q, big, CAP * 2);
        static uint8_t out[CAP];
        uint32_t g = adpcm_byte_ring_pop(&q, out, CAP);
        int ok = (p == CAP) && (g == CAP);
        for (uint32_t i = 0; i < g; i++) if (out[i] != (uint8_t)i) { ok = 0; break; }
        printf(ok ? "ok\n" : "bad\n");
        return 0;
    }
    if (!strcmp(argv[1], "wrap")) {                 // push/pop across the CAP boundary keeps order
        static uint8_t a[CAP - 8], out[16] = {0};
        memset(a, 7, sizeof a);
        adpcm_byte_ring_push(&q, a, sizeof a);      // head near CAP
        adpcm_byte_ring_pop(&q, out, sizeof a > 16 ? 16 : (uint32_t)sizeof a); // move tail up
        uint8_t b[16];
        for (int i = 0; i < 16; i++) b[i] = (uint8_t)(200 + i);
        adpcm_byte_ring_push(&q, b, 16);            // wraps past the buffer end
        // drain everything, then read the last 16 we pushed
        static uint8_t drain[CAP];
        uint32_t g = adpcm_byte_ring_pop(&q, drain, CAP);
        for (uint32_t i = g - 16; i < g; i++) printf("%d\n", drain[i]);
        return 0;
    }
    return 1;
}
