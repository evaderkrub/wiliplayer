// Host harness for home_ui: dispatches subcommands, prints results.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "player/home_ui.h"

static void presses(home_ui_t *h, int down) {
    for (int i = 0; i < down; i++) home_ui_move(h, +1);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: home_ui <cmd> ...\n"); return 1; }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "total")) {
        home_ui_t h; home_ui_init(&h, 8);
        home_ui_set_count(&h, (uint32_t)atoi(argv[2]));
        printf("%d\n", home_ui_total(&h));
    } else if (!strcmp(cmd, "kind")) {            // kind nfiles rows down
        home_ui_t h; home_ui_init(&h, atoi(argv[3]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[2]));
        presses(&h, atoi(argv[4]));
        printf("%d %d\n", home_ui_kind(&h, h.sel),
               home_ui_movie_index(&h, h.sel));
    } else if (!strcmp(cmd, "move")) {            // move rows nfiles d1 d2 ...
        home_ui_t h; home_ui_init(&h, atoi(argv[2]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[3]));
        for (int i = 4; i < argc; i++) home_ui_move(&h, atoi(argv[i]));
        printf("%d %d\n", h.sel, h.top);
    } else if (!strcmp(cmd, "clamp")) {           // clamp rows nfiles down newcnt
        home_ui_t h; home_ui_init(&h, atoi(argv[2]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[3]));
        presses(&h, atoi(argv[4]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[5]));
        printf("%d %d\n", h.sel, h.top);
    } else if (!strcmp(cmd, "border")) {          // border style ncells phase cell
        // argv: style ncells phase cell ; call sig: (style, cell, n_cells, phase)
        printf("%04x\n", home_ui_border_color(atoi(argv[2]), atoi(argv[5]),
                                              atoi(argv[3]), atoi(argv[4])));
    } else if (!strcmp(cmd, "borderrow")) {       // borderrow style ncells phase
        int style = atoi(argv[2]), n = atoi(argv[3]), phase = atoi(argv[4]);
        for (int c = 0; c < n; c++)
            printf("%04x ", home_ui_border_color(style, c, n, phase));
        printf("\n");
    } else if (!strcmp(cmd, "bstep")) {           // bstep dir count
        home_ui_t h; home_ui_init(&h, 8);
        for (int i = 0; i < atoi(argv[3]); i++) home_ui_border_step(&h, atoi(argv[2]));
        printf("%d\n", h.border);
    }
    return 0;
}
