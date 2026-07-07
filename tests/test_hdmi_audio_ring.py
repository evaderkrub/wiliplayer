import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("hr") / "hr.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "hdmi_audio_ring_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_push_then_pop_fifo(harness):
    # push frames (L=R=1..4), pop 4 -> get 1 2 3 4
    assert run(harness, "fifo") == ["1", "2", "3", "4"]

def test_underrun_repeats_last(harness):
    # push 2 frames (10,20), pop 4 -> 10 20 20 20 ; underrun_count == 2
    assert run(harness, "underrun") == ["10", "20", "20", "20", "uc=2"]

def test_full_drops_not_corrupts(harness):
    # capacity small; overfill; ensure pop returns a clean prefix, no wrap corruption
    assert run(harness, "full") == ["ok"]
