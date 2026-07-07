# tests/test_karaoke_mix.py — pure mic mixing math, host-compiled.
import pathlib, shutil, subprocess, pytest
ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("kmix") / "kmix.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "karaoke_mix_harness.c"),
                    str(ROOT / "src" / "audio" / "karaoke_mix.c")], check=True)
    return exe

def run(exe, *args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True,
                          text=True, check=True).stdout.split()

def test_gain_scale_endpoints(harness):
    assert run(harness, "scale", 0) == ["0"]       # level 0 = mic off
    assert run(harness, "scale", 4) == ["256"]     # 1.0x
    assert run(harness, "scale", 8) == ["512"]     # 2.0x
    assert run(harness, "scale", 99) == ["512"]    # clamp high
    assert run(harness, "scale", -5) == ["0"]      # clamp low

def test_mix_unity(harness):
    # movie 1000 + mic 2000 at 1.0x = 3000
    assert run(harness, "mix", 1000, 2000, 4) == ["3000"]

def test_mix_level_zero_is_passthrough(harness):
    # mic off: movie unchanged
    assert run(harness, "mix", 1000, 30000, 0) == ["1000"]

def test_mix_saturates_high(harness):
    # 30000 + 30000 at 1.0x clamps to int16 max 32767
    assert run(harness, "mix", 30000, 30000, 4) == ["32767"]

def test_mix_saturates_low(harness):
    assert run(harness, "mix", -30000, -30000, 4) == ["-32768"]

def test_peak_abs_max(harness):
    assert run(harness, "peak", 10, -200, 50, -30) == ["200"]
    assert run(harness, "peak", 0) == ["0"]
