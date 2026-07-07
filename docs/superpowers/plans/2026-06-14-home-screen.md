# Home Screen & Button Guide Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Add a boot-time home screen / file browser (with a Button Guide and a Karaoke placeholder, an animated user-selectable border, and new UP/DOWN/HOME/BACK/SLEEP remote buttons including Speaker/Headphone audio switching) to the FreeWili movie player.

**Architecture:** The producer (core 1) publishes the playlist into the shared `source_ctrl_t` and idles at a new `SRC_HOME` state instead of auto-streaming; the consumer (core 0) renders the home screen, and on selection sets `play_idx`+`play_req` to start playback. Browser logic (selection/scroll/border math) is a pure, host-tested module (`home_ui`); the SDK glue (`home.c`) mirrors to LCD + DVI following the existing `osd.c` dual-sink pattern.

**Tech Stack:** C, RP2350 / Pico SDK, dual-core SPSC handshake, host unit tests via gcc + pytest. Reference spec: `docs/superpowers/specs/2026-06-14-home-screen-design.md`.

---

## File Structure

- Create `src/player/home_ui.h` / `home_ui.c` — pure browser logic (no SDK): entry model, selection/scroll, list-change clamp, border palette. Host-tested.
- Create `tests/host/home_ui_harness.c` + `tests/test_home_ui.py` — host tests for the above.
- Create `src/player/home.h` / `home.c` — SDK glue: render home/guide/karaoke to LCD+DVI, input loop, border animation.
- Modify `src/input/ir_roku.h` — add IR_CMD_UP/DOWN/HOME/BACK/SLEEP and map UP/DOWN/HOME/BACK (SLEEP placeholder until captured).
- Modify `tests/test_ir_roku.py` — UP/DOWN now map; assert HOME/BACK/SLEEP.
- Modify `src/stream/source.h` — playlist publish fields, `play_req`/`play_idx`, `home_req`, `SRC_HOME`.
- Modify `src/stream/source_usb.c` — publish list, idle at home, honor play_req/home_req.
- Modify `src/stream/source_flash.c` — publish its single file + honor play_req (parity).
- Modify `src/player/player.c` — start in home, extract `player_global_cmd` (adds SLEEP), HOME/BACK return to home.
- Modify `src/audio/codec_nau88c10.h` / `codec_nau88c10.c` — `codec_nau88c10_set_output()`.
- Modify `CMakeLists.txt` — compile `home_ui.c` + `home.c`.

---

## Task 1: IR command map — new buttons

**Files:**
- Modify: `src/input/ir_roku.h`
- Test: `tests/test_ir_roku.py`

- [ ] **Step 1: Update the failing test** — UP/DOWN now map; add HOME/BACK/SLEEP.

In `tests/test_ir_roku.py`, change the enum line (line 11) and replace `test_unmapped_and_foreign`:

```python
# ir_cmd_t enum values (order in ir_roku.h)
(NONE, PLAYPAUSE, NEXT, PREV, SEEK_FWD, SEEK_BACK, VOL_UP, VOL_DOWN, MUTE,
 POWER, OUTPUT, HOME, BACK, UP, DOWN, SLEEP) = range(16)


def test_nav_buttons_map(harness):
    assert maps(harness, [0x6699C7EA]) == [UP]      # UP
    assert maps(harness, [0xCC33C7EA]) == [DOWN]    # DOWN
    assert maps(harness, [0xFC03C7EA]) == [HOME]    # HOME
    assert maps(harness, [0x9966C7EA]) == [BACK]    # BACK


def test_sleep_placeholder_inert(harness):
    # SLEEP code not yet captured -> placeholder fails the address check -> NONE.
    assert maps(harness, [0x00000000]) == [NONE]


def test_foreign_rejected(harness):
    assert maps(harness, [0x12345678]) == [NONE]    # wrong address
```

- [ ] **Step 2: Run test to verify it fails**

Run: `python -m pytest tests/test_ir_roku.py -q`
Expected: FAIL (UP currently returns NONE; HOME/BACK/SLEEP names undefined in enum).

- [ ] **Step 3: Implement the map changes** in `src/input/ir_roku.h`.

Append to the `ir_cmd_t` enum (after `IR_CMD_OUTPUT,`):

```c
    IR_CMD_HOME,
    IR_CMD_BACK,
    IR_CMD_UP,
    IR_CMD_DOWN,
    IR_CMD_SLEEP,
```

Add the SLEEP placeholder near the other code defines (after `IR_ROKU_MUTE`):

```c
// SLEEP: NEC code not yet captured on the bench. Placeholder 0x00000000 fails
// the 0xC7EA address check in ir_roku_map (so it is inert) but keeps the case
// wired. Gate: capture the real code and replace this value (see plan Task 13).
#define IR_ROKU_SLEEP    0x00000000u
```

Add cases inside `ir_roku_map`'s `switch` (before `default:`):

```c
    case IR_ROKU_CMD7(IR_ROKU_UP):       return IR_CMD_UP;
    case IR_ROKU_CMD7(IR_ROKU_DOWN):     return IR_CMD_DOWN;
    case IR_ROKU_CMD7(IR_ROKU_HOME):     return IR_CMD_HOME;
    case IR_ROKU_CMD7(IR_ROKU_BACK):     return IR_CMD_BACK;
```

(Do NOT add a `IR_ROKU_SLEEP` case: cmd7 of 0x0000 would add a `case 0` that can never be reached past the address guard, and risks a future duplicate-case error. SLEEP is mapped in Task 13 once the real code is known.)

- [ ] **Step 4: Run test to verify it passes**

Run: `python -m pytest tests/test_ir_roku.py -q`
Expected: PASS (all tests, including the unchanged `test_all_actions` / `test_star_maps_output`).

- [ ] **Step 5: Commit**

```bash
git add src/input/ir_roku.h tests/test_ir_roku.py
git commit -m "feat(ir): map UP/DOWN/HOME/BACK; reserve SLEEP placeholder"
```

---

## Task 2: home_ui — entry model (total / kind / movie index)

**Files:**
- Create: `src/player/home_ui.h`, `src/player/home_ui.c`
- Create: `tests/host/home_ui_harness.c`, `tests/test_home_ui.py`

- [ ] **Step 1: Write the header** `src/player/home_ui.h`

