import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("ah") / "ah.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "audio_hdmi_harness.c")],
                   check=True)
    return exe

def run(h, *a):
    return subprocess.run([str(h), *a], capture_output=True, text=True, check=True).stdout.split()

def test_topup_moves_all_staged_frames(harness):
    # 10 bytes -> 60 stereo frames; nothing left in the byte ring
    assert run(harness, "count") == ["acc=10", "frames=60", "byteleft=0"]

def test_topup_reserves_and_never_overruns(harness):
    assert run(harness, "reserve") == ["ok"]

def test_drained_tracks_both_rings(harness):
    assert run(harness, "drained") == ["1", "0", "0", "1"]

def test_reset_restores_fresh_decode(harness):
    assert run(harness, "reset") == ["ok"]
