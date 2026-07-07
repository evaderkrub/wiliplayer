// Host harness for ir_roku_map: reads hex NEC codes (one per line) from stdin,
// prints the mapped ir_cmd_t integer per line.
#include <stdio.h>
#include "input/ir_roku.h"

int main(void) {
    unsigned long code;
    while (scanf("%lx", &code) == 1)
        printf("%d\n", (int)ir_roku_map((uint32_t)code));
    return 0;
}
