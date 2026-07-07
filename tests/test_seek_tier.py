# tests/test_seek_tier.py — escalating seek with tap-accumulate / idle-commit.
#
# Each tap escalates the 10/30/60/300s ladder (same direction, within the 0.8s
# window) and ADDS the tier's step to a pending signed-seconds accumulator. No
# seek per tap; one seek commits after a >=0.8s idle gap. Harness ops:
#   f/b <us> -> tap forward/back, prints "P<pending_total>"
#   c <us>   -> commit check, prints "C<seconds>" if due else "N"
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

MS = 1000  # microseconds per millisecond


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("seektier") / "seek_tier_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "seek_tier_harness.c")],
                   check=True)
    return exe


def run(exe, ops):
    inp = "\n".join(f"{op} {t}" for op, t in ops) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return out.stdout.split()


def test_first_tap_pending_ten(harness):
    assert run(harness, [("f", 0)]) == ["P10"]


def test_rapid_forward_accumulates_and_caps(harness):
    # Five rapid forward taps 300 ms apart: tiers 10/30/60/300/300 add up.
    ops = [("f", i * 300 * MS) for i in range(5)]
    assert run(harness, ops) == ["P10", "P40", "P100", "P400", "P700"]


def test_rapid_back_accumulates_negative(harness):
    ops = [("b", i * 300 * MS) for i in range(3)]
    assert run(harness, ops) == ["P-10", "P-40", "P-100"]


def test_gap_within_window_climbs(harness):
    # 800 ms exactly is still within the window (<=), so the tier climbs.
    assert run(harness, [("f", 0), ("f", 800 * MS)]) == ["P10", "P40"]


def test_commit_not_due_within_window(harness):
    # 700 ms after the tap is still inside the window -> not due.
    assert run(harness, [("f", 0), ("c", 700 * MS)]) == ["P10", "N"]


def test_commit_due_after_window(harness):
    # 800 ms idle -> commit the pending 10s, then disarmed.
    assert run(harness, [("f", 0), ("c", 800 * MS),
                         ("c", 2000 * MS)]) == ["P10", "C10", "N"]


def test_direction_change_resets_tier_and_nets(harness):
    # f(+10) f(+40) then a quick back: dir change -> tier 0 -> -10 -> pending 30.
    assert run(harness, [("f", 0), ("f", 300 * MS),
                         ("b", 600 * MS)]) == ["P10", "P40", "P30"]


def test_commit_resets_ladder(harness):
    # A burst commits, then the next tap starts fresh at tier 0 (+10).
    ops = [("f", 0), ("f", 300 * MS),     # P10 P40
           ("c", 1200 * MS),              # C40 (idle > window)
           ("f", 1500 * MS)]              # P10 (fresh ladder)
    assert run(harness, ops) == ["P10", "P40", "C40", "P10"]


def test_cancelling_taps_commit_zero(harness):
    # f(+10) then b(-10) nets to 0; commit reports 0 (caller skips the seek).
    assert run(harness, [("f", 0), ("b", 300 * MS),
                         ("c", 1200 * MS)]) == ["P10", "P0", "C0"]
