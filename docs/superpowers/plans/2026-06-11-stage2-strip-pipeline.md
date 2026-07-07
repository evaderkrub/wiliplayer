# Stage 2: Strip-Pipelined DMA Playback + Overclock — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Lock 15 fps at full 480×270 by streaming TJpgDec's MCU-row strips to the panel via DMA while the next strip decodes, then shrinking decode time with a hardware-gated overclock.

**Architecture:** The display driver gains a frame-stream API (one CS/RAMWR session per frame — the reference-proven DMA shape — with per-strip DMA inside it). The MJPEG decoder gains a streaming entry point with two 15,360-byte strip buffers. The player calls it for MJPEG; the blocking paths remain for RAW565/bars/fallback. Overclock is a separate, measured task with a fallback ladder.

**Tech Stack:** Pico SDK 2.2.0 (`hardware_dma` already linked), RP2350 @ 200→264 MHz, TJpgDec R0.03, SEGGER RTT, openocd/SWD.

**Spec:** `docs/superpowers/specs/2026-06-11-stage2-strip-pipeline-design.md`
**Branch:** `feat/stage2-strip-pipeline` (already checked out)

**Facts the engineer must know:**
- Working dir `C:\~prj\Dropbox\vibeProjects\movieplayer`; the `~` is LITERAL. `C:\~prj\Dropbox\FreeWilli\` is READ-ONLY.
- `src/display/st7796.c`'s init sequence and NOP guard pattern are hardware-truths — never remove or "simplify" them. This panel drops commands on thin CS/DC margins and drops rapid per-row writes entirely (see `docs/superpowers/findings/2026-06-11-stage1-playback.md`).
- Build: `powershell -File tools/build.ps1`. Flash: `tools/flash.ps1`. RTT capture: flash first, then `tools/rtt.ps1 -Seconds N` (target-side ring buffer retains boot lines). Movie is already in flash at 0x10100000.
- Stage 1 measured: decode 64–70 ms, blit 24.6 ms, fps 10–12. The clip: 60 frames, 480×270, MJPEG, 15 fps.
- Hardware gates need the user's eyes — STOP and ask at gates marked USER GATE.

---

### Task 1: Driver frame-stream API (DMA strips inside one CS session)

**Files:**
- Modify: `src/display/st7796.c` (add include + three functions; extract bar painting)
- Modify: `src/display/st7796.h` (declarations)

- [ ] **Step 1: Add the DMA include**

In `src/display/st7796.c`, after `#include "hardware/gpio.h"` add:
```c
#include "hardware/dma.h"
```

- [ ] **Step 2: Add the stream functions**

Insert after the existing `push_pixels()` function (before `st7796_blit_full`):

```c
// ---- Frame streaming: ONE RAMWR/CS session per frame, strips fed by DMA. ----
// This is the write shape the reference driver proved on this panel (whole-frame
// DMA with CS held low); we just chunk the source into strips so decode can fill
// one buffer while DMA drains the other. No CS/DC edges occur between strips.

static int stream_dma_chan = -1;

void st7796_stream_begin(int x0, int y0, int w, int h) {
    if (stream_dma_chan < 0)
        stream_dma_chan = dma_claim_unused_channel(true);
    st7796_set_window((uint16_t)x0, (uint16_t)y0,
                      (uint16_t)(x0 + w - 1), (uint16_t)(y0 + h - 1));
    push_begin();   // CS low + RAMWR + DC high; session stays open until stream_end
}

void st7796_stream_strip(const uint8_t *bytes, size_t n) {
    // Wait for the previous strip to finish before retargeting the channel; this
    // is also what hands the previous buffer back to the decoder.
    dma_channel_wait_for_finish_blocking(stream_dma_chan);
    dma_channel_config c = dma_channel_get_default_config(stream_dma_chan);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_dreq(&c, spi_get_dreq(LCD_SPI, true));
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    dma_channel_configure(stream_dma_chan, &c,
                          &spi_get_hw(LCD_SPI)->dr,   // write: SPI TX FIFO
                          bytes,                       // read: strip buffer
                          n, true);                    // start now
}

void st7796_stream_end(void) {
    dma_channel_wait_for_finish_blocking(stream_dma_chan);
    // DMA done != shifted out: drain the SPI before raising CS.
    while (spi_get_hw(LCD_SPI)->sr & SPI_SSPSR_BSY_BITS) tight_loop_contents();
    push_end();     // CS high with NOP guard
}
```

- [ ] **Step 3: Extract bar painting as a public function**

