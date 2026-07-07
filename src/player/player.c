// src/player/player.c — FWMV v2 record player. Core 0: pulls bytes from the
// SPSC stream ring (core 1 fills it from USB or flash), decodes MJPEG frames
// through the DMA strip pipeline, feeds ADPCM to the audio engine. Audio is
// the A/V master clock (Stage 3); the ring + 1 s in-stream audio lead absorb
// source jitter.
#include "player/player.h"
#include "stream/stream_ring.h"
#include "stream/source.h"
#include "video/fwmv.h"
#include "video/decoder.h"
#include "display/st7796.h"
#include "display/hstx_dvi.h"
#include "player/out_mode.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "input/ir_nec.h"
#include "input/ir_roku.h"
#include "player/osd.h"
#include "player/home.h"
#include "player/seek_tier.h"
#include "audio/audio.h"
#include "audio/audio_hdmi.h"
#include "audio/codec_nau88c10.h"
#include "audio/mic.h"
#include "audio/karaoke_mix.h"
#include "player/hdmi_mode.h"
#include "player/config_store.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include "hardware/sync.h"
#include <string.h>
#include <stdio.h>

typedef enum { PLAY_END, PLAY_ABORT, PLAY_ERR, PLAY_NEXT, PLAY_PREV,
               PLAY_HOME } play_result_t;

static uint8_t frame_buf[FWMV_MAX_RECORD];
static uint32_t acked_gen;
static bool backlight_on;

// Output routing (STAR cycles BOTH -> LCD -> DVI). apply_out_mode() is the single
// source of truth for which sinks are live and the backlight state.
static out_mode_t out_mode = OUT_BOTH;

out_mode_t player_out_mode(void) { return out_mode; }

// Pending HDMI/normal mode switch: STAR landed on the reboot slot. OK before
// the deadline commits config_save_and_reboot; STAR continues the cycle; any
// other key (or the deadline) cancels. Live sinks never change while pending.
static bool hdmi_pend;
static absolute_time_t hdmi_pend_deadline;

static void apply_out_mode(void);

static bool hdmi_pend_live(void) {
    if (hdmi_pend && time_reached(hdmi_pend_deadline)) {
        hdmi_pend = false;
        apply_out_mode();   // restore the sinks the prompt overrode (backlight)
    }
    return hdmi_pend;
}

static bool karaoke_enabled;        // home toggle; gates the mic at file play
static codec_out_t audio_out = CODEC_OUT_SPEAKER;   // audio dest; SLEEP (IR) toggles spk/HP

bool player_karaoke_enabled(void) { return karaoke_enabled; }
void player_set_karaoke(bool on) {
    karaoke_enabled = on;
    // Enabling karaoke routes audio to the headphone jack: the mic and speaker are
    // co-located on the board, so monitoring through the speaker howls. SLEEP (IR)
    // still toggles spk/HP normally afterward — this only sets the jack on enable.
    if (on && !hdmi_audio_mode()) {
        audio_out = CODEC_OUT_HEADPHONE; codec_nau88c10_set_output(audio_out);
    }
}

// A/V master clock. Normal mode: the codec engine's samples_played counter. HDMI
// mode: the refresh IRQ's delivered-sample count, divided by 3 to convert 48 kHz
// HDMI frames back to the 16 kHz stream cadence the sync target math expects.
// HDMI pacing base: hstx_dvi_hdmi_samples_played() is boot-cumulative, but the
// pacing targets are SEGMENT-relative (the codec engine's counter resets per
// audio_stream_start). Captured at file start and after every seek; without it
// master >> target from the first frame and video pacing never engages at all.
static uint64_t hdmi_seg_base;

static uint64_t master_samples_played(void) {
    return hdmi_audio_mode()
        ? (hstx_dvi_hdmi_samples_played() - hdmi_seg_base) / 3u
        : audio_samples_played();
}

static void apply_out_mode(void) {
    if (hdmi_audio_mode()) return;   // no LCD, no DVI pin cycling — HDMI islands always on
    hstx_dvi_enable(out_mode_dvi_active(out_mode));   // DVI pins on/off (CLK stays)
    bool lcd = out_mode_lcd_active(out_mode);
    board_backlight_set(lcd ? 255 : 0);
    backlight_on = lcd;
}

// Decode one frame into the shared video framebuffer (HSTX scans it out to DVI
// autonomously) and, when the LCD is a live sink, blit it to the panel. The
// framebuffer is the strided HSTX video region; geometry is set per file via
// hstx_dvi_set_geometry(). Returns the decoder status (0 = ok).
static int decode_and_show(const fwmv_header_t *hdr, uint32_t size) {
    // Decode writes the DVI framebuffer always (center-cropped to the DVI region,
    // which may be shorter than the frame); the decoder also streams the FULL
    // frame to the LCD (overlapped) when the LCD is a live sink. HSTX scans the FB
    // out to DVI. The DVI region size comes from the per-file hstx_dvi geometry.
    // HDMI mode: there is no LCD — decode writes ONLY the HSTX video region
    // (lcd=0 skips the st7796 strip blit). Normal mode honours the output mode.
    bool lcd_blit = !hdmi_audio_mode() && out_mode_lcd_active(out_mode);
    int rc = decode_mjpeg_stream(frame_buf, size, hstx_dvi_video_base(),
                                 hstx_dvi_video_stride(), hstx_dvi_video_w(),
                                 hstx_dvi_video_h(), hdr->width, hdr->height,
                                 lcd_blit);
    // The decoder just overwrote the video rows; repaint the OSD on top when it
    // is overlaid there (no-margin case). No-op in the common margin case.
    osd_dvi_frame_done();
    return rc;
}

// Buffering watermark fallback. The producer supplies a per-file start_target
// (gapless prebuffer); buf_start_target is the safe default when it is 0 (e.g.
// the flash source). The per-file resume target is a play_file local.
static uint32_t buf_start_target = 256u * 1024;        // before first frame
#define BUF_LOW_WATER (64u * 1024)

