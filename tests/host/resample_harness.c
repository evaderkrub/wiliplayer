#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "audio/resample.h"
#include "audio/resample.c"

int main(int argc, char **argv) {
    resample_state_t s; resample_init(&s);
    int16_t in[64], out[64*6];
    if (strcmp(argv[1], "count") == 0) {
        int n = atoi(argv[2]);
        for (int i = 0; i < n; i++) in[i] = 0;
        printf("%u\n", resample_16k_mono_to_48k_stereo(&s, in, n, out, sizeof out/2));
        return 0;
    }
    int n = argc - 2;
    for (int i = 0; i < n; i++) in[i] = (int16_t)atoi(argv[2 + i]);
    uint32_t w = resample_16k_mono_to_48k_stereo(&s, in, n, out, sizeof out/2);
    if (strcmp(argv[1], "values") == 0)
        for (uint32_t i = 0; i < w; i++) printf("%d\n", out[i]);
    else if (strcmp(argv[1], "left") == 0)
        for (uint32_t i = 0; i < w; i += 2) printf("%d\n", out[i]);
    return 0;
}