Replace the entire `st7796_blit_centered` function with these two functions (the bar-paint logic is verbatim today's, just moved):

```c
void st7796_paint_bars(int w, int h, uint16_t bar_be) {
    static int painted_w = -1, painted_h = -1;
    static uint16_t painted_bar = 0;
    if (painted_w == w && painted_h == h && painted_bar == bar_be) return;
    // Paint the letterbox bars, each as ONE block write — a repeated line streamed
    // inside a single RAMWR session. (Per-row writes are a shape this panel drops;
    // block windows are the proven shape.)
    int y0 = (ST7796_H - h) / 2;
    static uint16_t line[ST7796_W];
    for (int x = 0; x < ST7796_W; x++) line[x] = bar_be;
    int bot = y0 + h;                        // rows bot..ST7796_H-1
    if (y0 > 0) {
        st7796_set_window(0, 0, ST7796_W - 1, y0 - 1);
        push_begin();
        for (int y = 0; y < y0; y++)
            spi_write_blocking(LCD_SPI, (const uint8_t *)line, sizeof line);
        push_end();
    }
    if (bot < ST7796_H) {
        st7796_set_window(0, bot, ST7796_W - 1, ST7796_H - 1);
        push_begin();
        for (int y = bot; y < ST7796_H; y++)
            spi_write_blocking(LCD_SPI, (const uint8_t *)line, sizeof line);
        push_end();
    }
    // Side bars unhandled: clips are always full panel width (w == 480).
    painted_w = w; painted_h = h; painted_bar = bar_be;
}

void st7796_blit_centered(const uint16_t *img, int w, int h, uint16_t bar_be, bool wait) {
    st7796_paint_bars(w, h, bar_be);
    int x0 = (ST7796_W - w) / 2, y0 = (ST7796_H - h) / 2;
    st7796_set_window(x0, y0, x0 + w - 1, y0 + h - 1);
    push_pixels((const uint8_t *)img, (size_t)w * h * 2);
    (void)wait;
}
```

- [ ] **Step 4: Header declarations**

In `src/display/st7796.h`, after the `st7796_blit_centered` declaration add:

```c
// Paint the letterbox bars around a centered w*h image in `bar_be` (big-endian
// RGB565). Cached: repaints only when w/h/bar_be change. Blocking block writes.
void st7796_paint_bars(int w, int h, uint16_t bar_be);

// ---- Frame streaming (DMA): one RAMWR/CS session per frame, fed in strips. ----
// stream_begin sets the centered window and opens the session; each stream_strip
// waits for the PREVIOUS strip's DMA (returning that buffer to the caller) and
// starts DMA on `bytes` (which must stay valid until the next call or stream_end);
// stream_end drains DMA + SPI and closes the session.
void st7796_stream_begin(int x0, int y0, int w, int h);
void st7796_stream_strip(const uint8_t *bytes, size_t n);
void st7796_stream_end(void);
```

Also update the header's file-top comment line `// bring-up; DMA blits arrive in a later phase.` to `// bring-up paths plus a DMA frame-stream API for playback.`

- [ ] **Step 5: Build (compile check)**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`. (`hardware_dma` is already in `target_link_libraries`.)

- [ ] **Step 6: Commit**

```powershell
git add src/display/st7796.c src/display/st7796.h
git commit -m @'
feat: DMA frame-stream API (strips inside one CS session) + paint_bars extraction

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 2: Streaming MJPEG decode

**Files:**
- Modify: `src/video/decode_mjpeg.c` (add streaming entry point; existing buffer path stays)
- Modify: `src/video/decoder.h` (declaration)

- [ ] **Step 1: Add the streaming decoder to `src/video/decode_mjpeg.c`**

Append at the end of the file:

```c
// ---- Streaming mode: decode straight to the panel through the strip pipeline. ----
// TJpgDec emits MCU blocks strictly left-to-right, top-to-bottom. Blocks accumulate
// (byte-swapped) into one of two strip buffers sized for the tallest MCU (16 rows);
// when the block with r->right == w-1 completes a strip, it is handed to DMA and
// decode continues into the other buffer.

#include "display/st7796.h"

#define MJS_MAX_STRIP_H 16

typedef struct {
    const uint8_t *src; uint32_t src_size, src_pos;
    int w, h;            // image dims (== panel window dims)
    int strip_h;         // MCU row height in pixels (jd.msy * 8)
    int strip_top;       // image y of the active strip's first row
    uint16_t *strip;     // active strip buffer
    int buf_idx;
} mjs_ctx_t;

static uint16_t mjs_buf[2][ST7796_W * MJS_MAX_STRIP_H];

static size_t mjs_in_cb(JDEC *jd, uint8_t *buf, size_t len) {
    mjs_ctx_t *c = (mjs_ctx_t *)jd->device;
    uint32_t avail = c->src_size - c->src_pos;
    if (len > avail) len = avail;
    if (buf) memcpy(buf, c->src + c->src_pos, len);
    c->src_pos += len;
    return len;
}

static int mjs_out_cb(JDEC *jd, void *bitmap, JRECT *r) {
    mjs_ctx_t *c = (mjs_ctx_t *)jd->device;
    const uint16_t *px = (const uint16_t *)bitmap;   // native-endian RGB565
    for (int y = r->top; y <= r->bottom; y++) {
        uint16_t *row = c->strip + (size_t)(y - c->strip_top) * c->w + r->left;
        for (int x = r->left; x <= r->right; x++) {
            uint16_t v = *px++;
            *row++ = (uint16_t)((v << 8) | (v >> 8));  // big-endian for the panel
        }
    }
    if (r->right == c->w - 1) {              // last MCU of this strip row
        int rows = (r->bottom - c->strip_top) + 1;
        st7796_stream_strip((const uint8_t *)c->strip, (size_t)rows * c->w * 2);
        c->buf_idx ^= 1;
        c->strip = mjs_buf[c->buf_idx];
        c->strip_top += rows;
    }
    return 1;
}

int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        int x0, int y0, int w, int h) {
    static uint8_t work[10240];
    mjs_ctx_t ctx = { src, src_size, 0, w, h, 0, 0, mjs_buf[0], 0 };
    JDEC jd;
    if (jd_prepare(&jd, mjs_in_cb, work, sizeof work, &ctx) != JDR_OK) return -1;
    if (jd.width != w || jd.height != h) return -3;   // clip must match header dims
    ctx.strip_h = jd.msy * 8;                          // MCU row height (8 or 16)
    if (ctx.strip_h > MJS_MAX_STRIP_H) return -5;      // buffers sized for msy <= 2
    st7796_stream_begin(x0, y0, w, h);
    int rc = (jd_decomp(&jd, mjs_out_cb, 0) == JDR_OK) ? 0 : -2;
    st7796_stream_end();   // always close the CS session, even on decode error
    return rc;
}
```

(Notes for the engineer: TJpgDec clips edge JRECTs to the image size, so the last
strip of a 270-row image is 14 rows under 16-row MCUs — `rows` handles that. The
strip submitted to DMA stays untouched until `st7796_stream_strip` for the NEXT
strip returns, which is exactly when DMA on the previous one has finished.)

- [ ] **Step 2: Declare it in `src/video/decoder.h`**

Add before the final `#endif`:

```c
// MJPEG only: decode one frame straight to the panel via the DMA strip pipeline,
// into the window at (x0,y0,w,h). Caller paints letterbox bars beforehand
// (st7796_paint_bars). Returns 0 on success, negative on error.
int decode_mjpeg_stream(const uint8_t *src, uint32_t src_size,
                        int x0, int y0, int w, int h);
```

- [ ] **Step 3: Build (compile check)**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK`.

- [ ] **Step 4: Commit**

```powershell
git add src/video/decode_mjpeg.c src/video/decoder.h
git commit -m @'
feat: streaming MJPEG decode through the DMA strip pipeline

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 3: Player streaming integration — USER GATE 1

**Files:**
- Modify: `src/player/player.c`

- [ ] **Step 1: Rework `player_run`**

Replace the entire `player_run` function in `src/player/player.c` with:

```c
void player_run(player_t *p, uint16_t *fb) {
    const fwmv_header_t *h = p->hdr;
    decode_frame_fn dec = decoder_for_codec(h->codec);
    if (!dec) { DIAG("no decoder for codec %u\n", h->codec); return; }

    const bool streamed = (h->codec == FWMV_CODEC_MJPEG);
    const int x0 = (ST7796_W - h->width) / 2, y0 = (ST7796_H - h->height) / 2;
    const uint64_t frame_us = 1000000ull * h->fps_den / h->fps_num;
    bool backlight_on = false;

    st7796_paint_bars(h->width, h->height, 0x0000);

    while (true) {                                      // loop the clip forever
        absolute_time_t next = get_absolute_time();
        uint32_t shown = 0, frame_us_acc = 0;
        absolute_time_t sec_mark = get_absolute_time();

        for (uint32_t i = 0; i < h->frame_count; i++) {
            const uint8_t *fdata; uint32_t fsize;
            fwmv_get_frame(p->blob, h, p->index, i, &fdata, &fsize);

            absolute_time_t t0 = get_absolute_time();
            int rc;
            if (streamed) {
                // Decode straight to the panel; transfer overlaps decode.
                rc = decode_mjpeg_stream(fdata, fsize, x0, y0, h->width, h->height);
            } else {
                rc = dec(fdata, fsize, fb, h->width, h->height);
                if (rc == 0) st7796_blit_centered(fb, h->width, h->height, 0x0000, true);
            }
            absolute_time_t t1 = get_absolute_time();
            if (rc != 0) { DIAG("decode err %d @frame %u\n", rc, (unsigned)i); continue; }

            if (!backlight_on) {
                sleep_ms(100);
                board_backlight_set(255);
                backlight_on = true;
                DIAG("playback started: %u frames @ %u/%u fps (%s)\n",
                     (unsigned)h->frame_count, h->fps_num, h->fps_den,
                     streamed ? "streamed" : "buffered");
            }

            shown++;
            frame_us_acc += (uint32_t)absolute_time_diff_us(t0, t1);
            if (absolute_time_diff_us(sec_mark, get_absolute_time()) >= 1000000) {
                DIAG("fps=%u avg_frame=%u us\n",
                     (unsigned)shown, (unsigned)(frame_us_acc / shown));
                shown = 0; frame_us_acc = 0;
                sec_mark = get_absolute_time();
            }

            next = delayed_by_us(next, frame_us);       // pace to source fps
            sleep_until(next);
        }
    }
}
```

(`fb` stays in the signature and in main — the RAW565/buffered fallback and the
red-screen path still use it. The 307 KB saving lands when/if RAW565 streams too.)

- [ ] **Step 2: Build, flash, capture**

```powershell
powershell -File tools/build.ps1
powershell -File tools/flash.ps1
powershell -File tools/rtt.ps1 -Seconds 12
```
Expected RTT: `playback started: 60 frames @ 15/1 fps (streamed)`, then
`fps=13-15 avg_frame=64000-70000 us` — avg_frame ≈ Stage 1's decode-only time,
proving the 24.6 ms blit vanished into the overlap. If avg_frame ≈ 90000, the
overlap is NOT happening (suspect: stream_strip blocking on a full previous DMA —
report DONE_WITH_CONCERNS with the numbers).

- [ ] **Step 3: USER GATE 1**

Ask the user: *"Clip playing — does it look IDENTICAL in quality to before (no
horizontal seams, no scrambled bands, colors right), just smoother?"*
- YES → commit and continue.
- Scrambled/seamed → STOP; superpowers:systematic-debugging; prime suspects:
  strip_top bookkeeping, buffer handed to decode while DMA in flight.