```c
// src/player/home_ui.h — pure home-screen browser logic (no Pico SDK, host-
// testable). Models a list = 2 pinned entries (Button Guide, Karaoke) followed
// by the movie files, plus selection/scroll state and the animated border
// palette. The SDK glue (home.c) owns rendering and input; this owns the math.
#ifndef HOME_UI_H
#define HOME_UI_H
#include <stdint.h>

#define HOME_PINNED_COUNT 2          // [0]=Button Guide, [1]=Karaoke Mode

typedef enum { HOME_KIND_GUIDE, HOME_KIND_KARAOKE, HOME_KIND_MOVIE } home_kind_t;

typedef enum { BORDER_RAINBOW, BORDER_HUE, BORDER_COMET, BORDER_MARCH,
               BORDER_COUNT } border_style_t;

typedef struct {
    uint32_t n_files;   // movie file count (excludes pinned entries)
    int sel;            // selected entry index, 0..total-1
    int top;            // first visible entry index (scroll window)
    int rows;           // visible rows in the list viewport
    int border;         // border_style_t
} home_ui_t;

void home_ui_init(home_ui_t *h, int rows);
int  home_ui_total(const home_ui_t *h);            // HOME_PINNED_COUNT + n_files
void home_ui_set_count(home_ui_t *h, uint32_t n_files); // clamp sel/top to fit
void home_ui_move(home_ui_t *h, int delta);        // move selection (wraps)
void home_ui_border_step(home_ui_t *h, int dir);   // change style (wraps)
home_kind_t home_ui_kind(const home_ui_t *h, int idx);
int  home_ui_movie_index(const home_ui_t *h, int idx);  // idx->file idx or -1

// Native-endian RGB565 color for perimeter cell `cell` of `n_cells` at animation
// `phase`, for border style `style`. Pure/integer (LUT-based; no float, no SDK).
uint16_t home_ui_border_color(int style, int cell, int n_cells, int phase);

#endif // HOME_UI_H
```

- [ ] **Step 2: Write the failing test** `tests/test_home_ui.py`

```python
# tests/test_home_ui.py — pure home browser logic, compiled and run on host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("home_ui") / "home_ui.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "home_ui_harness.c"),
                    str(ROOT / "src" / "player" / "home_ui.c")],
                   check=True)
    return exe

def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True,
                          text=True, check=True).stdout.split()

# total = 2 pinned + n_files
def test_total(harness):
    assert run(harness, "total", 0) == ["2"]
    assert run(harness, "total", 5) == ["7"]

# kind: 0=guide,1=karaoke,>=2 movie; movie_index = idx-2 or -1
def test_kind(harness):
    # args: kind <nfiles> <rows> <down_presses>  -> "<kind> <movie_index>"
    assert run(harness, "kind", 3, 8, 0) == ["0", "-1"]   # Button Guide
    assert run(harness, "kind", 3, 8, 1) == ["1", "-1"]   # Karaoke
    assert run(harness, "kind", 3, 8, 2) == ["2", "0"]    # first movie
    assert run(harness, "kind", 3, 8, 4) == ["2", "2"]    # third movie
```

- [ ] **Step 3: Run test to verify it fails**

Run: `python -m pytest tests/test_home_ui.py -q`
Expected: FAIL (harness/source do not exist yet → gcc error).

- [ ] **Step 4: Write `src/player/home_ui.c`** (entry model + init/move stubs filled in fully here so later tasks only add tests)

```c
// src/player/home_ui.c — see home_ui.h. Pure/integer; no SDK, no float.
#include "player/home_ui.h"

// Native-endian RGB565 spectrum LUT (red->yellow->green->cyan->blue->magenta).
#define RAINBOW_N 12
static const uint16_t RAINBOW_LUT[RAINBOW_N] = {
    0xF800, 0xFC00, 0xFFE0, 0x87E0, 0x07E0, 0x07F0,
    0x07FF, 0x041F, 0x001F, 0x781F, 0xF81F, 0xF810,
};
#define COMET_BRIGHT 0xFFFF
#define COMET_DIM    0x0841
#define MARCH_A      0xF81F   // magenta
#define MARCH_B      0x07FF   // cyan
#define MARCH_DASH   2

static int wrap(int v, int n) { return ((v % n) + n) % n; }

void home_ui_init(home_ui_t *h, int rows) {
    h->n_files = 0; h->sel = 0; h->top = 0; h->rows = rows;
    h->border = BORDER_RAINBOW;
}

int home_ui_total(const home_ui_t *h) {
    return HOME_PINNED_COUNT + (int)h->n_files;
}

static void fix_window(home_ui_t *h) {
    int total = home_ui_total(h);
    int maxtop = total - h->rows; if (maxtop < 0) maxtop = 0;
    if (h->sel < h->top)               h->top = h->sel;
    else if (h->sel >= h->top + h->rows) h->top = h->sel - h->rows + 1;
    if (h->top > maxtop) h->top = maxtop;
    if (h->top < 0)      h->top = 0;
}

void home_ui_set_count(home_ui_t *h, uint32_t n_files) {
    h->n_files = n_files;
    int total = home_ui_total(h);
    if (h->sel >= total) h->sel = total - 1;
    if (h->sel < 0)      h->sel = 0;
    fix_window(h);
}

void home_ui_move(home_ui_t *h, int delta) {
    int total = home_ui_total(h);
    h->sel = wrap(h->sel + delta, total);
    fix_window(h);
}

void home_ui_border_step(home_ui_t *h, int dir) {
    h->border = wrap(h->border + dir, BORDER_COUNT);
}

home_kind_t home_ui_kind(const home_ui_t *h, int idx) {
    (void)h;
    if (idx == 0) return HOME_KIND_GUIDE;
    if (idx == 1) return HOME_KIND_KARAOKE;
    return HOME_KIND_MOVIE;
}

int home_ui_movie_index(const home_ui_t *h, int idx) {
    (void)h;
    return idx >= HOME_PINNED_COUNT ? idx - HOME_PINNED_COUNT : -1;
}

uint16_t home_ui_border_color(int style, int cell, int n_cells, int phase) {
    switch (style) {
    case BORDER_HUE:
        return RAINBOW_LUT[wrap(phase, RAINBOW_N)];
    case BORDER_COMET:
        return wrap(cell - phase, n_cells) == 0 ? COMET_BRIGHT : COMET_DIM;
    case BORDER_MARCH:
        return (((cell + phase) / MARCH_DASH) & 1) ? MARCH_A : MARCH_B;
    case BORDER_RAINBOW:
    default:
        return RAINBOW_LUT[wrap(cell + phase, RAINBOW_N)];
    }
}
```

- [ ] **Step 5: Write `tests/host/home_ui_harness.c`**

