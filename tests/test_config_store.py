import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("cs") / "cs.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "config_store_harness.c")],
                   check=True)
    return exe

def run(h, *args):
    return subprocess.run([str(h), *args], capture_output=True, text=True, check=True).stdout.strip()

def test_roundtrip_hdmi_on(harness):
    # serialize hdmi=1 -> parse back -> expect "valid hdmi=1"
    assert run(harness, "roundtrip", "1") == "valid hdmi=1"

def test_roundtrip_hdmi_off(harness):
    assert run(harness, "roundtrip", "0") == "valid hdmi=0"

def test_bad_magic_is_invalid(harness):
    # corrupt magic -> parse -> safe default (invalid -> hdmi=0)
    assert run(harness, "badmagic") == "invalid"

def test_bad_crc_is_invalid(harness):
    assert run(harness, "badcrc") == "invalid"