- [ ] **Step 4: Commit**

```powershell
git add src/player/player.c
git commit -m @'
feat: player streams MJPEG frames via the strip pipeline (Gate 1)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 4: Pre-overclock prep — doubled NOP guards + fixed SPI baud (verify at 200 MHz)

**Files:**
- Modify: `src/display/st7796.c`

- [ ] **Step 1: Double every NOP guard**

In `cmd()`, `push_begin()`, `push_end()`: the 5-NOP runs become 10 NOPs; every
2-NOP run becomes 4 NOPs. Update the comment above `cmd()` to add: `Guard counts
are doubled relative to the reference to keep absolute margins when the core is
overclocked (NOPs scale with core clock).`

- [ ] **Step 2: Pin the SPI request to 100 MHz**

In `st7796_init()`, replace:
```c
    spi_init(LCD_SPI, clock_get_hz(clk_sys) / 2);
```
with:
```c
    // Request 100 MHz — the panel's proven rate. The SSP divider yields the
    // closest achievable rate NOT exceeding the request (100 MHz at a 200 MHz
    // clk_peri; 66 MHz at 264 MHz). Never let SPI scale past the proven rate.
    spi_init(LCD_SPI, 100 * 1000 * 1000);
```
Also update the file-top comment line `//   - SPI1 on SCLK=GPIO10 / MOSI=GPIO11, clocked at clk_sys/2 (~100 MHz)` to `//   - SPI1 on SCLK=GPIO10 / MOSI=GPIO11, ≤100 MHz (divider-limited from clk_peri)`.

