# usbmsc â€” vendored

A from-scratch USB full-speed mass-storage **host** driver for the RP2350,
driving the USB controller registers directly (no TinyUSB). Mounts a single
USB flash drive (direct, or behind one hub tier) as a 512-byte block device:
polled (no interrupts), self-recovering, with bounded timeouts.

## Provenance

- Upstream: https://github.com/evaderkrub/usbmsc
- Commit: `13ad9c4671186c3cc94f2ac5fa1ae935324d3607`
- License: MIT (see `LICENSE`)
- Verified 1.12 MiB/s on this board 2026-06-12.

Vendored **unmodified**. Only the five `src/*.c` and their `.h` headers plus
`LICENSE` were copied; the upstream `apps/`, `tests/`, build glue and docs were
not. See upstream `README.md` / `AGENTS.md` for design and operational detail.

## API

`usb_msc_init()` (once), `usb_msc_task()` (pump from the main loop â€” drives
hotplug/enumeration), `usb_msc_ready()`, `usb_msc_block_count/size()`,
`usb_msc_read(lba, count, buf)` â†’ `msc_result_t`, `usb_msc_drive_name()`.

## Upstream warning (read before touching `usb_hcd.c`)

**USB DPRAM is Device memory on the Cortex-M33.** Newlib's optimized `memcpy`
uses unaligned halfword accesses for odd-length tails â€” legal on SRAM, an
instant UsageFault against DPRAM. All DPRAM traffic MUST go through the
alignment-safe `dpram_copy()` in `usb_hcd.c`; never bypass it.

## Known issue

After an internal BOT reset, the next op can fail `MSC_MEDIA_ERROR` with a
UNIT ATTENTION sense â€” retry once (our FatFs diskio shim does exactly this).
