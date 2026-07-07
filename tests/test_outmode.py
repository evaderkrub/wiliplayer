# tests/test_outmode.py
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("om") / "outmode.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "outmode_harness.c")],
                   check=True)
    return exe

def run(h, *args):
    return subprocess.run([str(h), *args], capture_output=True,
                          text=True, check=True).stdout.split()

def test_cycle(harness):
    # start BOTH(0); press STAR 5 times; modes printed one per line.
    # BOTH->LCD->DVI->HDMI->BOTH->LCD ; LCD=1, DVI=2, HDMI=3, BOTH=0
    assert run(harness, "5") == ["1", "2", "3", "0", "1"]

def test_hdmi_slot_has_no_live_sinks(harness):
    # OUT_HDMI is a cycle position, not an output state: neither sink active.
    assert run(harness, "active", "3") == ["0", "0"]

def test_both_has_both_sinks(harness):
    assert run(harness, "active", "0") == ["1", "1"]
