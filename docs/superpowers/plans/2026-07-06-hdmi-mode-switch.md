# HDMI Mode Switch (STAR + OK) Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** STAR cycles a 4th output slot — HDMI AUDIO — confirmed with OK, which persists a flag to flash and reboots into the HDMI-audio stack; replaces the `-HdmiAudioForce` compile flag.

**Architecture:** The mode stays boot-latched (the two stacks have no live teardown paths); the latch source changes from a compile define to a CRC'd `config_blob_t` in the last 4 KB flash sector. A pending/confirm state machine in `player_global_cmd()` (player.c) arms on the HDMI cycle slot and commits via `config_save_and_reboot()`. Spec: `docs/superpowers/specs/2026-07-06-hdmi-mode-switch-design.md`.

**Tech Stack:** RP2350 / pico-sdk 2.2.0 (hardware_flash, hardware_watchdog), host tests via gcc harnesses driven by pytest.

## Global Constraints

- Work on branch `feat/hdmi-mode-switch` (created in Task 1 from `main`).
- Firmware builds with `powershell -File tools/build.ps1` (never invoke cmake directly); host tests with `python -m pytest tests -q` from the repo root. All 121 existing tests must keep passing.
- `hdmi_audio_mode()` remains constant for program life — no call site's semantics may change.
- Landing on the HDMI slot must NOT change live outputs; only the confirmed reboot switches stacks.
- OSD strings exactly as specified: `HDMI AUDIO - PRESS OK`, `NORMAL OUTPUT - PRESS OK`; pending deadline 5000 ms.
- Do NOT flash the board or start openocd in Tasks 1–3; on-device work is Task 4 only (needs the user at the bench, and openocd needs `-c "cmsis-dap usb interface 0"`).
- Commit messages follow the repo convention: `feat(hdmi-switch): …`, `fix(...): …`, `docs(...): …`.

---

### Task 1: OUT_HDMI cycle slot (pure logic + host tests)

**Files:**
- Modify: `src/player/out_mode.h`
- Modify: `tests/host/outmode_harness.c`
- Test: `tests/test_outmode.py`

**Interfaces:**
- Produces: `OUT_HDMI = 3` enum value; `out_mode_next()` cycling BOTH→LCD→DVI→HDMI→BOTH; `out_mode_lcd_active(OUT_HDMI) == 0` and `out_mode_dvi_active(OUT_HDMI) == 0`. Task 3 relies on `out_mode_next(OUT_DVI) == OUT_HDMI` and on OUT_HDMI never being a live mode.

- [ ] **Step 1: Create the branch**

```bash
git checkout main && git checkout -b feat/hdmi-mode-switch
```

- [ ] **Step 2: Write the failing tests**

Replace the whole body of `tests/test_outmode.py` below the `harness` fixture (keep lines 1–13 exactly as they are) with:

```python
def run(h, *args):
    return subprocess.run([str(h), *args], capture_output=True,
                          text=True, check=True).stdout.split()

def test_cycle(harness):
    # start BOTH(0); press STAR 5 times; modes printed one per line.
    # BOTH->LCD->DVI->HDMI->BOTH->LCD ; LCD=1, DVI=2, HDMI=3, BOTH=0
    assert run(harness, "5") == ["1", "2", "3", "0", "1"]

def test_hdmi_slot_has_no_live_sinks(harness):
    # OUT_HDMI is a cycle position, not an output state: neither sink active.
    assert run(harness, "active", "3") == ["0", "0"]

def test_both_has_both_sinks(harness):
    assert run(harness, "active", "0") == ["1", "1"]
```

- [ ] **Step 3: Extend the harness for the `active` query**

Replace `tests/host/outmode_harness.c` with:

```c
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "player/out_mode.h"
int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "active") == 0) {
        out_mode_t m = (out_mode_t)atoi(argv[2]);
        printf("%d\n%d\n", out_mode_lcd_active(m), out_mode_dvi_active(m));
        return 0;
    }
    int n = atoi(argv[1]);
    out_mode_t m = OUT_BOTH;
    for (int i = 0; i < n; i++) { m = out_mode_next(m); printf("%d\n", (int)m); }
    return 0;
}
```

- [ ] **Step 4: Run the outmode tests to verify the cycle test fails**

Run: `python -m pytest tests/test_outmode.py -q`
Expected: `test_cycle` FAILS — the current 3-mode cycle prints `["1","2","0","1","2"]`. (The harness still compiles: it never names `OUT_HDMI`, it casts `atoi()` results, so only the cycle assertion fails. The two `active` tests pass already.)

- [ ] **Step 5: Add OUT_HDMI to out_mode.h**

Replace the enum and `out_mode_next` in `src/player/out_mode.h` (lines 4–13) with:

```c
typedef enum { OUT_BOTH = 0, OUT_LCD = 1, OUT_DVI = 2, OUT_HDMI = 3 } out_mode_t;

// STAR cycle: BOTH -> LCD -> DVI -> HDMI -> BOTH. OUT_HDMI is a cycle SLOT,
// not a live output state: the player never applies it (landing there arms the
// OK-to-reboot pending switch; live sinks keep the previous mode).
static inline out_mode_t out_mode_next(out_mode_t m) {
    switch (m) {
    case OUT_BOTH: return OUT_LCD;
    case OUT_LCD:  return OUT_DVI;
    case OUT_DVI:  return OUT_HDMI;
    default:       return OUT_BOTH;
    }
}
```

(`out_mode_lcd_active` / `out_mode_dvi_active` need no change — they test equality against BOTH/LCD/DVI.)

- [ ] **Step 6: Run the full suite**

Run: `python -m pytest tests -q`
Expected: all pass (the new cycle covers 4 modes; nothing else consumes `out_mode_next`).

- [ ] **Step 7: Commit**

```bash
git add src/player/out_mode.h tests/host/outmode_harness.c tests/test_outmode.py
git commit -m "feat(hdmi-switch): OUT_HDMI slot in the STAR cycle (pure logic)"
```

---

### Task 2: config_store flash I/O + boot latch; retire -HdmiAudioForce

**Files:**
- Modify: `src/player/config_store.c` (implement the `#ifdef PICO_BUILD` placeholder, lines 29–31)
- Modify: `src/main.c:28-37` (`hdmi_audio_mode()`)
- Modify: `src/player/hdmi_mode.h` (stale comment)
- Modify: `CMakeLists.txt` (drop MOVIE_HDMI_AUDIO_FORCE, add flash/watchdog libs)
- Modify: `tools/build.ps1` (drop `-HdmiAudioForce`)

**Interfaces:**
- Consumes: `config_blob_init` / `config_blob_valid` (already in config_store.c, host-tested).
- Produces: `uint8_t config_load_hdmi_audio(void)` — 0/1, 0 on invalid/absent sector; `void config_save_and_reboot(uint8_t hdmi_audio)` — persists and watchdog-reboots, NEVER returns. Task 3 calls the latter from player.c.

- [ ] **Step 1: Confirm existing config host tests pass (they are the spec for the pure layer)**

Run: `python -m pytest tests/test_config_store.py -q`
Expected: 4 passed. (No new host tests here — the flash I/O is device-only; the pure blob logic is already covered.)

- [ ] **Step 2: Implement the flash I/O**

Replace lines 29–31 of `src/player/config_store.c` (`#ifdef PICO_BUILD` … `#endif`) with:

```c
#ifdef PICO_BUILD
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "hardware/regs/addressmap.h"

// Last 4 KB sector of the flash (per PICO_FLASH_SIZE_BYTES). The -SourceFlash
// debug movie blob (0x10100000+) can grow into this sector; a clobbered blob
// just fails the CRC and the board boots normal mode.
#define CONFIG_FLASH_OFF (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

uint8_t config_load_hdmi_audio(void) {
    const config_blob_t *b = (const config_blob_t *)(XIP_BASE + CONFIG_FLASH_OFF);
    return config_blob_valid(b) ? b->hdmi_audio : 0u;
}

void config_save_and_reboot(uint8_t hdmi_audio) {
    static uint8_t page[FLASH_PAGE_SIZE];
    config_blob_t b;
    config_blob_init(&b, hdmi_audio);
    memset(page, 0xFF, sizeof page);
    memcpy(page, &b, sizeof b);
    // Core 1 executes from XIP (USB source loop); it must be stopped before
    // the flash leaves XIP mode. We reboot immediately after, so nothing is
    // restored — the bootrom's conservative XIP timing covers the few
    // remaining instructions and boot re-runs flash_qmi_retime() as always.
    multicore_reset_core1();
    (void)save_and_disable_interrupts();
    flash_range_erase(CONFIG_FLASH_OFF, FLASH_SECTOR_SIZE);
    flash_range_program(CONFIG_FLASH_OFF, page, sizeof page);
    watchdog_reboot(0, 0, 0);
    for (;;) tight_loop_contents();
}
#endif
```

All SDK includes stay INSIDE the `#ifdef PICO_BUILD` block — the host test harness compiles this file with no SDK headers.

- [ ] **Step 3: Latch hdmi_audio_mode() from the config sector**

In `src/main.c`, replace lines 28–37 (the comment + `hdmi_audio_mode()`) with:

```c
// Boot-latched output mode, read from the persisted config sector (STAR + OK
// at runtime rewrites it via config_save_and_reboot). Latched on the first
// call — which happens in main() on core 0 before core 1 launches — and
// constant for program life. Invalid/absent sector -> normal mode.
bool hdmi_audio_mode(void) {
    static bool latched, mode;
    if (!latched) { mode = config_load_hdmi_audio() != 0; latched = true; }
    return mode;
}
```