// ---- IR remote control state (Stage 5) ----
typedef enum { CTL_NONE, CTL_NEXT, CTL_PREV, CTL_SEEK_FWD, CTL_SEEK_BACK,
               CTL_ABORT, CTL_HOME } ctl_t;

#define VOL_SHIFT_MAX 6          // 6 dB per step: 0 dB .. -36 dB, then mute
#define GAIN_MUTE     15         // s16 >> 15 = silence
static int vol_shift;            // 0 = full scale
static bool user_mute;
static absolute_time_t vol_step_gate;   // held-button repeat throttle

// ---- seek state (per file; reset at file start) ----
static uint32_t skip_until;        // discard decoded video below this frame
static uint64_t seg_base_samples;  // media samples at engine segment sample 0
static seek_tier_t seek_tier;      // escalating ±seek step (10/30/60/300s)

// Forward decls: pause handling (early in the file) drives seek + frame render,
// which are defined later.
static bool do_seek(const fwmv_header_t *hdr, bool has_audio, int dir_s,
                    uint32_t *vframe);
static bool read_exact(void *dst, uint32_t n);
static bool skip_bytes(uint32_t n);

// force_mute covers the pause drain window; user_mute survives across it.
static void apply_gain(bool force_mute) {
    audio_set_gain_shift(user_mute || force_mute ? GAIN_MUTE : vol_shift);
}

static void osd_show_vol(void) {
    if (user_mute) { osd_show("MUTE", 2000); return; }
    char msg[12] = "VOL ";
    int bars = VOL_SHIFT_MAX + 1 - vol_shift;        // 1..7
    for (int i = 0; i < VOL_SHIFT_MAX + 1; i++)
        msg[4 + i] = i < bars ? '#' : '-';
    msg[4 + VOL_SHIFT_MAX + 1] = 0;
    osd_show(msg, 2000);
}

// Mic level/volume bar: "MIC ####----" (filled = gain level out of the max).
static void osd_show_mic(void) {
    char msg[20] = "MIC ";
    int bars = mic_gain();                       // 0..KMIX_GAIN_MAX
    for (int i = 0; i < KMIX_GAIN_MAX; i++)
        msg[4 + i] = i < bars ? '#' : '-';
    msg[4 + KMIX_GAIN_MAX] = 0;
    osd_show(msg, 2000);
}

// Handle volume, mute, output cycling, and audio destination (SLEEP) — commands
// that are legal in every context (playing, paused, buffering) and are shared
// with the home screen. Returns true if the event was consumed.
bool player_global_cmd(ir_cmd_t c, bool is_repeat) {
    // Pending mode switch: OK commits (never returns). Any key other than
    // OK/STAR cancels the pending state and then acts normally below.
    if (hdmi_pend_live() && !is_repeat) {
        if (c == IR_CMD_PLAYPAUSE) {
            hdmi_pend = false;
            config_save_and_reboot(hdmi_audio_mode() ? 0u : 1u);
        }
        if (c != IR_CMD_OUTPUT) {
            hdmi_pend = false;
            osd_clear();                              // drop the lingering "PRESS OK" banner
            apply_out_mode();                         // restore the backlight the prompt forced
        }
    }
    if (is_repeat && (c == IR_CMD_VOL_UP || c == IR_CMD_VOL_DOWN) &&
        !time_reached(vol_step_gate))
        return true;                                  // throttled: swallow
    switch (c) {
    case IR_CMD_VOL_UP:
        if (vol_shift > 0) vol_shift--;
        vol_step_gate = make_timeout_time_ms(150);
        apply_gain(false); osd_show_vol(); return true;
    case IR_CMD_VOL_DOWN:
        if (vol_shift < VOL_SHIFT_MAX) vol_shift++;
        vol_step_gate = make_timeout_time_ms(150);
        apply_gain(false); osd_show_vol(); return true;
    case IR_CMD_MUTE:
        if (is_repeat) return true;
        user_mute = !user_mute;
        apply_gain(false); osd_show_vol(); return true;
    case IR_CMD_OUTPUT: {
        if (is_repeat) return true;                   // no auto-cycle on hold
        if (hdmi_pend_live()) {                       // STAR again: keep cycling
            hdmi_pend = false;
            if (hdmi_audio_mode()) { osd_clear(); return true; }   // stay HDMI
            out_mode = OUT_BOTH;                      // past the HDMI slot
            apply_out_mode();
            osd_show("OUTPUT: BOTH", 2000);
            return true;
        }
        if (hdmi_audio_mode()) {                      // offer the way back
            hdmi_pend = true;
            hdmi_pend_deadline = make_timeout_time_ms(10000);
            osd_show("NORMAL OUTPUT - PRESS OK", 10000);
            return true;
        }
        out_mode_t nxt = out_mode_next(out_mode);
        if (nxt == OUT_HDMI) {                        // reboot slot: confirm first
            hdmi_pend = true;
            hdmi_pend_deadline = make_timeout_time_ms(10000);
            osd_show("HDMI AUDIO - PRESS OK", 10000);
            board_backlight_set(255);   // the prompt must be visible even in DVI-only mode
            return true;
        }
        out_mode = nxt;
        apply_out_mode();
        osd_show(out_mode == OUT_BOTH ? "OUTPUT: BOTH"
               : out_mode == OUT_LCD  ? "OUTPUT: LCD"
                                      : "OUTPUT: DVI", 2000);
        return true;
    }
    case IR_CMD_SLEEP:
        if (is_repeat) return true;
        if (hdmi_audio_mode()) return true;   // no codec in HDMI mode; audio is on HDMI
        audio_out = audio_out == CODEC_OUT_SPEAKER ? CODEC_OUT_HEADPHONE
                                                   : CODEC_OUT_SPEAKER;
        codec_nau88c10_set_output(audio_out);
        osd_show(audio_out == CODEC_OUT_SPEAKER ? "AUDIO: SPEAKER"
                                                : "AUDIO: HEADPHONE", 2000);
        return true;
    default:
        return false;
    }
}

