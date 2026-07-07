# tools/pack_fwmv.py
import pathlib
from tools import fwmv_format as F
from tools import adpcm


def _audio_samples_for(n_frames, fps_num, fps_den, audio_rate):
    return n_frames * fps_den * audio_rate // fps_num


def _lead_frames(fps_num, fps_den):
    """1 second of audio lead, in frames (ceil)."""
    return -(-fps_num // fps_den)


def _index_entry_frames(n_frames, fps_num, fps_den):
    """Frame numbers that get index entries: the first frame of every
    interval_s-second tick, where interval_s grows so the table never
    exceeds INDEX_MAX_ENTRIES."""
    dur_s = n_frames * fps_den // fps_num
    interval_s = max(1, -(-dur_s // F.INDEX_MAX_ENTRIES)) if dur_s else 1
    out = []
    k = 0
    while True:
        fk = -(-k * fps_num // fps_den)        # ceil: first frame at second k
        if fk >= n_frames:
            break
        out.append(fk)
        k += interval_s
    return out


def _audio_chunks(audio_blob, n_frames, fps_num, fps_den, audio_rate):
    """Cut the ADPCM blob at per-frame byte boundaries; last chunk takes the rest."""
    bounds = [(_audio_samples_for(i, fps_num, fps_den, audio_rate)) // 2
              for i in range(n_frames)] + [len(audio_blob)]
    return [audio_blob[bounds[i]:bounds[i + 1]] for i in range(n_frames)]


def _v2_size(frames, fps_num, fps_den, audio_rate, has_audio):
    """Exact v2 file size for these frames (audio re-cut for this frame count)."""
    total = F.HEADER_SIZE + F.RECORD_HDR_SIZE          # header + END record
    for fr in frames:
        total += F.RECORD_HDR_SIZE + len(fr) + F.record_padding(len(fr))
    if has_audio:
        n = len(frames)
        abytes = (_audio_samples_for(n, fps_num, fps_den, audio_rate) + 1) // 2
        bounds = [(_audio_samples_for(i, fps_num, fps_den, audio_rate)) // 2
                  for i in range(n)] + [abytes]
        for i in range(n):
            c = bounds[i + 1] - bounds[i]
            total += F.RECORD_HDR_SIZE + c + F.record_padding(c)
    total += F.index_size(len(_index_entry_frames(len(frames), fps_num, fps_den)))
    return total


def fit_frame_count(frames, fps_num, fps_den, audio_rate, max_bytes, has_audio):
    """Largest n so the v2 file for frames[:n] fits max_bytes."""
    best = 0
    for n in range(1, len(frames) + 1):
        if _v2_size(frames[:n], fps_num, fps_den, audio_rate, has_audio) <= max_bytes:
            best = n
        else:
            break
    return best


def pack(frames, out_path, *, codec, width, height, fps_num, fps_den,
         flags=0, audio_pcm=None, audio_rate=16000, max_bytes=None):
    """Write an FWMV v2 file: header + interleaved record stream (1 s audio
    lead) + END. frames: list of encoded frame bytes. audio_pcm: mono int16
    samples or None. max_bytes: keep the largest whole-frame prefix that fits
    (audio trimmed to the same duration); 0/None = unlimited."""
    if codec != F.CODEC_MJPEG:
        raise ValueError("FWMV v2 is MJPEG-only")
    has_audio = audio_pcm is not None
    if max_bytes:
        n = fit_frame_count(frames, fps_num, fps_den, audio_rate, max_bytes, has_audio)
        if n == 0:
            raise ValueError(f"not even one frame fits in {max_bytes} bytes")
        frames = frames[:n]

    audio_blob = b""
    audio_samples = 0
    chunks = []
    if has_audio:
        flags |= F.FLAG_AUDIO
        audio_samples = _audio_samples_for(len(frames), fps_num, fps_den, audio_rate)
        pcm = list(audio_pcm[:audio_samples])
        pcm += [0] * (audio_samples - len(pcm))   # pad if source audio is short
        audio_blob = adpcm.encode(pcm)
        chunks = _audio_chunks(audio_blob, len(frames), fps_num, fps_den, audio_rate)

    n = len(frames)
    lead = min(_lead_frames(fps_num, fps_den), n) if has_audio else 0
    entry_frames = _index_entry_frames(n, fps_num, fps_den)
    entries = []
    audio_bytes_emitted = 0
    ei = 0
    stream = bytearray()
    for i in range(lead):
        stream += F.pack_record(F.REC_AUDIO, chunks[i])
        audio_bytes_emitted += len(chunks[i])
    for i, fr in enumerate(frames):
        if ei < len(entry_frames) and i == entry_frames[ei]:
            entries.append(dict(frame_no=i,
                                file_offset=F.HEADER_SIZE + len(stream),
                                audio_bytes_before=audio_bytes_emitted,
                                adpcm_predictor=0, adpcm_step_index=0))
            ei += 1
        stream += F.pack_record(F.REC_VIDEO, fr)
        j = i + lead
        if has_audio and j < n:
            stream += F.pack_record(F.REC_AUDIO, chunks[j])
            audio_bytes_emitted += len(chunks[j])
    stream += F.pack_record(F.REC_END)
    index_offset = F.HEADER_SIZE + len(stream)
    if has_audio and entries:
        states = adpcm.scan_states(
            audio_blob, [e["audio_bytes_before"] for e in entries])
        for e, (p, s) in zip(entries, states):
            e["adpcm_predictor"] = p
            e["adpcm_step_index"] = s
    stream += F.pack_index(entries)

    header = F.pack_header(version=F.VERSION_V2, flags=flags, codec=codec,
                           width=width, height=height, fps_num=fps_num,
                           fps_den=fps_den, frame_count=n,
                           index_offset=index_offset, data_offset=F.HEADER_SIZE,
                           audio_offset=0,
                           audio_codec=F.AUDIO_IMA_ADPCM if has_audio else 0,
                           audio_rate=audio_rate if has_audio else 0,
                           audio_size=len(audio_blob), audio_samples=audio_samples)
    pathlib.Path(out_path).write_bytes(bytes(header) + bytes(stream))
    return n


def main(argv=None):
    import argparse, array, glob, os
    ap = argparse.ArgumentParser()
    ap.add_argument("--frames-dir", required=True, help="dir of frameNNNNN.jpg")
    ap.add_argument("--out", required=True)
    ap.add_argument("--codec", type=int, default=F.CODEC_MJPEG)
    ap.add_argument("--width", type=int, required=True)
    ap.add_argument("--height", type=int, required=True)
    ap.add_argument("--fps-num", type=int, default=15)
    ap.add_argument("--fps-den", type=int, default=1)
    ap.add_argument("--audio", help="mono s16le PCM file (from ffmpeg -f s16le)")
    ap.add_argument("--audio-rate", type=int, default=16000)
    ap.add_argument("--max-bytes", type=int, default=None,
                    help="trim to the largest whole-frame prefix that fits (0/omitted = unlimited)")
    a = ap.parse_args(argv)
    files = sorted(glob.glob(os.path.join(a.frames_dir, "frame*.jpg")))
    if not files:
        ap.error(f"No frame*.jpg files found in {a.frames_dir!r}")
    frames = [pathlib.Path(f).read_bytes() for f in files]

    audio_pcm = None
    if a.audio:
        pcm = array.array("h")
        raw = pathlib.Path(a.audio).read_bytes()
        pcm.frombytes(raw[: len(raw) // 2 * 2])
        audio_pcm = pcm

    n = pack(frames, a.out, codec=a.codec, width=a.width, height=a.height,
             fps_num=a.fps_num, fps_den=a.fps_den,
             audio_pcm=audio_pcm, audio_rate=a.audio_rate,
             max_bytes=a.max_bytes or None)

    size = os.path.getsize(a.out)
    dur = n * a.fps_den / a.fps_num
    dropped = len(frames) - n
    rate_kbs = size / dur / 1024 if dur else 0
    print(f"packed {n} frames ({dur:.1f} s, {rate_kbs:.0f} KB/s avg) -> {a.out} "
          f"({size} bytes)"
          + (f", dropped {dropped} frames to fit budget" if dropped else ""))


if __name__ == "__main__":
    main()
