// src/platform/ioexp_pcal6524.h — FW2 display-side PCAL6524 IO expander.
// Pure pin table + bit-packing (host-testable, like out_mode.h) plus the
// hardware driver API. Faithful to fw2IOExpanderDisplay::setAllDefault().
#ifndef IOEXP_PCAL6524_H
#define IOEXP_PCAL6524_H
#include <stdint.h>
#include <stdbool.h>

// 24 expander pins; enum index = bit position (byte = index/8, bit = index%8).
// Order/names mirror the reference fw2IOExDisplayIOpin enum.
typedef enum {
    IOEXP_HP1_EN = 0, IOEXP_UART1_RTS_DIR, IOEXP_UART1_RX_DIR, IOEXP_UART1_TX_DIR,
    IOEXP_SPI1_TX_DIR, IOEXP_SPI1_RX_DIR, IOEXP_SPI1_CS_DIR, IOEXP_SPI1_SCLK_DIR,
    IOEXP_UART1_CTS_DIR, IOEXP_V2_1, IOEXP_SCREEN_NRST, IOEXP_V1_1,
    IOEXP_HP2_EN, IOEXP_GPIO25_RP_DIR, IOEXP_I2C_PULL, IOEXP_MIC_PWR,
    IOEXP_IR_PWR, IOEXP_HOTPLUG_DET, IOEXP_MCLR, IOEXP_EXT_VREF,
    IOEXP_INT_VREF, IOEXP_P5V_VREF, IOEXP_P3V3_VREF, IOEXP_LED3,
    IOEXP_PIN_COUNT
} ioexp_pin_t;

// Pack 24 booleans LSB-first into 3 bytes (bit = pin%8, byte = pin/8). Pure.
static inline void ioexp_pack(const uint8_t flags[IOEXP_PIN_COUNT], uint8_t out[3]) {
    out[0] = out[1] = out[2] = 0;
    for (int i = 0; i < IOEXP_PIN_COUNT; i++)
        if (flags[i]) out[i / 8] |= (uint8_t)(1u << (i % 8));
}

// Fill the default output-value shadow and direction shadow (1 = input),
// faithfully matching fw2IOExpanderDisplay::setAllDefault(). Pure.
// Produces output {0xDB,0xFC,0x85}, direction {0x00,0x00,0x06}.
static inline void ioexp_defaults(uint8_t values[IOEXP_PIN_COUNT],
                                  uint8_t dir_input[IOEXP_PIN_COUNT]) {
    for (int i = 0; i < IOEXP_PIN_COUNT; i++) { values[i] = 0; dir_input[i] = 0; }
    values[IOEXP_HP1_EN] = 1;
    values[IOEXP_UART1_RTS_DIR] = 1;
    values[IOEXP_UART1_TX_DIR] = 1;
    values[IOEXP_SPI1_TX_DIR] = 1;
    values[IOEXP_SPI1_CS_DIR] = 1;
    values[IOEXP_SPI1_SCLK_DIR] = 1;
    values[IOEXP_SCREEN_NRST] = 1;          // release LCD reset
    values[IOEXP_V1_1] = 1;                  // antenna select 1
    values[IOEXP_HP2_EN] = 1;
    values[IOEXP_GPIO25_RP_DIR] = 1;
    values[IOEXP_I2C_PULL] = 1;              // enable bus pulls
    values[IOEXP_MIC_PWR] = 1;               // mic power on
    values[IOEXP_IR_PWR] = 1;                // IR receiver power on
    values[IOEXP_MCLR] = 1;                  // value set but pin is an input
    values[IOEXP_LED3] = 1;
    dir_input[IOEXP_HOTPLUG_DET] = 1;        // input
    dir_input[IOEXP_MCLR] = 1;               // input
}

// ---- Hardware driver (ioexp_pcal6524.c) ----
// Bring up I2C1 and apply the defaults: writes outputs THEN directions so a pin
// only starts driving once its direction flips (no transient on SCREEN_nRST).
// Always-on boot policy: MIC_PWR and IR_PWR are enabled here. Returns false on
// I2C NAK (pins stay inputs = pre-driver behavior); boot continues.
bool ioexp_init(void);

// Update one output pin's shadow value; call ioexp_commit() to write it out.
void ioexp_set_value(ioexp_pin_t pin, bool on);

// Re-write the 3 output ports from the current shadow. Returns false on NAK.
bool ioexp_commit(void);

#endif // IOEXP_PCAL6524_H
