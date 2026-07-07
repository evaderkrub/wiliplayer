# tests/test_pcm_ring.py — SPSC int16 ring, compiled and run on host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("pcm_ring") / "pcm_ring.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "pcm_ring_harness.c"),
                    str(ROOT / "src" / "audio" / "pcm_ring.c")], check=True)
    return exe

def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True,
                          text=True, check=True).stdout.split()

def test_space_empty(harness):
    assert run(harness, "space_empty") == ["0", "7"]   # cap 8 -> usable 7

def test_write_read(harness):
    assert run(harness, "write_read") == ["5", "5", "10", "20", "30", "40", "50"]

def test_overfill_caps_at_capacity_minus_one(harness):
    assert run(harness, "overfill") == ["7", "7"]

def test_wrap_preserves_order(harness):
    # wrote 6, read 4, wrote 4 more (wraps): remaining = 5,6 then 7,8,9,10
    assert run(harness, "wrap") == ["4", "6", "5", "6", "7", "8", "9", "10"]

def test_read_empty_returns_zero(harness):
    assert run(harness, "read_empty") == ["0"]

def test_reset_empties(harness):
    assert run(harness, "reset") == ["0", "7"]
