# tests/test_ir_nec.py — NEC decoder core, compiled and run on the host.
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")

pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("nec") / "nec_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "nec_harness.c"),
                    str(ROOT / "src" / "input" / "ir_nec_core.c")],
                   check=True)
    return exe


def run(exe, edges):
    inp = "\n".join(f"{lvl} {dur}" for lvl, dur in edges) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return out.stdout.split()


# Waveform builders. Receiver idles HIGH; mark = LOW period.
# Edge tuples: (level_after_edge, duration_of_period_that_just_ended).
def nec_frame(code, jitter=1.0):
    edges = [(0, 50000)]                      # long idle high, then AGC starts
    def mark(us):  edges.append((1, int(us * jitter)))
    def space(us): edges.append((0, int(us * jitter)))
    mark(9000); space(4500)
    for i in range(32):
        mark(562)
        space(1687 if (code >> i) & 1 else 562)
    mark(562)                                 # stop mark
    return edges


def nec_repeat(gap_us=40000):
    return [(0, gap_us), (1, 9000), (0, 2250), (1, 562)]


ROKU_OK = 0xD52AC7EA


def test_clean_frame(harness):
    assert run(harness, nec_frame(ROKU_OK)) == ["CODE", "d52ac7ea"]


def test_two_frames_back_to_back(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_frame(0xF00FC7EA))
    assert out == ["CODE", "d52ac7ea", "CODE", "f00fc7ea"]


def test_repeat_follows_frame(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_repeat())
    assert out == ["CODE", "d52ac7ea", "RPT", "d52ac7ea"]


def test_orphan_repeat_dropped(harness):
    assert run(harness, nec_repeat()) == []


def test_stale_repeat_dropped(harness):
    out = run(harness, nec_frame(ROKU_OK) + nec_repeat(gap_us=500000))
    assert out == ["CODE", "d52ac7ea"]


def test_timing_jitter_within_tolerance(harness):
    assert run(harness, nec_frame(ROKU_OK, jitter=1.15)) == ["CODE", "d52ac7ea"]
    assert run(harness, nec_frame(ROKU_OK, jitter=0.87)) == ["CODE", "d52ac7ea"]


def test_noise_rejected(harness):
    edges = [(0, 30000)] + [(1, 300), (0, 300)] * 40
    assert run(harness, edges) == []


def test_truncated_frame_then_clean_frame(harness):
    edges = nec_frame(ROKU_OK)[:30] + nec_frame(ROKU_OK)
    assert run(harness, edges) == ["CODE", "d52ac7ea"]


def test_jitter_near_tolerance_boundary(harness):
    # ~+/-24%: just inside the decoder's (3/4, 5/4) exclusive window. Guards
    # against the tolerance being accidentally narrowed in a refactor.
    assert run(harness, nec_frame(ROKU_OK, jitter=1.24)) == ["CODE", "d52ac7ea"]
    assert run(harness, nec_frame(ROKU_OK, jitter=0.76)) == ["CODE", "d52ac7ea"]


def test_zero_code_decodes_but_never_repeats(harness):
    # Documented quirk: last_code == 0 doubles as "no prior frame", so the
    # (valid but exotic) all-zero NEC frame suppresses its own repeats.
    out = run(harness, nec_frame(0x00000000) + nec_repeat())
    assert out == ["CODE", "00000000"]
