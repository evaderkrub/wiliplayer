# tools/fwmv_format.py
import struct

MAGIC = b"FWMV"
HEADER_SIZE = 64

CODEC_MJPEG = 1
CODEC_RAW565 = 2
CODEC_RLE565 = 3

FLAG_AUDIO = 1 << 0
AUDIO_IMA_ADPCM = 1

# 4s magic, then little-endian fields, padded to 64 bytes.
#  version u16, flags u16, codec u16, width u16, height u16,
#  fps_num u16, fps_den u16, frame_count u32,
#  index_offset u32, data_offset u32, audio_offset u32,
#  audio_codec u16, audio_rate u16, audio_size u32, audio_samples u32
_base = struct.calcsize("<4sHHHHHHHIIIIHHII")   # = 46
_remaining = HEADER_SIZE - _base                # = 18
_pad_words = _remaining // 4                    # = 4
_pad_leftover = _remaining % 4                  # = 2

HEADER_STRUCT = "<4sHHHHHHHIIIIHHII" + ("I" * _pad_words) + ("x" * _pad_leftover)

assert struct.calcsize(HEADER_STRUCT) == HEADER_SIZE, (
    f"HEADER_STRUCT size is {struct.calcsize(HEADER_STRUCT)}, expected {HEADER_SIZE}"
)


def pack_header(*, version, flags, codec, width, height, fps_num, fps_den,
                frame_count, index_offset, data_offset, audio_offset,
                audio_codec=0, audio_rate=0, audio_size=0, audio_samples=0):
    pad = [0] * _pad_words
    return struct.pack(HEADER_STRUCT, MAGIC, version, flags, codec, width, height,
                       fps_num, fps_den, frame_count, index_offset, data_offset,
                       audio_offset, audio_codec, audio_rate, audio_size,
                       audio_samples, *pad)


def parse_header(buf):
    vals = struct.unpack(HEADER_STRUCT, buf[:HEADER_SIZE])
    keys = ["magic", "version", "flags", "codec", "width", "height", "fps_num", "fps_den",
            "frame_count", "index_offset", "data_offset", "audio_offset",
            "audio_codec", "audio_rate", "audio_size", "audio_samples"]
    return dict(zip(keys, vals[:16]))


# ---- FWMV v2: interleaved record stream (no index table) ----
VERSION_V2 = 2
REC_VIDEO = 1
REC_AUDIO = 2
REC_END = 0xFFFF
RECORD_HDR_SIZE = 8                 # <HHI: type, reserved, size
MAX_RECORD_PAYLOAD = 65536


def record_padding(size):
    return (4 - size % 4) % 4


def pack_record(rtype, payload=b""):
    if len(payload) > MAX_RECORD_PAYLOAD:
        raise ValueError(f"record payload {len(payload)} exceeds {MAX_RECORD_PAYLOAD}")
    return (struct.pack("<HHI", rtype, 0, len(payload))
            + bytes(payload) + b"\x00" * record_padding(len(payload)))


def iter_records(blob, offset):
    """Yield (type, payload) from a v2 record stream, ending after REC_END."""
    while True:
        rtype, _res, size = struct.unpack_from("<HHI", blob, offset)
        offset += RECORD_HDR_SIZE
        payload = bytes(blob[offset:offset + size])
        offset += size + record_padding(size)
        yield rtype, payload
        if rtype == REC_END:
            return


# ---- FWMV v2 seek index (appended after REC_END; header.index_offset) ----
# Layout: b"FWIX" + u32 count + count * 16-byte entries. An entry pins a
# video-record boundary: frame_no of the next VIDEO record, its absolute file
# offset, the ADPCM bytes delivered in records before that offset, and the
# reference decoder state after those bytes (so playback can enter the
# headerless stateful ADPCM stream mid-file with zero glitch).
INDEX_MAGIC = b"FWIX"
INDEX_ENTRY_STRUCT = "<IIIhBB"     # frame_no, file_offset, audio_bytes_before,
                                   # adpcm_predictor, adpcm_step_index, pad
INDEX_ENTRY_SIZE = struct.calcsize(INDEX_ENTRY_STRUCT)   # = 16
INDEX_MAX_ENTRIES = 600


def index_size(n_entries):
    return 8 + n_entries * INDEX_ENTRY_SIZE


def pack_index(entries):
    out = INDEX_MAGIC + struct.pack("<I", len(entries))
    for e in entries:
        out += struct.pack(INDEX_ENTRY_STRUCT, e["frame_no"], e["file_offset"],
                           e["audio_bytes_before"], e["adpcm_predictor"],
                           e["adpcm_step_index"], 0)
    return out


def parse_index(blob, offset):
    if blob[offset:offset + 4] != INDEX_MAGIC:
        return []
    (count,) = struct.unpack_from("<I", blob, offset + 4)
    entries = []
    for i in range(count):
        f, o, a, p, s, _pad = struct.unpack_from(
            INDEX_ENTRY_STRUCT, blob, offset + 8 + i * INDEX_ENTRY_SIZE)
        entries.append(dict(frame_no=f, file_offset=o, audio_bytes_before=a,
                            adpcm_predictor=p, adpcm_step_index=s))
    return entries
