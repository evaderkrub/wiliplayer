// src/stream/source.h — control block between the core-1 byte source and the
// core-0 player, plus the session handshake.
//
// Protocol: the producer bumps req_gen to abort the consumer's session (yank,
// rescan, skip). The consumer notices req_gen != its acked value, stops audio,
// parks, and sets ack_gen = req_gen. The producer waits for ack before
// sring_reset() — the only moment both sides are off the ring. skip_req is the
// consumer's "this file is garbage, resync to the next one" counter.
//
// Per-file handoff (start_target/files_done): the producer streams ONE file at
// a time. Before pushing a file's first byte it sets start_target (computed
// from that file's size and duration), pushes the whole file, then WAITS for
// files_done to advance past the count it observed before pushing — only then
// does it move to the next playlist entry. Because start_target is written
// strictly before the file's first byte enters the ring, and the consumer
// reads it only after it has parsed that file's header, the value can never
// belong to the wrong file (one file is in flight at a time). The flash source
// ignores both fields; the player's defaults cover the case where start_target
// is 0.
//
// Seek (Stage 5): the consumer writes seek_offset, bumps seek_req, and PARKS
// spinning on seek_ack. The producer notices between chunks, resets the ring
// (consumer parked = both sides off it), f_lseeks, clears eof_pushed, and
// acks. A session abort (req_gen) trumps a pending seek; the producer
// re-syncs its seek_seen counter at every file open.
#ifndef SOURCE_H
#define SOURCE_H
#include <stdint.h>
#include "video/fwmv.h"

typedef enum { SRC_NO_MEDIA = 0, SRC_STREAMING = 1, SRC_HOME = 2 } source_state_t;

typedef struct {
    volatile uint32_t req_gen;    // producer-owned
    volatile uint32_t ack_gen;    // consumer-owned
    volatile uint32_t skip_req;   // consumer-owned: resync request counter
    volatile uint32_t prev_req;   // consumer-owned: previous-file counter
    volatile uint32_t seek_req;      // consumer-owned: reposition counter
    volatile uint32_t seek_ack;      // producer-owned: == seek_req when done
    volatile uint32_t seek_offset;   // consumer: absolute target file offset
    volatile source_state_t state;
    volatile uint32_t start_target;   // producer: prebuffer bytes for the NEXT file it streams
    volatile uint32_t files_done;     // consumer: count of files finished (END or ERR)
    volatile uint32_t eof_pushed;     // producer: 1 = the current file is fully delivered;
                                      // nothing more arrives until files_done advances, so
                                      // the consumer must NOT park waiting for refill — all
                                      // that remains to play is already in the ring.
    // Name of the file being loaded/streamed, for the consumer's "Loading ..."
    // wait screen. Producer writes it before a file's first byte; cleared to ""
    // when no drive is present so the consumer can show "INSERT USB DRIVE"
    // instead. Cosmetic only — a torn cross-core read just garbles one frame.
    volatile char cur_name[64];
    // ---- Home-screen browser (consumer reads list, requests a file) ----
    // The producer publishes the sorted playlist after each scan: it writes
    // list_names/list_count, then bumps list_gen (visibility: names complete
    // before the gen the consumer keys off). At SRC_HOME the producer idles
    // (media present, list published) until the consumer requests a file.
    volatile uint32_t list_gen;                 // producer: ++ on every (re)scan
    volatile uint32_t list_count;               // producer: published name count
    // Dims match MAX_FILES/NAME_MAX_LEN in source_usb.c (literals here — source.h
    // has no access to those defines).
    volatile char     list_names[32][64];       // producer: sorted file names
    volatile uint32_t play_req;                 // consumer: ++ to start playback
    volatile int      play_idx;                 // consumer: file index to play
    volatile uint32_t home_req;                 // consumer: ++ to stop -> SRC_HOME
} source_ctrl_t;

extern source_ctrl_t g_source;

// Seek index for the file in flight, producer-filled BEFORE the file's first
// byte enters the ring (same single-file-in-flight visibility argument as
// start_target). count == 0 means no index: seek is disabled for this file.
typedef struct {
    volatile uint32_t count;
    fwmv_index_entry_t e[FWMV_INDEX_MAX];
} seek_index_t;

extern seek_index_t g_seek_index;

// Producer-side helpers (core 1).
void source_abort_session(void);  // state=NO_MEDIA, req_gen++ (returns at once)
void source_begin_session(void);  // wait for ack, reset ring, state=STREAMING

// Core-1 entry point; never returns. Implemented by source_flash.c or
// source_usb.c (CMake picks one via MOVIE_SOURCE_FLASH).
void source_run(void);

#endif
