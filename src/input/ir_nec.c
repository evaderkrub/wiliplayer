// src/input/ir_nec.c — IR remote capture front-end. A PIO state machine on
// pio1 measures each IR half-period (mark = low, space = high) in hardware and
// a DMA channel streams the durations into a RAM ring, so capture is immune to
// CPU/USB load (the GPIO-IRQ approach was starved to zero on core 1 during
// usbmsc bulk transfers — Gate B finding 2026-06-13). ir_poll() (core 0)
// reconstructs edge timing from the durations and feeds the host-tested
// decoder (ir_nec_core) + Roku map/classifier (ir_roku.h). Interface unchanged.
#include "input/ir_nec.h"
#include "input/ir_roku.h"
#include "platform/diag.h"
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/gpio.h"

#define IR_PIO       pio1
#define IR_SM        0

// Duration ring (DMA target). One u32 per IR half-period. 512 words holds many
// button-presses worth (~68 words/frame); core 0 drains it far faster than it
// fills. MUST be aligned to its byte size for the DMA write-ring wrap.
#define IR_RING_WORDS 512u
#define IR_RING_BYTES (IR_RING_WORDS * 4u)
#define IR_RING_BITS  11u                       // log2(IR_RING_BYTES) = 11
#define IR_RING_MASK  (IR_RING_WORDS - 1u)
static uint32_t ir_ring[IR_RING_WORDS] __attribute__((aligned(IR_RING_BYTES)));
static int ir_dma_chan = -1;

// PIO tick = 2 us/count: clkdiv makes 1 PIO cycle = 1 us, and the measure loop
// is 2 cycles per count. NEC periods (562..9000 us) -> 281..4500 counts: ample
// resolution against the decoder's +/-25% windows.
#define IR_US_PER_COUNT 2u

// --- decoder-side state (core 0 only, advanced in ir_poll) ---
static ir_nec_t   dec;
static ir_roku_rep_t rep;
static uint32_t   ir_read_idx;     // next ring word to process
static uint64_t   ir_acc_us;       // accumulated edge time fed to the decoder
static bool       ir_next_is_mark; // PIO emits mark (low) first after wait-low

// Hand-assembled PIO program (built at init via pio_encode_* so the jmp
// targets are explicit and checkable). Measures alternating low/high periods,
// pushing (elapsed-count = ~X) for each. wait-for-low at the top keeps the SM
// silent during the idle between presses (no FIFO/DMA traffic).
//
//   0: wait 0 gpio 24    ; block until the pin goes low (mark begins)
//   1: mov  x, ~null     ; x = 0xFFFFFFFF (counts down; elapsed = ~x)
//   2: jmp  pin, 4       ; mark ended (pin high) -> emit
//   3: jmp  x--, 2       ; still low: count
//   4: mov  isr, ~x      ; isr = elapsed (mark duration)
//   5: push noblock
//   6: mov  x, ~null
//   7: jmp  pin, 9       ; pin high -> keep counting the space
//   8: jmp  10           ; pin low -> space ended -> emit
//   9: jmp  x--, 7       ; count high (on exhaust, fall through to emit)
//  10: mov  isr, ~x      ; isr = elapsed (space duration)
//  11: push noblock
//  12: jmp  0            ; next mark
#define IR_PROG_LEN 13

