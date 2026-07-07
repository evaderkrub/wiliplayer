#include <stdio.h>
#include <string.h>
#include "player/config_store.h"
#include "player/config_store.c"   /* pull in pure functions for host test */

int main(int argc, char **argv) {
    if (argc >= 2 && strcmp(argv[1], "roundtrip") == 0) {
        config_blob_t b; config_blob_init(&b, (uint8_t)(argv[2][0] - '0'));
        if (config_blob_valid(&b)) printf("valid hdmi=%d\n", b.hdmi_audio);
        else printf("invalid\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "badmagic") == 0) {
        config_blob_t b; config_blob_init(&b, 1); b.magic = 0xDEADBEEFu;
        printf(config_blob_valid(&b) ? "valid hdmi=%d\n" : "invalid\n", b.hdmi_audio);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "badcrc") == 0) {
        config_blob_t b; config_blob_init(&b, 1); b.crc ^= 0xFFu;
        printf(config_blob_valid(&b) ? "valid hdmi=%d\n" : "invalid\n", b.hdmi_audio);
        return 0;
    }
    return 1;
}
