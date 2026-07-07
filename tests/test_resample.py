import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("rs") / "rs.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "resample_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_count_3x_stereo(harness):
    # feed 4 mono samples -> expect 4*3 frames * 2 chans = 24 int16 outputs
    assert run(harness, "count", "4") == ["24"]

def test_zero_in_zero_out(harness):
    out = run(harness, "values", *["0"] * 8)
    assert all(v == "0" for v in out)

def test_dc_settles_to_unity(harness):
    # Polyphase FIR warm-up ramps from the zeroed history; after >taps/3 input
    # samples of a constant 1000 the output must settle to 1000 (unity DC gain,
    # +-2 LSB of Q15 rounding), with L == R throughout.
    vals = [int(v) for v in run(harness, "values", *["1000"] * 40)]
    tail = vals[-24:]                     # last 4 input samples' worth
    assert all(abs(v - 1000) <= 2 for v in tail)
    assert all(tail[i] == tail[i + 1] for i in range(0, len(tail), 2))  # L == R

def test_linearity_scaling(harness):
    # Doubling the input doubles the output (within rounding): linear filter.
    a = [int(v) for v in run(harness, "left", *["500"] * 36)]
    b = [int(v) for v in run(harness, "left", *["1000"] * 36)]
    assert all(abs(2 * x - y) <= 2 for x, y in zip(a, b))
