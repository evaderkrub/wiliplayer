// Host harness for karaoke_mix: gain table, mix+clamp, peak.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio/karaoke_mix.h"

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: kmix <cmd> ...\n"); return 1; }
    if (!strcmp(argv[1], "scale")) {                 // scale <level>
        printf("%u\n", kmix_gain_scale(atoi(argv[2])));
    } else if (!strcmp(argv[1], "mix")) {            // mix <movie> <mic> <level>
        int16_t movie = (int16_t)atoi(argv[2]);
        int16_t mic = (int16_t)atoi(argv[3]);
        kmix_block(&movie, &mic, 1, kmix_gain_scale(atoi(argv[4])));
        printf("%d\n", movie);
    } else if (!strcmp(argv[1], "peak")) {           // peak <s0> <s1> ...
        int n = argc - 2;
        int16_t pcm[16];
        for (int i = 0; i < n && i < 16; i++) pcm[i] = (int16_t)atoi(argv[2 + i]);
        printf("%u\n", kmix_peak(pcm, n));
    } else {
        fprintf(stderr, "unknown cmd: %s\n", argv[1]);
        return 1;
    }
    return 0;
}
