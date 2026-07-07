// src/input/ir_roku.h — Roku remote NEC codes (extended-NEC address 0xEAC7)
// and the player command map. Code values vendored from the FreeWili vendor
// app (experiments/fw2ref/rmpLib/rpIRComm.h, citing github.com/probonopd/irdb);
// full 32-bit frames in arrival order [addr_lo addr_hi cmd ~cmd], LSB-first.
// If Gate A shows a different remote variant, fix THIS TABLE, not the decoder.
#ifndef IR_ROKU_H
#define IR_ROKU_H
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    IR_CMD_NONE = 0,
    IR_CMD_PLAYPAUSE,
    IR_CMD_NEXT,
    IR_CMD_PREV,
    IR_CMD_SEEK_FWD,
    IR_CMD_SEEK_BACK,
    IR_CMD_VOL_UP,
    IR_CMD_VOL_DOWN,
    IR_CMD_MUTE,
    IR_CMD_POWER,
    IR_CMD_OUTPUT,
    IR_CMD_UP,
    IR_CMD_DOWN,
    IR_CMD_HOME,
    IR_CMD_BACK,
    IR_CMD_SLEEP,
} ir_cmd_t;

#define IR_ROKU_OK       0xD52AC7EAu
#define IR_ROKU_PLAY     0xB34CC7EAu
#define IR_ROKU_POWER    0xE817C7EAu
#define IR_ROKU_VOL_UP   0xF00FC7EAu
#define IR_ROKU_VOL_DOWN 0xEF10C7EAu
#define IR_ROKU_LEFT     0x619EC7EAu
#define IR_ROKU_RIGHT    0xD22DC7EAu
#define IR_ROKU_UP       0x6699C7EAu
#define IR_ROKU_DOWN     0xCC33C7EAu
#define IR_ROKU_HOME     0xFC03C7EAu
#define IR_ROKU_BACK     0x9966C7EAu
#define IR_ROKU_STAR     0x9361C7EAu
#define IR_ROKU_REWIND   0x4BB4C7EAu
#define IR_ROKU_FASTFWD  0xAA55C7EAu
#define IR_ROKU_MUTE     0xDF20C7EAu   // remote's dedicated Mute button (cmd7 0x20)
#define IR_ROKU_SLEEP    0x9D62C7EAu   // captured on bench 2026-06-14 (cmd7 0x62; toggle twin 0x1DE2C7EA)

// Roku toggles bit 7 of the command byte on each successive press (an
// anti-auto-repeat marker), so every button emits two NEC frames in
// alternation. Match on the 7-bit command (and verify the 0xC7EA address) so
// both phases map to one command. The 7-bit commands are collision-free across
// the table (verified Gate A 2026-06-13).
#define IR_ROKU_CMD7(full) (((full) >> 16) & 0x7Fu)

static inline ir_cmd_t ir_roku_map(uint32_t code) {
    if ((code & 0xFFFFu) != 0xC7EAu) return IR_CMD_NONE;   // not a Roku frame
    switch (IR_ROKU_CMD7(code)) {
    case IR_ROKU_CMD7(IR_ROKU_OK):
    case IR_ROKU_CMD7(IR_ROKU_PLAY):     return IR_CMD_PLAYPAUSE;
    case IR_ROKU_CMD7(IR_ROKU_RIGHT):    return IR_CMD_NEXT;
    case IR_ROKU_CMD7(IR_ROKU_LEFT):     return IR_CMD_PREV;
    case IR_ROKU_CMD7(IR_ROKU_FASTFWD):  return IR_CMD_SEEK_FWD;
    case IR_ROKU_CMD7(IR_ROKU_REWIND):   return IR_CMD_SEEK_BACK;
    case IR_ROKU_CMD7(IR_ROKU_VOL_UP):   return IR_CMD_VOL_UP;
    case IR_ROKU_CMD7(IR_ROKU_VOL_DOWN): return IR_CMD_VOL_DOWN;
    case IR_ROKU_CMD7(IR_ROKU_MUTE):     return IR_CMD_MUTE;
    case IR_ROKU_CMD7(IR_ROKU_POWER):    return IR_CMD_POWER;
    case IR_ROKU_CMD7(IR_ROKU_STAR):     return IR_CMD_OUTPUT;
    case IR_ROKU_CMD7(IR_ROKU_UP):       return IR_CMD_UP;
    case IR_ROKU_CMD7(IR_ROKU_DOWN):     return IR_CMD_DOWN;
    case IR_ROKU_CMD7(IR_ROKU_HOME):     return IR_CMD_HOME;
    case IR_ROKU_CMD7(IR_ROKU_BACK):     return IR_CMD_BACK;
    case IR_ROKU_CMD7(IR_ROKU_SLEEP):   return IR_CMD_SLEEP;
    default:                             return IR_CMD_NONE;
    }
}

// Roku auto-repeat detection — by inter-frame TIMING on the 7-bit command; the
// toggle bit is deliberately ignored.
//
// Measured truth (Gate B, instrumented capture 2026-06-13): one physical press
// transmits the command as a burst of full NEC frames a rock-steady ~107 ms
// apart, FLIPPING THE TOGGLE BIT ON EVERY FRAME. Gate A misread this as "the
// toggle flips on each new press" — it actually flips on each retransmitted
// FRAME, so the two frames of a single press carry DIFFERENT toggles. Every
// toggle-based scheme therefore broke: treating a toggle flip as a new press
// made one Play tap pause-then-resume (the "auto-resume"); ignoring time made a
// real press that matched a stale toggle look like a repeat (the "doesn't
// pause"). The toggle is per-frame noise.
//
// So a frame is an auto-repeat iff it carries the SAME command as the previous
// frame within IR_ROKU_BURST_GAP_US — i.e. it is part of the same press burst
// or hold. A longer gap means the button was released and pressed again.
// Cadence within a press/hold is ~107 ms; deliberate re-presses observed were
// >190 ms and typically seconds apart, so a 250 ms window separates them with
// wide margin both ways (and tolerates an occasional dropped frame mid-hold).
#define IR_ROKU_BURST_GAP_US 250000u

typedef struct {
    uint32_t last_cmd7;
    bool     have;
    uint64_t last_us;
} ir_roku_rep_t;

static inline bool ir_roku_is_repeat(ir_roku_rep_t *st, uint32_t code,
                                     uint64_t t_us) {
    uint32_t cmd7 = (code >> 16) & 0x7Fu;
    bool repeat = st->have && cmd7 == st->last_cmd7 &&
                  (t_us - st->last_us) <= IR_ROKU_BURST_GAP_US;
    st->last_cmd7 = cmd7;
    st->last_us   = t_us;
    st->have      = true;
    return repeat;
}

#endif