```c
// Host harness for home_ui: dispatches subcommands, prints results.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "player/home_ui.h"

static void presses(home_ui_t *h, int down) {
    for (int i = 0; i < down; i++) home_ui_move(h, +1);
}

int main(int argc, char **argv) {
    const char *cmd = argv[1];
    if (!strcmp(cmd, "total")) {
        home_ui_t h; home_ui_init(&h, 8);
        home_ui_set_count(&h, (uint32_t)atoi(argv[2]));
        printf("%d\n", home_ui_total(&h));
    } else if (!strcmp(cmd, "kind")) {            // kind nfiles rows down
        home_ui_t h; home_ui_init(&h, atoi(argv[3]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[2]));
        presses(&h, atoi(argv[4]));
        printf("%d %d\n", home_ui_kind(&h, h.sel),
               home_ui_movie_index(&h, h.sel));
    } else if (!strcmp(cmd, "move")) {            // move rows nfiles d1 d2 ...
        home_ui_t h; home_ui_init(&h, atoi(argv[2]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[3]));
        for (int i = 4; i < argc; i++) home_ui_move(&h, atoi(argv[i]));
        printf("%d %d\n", h.sel, h.top);
    } else if (!strcmp(cmd, "clamp")) {           // clamp rows nfiles down newcnt
        home_ui_t h; home_ui_init(&h, atoi(argv[2]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[3]));
        presses(&h, atoi(argv[4]));
        home_ui_set_count(&h, (uint32_t)atoi(argv[5]));
        printf("%d %d\n", h.sel, h.top);
    } else if (!strcmp(cmd, "border")) {          // border style ncells phase cell
        printf("%04x\n", home_ui_border_color(atoi(argv[2]), atoi(argv[5]),
                                              atoi(argv[3]), atoi(argv[4])));
    } else if (!strcmp(cmd, "borderrow")) {       // borderrow style ncells phase
        int style = atoi(argv[2]), n = atoi(argv[3]), phase = atoi(argv[4]);
        for (int c = 0; c < n; c++)
            printf("%04x ", home_ui_border_color(style, c, n, phase));
        printf("\n");
    } else if (!strcmp(cmd, "bstep")) {           // bstep dir count
        home_ui_t h; home_ui_init(&h, 8);
        for (int i = 0; i < atoi(argv[3]); i++) home_ui_border_step(&h, atoi(argv[2]));
        printf("%d\n", h.border);
    }
    return 0;
}
```

- [ ] **Step 6: Run tests to verify they pass**

Run: `python -m pytest tests/test_home_ui.py -q`
Expected: PASS (`test_total`, `test_kind`).

- [ ] **Step 7: Commit**

```bash
git add src/player/home_ui.h src/player/home_ui.c tests/host/home_ui_harness.c tests/test_home_ui.py
git commit -m "feat(home_ui): pure entry model + border palette (host-tested)"
```

---

## Task 3: home_ui — selection move & scroll window

**Files:**
- Test: `tests/test_home_ui.py` (add tests; implementation already present from Task 2)

- [ ] **Step 1: Add failing tests** to `tests/test_home_ui.py`

```python
# move: "move <rows> <nfiles> <deltas...>" -> "<sel> <top>"
def test_move_within_viewport(harness):
    # 8 rows, 3 files (total 5): all fit, top stays 0.
    assert run(harness, "move", 8, 3, 1, 1) == ["2", "0"]

def test_move_scrolls(harness):
    # 4 rows, 10 files (total 12). Move down 5 -> sel 5; window follows so
    # sel is the bottom visible row: top = 5-4+1 = 2.
    assert run(harness, "move", 4, 10, 1, 1, 1, 1, 1) == ["5", "2"]

def test_move_wraps_up_from_top(harness):
    # 4 rows, 10 files (total 12). One Up from sel 0 -> wrap to sel 11; the
    # window jumps to the bottom: top = 12-4 = 8.
    assert run(harness, "move", 4, 10, -1) == ["11", "8"]

def test_move_wraps_down_from_bottom(harness):
    # go to last (11) then one more Down -> wrap to 0, top resets to 0.
    assert run(harness, "move", 4, 10, 1,1,1,1,1,1,1,1,1,1,1, 1) == ["0", "0"]
```

- [ ] **Step 2: Run to verify they pass** (logic implemented in Task 2)

Run: `python -m pytest tests/test_home_ui.py -k move -q`
Expected: PASS. If any fail, fix `fix_window`/`home_ui_move` in `src/player/home_ui.c` until green.

- [ ] **Step 3: Commit**

```bash
git add tests/test_home_ui.py
git commit -m "test(home_ui): selection move + scroll window"
```

---

## Task 4: home_ui — list-change clamp

**Files:**
- Test: `tests/test_home_ui.py`

- [ ] **Step 1: Add failing tests**

```python
# clamp: "clamp <rows> <nfiles> <down> <newcount>" -> "<sel> <top>"
def test_clamp_shrink_below_cursor(harness):
    # 4 rows, 10 files, move to sel 9, then drive removed -> 0 files (total 2):
    # sel clamps to 1, top to 0.
    assert run(harness, "clamp", 4, 10, 9, 0) == ["1", "0"]

def test_clamp_keeps_valid_selection(harness):
    # 8 rows, 10 files, sel 3, list grows to 20 files: sel unchanged, top 0.
    assert run(harness, "clamp", 8, 10, 3, 20) == ["3", "0"]
```

- [ ] **Step 2: Run to verify they pass**

