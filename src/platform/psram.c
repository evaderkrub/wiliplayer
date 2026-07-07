// src/platform/psram.c — QSPI PSRAM bring-up on the RP2350 QMI chip-select 1
// (GPIO 47 = SRAMD_CS on the FW2 pin map). Memory-maps at PSRAM_BASE
// (0x11000000) for both cores once configured.
//
// The QMI direct-mode init sequence (exit QPI 0xF5, read ID 0x9F, reset enable
// 0x66 / reset 0x99 / quad enable 0x35, then quad read 0xEB / quad write 0x38
// formats) is adapted from SparkFun's proven open-source implementation:
//   https://github.com/sparkfun/sparkfun-pico/blob/main/sparkfun_pico/sfe_psram.c
// which itself follows the canonical RP2350 / APS6404 sequence (also seen in
// Raspberry Pi's pico-examples and MicroPython). The femtosecond timing math
// for MAX_SELECT (tCEM 8 us) / MIN_DESELECT (50 ns) is from the same source.
//
// Differences from the reference, for this board's first bring-up:
//   - clk_sys runs overclocked at 264 MHz, so all divisors are derived from
//     clock_get_hz(clk_sys) at runtime (never hard-coded).
//   - We cap SCK conservatively at <= 84 MHz (not the 109 MHz APS6404-3.3V
//     max) so a slower PSRAM grade still works; correctness over speed. At
//     264 MHz that gives divisor 4 -> 66 MHz SCK.
//   - RXDELAY is bumped to 2 half-cycles for margin on the read data sample.
//   - DIAG output of detected KGD/EID/size and the chosen divisor/actual SCK.

#include "platform/psram.h"
#include "platform/diag.h"

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/sync.h"
#include "hardware/structs/qmi.h"
#include "hardware/structs/xip_ctrl.h"

#define PSRAM_CS_PIN 47u

// PSRAM SPI command codes (APS6404 / generic QSPI PSRAM).
#define PSRAM_CMD_QUAD_END    0xF5u
#define PSRAM_CMD_QUAD_ENABLE 0x35u
#define PSRAM_CMD_READ_ID     0x9Fu
#define PSRAM_CMD_RSTEN       0x66u
#define PSRAM_CMD_RST         0x99u
#define PSRAM_CMD_QUAD_READ   0xEBu
#define PSRAM_CMD_QUAD_WRITE  0x38u
#define PSRAM_CMD_NOOP        0xFFu
#define PSRAM_ID              0x5Du   // expected KGD byte for APS6404-class

// Timing math, done in femtoseconds (1e-15 s) to keep it integer-only.
#define SEC_TO_FS 1000000000000000ll
// tCEM max chip-select assertion = 8 us. MAX_SELECT is in units of 64 SCK
// cycles, so 8e6 ns -> 8000e6 fs, divided by 64 -> 125e6 fs per unit.
#define PSRAM_MAX_SELECT_FS64 125000000u
// Minimum CS deselect time 50 ns -> 50e6 fs.
#define PSRAM_MIN_DESELECT_FS 50000000u
// Conservative SCK ceiling for first bring-up (APS6404 3.3V max is 109 MHz;
// some grades are 84 MHz, so cap here to stay safe regardless of grade).
#define PSRAM_MAX_SCK_HZ 84000000u

// ---------------------------------------------------------------------------
// Read the chip ID over QMI direct mode (standard SPI) and decode the size.
// Returns size in bytes, or 0 if the KGD byte does not match APS6404.
// Must run with interrupts disabled and not from flash (direct mode stalls XIP).
static size_t __no_inline_not_in_flash_func(psram_read_size)(uint8_t *out_kgd,
                                                             uint8_t *out_eid) {
    size_t psram_size = 0;
    uint32_t intr_stash = save_and_disable_interrupts();

    // Direct mode, slow divisor (30) for the ID read.
    qmi_hw->direct_csr = 30u << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    // Wait for any XIP-transfer cooldown to clear before the first direct op.
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) != 0) {}

    // Exit QPI mode in case a prior init left it there (quad-width command).
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS |
                        QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB |
                        PSRAM_CMD_QUAD_END;
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) != 0) {}
    (void)qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;

    // Read ID: command 0x9F, then 3 dummy + addr bytes, KGD at byte 5, EID at 6.
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    uint8_t kgd = 0, eid = 0;
    for (size_t i = 0; i < 7; i++) {
        qmi_hw->direct_tx = (i == 0) ? PSRAM_CMD_READ_ID : PSRAM_CMD_NOOP;
        while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS) == 0) {}
        while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) != 0) {}
        if (i == 5)      kgd = (uint8_t)qmi_hw->direct_rx;
        else if (i == 6) eid = (uint8_t)qmi_hw->direct_rx;
        else             (void)qmi_hw->direct_rx;
    }
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);

    if (kgd == PSRAM_ID) {
        psram_size = 1024u * 1024u;          // 1 MiB base
        uint8_t size_id = eid >> 5;
        if (eid == 0x26 || size_id == 2)      psram_size *= 8;   // 8 MiB (APS6404L)
        else if (size_id == 0)                psram_size *= 2;
        else if (size_id == 1)                psram_size *= 4;
    }
    restore_interrupts(intr_stash);

    if (out_kgd) *out_kgd = kgd;
    if (out_eid) *out_eid = eid;
    return psram_size;
}

