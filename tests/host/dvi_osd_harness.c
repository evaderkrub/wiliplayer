#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "display/dvi_osd.h"

#define CANARY 0xDEADu
static uint16_t buf[64 * 1024];

static void fill_canary(int stride, int region_h) {
    long n = (long)(region_h + 2) * stride;
    if (n > (long)(sizeof buf / sizeof buf[0])) n = sizeof buf / sizeof buf[0];
    for (long i = 0; i < n; i++) buf[i] = CANARY;
}

static void dump(int stride, int x0, int y0, int w, int h) {
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            printf("%04x%c", buf[(long)y * stride + x], x == x0 + w - 1 ? '\n' : ' ');
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: dvi_osd_harness <cmd> ...\n"); return 1; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "bar")) {
        bool ovl = false;
        int sh = dvi_osd_strip_h(atoi(argv[2]), atoi(argv[3]), &ovl);
        printf("%d %d\n", sh, ovl ? 1 : 0);
        return 0;
    }
    // common prefix: region_w region_h stride  (argv[2..4])
    int rw = atoi(argv[2]), rh = atoi(argv[3]), st = atoi(argv[4]);
    fill_canary(st, rh);
    if (!strcmp(cmd, "rect")) {
        // x y w h colorhex  --  dx dy dw dh   (argv[5..9], 10="--", 11..14)
        dvi_osd_fill_rect(buf, st, rw, rh, atoi(argv[5]), atoi(argv[6]),
                          atoi(argv[7]), atoi(argv[8]),
                          (uint16_t)strtoul(argv[9], 0, 16));
        dump(st, atoi(argv[11]), atoi(argv[12]), atoi(argv[13]), atoi(argv[14]));
    } else if (!strcmp(cmd, "text")) {
        // x y scale fghex bghex str  --  dx dy dw dh  (argv[5..10], 11="--", 12..15)
        dvi_osd_text(buf, st, rw, rh, atoi(argv[5]), atoi(argv[6]), atoi(argv[7]),
                     (uint16_t)strtoul(argv[8], 0, 16),
                     (uint16_t)strtoul(argv[9], 0, 16), argv[10]);
        dump(st, atoi(argv[12]), atoi(argv[13]), atoi(argv[14]), atoi(argv[15]));
    } else if (!strcmp(cmd, "msg")) {
        // movie_h str  --  dx dy dw dh  (argv[5..6], 7="--", 8..11)
        dvi_osd_text_msg(buf, st, rw, rh, atoi(argv[5]), argv[6]);
        dump(st, atoi(argv[8]), atoi(argv[9]), atoi(argv[10]), atoi(argv[11]));
    } else if (!strcmp(cmd, "prog")) {
        // movie_h cur total str  --  dx dy dw dh  (argv[5..8], 9="--", 10..13)
        dvi_osd_progress(buf, st, rw, rh, atoi(argv[5]),
                         (uint32_t)atoi(argv[6]), (uint32_t)atoi(argv[7]), argv[8]);
        dump(st, atoi(argv[10]), atoi(argv[11]), atoi(argv[12]), atoi(argv[13]));
    } else if (!strcmp(cmd, "clear")) {
        // movie_h  --  dx dy dw dh  (argv[5], 6="--", 7..10): fill strip then clear
        int mh = atoi(argv[5]);
        dvi_osd_progress(buf, st, rw, rh, mh, 1, 1, "X");  // dirty the strip
        dvi_osd_clear_strip(buf, st, rw, rh, mh);
        dump(st, atoi(argv[7]), atoi(argv[8]), atoi(argv[9]), atoi(argv[10]));
    } else {
        fprintf(stderr, "unknown cmd: %s\n", cmd);
        return 1;
    }
    return 0;
}