Run: `python -m pytest tests/test_home_ui.py -k clamp -q`
Expected: PASS (Task 2's `home_ui_set_count` already clamps). Fix if red.

- [ ] **Step 3: Commit**

```bash
git add tests/test_home_ui.py
git commit -m "test(home_ui): list-change clamp"
```

---

## Task 5: home_ui — border palette behavior

**Files:**
- Test: `tests/test_home_ui.py`

- [ ] **Step 1: Add failing tests**

```python
def test_border_style_wraps(harness):
    # bstep: "bstep <dir> <count>" -> final style index (0..3)
    assert run(harness, "bstep", 1, 0) == ["0"]   # default RAINBOW
    assert run(harness, "bstep", 1, 5) == ["1"]   # 5 forward of 4 styles -> 1
    assert run(harness, "bstep", -1, 1) == ["3"]  # one back from 0 -> 3

def test_border_rainbow_flows(harness):
    # color(cell,phase) = LUT[(cell+phase)%12]; adjacent cells differ, and
    # advancing phase by 1 equals shifting cells by 1.
    c00 = run(harness, "border", 0, 12, 0, 0)
    c10 = run(harness, "border", 0, 12, 0, 1)
    c01 = run(harness, "border", 0, 12, 1, 0)
    assert c00 != c10            # adjacent cells differ
    assert c10 == c01            # phase+1 == cell+1

def test_border_hue_uniform(harness):
    # single-hue: every cell the same color for a given phase.
    row = run(harness, "borderrow", 1, 6, 3)
    assert len(set(row)) == 1

def test_border_comet_single_bright(harness):
    # exactly one bright cell, at index phase % n_cells.
    row = run(harness, "borderrow", 2, 6, 2)
    assert row.count("ffff") == 1
    assert row.index("ffff") == 2

def test_border_march_alternates(harness):
    # dashes of width 2 alternate between two colors.
    row = run(harness, "borderrow", 3, 8, 0)
    assert row[0] == row[1] != row[2]      # group [0,1] != group [2,3]
    assert row[2] == row[3]
```

- [ ] **Step 2: Run to verify they pass** (logic implemented in Task 2)

Run: `python -m pytest tests/test_home_ui.py -k border -q`
Expected: PASS. Fix `home_ui_border_color` if red.

- [ ] **Step 3: Commit**

```bash
git add tests/test_home_ui.py
git commit -m "test(home_ui): border palette flow/hue/comet/march"
```

---

## Task 6: source protocol — playlist publish + SRC_HOME

**Files:**
- Modify: `src/stream/source.h`

- [ ] **Step 1: Extend the state enum and control block** in `src/stream/source.h`.

Change the state enum:

```c
typedef enum { SRC_NO_MEDIA = 0, SRC_STREAMING = 1, SRC_HOME = 2 } source_state_t;
```

Add these fields to `source_ctrl_t` (after `cur_name[64]`), with a doc comment:

```c
    // ---- Home-screen browser (consumer reads list, requests a file) ----
    // The producer publishes the sorted playlist after each scan: it writes
    // list_names/list_count, then bumps list_gen (visibility: names complete
    // before the gen the consumer keys off). At SRC_HOME the producer idles
    // (media present, list published) until the consumer requests a file.
    volatile uint32_t list_gen;                 // producer: ++ on every (re)scan
    volatile uint32_t list_count;               // producer: published name count
    volatile char     list_names[32][64];       // producer: sorted file names
    volatile uint32_t play_req;                 // consumer: ++ to start playback
    volatile int      play_idx;                 // consumer: file index to play
    volatile uint32_t home_req;                 // consumer: ++ to stop -> SRC_HOME
```

(The `[32][64]` dims match `MAX_FILES`/`NAME_MAX_LEN` in `source_usb.c`; they are
literals here because `source.h` has no access to those defines.)

- [ ] **Step 2: Verify it compiles as part of the firmware build**

Run the project's configured build (see `docs/` / memory `freewili-dev-workflow`); expected: compiles. No behavior change yet (fields unused).

- [ ] **Step 3: Commit**

```bash
git add src/stream/source.h
git commit -m "feat(source): playlist-publish + play/home request fields, SRC_HOME"
```

---

## Task 7: codec — Speaker/Headphone output routing

**Files:**
- Modify: `src/audio/codec_nau88c10.h`, `src/audio/codec_nau88c10.c`

- [ ] **Step 1: Declare the API** in `src/audio/codec_nau88c10.h` (before `#endif`):

```c
// Audio output destination. SPEAKER is the init default (mono speaker out).
typedef enum { CODEC_OUT_SPEAKER = 0, CODEC_OUT_HEADPHONE = 1 } codec_out_t;

// Route the DAC to the speaker or the headphone/line output by reprogramming
// the NAU88C10 output mixer/enables. Safe to call during playback. If headphone
// is not physically wired this still updates the codec state (the UI reflects
// it); see plan Task 13 for on-device validation.
void codec_nau88c10_set_output(codec_out_t out);
```

- [ ] **Step 2: Implement** in `src/audio/codec_nau88c10.c`.

Find the register writes in `codec_nau88c10_init` that enable the speaker output
(the SPKMIX / speaker-enable + MONO/output-enable registers — the "mono speaker
out" block). Factor the speaker-enable path and add a headphone path. Concretely,
add at the bottom of the file (adjust register addresses/bits to the datasheet
values already used in `init`; the names below are the NAU88C10 fields):

```c
void codec_nau88c10_set_output(codec_out_t out) {
    // Reg 0x32 (SPKMIX) / Reg 0x36 (HPMIX): route DAC to the chosen mixer.
    // Reg 0x03 (POWER MANAGEMENT 3): enable SPKOUT (bits for SPKP/SPKN) for
    // speaker, or NSPK off + enable MOUT/HP for headphone.
    if (out == CODEC_OUT_SPEAKER) {
        // mirror the init's working "mono speaker out" enables
        codec_write(0x36, 0x000);     // HPMIX off
        codec_write(0x32, 0x001);     // SPKMIX <- DAC
        codec_write(0x03, SPK_ENABLE_BITS);
    } else {
        codec_write(0x32, 0x000);     // SPKMIX off
        codec_write(0x36, 0x001);     // HPMIX <- DAC
        codec_write(0x03, HP_ENABLE_BITS);
    }
}
```

Use the same `codec_write` helper and the actual enable-bit constants from
`codec_nau88c10_init` (extract `SPK_ENABLE_BITS` from the value `init` writes to
reg 0x03; define `HP_ENABLE_BITS` as the headphone-driver enable per datasheet).
Have `init` call `codec_nau88c10_set_output(CODEC_OUT_SPEAKER)` for its output
block so the two stay in sync (DRY).

- [ ] **Step 3: Verify it compiles** with the firmware build. Expected: compiles.

- [ ] **Step 4: Commit**

```bash
git add src/audio/codec_nau88c10.h src/audio/codec_nau88c10.c
git commit -m "feat(codec): speaker/headphone output routing"
```

(Routing correctness is validated on hardware in Task 13.)

---

## Task 8: player — extract global command handler (adds SLEEP)

**Files:**
- Modify: `src/player/player.c`, `src/player/player.h`

- [ ] **Step 1: Add audio-destination state + a shared handler.** In `src/player/player.c`, add includes/state near the volume state (after `static bool user_mute;`):

```c
#include "audio/codec_nau88c10.h"
static codec_out_t audio_out = CODEC_OUT_SPEAKER;   // SLEEP toggles speaker/hp
```

- [ ] **Step 2: Convert `handle_stationary` into a public `player_global_cmd`** that also handles SLEEP. Rename the function and add the SLEEP case:

```c
// Volume/mute/output/audio-dest: legal in every context (playing, paused,
// buffering, home). Returns true if the event was consumed. Shared by the
// playback loops and the home screen.
bool player_global_cmd(ir_cmd_t c, bool is_repeat) {
    if (is_repeat && (c == IR_CMD_VOL_UP || c == IR_CMD_VOL_DOWN) &&
        !time_reached(vol_step_gate))
        return true;
    switch (c) {
    /* ... existing VOL_UP / VOL_DOWN / MUTE / OUTPUT cases unchanged ... */
    case IR_CMD_SLEEP:
        if (is_repeat) return true;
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
```

Keep the existing cases verbatim. Replace every internal call to
`handle_stationary(...)` in `player.c` with `player_global_cmd(...)`.

- [ ] **Step 3: Declare it** in `src/player/player.h` (before `#endif`):

```c
#include "input/ir_roku.h"
#include <stdbool.h>
// Handle volume/mute/output/audio-destination commands (context-independent).
// Returns true if the command was one of them. Shared with the home screen.
bool player_global_cmd(ir_cmd_t c, bool is_repeat);
```

- [ ] **Step 4: Verify it compiles** with the firmware build. Expected: compiles; behavior unchanged except SLEEP now toggles audio dest (inert until its IR code is captured).

- [ ] **Step 5: Commit**

```bash
git add src/player/player.c src/player/player.h
git commit -m "refactor(player): shared global cmd handler + SLEEP audio-dest"
```

---

## Task 9: home.c — render + input loop (the home screen)

**Files:**
- Create: `src/player/home.h`, `src/player/home.c`

- [ ] **Step 1: Write `src/player/home.h`**

```c
// src/player/home.h — home screen / file browser entry point (core 0). Renders
// to the active sinks (LCD + DVI), runs the IR input loop, and returns the movie
// file index the user chose to play. Button Guide and Karaoke screens are handled
// internally (they return to the browser). Reads the published playlist from
// g_source; never returns until a movie is selected.
#ifndef HOME_H
#define HOME_H
int home_run(void);   // returns selected movie file index (0-based into g_source.list_names)
#endif
```

- [ ] **Step 2: Write `src/player/home.c`**

```c
// src/player/home.c — home screen glue. Pure layout/selection/border math lives
// in home_ui.c; this draws it on the LCD (st7796, big-endian) and the DVI video
// region (dvi_osd, native-endian) per out_mode, and runs the IR loop. Border is
// drawn as color-cycling perimeter cells; only the border repaints per tick.
#include "player/home.h"
#include "player/home_ui.h"
#include "player/player.h"
#include "player/out_mode.h"
#include "stream/source.h"
#include "display/st7796.h"
#include "display/hstx_dvi.h"
#include "display/dvi_osd.h"
#include "input/ir_nec.h"
#include "input/ir_roku.h"
#include "platform/board.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include <string.h>
#include <stdio.h>

#define HOME_ROWS      8
#define BORDER_T       6           // border thickness (px)
#define ANIM_MS        80          // border animation tick
#define ROW_H          26          // list row pitch (px) on the LCD
#define LIST_X         16
#define LIST_Y0        58          // first row baseline area
#define TITLE_SCALE    2
#define ROW_SCALE      2

extern out_mode_t player_out_mode(void);   // see Task 10 (exposes out_mode)

static int s_border = BORDER_RAINBOW;       // persists across HOME visits

static uint16_t be(uint16_t native) { return (uint16_t)((native >> 8) | (native << 8)); }

// One row's display text into buf (uppercased, ".fwmv" stripped, truncated).
static void entry_text(const home_ui_t *ui, int idx, char *buf, int cap) {
    if (idx == 0) { snprintf(buf, cap, "> BUTTON GUIDE"); return; }
    if (idx == 1) { snprintf(buf, cap, "> KARAOKE MODE"); return; }
    int fi = home_ui_movie_index(ui, idx);
    char name[64];
    snprintf(name, sizeof name, "%s", (const char *)g_source.list_names[fi]);
    size_t n = strlen(name);
    if (n > 5 && strcasecmp(name + n - 5, ".fwmv") == 0) name[n - 5] = 0;
    for (char *p = name; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
    snprintf(buf, cap, "%s", name);
}

// ---- border: walk the perimeter in BORDER_T-sized cells, color each ----
static void draw_border(const home_ui_t *ui, int phase) {
    int lcd = out_mode_lcd_active(player_out_mode());
    int dvi = out_mode_dvi_active(player_out_mode());
    uint16_t *db = hstx_dvi_region_base();
    int dstride = hstx_dvi_video_stride();
    int dW = HSTX_VID_W_MAX, dH = HSTX_VID_H_MAX;

    // cells per dimension on the LCD geometry (used for the palette index too)
    int cx = ST7796_W / BORDER_T, cy = ST7796_H / BORDER_T;
    int ncells = 2 * cx + 2 * cy;
    int cell = 0;
    // top edge L->R, right edge T->B, bottom edge R->L, left edge B->T
    for (int i = 0; i < cx; i++, cell++) {
        uint16_t c = home_ui_border_color(s_border, cell, ncells, phase);
        if (lcd) st7796_fill_rect(i*BORDER_T, 0, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   i*BORDER_T*dW/ST7796_W, 0, BORDER_T, BORDER_T, c);
    }
    for (int i = 0; i < cy; i++, cell++) {
        uint16_t c = home_ui_border_color(s_border, cell, ncells, phase);
        if (lcd) st7796_fill_rect(ST7796_W-BORDER_T, i*BORDER_T, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   dW-BORDER_T, i*BORDER_T*dH/ST7796_H, BORDER_T, BORDER_T, c);
    }
    for (int i = 0; i < cx; i++, cell++) {
        uint16_t c = home_ui_border_color(s_border, cell, ncells, phase);
        int x = (cx-1-i)*BORDER_T;
        if (lcd) st7796_fill_rect(x, ST7796_H-BORDER_T, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   x*dW/ST7796_W, dH-BORDER_T, BORDER_T, BORDER_T, c);
    }
    for (int i = 0; i < cy; i++, cell++) {
        uint16_t c = home_ui_border_color(s_border, cell, ncells, phase);
        int y = (cy-1-i)*BORDER_T;
        if (lcd) st7796_fill_rect(0, y, BORDER_T, BORDER_T, be(c));
        if (dvi) dvi_osd_fill_rect(db, dstride, dW, dH,
                                   0, y*dH/ST7796_H, BORDER_T, BORDER_T, c);
    }
}

// draw both sinks: clear interior, title, accent rule, list rows, scroll hint
static void draw_screen(const home_ui_t *ui) {
    int lcd = out_mode_lcd_active(player_out_mode());
    int dvi = out_mode_dvi_active(player_out_mode());
    uint16_t *db = hstx_dvi_region_base();
    int ds = hstx_dvi_video_stride();
    int dW = HSTX_VID_W_MAX, dH = HSTX_VID_H_MAX;

    // interior background (inside the border)
    if (lcd) st7796_fill_rect(BORDER_T, BORDER_T, ST7796_W-2*BORDER_T,
                              ST7796_H-2*BORDER_T, be(0x0000));
    if (dvi) dvi_osd_fill_rect(db, ds, dW, dH, BORDER_T, BORDER_T,
                               dW-2*BORDER_T, dH-2*BORDER_T, 0x0000);

    // title + accent rule
    if (lcd) {
        st7796_draw_text(LIST_X, 16, TITLE_SCALE, be(0xFFFF), be(0x0000),
                         "THE WILI PLAYER");
        st7796_fill_rect(LIST_X, 44, ST7796_W-2*LIST_X, 2, be(0x2104));
    }
    if (dvi) {
        dvi_osd_text(db, ds, dW, dH, LIST_X, 14, TITLE_SCALE, 0xFFFF, 0x0000,
                     "THE WILI PLAYER");
        dvi_osd_fill_rect(db, ds, dW, dH, LIST_X, 40, dW-2*LIST_X, 2, 0x2104);
    }

    // list rows
    int total = home_ui_total(ui);
    char buf[40];
    for (int r = 0; r < ui->rows; r++) {
        int idx = ui->top + r;
        if (idx >= total) break;
        entry_text(ui, idx, buf, sizeof buf);
        int y = LIST_Y0 + r * ROW_H;
        bool selrow = (idx == ui->sel);
        uint16_t fg = selrow ? 0x0000 : 0x9CD3;
        uint16_t bg = selrow ? 0x07FF : 0x0000;     // cyan highlight
        if (lcd) {
            if (selrow) st7796_fill_rect(LIST_X-6, y-3, ST7796_W-2*LIST_X+12,
                                         ROW_H-4, be(bg));
            st7796_draw_text(LIST_X, y, ROW_SCALE, be(fg), be(bg), buf);
        }
        if (dvi) {
            int dy = LIST_Y0 + r * ROW_H;
            if (dy + 16 < dH - BORDER_T) {
                if (selrow) dvi_osd_fill_rect(db, ds, dW, dH, LIST_X-6, dy-3,
                                              dW-2*LIST_X+12, ROW_H-4, bg);
                dvi_osd_text(db, ds, dW, dH, LIST_X, dy, ROW_SCALE, fg, bg, buf);
            }
        }
    }

    // empty playlist hint
    if (g_source.list_count == 0) {
        if (lcd) st7796_draw_text(LIST_X, LIST_Y0 + 2*ROW_H, ROW_SCALE,
                                  be(0xFD20), be(0x0000), "INSERT USB DRIVE");
        if (dvi) dvi_osd_text(db, ds, dW, dH, LIST_X, LIST_Y0 + 2*ROW_H,
                              ROW_SCALE, 0xFD20, 0x0000, "INSERT USB DRIVE");
    }

    // scroll indicator
    if (total > ui->rows) {
        char sc[16];
        snprintf(sc, sizeof sc, "%d/%d", ui->sel + 1, total);
        if (lcd) st7796_draw_text(ST7796_W-90, ST7796_H-26, 1, be(0x6B4D),
                                  be(0x0000), sc);
        if (dvi) dvi_osd_text(db, ds, dW, dH, dW-90, dH-22, 1, 0x6B4D, 0x0000, sc);
    }
}

// a simple full-screen text page (Button Guide / Karaoke) until BACK/HOME
static void text_page(const char *const *lines, int nlines) {
    int phase = 0;
    home_ui_t dummy; home_ui_init(&dummy, HOME_ROWS);   // border only
    absolute_time_t next = get_absolute_time();
    bool redraw = true;
    for (;;) {
        if (redraw) {
            int lcd = out_mode_lcd_active(player_out_mode());
            int dvi = out_mode_dvi_active(player_out_mode());
            uint16_t *db = hstx_dvi_region_base();
            int ds = hstx_dvi_video_stride();
            if (lcd) st7796_fill_rect(BORDER_T, BORDER_T, ST7796_W-2*BORDER_T,
                                      ST7796_H-2*BORDER_T, be(0x0000));
            if (dvi) dvi_osd_fill_rect(db, ds, HSTX_VID_W_MAX, HSTX_VID_H_MAX,
                                       BORDER_T, BORDER_T, HSTX_VID_W_MAX-2*BORDER_T,
                                       HSTX_VID_H_MAX-2*BORDER_T, 0x0000);
            for (int i = 0; i < nlines; i++) {
                int y = 22 + i * 22;
                if (lcd) st7796_draw_text(LIST_X, y, 1, be(0xFFFF), be(0x0000), lines[i]);
                if (dvi) dvi_osd_text(db, ds, HSTX_VID_W_MAX, HSTX_VID_H_MAX,
                                      LIST_X, y, 1, 0xFFFF, 0x0000, lines[i]);
            }
            redraw = false;
        }
        if (time_reached(next)) { draw_border(&dummy, ++phase); next = make_timeout_time_ms(ANIM_MS); }
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (player_global_cmd(c, ev.repeat)) { redraw = true; continue; }
            if (ev.repeat) continue;
            if (c == IR_CMD_BACK || c == IR_CMD_HOME) return;
        }
        tight_loop_contents();
    }
}

static void show_guide(void) {
    static const char *const L[] = {
        "BUTTON GUIDE",
        "",
        "UP / DOWN     MOVE SELECTION",
        "LEFT / RIGHT  BORDER ANIMATION",
        "OK / PLAY     SELECT / PLAY-PAUSE",
        "HOME / BACK   HOME SCREEN",
        "FWD / REW     SEEK +/- 10S",
        "VOL +/- MUTE  VOLUME",
        "STAR (*)      VIDEO OUTPUT",
        "SLEEP         AUDIO: SPK / HP",
        "POWER         SCREEN ON/OFF",
        "",
        "PRESS BACK OR HOME TO RETURN",
    };
    text_page(L, (int)(sizeof L / sizeof L[0]));
}

static void show_karaoke(void) {
    static const char *const L[] = {
        "KARAOKE MODE", "", "COMING SOON", "",
        "PRESS BACK OR HOME TO RETURN",
    };
    text_page(L, (int)(sizeof L / sizeof L[0]));
}

int home_run(void) {
    // home geometry: full LCD; DVI region at its max (centered by hstx).
    osd_geometry_for_home();          // see Task 10 helper (sets bars + dvi geo)
    home_ui_t ui; home_ui_init(&ui, HOME_ROWS);
    ui.border = s_border;
    home_ui_set_count(&ui, g_source.list_count);
    uint32_t seen_gen = g_source.list_gen;
    int phase = 0;
    bool redraw = true;
    absolute_time_t next = get_absolute_time();
    board_backlight_set(255);
    for (;;) {
        if (g_source.list_gen != seen_gen) {          // hotplug refresh
            seen_gen = g_source.list_gen;
            home_ui_set_count(&ui, g_source.list_count);
            redraw = true;
        }
        if (redraw) { draw_screen(&ui); redraw = false; }
        if (time_reached(next)) { draw_border(&ui, ++phase); next = make_timeout_time_ms(ANIM_MS); }
        ir_nec_event_t ev;
        while (ir_poll(&ev)) {
            ir_cmd_t c = ir_roku_map(ev.code);
            if (player_global_cmd(c, ev.repeat)) { redraw = true; continue; }
            if (ev.repeat) continue;
            switch (c) {
            case IR_CMD_UP:   home_ui_move(&ui, -1); redraw = true; break;
            case IR_CMD_DOWN: home_ui_move(&ui, +1); redraw = true; break;
            case IR_CMD_PREV: home_ui_border_step(&ui, -1); s_border = ui.border; break; // LEFT
            case IR_CMD_NEXT: home_ui_border_step(&ui, +1); s_border = ui.border; break; // RIGHT
            case IR_CMD_PLAYPAUSE: {
                home_kind_t k = home_ui_kind(&ui, ui.sel);
                if (k == HOME_KIND_GUIDE)        { show_guide();   redraw = true; }
                else if (k == HOME_KIND_KARAOKE) { show_karaoke(); redraw = true; }
                else if (g_source.list_count > 0) return home_ui_movie_index(&ui, ui.sel);
                break;
            }
            default: break;
            }
        }
        tight_loop_contents();
    }
}
```

- [ ] **Step 3: Note the two helpers it depends on** — `player_out_mode()` and
`osd_geometry_for_home()` are added in Task 10. This file will not link until
Task 10 + Task 11 are done; that is expected (it is committed together-ready).

- [ ] **Step 4: Commit**

```bash
git add src/player/home.h src/player/home.c
git commit -m "feat(home): render home/guide/karaoke + input loop"
```

---

## Task 10: player — boot into home, return on HOME/BACK

**Files:**
- Modify: `src/player/player.c`, `src/player/osd.h`, `src/player/osd.c`

- [ ] **Step 1: Expose out_mode + a home geometry helper.** In `src/player/player.c` add:

```c
out_mode_t player_out_mode(void) { return out_mode; }
```

and declare it in `src/player/player.h`:

```c
#include "player/out_mode.h"
out_mode_t player_out_mode(void);
```

Add `osd_geometry_for_home()` to `src/player/osd.c` (and declare in `osd.h`):

```c
// Home screen uses the whole display: LCD 480x320, DVI region at its max.
void osd_geometry_for_home(void) {
    st7796_bars_invalidate();
    hstx_dvi_set_geometry(HSTX_VID_W_MAX, HSTX_VID_H_MAX);
    osd_set_geometry(ST7796_W, ST7796_H);
}
```

(`osd.c` already includes the needed headers.) Declaration in `osd.h`:

```c
void osd_geometry_for_home(void);
```

- [ ] **Step 2: Add a CTL_HOME control result** and handle HOME/BACK in the
playback loops. In `src/player/player.c`:

In the `ctl_t` enum add `CTL_HOME`:

```c
typedef enum { CTL_NONE, CTL_NEXT, CTL_PREV, CTL_SEEK_FWD, CTL_SEEK_BACK,
               CTL_ABORT, CTL_HOME } ctl_t;
```

In `poll_controls`, add to the `switch (c)` (before `default:`):

```c
        case IR_CMD_HOME:
        case IR_CMD_BACK:
            return CTL_HOME;
```

In `do_pause`'s key handling, treat HOME/BACK like a return: when received, end
the pause and signal home. Simplest: in the non-dark `else if` chain add

```c
            } else if (c == IR_CMD_HOME || c == IR_CMD_BACK) {
                stay = false; go_home = true;   // new local bool, default false
```

and after the loop, if `go_home`, set the abort path so `do_pause` returns a
"go home" signal. To keep the signature simple, make `do_pause` return an int:
`-1` died, `0` resumed, `1` go-home; update its callers in `poll_controls`:

```c
        case IR_CMD_PLAYPAUSE:
        case IR_CMD_POWER: {
            int pr = do_pause(has_audio, c == IR_CMD_POWER, hdr, vframe);
            if (pr < 0) return CTL_ABORT;
            if (pr == 1) return CTL_HOME;
            *pace_next = get_absolute_time();
            break;
        }
```

(Adjust `do_pause` to `static int do_pause(...)` returning those codes.)

- [ ] **Step 3: Route CTL_HOME to the producer.** In `play_file`, wherever
`poll_controls` is checked, add:

```c
        if (ctl == CTL_HOME)  { audio_stop(); return PLAY_HOME; }
```

Add `PLAY_HOME` to the `play_result_t` enum:

```c
typedef enum { PLAY_END, PLAY_ABORT, PLAY_ERR, PLAY_NEXT, PLAY_PREV, PLAY_HOME } play_result_t;
```

- [ ] **Step 4: Restructure `player_loop`** to boot into home and run a playback
session until home is requested. Replace the body of `player_loop` with:

```c
__attribute__((noreturn)) void player_loop(void) {
    acked_gen = g_source.req_gen;
    g_source.ack_gen = acked_gen;
    for (;;) {
        // ---- HOME ----
        audio_stop();
        if (g_source.req_gen != acked_gen) {      // ack any pending abort first
            acked_gen = g_source.req_gen; __dmb(); g_source.ack_gen = acked_gen;
        }
        int movie = home_run();                   // blocks until a movie is chosen

        // ---- request playback of `movie`, then consume until HOME/abort ----
        g_source.play_idx = movie; __dmb();
        g_source.home_req = g_source.home_req;    // (no-op; clarity)
        g_source.play_req++;
        // wait for the producer to start a session (req_gen bumps via begin)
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
            if (g_source.state != SRC_STREAMING ||
                sring_avail() < FWMV_HEADER_SIZE) {
                // no data flowing (unplug / producer idle) -> back to home
                if (g_source.state == SRC_NO_MEDIA || g_source.state == SRC_HOME) {
                    go_home = true; break;
                }
                sleep_ms(20);
                continue;
            }
            play_result_t r = play_file();
            if (r == PLAY_HOME) {
                g_source.home_req++;              // tell producer to idle at home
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
```

Remove the now-unused `show_wait_screen` (the home screen replaces the wait
screen) or leave it unreferenced; delete its calls. Keep `#include "player/home.h"`
at the top.

- [ ] **Step 5: Verify it compiles** with the firmware build. Expected: compiles
once Task 11 adds the sources to CMake. Fix any signature mismatches surfaced
(e.g. `do_pause` callers).

- [ ] **Step 6: Commit**

```bash
git add src/player/player.c src/player/player.h src/player/osd.c src/player/osd.h
git commit -m "feat(player): boot into home screen; HOME/BACK return to it"
```

---

## Task 11: build — compile the new modules

**Files:**
- Modify: `CMakeLists.txt`

- [ ] **Step 1: Add the sources.** Find the player target's source list in
`CMakeLists.txt` (where `src/player/player.c` and `src/player/osd.c` are listed)
and add:

```cmake
    src/player/home_ui.c
    src/player/home.c
```

- [ ] **Step 2: Build the firmware.** Run the configured build (memory:
`freewili-dev-workflow`). Expected: links cleanly; produces the UF2/ELF.

- [ ] **Step 3: Run the full host test suite** to confirm nothing regressed:

Run: `python -m pytest -q`
Expected: PASS (all existing + new `test_home_ui.py`, `test_ir_roku.py`).

- [ ] **Step 4: Commit**

```bash
git add CMakeLists.txt
git commit -m "build: compile home_ui + home into the player"
```

---

## Task 12: producer — publish playlist, idle at home, honor play/home

**Files:**
- Modify: `src/stream/source_usb.c`
- Modify: `src/stream/source_flash.c`

- [ ] **Step 1: Publish the playlist after each scan** (`source_usb.c`). Add a
helper and call it where `scan_drive()`/`sort_files()` complete:

```c
static void publish_list(void) {
    for (int i = 0; i < n_files; i++)
        snprintf((char *)g_source.list_names[i], NAME_MAX_LEN, "%s", file_names[i]);
    g_source.list_count = (uint32_t)n_files;
    __dmb();
    g_source.list_gen++;             // names complete before the gen bump
}
```

When no media / scan finds nothing, publish an empty list (`n_files == 0` already)
and bump `list_gen` so the consumer refreshes to `INSERT USB DRIVE`.

- [ ] **Step 2: Idle at SRC_HOME instead of auto-streaming.** In `source_run`,
after a successful scan + `publish_list()`, replace the immediate
`source_begin_session()` + stream-file-0 sequence with: set `state = SRC_HOME`
and an idle loop that pumps USB and waits for a `play_req` (or unplug):

```c
        publish_list();
        if (!n_files) { clear_name(); continue; }   // stay NO_MEDIA-ish; list empty
        g_source.state = SRC_HOME;

        // idle at home until the consumer requests a file (or the drive leaves)
        uint32_t play_seen = g_source.play_req;
        while (usb_msc_ready() && g_source.play_req == play_seen) {
            usb_msc_task();
        }
        if (!usb_msc_ready()) { clear_name(); source_abort_session(); was_ready=false; continue; }
        play_seen = g_source.play_req;

        int i = g_source.play_idx;
        if (i < 0 || i >= n_files) i = 0;
        skip_seen = g_source.skip_req;
        prev_seen = g_source.prev_req;
        uint32_t home_seen = g_source.home_req;
        source_begin_session();
        publish_name(i);
        bool responsive = true;                 // first file after a pick: start fast
        while (usb_msc_ready()) {
            if (!stream_file(i, responsive)) break;
            responsive = false;
            if (g_source.home_req != home_seen) break;   // user pressed HOME
            bool resync = false;
            if (g_source.skip_req != skip_seen) { skip_seen = g_source.skip_req; resync=true; i=(i+1)%n_files; }
            else if (g_source.prev_req != prev_seen) { prev_seen = g_source.prev_req; resync=true; i=(i+n_files-1)%n_files; }
            else { i = (i+1)%n_files; }
            publish_name(i);
            if (resync) { responsive=true; source_abort_session(); source_begin_session(); }
        }
        clear_name();
        source_abort_session();
        was_ready = false;
```

(Integrate with the existing `source_run` structure — this replaces the old
"begin session + while(ready) stream" block; keep `usb_msc_init`, the ready-edge
detection, and the `scan_drive`/`sort_files` calls above it.)

- [ ] **Step 3: Honor HOME mid-stream.** In `stream_file`, the loop already bails
on `skip_req`/`prev_req` changes; add `home_req` to those checks so a HOME press
during playback stops delivery promptly. Where it tests skip/prev (two places):

```c
            if (g_source.skip_req != skip_seen ||
                g_source.prev_req != prev_seen ||
                g_source.home_req != home_seen2) { f_close(&f); return true; }
```

Capture `home_seen2 = g_source.home_req;` at `stream_file` entry (alongside the
seek re-sync), so it sees a change relative to stream start.

- [ ] **Step 4: Flash source parity** (`source_flash.c`). Publish its single
embedded file and wait for `play_req` before streaming, so the home screen works
in the flash build too:

```c
    // after determining the embedded file is present:
    snprintf((char *)g_source.list_names[0], 64, "%s", FLASH_MOVIE_NAME);
    g_source.list_count = 1;
    __dmb(); g_source.list_gen++;
    g_source.state = SRC_HOME;
    uint32_t play_seen = g_source.play_req;
    while (g_source.play_req == play_seen) tight_loop_contents();
    // then begin_session + stream the file as before, looping on home_req/EOF
```

Use the actual embedded-name constant from `source_flash.c`; if none exists, use
the literal `"MOVIE.FWMV"`. Keep the rest of the flash streaming logic intact.

- [ ] **Step 5: Build the firmware** (USB build, the default). Expected: compiles
and links.

- [ ] **Step 6: Commit**

```bash
git add src/stream/source_usb.c src/stream/source_flash.c
git commit -m "feat(source): publish playlist, idle at home, honor play/home"
```

---

## Task 13: On-device bring-up gates (with the bench IR sender)

**Files:** none (hardware validation); fixes land in the files above.

Use the bench FreeWili IR sender (memory: `freewili-ir-sender`) and RTT/SWD
(memory: `freewili-dev-workflow`); follow the beep + wait-for-OK signaling
(memory: `hardware-test-signaling`) before each interactive capture.

- [ ] **Gate A — capture the SLEEP code.** Press the remote's SLEEP button while
capturing NEC frames over RTT. Confirm the address is `0xC7EA`; read the 7-bit
command. Set `IR_ROKU_SLEEP` in `src/input/ir_roku.h` to the full 32-bit value
and add the case `case IR_ROKU_CMD7(IR_ROKU_SLEEP): return IR_CMD_SLEEP;` to
`ir_roku_map`. Add a host-test assertion in `tests/test_ir_roku.py`
(`maps(harness, [<code>]) == [SLEEP]`) and re-run `python -m pytest tests/test_ir_roku.py -q`.
Commit: `feat(ir): map captured SLEEP code`.

- [ ] **Gate B — boot + browse.** Power on with a drive of several `.fwmv` files.
Verify: lands on the home screen; title + animated border render; UP/DOWN move
the selection with correct scrolling; the `n/total` indicator is right.

- [ ] **Gate C — play + return.** OK on a movie starts it (correct file);
playback + audio normal; HOME and BACK each return to the home screen; selecting
another file plays it; end-of-file auto-advances through the playlist.

- [ ] **Gate D — guide + karaoke.** Open Button Guide (lists all buttons,
matches actual behavior) and Karaoke (COMING SOON); BACK/HOME return from each.

- [ ] **Gate E — border control + persistence.** LEFT/RIGHT rotate through all
four border styles; the chosen style persists across a HOME round-trip.

- [ ] **Gate F — hotplug.** Remove the drive at home → `INSERT USB DRIVE`
(pinned entries still selectable). Reinsert → list repopulates live. Remove
during playback → returns to home.

- [ ] **Gate G — output + audio.** STAR cycles BOTH/LCD/DVI and the home screen
renders correctly in each. SLEEP toggles `AUDIO: SPEAKER`/`AUDIO: HEADPHONE`
OSD; confirm the speaker path still works. If headphone is physically wired,
confirm audio moves; if not, record that routing is stubbed (Task 7 note).

- [ ] **Final commit** (any on-device fixes):

```bash
git add -A
git commit -m "fix(home): on-device bring-up adjustments"
```

---

## Notes for the implementer

- Build/flash/debug specifics (toolchain paths, no UART → use RTT/SWD,
  `-SourceFlash` flag, movie dir, probe-wedge recovery) are in the project memory
  `freewili-dev-workflow`. There is no host build of the firmware; device-side
  tasks verify by building + flashing.
- The dual-core handshake discipline is strict: always write payload
  (`list_names`, `play_idx`) **before** bumping the matching counter
  (`list_gen`, `play_req`), and `__dmb()` between. Mirrors the existing
  `start_target`/`files_done`/`seek` protocol in `source.h`.
- Keep SRAM in mind (memory: build runs tight; DVI height capped at 288). The
  home screen reuses existing buffers and the DVI region framebuffer — it adds no
  large static buffers. If the build overflows, shrink `home.c` stack locals
  (`buf[40]`) rather than adding new framebuffers.
```
