// src/platform/ioexp_pcal6524.c — FW2 display-side PCAL6524 IO expander glue.
// Drives all 24 pins to the boot defaults in ioexp_defaults() (MIC_PWR, IR_PWR,
// SCREEN_nRST released, ...) so the mic and IR receiver come up without relying
// on the PCAL6524's floating power-on-input defaults. Port of the reference
// fw2IOExpanderDisplay. See docs/superpowers/specs/2026-06-15-ioexp-...-design.md
#include "platform/ioexp_pcal6524.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include "pico/stdlib.h"

#define IOEXP_I2C     i2c1
#define IOEXP_ADDR    0x23   // display-side expander (decimal 35)
#define REG_OUTPUT0   0x04   // output ports 0x04..0x06 (auto-increment)
#define REG_CONFIG0   0x0C   // direction ports 0x0C..0x0E (1 = input)

// Shadow of the 24 output-pin values, so set_value/commit can re-pack + rewrite.
static uint8_t s_values[IOEXP_PIN_COUNT];

// Write a 3-byte port group at `base` in one auto-increment transaction.
static bool write_ports(uint8_t base, const uint8_t bytes[3]) {
    uint8_t msg[4] = { base, bytes[0], bytes[1], bytes[2] };
    return i2c_write_blocking(IOEXP_I2C, IOEXP_ADDR, msg, 4, false) == 4;
}

void ioexp_set_value(ioexp_pin_t pin, bool on) {
    if ((unsigned)pin < IOEXP_PIN_COUNT) s_values[pin] = on ? 1 : 0;
}

bool ioexp_commit(void) {
    uint8_t packed[3];
    ioexp_pack(s_values, packed);
    bool ok = write_ports(REG_OUTPUT0, packed);
    if (!ok) DIAG("ioexp: output write NAK (0x%02x)\n", IOEXP_ADDR);
    return ok;
}

bool ioexp_init(void) {
    // Bring up I2C1 (idempotent with the codec's later i2c_init).
    gpio_set_function(PIN_I2C1_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_I2C1_SCL, GPIO_FUNC_I2C);
    gpio_pull_up(PIN_I2C1_SDA);
    gpio_pull_up(PIN_I2C1_SCL);
    i2c_init(IOEXP_I2C, 400 * 1000);

    uint8_t dir_input[IOEXP_PIN_COUNT], out[3], dir[3];
    ioexp_defaults(s_values, dir_input);
    ioexp_pack(s_values, out);
    ioexp_pack(dir_input, dir);

    // Outputs FIRST, then directions: glitch-free (the pin starts driving the
    // already-latched value the moment its direction flips to output).
    bool ok = write_ports(REG_OUTPUT0, out);
    ok = write_ports(REG_CONFIG0, dir) && ok;

    DIAG("ioexp: init %s out=%02x%02x%02x dir=%02x%02x%02x\n",
         ok ? "ok" : "FAILED", out[0], out[1], out[2], dir[0], dir[1], dir[2]);
    return ok;
}
