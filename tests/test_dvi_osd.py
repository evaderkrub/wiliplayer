# tests/test_dvi_osd.py — pure DVI OSD rasterizer, compiled and run on the host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("dvi_osd") / "dvi_osd.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "dvi_osd_harness.c"),
                    str(ROOT / "src" / "display" / "dvi_osd.c"),
                    str(ROOT / "src" / "display" / "font5x7.c")],
                   check=True)
    return exe

def run(exe, *args):
    out = subprocess.run([str(exe), *map(str, args)],
                         capture_output=True, text=True, check=True)
    return out.stdout

def grid(text):
    """Parse hex-row dump into a list-of-lists of ints."""
    return [[int(c, 16) for c in line.split()]
            for line in text.strip().splitlines() if line.strip()]

# --- strip geometry: margin vs overlay -------------------------------------
def test_strip_margin(harness):
    # region 288 tall, 270-tall movie -> 9px bottom margin, not overlay
    assert run(harness, "bar", 288, 270).split() == ["9", "0"]
    # 240-tall movie -> 24px margin
    assert run(harness, "bar", 288, 240).split() == ["24", "0"]

def test_strip_overlay(harness):
    # movie fills the region -> overlay fallback, fixed 18px strip
    assert run(harness, "bar", 288, 288).split() == ["18", "1"]
    # movie taller than the region (clamped elsewhere) -> still overlay
    assert run(harness, "bar", 288, 300).split() == ["18", "1"]

def test_strip_tiny_margin_falls_back_to_overlay(harness):
    # A bar thinner than one 8px glyph row can't hold text: the centered draw
    # would clip to NOTHING (the on-device no-OSD bug: 270-tall movie in the
    # 272 region -> 1px bar). Must fall back to overlay, not margin.
    assert run(harness, "bar", 272, 270).split() == ["18", "1"]   # 1px bar
    assert run(harness, "bar", 288, 274).split() == ["18", "1"]   # 7px bar
    assert run(harness, "bar", 286, 270).split() == ["8", "0"]    # 8px: margin ok

# --- fill_rect: placement, clipping, stride safety, native color -----------
def test_fill_rect_basic(harness):
    # region 8x6, stride 12 (4 pad cols). Fill (x=2,y=1,w=3,h=2) = 0x1234.
    # Dump full row-stride window [0,0,12,4] so we see pad columns too.
    g = grid(run(harness, "rect", 8, 6, 12, 2, 1, 3, 2, "1234",
                 "--", 0, 0, 12, 4))
    assert g[0] == [0xDEAD] * 12                      # row 0 untouched
    assert g[1][2:5] == [0x1234, 0x1234, 0x1234]      # filled span
    assert g[1][0:2] == [0xDEAD, 0xDEAD]              # left of span untouched
    assert g[1][5:12] == [0xDEAD] * 7                 # right + pad untouched
    assert g[2][2:5] == [0x1234, 0x1234, 0x1234]      # second filled row
    assert g[3] == [0xDEAD] * 12                      # row 3 untouched

def test_fill_rect_clips_width(harness):
    # x=6,w=5 in region_w=8 -> clipped to x in [6,8); pad cols [8,12) stay canary.
    g = grid(run(harness, "rect", 8, 6, 12, 6, 0, 5, 1, "00ff",
                 "--", 0, 0, 12, 1))
    assert g[0][6:8] == [0x00ff, 0x00ff]
    assert g[0][8:12] == [0xDEAD] * 4                 # no stride overrun

# --- text: glyph pattern, bg fill, clipping, native color ------------------
def test_text_exclamation(harness):
    # '!' (0x21) font cols = {0x00,0x00,0x5F,0x00,0x00}: only col 2 has pixels,
    # at rows 0,1,2,3,4,6 (0x5F = 0b1011111, bit5 clear). scale 1, fg 0x1234.
    # Cell is 6 wide x 8 tall; region 8 wide so cols 6,7 stay canary.
    g = grid(run(harness, "text", 8, 8, 12, 0, 0, 1, "1234", "0000", "!",
                 "--", 0, 0, 8, 8))
    on_rows = {0, 1, 2, 3, 4, 6}
    for row in range(8):
        for col in range(8):
            v = g[row][col]
            if col >= 6:
                assert v == 0xDEAD, f"({row},{col}) outside cell touched"
            elif col == 2 and row in on_rows:
                assert v == 0x1234, f"({row},{col}) glyph pixel missing/native?"
            else:
                assert v == 0x0000, f"({row},{col}) should be bg"

def test_text_skips_on_overflow(harness):
    # x positioned so the 6px cell would overflow region_w=8 -> nothing drawn.
    g = grid(run(harness, "text", 8, 8, 12, 4, 0, 1, "ffff", "0000", "!",
                 "--", 0, 0, 8, 1))
    assert g[0] == [0xDEAD] * 8

def has(grid_, color):
    return any(color in row for row in grid_)

