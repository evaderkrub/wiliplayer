// src/platform/board.c
#include "platform/board.h"
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/vreg.h"
#include "hardware/sync.h"
#include "hardware/structs/qmi.h"

// Retime the FLASH (QMI window 0) read path for the 252 MHz overclock. The
// bootrom tunes M0_TIMING for the ~48 MHz boot clock and NOTHING retunes it
// after set_sys_clock: at 252 MHz the inherited CLKDIV=3 pushes flash SCK to
// 84 MHz with RXDELAY=2 — a sampling knife-edge. Symptoms (2026-07-07, HDMI
// bring-up): flash rodata misreads (printf format strings truncating at their
// second 8-byte XIP cache line), wild-execution BusFaults on both cores with
// impossible register states, boot roulette. PSRAM (M1) gets exact runtime
// timing math in psram.c; this is the flash-side equivalent, conservative:
// CLKDIV=4 -> 63 MHz SCK, RXDELAY=3. Must run from RAM: the write changes the
// timing of the very bus the calling code would otherwise be fetched over.
// Exported (not just called from board_init): flash_range_program()/erase()
// let the bootrom restore its own generic, unvalidated-at-252MHz XIP timing
// on return, so any caller that does a flash write and then keeps executing
// (e.g. config_store's reboot path) must re-assert this window too.
void __no_inline_not_in_flash_func(board_flash_qmi_retime)(void) {
    uint32_t ints = save_and_disable_interrupts();
    uint32_t t = qmi_hw->m[0].timing;
    t &= ~(QMI_M0_TIMING_CLKDIV_BITS | QMI_M0_TIMING_RXDELAY_BITS);
    t |= (4u << QMI_M0_TIMING_CLKDIV_LSB) | (3u << QMI_M0_TIMING_RXDELAY_LSB);
    qmi_hw->m[0].timing = t;
    (void)qmi_hw->m[0].timing;   // read back: settle before returning to XIP
    restore_interrupts(ints);
}

void board_init(void) {
    // Raise the core voltage before overclocking (safe at stock speed too).
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(10);
    set_sys_clock_khz(BOARD_SYS_CLOCK_KHZ, true);
    board_flash_qmi_retime();   // flash sampling window for the new clock (see above)

    // After overclocking sys, re-source the peripheral clock from clk_sys so the
    // hardware SPI peripheral has a valid clock. WITHOUT this the SPI clock is dead
    // and the LCD shows nothing — the working reference driver does exactly this.
    uint32_t f = clock_get_hz(clk_sys);
    clock_configure(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, f, f);

    // Park the LoRa radio's SPI CS high before any LCD traffic so it never drives
    // lines shared with the LCD.
    gpio_init(PIN_LORA_CS);
    gpio_set_dir(PIN_LORA_CS, GPIO_OUT);
    gpio_put(PIN_LORA_CS, 1);

    // Backlight as a plain GPIO, matching the working reference (its PWM path is
    // disabled). PWM dimming returns in a later phase — one fewer bring-up variable.
    gpio_init(PIN_LCD_BL);
    gpio_set_dir(PIN_LCD_BL, GPIO_OUT);
    board_backlight_set(0);   // start dark; on after display init pushes a frame
}

void board_backlight_set(uint8_t level) {
    gpio_put(PIN_LCD_BL, level != 0);
}
