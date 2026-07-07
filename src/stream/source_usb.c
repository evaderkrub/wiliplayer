// src/stream/source_usb.c — core-1 source: vendored usbmsc host driver
// (third_party/usbmsc) + FatFs streaming *.fwmv files into the stream ring.
// Mounts/scans the single USB drive, then streams the sorted playlist one file
// at a time, looping forever. For each file it computes a gapless prebuffer
// target (start_target) before pushing any byte, then waits for the consumer
// (player) to finish the file before queueing the next — see the handoff
// protocol in source.h. Transport is polled (usb_msc_task()), self-recovering,
// ~1.1 MiB/s; hotplug is tracked by edges on usb_msc_ready().
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "input/ir_nec.h"
#include "video/fwmv.h"
#include "platform/diag.h"
#include "audio/mic.h"
#include "usb_msc.h"
#include "ff.h"
#include "pico/stdlib.h"
#include "hardware/sync.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdbool.h>

static FATFS fatfs;

#define MAX_FILES 32
#define NAME_MAX_LEN 64
static char file_names[MAX_FILES][NAME_MAX_LEN];
static int n_files;

// Shared between source_run and stream_file so the streaming loop can notice a
// consumer skip request without passing it around.
static uint32_t skip_seen;        // last g_source.skip_req we acknowledged
static uint32_t prev_seen;        // last g_source.prev_req we acknowledged
static uint32_t seek_seen;        // last g_source.seek_req we acknowledged

// Directory scanned for movies. Prefer "0:/movies" (keeps the drive root clean);
// fall back to the root so drives without the folder keep working. movie_dir is
// the prefix used to build open paths — kept in sync with the scanned dir.
static const char *movie_dir = "0:";

static void scan_drive(void) {
    n_files = 0;
    if (f_mount(&fatfs, "0:", 1) != FR_OK) {
        DIAG("c1: 0:: no FAT (no media?)\n");
        return;
    }
    DIR dir;
    FILINFO fno;
    if (f_opendir(&dir, "0:/movies") == FR_OK) {
        movie_dir = "0:/movies";
    } else {
        movie_dir = "0:";
        if (f_opendir(&dir, "0:/") != FR_OK) return;
    }
    DIAG("c1: scanning %s/\n", movie_dir);
    while (n_files < MAX_FILES &&
           f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        size_t len = strlen(fno.fname);
        if (len < 6 || len >= NAME_MAX_LEN) continue;
        if (strcasecmp(fno.fname + len - 5, ".fwmv") != 0) continue;
        strcpy(file_names[n_files], fno.fname);
        n_files++;
    }
    f_closedir(&dir);
}

static void sort_files(void) {
    for (int i = 1; i < n_files; i++) {          // insertion sort by name
        char name[NAME_MAX_LEN];
        strcpy(name, file_names[i]);
        int j = i - 1;
        while (j >= 0 && strcasecmp(file_names[j], name) > 0) {
            strcpy(file_names[j + 1], file_names[j]);
            j--;
        }
        strcpy(file_names[j + 1], name);
    }
}

#define USB_RATE_BYTES_PER_S (1000u * 1024u)   // measured 1.12 MiB/s; conservative

// Prebuffer needed for gapless playback: the part of the file the USB feed
// cannot deliver in real time. With feed >> consume the formula floors at
// 256 KB for all realistic movies (which is the point). Falls back to that
// default when the header is unparseable (the player will skip the file anyway).
static uint32_t compute_start_target(const uint8_t *hdr64, uint32_t file_bytes) {
    const fwmv_header_t *h = (const fwmv_header_t *)hdr64;
    uint32_t target = 256u * 1024;
    if (fwmv_header_check(h) == 0 && h->fps_num) {
        uint64_t dur_ms = (uint64_t)h->frame_count * 1000 * h->fps_den / h->fps_num;
        uint64_t feed = USB_RATE_BYTES_PER_S * dur_ms / 1000;
        if (file_bytes > feed) {
            uint64_t need = (uint64_t)file_bytes - feed;
            need += need / 12;                       // ~8% margin
            target = need > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)need;
        }
    }
    if (target < 256u * 1024) target = 256u * 1024;
    if (target > STREAM_RING_SIZE - 65536) target = STREAM_RING_SIZE - 65536;
    return target;
}

