#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "player/out_mode.h"
int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "active") == 0) {
        out_mode_t m = (out_mode_t)atoi(argv[2]);
        printf("%d\n%d\n", out_mode_lcd_active(m), out_mode_dvi_active(m));
        return 0;
    }
    int n = atoi(argv[1]);
    out_mode_t m = OUT_BOTH;
    for (int i = 0; i < n; i++) { m = out_mode_next(m); printf("%d\n", (int)m); }
    return 0;
}
