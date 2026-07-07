import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("br") / "br.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "adpcm_byte_ring_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_fifo(harness):
    assert run(harness, "fifo") == ["1", "2", "3", "4", "5", "p=5", "g=5"]

def test_partial(harness):
    assert run(harness, "partial") == ["100", "101", "102", "103", "avail=6"]

def test_full_accepts_cap_no_corruption(harness):
    assert run(harness, "full") == ["ok"]

def test_wrap_preserves_order(harness):
    assert run(harness, "wrap") == [str(200 + i) for i in range(16)]
