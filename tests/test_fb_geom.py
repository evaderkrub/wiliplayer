# tests/test_fb_geom.py — letterbox origin math, compiled and run on the host.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("fbg") / "fb_geom.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe), str(ROOT / "tests" / "host" / "fb_geom_harness.c")],
                   check=True)
    return exe

def origin(exe, w, h):
    out = subprocess.run([str(exe), str(w), str(h)], capture_output=True,
                         text=True, check=True)
    return tuple(int(x) for x in out.stdout.split())

def test_centered(harness):
    assert origin(harness, 480, 320) == (80, 80)
    assert origin(harness, 640, 480) == (0, 0)
    assert origin(harness, 320, 240) == (160, 120)
