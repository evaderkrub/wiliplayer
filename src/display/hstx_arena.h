// src/display/hstx_arena.h — ONE physical SRAM arena shared between the two
// boot-latched display modes (normal LCD+codec vs HDMI-audio islands).
//
// WHY THIS IS SAFE (the union invariant):
//   hstx_dvi.c owns a single static command buffer `g_hstx_arena[HSTX_ARENA_DWORDS]`,
//   sized to the LARGER of the two scanout layouts — the HDMI island layout
//   (HSTX_ISLAND_DWORDS ~= 92,159 dwords). The plain-DVI layout only ever fills/reads
//   the PREFIX [0 .. HSTX_PLAIN_DWORDS); the tail [HSTX_PLAIN_DWORDS .. ARENA) is
//   NEVER touched in normal mode.
//
//   So the normal-mode-only buffers (audio ping-pong + stream ring + decode staging +
//   MJPEG LCD strips + mic PDM/PCM buffers) can ALIAS that never-used tail. Each mode
//   only ever touches its own half:
//     - HDMI mode uses the WHOLE arena as island command words; its init skips
//       audio_init()/decode init/mic_init(), so the tail aliases are never used.
//     - Normal mode uses only the prefix for the command buffer and reuses the tail
//       for the LCD/audio/mic buffers (assigned in audio_init()/decode init/mic_init(),
//       which run ONLY in normal mode — see src/main.c boot-flag branch + commit
//       64b4b95). The two modes are mutually exclusive per boot.
//
//   NOTE (why HSTX_VID_H_MAX was reduced 288->272): the tail starts at the plain-DVI
//   extent (HSTX_PLAIN_DWORDS, which grows with the normal-mode stored DVI height). To
//   fit the FULL set of normal-only buffers in the never-touched-in-HDMI overlap
//   region (so they cost ZERO extra SRAM), the plain extent must end early enough that
//   [plain_extent .. real_hdmi_island_fill) holds them. Dropping the normal stored DVI
//   height 288->272 (DVI center-crops 16 px; the LCD always shows the full frame, and
//   the decoder decouples the two heights) moves the tail start earlier and reclaims
//   the mic buffers' SRAM for free. This is the plan's sanctioned SRAM fallback.
//
// LAYOUT of the tail (byte offsets from HSTX_ARENA_TAIL_BYTES, all 4-byte aligned and
// non-overlapping — an overlap here corrupts video or audio):
//   off      size(B)  buffer                         owner
//   0        16384    audio buf[2][2048] (u32)       audio.c   (ping-pong DMA frames)
//   16384    16384    astream_ring[16384] (u8)       audio.c   (fed ADPCM byte ring)
//   32768    4096     scratch[2048] (i16)            audio.c   (decode staging)
//   36864    4096     mic_mix[2048] (i16)            audio.c   (mic-mix staging)
//   40960    30720    mjs_buf[2][480*16] (u16)       decode_mjpeg.c (LCD strips)
//   71680    4096     pcm_storage[2048] (i16)        mic.c     (mic PCM ring)
//   75776    2048     pdm_buf[2][1024] (u8)          mic.c     (mic PDM DMA halves)
//   77824    --       end
#ifndef HSTX_ARENA_H
#define HSTX_ARENA_H
#include <stdint.h>

// Island-layout size (the larger member). Mirrors HSTX_ISLAND_DWORDS in hstx_dvi.c:
//   VBLANK  = (2 + 2*MODE_V_SYNC_WIDTH) + PORCH_AUDIO*45 + (PORCH_LINES-PORCH_AUDIO)*6
//           = (2 + 4) + 20*45 + (43-20)*6 = 6 + 900 + 138 = 1044
//             (only the <=17 porch lines the scheduler picks for audio are 45-dword
//              island lines; the rest are plain 6-dword blanks — tight bound, runtime
//              overflow-guarded in hstx_build())
//   ACTIVE  = HSTX_HDMI_VID_H*(54 + HSTX_VID_W_MAX/2) + (480-HSTX_HDMI_VID_H)*51
//           = 264*294 + 216*51 = 77616 + 11016 = 88632   (HSTX_HDMI_VID_H = 264)
//   MARGIN  = 128
//   total   = 1044 + 88632 + 128 = 89804
// (A _Static_assert in hstx_dvi.c pins this to the computed HSTX_ISLAND_DWORDS so the
//  two can never silently drift. Trimmed from 91262 @270 -> 89804 @264 to free SRAM
//  for the 2048-frame HDMI audio ring while keeping the normal-buffer union tail valid.)
#define HSTX_ARENA_DWORDS 89804u

