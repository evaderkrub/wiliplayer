# HDMI-Audio Production — G0 SRAM Measurement

**Date:** 2026-06-16
**Branch:** `feat/hdmi-audio`
**Gate:** G0 (the spec's #1 production risk — measured BEFORE the invasive union surgery)

## Method

Added a compile-time probe (`tools/build.ps1 -HdmiAudioMeasure` → `MOVIE_HDMI_AUDIO_MEASURE=1`)
that sizes the static `framebuf[]` in `src/display/hstx_dvi.c` to the HDMI data-island
layout (the spike's island formula) while keeping the **full player resident**
(USB/FatFs/PSRAM-ring/decoder/LCD/codec/mic). No behavior change — it only enlarges the
array, so the linker tells us the exact budget.

## Result

- **Baseline (plain DVI, current `main` config):** `.data` 3196 + `.bss` 514,892 ≈ 518,088 B
  of the 532,480 B (520 KB) main SRAM → **~14.4 KB free**. (Stacks live in the separate
  4 KB SCRATCH_X/Y banks, not main SRAM.)
- **Island-sized framebuf + full player:** linker error —
  **`region 'RAM' overflowed by 101,292 bytes`**.
- Plain command buffer = 74,024 dwords (~289 KB); island command buffer = 100,160 dwords
  (~391 KB) → **+102 KB to `.bss`** (the allocated array, not just used bytes).

## Verdict: fits, but ONLY with all three reclamation measures

| Measure | Bytes reclaimed | Notes |
|---|---|---|
| **Union** normal-only LCD/audio buffers under the island-buffer tail | **71,680** | `mjs_buf` 30,720 + audio `buf` 16,384 + `astream_ring` 16,384 + `scratch` 4,096 + `mic_mix` 4,096. Safe because these inits never run in HDMI mode (codec/LCD off). |
| **Drop** the spike's island margin (`4096u` dwords) | **16,384** | The spike's `HSTX_AUDIO_ISLAND_MARGIN` was slack; production sizes exactly. |
| **HDMI video height 288 → 270** | **~17,500** | Real content is 480×270, so 270 crops nothing. Each line ≈ 972 B (video-line 294 dw vs border-line 51 dw). |
| **Total reclaimable** | **≈ 105,560** | vs **101,292** needed → **~4.3 KB headroom**. |

## Consequences for the plan (corrections)

1. **Phase E (the SRAM union) is MANDATORY, not optional.** The union alone (~70 KB) does
   not close the ~101 KB gap; it must be combined with the margin drop and the height trim.
2. **HDMI-mode video height = 270** (`HSTX_HDMI_VID_H = 270`), not 288. Normal mode keeps 288.
3. **Do not carry the 4096-dword island margin** into the production island sizing.
4. **Headroom is ~4 KB — thin.** Watch it at every integrated build. If a later task needs
   more SRAM, the next reclaim candidates are: shrink the 48k stereo ring (`HDMI_RING_FRAMES`
   4096→2048 saves 16 KB), or drop HDMI height further (content is 270, so that would crop —
   avoid). The ring shrink is the safest additional lever (still ~42 ms of slack at 2048).

## Reproduce

```
powershell -File tools/build.ps1 -Clean -HdmiAudioMeasure
# -> ld: region `RAM' overflowed by 101292 bytes
arm-none-eabi-size -A C:/buildfiles/movieplayer/movieplayer.elf   # baseline (without the switch)
```
