# tests/test_fwmv_pack.py
import struct, re, pathlib
from tools import fwmv_format as F
from tools import pack_fwmv


def test_header_size_is_64():
    assert F.HEADER_SIZE == 64
    assert struct.calcsize(F.HEADER_STRUCT) == 64


def test_c_header_matches_python():
    c = (pathlib.Path(__file__).parent.parent / "src" / "video" / "fwmv.h").read_text()
    assert 'FWMV_MAGIC' in c
    assert re.search(r'FWMV_HEADER_SIZE\s+64', c)
    assert F.MAGIC == b"FWMV"
    assert re.search(r'FWMV_CODEC_MJPEG\s+1\b', c)
    assert re.search(r'FWMV_CODEC_RAW565\s+2\b', c)
    assert re.search(r'FWMV_CODEC_RLE565\s+3\b', c)
    assert re.search(r'FWMV_FLAG_AUDIO\s+\(1u\s*<<\s*0\)', c)
    assert re.search(r'FWMV_VERSION_2\s+2\b', c)
    assert re.search(r'FWMV_REC_VIDEO\s+1\b', c)
    assert re.search(r'FWMV_REC_AUDIO\s+2\b', c)
    assert re.search(r'FWMV_REC_END\s+0xFFFF', c)
    assert re.search(r'FWMV_MAX_RECORD\s+65536', c)
    assert 'fwmv_record_hdr_t' in c



def test_make_flash_uf2_blocks(tmp_path):
    from tools import make_flash_uf2
    payload = bytes(range(256)) * 10   # 2560 bytes
    src = tmp_path / "clip.fwmv"; src.write_bytes(payload)
    out = tmp_path / "clip.uf2"
    make_flash_uf2.convert(src, out, base_addr=0x10000000)
    blob = out.read_bytes()
    assert len(blob) % 512 == 0
    first = struct.unpack_from("<II", blob, 0)
    assert first[0] == 0x0A324655
    assert first[1] == 0x9E5D5157
    target_addr = struct.unpack_from("<I", blob, 12)[0]
    assert target_addr == 0x10000000
    family_id = struct.unpack_from("<I", blob, 28)[0]
    assert family_id == 0xE48BFF59
    magic_end = struct.unpack_from("<I", blob, 508)[0]  # last 4 bytes of the 512-byte block 0
    assert magic_end == 0x0AB16F30


def test_make_flash_uf2_default_base_is_movie_offset(tmp_path):
    # Stage 1 flash layout: program at 0x10000000, movie at 0x10100000.
    src = tmp_path / "blob.bin"
    src.write_bytes(b"\xAB" * 1000)
    out = tmp_path / "blob.uf2"
    from tools.make_flash_uf2 import convert
    convert(str(src), str(out))
    first_block = out.read_bytes()[:32]
    import struct
    addr = struct.unpack("<I", first_block[12:16])[0]
    assert addr == 0x10100000


def test_header_audio_fields_roundtrip():
    h = F.pack_header(version=1, flags=F.FLAG_AUDIO, codec=1, width=480, height=270,
                      fps_num=15, fps_den=1, frame_count=10, index_offset=64,
                      data_offset=144, audio_offset=5000,
                      audio_codec=F.AUDIO_IMA_ADPCM, audio_rate=16000,
                      audio_size=1234, audio_samples=2468)
    assert len(h) == 64
    d = F.parse_header(h)
    assert d["audio_codec"] == F.AUDIO_IMA_ADPCM
    assert d["audio_rate"] == 16000
    assert d["audio_size"] == 1234
    assert d["audio_samples"] == 2468


def test_header_audio_fields_default_zero():
    h = F.pack_header(version=1, flags=0, codec=1, width=480, height=270,
                      fps_num=15, fps_den=1, frame_count=1, index_offset=64,
                      data_offset=72, audio_offset=0)
    d = F.parse_header(h)
    assert d["audio_codec"] == 0 and d["audio_rate"] == 0
    assert d["audio_size"] == 0 and d["audio_samples"] == 0


def test_c_header_has_audio_fields():
    c = (pathlib.Path(__file__).parent.parent / "src" / "video" / "fwmv.h").read_text()
    assert re.search(r'FWMV_AUDIO_IMA_ADPCM\s+1\b', c)
    for field in ["audio_codec", "audio_rate", "audio_size", "audio_samples"]:
        assert field in c, f"fwmv.h missing {field}"


def test_adpcm_roundtrip_sine_snr():
    import math
    from tools import adpcm
    n = 8000
    pcm = [int(8000 * math.sin(2 * math.pi * 440 * i / 16000)) for i in range(n)]
    enc = adpcm.encode(pcm)
    assert len(enc) == (n + 1) // 2          # 4 bits per sample, low nibble first
    dec = adpcm.decode(enc, n)
    assert len(dec) == n
    sig = sum(s * s for s in pcm)
    err = sum((s - d) ** 2 for s, d in zip(pcm, dec))
    snr_db = 10 * math.log10(sig / err)
    assert snr_db > 20, f"ADPCM SNR too low: {snr_db:.1f} dB"


def test_adpcm_silence_stays_quiet():
    from tools import adpcm
    dec = adpcm.decode(adpcm.encode([0] * 100), 100)
    assert all(abs(s) <= 2 for s in dec)


def test_adpcm_decode_stops_at_data_end():
    from tools import adpcm
    enc = adpcm.encode([100] * 10)           # 5 bytes
    assert len(adpcm.decode(enc, 999)) == 10




