#include "player/config_store.h"
#include <string.h>

uint32_t config_crc32(const void *data, uint32_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

void config_blob_init(config_blob_t *b, uint8_t hdmi_audio) {
    b->magic = CONFIG_MAGIC;
    b->version = CONFIG_VERSION;
    b->hdmi_audio = hdmi_audio;
    b->_reserved = 0;
    b->crc = config_crc32(b, (uint32_t)(sizeof *b - sizeof b->crc));
}

bool config_blob_valid(const config_blob_t *b) {
    if (b->magic != CONFIG_MAGIC) return false;
    if (b->version != CONFIG_VERSION) return false;
    return b->crc == config_crc32(b, (uint32_t)(sizeof *b - sizeof b->crc));
}

#ifdef PICO_BUILD
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "hardware/regs/addressmap.h"
#include "platform/board.h"

// Last 4 KB sector of the flash (per PICO_FLASH_SIZE_BYTES). The -SourceFlash
// debug movie blob (0x10100000+) can grow into this sector; a clobbered blob
// just fails the CRC and the board boots normal mode.
#define CONFIG_FLASH_OFF (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

uint8_t config_load_hdmi_audio(void) {
    const config_blob_t *b = (const config_blob_t *)(XIP_BASE + CONFIG_FLASH_OFF);
    return config_blob_valid(b) ? b->hdmi_audio : 0u;
}

void config_save_and_reboot(uint8_t hdmi_audio) {
    static uint8_t page[FLASH_PAGE_SIZE];
    config_blob_t b;
    config_blob_init(&b, hdmi_audio);
    memset(page, 0xFF, sizeof page);
    memcpy(page, &b, sizeof b);
    // Core 1 executes from XIP (USB source loop); it must be stopped before
    // the flash leaves XIP mode. We reboot immediately after, so the saved IRQ
    // state below is deliberately never restored — this function never
    // returns. The bootrom's XIP mode restored after flash_range_program() is
    // conservative but unvalidated at 252 MHz on this board (see
    // board_flash_qmi_retime()'s comment), so we re-assert our proven window
    // before fetching the remaining instructions, including the flash-resident
    // watchdog_reboot() call itself; boot re-runs the same retime as always.
    multicore_reset_core1();
    (void)save_and_disable_interrupts();
    flash_range_erase(CONFIG_FLASH_OFF, FLASH_SECTOR_SIZE);
    flash_range_program(CONFIG_FLASH_OFF, page, sizeof page);
    board_flash_qmi_retime();
    watchdog_reboot(0, 0, 0);
    for (;;) tight_loop_contents();
}
#endif
