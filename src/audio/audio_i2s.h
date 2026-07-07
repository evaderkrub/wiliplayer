// src/audio/audio_i2s.h — I2S output via PIO0 SM0 + MCLK via PWM.
#ifndef AUDIO_I2S_H
#define AUDIO_I2S_H
#include <stdint.h>
#include "hardware/pio.h"

// Load the I2S program (PIO0 SM0), configure pins/divider for sample_rate,
// start the MCLK PWM (256*fs), and enable the state machine. The SM stalls
// (clocks freeze) whenever the TX FIFO is empty — harmless.
void audio_i2s_init(uint32_t sample_rate);

// DMA plumbing: destination register and DREQ for the I2S TX FIFO.
volatile void *audio_i2s_txf(void);
uint audio_i2s_dreq(void);

#endif