def test_v2_record_pack_and_iter():
    blob = (F.pack_record(F.REC_VIDEO, b"abc")          # 3 bytes -> 1 pad
            + F.pack_record(F.REC_AUDIO, b"12345678")   # 8 bytes -> 0 pad
            + F.pack_record(F.REC_END))
    assert len(blob) == (8 + 3 + 1) + (8 + 8) + 8
    recs = list(F.iter_records(blob, 0))
    assert recs == [(F.REC_VIDEO, b"abc"), (F.REC_AUDIO, b"12345678"),
                    (F.REC_END, b"")]


def test_v2_record_alignment():
    for n in range(9):
        r = F.pack_record(F.REC_VIDEO, b"x" * n)
        assert len(r) % 4 == 0
        rtype, payload = next(F.iter_records(r + F.pack_record(F.REC_END), 0))
        assert payload == b"x" * n


def test_v2_record_payload_cap():
    import pytest
    F.pack_record(F.REC_VIDEO, b"x" * F.MAX_RECORD_PAYLOAD)   # at cap: OK
    with pytest.raises(ValueError):
        F.pack_record(F.REC_VIDEO, b"x" * (F.MAX_RECORD_PAYLOAD + 1))


def _walk(out_path):
    blob = pathlib.Path(out_path).read_bytes()
    hdr = F.parse_header(blob)
    recs = list(F.iter_records(blob, hdr["data_offset"]))
    return blob, hdr, recs


def test_pack_v2_layout_and_interleave(tmp_path):
    from tools import adpcm
    frames = [bytes([i]) * (10 + i) for i in range(30)]          # 2 s at 15 fps
    pcm = [(i * 37) % 2048 - 1024 for i in range(32000)]         # 2 s at 16 kHz
    out = tmp_path / "a.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    blob, hdr, recs = _walk(out)
    assert hdr["version"] == F.VERSION_V2
    assert hdr["index_offset"] != 0 and hdr["audio_offset"] == 0   # v2 seek index appended
    assert hdr["frame_count"] == 30
    assert hdr["audio_samples"] == 32000
    assert recs[-1] == (F.REC_END, b"")
    # 1 s lead at 15 fps: the first 15 records are AUDIO
    assert all(t == F.REC_AUDIO for t, _ in recs[:15])
    videos = [p for t, p in recs if t == F.REC_VIDEO]
    audio = b"".join(p for t, p in recs if t == F.REC_AUDIO)
    assert videos == frames
    assert audio == adpcm.encode(pcm)                  # chunks concat to the blob
    assert hdr["audio_size"] == len(audio)
    # steady state: V_i is followed by A_{i+15} while audio chunks remain
    assert recs[15][0] == F.REC_VIDEO and recs[16][0] == F.REC_AUDIO


def test_pack_v2_no_audio(tmp_path):
    frames = [b"\x01\x02", b"\x03"]
    out = tmp_path / "b.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1)
    _, hdr, recs = _walk(out)
    assert hdr["flags"] == 0 and hdr["audio_size"] == 0
    assert [t for t, _ in recs] == [F.REC_VIDEO, F.REC_VIDEO, F.REC_END]


def test_pack_v2_audio_shorter_pads_silence(tmp_path):
    frames = [b"x" * 10] * 15                     # 1 s of video
    pcm = [500] * 8000                            # 0.5 s of audio
    out = tmp_path / "c.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000)
    _, hdr, _ = _walk(out)
    assert hdr["audio_samples"] == 16000          # padded to full video length
    assert hdr["audio_size"] == 8000


def test_pack_v2_budget_trims_whole_frames(tmp_path):
    frames = [b"f" * 1000] * 100
    pcm = [0] * (100 * 16000 // 15 + 100)
    out = tmp_path / "d.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=15, fps_den=1, audio_pcm=pcm, audio_rate=16000,
                   max_bytes=40000)
    blob, hdr, recs = _walk(out)
    assert len(blob) <= 40000
    n = hdr["frame_count"]
    assert 0 < n < 100
    # exactness: one more frame would not have fit
    out2 = tmp_path / "e.fwmv"
    pack_fwmv.pack(frames[:n + 1], out2, codec=F.CODEC_MJPEG, width=480,
                   height=270, fps_num=15, fps_den=1,
                   audio_pcm=pcm, audio_rate=16000)
    assert out2.stat().st_size > 40000


def test_pack_v2_rejects_oversized_frame(tmp_path):
    import pytest
    frames = [b"x" * (F.MAX_RECORD_PAYLOAD + 1)]
    with pytest.raises(ValueError):
        pack_fwmv.pack(frames, tmp_path / "f.fwmv", codec=F.CODEC_MJPEG,
                       width=480, height=270, fps_num=15, fps_den=1)


def test_pack_v2_fractional_rate(tmp_path):
    # 30000/1001 exercises fps_den > 1 in the chunk-boundary math.
    from tools import adpcm
    frames = [bytes([i & 0xFF]) * 20 for i in range(60)]
    pcm = [(i * 13) % 1024 - 512 for i in range(40000)]
    out = tmp_path / "frac.fwmv"
    pack_fwmv.pack(frames, out, codec=F.CODEC_MJPEG, width=480, height=270,
                   fps_num=30000, fps_den=1001, audio_pcm=pcm, audio_rate=16000)
    blob, hdr, recs = _walk(out)
    n_samples = 60 * 1001 * 16000 // 30000
    assert hdr["audio_samples"] == n_samples
    videos = [p for t, p in recs if t == F.REC_VIDEO]
    audio = b"".join(p for t, p in recs if t == F.REC_AUDIO)
    assert videos == frames
    padded = (pcm[:n_samples] + [0] * n_samples)[:n_samples]
    assert audio == adpcm.encode(padded)
    # zero-length AUDIO records (if any) are part of the contract
    for t, p in recs:
        if t == F.REC_AUDIO:
            assert isinstance(p, bytes)
