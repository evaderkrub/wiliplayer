// src/audio/audio_i2s.c — vendored from the proven FW2 rpI2S.cpp recipe.
#include "audio/audio_i2s.h"
#include "platform/board.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

#define I2S_PIO pio0
#define I2S_SM  0

// 16 bits/channel I2S: out 1 data pin, sideset bit0 = LRCK, bit1 = BCLK,
// MSB first, autopull at 32. Two PIO cycles per bit -> PIO clock = 64 * fs.
// Vendored from rpI2S.cpp audio_i2s_program_instructions (jmp targets are
// program-relative; pio_add_program relocates them at load).
static const uint16_t i2s_instructions[] = {
    0x6801, //  0: out pins,1  side 1
    0x1840, //  1: jmp x--,0   side 3
    0x6001, //  2: out pins,1  side 0
    0xf02e, //  3: set x,14    side 2
    0x6001, //  4: out pins,1  side 0
    0x1044, //  5: jmp x--,4   side 2
    0x6801, //  6: out pins,1  side 1
    0xf82e, //  7: set x,14    side 3
};
static const struct pio_program i2s_program = {
    .instructions = i2s_instructions,
    .length = 8,
    .origin = -1,
};
#define I2S_ENTRY 7   // entry point: the final "set x,14" seeds the bit loop

void audio_i2s_init(uint32_t sample_rate) {
    // MCLK: PWM square wave at 256*fs, 50% duty (codec is MCLK-direct).
    // 264 MHz / 64 = 4.125 MHz vs 4.096 MHz nominal — same error class the
    // proven vendor setup runs with; the codec only uses MCLK internally.
    gpio_set_function(PIN_AUDIO_MCLK, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_AUDIO_MCLK);
    uint32_t ticks = clock_get_hz(clk_sys) / (256u * sample_rate);
    pwm_set_wrap(slice, ticks - 1);
    pwm_set_gpio_level(PIN_AUDIO_MCLK, ticks / 2);
    pwm_set_enabled(slice, true);

    uint offset = pio_add_program(I2S_PIO, &i2s_program);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + 7);
    sm_config_set_sideset(&c, 2, false, false);
    sm_config_set_out_pins(&c, PIN_AUDIO_DATA, 1);
    sm_config_set_sideset_pins(&c, PIN_AUDIO_LRCK);  // bit0=LRCK(6), bit1=BCLK(7)
    sm_config_set_out_shift(&c, false, true, 32);    // MSB first, autopull 32

    pio_gpio_init(I2S_PIO, PIN_AUDIO_DATA);
    pio_gpio_init(I2S_PIO, PIN_AUDIO_LRCK);
    pio_gpio_init(I2S_PIO, PIN_AUDIO_BCLK);
    pio_sm_init(I2S_PIO, I2S_SM, offset, &c);
    uint pin_mask = (1u << PIN_AUDIO_DATA) | (3u << PIN_AUDIO_LRCK);
    pio_sm_set_pindirs_with_mask(I2S_PIO, I2S_SM, pin_mask, pin_mask);
    pio_sm_set_pins(I2S_PIO, I2S_SM, 0);

    // Lock LRCK to MCLK exactly: PIO clkdiv = 4 * mclk_ticks makes
    // fs = clk_sys/(64*4*ticks) = MCLK/256 with zero slip. Deriving the two
    // dividers independently (the vendor formula) leaves LRCK vs MCLK/256
    // ~0.4% apart, and the MCLK-direct DAC drops/repeats a sample ~60x/sec —
    // audible as a buzz over everything (Gate A finding). Integer-only, so no
    // fractional-divider jitter either. Actual fs = 264MHz/16384 = 16113 Hz,
    // 0.7% above nominal: inaudible, and video paces off the sample counter.
    pio_sm_set_clkdiv_int_frac(I2S_PIO, I2S_SM, 4 * ticks, 0);

    pio_sm_exec(I2S_PIO, I2S_SM, pio_encode_jmp(offset + I2S_ENTRY));
    pio_sm_set_enabled(I2S_PIO, I2S_SM, true);
}

volatile void *audio_i2s_txf(void) {
    return (volatile void *)&I2S_PIO->txf[I2S_SM];
}

uint audio_i2s_dreq(void) {
    return pio_get_dreq(I2S_PIO, I2S_SM, true);
}