- [ ] **Step 3: Build, flash, verify UNCHANGED behavior at 200 MHz**

```powershell
powershell -File tools/build.ps1
powershell -File tools/flash.ps1
powershell -File tools/rtt.ps1 -Seconds 10
```
Expected: identical RTT stats to Task 3 (fps and avg_frame within noise. At
200 MHz the requested 100 MHz still yields exactly 100 MHz, and extra NOPs cost
nanoseconds). If stats differ materially, STOP and report.

- [ ] **Step 4: Commit**

```powershell
git add src/display/st7796.c
git commit -m @'
feat: pre-overclock prep — doubled CS/DC guards, SPI pinned to <=100 MHz

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```

---

### Task 5: Overclock ladder — USER GATE 2

**Files:**
- Modify: `src/platform/board.h`, `src/platform/board.c`, `src/main.c`

- [ ] **Step 1: Clock constant in `src/platform/board.h`**

Add after the `PIN_LORA_CS` define:

```c
// --- Clocks ---
// Overclock ladder: 264000 (target, vreg 1.15V) -> 240000 -> 200000 (safe).
// SPI is pinned to <=100 MHz independently (st7796.c), so the panel never sees
// a faster clock than proven; the overclock only buys decode speed.
#define BOARD_SYS_CLOCK_KHZ 264000
```

