// src/platform/psram.h — QSPI PSRAM on the RP2350 QMI CS1 (GPIO 47), memory-
// mapped at PSRAM_BASE once initialized. Used as the multi-megabyte stream
// buffer (USB fills it at ~61 KB/s; the player drains it at the movie rate).
#ifndef PSRAM_H
#define PSRAM_H
#include <stdint.h>
#include <stddef.h>

#define PSRAM_BASE 0x11000000u

// Probe + configure the PSRAM. Returns its size in bytes (0 = not present /
// bad ID). Call once from core 0 before anything touches PSRAM_BASE.
size_t psram_init(void);

// Quick confidence test (word + byte patterns over the first/last 4 KB and a
// stride walk). Returns 0 on pass, negative index info on mismatch.
int psram_memtest(size_t size_bytes);
#endif
