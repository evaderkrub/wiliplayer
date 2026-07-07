cmake_minimum_required(VERSION 3.13)

include(pico_sdk_import.cmake)

project(movieplayer C CXX ASM)
pico_sdk_init()

option(MOVIE_SOURCE_FLASH "core 1 streams the flash blob at 0x10100000 instead of USB" OFF)
option(MOVIE_HSTX_SPIKE "build the standalone Phase-0 HSTX DVI spike instead of the player" OFF)
option(MOVIE_HDMI_AUDIO_MEASURE "size the HSTX command buffer for HDMI islands (G0 SRAM probe)" OFF)

if (MOVIE_HSTX_SPIKE)
    # Phase-0 throwaway spike: prove 640x480 DVI scanout from a PSRAM
    # framebuffer. No audio/video/player/stream/usb/fatfs — just the spike main,
    # the HSTX DVI encoder, PSRAM bring-up, and the RTT diag transport.
    add_executable(movieplayer
        src/spike_hstx_main.c
        src/display/hstx_dvi.c
        src/platform/psram.c
        third_party/segger_rtt/SEGGER_RTT.c
        third_party/segger_rtt/SEGGER_RTT_printf.c
    )
else()
add_executable(movieplayer
    src/main.c
    src/input/ir_nec_core.c
    src/input/ir_nec.c
    src/platform/board.c
    src/platform/ioexp_pcal6524.c
    src/platform/charger_bq25896.c
    src/platform/psram.c
    src/display/st7796.c
    src/display/hstx_dvi.c
    src/display/hstx_audio_islands.c
    src/display/font5x7.c
    src/display/dvi_osd.c
    src/video/fwmv.c
    src/video/decode_mjpeg.c
    src/player/player.c
    src/player/osd.c
    src/player/home_ui.c
    src/player/home.c
    src/audio/adpcm.c
    src/audio/codec_nau88c10.c
    src/audio/audio_i2s.c
    src/audio/audio.c
    src/audio/pcm_ring.c
    src/audio/karaoke_mix.c
    src/audio/mic.c
    src/audio/resample.c
    src/audio/hdmi_audio_ring.c
    src/audio/adpcm_byte_ring.c
    src/audio/audio_hdmi.c
    src/player/config_store.c
    third_party/pico_hdmi/src/hstx_packet.c
    third_party/pico_hdmi/src/hstx_data_island_queue.c
    third_party/pico_pdm/OpenPDMFilter.c
    src/stream/stream_ring.c
    src/stream/source.c
    third_party/tjpgd/tjpgd.c
    third_party/fatfs/ff.c
    third_party/fatfs/ffunicode.c
    src/usb/msc_diskio.c
    third_party/usbmsc/usb_parse.c
    third_party/usbmsc/usb_hcd.c
    third_party/usbmsc/usb_core.c
    third_party/usbmsc/usb_msc.c
    third_party/usbmsc/usb_hub.c
    third_party/segger_rtt/SEGGER_RTT.c
    third_party/segger_rtt/SEGGER_RTT_printf.c
)

if (MOVIE_SOURCE_FLASH)
    target_sources(movieplayer PRIVATE src/stream/source_flash.c)
    target_compile_definitions(movieplayer PRIVATE MOVIE_SOURCE_FLASH=1)
else()
    target_sources(movieplayer PRIVATE src/stream/source_usb.c)
endif()
endif()

target_include_directories(movieplayer PRIVATE src src/usb third_party/fatfs third_party/segger_rtt third_party/tjpgd third_party/usbmsc third_party/pico_pdm third_party/pico_hdmi/include)

# 4KB RTT up-buffer: enough for boot-time DIAG to survive until the RTT host
# attaches (tools/rtt.ps1 connects seconds after flash.ps1 resets the board); the
# 1KB default silently drops everything past the first ~40 lines. Kept at 4KB (not
# 8KB) to leave SRAM headroom for the 30KB LCD strip buffers + the 320KB HSTX
# framebuffer. (core 1 gets an explicit 16KB stack in main.c.)
target_compile_definitions(movieplayer PRIVATE BUFFER_SIZE_UP=4096 PICO_BUILD=1)

# NOTE: PICO_EMBED_XIP_SETUP=1 was tried here (e694154) to fix the warm-reset
# "dead until power-cycled" artifact, but it BROKE power-on boot outright on the
# FreeWili 2: the embedded xip_setup blob is built for PICO_BOARD=pico2's Winbond
# flash and misconfigures this board's QMI/flash — boot loops in early crt0/clock
# init before the first DIAG (observed on-device 2026-07-07). The warm-reset
# artifact stands: power-cycle after flashing (memory main-flash-xip-boot-crash).

if (MOVIE_HDMI_AUDIO_MEASURE)
    target_compile_definitions(movieplayer PRIVATE MOVIE_HDMI_AUDIO_MEASURE=1)
endif()

target_link_libraries(movieplayer PRIVATE
    pico_stdlib
    pico_multicore
    hardware_clocks
    hardware_gpio
    hardware_spi
    hardware_dma
    hardware_i2c
    hardware_pio
    hardware_pwm
    hardware_resets
    hardware_flash
    hardware_sync
    hardware_watchdog
)

# FreeWili 2 display processor: flash-resident binary at 0x10000000, movie blob
# at 0x10100000 (see tools/flash_movie.ps1). No UART; USB is host-mode — all
# diagnostics go over SEGGER RTT (src/platform/diag.h, view with tools/rtt.ps1).
pico_enable_stdio_usb(movieplayer 0)
pico_enable_stdio_uart(movieplayer 0)

pico_add_extra_outputs(movieplayer)
