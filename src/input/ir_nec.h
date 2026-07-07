// src/input/ir_nec.h — IR remote receiver: GPIO-IRQ NEC decode on core 1,
// SPSC event queue drained by core 0. Pin: FW2 display processor IR receiver
// on GPIO 24 (experiments/fw2ref/FW2Display_pin_definitions.h).
#ifndef IR_NEC_H
#define IR_NEC_H
#include "input/ir_nec_core.h"

#define IR_RX_GPIO 24

// Hook the GPIO IRQ on the CALLING core (call from core 1's entry).
void ir_init(void);

// Drain one decoded event (core 0 only). False when the queue is empty.
bool ir_poll(ir_nec_event_t *out);

#endif
