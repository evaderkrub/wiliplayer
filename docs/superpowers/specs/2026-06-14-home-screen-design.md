# The Wili Player — Home Screen & Button Guide — Design

Date: 2026-06-14
Status: Approved (brainstorm)

## Summary

Add a **home screen** to the FreeWili movie player: a file browser the user lands
on at boot and can return to at any time via the remote's **HOME** button. From
the browser the user picks a movie and plays it; playback then auto-advances
through the rest of the playlist (current gapless behavior, unchanged). The home
screen also hosts two non-movie entries — a **Button Guide** (documents every IR
button) and a **Karaoke Mode** placeholder for a feature added later.

The work also wires up remote buttons that are currently unmapped (**UP, DOWN,
HOME, BACK, SLEEP**) and adds **Speaker/Headphone audio-destination** switching
on SLEEP.

## Goals

- Boot directly into the home screen instead of auto-playing the first file.
- Browse the `.fwmv` files on the USB drive and play a chosen one.
- Return to the home screen from anywhere with HOME (or BACK during playback).
- Document the remote on-device via a Button Guide screen.
- A user-selectable animated color border around the home screen.
- A Karaoke Mode menu entry (placeholder now, implemented later).
- SLEEP cycles the audio destination between Speaker and Headphone.

## Non-goals

- Thumbnails / preview frames in the browser.
- Folder/subdirectory navigation (flat list of `*.fwmv`, as today).
- Implementing Karaoke Mode behavior (placeholder screen only).
- Changing the gapless auto-advance playback path.

## Behavior

### Boot & navigation
- At boot the producer scans the drive, **publishes the file list**, and idles at
  `SRC_HOME` instead of streaming file 0. The player renders the home screen.
- Selecting a movie + OK starts the playlist at that file; on end-of-file the
  player auto-advances (wrap at the end), exactly as today.
- **HOME** from playing/paused/buffering returns to the home screen. **BACK**
  during playback does the same.
- No drive / no files: the home frame shows `INSERT USB DRIVE` in place of the
  list; the border still animates and the two pinned entries remain.

### Home screen layout (Layout "A", slim title)
- Single compact title line `THE WILI PLAYER` with a thin accent rule below it.
- A scrolling list filling the rest (~8 rows visible) with a `v n/total` scroll
  indicator bottom-right. One row is highlighted (inverted: black on cyan).
- Two pinned entries at the **top** of the list, above the movie files:
  - `> BUTTON GUIDE`
  - `> KARAOKE MODE`
- Movie file names are shown uppercased with the `.fwmv` extension stripped
  (consistent with the rest of the UI); long names truncated to the row width.
- An animated color border around the drawable area (see Border animation).

### Button Guide screen
- A static, scrollable legend rendered in the same bordered frame, listing each
  remote button and its action (see Input mapping). Returns on BACK or HOME.

### Karaoke Mode screen
- Placeholder: shows `KARAOKE MODE` / `COMING SOON` in the bordered frame.
  Returns on BACK or HOME. No movie interaction.

### Input mapping

New buttons in **bold**. The NEC codes for UP/DOWN/HOME/BACK already exist in
`ir_roku.h`; SLEEP must be captured (see Risks).

| Button        | Home screen                     | During playback          |
|---------------|---------------------------------|--------------------------|
| **Up / Down** | Move selection (wrap)           | (unused)                 |
| OK / Play     | Select / open entry             | Play / Pause             |
| **Home**      | (already home)                  | Return to home           |
| **Back**      | (nothing)                       | Return to home           |
| **Left / Right** | Prev / next border animation | Previous / Next file     |
| Fast-Fwd / Rewind | (unused)                    | Seek +/-10 s             |
| Vol+ / Vol- / Mute | Volume / mute              | Volume / mute            |
| STAR (*)      | Cycle video output             | Cycle video output       |
| **Sleep**     | **Cycle audio destination**     | **Cycle audio destination** |
| Power         | Screen on/off                   | Screen off + pause       |

Vol/Mute/STAR/SLEEP are legal in every context (home, playing, paused,
buffering), matching the existing "stationary" command handling.

### Border animation
- Four styles: **Rainbow chase, Single-hue cycle, Comet, Marching dashes** —
  all implemented as color-cycling blocks around the perimeter of the drawable
  area (a thin frame). Only the border cells repaint each animation tick
  (~10-15 fps); the list repaints only on selection/list change.
- The active style is **controlled by Left/Right** on the home screen (prev/next,
  wraps). It persists across HOME visits (session state) and defaults to Rainbow
  chase on boot. No automatic cycling.
- On DVI the frame is drawn at the inner edge of the video region; the outer
  640x480 border stays HSTX-generated black.

### Audio destination (Speaker / Headphone)
- SLEEP toggles the codec output between Speaker and Headphone and shows an OSD
  confirmation (`AUDIO: SPEAKER` / `AUDIO: HEADPHONE`) via the existing
  `osd_show` path. Session-only state, defaults to Speaker.

## Architecture

Today core 1 (producer, `source_usb.c`) owns the playlist and auto-streams; core 0
(player, `player.c`) consumes the byte stream and requests next/prev/seek via
counters in `source_ctrl_t`. The home browser lives on **core 0**, so it must see
the file list and tell the producer which file to start. This is an additive
extension of the existing shared-memory + generation-counter handshake.

### `source_ctrl_t` additions (`src/stream/source.h`)
- `volatile uint32_t list_gen` — bumped by the producer on every (re)scan so the
  browser refreshes on hotplug.
