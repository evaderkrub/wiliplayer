# tests/test_ir_roku_repeat.py — Roku press-vs-auto-repeat classifier.
#
# Locks in the instrumented Gate B finding (2026-06-13): ONE physical press
# transmits the command as a burst of full NEC frames ~107 ms apart, FLIPPING
# THE TOGGLE BIT ON EVERY FRAME (not every press). So the toggle is per-frame
# noise; the press/repeat decision is purely inter-frame timing on the 7-bit
# command. A same-command frame within IR_ROKU_BURST_GAP_US (250 ms) is part of
# the same press/hold (repeat); a longer gap is a new press.
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

# Real captured codes. PLAY_A/PLAY_B are the two toggle phases of one Play press
# (same 7-bit command 0x4C, toggle bit differing). VOLUP_A / OK_A are other
# commands. The packer/decoder layout is [addr_lo addr_hi cmd ~cmd], LSB-first.
PLAY_A, PLAY_B = 0xB34CC7EA, 0x33CCC7EA   # cmd7 0x4C, toggle 0 / 1
VOLUP_A = 0xF00FC7EA                      # cmd7 0x0F
OK_A = 0xD52AC7EA                         # cmd7 0x2A

MS = 1000                                 # microseconds per millisecond


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("rokurep") / "roku_rep_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "roku_rep_harness.c")],
                   check=True)
    return exe


def classify(exe, frames):
    inp = "\n".join(f"{c:08x} {t}" for c, t in frames) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return out.stdout.split()


def test_first_frame_is_press(harness):
    assert classify(harness, [(PLAY_A, 0)]) == ["P"]


def test_press_burst_two_toggle_phases_is_one_action(harness):
    # The core fix: a single press sends both toggle phases 107 ms apart. The
    # second frame is the SAME press, not a new one.
    assert classify(harness, [(PLAY_A, 0), (PLAY_B, 107 * MS)]) == ["P", "R"]


def test_toggle_is_ignored(harness):
    # Same toggle phase, same 107 ms spacing -> identical result to the
    # toggle-flipped case above: the toggle bit plays no part.
    assert classify(harness, [(PLAY_A, 0), (PLAY_A, 107 * MS)]) == ["P", "R"]


def test_held_button_is_one_action(harness):
    # A,B,A,B at the 107 ms cadence = one hold = one action.
    frames = [(PLAY_A, 0), (PLAY_B, 107 * MS),
              (PLAY_A, 214 * MS), (PLAY_B, 321 * MS)]
    assert classify(harness, frames) == ["P", "R", "R", "R"]


def test_distinct_presses_each_act(harness):
    # Two real presses (each an A,B burst) ~1.5 s apart -> two actions.
    frames = [(PLAY_A, 0), (PLAY_B, 107 * MS),
              (PLAY_A, 1607 * MS), (PLAY_B, 1714 * MS)]
    assert classify(harness, frames) == ["P", "R", "P", "R"]


def test_stale_command_is_a_new_press(harness):
    # Same code after a long idle is a fresh press (kills the pure-toggle
    # "doesn't pause": a press matching a stale toggle was wrongly a repeat).
    assert classify(harness, [(OK_A, 0), (OK_A, 5_000 * MS)]) == ["P", "P"]


def test_gap_within_window_is_repeat(harness):
    assert classify(harness, [(PLAY_A, 0), (PLAY_A, 200 * MS)]) == ["P", "R"]


def test_gap_past_window_is_press(harness):
    assert classify(harness, [(PLAY_A, 0), (PLAY_A, 300 * MS)]) == ["P", "P"]


def test_different_command_is_always_a_press(harness):
    # Switching buttons is a press even inside the window (released the first).
    assert classify(harness, [(PLAY_A, 0), (VOLUP_A, 50 * MS)]) == ["P", "P"]
