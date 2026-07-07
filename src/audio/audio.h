// src/audio/audio.h — audio playback engine (codec + I2S + DMA + decode).
#ifndef AUDIO_H
#define AUDIO_H
#include <stdint.h>
#include <stdbool.h>

#define AUDIO_SAMPLE_RATE 16000

// One-time bring-up: codec registers, PIO I2S + MCLK, DMA channels + IRQ.
// Call once after board_init(); safe with no audio track (engine stays idle).
void audio_init(void);

// Stop playback (DMA aborted; I2S clocks freeze on empty FIFO).
void audio_stop(void);

// Gate A diagnostic: endless test tone.
void audio_start_tone(uint32_t freq_hz);

// Samples handed to the I2S FIFO since (re)start — the playback master clock.
// Keeps advancing through end-of-track silence, so pacing waits never hang.
uint64_t audio_samples_played(void);

// Refill-too-late events since (re)start (0 = healthy).
uint32_t audio_underruns(void);

// Runtime attenuation: every sample is shifted right by `shift` (0 = full
// scale, 2 = -12 dB, ...). Takes effect at the next buffer refill.
void audio_set_gain_shift(int shift);

// Karaoke: when enabled, the engine shrinks its I2S output buffer to ~16 ms so
// mic monitoring latency is ~16-32 ms, and refill() mixes live mic PCM
// (mic_read) into the movie audio. The buffer-size change takes effect at the
// next stream prime (audio_stream_start/go), so toggle BEFORE starting a file.
// Do not call while a stream is actively playing (ignored if you do).
void audio_set_karaoke(bool on);

// ---- v2 fed-stream API (FWMV v2 record player) ----
// Lifecycle per file: audio_stream_start() -> audio_stream_feed()... ->
// audio_stream_go() (after the lead is buffered) -> more feeds during playback
// -> audio_stream_end() at END record -> audio_stop().

// Arm the stream source: resets the ADPCM ring, decoder state and counters.
// The engine stays silent until audio_stream_go().
void audio_stream_start(void);

// audio_stream_start() variant for mid-file entry: seeds the ADPCM decoder
// with the index-snapshot state instead of resetting it (the FWMV v2 audio
// stream is headerless and stateful from file start).
void audio_stream_start_seeded(int16_t predictor, uint8_t step_index);

// Append ADPCM bytes; returns how many were accepted (ring may be full).
uint32_t audio_stream_feed(const uint8_t *data, uint32_t len);

// Free bytes in the stream ring.
uint32_t audio_stream_space(void);

// Begin playback (prime + DMA start). Idempotent.
void audio_stream_go(void);

bool audio_stream_running(void);

// No more bytes will arrive for this file: a dry ring is end-of-track, not an
// underrun, from here on.
void audio_stream_end(void);

// PCM samples represented by all bytes fed since audio_stream_start().
uint64_t audio_stream_samples_fed(void);

// Pause/resume around a buffering stall. Pause REQUIRES the stream to be
// drained first (samples_played >= samples_fed) so no real samples are lost
// in the aborted DMA buffers — the player guarantees this. The media clock
// (audio_samples_played) stays monotonic across the pause: pause folds the
// in-flight partial buffer into the counter, resume re-primes WITHOUT the
// counter reset that audio_stream_go() performs.
void audio_stream_pause(void);
void audio_stream_resume(void);

#endif
