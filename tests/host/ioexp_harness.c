#include <stdio.h>
#include "platform/ioexp_pcal6524.h"
int main(void) {
    uint8_t values[IOEXP_PIN_COUNT], dir[IOEXP_PIN_COUNT], out[3], dout[3];
    ioexp_defaults(values, dir);
    ioexp_pack(values, out);
    ioexp_pack(dir, dout);
    printf("out %02x %02x %02x\n", out[0], out[1], out[2]);
    printf("dir %02x %02x %02x\n", dout[0], dout[1], dout[2]);
    values[IOEXP_MIC_PWR] = 0;          // flip one pin; repack
    ioexp_pack(values, out);
    printf("nomic %02x %02x %02x\n", out[0], out[1], out[2]);
    return 0;
}