- [ ] **Step 2: Voltage + clock in `src/platform/board.c`**

Add `#include "hardware/vreg.h"` with the other includes. Replace:
```c
    set_sys_clock_khz(200000, true);
```
with:
```c
    // Raise the core voltage before overclocking (safe at stock speed too).
    vreg_set_voltage(VREG_VOLTAGE_1_15);
    sleep_ms(10);
    set_sys_clock_khz(BOARD_SYS_CLOCK_KHZ, true);
```

- [ ] **Step 3: Boot DIAG of actual clocks in `src/main.c`**

Add `#include "hardware/clocks.h"` to main.c's includes, and right after the
existing boot DIAG add:
```c
    DIAG("clk_sys=%u kHz\n", (unsigned)(clock_get_hz(clk_sys) / 1000));
```

- [ ] **Step 4: Build, flash, capture — watch for instability**

```powershell
powershell -File tools/build.ps1
powershell -File tools/flash.ps1
powershell -File tools/rtt.ps1 -Seconds 15
```
Expected at 264 MHz: `clk_sys=264000 kHz`, `fps=15 avg_frame=~50000 us`, ZERO
`decode err` lines across the capture (decode errors = XIP/QMI instability).

**Fallback ladder:** if the board hangs, RTT shows decode errors, or the image is
corrupted: change `BOARD_SYS_CLOCK_KHZ` to `240000`, rebuild, reflash, recheck.
If 240 also misbehaves: back to `200000` (and the vreg bump is harmless to keep).
Report which rung succeeded and its numbers.

- [ ] **Step 5: USER GATE 2**

Ask the user: *"Watch the clip for a few loops — smooth 15 fps motion, no
glitches, no freezes?"* Confirm RTT shows steady `fps=15`.
- YES → commit.
- NO → step down the ladder (Step 4) and re-gate.

- [ ] **Step 6: Commit**

```powershell
git add src/platform/board.h src/platform/board.c src/main.c
git commit -m @'
feat: overclock to 264 MHz (vreg 1.15V) for decode headroom (Gate 2)

Co-Authored-By: Claude Fable 5 <noreply@anthropic.com>
'@
```
(Adjust the message's MHz if the ladder settled lower.)

---

### Task 6: Wrap-up

**Files:**
- Modify: `docs/superpowers/findings/2026-06-11-stage1-playback.md` — no; create
  `docs/superpowers/findings/2026-06-11-stage2-pipeline.md`
- Modify: `docs/superpowers/specs/2026-06-11-stage2-strip-pipeline-design.md` (one line)
- Modify (outside repo): memory files

- [ ] **Step 1: Findings note**

Write `docs/superpowers/findings/2026-06-11-stage2-pipeline.md`: measured fps and
avg_frame at Gate 1 (200 MHz, streamed) and Gate 2 (final clock), the clock rung
that stuck, SPI actual baud at that rung, and remaining headroom analysis (what
fps the decode now supports vs the clip's 15). Commit.

- [ ] **Step 2: Spec amendment**

In the spec, change the line `SRAM effect: −307,200 B framebuffer, +30,720 B
strips (net −276 KB).` to `SRAM effect: +30,720 B strips; the 307 KB framebuffer
is retained for the RAW565/fallback and red-screen paths (its removal lands
when/if RAW565 streams).` Commit with the findings.

- [ ] **Step 3: Update memory**

Update `freewili-movieplayer-status.md` (+ MEMORY.md index line): Stage 2 complete
(date), final clock + fps numbers, streaming architecture in place, PSRAM still
deferred, next candidates (audio Stage 3, longer clips, RAW565 streaming).

- [ ] **Step 4: Final verification + handoff**

`python -m pytest tests/ -q` (5 passed), `git status --short` clean, then invoke
superpowers:finishing-a-development-branch.
