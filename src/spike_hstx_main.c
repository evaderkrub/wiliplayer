// src/spike_hstx_main.c — Phase-1 standalone test of the REWRITTEN hstx_dvi
// MODULE (zero-IRQ baked-command, SRAM, 640x480p60, clk_hstx=clk_sys/2). Unlike
// the original inline spike (git 08316f1), this drives the real driver the player
// uses, at the player's exact clocking (clk_sys=252 -> clk_hstx=126 -> 25.2 MHz
// pixel). A correct 4-band R/G/B/W picture centered in a black border validates
// the module end-to-end before integration.
//
// Build:  powershell -File tools/build.ps1 -Spike
// SRAM framebuffer -> reflashes normally (no BOOTSEL needed).

#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "display/hstx_dvi.h"
#include "platform/diag.h"
#include <stddef.h>

int main(void) {
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(10);
    set_sys_clock_khz(252000, true);   // -> clk_hstx = 126 MHz inside hstx_dvi_init
    DIAG("HSTX module spike: clk_sys=%u kHz\n",
         (unsigned)(clock_get_hz(clk_sys) / 1000));

    hstx_dvi_init(HSTX_VID_W_MAX, HSTX_VID_H_MAX);
    DIAG("HSTX module spike: DVI up, clk_hstx=%u kHz, video %dx%d, stride=%d\n",
         (unsigned)(clock_get_hz(clk_hstx) / 1000),
         hstx_dvi_video_w(), hstx_dvi_video_h(), hstx_dvi_video_stride());

    // Four pure vertical bands (R, G, B, W), native little-endian RGB565 (no
    // byte-swap), written through the strided video region. Correct colours here
    // prove polarity + RGB565 expand + native endianness together.
    uint16_t *base = hstx_dvi_video_base();
    int stride = hstx_dvi_video_stride();
    int w = hstx_dvi_video_w(), h = hstx_dvi_video_h();
    for (int y = 0; y < h; y++) {
        uint16_t *row = base + (size_t)y * stride;
        for (int x = 0; x < w; x++) {
            switch (x / (w / 4)) {
            case 0:  row[x] = 0xF800; break;   // red
            case 1:  row[x] = 0x07E0; break;   // green
            case 2:  row[x] = 0x001F; break;   // blue
            default: row[x] = 0xFFFF; break;   // white
            }
        }
    }
    DIAG("HSTX module spike: R/G/B/W bands painted; staring forever\n");
    for (;;) tight_loop_contents();
}
