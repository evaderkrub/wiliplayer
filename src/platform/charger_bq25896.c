// src/platform/charger_bq25896.c — vendor-parity BQ25896 setup (5V/SPKVDD rail).
// Mirrors rpBatteryChargeBQ25896::startCharging() from the proven FW2 firmware
// (Fw2Display.cpp:997): reset, ADC continuous, EN_ILIM, watchdog off, the
// vendor's "setupBoost" CTRL1 value, charging enabled. OTG_CONFIG (5V boost)
// is left at its post-reset POR default of enabled.
#include "platform/charger_bq25896.h"
#include "platform/diag.h"
#include "hardware/i2c.h"
#include <stdint.h>

#define CHARGER_ADDR 0x6B

static int chg_write(uint8_t reg, uint8_t val) {
    uint8_t msg[2] = { reg, val };
    int rc = i2c_write_blocking(i2c1, CHARGER_ADDR, msg, 2, false);
    if (rc != 2) { DIAG("charger: write reg 0x%02x failed (%d)\n", reg, rc); return -1; }
    return 0;
}

static int chg_read(uint8_t reg, uint8_t *val) {
    int rc = i2c_write_blocking(i2c1, CHARGER_ADDR, &reg, 1, true);
    if (rc == 1) rc = i2c_read_blocking(i2c1, CHARGER_ADDR, val, 1, false);
    if (rc != 1) { DIAG("charger: read reg 0x%02x failed (%d)\n", reg, rc); return -1; }
    return 0;
}

static void chg_rmw(uint8_t reg, uint8_t clear, uint8_t set) {
    uint8_t v;
    if (chg_read(reg, &v) != 0) return;
    chg_write(reg, (uint8_t)((v & (uint8_t)~clear) | set));
}

// Status snapshot. REG0B: VBUS/charge status; REG0C: faults
// (bit6 BOOST_FAULT = the 5V/SPKVDD boost gave up — low battery); REG0E:
// ADC VBAT = 2304mV + 20mV*bits[6:0]; REG11: VBUS ADC.
void charger_bq25896_dump_status(void) {
    uint8_t v0b = 0, v0c = 0, v0e = 0, v11 = 0;
    chg_read(0x0B, &v0b);
    chg_read(0x0C, &v0c);   // NOTE: fault reg is clear-on-read; read once
    chg_read(0x0E, &v0e);
    chg_read(0x11, &v11);
    DIAG("charger: status=0x%02x fault=0x%02x%s vbat=%umV vbus=%umV\n",
         v0b, v0c, (v0c & 0x40) ? " BOOST_FAULT!" : "",
         2304u + 20u * (v0e & 0x7F), 2600u + 100u * (v11 & 0x7F));
}

void charger_bq25896_init(void) {
    chg_write(0x14, 0x80);          // register reset (POR defaults incl. OTG on)
    chg_rmw(0x02, 0x00, 0xC0);      // ADC: start conversion + continuous
    chg_write(0x00, 0x40);          // EN_ILIM: input limit from the ILIM pin
    chg_rmw(0x07, 0x30, 0x00);      // I2C watchdog off
    chg_write(0x09, 0x83);          // vendor "setupBoost" CTRL1 value
    chg_rmw(0x03, 0x00, 0x10);      // CHG_CONFIG on (OTG_CONFIG stays at POR=1)
    DIAG("charger: bq25896 configured (5V rail / SPKVDD up)\n");
}
