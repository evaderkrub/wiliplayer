// tests/host/seek_tier_harness.c — drive the seek-tier accumulator from stdin.
// Each line is one op:
//   f <us>  -> seek_tier_tap(forward); prints "P<pending>"
//   b <us>  -> seek_tier_tap(back);    prints "P<pending>"
//   c <us>  -> seek_tier_commit_due;   prints "C<seconds>" if due, else "N"
// Outputs are space-separated on one line.
#include "player/seek_tier.h"
#include <stdio.h>

int main(void) {
    seek_tier_t st;
    seek_tier_reset(&st);
    char op;
    unsigned long long us;
    int first = 1;
    while (scanf(" %c %llu", &op, &us) == 2) {
        char out[16];
        if (op == 'f' || op == 'b') {
            int p = seek_tier_tap(&st, op == 'f', (uint64_t)us);
            snprintf(out, sizeof out, "P%d", p);
        } else {                                  // 'c': commit check
            int s = 0;
            if (seek_tier_commit_due(&st, (uint64_t)us, &s))
                snprintf(out, sizeof out, "C%d", s);
            else
                snprintf(out, sizeof out, "N");
        }
        printf("%s%s", first ? "" : " ", out);
        first = 0;
    }
    printf("\n");
    return 0;
}