// Start of the never-used-in-normal tail = the plain-DVI command-buffer extent for the
// normal stored height HSTX_VID_H_MAX=272:
//   HSTX_PLAIN_DWORDS = 200 + 272*(11 + 240) + (480-272)*8 = 200 + 68272 + 1664 = 70136.
// (Pinned to the computed plain-DVI extent by a _Static_assert in hstx_dvi.c.)
#define HSTX_PLAIN_DWORDS  70136u
#define HSTX_ARENA_TAIL_BYTES (HSTX_PLAIN_DWORDS * 4u)   // 280544

extern uint32_t g_hstx_arena[HSTX_ARENA_DWORDS];

// Byte pointer to the start of the arena tail.
#define HSTX_ARENA_TAIL_PTR  ((uint8_t *)g_hstx_arena + HSTX_ARENA_TAIL_BYTES)

// Fixed, non-overlapping byte offsets WITHIN the tail for each unioned buffer.
#define HSTX_OFF_AUDIO_BUF   0u        // audio buf[2][2048] u32 : 16384 B
#define HSTX_OFF_ASTREAM     16384u    // astream_ring[16384] u8 : 16384 B
#define HSTX_OFF_SCRATCH     32768u    // scratch[2048] i16      : 4096 B
#define HSTX_OFF_MIC_MIX     36864u    // mic_mix[2048] i16      : 4096 B
#define HSTX_OFF_MJS_BUF     40960u    // mjs_buf[2][480*16] u16 : 30720 B
#define HSTX_OFF_PCM_STORAGE 71680u    // pcm_storage[2048] i16  : 4096 B
#define HSTX_OFF_PDM_BUF     75776u    // pdm_buf[2][1024] u8    : 2048 B
#define HSTX_TAIL_USED_BYTES 77824u    // end of the last unioned buffer

// Typed accessors (cast the tail byte pointer to the buffer's element type).
#define HSTX_ARENA_AUDIO_BUF \
    ((uint32_t (*)[2048])(HSTX_ARENA_TAIL_PTR + HSTX_OFF_AUDIO_BUF))
#define HSTX_ARENA_ASTREAM \
    ((uint8_t  *)(HSTX_ARENA_TAIL_PTR + HSTX_OFF_ASTREAM))
#define HSTX_ARENA_SCRATCH \
    ((int16_t  *)(HSTX_ARENA_TAIL_PTR + HSTX_OFF_SCRATCH))
#define HSTX_ARENA_MIC_MIX \
    ((int16_t  *)(HSTX_ARENA_TAIL_PTR + HSTX_OFF_MIC_MIX))
#define HSTX_ARENA_MJS_BUF \
    ((uint16_t (*)[480 * 16])(HSTX_ARENA_TAIL_PTR + HSTX_OFF_MJS_BUF))
#define HSTX_ARENA_PCM_STORAGE \
    ((int16_t  *)(HSTX_ARENA_TAIL_PTR + HSTX_OFF_PCM_STORAGE))
#define HSTX_ARENA_PDM_BUF \
    ((uint8_t  (*)[1024])(HSTX_ARENA_TAIL_PTR + HSTX_OFF_PDM_BUF))

// The tail must hold every unioned buffer without spilling past the arena.
_Static_assert(HSTX_ARENA_TAIL_BYTES + HSTX_TAIL_USED_BYTES
                   <= HSTX_ARENA_DWORDS * 4u,
               "hstx_arena: unioned normal-only buffers overflow the island-buffer tail");

#endif // HSTX_ARENA_H
