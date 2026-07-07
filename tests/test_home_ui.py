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

# clamp: "clamp <rows> <nfiles> <down> <newcount>" -> "<sel> <top>"
def test_clamp_shrink_below_cursor(harness):
    # 4 rows, 10 files, move to sel 9, then drive removed -> 0 files (total 2):
    # sel clamps to 1, top to 0.
    assert run(harness, "clamp", 4, 10, 9, 0) == ["1", "0"]

def test_clamp_keeps_valid_selection(harness):
    # 8 rows, 10 files, sel 3, list grows to 20 files: sel unchanged, top 0.
    assert run(harness, "clamp", 8, 10, 3, 20) == ["3", "0"]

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
