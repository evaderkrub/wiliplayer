# Roku command map: button -> ir_cmd_t, plus the per-press toggle-bit
# normalization discovered at Gate A.
import pathlib, shutil, subprocess
import pytest

ROOT = pathlib.Path(__file__).parent.parent
GCC = shutil.which("gcc")
pytestmark = pytest.mark.skipif(GCC is None, reason="no host gcc on PATH")

# ir_cmd_t enum values (order in ir_roku.h)
(NONE, PLAYPAUSE, NEXT, PREV, SEEK_FWD, SEEK_BACK, VOL_UP, VOL_DOWN, MUTE,
 POWER, OUTPUT, UP, DOWN, HOME, BACK, SLEEP) = range(16)


@pytest.fixture(scope="module")
def harness(tmp_path_factory):
    exe = tmp_path_factory.mktemp("roku") / "roku_harness.exe"
    subprocess.run([GCC, "-Wall", "-Werror", "-I", str(ROOT / "src"),
                    "-o", str(exe),
                    str(ROOT / "tests" / "host" / "roku_harness.c")],
                   check=True)
    return exe


def maps(exe, codes):
    inp = "\n".join(f"{c:08x}" for c in codes) + "\n"
    out = subprocess.run([str(exe)], input=inp, capture_output=True,
                         text=True, check=True)
    return [int(x) for x in out.stdout.split()]


def test_both_toggle_phases_map_same(harness):
    # cmd-byte bit7 clear vs set — both are the same physical button.
    assert maps(harness, [0xD52AC7EA, 0x55AAC7EA]) == [PLAYPAUSE, PLAYPAUSE]  # OK
    assert maps(harness, [0xD22DC7EA, 0x52ADC7EA]) == [NEXT, NEXT]            # RIGHT
    assert maps(harness, [0x619EC7EA, 0xE11EC7EA]) == [PREV, PREV]            # LEFT
    assert maps(harness, [0xDF20C7EA, 0x5FA0C7EA]) == [MUTE, MUTE]            # MUTE


def test_all_actions(harness):
    assert maps(harness, [
        0xD52AC7EA,  # OK -> PLAYPAUSE
        0xB34CC7EA,  # PLAY -> PLAYPAUSE
        0xD22DC7EA,  # RIGHT -> NEXT
        0x619EC7EA,  # LEFT -> PREV
        0xAA55C7EA,  # FASTFWD -> SEEK_FWD
        0x4BB4C7EA,  # REWIND -> SEEK_BACK
        0xF00FC7EA,  # VOL_UP
        0xEF10C7EA,  # VOL_DOWN
        0xDF20C7EA,  # MUTE button -> MUTE
        0xE817C7EA,  # POWER
    ]) == [PLAYPAUSE, PLAYPAUSE, NEXT, PREV, SEEK_FWD, SEEK_BACK,
           VOL_UP, VOL_DOWN, MUTE, POWER]


def test_star_maps_output(harness):
    # IR_ROKU_STAR = 0x9361C7EA; toggle phase flips cmd-byte bit7 -> 0x13E1C7EA
    assert maps(harness, [0x9361C7EA, 0x13E1C7EA]) == [OUTPUT, OUTPUT]


def test_nav_buttons_map(harness):
    assert maps(harness, [0x6699C7EA]) == [UP]      # UP
    assert maps(harness, [0xCC33C7EA]) == [DOWN]    # DOWN
    assert maps(harness, [0xFC03C7EA]) == [HOME]    # HOME
    assert maps(harness, [0x9966C7EA]) == [BACK]    # BACK


def test_sleep_maps(harness):
    # SLEEP captured on bench: both toggle phases map to SLEEP (cmd7 0x62).
    assert maps(harness, [0x9D62C7EA, 0x1DE2C7EA]) == [SLEEP, SLEEP]


def test_foreign_rejected(harness):
    assert maps(harness, [0x12345678]) == [NONE]    # wrong address