void ir_init(void) {
    // Build the program. Offsets are program-relative; pio_add_program
    // relocates jmp targets by the load offset, so encode them relative to 0.
    uint16_t prog[IR_PROG_LEN];
    prog[0]  = pio_encode_wait_gpio(false, IR_RX_GPIO);          // wait pin==0
    prog[1]  = pio_encode_mov_not(pio_x, pio_null);              // x = ~0
    prog[2]  = pio_encode_jmp_pin(4);                            // mark ended
    prog[3]  = pio_encode_jmp_x_dec(2);                          // count low
    prog[4]  = pio_encode_mov_not(pio_isr, pio_x);               // elapsed
    prog[5]  = pio_encode_push(false, false);                    // noblock
    prog[6]  = pio_encode_mov_not(pio_x, pio_null);
    prog[7]  = pio_encode_jmp_pin(9);                            // space continues
    prog[8]  = pio_encode_jmp(10);                               // space ended
    prog[9]  = pio_encode_jmp_x_dec(7);                          // count high
    prog[10] = pio_encode_mov_not(pio_isr, pio_x);
    prog[11] = pio_encode_push(false, false);
    prog[12] = pio_encode_jmp(0);
    const struct pio_program ir_program = {
        .instructions = prog, .length = IR_PROG_LEN, .origin = -1,
    };

    uint offset = pio_add_program(IR_PIO, &ir_program);
    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, offset, offset + IR_PROG_LEN - 1);
    sm_config_set_jmp_pin(&c, IR_RX_GPIO);    // `jmp pin` tests GPIO 24
    sm_config_set_in_shift(&c, false, false, 32);   // no autopush; explicit push
    // 1 PIO cycle = 1 us -> 2 us/count (2-cycle measure loop).
    float div = (float)clock_get_hz(clk_sys) / 1000000.0f;
    sm_config_set_clkdiv(&c, div);

    // Pin setup: keep the SIO input config that read correctly via GPIO-IRQ at
    // Gate A (the receiver output needs the internal pull-up to idle HIGH). We
    // deliberately DO NOT pio_gpio_init(): on RP2350 the PIO reads a pin's input
    // through the shared input mux regardless of funcsel, and routing the pin to
    // PIO defeated the pull-up so it floated low and the SM spun in a phantom
    // mark forever (Gate B PIO bug 2026-06-13). We only read GPIO 24, never
    // drive it, so no PIO output/pindir is needed.
    gpio_init(IR_RX_GPIO);
    gpio_set_dir(IR_RX_GPIO, GPIO_IN);
    gpio_pull_up(IR_RX_GPIO);
    gpio_set_input_enabled(IR_RX_GPIO, true);   // RP2350: force the pad input
                                                // buffer on (else reads stuck 0)
    pio_sm_init(IR_PIO, IR_SM, offset, &c);

    // DMA: PIO RX FIFO -> ir_ring, write-ring-wrapped, free-running. A huge
    // transfer count + ring wrap keeps the write address inside ir_ring forever
    // (the count only decrements on a DREQ, i.e. per captured period).
    ir_dma_chan = dma_claim_unused_channel(true);
    dma_channel_config dc = dma_channel_get_default_config(ir_dma_chan);
    channel_config_set_transfer_data_size(&dc, DMA_SIZE_32);
    channel_config_set_read_increment(&dc, false);
    channel_config_set_write_increment(&dc, true);
    channel_config_set_ring(&dc, true, IR_RING_BITS);   // wrap WRITE addr
    channel_config_set_dreq(&dc, pio_get_dreq(IR_PIO, IR_SM, false));  // RX
    dma_channel_configure(ir_dma_chan, &dc, ir_ring,
                          &IR_PIO->rxf[IR_SM], 0xFFFFFFFFu, true);

    ir_nec_init(&dec);
    ir_read_idx = 0;
    ir_acc_us = 0;
    ir_next_is_mark = true;        // PIO emits the mark (low) period first
    pio_sm_set_enabled(IR_PIO, IR_SM, true);
    DIAG("ir: PIO rx on GPIO %d (pio1 sm%d, dma%d)\n",
         IR_RX_GPIO, IR_SM, ir_dma_chan);
}

// Current DMA write position as a ring index (words written, wrapped).
static uint32_t ir_dma_widx(void) {
    uintptr_t w = (uintptr_t)dma_channel_hw_addr(ir_dma_chan)->write_addr;
    return (uint32_t)((w - (uintptr_t)ir_ring) >> 2) & IR_RING_MASK;
}

// Process captured durations until a decoded event pops (return true) or the
// ring drains (false). Decoder state persists across calls. Core 0 only.
bool ir_poll(ir_nec_event_t *out) {
    if (ir_dma_chan < 0) return false;             // not initialized yet
    uint32_t widx = ir_dma_widx();
    while (ir_read_idx != widx) {
        uint32_t count = ir_ring[ir_read_idx];
        ir_read_idx = (ir_read_idx + 1u) & IR_RING_MASK;
        // PIO emits one duration per half-period, alternating mark/space from
        // the wait-for-low start. Reconstruct the edge: the pin level AFTER a
        // mark (low) is high; after a space (high) it is low.
        ir_acc_us += (uint64_t)count * IR_US_PER_COUNT;
        bool level_after = ir_next_is_mark;        // true=high after a mark
        ir_next_is_mark = !ir_next_is_mark;
        ir_nec_event_t ev;
        if (!ir_nec_edge(&dec, level_after, ir_acc_us, &ev)) continue;
        if (!ev.repeat) ev.repeat = ir_roku_is_repeat(&rep, ev.code, ir_acc_us);
        *out = ev;
        return true;
    }
    return false;
}
