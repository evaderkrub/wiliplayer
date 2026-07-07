// Host harness for ir_roku_is_repeat: reads "code t_us" pairs (hex code,
// decimal microseconds) from stdin, prints "P" (press) or "R" (repeat).
#include <stdio.h>
#include "input/ir_roku.h"

int main(void) {
    ir_roku_rep_t st = {0};
    unsigned long code;
    unsigned long long t;
    while (scanf("%lx %llu", &code, &t) == 2)
        printf("%s\n", ir_roku_is_repeat(&st, (uint32_t)code, t) ? "R" : "P");
    return 0;
}