// ---------------------------------------------------------------------------
// Program the QMI CS1 timing register from the actual clk_sys, capping SCK.
// Returns the chosen clock divider (also DIAGs divider + actual SCK).
static uint8_t __no_inline_not_in_flash_func(psram_set_timing)(void) {
    uint32_t sys_hz = (uint32_t)clock_get_hz(clk_sys);

    // Smallest divider that keeps SCK <= the conservative ceiling.
    uint8_t clk_div = (uint8_t)((sys_hz + PSRAM_MAX_SCK_HZ - 1) / PSRAM_MAX_SCK_HZ);
    if (clk_div < 1) clk_div = 1;

    uint32_t fs_per_cycle = (uint32_t)(SEC_TO_FS / sys_hz);
    uint8_t max_select  = (uint8_t)(PSRAM_MAX_SELECT_FS64 / fs_per_cycle);
    uint8_t min_deselect =
        (uint8_t)((PSRAM_MIN_DESELECT_FS + fs_per_cycle - 1) / fs_per_cycle);

    uint32_t intr_stash = save_and_disable_interrupts();
    qmi_hw->m[1].timing =
        QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
        3u           << QMI_M1_TIMING_SELECT_HOLD_LSB |   // +3 cyc CS hold
        1u           << QMI_M1_TIMING_COOLDOWN_LSB |
        2u           << QMI_M1_TIMING_RXDELAY_LSB |       // generous read sample delay
        max_select   << QMI_M1_TIMING_MAX_SELECT_LSB |
        min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB |
        (uint32_t)clk_div << QMI_M1_TIMING_CLKDIV_LSB;
    restore_interrupts(intr_stash);

    DIAG("psram: clk_sys=%u kHz div=%u SCK=%u kHz maxSel=%u minDesel=%u rxdelay=2\n",
         (unsigned)(sys_hz / 1000), (unsigned)clk_div,
         (unsigned)((sys_hz / clk_div) / 1000),
         (unsigned)max_select, (unsigned)min_deselect);
    return clk_div;
}