// HDMI mode: segment reset. Disarm playout (the topup parks; islands go silent),
// wait out any in-flight refresh IRQ, DROP the staged bytes (with the 64 KB PSRAM
// ring, "play it out" could be seconds of stale audio — flushing gives instant
// skip/seek response), let the few queued 48k frames (<=43 ms) play out, then
// reset the decode chain. Leaves playout DISARMED: the record loop buffers the
// new segment's ~1 s audio lead, and the first blitted frame re-arms it (see
// hdmi_arm_if_needed) so audio t=0 plays exactly as frame 0 appears. Callers run
// between records on core 0, so nothing stages concurrently.
static void hdmi_audio_flush_reset(void) {
    audio_hdmi_disarm();
    sleep_ms(20);                       // > one 60 Hz frame: in-flight IRQ done
    audio_hdmi_flush_staged();
    absolute_time_t deadline = make_timeout_time_ms(500);
    while (!audio_hdmi_drained() && !time_reached(deadline))
        tight_loop_contents();          // 48k ring self-drains via the pops
    audio_hdmi_reset();
}

// Arm HDMI playout at the segment's first DISPLAYED frame, and base the A/V
// master clock there (the counter is frozen while unarmed — every pop is an
// uncounted underrun hold — so the base is race-free).
static void hdmi_arm_if_needed(void) {
    if (!audio_hdmi_armed()) {
        hdmi_seg_base = hstx_dvi_hdmi_samples_played();
        audio_hdmi_arm();
    }
}

// Drain-then-pause (the Stage 4 clock-safe sequence) with instant mute over
// the drain. Returns -1 session died, 1 we paused the engine, 0 engine was
// not running (video-only / lead / already paused by buffering).
static int pause_engine(bool has_audio) {
    if (!(has_audio && audio_stream_running())) return 0;
    apply_gain(true);                  // silence within one refill (<=128 ms)
    absolute_time_t deadline = make_timeout_time_ms(2000);
    while (audio_samples_played() < audio_stream_samples_fed() &&
           !time_reached(deadline)) {
        if (g_source.req_gen != acked_gen) return -1;
        tight_loop_contents();
    }
    audio_stream_pause();
    return 1;
}