// Cap on the prebuffer a user NAV (skip/prev) waits for before the first frame.
// Natural playlist advances use the full gapless target so they never re-buffer
// mid-file; but a user jump wants the new video on screen NOW, not after a
// multi-megabyte gapless prebuffer (the dominant nav latency on long, dense
// movies — short clips already floor at 256 KB so they are unaffected). The
// player's mid-play low-water resume (>=1 MB) refills the deficit gaplessly
// once playback is up, so the worst case is a brief later re-buffer, not a
// stall before the first frame.
#define NAV_START_TARGET (256u * 1024)

// Service a pending reposition. The player parks on seek_ack, so the ring is
// ours to reset. Returns true if we repositioned (caller restarts its read).
static bool handle_seek(FIL *f) {
    if (g_source.seek_req == seek_seen) return false;
    seek_seen = g_source.seek_req;
    sring_reset();
    f_lseek(f, g_source.seek_offset);
    g_source.eof_pushed = 0;          // mid-file again: refills will arrive
    __dmb();
    g_source.seek_ack = seek_seen;
    DIAG("c1: seek -> offset %u\n", (unsigned)g_source.seek_offset);
    return true;
}

// Stream one file into the ring; returns false on device trouble (caller
// rescans), true otherwise (EOF or consumer skip). `responsive` (set for the
// first file after a user NAV) caps the prebuffer so playback starts fast.
static bool stream_file(int idx, bool responsive) {
    // Re-sync the seek handshake so a stale request from an aborted session
    // can't fire into a new file.
    seek_seen = g_source.seek_req;
    g_source.seek_ack = seek_seen;
    // Baseline for the HOME request: a bump during this file means stop now and
    // return true (no device trouble) so source_run breaks out to SRC_HOME idle.
    uint32_t home_seen2 = g_source.home_req;
    char path[NAME_MAX_LEN + 12];
    snprintf(path, sizeof path, "%s/%s", movie_dir, file_names[idx]);
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        DIAG("c1: open failed: %s\n", path);
        return true;                            // skip this file
    }
    static uint8_t buf[16384];
    UINT got = 0;
    // First chunk carries the 64-byte header: size the prebuffer before any
    // byte reaches the ring so the consumer can never read a stale target.
    if (f_read(&f, buf, sizeof buf, &got) != FR_OK || got < FWMV_HEADER_SIZE) {
        DIAG("c1: short/unreadable file: %s\n", path);
        f_close(&f);
        return true;
    }
    g_source.start_target = compute_start_target(buf, (uint32_t)f_size(&f));
    if (responsive && g_source.start_target > NAV_START_TARGET)
        g_source.start_target = NAV_START_TARGET;   // user jump: start fast
    // Load the seek index (if the file has one) before any byte enters the
    // ring — same visibility rule as start_target.
    g_seek_index.count = 0;
    const fwmv_header_t *h = (const fwmv_header_t *)buf;
    uint32_t idx_off = (fwmv_header_check(h) == 0) ? h->index_offset : 0;
    if (idx_off && idx_off < f_size(&f)) {
        uint8_t ih[8];
        UINT igot = 0;
        if (f_lseek(&f, idx_off) == FR_OK &&
            f_read(&f, ih, 8, &igot) == FR_OK && igot == 8 &&
            memcmp(ih, FWMV_INDEX_MAGIC, 4) == 0) {
            uint32_t count;
            memcpy(&count, ih + 4, 4);
            if (count > 0 && count <= FWMV_INDEX_MAX) {
                UINT want = count * sizeof(fwmv_index_entry_t);
                if (f_read(&f, (void *)g_seek_index.e, want, &igot) == FR_OK &&
                    igot == want) {
                    __dmb();
                    g_seek_index.count = count;
                    DIAG("c1: seek index: %u entries\n", (unsigned)count);
                }
            }
        }
        // rewind and refill the first chunk for streaming
        if (f_lseek(&f, 0) != FR_OK ||
            f_read(&f, buf, sizeof buf, &got) != FR_OK || got < FWMV_HEADER_SIZE) {
            DIAG("c1: index rewind failed: %s\n", path);
            f_close(&f);
            return true;
        }
    }
    g_source.eof_pushed = 0;          // new file in flight: refills WILL arrive
    DIAG("c1: streaming %s (%lu bytes, prebuffer %u KB)\n", path,
         (unsigned long)f_size(&f), (unsigned)(g_source.start_target / 1024));
    // Stream only the record region (header .. REC_END). Task 8 appends a seek
    // index after REC_END; streaming it too would feed the player garbage where
    // the next file's header should be (bad-header resync, playlist corruption).
    // index_offset == 0 (pre-index files) streams the whole file as before.
    // (`h`/`idx_off` were parsed above for the index load.)
    uint32_t stream_len = (uint32_t)f_size(&f);
    if (idx_off != 0 && idx_off <= stream_len)
        stream_len = idx_off;
    uint32_t done_seen = g_source.files_done;
    // Bytes of the file already delivered. f_read starts the file at 0; a seek
    // repositions the file pointer to seek_offset, so `pushed` is re-based to
    // that offset after handle_seek() to keep the stream_len cap correct.
    uint32_t pushed = 0;
    for (;;) {
        // --- deliver records up to stream_len (never the trailing index) ---
        for (;;) {
            if (pushed + got > stream_len) got = stream_len - pushed; // cap chunk
            uint32_t off = 0;
            while (off < got) {
                if (!usb_msc_ready()) { f_close(&f); return false; }
                if (g_source.skip_req != skip_seen ||
                    g_source.prev_req != prev_seen ||
                    g_source.home_req != home_seen2) { f_close(&f); return true; }
                if (handle_seek(&f)) {     // park delivery, reposition, restart
                    pushed = g_source.seek_offset;
                    got = 0;
                    break;                 // abandon the rest of this buffer
                }
                uint32_t w = sring_write(buf + off, got - off);
                off += w;
                if (!w) usb_msc_task();     // ring full: keep USB serviced
            }
            pushed += got;
            if (pushed >= stream_len) break;   // all records streamed
            usb_msc_task();
            if (f_read(&f, buf, sizeof buf, &got) != FR_OK) {
                DIAG("c1: read error: %s\n", path);
                f_close(&f);
                return false;
            }
            if (!got) break;               // EOF (defensive: < stream_len)
        }
        g_source.eof_pushed = 1;          // whole file is in the ring: the consumer
                                          // must play it out, never wait for refill
        // --- wait for the consumer (or a nav/seek/unplug) ---
        // Keeps start_target unambiguous (one file in flight at a time).
        bool reseek = false;
        while ((int32_t)(g_source.files_done - done_seen) <= 0) {
            if (!usb_msc_ready()) { f_close(&f); return false; } // unplug edge
            if (g_source.skip_req != skip_seen ||
                g_source.prev_req != prev_seen ||
                g_source.home_req != home_seen2) { f_close(&f); return true; }
            if (handle_seek(&f)) {         // seek re-enters the closed-out tail
                pushed = g_source.seek_offset;
                reseek = true;
                break;
            }
            usb_msc_task();
        }
        if (!reseek) break;               // consumer finished normally
        // a seek re-entered the file: prime the next chunk and deliver again.
        if (pushed >= stream_len) { got = 0; continue; } // sought to/past the end
        if (f_read(&f, buf, sizeof buf, &got) != FR_OK || !got) {
            DIAG("c1: post-seek read error: %s\n", path);
            f_close(&f);
            return false;
        }
    }
    f_close(&f);
    return true;
}

