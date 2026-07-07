# tests/test_fwmv_index.py — FWMV v2 seek index: packer emission + layout.
import pathlib, re, struct
from tools import fwmv_format as F
from tools import pack_fwmv, adpcm


def _mk(tmp_path, n_frames=45, fps=15, name="i.fwmv"):
    frames = [bytes([i & 0xFF]) * (20 + i % 7) for i in range(n_frames)]
    pcm = [(i * 31) % 4096 - 2048 for i in range(n_frames * 16000 // fps)]
    out = tmp_path / name
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=fps, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    blob = out.read_bytes()
    return blob, F.parse_header(blob)


def test_index_present_and_parses(tmp_path):
    blob, hdr = _mk(tmp_path)
    assert hdr["index_offset"] != 0
    idx = F.parse_index(blob, hdr["index_offset"])
    assert [e["frame_no"] for e in idx] == [0, 15, 30]   # 3 s @ 15 fps


def test_index_offsets_land_on_video_records(tmp_path):
    blob, hdr = _mk(tmp_path)
    for e in F.parse_index(blob, hdr["index_offset"]):
        rtype, _res, _size = struct.unpack_from("<HHI", blob, e["file_offset"])
        assert rtype == F.REC_VIDEO


def test_index_audio_bytes_and_state_match_stream(tmp_path):
    blob, hdr = _mk(tmp_path)
    idx = F.parse_index(blob, hdr["index_offset"])
    for e in idx:
        off = hdr["data_offset"]
        abytes = 0
        while off < e["file_offset"]:
            rtype, _res, size = struct.unpack_from("<HHI", blob, off)
            if rtype == F.REC_AUDIO:
                abytes += size
            off += F.RECORD_HDR_SIZE + size + F.record_padding(size)
        assert off == e["file_offset"]            # entry IS a record boundary
        assert abytes == e["audio_bytes_before"]
    audio = b"".join(p for t, p in F.iter_records(blob, hdr["data_offset"])
                     if t == F.REC_AUDIO)
    states = adpcm.scan_states(audio, [e["audio_bytes_before"] for e in idx])
    for e, (pred, step) in zip(idx, states):
        assert e["adpcm_predictor"] == pred
        assert e["adpcm_step_index"] == step


def test_index_entry_zero_audio_is_the_lead(tmp_path):
    blob, hdr = _mk(tmp_path)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert idx[0]["audio_bytes_before"] > 0       # the 1 s lead precedes V_0


def test_no_audio_file_still_indexed(tmp_path):
    frames = [b"xy" * 10] * 30
    out = tmp_path / "na.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert [e["frame_no"] for e in idx] == [0, 15]
    assert all(e["audio_bytes_before"] == 0 for e in idx)


def test_long_file_coarsens_to_max_entries(tmp_path):
    frames = [b"z" * 5] * (15 * 1300)             # 1300 s at 15 fps
    out = tmp_path / "long.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    blob = out.read_bytes()
    hdr = F.parse_header(blob)
    idx = F.parse_index(blob, hdr["index_offset"])
    assert 0 < len(idx) <= F.INDEX_MAX_ENTRIES
    assert idx[1]["frame_no"] - idx[0]["frame_no"] >= 30   # >= 2 s spacing


def test_budget_still_respected_with_index(tmp_path):
    frames = [b"f" * 1000] * 100
    pcm = [0] * (100 * 16000 // 15 + 100)
    out = tmp_path / "d.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000,
                   max_bytes=40000)
    assert out.stat().st_size <= 40000


def test_scan_states_matches_naive_decode():
    pcm = [(i * 17) % 3000 - 1500 for i in range(8000)]
    blob = adpcm.encode(pcm)
    offs = [0, 1, 100, 4000, len(blob)]
    states = adpcm.scan_states(blob, offs)
    for off, (pred, step) in zip(offs, states):
        p, s = 0, 0
        for b in blob[:off]:
            p, s = adpcm._step(p, s, b & 0x0F)
            p, s = adpcm._step(p, s, b >> 4)
        assert (pred, step) == (p, s)


def test_c_header_matches_index_layout():
    c = (pathlib.Path(__file__).parent.parent / "src" / "video" / "fwmv.h").read_text()
    assert "fwmv_index_entry_t" in c
    assert "FWMV_INDEX_MAGIC" in c
    assert re.search(r'FWMV_INDEX_MAX\s+600', c)
    for field in ["frame_no", "file_offset", "audio_bytes_before",
                  "adpcm_predictor", "adpcm_step_index"]:
        assert field in c, f"fwmv.h missing {field}"
