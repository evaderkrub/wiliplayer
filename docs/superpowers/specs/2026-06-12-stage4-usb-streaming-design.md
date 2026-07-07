# Stage 4 design — USB thumb-drive streaming playback

Date: 2026-06-12
Status: approved (design review with user); AMENDED 2026-06-12 at Gate B/C

> **AMENDMENTS (2026-06-12, from Gate B/C hardware findings — see
> `docs/superpowers/findings/2026-06-12-stage4-usb-gates-bc.md`):**
> 1. **The native USB host caps at ~61 KB/s** (one 64-byte bulk packet per
>    full-speed frame — the RP2040-family host hardware polls bulk endpoints
>    once per frame; community-confirmed, unpatchable in practice). §"Stream,
>    don't copy" at full movie bitrate is therefore impossible; the
>    500–800 KB/s estimate in this spec was wrong for this host controller.
> 2. **Redesign (user decision): stream-to-PSRAM pause-and-buffer player.**
>    The 8 MB PSRAM (QMI CS1, GPIO 47 — brought up at 66 MHz, memtested)
>    replaces the 128 KB SRAM ring as the stream buffer. The player pauses
>    (audio drained + clock-preserving, DAC soft-muted) when the ring runs
>    low, shows `BUFFERING nn%` in the letterbox bar, and resumes on refill.
>    A per-file prebuffer target (`size − 55 KB/s × duration`, +8%, clamped)
>    computed by the producer makes files with ≤ ~8 MB deficit play gapless
>    after one up-front buffering phase. Producer streams one file at a time
>    (start_target/files_done/eof_pushed handshake).
> 3. The 1 s in-stream audio lead (§1) remains; pause/resume preserves the
>    media clock exactly (fold-after-abort in audio_stream_pause).
> 4. FatFs R0.15b carries a LOCAL PATCH: upstream fails to clear fname at
>    end-of-directory (broke the canonical f_readdir loop).
> 5. Core 1 runs on a dedicated 16 KB stack (FatFs→tuh_task nesting + USB IRQ
>    overflow the 4 KB scratch_y default).
> 6. MSC reads carry a 2 s timeout + tuh_deinit/tuh_init recovery (the host
>    driver intermittently loses bulk completions under sustained streaming).
> 7. §"hub" assumption refined: the drive port is wired directly to the
>    native USB root (no hub hop observed); hub support stays enabled.
> 8. **FINAL TRANSPORT SWAP**: TinyUSB host (and amendments 1/6's workarounds)
>    was replaced wholesale by the user's from-scratch `usbmsc` driver
>    (github.com/evaderkrub/usbmsc, vendored @13ad9c4): 1.12 MiB/s, polled,
>    self-recovering. References to tuh_*/TinyUSB in this spec describe the
>    superseded interim design; the pause-and-buffer machinery of amendment 2
>    remains as the safety net. See findings/2026-06-12-stage4-gates-cd-final.md.

## Goal

Play FWMV movies from a FAT-formatted USB thumb drive plugged into the
FreeWili 2's on-board hub, streamed — no flashing step and no 15 MB / 2:20
length cap. Find every `*.fwmv` in the drive root, play them alphabetically,
loop the playlist forever. No drive → wait screen + hot-plug.

Decisions made with the user:

- **USB topology**: the display processor's native USB is the upstream host of
  the on-board hub; the drive plugs into that hub. TinyUSB host mode with
  `CFG_TUH_HUB` + `CFG_TUH_MSC`. (RP2350 native USB is full-speed: ~500–800
  KB/s real MSC throughput vs ~107 KB/s needed at q10 — comfortable margin.)
- **Stream, don't copy**: read from the FAT filesystem as the movie plays.
- **Play all, loop**: alphabetical playlist of the drive root; single file
  loops itself. No picker (FW2 buttons live on the main processor).
- **Fallback**: "INSERT USB DRIVE" wait screen, hot-plug both directions
  (start on insert, return to wait screen on yank).

Why a format change: FWMV v1 fights streaming — a 90-minute movie's index
table is ~650 KB (exceeds SRAM) and the audio blob sits at the far end of the
file, so v1 streaming needs three diverging read positions over FAT cluster
chains. v2 interleaves everything into one sequential stream.

## 1. FWMV v2 format (interleaved records)

Header stays exactly 64 bytes (static assert unchanged); `version = 2`.
`index_offset` is written 0 (no index table). `audio_offset`/`audio_size` are
written 0; `audio_codec`/`audio_rate`/`audio_samples` and `FWMV_FLAG_AUDIO`
keep their v1 meaning.

After `data_offset`, a single sequential record stream:

| field      | type | meaning                                 |
|------------|------|-----------------------------------------|
| `type`     | u16  | 1 = VIDEO, 2 = AUDIO, 0xFFFF = END      |
| `reserved` | u16  | 0                                       |
| `size`     | u32  | payload bytes (excl. this 8-byte header)|

Payload follows, padded to a 4-byte boundary (pad bytes not counted in
`size`). Per frame *i*, the packer emits one VIDEO record (the MJPEG bytes)
followed by one AUDIO record (the IMA-ADPCM bytes covering frame *i*'s sample
interval — the headerless nibble stream simply split at byte boundaries;
decoder state carries across records, resets only at file start). One END
record terminates the stream.

Constraints (packer-enforced, player-validated):

- v2 is **MJPEG-only** (RAW565/RLE565 were bring-up codecs; a raw 480×270
  frame can't fit the record cap).
- Record payload ≤ **64 KB** (`FWMV_MAX_RECORD`); bounds the player's frame
  buffer.
- Audio remains IMA-ADPCM 16 kHz mono — same engine rate-lock as Stage 3.

Toolchain: `tools/pack_fwmv.py` emits v2 only (v1 writer removed);
`tools/fwmv_format.py`, `tools/decode_to_png.py`, and
`tests/test_fwmv_pack.py` updated. `--max-bytes` becomes optional/unlimited
(the flash budget mattered for flashing, not for a thumb drive); the packer
still reports duration/size. `tools/convert.ps1` unchanged in interface.

## 2. Two-core architecture

Core 1 produces bytes, core 0 consumes them, through one SPSC byte ring
(**128 KB**, `stream_ring.c`) plus a small shared control block (source
state, generation counter, abort flag — `volatile`/atomics, no locks).

```
core 1                                   core 0
TinyUSB host + FatFs ──► stream ring ──► record parser ──► MJPEG strip decode (unchanged)
  (or flash source)        128 KB            │
                                             └──► audio ADPCM ring ──► IRQ refill (Stage 3 path)
```

- **Core 1 (`src/source/`)** owns the USB host stack and FatFs. State
  machine: `WAIT_DEVICE → MOUNT → SCAN → STREAM → (EOF: next file, wrap)`.
  Streams the current file into the ring in ~16 KB sequential reads. On MSC
  unmount (yank): raise abort, back to `WAIT_DEVICE`. Devices without media
  (the on-board USB2244 SD reader with no card inserted) are skipped.
  Playlist: up to **32 files**, root directory only, name-sorted, looped.
- **Core 0 (player rewrite)** parses the ring per file: read + validate the
  64-byte header (same checks as today's `player_init`), then pull records.
  VIDEO → copy payload into a static 64 KB frame buffer, decode via the
  existing `decode_mjpeg_stream` strip pipeline **unchanged**. AUDIO → feed
  the audio engine's ADPCM ring (§3). END → `audio_restart()`, then parse the
  next file's header from the ring. Core 1 streams ahead continuously and
  never waits on core 0's file position — the per-file header and END record
  make file boundaries self-describing in the byte stream. Abort flag → stop
  audio, wait screen, drain ring, wait for the next mount.
- **Pacing untouched**: audio is still the A/V master clock
  (`audio_samples_played()` vs frame index); the no-audio fallback keeps
  timer pacing. The ring-fill wait ("video starved") spins on core 0 exactly
  where the audio-pacing spin sits today.
- **Startup preroll**: core 0 starts audio + first frame only once the ring
  holds a preroll watermark (e.g. 64 KB or EOF), so playback never starts
  into an immediate underrun.

The 300 KB full-screen framebuffer is **deleted** (MJPEG never used it; the
fatal/wait screens paint via small strip writes). Net SRAM: −300 KB fb,
+128 KB ring, +64 KB frame buffer, +16 KB audio ring, +~25 KB
TinyUSB/FatFs/stacks ≈ **−65 KB vs today**.

## 3. Audio engine: fed-stream API

`src/audio/audio.c` keeps the entire Stage 3 hardware path (PIO I2S, ping-pong
DMA, IRQ refill, MCLK-locked divider). Only the data source changes:

- `audio_stream_start(void)` — arm with an empty internal ADPCM ring
  (**16 KB ≈ 2 s** at 8 KB/s).
- `audio_stream_feed(const uint8_t *data, uint32_t len)` — append ADPCM
  bytes (called from core 0's record loop; single producer).
- `audio_stream_end(void)` — no more bytes for this file (drain, then
  silence).
- `audio_restart()` keeps its role at file/loop boundaries: reset decoder
  state + counters.
- The IRQ refill decodes from the ring. **Dry ring = silence but the sample
  counter keeps advancing** — the master clock never stalls the player; the
  underrun counter surfaces it in the per-second DIAG line.
- `audio_start(blob, size, samples)` (flash-pointer API) is removed with the
  v1 player path.

## 4. USB host + FatFs specifics

- TinyUSB ships with the pico-sdk; host mode on RP2350 native USB,
  `tusb_config.h` with `CFG_TUH_ENABLED`, `CFG_TUH_HUB=1`, `CFG_TUH_MSC=2`,
  hub support for the on-board hub. `tuh_task()` is pumped only on core 1.
- **FatFs R0.15** vendored under `third_party/fatfs/` (ff.c, ffunicode.c,
  diskio glue). Read-only configuration (`FF_FS_READONLY=1`), LFN enabled
  with static buffer. `diskio.c` maps to `tuh_msc_read10` —
  blocking-with-`tuh_task()`-pump, which is safe because both live on core 1.
- Multiple MSC instances can appear (hub: thumb drive + USB2244). Mount each,
  pick the first whose root contains `*.fwmv`; rescan on any mount change.
- The SRAM-only binary keeps `pico_set_binary_type no_flash`; USB IRQ runs on
  core 1 (`tuh_init(BOARD_TUH_RHPORT)` called from core 1 so its IRQs bind
  there).

## 5. Wait screen + tiny font

A minimal 5×7 ASCII font (~500 bytes, uppercase + digits) and a
`st7796_draw_text()` helper that renders through a small strip buffer —
enough for `INSERT USB DRIVE`, per-file DIAG-style status lines, and the
fatal screen. No general GUI work.

## 6. Gate-A test rig: flash source

Compile-time `SOURCE_FLASH=1`: core 1 pushes the v2 blob at `0x10100000`
(flashed by the existing `tools/flash_movie.ps1`) through the same stream
ring instead of running USB. The Gate A clip is packed with
`--max-bytes 15728640` (the flash budget still applies to flashed movies,
just not to drive files). Proves the entire new format + ring + player +
audio pipeline on hardware with zero USB variables, and preserves a no-drive
dev workflow afterwards.

## 7. Hardware verification gates

RTT/SWD workflow as usual (no UART). Findings note per gate in
`docs/superpowers/findings/`.

1. **Gate A — v2 from flash**: pytest green (v2 round-trip, record framing,
   audio split, END/edge cases); a re-converted clip plays from flash through
   the new streaming pipeline — A/V synced, looping, 15 fps stats hold,
   underruns 0.
2. **Gate B — USB bring-up**: thumb drive enumerates behind the hub, FAT
   mounts, root listing over RTT, sequential read benchmark ≥ **300 KB/s**
   (expect 500–800). USB2244-without-card skipped cleanly.
3. **Gate C — streamed movie**: a clip **longer than 2:20** streams from the
   drive end-to-end — proves the length cap is gone. Stats: fps, underruns,
   ring low-water mark.
4. **Gate D — UX**: multi-file playlist loops alphabetically; yank mid-play →
   wait screen; re-insert → playback resumes; boot with no drive → wait
   screen.

## Error handling

- No drive / no `*.fwmv` / unmount mid-play → DIAG + wait screen + keep
  watching (never halt).
- Bad header / non-MJPEG codec / oversized record / truncated file → DIAG,
  skip to next file in the playlist (a playlist of one shows the wait screen
  with an error line).
- MSC read error mid-stream → treat as unmount (abort → wait screen → the
  periodic rescan picks the drive back up if it's still there).
- Audio ring dry (USB stall) → silence + counter, video waits on the sample
  clock as designed; player logs ring low-water marks per second.
- v1 file on the drive → rejected by version check, DIAG names it (one
  re-convert away).

## Risks

- **Hub port power**: assumed up because stock firmware operates FW2 as USB
  host. If the drive doesn't power at Gate B, investigate the main-proc IO
  expander (`USB2244_RST`, hub reset) — may need vendor-parity expander
  writes or main-proc involvement.
- **Full-speed-only host**: some drives are picky behind FS hosts — keep a
  second stick on hand at Gate B; this is per-device, not architectural.
- **TinyUSB host + hub on RP2350** is well-trodden in pico-sdk examples but
  new to this codebase; Gate B isolates it from playback entirely.
- **Throughput**: worst case (high-quality re-encode) ~250 KB/s sustained —
  still under the measured Gate B number or we lower `-Quality`; the packer
  reports bitrate so the trade is visible at convert time.
- **Cross-core ring correctness**: SPSC with one writer/one reader and
  explicit memory barriers; Gate A exercises it at full rate before USB adds
  timing noise.
