// src/player/config_store.h — persisted player config (one flash sector).
// Pure format/CRC logic is host-tested; flash I/O is RP2350-only (PICO_BUILD).
#ifndef CONFIG_STORE_H
#define CONFIG_STORE_H
#include <stdint.h>
#include <stdbool.h>

#define CONFIG_MAGIC   0x4657434Du  /* "MCWF" */
#define CONFIG_VERSION 1u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t  hdmi_audio;   // 0 = normal, 1 = HDMI-audio mode
    uint8_t  _reserved;    // room to grow; keep struct 4-byte aligned
    uint32_t crc;          // crc32 over the preceding bytes
} config_blob_t;

// Pure helpers (host-testable):
uint32_t config_crc32(const void *data, uint32_t len);   // standard CRC-32 (poly 0xEDB88320)
void     config_blob_init(config_blob_t *b, uint8_t hdmi_audio); // fills magic/version/crc
bool     config_blob_valid(const config_blob_t *b);      // magic+version+crc check

// Device-side (PICO_BUILD only; defined in config_store.c under #ifdef PICO_BUILD):
uint8_t  config_load_hdmi_audio(void);   // read flash sector; 0 if absent/invalid
void     config_save_and_reboot(uint8_t hdmi_audio); // write sector + watchdog_reboot
#endif
