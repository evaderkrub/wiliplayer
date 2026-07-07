# tests/test_ioexp.py — host test of the PCAL6524 default bit-packing.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("ioexp") / "ioexp.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "ioexp_harness.c")],
                   check=True)
    return exe

def test_default_bitmap(harness):
    out = subprocess.run([str(harness)], capture_output=True, text=True,
                         check=True).stdout.splitlines()
    # Golden bitmap from fw2IOExpanderDisplay::setAllDefault(); MIC_PWR-off
    # clears output-port-1 bit 7 (0xFC -> 0x7C), proving pack flips one pin.
    assert out == ["out db fc 85", "dir 00 00 06", "nomic db 7c 85"]
