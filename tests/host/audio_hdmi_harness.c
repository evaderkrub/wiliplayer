#include <stdio.h>
#include <string.h>
// Pull the units under test + their leaf deps into one host TU.
#include "audio/hdmi_audio_ring.c"
#include "audio/adpcm_byte_ring.c"
#include "audio/adpcm.c"
#include "audio/resample.c"
#include "audio/audio_hdmi.c"

static hdmi_audio_ring_t  ring48;
static uint8_t            bytes_buf[2048];
static adpcm_byte_ring_t  bytes;

static uint32_t ring48_avail(void) { return ring48.head - ring48.tail; }

int main(int argc, char **argv) {
    hdmi_ring_init(&ring48);
    adpcm_byte_ring_init(&bytes, bytes_buf, sizeof bytes_buf);
    audio_hdmi_init(&ring48, &bytes);
    audio_hdmi_arm();               // tests exercise the armed (playing) state
    if (argc < 2) return 1;

    if (!strcmp(argv[1], "count")) {
        // Stage 10 ADPCM bytes; 1 byte -> 2 mono 16k samples -> x3 = 6 stereo frames.
        // topup must move all 60 frames into the 48k ring (well under capacity).
        uint8_t in[10];
        for (int i = 0; i < 10; i++) in[i] = (uint8_t)(0x11 * (i & 7));
        uint32_t acc = audio_hdmi_stage(in, 10);
        audio_hdmi_topup();
        printf("acc=%u frames=%u byteleft=%u\n",
               acc, ring48_avail(), adpcm_byte_ring_avail(&bytes));
        return 0;
    }
    if (!strcmp(argv[1], "reserve")) {
        // Stage more audio than the 48k ring holds (400 bytes -> 2400 frames > ring).
        // topup must fill the ring WITHOUT overrunning it and leave the surplus ADPCM
        // in the staging ring (no loss, backpressure works).
        uint8_t in[400];
        for (int i = 0; i < 400; i++) in[i] = (uint8_t)(i * 3 + 1);
        audio_hdmi_stage(in, 400);
        audio_hdmi_topup();
        uint32_t frames = ring48_avail();
        uint32_t leftover = adpcm_byte_ring_avail(&bytes);
        int ok = (frames <= HDMI_RING_FRAMES - 1u) &&          // never overran
                 (frames >= HDMI_RING_FRAMES - 1u - 6u) &&     // filled to within one chunk
                 (leftover > 0u);                              // surplus preserved
        printf(ok ? "ok\n" : "bad f=%u left=%u\n", frames, leftover);
        return 0;
    }
    if (!strcmp(argv[1], "drained")) {
        // Fresh state is drained; staging makes it un-drained; topup alone does not
        // drain it (audio moved to the 48k ring); popping the 48k ring dry does.
        int a = audio_hdmi_drained();                 // 1: both rings empty
        uint8_t in[4] = {0x11, 0x22, 0x33, 0x44};
        audio_hdmi_stage(in, 4);
        int b = audio_hdmi_drained();                 // 0: byte ring holds 4
        audio_hdmi_topup();
        int c = audio_hdmi_drained();                 // 0: 48k ring holds 24 frames
        int16_t l, r;
        for (int i = 0; i < 24; i++) hdmi_ring_pop1(&ring48, &l, &r);
        int d = audio_hdmi_drained();                 // 1: everything played out
        printf("%d %d %d %d\n", a, b, c, d);
        return 0;
    }
    if (!strcmp(argv[1], "reset")) {
        // Decode a reference pair of bytes on a fresh chain; dirty the chain with
        // other bytes; reset; decode the same reference again: outputs must match
        // (proves predictor + resampler phase actually return to the fresh state).
        uint8_t ref[2] = {0x11, 0x22}, dirty[6] = {0x7f,0x7f,0x7f,0x7f,0x7f,0x7f};
        int16_t l, r; int16_t first[12], second[12];
        audio_hdmi_stage(ref, 2); audio_hdmi_topup();
        for (int i = 0; i < 12; i++) { hdmi_ring_pop1(&ring48, &l, &r); first[i] = l; }
        audio_hdmi_stage(dirty, 6); audio_hdmi_topup();
        for (int i = 0; i < 36; i++) hdmi_ring_pop1(&ring48, &l, &r);
        audio_hdmi_reset();
        audio_hdmi_stage(ref, 2); audio_hdmi_topup();
        for (int i = 0; i < 12; i++) { hdmi_ring_pop1(&ring48, &l, &r); second[i] = l; }
        int ok = 1;
        for (int i = 0; i < 12; i++) if (first[i] != second[i]) ok = 0;
        printf(ok ? "ok\n" : "bad\n");
        return 0;
    }
    return 1;
}
