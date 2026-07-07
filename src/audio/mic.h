// src/audio/mic.h — PDM microphone capture + decimation to 16 kHz mono PCM.
// PIO0 SM1 clocks MIC_CLK (GPIO28) and shifts in MIC_SIG_1 (GPIO29); a
// free-running ping-pong DMA fills raw PDM byte buffers. The DMA half-completion
// IRQ (DMA_IRQ_1) is serviced on CORE 1 (mic_core1_irq_init): it runs the ST
// OpenPDM /64 filter and pushes PCM into a cross-core SPSC ring that mic_read()
// drains from the core-0 audio refill. Filtering is on core 1 so its ~10% CPU
// never steals core-0 MJPEG-decode time. mic_service() is a retained no-op.
#ifndef MIC_H
#define MIC_H
#include <stdint.h>
#include <stdbool.h>

// One-time: claim PIO SM + 2 DMA channels, load the PDM program (idle, no power).
// Call on core 0 before launching core 1.
void mic_init(void);

// Call ONCE from core 1 (the stream producer, source_run) at startup. Installs +
// enables the mic decimation DMA IRQ ON CORE 1, so the ~10%-CPU OpenPDM filter
// runs there and never steals core-0 MJPEG-decode time (which would crackle the
// audio). Must run after mic_init() has claimed the DMA channels.
void mic_core1_irq_init(void);

// Start the PIO+DMA capture + reset the PCM ring. Idempotent. (MIC_PWR is
// asserted once at boot by ioexp_init() and is never toggled here.)
void mic_start(void);

// Stop capture. Idempotent. (MIC_PWR stays asserted; see mic_start.)
void mic_stop(void);

bool mic_running(void);

// Drain any completed PDM half-buffer -> OpenPDM filter -> PCM ring. Call often
// from the core-0 player loop. Cheap no-op when no half has completed.
void mic_service(void);

// Pop up to n filtered 16 kHz mono PCM samples for the mixer; returns the count
// produced (shortfall = the caller mixes silence). Safe from the audio IRQ.
uint32_t mic_read(int16_t *dst, uint32_t n);

// Mic gain level 0..KMIX_GAIN_MAX (UP/DOWN). Applied at mix time via the scale.
void mic_set_gain(int level);
int  mic_gain(void);

// Recent capture peak (0..32767) for the VU bar; cleared as it is read.
uint16_t mic_peak(void);

#endif // MIC_H