// Format a frame number as M:SS using the file's frame rate.
static void fmt_mmss(char *buf, size_t n, uint32_t frame,
                     const fwmv_header_t *hdr) {
    uint32_t s = hdr->fps_num
        ? (uint32_t)((uint64_t)frame * hdr->fps_den / hdr->fps_num) : 0;
    snprintf(buf, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

// Format a signed seek delta: "+M:SS" / "-M:SS" for >=60 s, else "+Ns" / "-Ns".
// Committed accumulator totals (e.g. +700) are not round minutes, so M:SS.
static void fmt_seek_delta(char *buf, size_t n, int s) {
    int a = s < 0 ? -s : s;
    if (a >= 60)
        snprintf(buf, n, "%c%d:%02d", s < 0 ? '-' : '+', a / 60, a % 60);
    else
        snprintf(buf, n, "%+ds", s);
}

// "<label>  M:SS / M:SS" + a position progress bar.
static void osd_progress(const char *label, uint32_t vframe,
                         const fwmv_header_t *hdr, uint32_t ttl_ms) {
    char cur[8], tot[8], line[96];
    fmt_mmss(cur, sizeof cur, vframe, hdr);
    fmt_mmss(tot, sizeof tot, hdr->frame_count, hdr);
    snprintf(line, sizeof line, "%s  %s / %s", label, cur, tot);
    osd_show_progress(vframe, hdr->frame_count, line, ttl_ms);
}

// Live OSD while accumulating seek taps: show the pending jump (+M:SS) and the
// projected landing on the position bar. Nothing has actually sought yet.
static void osd_seek_pending(int pending_s, uint32_t vframe,
                             const fwmv_header_t *hdr) {
    char lbl[16];
    fmt_seek_delta(lbl, sizeof lbl, pending_s);
    int64_t tgt = (int64_t)vframe
                + (int64_t)pending_s * hdr->fps_num / hdr->fps_den;
    if (tgt < 0) tgt = 0;
    if (tgt > (int64_t)hdr->frame_count) tgt = hdr->frame_count;
    osd_progress(lbl, (uint32_t)tgt, hdr, 1500);
}

// Pause overlay: "PAUSED <name>  M:SS / M:SS" + bar (name from the producer).
static void osd_paused(uint32_t vframe, const fwmv_header_t *hdr) {
    char name[64];
    snprintf(name, sizeof name, "%s", (const char *)g_source.cur_name);
    size_t n = strlen(name);
    if (n > 5 && strcmp(name + n - 5, ".fwmv") == 0) name[n - 5] = 0;
    char label[80];
    if (name[0]) snprintf(label, sizeof label, "PAUSED  %s", name);
    else         snprintf(label, sizeof label, "PAUSED");
    osd_progress(label, vframe, hdr, 0);
}

// Read records, discarding audio, until the next video frame is decoded and
// shown — displays the destination of a seek done while paused. The audio
// engine is frozen, so we never feed it here (feeding the lead would deadlock
// the small engine ring). Returns false on session abort.
static bool render_one_frame(const fwmv_header_t *hdr, uint32_t *vframe) {
    for (;;) {
        fwmv_record_hdr_t rh;
        if (!read_exact(&rh, sizeof rh)) return false;
        uint32_t pad = (FWMV_REC_ALIGN - rh.size % FWMV_REC_ALIGN) % FWMV_REC_ALIGN;
        if (rh.type == FWMV_REC_END) return true;            // sought to the end
        if (rh.type == FWMV_REC_AUDIO) {
            if (!skip_bytes(rh.size + pad)) return false;     // frozen: don't feed
            continue;
        }
        if (rh.type != FWMV_REC_VIDEO || rh.size > FWMV_MAX_RECORD) return false;
        if (!read_exact(frame_buf, rh.size) || !skip_bytes(pad)) return false;
        if (*vframe < skip_until) { (*vframe)++; continue; }  // pre-target: discard
        decode_and_show(hdr, rh.size);
        if (!backlight_on && out_mode_lcd_active(out_mode)) {
            board_backlight_set(255); backlight_on = true;
        }
        (*vframe)++;
        return true;
    }
}

// User pause (and screen-off when `dark`). Parks between records until
// unpaused. Seek while paused scrubs to the new position and stays paused.
// Returns -1 when the session died (caller aborts), 1 to go home (HOME/BACK
// pressed), 0 on a normal resume.
static int do_pause(bool has_audio, bool dark, const fwmv_header_t *hdr,
                    uint32_t *vframe) {
    bool go_home = false;
    int paused = pause_engine(has_audio);
    if (paused < 0) return -1;
    if (dark) {
        board_backlight_set(0);
        backlight_on = false;
    } else {
        osd_paused(*vframe, hdr);
    }
    bool stay = true;
    while (stay) {
        if (g_source.req_gen != acked_gen) return -1;   // yank: normal abort
        ir_nec_event_t ev;
        if (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (ev.repeat) {
                if (!dark) player_global_cmd(c, true);
            } else if (dark) {
                stay = false;          // any key wakes; the key is consumed
            } else if (hdmi_pend_live() && player_global_cmd(c, false)) {
                // pending mode switch consumed the key (OK reboots; STAR cycles)
            } else if (c == IR_CMD_HOME || c == IR_CMD_BACK) {
                go_home = true;        // end the pause and return to the home screen
                stay = false;
            } else if (c == IR_CMD_PLAYPAUSE || c == IR_CMD_POWER) {
                if (c == IR_CMD_POWER) {     // pause -> screen off, stay parked
                    board_backlight_set(0);
                    backlight_on = false;
                    dark = true;
                    osd_clear();
                    continue;
                }
                stay = false;
            } else if (c == IR_CMD_SEEK_FWD || c == IR_CMD_SEEK_BACK) {
                // Scrub while paused: taps accumulate a pending offset (shown
                // live); one do_seek commits on idle (below), then we render the
                // landing frame. Coalescing avoids a USB rebuffer per tap.
                if (g_seek_index.count == 0) { osd_show("NO INDEX", 2000); continue; }
                int pend = seek_tier_tap(&seek_tier, c == IR_CMD_SEEK_FWD,
                                         to_us_since_boot(get_absolute_time()));
                osd_seek_pending(pend, *vframe, hdr);
            } else {
                player_global_cmd(c, false);
            }
        }
        // Commit the accumulated scrub once tapping stops. skip_until is forced
        // to the landing frame so there is no skip window (no audio fed while
        // frozen); do_seek seeds the decoder + segment clock for an in-sync
        // resume. Deferred while dark — it commits in the playback loop on wake.
        int commit_s;
        if (!dark && seek_tier_commit_due(&seek_tier,
                                          to_us_since_boot(get_absolute_time()),
                                          &commit_s)) {
            if (commit_s != 0) {
                if (!do_seek(hdr, has_audio, commit_s, vframe)) return -1;
                skip_until = *vframe;
                if (!render_one_frame(hdr, vframe)) return -1;
            }
            osd_paused(*vframe, hdr);
        }
        tight_loop_contents();
    }
    apply_out_mode();   // reassert backlight per output mode (covers dark-pause + DVI-only)
    osd_clear();
    apply_gain(false);                 // refill picks the user gain back up
    if (paused == 1) audio_stream_resume();   // no-op if a scrub re-armed audio
    return go_home ? 1 : 0;
}

// Between-records control dispatch. Pause/power are handled internally;
// navigation is returned to the record loop which owns the stream machinery.
static ctl_t poll_controls(bool has_audio, absolute_time_t *pace_next,
                           const fwmv_header_t *hdr, uint32_t *vframe) {
    osd_tick();
    ir_nec_event_t ev;
    while (ir_poll(&ev)) {
        ir_cmd_t c = ir_roku_map(ev.code);
        DIAG("ir: code=%08x%s cmd=%d\n", (unsigned)ev.code,
             ev.repeat ? " (rpt)" : "", (int)c);
        if (player_global_cmd(c, ev.repeat)) continue;
        if (ev.repeat) continue;       // only volume auto-repeats
        switch (c) {
        case IR_CMD_PLAYPAUSE:
        case IR_CMD_POWER: {
            int pr = do_pause(has_audio, c == IR_CMD_POWER, hdr, vframe);
            if (pr < 0) return CTL_ABORT;
            if (pr == 1) return CTL_HOME;
            *pace_next = get_absolute_time();   // re-base no-audio pacing
            break;
        }
        case IR_CMD_HOME:
        case IR_CMD_BACK:      return CTL_HOME;
        case IR_CMD_NEXT:      return CTL_NEXT;
        case IR_CMD_PREV:      return CTL_PREV;
        case IR_CMD_SEEK_FWD:  return CTL_SEEK_FWD;
        case IR_CMD_SEEK_BACK: return CTL_SEEK_BACK;
        case IR_CMD_UP:
            if (karaoke_enabled) { mic_set_gain(mic_gain() + 1); osd_show_mic(); }
            break;
        case IR_CMD_DOWN:
            if (karaoke_enabled) { mic_set_gain(mic_gain() - 1); osd_show_mic(); }
            break;
        default: break;
        }
    }
    return CTL_NONE;
}

// ±10 s seek. Picks the index entry whose audio coverage starts at/before the
// target second T (the packer's 1 s interleave lead means entry k's audio
// begins at ~k+1 s — the spec's "T-1 rule"), asks the producer to reposition,
// re-arms the audio segment with the entry's ADPCM snapshot, and sets the
// video skip window so display resumes exactly at frame(T) in A/V sync.
// Returns false when the session died while waiting for the ack.
static bool do_seek(const fwmv_header_t *hdr, bool has_audio, int dir_s,
                    uint32_t *vframe) {
    if (*vframe < skip_until) return true;        // seek in flight: drop press
    uint32_t cur_s = (uint32_t)((uint64_t)*vframe * hdr->fps_den / hdr->fps_num);
    int32_t T = (int32_t)cur_s + dir_s;
    uint32_t dur_s = (uint32_t)((uint64_t)hdr->frame_count * hdr->fps_den
                                / hdr->fps_num);
    if (T > (int32_t)dur_s) T = (int32_t)dur_s;
    if (T < 0) T = 0;
    if (T > 0 && g_seek_index.count == 0) {       // old file: no index table
        osd_show("NO INDEX", 2000);
        return true;
    }

    uint32_t offset;
    const fwmv_index_entry_t *e = NULL;
    if (T == 0) {
        offset = hdr->data_offset;                // restart: plain file start
    } else {
        // Last entry whose coverage starts at/before T: by audio sample
        // position when the file has audio (the T-1 lead rule falls out of
        // audio_bytes_before), by video frame time otherwise.
        e = &g_seek_index.e[0];
        for (uint32_t j = 1; j < g_seek_index.count; j++) {
            const fwmv_index_entry_t *c = &g_seek_index.e[j];
            bool at_or_before_t = has_audio
                ? (uint64_t)c->audio_bytes_before * 2 <=
                      (uint64_t)T * hdr->audio_rate
                : (uint64_t)c->frame_no * hdr->fps_den <=
                      (uint64_t)T * hdr->fps_num;
            if (!at_or_before_t) break;
            e = c;
        }
        offset = e->file_offset;
    }

    audio_stop();                                  // abandoning the segment
    g_source.seek_offset = offset;
    __dmb();
    g_source.seek_req++;
    uint32_t want = g_source.seek_req;
    while (g_source.seek_ack != want) {
        if (g_source.req_gen != acked_gen) return false;   // yank mid-seek
        tight_loop_contents();
    }

    uint32_t f_t = (uint32_t)(((uint64_t)T * hdr->fps_num + hdr->fps_den - 1)
                              / hdr->fps_den);
    if (T == 0) {
        *vframe = 0;
        skip_until = 0;
        seg_base_samples = 0;
        if (has_audio) {
            if (hdmi_audio_mode()) hdmi_audio_flush_reset();   // re-arms at 1st blit
            else audio_stream_start();
        }
    } else {
        *vframe = e->frame_no;
        skip_until = f_t;
        seg_base_samples = (uint64_t)e->audio_bytes_before * 2;
        if (has_audio) {
            if (hdmi_audio_mode()) {
                // Drop stale pre-seek staged bytes, then continue decode from the
                // index entry's ADPCM snapshot — the HDMI-path twin of
                // audio_stream_start_seeded below. Playout re-arms at the first
                // frame blitted after the skip window.
                hdmi_audio_flush_reset();
                audio_hdmi_reset_seeded(e->adpcm_predictor, e->adpcm_step_index);
            } else {
                audio_stream_start_seeded(e->adpcm_predictor, e->adpcm_step_index);
            }
        }
    }
    char lbl[16];
    fmt_seek_delta(lbl, sizeof lbl, dir_s);              // +6:40 / +1:40 / +10s
    osd_progress(lbl, *vframe, hdr, 2000);
    DIAG("player: seek %+ds -> T=%d frame=%u skip_until=%u\n",
         dir_s, (int)T, (unsigned)*vframe, (unsigned)skip_until);
    return true;
}

// Pull exactly n bytes; false if the producer aborted the session meanwhile.
static bool read_exact(void *dst, uint32_t n) {
    uint8_t *p = dst;
    while (n) {
        if (g_source.req_gen != acked_gen) return false;
        uint32_t got = sring_read(p, n);
        p += got;
        n -= got;
        if (!got) tight_loop_contents();
    }
    return true;
}

static bool skip_bytes(uint32_t n) {
    uint8_t scratch[64];
    while (n) {
        uint32_t take = n < sizeof scratch ? n : (uint32_t)sizeof scratch;
        if (!read_exact(scratch, take)) return false;
        n -= take;
    }
    return true;
}

static bool feed_audio(uint32_t size) {
    uint8_t abuf[512];
    while (size) {
        uint32_t take = size < sizeof abuf ? size : (uint32_t)sizeof abuf;
        if (!read_exact(abuf, take)) return false;
        if (hdmi_audio_mode()) {
            // HDMI mode: STAGE raw ADPCM bytes for the core-1 pump. No decode and no
            // busy-spin on core 0 — the core-1 refresh IRQ drains this JIT. The small
            // byte ring only fills under genuine core-1 overload; back off briefly and
            // honour the session-abort so we never wedge (Gate D).
            uint32_t off = 0;
            while (off < take) {
                off += audio_hdmi_stage(abuf + off, take - off);
                if (off < take) {
                    if (g_source.req_gen != acked_gen) return false;
                    tight_loop_contents();
                }
            }
            size -= take;
            continue;
        }
        uint32_t off = 0;
        while (off < take) {
            uint32_t acc = audio_stream_feed(abuf + off, take - off);
            off += acc;
            if (!acc) {
                // Full and not running (malformed over-long lead): start
                // draining rather than deadlock.
                if (!audio_stream_running()) audio_stream_go();
                tight_loop_contents();
            }
        }
        size -= take;
    }
    return true;
}

// Park until the ring holds `target` bytes (or the producer aborts the
// session). Shows "BUFFERING nn%" in the bottom letterbox bar while waiting.
// Returns false on session abort.
static bool buffer_up(uint32_t target, const fwmv_header_t *hdr, ctl_t *nav) {
    *nav = CTL_NONE;
    if (target > STREAM_RING_SIZE - 65536) target = STREAM_RING_SIZE - 65536;
    uint32_t shown_pct = 101;                  // force first draw
    absolute_time_t next_draw = get_absolute_time();
    while (sring_avail() < target) {
        if (g_source.req_gen != acked_gen) return false;
        // Producer finished delivering the current file: no more bytes are
        // coming until we consume what's here — waiting longer would deadlock
        // (the producer waits for our files_done). Play what we have.
        if (g_source.eof_pushed) return true;
        if (time_reached(next_draw)) {
            uint32_t pct = (uint32_t)((uint64_t)sring_avail() * 100 / target);
            if (pct != shown_pct) {
                char msg[24];
                snprintf(msg, sizeof msg, "BUFFERING %u%%", (unsigned)pct);
                int bar_h = (ST7796_H - hdr->height) / 2;   // bottom bar height
                if (bar_h > 0) {                 // hdr->height >= ST7796_H => no bar
                    int scale = bar_h >= 18 ? 2 : 1;
                    int y = ST7796_H - bar_h / 2 - 4 * scale;
                    st7796_draw_text(8, y, scale, 0xFFFF, 0x0000, msg);
                }
                shown_pct = pct;
            }
            next_draw = make_timeout_time_ms(250);
        }
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (player_global_cmd(c, ev.repeat) || ev.repeat) continue;
            if (c == IR_CMD_NEXT) { *nav = CTL_NEXT; return true; }
            if (c == IR_CMD_PREV) { *nav = CTL_PREV; return true; }
            // pause/power/seek ignored while buffering (short window)
        }
        tight_loop_contents();
    }
    return true;
}

static play_result_t play_file(void) {
    fwmv_header_t hdr;
    if (!read_exact(&hdr, sizeof hdr)) return PLAY_ABORT;
    if (fwmv_header_check(&hdr) != 0 ||
        hdr.width == 0 || hdr.width > ST7796_W ||
        hdr.height == 0 || hdr.height > ST7796_H) {
        DIAG("player: bad v2 header (magic/ver/codec/dims)\n");
        return PLAY_ERR;
    }
    const bool has_audio = (hdr.flags & FWMV_FLAG_AUDIO) &&
                           hdr.audio_codec == FWMV_AUDIO_IMA_ADPCM &&
                           hdr.audio_rate == AUDIO_SAMPLE_RATE &&  // engine is 16k-only
                           hdr.audio_samples > 0;
    const uint64_t frame_us = 1000000ull * hdr.fps_den / hdr.fps_num;

    DIAG("player: file %ux%u fps=%u/%u frames=%u audio=%u\n",
         hdr.width, hdr.height, hdr.fps_num, hdr.fps_den,
         (unsigned)hdr.frame_count, has_audio);

    st7796_paint_bars(hdr.width, hdr.height, 0x0000);
    osd_set_geometry(hdr.width, hdr.height);
    hstx_dvi_set_geometry(hdr.width, hdr.height);   // recenter movie in the DVI region

    // File-start prebuffer: fill the ring before the first frame so playback
    // starts with slack against the USB-vs-consume deficit (~61 vs ~118 KB/s).
    // The producer sizes start_target per file (gapless target); fall back to
    // the safe default when it is 0 (e.g. flash source). The mid-play resume
    // target tracks it but never drops below 1 MB.
    uint32_t start_target = g_source.start_target ? g_source.start_target
                                                  : buf_start_target;
    uint32_t resume_target = start_target;
    if (resume_target < 1u * 1024 * 1024) resume_target = 1u * 1024 * 1024;
    ctl_t nav = CTL_NONE;
    // HDMI mode has no LCD and no codec engine: the movie's audio is decoded by
    // the HDMI pump (feed_audio) and drained by the refresh IRQ; karaoke/mic and
    // the codec stream lifecycle are inert here.
    const bool hdmi = hdmi_audio_mode();
    if (!buffer_up(start_target, &hdr, &nav)) return PLAY_ABORT;
    if (nav == CTL_NEXT) { audio_stop(); return PLAY_NEXT; }
    if (nav == CTL_PREV) { audio_stop(); return PLAY_PREV; }
    if (!hdmi) {
        st7796_bars_invalidate();
        st7796_paint_bars(hdr.width, hdr.height, 0x0000);   // wipe the BUFFERING text
    }

    if (has_audio && !hdmi) audio_stream_start();
    else if (has_audio && hdmi) {
        // A skip/abort can leave the previous file's audio staged (byte ring) and
        // queued (48k ring). Drop it and reset the decode chain so this file's
        // ADPCM starts on a fresh predictor instead of inheriting the last file's
        // (audible click/DC-offset otherwise). Playout stays disarmed while the
        // file's ~1 s audio lead buffers; the first blitted frame arms it.
        hdmi_audio_flush_reset();
    }
    bool karaoke = karaoke_enabled && has_audio && !hdmi;
    if (!hdmi) audio_set_karaoke(karaoke);     // 256-sample buffers for karaoke, else 2048
    if (karaoke) mic_start();        // idempotent: seamless across auto-advance
    if ((hdr.flags & FWMV_FLAG_AUDIO) && !has_audio)
        DIAG("player: audio flag set but fields invalid - video only\n");

    uint32_t vframe = 0, shown = 0, frame_us_acc = 0;
    skip_until = 0;
    seg_base_samples = 0;
    seek_tier_reset(&seek_tier);
    uint32_t ring_low = sring_avail();
    absolute_time_t next = get_absolute_time();
    absolute_time_t sec_mark = get_absolute_time();

    for (;;) {
        if (sring_avail() < BUF_LOW_WATER && !g_source.eof_pushed) {
            // Ring nearly dry AND the producer is still delivering: pause
            // cleanly (audio drained first so no samples are lost), refill,
            // resume. The media clock survives. When eof_pushed is set the
            // whole remaining file is already in the ring — pausing then
            // would deadlock (the producer waits on files_done before sending
            // more), so we play the tail out instead.
            // This check is between records, so feed_audio is never running
            // concurrently with the pause — the record loop is strictly
            // sequential and pause happens only here. It also cannot fire
            // before the audio engine has started: the file-start prebuffer
            // guarantees >=256 KB and the audio lead consumes only ~16 KB.
            if (has_audio && audio_stream_running()) {
                absolute_time_t deadline = make_timeout_time_ms(2000);
                while (audio_samples_played() < audio_stream_samples_fed() &&
                       !time_reached(deadline)) {
                    if (g_source.req_gen != acked_gen) { audio_stop(); return PLAY_ABORT; }
                    tight_loop_contents();
                }
                audio_stream_pause();
            }
            DIAG("player: buffering (ring=%u)\n", (unsigned)sring_avail());
            if (!buffer_up(resume_target, &hdr, &nav)) { audio_stop(); return PLAY_ABORT; }
            if (nav == CTL_NEXT) { audio_stop(); return PLAY_NEXT; }
            if (nav == CTL_PREV) { audio_stop(); return PLAY_PREV; }
            if (!hdmi) {
                st7796_bars_invalidate();
                st7796_paint_bars(hdr.width, hdr.height, 0x0000);
            }
            // audio_stream_resume self-guards on astream_paused (no-op unless
            // paused), so this is safe whether or not we paused above.
            if (has_audio && !hdmi) audio_stream_resume();
            next = get_absolute_time();        // re-base the no-audio timer pacing
            DIAG("player: resumed (ring=%u)\n", (unsigned)sring_avail());
        }

        ctl_t ctl = poll_controls(has_audio, &next, &hdr, &vframe);
        if (ctl == CTL_ABORT) { audio_stop(); return PLAY_ABORT; }
        if (ctl == CTL_HOME)  { audio_stop(); return PLAY_HOME; }
        if (ctl == CTL_NEXT)  { audio_stop(); return PLAY_NEXT; }
        if (ctl == CTL_PREV)  { audio_stop(); return PLAY_PREV; }
        // Seek taps accumulate a pending offset (shown live); ONE do_seek
        // commits once tapping stops. A seek-per-tap would force a ~1-3 s USB
        // rebuffer on every press (measured), so we coalesce.
        if (ctl == CTL_SEEK_FWD || ctl == CTL_SEEK_BACK) {
            int pend = seek_tier_tap(&seek_tier, ctl == CTL_SEEK_FWD,
                                     to_us_since_boot(get_absolute_time()));
            osd_seek_pending(pend, vframe, &hdr);
        }
        int commit_s;
        if (seek_tier_commit_due(&seek_tier,
                                 to_us_since_boot(get_absolute_time()),
                                 &commit_s) && commit_s != 0) {
            if (!do_seek(&hdr, has_audio, commit_s, &vframe)) {
                audio_stop(); return PLAY_ABORT;
            }
            next = get_absolute_time();           // re-base no-audio pacing
        }

        fwmv_record_hdr_t rh;
        if (!read_exact(&rh, sizeof rh)) { audio_stop(); return PLAY_ABORT; }
        const uint32_t pad =
            (FWMV_REC_ALIGN - rh.size % FWMV_REC_ALIGN) % FWMV_REC_ALIGN;

        if (rh.type == FWMV_REC_END) {
            if (has_audio && !hdmi) {
                audio_stream_end();        // dry ring = end of track, not underrun
                absolute_time_t deadline = make_timeout_time_ms(2000);
                while (audio_samples_played() < audio_stream_samples_fed() &&
                       !time_reached(deadline))
                    tight_loop_contents();
                audio_stop();
            } else if (has_audio && hdmi) {
                // HDMI: no codec engine to drain. Let the core-1 pump+refresh play out
                // everything staged (byte ring -> 48k ring -> islands) before teardown.
                absolute_time_t deadline = make_timeout_time_ms(2000);
                while (!audio_hdmi_drained() && !time_reached(deadline))
                    tight_loop_contents();
            }
            DIAG("player: file done (%u frames)\n", (unsigned)vframe);
            return PLAY_END;
        }
        if (rh.reserved != 0 || rh.size > FWMV_MAX_RECORD ||
            (rh.type != FWMV_REC_VIDEO && rh.type != FWMV_REC_AUDIO)) {
            DIAG("player: bad record type=%u size=%u @frame %u\n",
                 rh.type, (unsigned)rh.size, (unsigned)vframe);
            audio_stop();
            return PLAY_ERR;
        }

        if (rh.type == FWMV_REC_AUDIO) {
            if (!has_audio) {
                if (!skip_bytes(rh.size + pad)) { audio_stop(); return PLAY_ABORT; }
            } else {
                if (!feed_audio(rh.size) || !skip_bytes(pad)) {
                    audio_stop();
                    return PLAY_ABORT;
                }
            }
            continue;
        }

        // VIDEO record
        if (!read_exact(frame_buf, rh.size) || !skip_bytes(pad)) {
            audio_stop();
            return PLAY_ABORT;
        }
        if (vframe < skip_until) {     // seek catch-up: discard, don't decode
            vframe++;
            continue;
        }
        // The packer put the whole 1 s audio lead before V_0: start the clock.
        // Both paths hold playout until the first displayed frame of the segment
        // so the buffered lead doesn't play before video can show (audio-early
        // skew otherwise). Codec engine: go; HDMI: arm the refresh-IRQ topup.
        if (has_audio && !hdmi && !audio_stream_running()) audio_stream_go();
        if (has_audio && hdmi) hdmi_arm_if_needed();

        absolute_time_t t0 = get_absolute_time();
        int rc = decode_and_show(&hdr, rh.size);
        absolute_time_t t1 = get_absolute_time();
        if (rc != 0) {
            DIAG("decode err %d @frame %u\n", rc, (unsigned)vframe);
            vframe++;
            continue;                      // single bad frame: keep going
        }

        if (!hdmi && !backlight_on && out_mode_lcd_active(out_mode)) {
            sleep_ms(100);
            board_backlight_set(255);
            backlight_on = true;
        }

        shown++;
        frame_us_acc += (uint32_t)absolute_time_diff_us(t0, t1);
        uint32_t avail = sring_avail();
        if (avail < ring_low) ring_low = avail;
        if (absolute_time_diff_us(sec_mark, get_absolute_time()) >= 1000000) {
            DIAG("fps=%u avg_frame=%u us underruns=%u ring_low=%u\n",
                 (unsigned)shown, (unsigned)(frame_us_acc / (shown ? shown : 1)),
                 (unsigned)audio_underruns(), (unsigned)ring_low);
            shown = 0;
            frame_us_acc = 0;
            ring_low = sring_avail();
            sec_mark = get_absolute_time();
        }

        vframe++;
        if (has_audio && (!hdmi || audio_hdmi_armed())) {
            // (Unarmed HDMI = seek catch-up: the master clock is frozen, so the
            // gate would false-stall; catch-up wants full decode speed anyway.)
            // Audio master clock (Stage 3): integer PIO divider is ~0.7% off
            // nominal; timer pacing would drift ~0.6 s over 3 minutes. After a
            // seek the engine restarts at segment sample 0, so subtract the
            // segment base (the media samples that precede the seek entry).
            int64_t target = (int64_t)((uint64_t)vframe * hdr.audio_rate
                                       * hdr.fps_den / hdr.fps_num)
                             - (int64_t)seg_base_samples;
            // Audio-stall watchdog: this pacing wait has no other time bound, so
            // a wedged audio engine (seen after heavy seek/nav abuse + a USB
            // re-enumeration) would spin core 0 forever while the producer waits
            // on files_done — a hard deadlock (Gate D). Bail if samples_played
            // stops advancing for 2 s so the file aborts and the player recovers.
            int64_t last_played = (int64_t)master_samples_played();
            absolute_time_t stall_at = make_timeout_time_ms(2000);
            while (target > 0 && (int64_t)master_samples_played() < target) {
                if (g_source.req_gen != acked_gen) { audio_stop(); return PLAY_ABORT; }
                int64_t p = (int64_t)master_samples_played();
                if (p != last_played) {
                    last_played = p;
                    stall_at = make_timeout_time_ms(2000);
                } else if (time_reached(stall_at)) {
                    DIAG("player: audio stall (samples_played stuck) - abort file\n");
                    audio_stop();
                    return PLAY_ERR;
                }
                tight_loop_contents();
            }
        } else if (!has_audio) {
            next = delayed_by_us(next, frame_us);
            sleep_until(next);
        }
        // (has_audio + unarmed HDMI: no pacing — unreachable for displayed
        // frames since the arm precedes decode, but kept explicit.)
    }
}

__attribute__((noreturn)) void player_loop(void) {
    acked_gen = g_source.req_gen;
    g_source.ack_gen = acked_gen;
    for (;;) {
        // ---- HOME ----
        audio_stop();
        mic_stop();                  // mic off + restore normal audio buffers at home
        audio_set_karaoke(false);    // engine buffers only; the karaoke toggle PERSISTS
                                     // across home (re-applied at the next file play)
        if (g_source.req_gen != acked_gen) {
            acked_gen = g_source.req_gen; __dmb(); g_source.ack_gen = acked_gen;
        }
        // The home screen renders on whichever sinks are live — in HDMI mode
        // that's the TV (home.c's HDMI-aware sink flags; the old auto-play
        // special case predates DVI home rendering being safe in that mode).
        int movie = home_run();                   // blocks until a movie is chosen
        apply_out_mode();                         // reassert backlight per output mode

        // ---- request playback, consume until HOME/abort ----
        g_source.play_idx = movie; __dmb();
        g_source.play_req++;
        absolute_time_t deadline = make_timeout_time_ms(4000);
        while (g_source.state != SRC_STREAMING && !time_reached(deadline)) {
            if (g_source.req_gen != acked_gen) {
                acked_gen = g_source.req_gen; __dmb(); g_source.ack_gen = acked_gen;
            }
            tight_loop_contents();
        }

        bool go_home = false;
        while (!go_home) {
            if (g_source.req_gen != acked_gen) {
                audio_stop();
                acked_gen = g_source.req_gen; __dmb(); g_source.ack_gen = acked_gen;
            }
            // Wait for the producer to be streaming a file before parsing it. The
            // producer briefly drops out of SRC_STREAMING during a skip/prev/seek
            // resync (source_abort_session -> source_begin_session); that transient
            // SRC_NO_MEDIA must NOT bounce us to the home screen (that was the bug
            // where NEXT/PREV during playback jumped home). We return home only
            // when the producer parks at SRC_HOME (home_req, or a freshly rescanned
            // drive) or when no file streams for a few seconds (drive unplugged).
            if (g_source.state != SRC_STREAMING ||
                sring_avail() < FWMV_HEADER_SIZE) {
                absolute_time_t settle = make_timeout_time_ms(3000);
                bool streaming = false;
                for (;;) {
                    if (g_source.req_gen != acked_gen) {
                        audio_stop();
                        acked_gen = g_source.req_gen; __dmb();
                        g_source.ack_gen = acked_gen;
                        settle = make_timeout_time_ms(3000);   // fresh resync: re-arm
                    }
                    if (g_source.state == SRC_HOME) break;           // parked -> home
                    if (g_source.state == SRC_STREAMING &&
                        sring_avail() >= FWMV_HEADER_SIZE) { streaming = true; break; }
                    if (time_reached(settle)) break;                 // unplug -> home
                    sleep_ms(10);
                }
                if (!streaming) { go_home = true; break; }
            }
            play_result_t r = play_file();
            if (r == PLAY_HOME) {
                g_source.home_req++;
                go_home = true;
            } else if (r == PLAY_ERR || r == PLAY_NEXT) {
                g_source.skip_req++;
            } else if (r == PLAY_PREV) {
                g_source.prev_req++;
            }
            if (r != PLAY_ABORT && r != PLAY_HOME) g_source.files_done++;
            if (r == PLAY_ERR || r == PLAY_NEXT || r == PLAY_PREV) {
                absolute_time_t dl = make_timeout_time_ms(3000);
                while (g_source.req_gen == acked_gen && !time_reached(dl))
                    tight_loop_contents();
            }
        }
    }
}
