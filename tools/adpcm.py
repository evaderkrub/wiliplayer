# tools/adpcm.py - IMA-ADPCM (mono, 4-bit) encoder/decoder.
# Stream format (mirror of src/audio/adpcm.c - change both or neither):
# headerless nibble stream, LOW nibble first, initial predictor 0 / step index 0.

STEP_TABLE = [
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499,
    2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630,
    9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
    27086, 29794, 32767,
]
INDEX_TABLE = [-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8]


def _step(predictor, step_index, nibble):
    """Shared decoder-side state update; integer math mirrors adpcm.c exactly."""
    step = STEP_TABLE[step_index]
    diff = step >> 3
    if nibble & 1:
        diff += step >> 2
    if nibble & 2:
        diff += step >> 1
    if nibble & 4:
        diff += step
    predictor = predictor - diff if (nibble & 8) else predictor + diff
    predictor = max(-32768, min(32767, predictor))
    step_index = max(0, min(88, step_index + INDEX_TABLE[nibble]))
    return predictor, step_index


def encode(pcm):
    """pcm: iterable of int16 -> ADPCM bytes (low nibble first)."""
    predictor, step_index = 0, 0
    out = bytearray()
    low = True
    for sample in pcm:
        delta = sample - predictor
        nib = 8 if delta < 0 else 0
        if delta < 0:
            delta = -delta
        step = STEP_TABLE[step_index]
        if delta >= step:
            nib |= 4
            delta -= step
        if delta >= step >> 1:
            nib |= 2
            delta -= step >> 1
        if delta >= step >> 2:
            nib |= 1
        predictor, step_index = _step(predictor, step_index, nib)
        if low:
            out.append(nib)
        else:
            out[-1] |= nib << 4
        low = not low
    return bytes(out)


def decode(data, n):
    """ADPCM bytes -> list of up to n int16 samples (fewer if data runs out)."""
    predictor, step_index = 0, 0
    out = []
    for i in range(min(n, len(data) * 2)):
        byte = data[i >> 1]
        nib = (byte >> 4) if (i & 1) else (byte & 0xF)
        predictor, step_index = _step(predictor, step_index, nib)
        out.append(predictor)
    return out


def scan_states(blob, byte_offsets):
    """Decoder state (predictor, step_index) after each prefix length in
    byte_offsets (sorted ascending). Single pass over the nibble stream."""
    states = []
    predictor, step_index = 0, 0
    want = list(byte_offsets)
    wi = 0
    for pos in range(len(blob) + 1):
        while wi < len(want) and want[wi] == pos:
            states.append((predictor, step_index))
            wi += 1
        if pos == len(blob):
            break
        b = blob[pos]
        predictor, step_index = _step(predictor, step_index, b & 0x0F)
        predictor, step_index = _step(predictor, step_index, b >> 4)
    while wi < len(want):                      # offsets past the end clamp
        states.append((predictor, step_index))
        wi += 1
    return states
