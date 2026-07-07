// src/platform/charger_bq25896.h — minimal BQ25896 charger setup for the 5V rail.
#ifndef CHARGER_BQ25896_H
#define CHARGER_BQ25896_H

// Vendor-parity boot config of the BQ25896 charger (I2C1 @ 0x6B): register
// reset, ADC on, ILIM-pin input limit, I2C watchdog off, charging enabled.
// The post-reset POR defaults leave OTG_CONFIG (the 5V boost) enabled, and
// that 5V rail is SPKVDD — the codec's speaker-driver supply. Without this
// the entire audio path runs perfectly and the speaker stays silent
// (Gate A root cause, 2026-06-11).
// Requires i2c1 to be initialized already (codec_nau88c10_init does that).
void charger_bq25896_init(void);

// DIAG one status/fault/VBAT/VBUS snapshot (fault reg clears on read).
// Called once at boot; also handy when chasing power/audio-rail issues
// (BOOST_FAULT = the 5V/SPKVDD boost gave up).
void charger_bq25896_dump_status(void);

#endif