Add `#include "player/config_store.h"` to main.c's include block (after `#include "player/hdmi_mode.h"`). In the HDMI branch of `main()`, update the boot DIAG at line 87 from `"mode: HDMI-AUDIO (forced)\n"` to `"mode: HDMI-AUDIO (config)\n"`.

- [ ] **Step 4: Update hdmi_mode.h's comment**

Replace the header comment (lines 1–4) of `src/player/hdmi_mode.h` with:

```c
// src/player/hdmi_mode.h — boot-latched output-mode accessor shared by main.c
// and the player. The mode is read once at boot from the config_store flash
// sector (see config_load_hdmi_audio); STAR + OK at runtime rewrites the
// sector and reboots. Constant for program life.
```

- [ ] **Step 5: Remove the force plumbing, add the flash/watchdog libs**

In `CMakeLists.txt`:
- Delete line 11 (`option(MOVIE_HDMI_AUDIO_FORCE …)`).
- Delete the block at lines 102–104 (`if (MOVIE_HDMI_AUDIO_FORCE) … endif()`).
- In `target_link_libraries` (line 106), add three entries after `hardware_resets`:

```cmake
    hardware_flash
    hardware_sync
    hardware_watchdog
```

In `tools/build.ps1`:
- Delete the `[switch]$HdmiAudioForce` param (line 14) — and the now-trailing comma on line 13.
- Delete the `-DMOVIE_HDMI_AUDIO_FORCE=…` cmake argument (line 51) — and move the backtick continuation so line 50 becomes the last argument line.

- [ ] **Step 6: Build the firmware**

Run: `powershell -File tools/build.ps1 -Clean`
Expected: `Build OK -> C:/buildfiles/movieplayer/movieplayer.uf2`. (`-Clean` because a CMake option was removed; stale caches otherwise keep it defined.)

- [ ] **Step 7: Run the full host suite**

Run: `python -m pytest tests -q`
Expected: all pass (config_store host harness still compiles the file without PICO_BUILD).

- [ ] **Step 8: Commit**

```bash
git add src/player/config_store.c src/main.c src/player/hdmi_mode.h CMakeLists.txt tools/build.ps1
git commit -m "feat(hdmi-switch): persist the mode in the last flash sector; retire -HdmiAudioForce"
```

---

### Task 3: Pending/confirm state machine in the player

