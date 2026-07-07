// Host test harness for the NEC decoder core: reads "level delta_us" pairs
// (level after the edge, duration of the period that just ended) from stdin,
// prints one line per decoded event.
#include <stdio.h>
#include "input/ir_nec_core.h"

int main(void) {
    ir_nec_t d;
    ir_nec_init(&d);
    unsigned level;
    unsigned long dur;
    unsigned long long t = 0;
    while (scanf("%u %lu", &level, &dur) == 2) {
        t += dur;
        ir_nec_event_t ev;
        if (ir_nec_edge(&d, level != 0, t, &ev))
            printf("%s %08lx\n", ev.repeat ? "RPT" : "CODE",
                   (unsigned long)ev.code);
    }
    return 0;
}