// Publish the loading file's name to the consumer's wait screen (cosmetic;
// written before the file streams, cleared to "" when no media is present).
static void publish_name(int idx) {
    snprintf((char *)g_source.cur_name, sizeof g_source.cur_name, "%s",
             file_names[idx]);
    __dmb();
}
static void clear_name(void) { g_source.cur_name[0] = 0; __dmb(); }

// Publish the sorted playlist to the consumer's home-screen browser. Writes
// every name and the count, then bumps list_gen LAST (visibility: names are
// complete before the gen the consumer keys off — see source.h).
static void publish_list(void) {
    for (int i = 0; i < n_files; i++)
        snprintf((char *)g_source.list_names[i], NAME_MAX_LEN, "%s", file_names[i]);
    g_source.list_count = (uint32_t)n_files;
    __dmb();
    g_source.list_gen++;             // names complete before the gen bump
}

// Drive gone: publish an empty playlist so the consumer's home screen drops the
// now-stale movie list and shows "INSERT USB DRIVE".
static void clear_list(void) {
    g_source.list_count = 0;
    __dmb();
    g_source.list_gen++;
}

void source_run(void) {
    mic_core1_irq_init();   // service the mic decimation IRQ on core 1, not core 0
    usb_msc_init();
    DIAG("c1: usb host up\n");
    skip_seen = g_source.skip_req;
    prev_seen = g_source.prev_req;
    seek_seen = g_source.seek_req;
    bool was_ready = false;
    for (;;) {
        usb_msc_task();
        bool ready = usb_msc_ready();
        if (ready == was_ready) continue;       // no edge: keep pumping
        was_ready = ready;
        if (!ready) continue;                   // true->false handled below by
                                                // the inner loop bailing out

        // false->true edge: a drive enumerated. Diagnose + scan.
        DIAG("c1: MSC ready: %s, %lu blocks x %lu bytes\n",
             usb_msc_drive_name(),
             (unsigned long)usb_msc_block_count(),
             (unsigned long)usb_msc_block_size());
        source_abort_session();
        // A fresh drive starts a clean playlist: drop any skip/prev nav the
        // consumer posted during the unplug so the first file doesn't take a
        // spurious jump from a stale counter mismatch.
        skip_seen = g_source.skip_req;
        prev_seen = g_source.prev_req;
        scan_drive();
        sort_files();
        DIAG("c1: %d .fwmv file(s) found\n", n_files);
        for (int i = 0; i < n_files; i++)
            DIAG("c1:   [%d] %s/%s\n", i, movie_dir, file_names[i]);
        publish_list();                          // home-screen browser playlist
        // No files: the consumer browses the 2 pinned home entries; offer nothing
        // to stream. clear_name() so its "INSERT USB DRIVE" wait screen is clean.
        if (!n_files) { clear_name(); continue; }

        // Drive present with files: idle at SRC_HOME (media ready, list published)
        // and serve play requests. We stay in this loop until the drive leaves;
        // a HOME press during playback loops us back to the idle-wait WITHOUT a
        // rescan (cleaner than a full rescan: the list is already published and
        // unchanged, so just re-idle at SRC_HOME ready for the next play_req).
        bool drive_lost = false;
        while (!drive_lost) {
            g_source.state = SRC_HOME;

            // idle at home until the consumer requests a file (or the drive leaves)
            uint32_t play_seen = g_source.play_req;
            while (usb_msc_ready() && g_source.play_req == play_seen)
                usb_msc_task();
            if (!usb_msc_ready()) { drive_lost = true; break; }

            __dmb();                             // order play_idx read after observing play_req edge
            int i = g_source.play_idx;
            if (i < 0 || i >= n_files) i = 0;
            // Re-sync nav + home tracking at the start of each play session so a
            // stale counter from a previous session/drive can't mis-fire.
            skip_seen = g_source.skip_req;
            prev_seen = g_source.prev_req;
            uint32_t home_seen = g_source.home_req;
            source_begin_session();
            publish_name(i);
            bool responsive = true;              // first file after a pick: start fast
            while (usb_msc_ready()) {
                if (!stream_file(i, responsive)) { drive_lost = true; break; } // trouble -> rescan
                responsive = false;
                if (g_source.home_req != home_seen) break;   // user pressed HOME -> idle
                bool resync = false;
                if (g_source.skip_req != skip_seen) {
                    skip_seen = g_source.skip_req;
                    resync = true;
                    i = (i + 1) % n_files;
                } else if (g_source.prev_req != prev_seen) {
                    prev_seen = g_source.prev_req;
                    resync = true;
                    i = (i + n_files - 1) % n_files;
                } else {
                    i = (i + 1) % n_files;       // normal advance (EOF handoff)
                }
                publish_name(i);
                if (resync) {
                    responsive = true;           // user jump: cap the prebuffer
                    source_abort_session();      // fresh ring for the jump
                    source_begin_session();
                }
            }
            if (!usb_msc_ready()) drive_lost = true;
            // HOME (or drive lost): park the consumer's session and return to the
            // SRC_HOME idle-wait above. source_abort_session() bumps req_gen so the
            // consumer cleanly stops and returns to its home screen.
            clear_name();
            source_abort_session();
        }
        // Drive gone (or unrecoverable trouble): force a fresh ready-edge next
        // iteration so an unplug re-shows INSERT and a recovered transport error
        // re-scans the still-present drive rather than stalling.
        clear_name();   // drive-lost/unplug path — distinct from the inner HOME-path clear above
        clear_list();   // empty the published playlist -> home shows INSERT USB DRIVE
        was_ready = false;
    }
}