# --- high-level message: drawn in the bottom strip, nothing above ----------
def test_msg_in_strip_only(harness):
    # region 40 wide x 40 tall, movie 20 tall -> strip = 10 (rows 30..39).
    # Draw "A": white pixels appear only in the strip; rows above stay canary.
    above = grid(run(harness, "msg", 40, 40, 48, 20, "A", "--", 0, 0, 40, 30))
    for row in above:
        assert all(v == 0xDEAD for v in row), "OSD drew above the strip"
    strip = grid(run(harness, "msg", 40, 40, 48, 20, "A", "--", 0, 30, 40, 10))
    assert has(strip, 0xFFFF), "no white text in the strip"
    assert has(strip, 0x0000), "no black bg in the strip"

# --- progress: label and bar side by side, never overlapping ----------------
def test_progress_side_by_side(harness):
    # Thin DVI-style strip: region 80x40, movie 10 -> strip 15, band_h 8,
    # band_y = 25 + (15-8)/2 = 28. Label "!" is 6px wide -> bar_x = 8+6+4 = 18,
    # bar_w = 80-8-18 = 54, cur/total 1/2 -> fill 27 (x in [18,45)).
    # The label and the bar share rows 28..35 but DISJOINT columns; the 4px gap
    # between them stays canary (proves the bar no longer covers the label).
    band = grid(run(harness, "prog", 80, 40, 88, 10, 1, 2, "!",
                    "--", 0, 28, 80, 8))
    assert band[0][10] == 0xFFFF, "label top pixel ('!' col2 row0) missing"
    assert band[5][10] == 0x0000, "label bg ('!' col2 row5 off) missing"
    assert band[0][15] == 0xDEAD, "gap between label and bar was drawn (overlap)"
    assert band[0][20] == 0xFFFF, "bar fill not white/native"
    assert band[0][60] == 0x0C63, "bar track not gray/native"
    assert band[0][75] == 0xDEAD, "drew right of the bar"
    assert band[0][2]  == 0xDEAD, "drew left of the label"

def test_progress_tiny_margin_uses_overlay_strip(harness):
    # A 2px bar is too thin for any OSD (see strip_h): progress lands in the
    # 18px overlay strip over the video instead. region 40x40, movie 36 ->
    # strip 18 (rows 22..39), band_h 8, band_y = 22 + (18-8)/2 = 27.
    # Label "!" is 6px -> bar_x = 8+6+4 = 18; cur/total 0/1 -> all track.
    above = grid(run(harness, "prog", 40, 40, 48, 36, 0, 1, "!",
                     "--", 0, 0, 40, 22))
    for row in above:
        assert all(v == 0xDEAD for v in row), "drew above the overlay strip"
    band = grid(run(harness, "prog", 40, 40, 48, 36, 0, 1, "!",
                    "--", 0, 27, 40, 8))
    assert band[0][10] == 0xFFFF, "label top pixel ('!' col2 row0) missing"
    assert band[0][20] == 0x0C63, "bar track missing in the overlay strip"
    assert band[0][2] == 0xDEAD, "drew left of the label"

# --- clear: strip blacked, nothing above, pad columns untouched ------------
def test_clear_strip(harness):
    # region 40x40, movie 20 -> strip 10 (rows 30..39). Fill then clear.
    above = grid(run(harness, "clear", 40, 40, 48, 20, "--", 0, 0, 40, 30))
    for row in above:
        assert all(v == 0xDEAD for v in row), "clear touched above the strip"
    strip = grid(run(harness, "clear", 40, 40, 48, 20, "--", 0, 30, 48, 10))
    for row in strip:
        assert row[0:40] == [0x0000] * 40, "strip not fully blacked"
        assert row[40:48] == [0xDEAD] * 8, "clear overran the stride/pad"

def test_text_partial_string_overflow(harness):
    # region 14 wide: at scale 1 each cell is 6px, so glyph 0 (x=0..5) and
    # glyph 1 (x=6..11) fit, glyph 2 (x=12..17) overflows region_w=14 and the
    # whole remainder is skipped. Use "!!!" so each glyph is the col-2 pattern.
    g = grid(run(harness, "text", 14, 8, 18, 0, 0, 1, "ffff", "0000", "!!!",
                 "--", 0, 0, 14, 1))
    assert g[0][2] == 0xFFFF      # glyph 0 rendered (col 2, row 0 on)
    assert g[0][8] == 0xFFFF      # glyph 1 rendered (col 2 of second cell = x=8)
    assert g[0][12] == 0xDEAD     # glyph 2 overflowed -> not drawn (canary)
    assert g[0][13] == 0xDEAD

def test_fill_rect_clips_negative(harness):
    # x=-2,y=-1,w=5,h=3 -> visible part is x in [0,3), y in [0,2).
    g = grid(run(harness, "rect", 8, 6, 12, -2, -1, 5, 3, "00ff",
                 "--", 0, 0, 12, 3))
    assert g[0][0:3] == [0x00ff, 0x00ff, 0x00ff]   # first visible row
    assert g[0][3:12] == [0xDEAD] * 9              # nothing beyond w
    assert g[1][0:3] == [0x00ff, 0x00ff, 0x00ff]   # second visible row
    assert g[2] == [0xDEAD] * 12                   # h clipped to 2 rows
