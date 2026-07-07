#include <stdio.h>
#include <stdlib.h>
#include "video/framebuffer.h"
int main(int argc, char **argv) {
    int x0, y0;
    fb_origin_for(atoi(argv[1]), atoi(argv[2]), &x0, &y0);
    printf("%d %d\n", x0, y0);
    return 0;
}