- `volatile uint32_t list_count` — number of published names.
- `volatile char list_names[MAX_FILES][NAME_MAX_LEN]` — sorted playlist, published
  after each scan (before going idle).
- `volatile uint32_t play_req` + `volatile int play_idx` — consumer sets `play_idx`
  and bumps `play_req` to start the playlist at that index.
- `volatile uint32_t home_req` — consumer bumps to stop streaming and idle at home.
- New state value `SRC_HOME` (media present, list published, producer idle).

Visibility rule (unchanged discipline): the producer writes `list_names`/`list_count`
strictly before bumping `list_gen`; the consumer reads names only after observing a
new `list_gen`. `play_idx` is written before bumping `play_req`.

### Producer (`src/stream/source_usb.c`)
- After `scan_drive()`/`sort_files()`: publish `list_names`/`list_count`, bump
  `list_gen`, set `state = SRC_HOME`, then **idle-wait** (pumping `usb_msc_task()`)
  for `play_req` or an unplug edge — instead of streaming file 0.
- On `play_req`: `i = play_idx`; `source_begin_session()`; stream from `i`,
  auto-advancing on EOF and honoring skip/prev/seek exactly as today.
- On `home_req` (checked in the same places as skip/prev): abort the session and
  return to the `SRC_HOME` idle-wait.
- Hotplug remove: abort, clear the list (`list_count = 0`, bump `list_gen`), idle.

### Consumer (`src/player/player.c` + new `src/player/home.c`)
- `player_loop` starts in **home mode** (`home_run()`), not playback.
- `home_run()` renders the browser/help/karaoke screens, polls IR, animates the
  border, and watches `list_gen` (hotplug refresh) and `state`. On a movie
  selection it sets `play_idx`+`play_req` and returns into the existing
  `play_file()` path. On HOME/BACK during playback, `poll_controls` (and the
  pause loop) set `home_req` and abort back to `home_run()`.
- The existing "no media" wait screen is absorbed into the home screen
  (`INSERT USB DRIVE` when `list_count == 0`).

## New module: `src/player/home.c` + `home.h`

One responsibility: render the home/help/karaoke screens and run their input loop.
Returns an action to `player_loop` (PLAY index / stay-home). Mirrors to both sinks
following the existing `osd.c` dual-sink pattern — LCD via `st7796_*` (big-endian),
DVI via `dvi_osd_*` into the video region (native-endian) — gated by `out_mode`. A
fixed home geometry is set on entry (DVI region up to 480x288 centered; LCD full
480x320) via `hstx_dvi_set_geometry` + the letterbox bars.

Pure, host-testable logic split into a separate module (like `dvi_osd.c`): list
window/selection math, list-change clamping, border palette rotation, and pinned-
entry indexing. The core-0 glue calls `st7796_*` / `dvi_osd_*` and reads
`g_source`.

## Codec (`src/audio/codec_nau88c10.{c,h}`)

Add `codec_nau88c10_set_output(out)` taking `CODEC_OUT_SPEAKER | CODEC_OUT_HEADPHONE`
that reconfigures the NAU88C10 output mixer/enables. The init's current "mono
speaker out" becomes the SPEAKER case. If headphone is not physically wired, this
degrades to a stubbed toggle (OSD still reflects the state).

## Edge cases

- Drive removed while at home -> `list_gen` bumps, list empties -> `INSERT USB DRIVE`.
- Drive removed mid-playback -> existing abort path, then land on home (empty list).
- Selection index clamped / scroll window re-based when `list_count` changes under it.
- Empty playlist -> only `BUTTON GUIDE` / `KARAOKE MODE` are selectable.
- Long filenames truncated to the row width.
- A stale `play_req`/`home_req` from a prior session is re-synced at scan time,
  mirroring the existing skip/prev/seek re-sync on drive enumerate.

## Testing

Host unit tests (pure module):
- Selection movement + scroll window over lists shorter/longer than the viewport.
- List-change clamping (count shrinks under the cursor; pinned entries persist).
- Border palette rotation per style; Left/Right prev/next wrap.
- Pinned-entry indexing (mapping a selected row to PLAY index vs guide/karaoke).

On-device gates (RTT + bench IR sender):
- Boot lands on the home screen; UP/DOWN/OK plays the correct file.
- HOME and BACK return to home from playback.
- Button Guide and Karaoke screens open and return via BACK/HOME.
- Hotplug (insert/remove) refreshes the list live.
- Left/Right rotate the border; style persists across HOME visits.
- Home screen renders correctly in all three output modes (BOTH/LCD/DVI).
- SLEEP toggles audio destination with OSD feedback (routing validated separately).

## Risks / prerequisites

1. **SLEEP NEC code not yet known** — capture it on the bench (Gate-A style with
   the IR sender) and add it to `ir_roku.h`. Until then SLEEP maps to a `0x0000`
   placeholder that is wired but inert.
2. **Headphone routing unverified** — the NAU88C10 headphone path may need a
   hardware jack/jumper. If headphone is not physically wired, ship the SLEEP
   toggle + OSD with stubbed routing and finish the register work once confirmed.
3. **SRAM budget** — the home module's draw buffers must fit alongside the
   existing USB/FatFs + DVI command buffer + LCD strip buffers (the build already
   runs tight; the DVI height was capped at 288 for this reason). Reuse existing
   buffers / draw in place where possible.