size_t __no_inline_not_in_flash_func(psram_init)(void) {
    gpio_set_function(PSRAM_CS_PIN, GPIO_FUNC_XIP_CS1);

    uint8_t kgd = 0, eid = 0;
    size_t psram_size = psram_read_size(&kgd, &eid);
    DIAG("psram: KGD=0x%02x EID=0x%02x size=%u bytes\n",
         kgd, eid, (unsigned)psram_size);
    if (psram_size == 0) {
        DIAG("psram: no valid chip (KGD != 0x5D)\n");
        return 0;
    }

    uint32_t intr_stash = save_and_disable_interrupts();
    qmi_hw->direct_csr = 30u << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) != 0) {}

    // Reset-enable, reset, then quad-enable (single-SPI commands).
    for (uint8_t i = 0; i < 3; i++) {
        qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        qmi_hw->direct_tx = (i == 0) ? PSRAM_CMD_RSTEN
                          : (i == 1) ? PSRAM_CMD_RST
                                     : PSRAM_CMD_QUAD_ENABLE;
        while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) != 0) {}
        qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
        for (size_t j = 0; j < 20; j++) __asm volatile("nop");
        (void)qmi_hw->direct_rx;
    }
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);
    restore_interrupts(intr_stash);

    psram_set_timing();

    intr_stash = save_and_disable_interrupts();
    // Quad read: 0xEB, all phases quad-width, 24 dummy bits (6 wait cycles).
    qmi_hw->m[1].rfmt =
        QMI_M1_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_PREFIX_WIDTH_LSB |
        QMI_M1_RFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_RFMT_ADDR_WIDTH_LSB |
        QMI_M1_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_RFMT_SUFFIX_WIDTH_LSB |
        QMI_M1_RFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_RFMT_DUMMY_WIDTH_LSB |
        QMI_M1_RFMT_DUMMY_LEN_VALUE_24   << QMI_M1_RFMT_DUMMY_LEN_LSB |
        QMI_M1_RFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_RFMT_DATA_WIDTH_LSB |
        QMI_M1_RFMT_PREFIX_LEN_VALUE_8   << QMI_M1_RFMT_PREFIX_LEN_LSB |
        QMI_M1_RFMT_SUFFIX_LEN_VALUE_NONE << QMI_M1_RFMT_SUFFIX_LEN_LSB;
    qmi_hw->m[1].rcmd = (uint32_t)PSRAM_CMD_QUAD_READ << QMI_M1_RCMD_PREFIX_LSB |
                        0u << QMI_M1_RCMD_SUFFIX_LSB;

    // Quad write: 0x38, all phases quad-width, no dummy phase.
    qmi_hw->m[1].wfmt =
        QMI_M1_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_PREFIX_WIDTH_LSB |
        QMI_M1_WFMT_ADDR_WIDTH_VALUE_Q   << QMI_M1_WFMT_ADDR_WIDTH_LSB |
        QMI_M1_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M1_WFMT_SUFFIX_WIDTH_LSB |
        QMI_M1_WFMT_DUMMY_WIDTH_VALUE_Q  << QMI_M1_WFMT_DUMMY_WIDTH_LSB |
        QMI_M1_WFMT_DUMMY_LEN_VALUE_NONE << QMI_M1_WFMT_DUMMY_LEN_LSB |
        QMI_M1_WFMT_DATA_WIDTH_VALUE_Q   << QMI_M1_WFMT_DATA_WIDTH_LSB |
        QMI_M1_WFMT_PREFIX_LEN_VALUE_8   << QMI_M1_WFMT_PREFIX_LEN_LSB |
        QMI_M1_WFMT_SUFFIX_LEN_VALUE_NONE << QMI_M1_WFMT_SUFFIX_LEN_LSB;
    qmi_hw->m[1].wcmd = (uint32_t)PSRAM_CMD_QUAD_WRITE << QMI_M1_WCMD_PREFIX_LSB |
                        0u << QMI_M1_WCMD_SUFFIX_LSB;

    // Allow writes to the XIP CS1 window.
    xip_ctrl_hw->ctrl |= XIP_CTRL_WRITABLE_M1_BITS;
    restore_interrupts(intr_stash);

    return psram_size;
}

// ---------------------------------------------------------------------------
// Confidence test. Word patterns + an address-as-data pattern over the first
// 4 KB and last 4 KB, plus a one-word-per-64-KB stride walk across the whole
// device. Returns 0 on pass; on the first mismatch DIAGs the failing byte
// offset / expected / actual and returns a negative code.
static int psram_check_word(size_t off, uint32_t expect) {
    volatile uint32_t *p = (volatile uint32_t *)(PSRAM_BASE + off);
    *p = expect;
    uint32_t got = *p;
    if (got != expect) {
        DIAG("psram: memtest FAIL @+0x%08x exp=0x%08x got=0x%08x\n",
             (unsigned)off, (unsigned)expect, (unsigned)got);
        return -1;
    }
    return 0;
}

int psram_memtest(size_t size_bytes) {
    if (size_bytes < 4096) return -1;

    static const uint32_t pats[] = {0xAA55AA55u, 0x55AA55AAu, 0x00000000u,
                                    0xFFFFFFFFu, 0x12345678u};

    // First 4 KB and last 4 KB: fixed word patterns then address-as-data.
    const size_t regions[2] = {0, size_bytes - 4096};
    for (int r = 0; r < 2; r++) {
        size_t base = regions[r];
        for (size_t pi = 0; pi < sizeof pats / sizeof pats[0]; pi++) {
            for (size_t off = 0; off < 4096; off += 4) {
                if (psram_check_word(base + off, pats[pi])) return -2;
            }
        }
        // Address-as-data: each word holds its own absolute offset.
        for (size_t off = 0; off < 4096; off += 4) {
            if (psram_check_word(base + off, (uint32_t)(base + off))) return -3;
        }
    }

    // Stride walk: one word every 64 KB, address-as-data, written then verified
    // in a second pass so a stuck/aliased address line shows up.
    for (size_t off = 0; off + 4 <= size_bytes; off += 64u * 1024u) {
        *(volatile uint32_t *)(PSRAM_BASE + off) = (uint32_t)(off ^ 0xC3C3C3C3u);
    }
    for (size_t off = 0; off + 4 <= size_bytes; off += 64u * 1024u) {
        uint32_t expect = (uint32_t)(off ^ 0xC3C3C3C3u);
        uint32_t got = *(volatile uint32_t *)(PSRAM_BASE + off);
        if (got != expect) {
            DIAG("psram: memtest FAIL (stride) @+0x%08x exp=0x%08x got=0x%08x\n",
                 (unsigned)off, (unsigned)expect, (unsigned)got);
            return -4;
        }
    }

    return 0;
}