**Files:**
- Modify: `src/player/player.c` (includes; state near line 42; `player_global_cmd` at 161; `do_pause`'s key chain near 346)
- Modify: `src/player/home.c:238` (Button Guide line)

**Interfaces:**
- Consumes: `OUT_HDMI` / `out_mode_next` (Task 1); `config_save_and_reboot` (Task 2); existing `osd_show`, `osd_clear`, `apply_out_mode`, `hdmi_audio_mode`.
- Produces: no new external API. The state machine is reachable from every context because home.c and the play loop already route keys through `player_global_cmd()` first; only `do_pause` needs an explicit hook (its PLAYPAUSE handling runs before the global-cmd fallback).

- [ ] **Step 1: Add the include and the pending state**

In `src/player/player.c`, add `#include "player/config_store.h"` to the include block (after `#include "player/hdmi_mode.h"`, line 26).

After the `player_out_mode()` definition (line 44), insert:

```c
// Pending HDMI/normal mode switch: STAR landed on the reboot slot. OK before
// the deadline commits config_save_and_reboot; STAR continues the cycle; any
// other key (or the deadline) cancels. Live sinks never change while pending.
static bool hdmi_pend;
static absolute_time_t hdmi_pend_deadline;

static bool hdmi_pend_live(void) {
    if (hdmi_pend && time_reached(hdmi_pend_deadline)) hdmi_pend = false;
    return hdmi_pend;
}
```

- [ ] **Step 2: Hook the state machine into player_global_cmd**

At the top of `player_global_cmd` (line 161), BEFORE the existing repeat-throttle `if`, insert:

```c
    // Pending mode switch: OK commits (never returns). Any key other than
    // OK/STAR cancels the pending state and then acts normally below.
    if (hdmi_pend_live() && !is_repeat) {
        if (c == IR_CMD_PLAYPAUSE) {
            hdmi_pend = false;
            config_save_and_reboot(hdmi_audio_mode() ? 0u : 1u);
        }
        if (c != IR_CMD_OUTPUT) hdmi_pend = false;
    }
```

- [ ] **Step 3: Rework the IR_CMD_OUTPUT case**

Replace the `IR_CMD_OUTPUT` case body (lines 178–185) with:

```c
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
            hdmi_pend_deadline = make_timeout_time_ms(5000);
            osd_show("NORMAL OUTPUT - PRESS OK", 5000);
            return true;
        }
        out_mode_t nxt = out_mode_next(out_mode);
        if (nxt == OUT_HDMI) {                        // reboot slot: confirm first
            hdmi_pend = true;
            hdmi_pend_deadline = make_timeout_time_ms(5000);
            osd_show("HDMI AUDIO - PRESS OK", 5000);
            return true;
        }
        out_mode = nxt;
        apply_out_mode();
        osd_show(out_mode == OUT_BOTH ? "OUTPUT: BOTH"
               : out_mode == OUT_LCD  ? "OUTPUT: LCD"
                                      : "OUTPUT: DVI", 2000);
        return true;
    }
```

(Note the added braces around the case — it now declares `nxt`.)

- [ ] **Step 4: Route OK through the state machine while paused**

`do_pause`'s key chain handles PLAYPAUSE before its `player_global_cmd` fallback, so a pending OK would resume instead of confirming. Insert one branch after the `dark` arm (line 346–347) and before the HOME/BACK arm:

```c
            } else if (hdmi_pend_live() && player_global_cmd(c, false)) {
                // pending mode switch consumed the key (OK reboots; STAR cycles)
```

(If the state machine does NOT consume the key — e.g. HOME cancels the pending state and returns false — the chain continues and the key acts normally, matching the spec.)

- [ ] **Step 5: Update the Button Guide**

In `src/player/home.c` line 238, change:

```c
        "STAR (*)      VIDEO OUTPUT",
```

to:

```c
        "STAR (*)      OUTPUT (4TH = HDMI, OK)",
```

- [ ] **Step 6: Build the firmware and run the suite**

Run: `powershell -File tools/build.ps1`
Expected: `Build OK …` with no new warnings.
Run: `python -m pytest tests -q`
Expected: all pass.

- [ ] **Step 7: Commit**

```bash
git add src/player/player.c src/player/home.c
git commit -m "feat(hdmi-switch): STAR pending slot + OK confirm commits the mode reboot"
```

---

### Task 4: On-device validation (user at the bench)

**Files:**
- No planned source changes (fixes go in as found, each with its own commit).
- Modify (docs): `docs/superpowers/findings/` — add a short validation note if defects are found.

**Interfaces:**
- Consumes: the full feature from Tasks 1–3, flashed to the board.

This task needs the user at the bench (TV + LCD visible, Roku remote or the bench IR sender FW4989). Follow the hardware-test-signaling memory: announce each step, wait for the user's OK. openocd always with `-c "cmsis-dap usb interface 0"`. RTT via `tools/rtt.ps1`.

- [ ] **Step 1: Flash the single build**

Run: `powershell -File tools/flash.ps1` (then power-cycle if the warm-reset boot doesn't come up — it should, post flash_qmi_retime).
Expected boot DIAG: normal mode (config sector is absent/invalid on first run), LCD home menu up.

- [ ] **Step 2: Cycle to HDMI and confirm**

User presses STAR ×3 from the home menu (boot mode is BOTH): OSD shows `OUTPUT: LCD`, `OUTPUT: DVI`, then `HDMI AUDIO - PRESS OK` (live output unchanged on the third press). User presses OK.
Expected: board reboots within ~2 s; DIAG shows `mode: HDMI-AUDIO (config)`; home menu appears on the TV.

- [ ] **Step 3: Play a movie over HDMI**

User selects a movie. Expected: video+audio on the TV, pacing locked (fps DIAG = 15), no crackle — i.e. no regression vs the merged HDMI stack.

- [ ] **Step 4: Switch back from HDMI mode**

User presses STAR (OSD on TV: `NORMAL OUTPUT - PRESS OK`), then OK.
Expected: reboot to normal mode, LCD home menu, codec/mic init lines in DIAG.

- [ ] **Step 5: Pass-through and cancel paths (normal mode)**

- STAR ×4: lands back on BOTH with no reboot (OSD sequence LCD → DVI → `HDMI AUDIO - PRESS OK` → `OUTPUT: BOTH`).
- STAR ×3 then VOL+: pending cancels, volume OSD shows, output unchanged.
- STAR ×3 then wait 6 s, then OK: no reboot (pending expired; OK acts normally).
- Mid-movie paused: STAR ×3 then OK → reboots (the do_pause hook).

- [ ] **Step 6: Persistence + corruption fallback**

- Switch to HDMI, power-cycle the board: boots HDMI mode.
- Optional (SWD): erase the config sector via openocd flash fill, power-cycle: boots normal mode.

- [ ] **Step 7: Commit any fixes; update docs/memory**

Each defect found gets its own root-caused fix commit (`fix(hdmi-switch): …`). Then update the memory files (`hdmi-audio-core1-offload-status.md` note that the compile flag is gone; MEMORY.md index line) and commit.
