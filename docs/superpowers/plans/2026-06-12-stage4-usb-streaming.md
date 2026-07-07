# Stage 4: USB Thumb-Drive Streaming Playback — Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Stream FWMV movies from a FAT-formatted USB thumb drive plugged into the FreeWili 2's on-board hub — no flashing step, no 15 MB / 2:20 length cap, alphabetical play-all playlist, hot-plug wait screen.

**Architecture:** New interleaved FWMV v2 format (one sequential record stream: per-frame VIDEO + AUDIO records, 1 s audio lead, END terminator). Core 1 produces bytes (TinyUSB host + FatFs, or a flash blob for the Gate A test rig) into a 128 KB SPSC ring; core 0 parses records, decodes MJPEG through the existing strip pipeline unchanged, and feeds a new chunked audio API. Audio stays the A/V master clock.

**Tech Stack:** RP2350B (display proc, 264 MHz), pico-sdk 2.2.0 (TinyUSB 0.18 host: `tinyusb_host` target, hub + MSC), FatFs R0.15 (vendored, read-only), pytest for the Python toolchain.

**Spec:** `docs/superpowers/specs/2026-06-12-stage4-usb-streaming-design.md`

---

## Critical invariants (read before touching anything)

- **NEVER remove the `asm volatile("nop")` guards in `src/display/st7796.c`** — the panel drops commands without them. Block-window RAMWR bursts are the only proven write shape; per-row writes get dropped. (Hard-won Stage 1/2 lessons.)
- **No UART, no USB-CDC.** All diagnostics via SEGGER RTT: `DIAG()` from `src/platform/diag.h`, viewed with `powershell -File tools/rtt.ps1 -Seconds N`. Prefix core-1 DIAG strings with `c1:` (RTT locking is not cross-core; rare interleaving is acceptable for diagnostics).
- **Audio**: RP2350 does NOT replicate 16-bit DMA writes across the PIO FIFO word — the 32-bit duplicated-sample frames in `audio.c:refill()` stay. The PIO divider stays locked to MCLK/256.
- Build: `powershell -File tools/build.ps1` (add `-Clean` after any CMake change). Output: `C:\buildfiles\movieplayer`. Flash firmware: `powershell -File tools/flash.ps1`. Flash movie blob: `powershell -File tools/flash_movie.ps1`. Python tests: `python -m pytest -q` from the repo root.
- Tasks marked **CHECKPOINT (user + hardware)** need the human at the device — stop and ask; do not claim the gate passed without their confirmation.

## File map

| File | Role |
|---|---|
| `tools/fwmv_format.py` | + v2 constants, record pack/iter helpers |
| `tools/pack_fwmv.py` | v2 packer rewrite (interleave, lead, budget, END) |
| `tools/decode_to_png.py` | v2 record walk |
| `tools/convert.ps1` | `-MaxBytes 0` = unlimited |
| `tests/test_fwmv_pack.py` | v2 tests replace v1 packer tests |
| `src/video/fwmv.h/.c` | v2 constants, `fwmv_record_hdr_t`, `fwmv_header_check`, `fwmv_v2_stream_length`; v1 index API deleted |
| `src/video/decoder.h` | slims to `decode_mjpeg_stream` only; `decoder.c`, `decode_raw.c` deleted |
| `src/audio/adpcm.h/.c` | + `adpcm_state_t`, `adpcm_decode_bytes` (old API deleted at cleanup) |
| `src/audio/audio.h/.c` | fed-stream API (`audio_stream_*`); flash-blob `audio_start` deleted at cleanup |
| `src/stream/stream_ring.h/.c` | NEW: 128 KB SPSC byte ring (core1 → core0) |
| `src/stream/source.h/.c` | NEW: source control block + session handshake helpers |
| `src/stream/source_flash.c` | NEW: Gate A core-1 source (flash blob → ring) |
| `src/stream/source_usb.c` | NEW: USB core-1 source (TinyUSB host + FatFs → ring) |
| `src/usb/tusb_config.h` | NEW: TinyUSB host config (hub + MSC) |
| `src/usb/msc_diskio.c` | NEW: FatFs diskio glue over `tuh_msc_read10` |
| `third_party/fatfs/` | NEW: vendored FatFs R0.15 (read-only config) |
| `src/display/font5x7.h/.c` | NEW: 5×7 ASCII font |
| `src/display/st7796.h/.c` | + `st7796_fill_screen`, `st7796_draw_text` |
| `src/player/player.h/.c` | rewrite: stream-fed record player + wait screen |
| `src/main.c` | rewrite: launch core 1, run `player_loop()` |
| `CMakeLists.txt`, `tools/build.ps1` | new sources, `tinyusb_host`, `pico_multicore`, `MOVIE_SOURCE_FLASH` option / `-SourceFlash` switch |

## FWMV v2 wire format (single source of truth)

- 64-byte header, unchanged struct, `version = 2`, `codec = 1` (MJPEG only). `index_offset = 0`, `audio_offset = 0`, `audio_size` = total ADPCM bytes (informational), `audio_rate`/`audio_codec`/`audio_samples` + `FWMV_FLAG_AUDIO` as in v1. Records start at `data_offset` (= 64).
- Record: `{u16 type; u16 reserved=0; u32 size}` then `size` payload bytes then 0–3 zero pad bytes to a 4-byte boundary (pad NOT counted in `size`). Types: `1` VIDEO (one whole JPEG), `2` AUDIO (ADPCM bytes), `0xFFFF` END (size 0, terminates the stream).
- Payload cap 65536 bytes.
- Audio split: ADPCM blob is cut at byte boundaries `B_i = (i * fps_den * audio_rate // fps_num) // 2` for i in 0..n−1; chunk i = bytes `[B_i, B_{i+1})`, last chunk runs to the blob end. The nibble stream is continuous across records (decoder state carries; resets only at file start).
- Interleave with a **1-second audio lead** (`L = ceil(fps_num / fps_den)` frames): records are `A_0 … A_{L−1}, V_0, A_L, V_1, A_{L+1}, …, V_{n−1−L}…V_{n−1}` (audio chunks exhaust L frames early; trailing videos have no paired audio), then `END`.

---

### Task 1: FWMV v2 record helpers (Python)

**Files:**
- Modify: `tools/fwmv_format.py`
- Test: `tests/test_fwmv_pack.py`

- [ ] **Step 1: Write the failing tests** — append to `tests/test_fwmv_pack.py`:

```python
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
```

- [ ] **Step 2: Run to verify failure**

Run: `python -m pytest tests/test_fwmv_pack.py -q -k v2_record`
Expected: FAIL — `AttributeError: module 'tools.fwmv_format' has no attribute 'pack_record'`

- [ ] **Step 3: Implement** — append to `tools/fwmv_format.py`:

```python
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
```

- [ ] **Step 4: Run all tests**

Run: `python -m pytest -q` — Expected: all PASS (old tests untouched).

- [ ] **Step 5: Commit**

```bash
git add tools/fwmv_format.py tests/test_fwmv_pack.py
git commit -m "feat: FWMV v2 record framing helpers (pack/iter, 4-byte aligned, 64KB cap)"
```

---

### Task 2: v2 packer (interleave + audio lead + budget)

**Files:**
- Modify: `tools/pack_fwmv.py` (rewrite `pack`/`fit_frame_count`)
- Test: `tests/test_fwmv_pack.py` (v2 tests replace v1 packer tests)

- [ ] **Step 1: Replace the obsolete v1 packer tests.** In `tests/test_fwmv_pack.py` DELETE `test_pack_roundtrip`, `test_pack_with_audio_layout`, `test_pack_budget_trims_whole_frames`, `test_pack_audio_shorter_than_video_pads_silence`, `test_pack_no_audio_unchanged`. Keep all header/adpcm/uf2 tests. ADD:

```python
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
    assert hdr["index_offset"] == 0 and hdr["audio_offset"] == 0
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
```

- [ ] **Step 2: Run to verify failure**

Run: `python -m pytest tests/test_fwmv_pack.py -q`
Expected: new `pack_v2` tests FAIL (v1 layout written / `VERSION_V2` interleave missing).

- [ ] **Step 3: Rewrite the packer.** Replace the whole of `tools/pack_fwmv.py` `fit_frame_count` and `pack` with:

```python
def _audio_samples_for(n_frames, fps_num, fps_den, audio_rate):
    return n_frames * fps_den * audio_rate // fps_num


def _lead_frames(fps_num, fps_den):
    """1 second of audio lead, in frames (ceil)."""
    return -(-fps_num // fps_den)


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
    (audio trimmed to the same duration)."""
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
    stream = bytearray()
    for i in range(lead):
        stream += F.pack_record(F.REC_AUDIO, chunks[i])
    for i, fr in enumerate(frames):
        stream += F.pack_record(F.REC_VIDEO, fr)
        j = i + lead
        if has_audio and j < n:
            stream += F.pack_record(F.REC_AUDIO, chunks[j])
    stream += F.pack_record(F.REC_END)

    header = F.pack_header(version=F.VERSION_V2, flags=flags, codec=codec,
                           width=width, height=height, fps_num=fps_num,
                           fps_den=fps_den, frame_count=n,
                           index_offset=0, data_offset=F.HEADER_SIZE,
                           audio_offset=0,
                           audio_codec=F.AUDIO_IMA_ADPCM if has_audio else 0,
                           audio_rate=audio_rate if has_audio else 0,
                           audio_size=len(audio_blob), audio_samples=audio_samples)
    pathlib.Path(out_path).write_bytes(bytes(header) + bytes(stream))
    return n
```

In `main()`, change the `--max-bytes` help to `"trim to the largest whole-frame prefix that fits (0/omitted = unlimited)"`, convert `--max-bytes 0` to `None` before calling `pack` (`max_bytes=a.max_bytes or None`), drop the removed `version=` kwarg, and extend the final print with the average bitrate:

```python
    rate_kbs = size / dur / 1024 if dur else 0
    print(f"packed {n} frames ({dur:.1f} s, {rate_kbs:.0f} KB/s avg) -> {a.out} "
          f"({size} bytes)"
          + (f", dropped {dropped} frames to fit budget" if dropped else ""))
```

- [ ] **Step 4: Run all tests**

Run: `python -m pytest -q` — Expected: all PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/pack_fwmv.py tests/test_fwmv_pack.py
git commit -m "feat: packer writes FWMV v2 interleaved records with 1s audio lead"
```

---

### Task 3: v2 in the side tools (decode_to_png, convert.ps1)

**Files:**
- Modify: `tools/decode_to_png.py:20-26` (index walk → record walk)
- Modify: `tools/convert.ps1:13` (allow `-MaxBytes 0`)

- [ ] **Step 1: Update `decode_to_png.py`.** Replace the frame loop (the `import struct` line and the `for i in range(...)` block) with:

```python
    n = 0
    for rtype, payload in F.iter_records(blob, hdr["data_offset"]):
        if rtype != F.REC_VIDEO:
            continue
        img = Image.open(io.BytesIO(payload))   # MJPEG frame is a JPEG
        img.save(outd / f"frame{n:05d}.png")
        n += 1
        if n >= a.max:
            break
    print(f"decoded {n} frames -> {outd}")
```

- [ ] **Step 2: Update `convert.ps1`.** The packer already treats `--max-bytes 0` as unlimited (Task 2). Gate the budget check so `-MaxBytes 0` skips it — replace the check line with:

```powershell
if ($MaxBytes -gt 0 -and $bytes -gt $MaxBytes) { throw "FWMV exceeds movie region - packer budget bug?" }
```

and gate the UF2 step the same way (a drive-sized file has no flash UF2):

```powershell
if ($MaxBytes -gt 0) {
    python -m tools.make_flash_uf2 --in "$OutDir/clip.fwmv" --out "$OutDir/clip_flash.uf2"
}
```

- [ ] **Step 3: Smoke-test the converter end-to-end** (produces the Gate A clip early):

Run: `powershell -File tools/convert.ps1`
Expected: ffmpeg runs, packer prints `packed N frames (...s, ... KB/s avg)`, no budget throw. Then `python -m tools.decode_to_png --in C:/buildfiles/movieplayer/movie/clip.fwmv --out-dir C:/buildfiles/movieplayer/movie/png --max 3` decodes 3 PNGs.

- [ ] **Step 4: Commit**

```bash
git add tools/decode_to_png.py tools/convert.ps1
git commit -m "feat: decode_to_png + convert.ps1 handle FWMV v2 (and unlimited size)"
```

---

### Task 4: C header — v2 constants, header check, stream length

**Files:**
- Modify: `src/video/fwmv.h`, `src/video/fwmv.c`
- Test: `tests/test_fwmv_pack.py` (`test_c_header_matches_python` extension)

- [ ] **Step 1: Write the failing test** — extend `test_c_header_matches_python` in `tests/test_fwmv_pack.py` with:

```python
    assert re.search(r'FWMV_VERSION_2\s+2\b', c)
    assert re.search(r'FWMV_REC_VIDEO\s+1\b', c)
    assert re.search(r'FWMV_REC_AUDIO\s+2\b', c)
    assert re.search(r'FWMV_REC_END\s+0xFFFF', c)
    assert re.search(r'FWMV_MAX_RECORD\s+65536', c)
    assert 'fwmv_record_hdr_t' in c
```

Run: `python -m pytest tests/test_fwmv_pack.py::test_c_header_matches_python -q` — Expected: FAIL.

- [ ] **Step 2: Update `src/video/fwmv.h`.** After the existing `FWMV_AUDIO_IMA_ADPCM` define, add:

```c
#define FWMV_VERSION_2    2

// v2 record stream (after data_offset): {type,reserved,size} + payload + pad-to-4.
#define FWMV_REC_VIDEO    1
#define FWMV_REC_AUDIO    2
#define FWMV_REC_END      0xFFFF
#define FWMV_MAX_RECORD   65536u
#define FWMV_REC_ALIGN    4u
```

Inside the existing `#pragma pack(push, 1)` block, after the index entry struct, add:

```c
typedef struct { uint16_t type; uint16_t reserved; uint32_t size; } fwmv_record_hdr_t;
```

After the existing static assert add:

```c
_Static_assert(sizeof(fwmv_record_hdr_t) == 8, "FWMV record header must be 8 bytes");
```

Leave the two v1 function declarations (`fwmv_open`, `fwmv_get_frame`) untouched for now — the old player still compiles until Task 9; they're deleted in Task 10. ADD below them:

```c
// Validate a v2 stream header (magic, version, MJPEG codec, sane fps/offsets).
// Dimension limits are the player's business. Returns 0 on success.
int fwmv_header_check(const fwmv_header_t *h);

// Byte length of a v2 stream (header through END record incl.), walking the
// records in a memory-mapped blob. 0 if invalid/unterminated within max_size.
uint32_t fwmv_v2_stream_length(const uint8_t *blob, uint32_t max_size);
```

- [ ] **Step 3: Implement in `src/video/fwmv.c`** (append; leave `fwmv_open`/`fwmv_get_frame` in place for now):

```c
int fwmv_header_check(const fwmv_header_t *h) {
    if (memcmp(h->magic, FWMV_MAGIC, 4) != 0) return -2;
    if (h->version != FWMV_VERSION_2) return -5;
    if (h->codec != FWMV_CODEC_MJPEG) return -6;
    if (h->fps_num == 0 || h->fps_den == 0) return -4;
    if (h->data_offset < FWMV_HEADER_SIZE) return -7;
    return 0;
}

uint32_t fwmv_v2_stream_length(const uint8_t *blob, uint32_t max_size) {
    if (max_size < FWMV_HEADER_SIZE) return 0;
    const fwmv_header_t *h = (const fwmv_header_t *)blob;
    if (fwmv_header_check(h) != 0) return 0;
    uint32_t off = h->data_offset;
    while (off + sizeof(fwmv_record_hdr_t) <= max_size) {
        const fwmv_record_hdr_t *r = (const fwmv_record_hdr_t *)(blob + off);
        off += sizeof *r;
        if (r->type == FWMV_REC_END) return off;
        if (r->size > FWMV_MAX_RECORD) return 0;
        uint32_t pad = (FWMV_REC_ALIGN - r->size % FWMV_REC_ALIGN) % FWMV_REC_ALIGN;
        off += r->size + pad;
    }
    return 0;
}
```

- [ ] **Step 4: Verify** — `python -m pytest -q` all PASS, and `powershell -File tools/build.ps1` builds green (firmware otherwise unchanged).

- [ ] **Step 5: Commit**

```bash
git add src/video/fwmv.h src/video/fwmv.c tests/test_fwmv_pack.py
git commit -m "feat: FWMV v2 record types + header check + stream-length walk (C)"
```

---

### Task 5: ADPCM streaming-state decoder (C)

**Files:**
- Modify: `src/audio/adpcm.h`, `src/audio/adpcm.c`

The v2 player feeds ADPCM in byte chunks; the decoder needs carry-over state with a bytes-in/samples-out call. Old `adpcm_dec_t` API stays until the cleanup task (the current `audio.c` still uses it).

- [ ] **Step 1: Add to `src/audio/adpcm.h`** (before `#endif`):

```c
// v2 streaming decoder: state only; data arrives in byte chunks (2 samples per
// byte, low nibble first). State carries across chunks; reset at file start.
typedef struct {
    int32_t predictor;
    int32_t step_index;
} adpcm_state_t;

void adpcm_state_reset(adpcm_state_t *st);

// Decode nbytes of ADPCM continuing `st`. dst must hold 2*nbytes samples.
// Returns the sample count (always 2*nbytes).
uint32_t adpcm_decode_bytes(adpcm_state_t *st, const uint8_t *src,
                            uint32_t nbytes, int16_t *dst);
```

- [ ] **Step 2: Implement in `src/audio/adpcm.c`.** The file already has the step/index tables and a per-nibble step function — reuse them (adapt the call if the existing helper's signature differs; the nibble math must stay byte-for-byte identical):

```c
void adpcm_state_reset(adpcm_state_t *st) {
    st->predictor = 0;
    st->step_index = 0;
}

uint32_t adpcm_decode_bytes(adpcm_state_t *st, const uint8_t *src,
                            uint32_t nbytes, int16_t *dst) {
    for (uint32_t i = 0; i < nbytes; i++) {
        uint8_t byte = src[i];
        // low nibble first, then high — same order as tools/adpcm.py
        for (int half = 0; half < 2; half++) {
            uint8_t nib = half ? (byte >> 4) : (byte & 0xF);
            // identical state update to the existing decoder's per-nibble step
            int32_t step = step_table[st->step_index];
            int32_t diff = step >> 3;
            if (nib & 1) diff += step >> 2;
            if (nib & 2) diff += step >> 1;
            if (nib & 4) diff += step;
            st->predictor += (nib & 8) ? -diff : diff;
            if (st->predictor > 32767) st->predictor = 32767;
            if (st->predictor < -32768) st->predictor = -32768;
            st->step_index += index_table[nib];
            if (st->step_index < 0) st->step_index = 0;
            if (st->step_index > 88) st->step_index = 88;
            *dst++ = (int16_t)st->predictor;
        }
    }
    return nbytes * 2;
}
```

(Use the table identifiers actually present in `adpcm.c` — if they're named differently, keep the existing names; do NOT duplicate the tables.)

- [ ] **Step 3: Build** — `powershell -File tools/build.ps1` — Expected: green.

- [ ] **Step 4: Commit**

```bash
git add src/audio/adpcm.h src/audio/adpcm.c
git commit -m "feat: chunk-fed ADPCM decoder with carry-over state"
```

---

### Task 6: Audio engine fed-stream API

**Files:**
- Modify: `src/audio/audio.h`, `src/audio/audio.c`

New source type `SRC_STREAM`: a 16 KB internal ADPCM ring fed by core 0, decoded in the existing DMA IRQ refill. Old `audio_start`/`audio_restart` stay until cleanup.

- [ ] **Step 1: Add to `src/audio/audio.h`** (before `#endif`):

```c
// ---- v2 fed-stream API (FWMV v2 record player) ----
// Lifecycle per file: audio_stream_start() -> audio_stream_feed()... ->
// audio_stream_go() (after the lead is buffered) -> more feeds during playback
// -> audio_stream_end() at END record -> audio_stop().

// Arm the stream source: resets the ADPCM ring, decoder state and counters.
// The engine stays silent until audio_stream_go().
void audio_stream_start(void);

// Append ADPCM bytes; returns how many were accepted (ring may be full).
uint32_t audio_stream_feed(const uint8_t *data, uint32_t len);

// Free bytes in the stream ring.
uint32_t audio_stream_space(void);

// Begin playback (prime + DMA start). Idempotent.
void audio_stream_go(void);

bool audio_stream_running(void);

// No more bytes will arrive for this file: a dry ring is end-of-track, not an
// underrun, from here on.
void audio_stream_end(void);

// PCM samples represented by all bytes fed since audio_stream_start().
uint64_t audio_stream_samples_fed(void);
```

- [ ] **Step 2: Implement in `src/audio/audio.c`.** Add `SRC_STREAM` to `audio_src_t`. After the existing source statics add:

```c
// ---- fed-stream source (FWMV v2): SPSC byte ring, core0 feeds, IRQ drains ----
#define ASTREAM_RING_SIZE 16384u                 // 2 s at 8 KB/s; power of two
#define ASTREAM_MASK (ASTREAM_RING_SIZE - 1u)
static uint8_t astream_ring[ASTREAM_RING_SIZE];
static volatile uint32_t astream_head, astream_tail;   // free-running indices
static volatile bool astream_started, astream_ended;
static uint64_t astream_fed_samples;             // core0-only (feed side)
static adpcm_state_t astream_dec;
static uint8_t astream_chunk[AUDIO_BUF_SAMPLES / 2];   // refill staging
```

Add a `SRC_STREAM` case to `refill()`:

```c
    case SRC_STREAM: {
        uint32_t avail = astream_head - astream_tail;
        uint32_t want = AUDIO_BUF_SAMPLES / 2;            // bytes for a full buffer
        uint32_t take = avail < want ? avail : want;
        uint32_t t = astream_tail;
        for (uint32_t i = 0; i < take; i++)
            astream_chunk[i] = astream_ring[(t + i) & ASTREAM_MASK];
        __dmb();
        astream_tail = t + take;
        n = adpcm_decode_bytes(&astream_dec, astream_chunk, take, scratch);
        if (gain_shift > 0)
            for (uint32_t i = 0; i < n; i++) scratch[i] >>= gain_shift;
        if (take < want && astream_started && !astream_ended) underrun_count++;
        break;
    }
```

(`__dmb()` needs `#include "hardware/sync.h"` — already included.)

Append the API functions:

```c
void audio_stream_start(void) {
    audio_stop();
    astream_head = astream_tail = 0;
    astream_started = false;
    astream_ended = false;
    astream_fed_samples = 0;
    adpcm_state_reset(&astream_dec);
    src = SRC_STREAM;
}

uint32_t audio_stream_space(void) {
    return ASTREAM_RING_SIZE - (astream_head - astream_tail);
}

uint32_t audio_stream_feed(const uint8_t *data, uint32_t len) {
    uint32_t space = audio_stream_space();
    if (len > space) len = space;
    uint32_t h = astream_head;
    for (uint32_t i = 0; i < len; i++)
        astream_ring[(h + i) & ASTREAM_MASK] = data[i];
    __dmb();
    astream_head = h + len;
    astream_fed_samples += 2ull * len;
    return len;
}

void audio_stream_go(void) {
    if (astream_started || src != SRC_STREAM) return;
    astream_started = true;
    prime_and_go();
}

bool audio_stream_running(void) {
    return src == SRC_STREAM && astream_started;
}

void audio_stream_end(void) {
    astream_ended = true;
}

uint64_t audio_stream_samples_fed(void) {
    return astream_fed_samples;
}
```

- [ ] **Step 3: Build** — `powershell -File tools/build.ps1` — Expected: green (new API unused so far).

- [ ] **Step 4: Commit**

```bash
git add src/audio/audio.h src/audio/audio.c
git commit -m "feat: audio engine fed-stream source (16KB ADPCM ring, lazy go)"
```

---

### Task 7: Stream ring + source control block + flash source

**Files:**
- Create: `src/stream/stream_ring.h`, `src/stream/stream_ring.c`
- Create: `src/stream/source.h`, `src/stream/source.c`
- Create: `src/stream/source_flash.c`

- [ ] **Step 1: `src/stream/stream_ring.h`:**

```c
// src/stream/stream_ring.h — SPSC byte ring: core 1 writes (source), core 0
// reads (player). Lock-free: free-running 32-bit indices + DMB barriers.
// sring_reset() is only safe while the consumer is parked (source handshake).
#ifndef STREAM_RING_H
#define STREAM_RING_H
#include <stdint.h>

#define STREAM_RING_SIZE (128u * 1024u)   // power of two

void     sring_reset(void);
uint32_t sring_avail(void);               // bytes readable (consumer view)
uint32_t sring_free(void);                // bytes writable (producer view)
uint32_t sring_write(const void *src, uint32_t n);  // copies up to n; returns written
uint32_t sring_read(void *dst, uint32_t n);         // copies up to n; returns read

#endif
```

- [ ] **Step 2: `src/stream/stream_ring.c`:**

```c
// src/stream/stream_ring.c
#include "stream/stream_ring.h"
#include "hardware/sync.h"
#include <string.h>

#define MASK (STREAM_RING_SIZE - 1u)

static uint8_t ring[STREAM_RING_SIZE];
static volatile uint32_t head, tail;      // free-running; head-tail = fill

void sring_reset(void) { head = tail = 0; __dmb(); }

uint32_t sring_avail(void) { return head - tail; }
uint32_t sring_free(void)  { return STREAM_RING_SIZE - (head - tail); }

uint32_t sring_write(const void *src, uint32_t n) {
    uint32_t space = sring_free();
    if (n > space) n = space;
    if (!n) return 0;
    uint32_t h = head & MASK;
    uint32_t first = STREAM_RING_SIZE - h;
    if (first > n) first = n;
    memcpy(ring + h, src, first);
    memcpy(ring, (const uint8_t *)src + first, n - first);
    __dmb();                              // data lands before the index moves
    head += n;
    return n;
}

uint32_t sring_read(void *dst, uint32_t n) {
    uint32_t avail = sring_avail();
    if (n > avail) n = avail;
    if (!n) return 0;
    __dmb();                              // index read before data read
    uint32_t t = tail & MASK;
    uint32_t first = STREAM_RING_SIZE - t;
    if (first > n) first = n;
    memcpy(dst, ring + t, first);
    if (n - first) memcpy((uint8_t *)dst + first, ring, n - first);
    __dmb();
    tail += n;
    return n;
}
```

- [ ] **Step 3: `src/stream/source.h`:**

```c
// src/stream/source.h — control block between the core-1 byte source and the
// core-0 player, plus the session handshake.
//
// Protocol: the producer bumps req_gen to abort the consumer's session (yank,
// rescan, skip). The consumer notices req_gen != its acked value, stops audio,
// parks, and sets ack_gen = req_gen. The producer waits for ack before
// sring_reset() — the only moment both sides are off the ring. skip_req is the
// consumer's "this file is garbage, resync to the next one" counter.
#ifndef SOURCE_H
#define SOURCE_H
#include <stdint.h>

typedef enum { SRC_NO_MEDIA = 0, SRC_STREAMING = 1 } source_state_t;

typedef struct {
    volatile uint32_t req_gen;    // producer-owned
    volatile uint32_t ack_gen;    // consumer-owned
    volatile uint32_t skip_req;   // consumer-owned: resync request counter
    volatile source_state_t state;
} source_ctrl_t;

extern source_ctrl_t g_source;

// Producer-side helpers (core 1).
void source_abort_session(void);  // state=NO_MEDIA, req_gen++ (returns at once)
void source_begin_session(void);  // wait for ack, reset ring, state=STREAMING

// Core-1 entry point; never returns. Implemented by source_flash.c or
// source_usb.c (CMake picks one via MOVIE_SOURCE_FLASH).
void source_run(void);

#endif
```

- [ ] **Step 4: `src/stream/source.c`:**

```c
// src/stream/source.c — shared source control block + session handshake.
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "pico/stdlib.h"

source_ctrl_t g_source;

void source_abort_session(void) {
    g_source.state = SRC_NO_MEDIA;
    g_source.req_gen++;
}

void source_begin_session(void) {
    while (g_source.ack_gen != g_source.req_gen) tight_loop_contents();
    sring_reset();
    g_source.state = SRC_STREAMING;
}
```

- [ ] **Step 5: `src/stream/source_flash.c`** (Gate A test rig):

```c
// src/stream/source_flash.c — Gate A source: pushes the FWMV v2 blob at
// 0x10100000 (tools/flash_movie.ps1) through the stream ring forever, looping.
// Exercises the full ring/player/audio pipeline with zero USB variables.
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "video/fwmv.h"
#include "platform/diag.h"
#include "hardware/regs/addressmap.h"
#include "pico/stdlib.h"

#define FWMV_FLASH_OFFSET 0x100000u
#define FWMV_FLASH_MAX    (15u * 1024u * 1024u)

void source_run(void) {
    const uint8_t *blob = (const uint8_t *)(XIP_BASE + FWMV_FLASH_OFFSET);
    uint32_t len = fwmv_v2_stream_length(blob, FWMV_FLASH_MAX);
    if (!len) {
        DIAG("c1: no FWMV v2 movie at 0x10100000 (re-run tools/convert.ps1 + flash_movie.ps1)\n");
        for (;;) tight_loop_contents();    // player shows the wait screen
    }
    DIAG("c1: flash source, stream=%u bytes\n", (unsigned)len);
    uint32_t skip_seen = g_source.skip_req;
    source_begin_session();
    for (;;) {
        uint32_t off = 0;
        while (off < len) {
            if (g_source.skip_req != skip_seen) {       // player choked: restart blob
                skip_seen = g_source.skip_req;
                source_abort_session();
                source_begin_session();
                break;
            }
            uint32_t w = sring_write(blob + off, len - off);
            off += w;
            if (!w) tight_loop_contents();
        }
        // whole file pushed (or resync): loop — next header follows in-stream
    }
}
```

- [ ] **Step 6: Build check.** These files aren't in CMake yet (Task 9 adds them); verify they at least parse by compiling the existing target: `powershell -File tools/build.ps1` — green (unchanged build).

- [ ] **Step 7: Commit**

```bash
git add src/stream/
git commit -m "feat: SPSC stream ring, source control protocol, flash source (Gate A rig)"
```

---

### Task 8: 5×7 font + text drawing

**Files:**
- Create: `src/display/font5x7.h`, `src/display/font5x7.c`
- Modify: `src/display/st7796.h`, `src/display/st7796.c`

- [ ] **Step 1: `src/display/font5x7.h`:**

```c
// src/display/font5x7.h — minimal 5x7 ASCII font for status text (column-major,
// bit 0 = top row). Glyphs for chars 0x20..0x5F; lowercase maps to uppercase.
#ifndef FONT5X7_H
#define FONT5X7_H
#include <stdint.h>

#define FONT5X7_FIRST 0x20
#define FONT5X7_LAST  0x5F

extern const uint8_t font5x7[FONT5X7_LAST - FONT5X7_FIRST + 1][5];

#endif
```

- [ ] **Step 2: `src/display/font5x7.c`** — classic public-domain 5×7 glyphs:

```c
// src/display/font5x7.c — classic 5x7 font, chars 0x20 (space) .. 0x5F (_).
#include "display/font5x7.h"

const uint8_t font5x7[FONT5X7_LAST - FONT5X7_FIRST + 1][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // 0x20 ' '
    {0x00,0x00,0x5F,0x00,0x00}, // 0x21 '!'
    {0x00,0x07,0x00,0x07,0x00}, // 0x22 '"'
    {0x14,0x7F,0x14,0x7F,0x14}, // 0x23 '#'
    {0x24,0x2A,0x7F,0x2A,0x12}, // 0x24 '$'
    {0x23,0x13,0x08,0x64,0x62}, // 0x25 '%'
    {0x36,0x49,0x55,0x22,0x50}, // 0x26 '&'
    {0x00,0x05,0x03,0x00,0x00}, // 0x27 '''
    {0x00,0x1C,0x22,0x41,0x00}, // 0x28 '('
    {0x00,0x41,0x22,0x1C,0x00}, // 0x29 ')'
    {0x14,0x08,0x3E,0x08,0x14}, // 0x2A '*'
    {0x08,0x08,0x3E,0x08,0x08}, // 0x2B '+'
    {0x00,0x50,0x30,0x00,0x00}, // 0x2C ','
    {0x08,0x08,0x08,0x08,0x08}, // 0x2D '-'
    {0x00,0x60,0x60,0x00,0x00}, // 0x2E '.'
    {0x20,0x10,0x08,0x04,0x02}, // 0x2F '/'
    {0x3E,0x51,0x49,0x45,0x3E}, // 0x30 '0'
    {0x00,0x42,0x7F,0x40,0x00}, // 0x31 '1'
    {0x42,0x61,0x51,0x49,0x46}, // 0x32 '2'
    {0x21,0x41,0x45,0x4B,0x31}, // 0x33 '3'
    {0x18,0x14,0x12,0x7F,0x10}, // 0x34 '4'
    {0x27,0x45,0x45,0x45,0x39}, // 0x35 '5'
    {0x3C,0x4A,0x49,0x49,0x30}, // 0x36 '6'
    {0x01,0x71,0x09,0x05,0x03}, // 0x37 '7'
    {0x36,0x49,0x49,0x49,0x36}, // 0x38 '8'
    {0x06,0x49,0x49,0x29,0x1E}, // 0x39 '9'
    {0x00,0x36,0x36,0x00,0x00}, // 0x3A ':'
    {0x00,0x56,0x36,0x00,0x00}, // 0x3B ';'
    {0x08,0x14,0x22,0x41,0x00}, // 0x3C '<'
    {0x14,0x14,0x14,0x14,0x14}, // 0x3D '='
    {0x00,0x41,0x22,0x14,0x08}, // 0x3E '>'
    {0x02,0x01,0x51,0x09,0x06}, // 0x3F '?'
    {0x32,0x49,0x79,0x41,0x3E}, // 0x40 '@'
    {0x7E,0x11,0x11,0x11,0x7E}, // 0x41 'A'
    {0x7F,0x49,0x49,0x49,0x36}, // 0x42 'B'
    {0x3E,0x41,0x41,0x41,0x22}, // 0x43 'C'
    {0x7F,0x41,0x41,0x22,0x1C}, // 0x44 'D'
    {0x7F,0x49,0x49,0x49,0x41}, // 0x45 'E'
    {0x7F,0x09,0x09,0x09,0x01}, // 0x46 'F'
    {0x3E,0x41,0x49,0x49,0x7A}, // 0x47 'G'
    {0x7F,0x08,0x08,0x08,0x7F}, // 0x48 'H'
    {0x00,0x41,0x7F,0x41,0x00}, // 0x49 'I'
    {0x20,0x40,0x41,0x3F,0x01}, // 0x4A 'J'
    {0x7F,0x08,0x14,0x22,0x41}, // 0x4B 'K'
    {0x7F,0x40,0x40,0x40,0x40}, // 0x4C 'L'
    {0x7F,0x02,0x0C,0x02,0x7F}, // 0x4D 'M'
    {0x7F,0x04,0x08,0x10,0x7F}, // 0x4E 'N'
    {0x3E,0x41,0x41,0x41,0x3E}, // 0x4F 'O'
    {0x7F,0x09,0x09,0x09,0x06}, // 0x50 'P'
    {0x3E,0x41,0x51,0x21,0x5E}, // 0x51 'Q'
    {0x7F,0x09,0x19,0x29,0x46}, // 0x52 'R'
    {0x46,0x49,0x49,0x49,0x31}, // 0x53 'S'
    {0x01,0x01,0x7F,0x01,0x01}, // 0x54 'T'
    {0x3F,0x40,0x40,0x40,0x3F}, // 0x55 'U'
    {0x1F,0x20,0x40,0x20,0x1F}, // 0x56 'V'
    {0x3F,0x40,0x38,0x40,0x3F}, // 0x57 'W'
    {0x63,0x14,0x08,0x14,0x63}, // 0x58 'X'
    {0x07,0x08,0x70,0x08,0x07}, // 0x59 'Y'
    {0x61,0x51,0x49,0x45,0x43}, // 0x5A 'Z'
    {0x00,0x7F,0x41,0x41,0x00}, // 0x5B '['
    {0x02,0x04,0x08,0x10,0x20}, // 0x5C '\'
    {0x00,0x41,0x41,0x7F,0x00}, // 0x5D ']'
    {0x04,0x02,0x01,0x02,0x04}, // 0x5E '^'
    {0x40,0x40,0x40,0x40,0x40}, // 0x5F '_'
};
```

- [ ] **Step 3: Declare in `src/display/st7796.h`** (before `#endif`):

```c
// Fill the whole panel with one big-endian RGB565 color (block write; also
// invalidates the paint_bars cache).
void st7796_fill_screen(uint16_t color_be);

// Draw ASCII text with the built-in 5x7 font at integer scale (1..4): each
// glyph cell is 6*scale x 8*scale, drawn as one block window per character
// (the proven write shape). Lowercase maps to uppercase; unknown chars are
// blanks. Text that would overrun the panel edge is clipped at whole chars.
void st7796_draw_text(int x, int y, int scale, uint16_t fg_be, uint16_t bg_be,
                      const char *s);
```

- [ ] **Step 4: Implement in `src/display/st7796.c`.** First make the paint_bars cache invalidatable: move its `static int painted_w, painted_h; static uint16_t painted_bar;` from function scope to file scope (initializers `-1, -1, 0`). Then add (after `st7796_paint_bars`):

```c
void st7796_fill_screen(uint16_t color_be) {
    static uint16_t line[ST7796_W];
    for (int x = 0; x < ST7796_W; x++) line[x] = color_be;
    st7796_set_window(0, 0, ST7796_W - 1, ST7796_H - 1);
    push_begin();
    for (int y = 0; y < ST7796_H; y++)
        spi_write_blocking(LCD_SPI, (const uint8_t *)line, sizeof line);
    push_end();
    painted_w = painted_h = -1;   // bars cache no longer reflects the GRAM
}

#include "display/font5x7.h"

void st7796_draw_text(int x, int y, int scale, uint16_t fg_be, uint16_t bg_be,
                      const char *s) {
    if (scale < 1) scale = 1;
    if (scale > 4) scale = 4;
    static uint16_t glyph[6 * 8 * 4 * 4];     // max cell at scale 4
    const int w = 6 * scale, h = 8 * scale;
    for (; *s; s++, x += w) {
        if (x + w > ST7796_W || y + h > ST7796_H || x < 0 || y < 0) break;
        char c = *s;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        const uint8_t *cols = (c >= FONT5X7_FIRST && c <= FONT5X7_LAST)
                                  ? font5x7[c - FONT5X7_FIRST]
                                  : font5x7[0];
        for (int gy = 0; gy < h; gy++) {
            int row = gy / scale;             // 0..7 (row 7 = inter-line gap)
            for (int gx = 0; gx < w; gx++) {
                int col = gx / scale;         // 0..5 (col 5 = inter-char gap)
                bool on = col < 5 && row < 7 && ((cols[col] >> row) & 1);
                glyph[gy * w + gx] = on ? fg_be : bg_be;
            }
        }
        st7796_set_window(x, y, x + w - 1, y + h - 1);
        push_pixels((const uint8_t *)glyph, (size_t)w * h * 2);
    }
}
```

(`#include` at the top of the file with the others is fine too — just include it once.)

- [ ] **Step 5: Build** — `powershell -File tools/build.ps1` (font5x7.c not yet in CMake — add `src/display/font5x7.c` to the `add_executable` list now, it's display-layer, not stage-gated). Expected: green.

- [ ] **Step 6: Commit**

```bash
git add src/display/font5x7.h src/display/font5x7.c src/display/st7796.h src/display/st7796.c CMakeLists.txt
git commit -m "feat: 5x7 font + st7796 text drawing and full-screen fill"
```

---

### Task 9: Player rewrite + main + build wiring (the big switch)

**Files:**
- Modify: `src/player/player.h`, `src/player/player.c` (full rewrite)
- Modify: `src/main.c` (full rewrite)
- Modify: `CMakeLists.txt`, `tools/build.ps1`

- [ ] **Step 1: `src/player/player.h`** — replace the whole file:

```c
// src/player/player.h — stream-fed FWMV v2 playback off the core-1 source.
#ifndef PLAYER_H
#define PLAYER_H

// Consume the stream source forever: wait screen while no media, then per-file
// header -> records (video decoded via the strip pipeline, audio fed to the
// engine, audio = A/V master clock). Never returns.
void player_loop(void) __attribute__((noreturn));

#endif
```

- [ ] **Step 2: `src/player/player.c`** — replace the whole file:

```c
// src/player/player.c — FWMV v2 record player. Core 0: pulls bytes from the
// SPSC stream ring (core 1 fills it from USB or flash), decodes MJPEG frames
// through the DMA strip pipeline, feeds ADPCM to the audio engine. Audio is
// the A/V master clock (Stage 3); the ring + 1 s in-stream audio lead absorb
// source jitter.
#include "player/player.h"
#include "stream/stream_ring.h"
#include "stream/source.h"
#include "video/fwmv.h"
#include "video/decoder.h"
#include "display/st7796.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "audio/audio.h"
#include "pico/stdlib.h"
#include "pico/time.h"
#include <string.h>

typedef enum { PLAY_END, PLAY_ABORT, PLAY_ERR } play_result_t;

static uint8_t frame_buf[FWMV_MAX_RECORD];
static uint32_t acked_gen;
static bool backlight_on;

// Pull exactly n bytes; false if the producer aborted the session meanwhile.
static bool read_exact(void *dst, uint32_t n) {
    uint8_t *p = dst;
    while (n) {
        if (g_source.req_gen != acked_gen) return false;
        uint32_t got = sring_read(p, n);
        p += got;
        n -= got;
        if (!got) tight_loop_contents();
    }
    return true;
}

static bool skip_bytes(uint32_t n) {
    uint8_t scratch[64];
    while (n) {
        uint32_t take = n < sizeof scratch ? n : (uint32_t)sizeof scratch;
        if (!read_exact(scratch, take)) return false;
        n -= take;
    }
    return true;
}

// Feed one AUDIO record's payload to the engine, streaming through a small
// staging buffer. Blocks on a full engine ring (the IRQ drains it).
static bool feed_audio(uint32_t size) {
    uint8_t abuf[512];
    while (size) {
        uint32_t take = size < sizeof abuf ? size : (uint32_t)sizeof abuf;
        if (!read_exact(abuf, take)) return false;
        uint32_t off = 0;
        while (off < take) {
            uint32_t acc = audio_stream_feed(abuf + off, take - off);
            off += acc;
            if (!acc) {
                // Full and not running (malformed over-long lead): start
                // draining rather than deadlock.
                if (!audio_stream_running()) audio_stream_go();
                tight_loop_contents();
            }
        }
        size -= take;
    }
    return true;
}

static void show_wait_screen(void) {
    audio_stop();
    st7796_fill_screen(0x0000);
    const char *msg = "INSERT USB DRIVE";
    int scale = 3;
    int w = (int)strlen(msg) * 6 * scale;
    st7796_draw_text((ST7796_W - w) / 2, (ST7796_H - 8 * scale) / 2,
                     scale, 0xFFFF, 0x0000, msg);
    board_backlight_set(255);
    backlight_on = true;
}

static play_result_t play_file(void) {
    fwmv_header_t hdr;
    if (!read_exact(&hdr, sizeof hdr)) return PLAY_ABORT;
    if (fwmv_header_check(&hdr) != 0 ||
        hdr.width == 0 || hdr.width > ST7796_W ||
        hdr.height == 0 || hdr.height > ST7796_H) {
        DIAG("player: bad v2 header (magic/ver/codec/dims)\n");
        return PLAY_ERR;
    }
    const bool has_audio = (hdr.flags & FWMV_FLAG_AUDIO) &&
                           hdr.audio_codec == FWMV_AUDIO_IMA_ADPCM &&
                           hdr.audio_rate == AUDIO_SAMPLE_RATE &&  // engine is 16k-only
                           hdr.audio_samples > 0;
    const int x0 = (ST7796_W - hdr.width) / 2, y0 = (ST7796_H - hdr.height) / 2;
    const uint64_t frame_us = 1000000ull * hdr.fps_den / hdr.fps_num;

    DIAG("player: file %ux%u fps=%u/%u frames=%u audio=%u\n",
         hdr.width, hdr.height, hdr.fps_num, hdr.fps_den,
         (unsigned)hdr.frame_count, has_audio);

    st7796_paint_bars(hdr.width, hdr.height, 0x0000);
    if (has_audio) audio_stream_start();
    if ((hdr.flags & FWMV_FLAG_AUDIO) && !has_audio)
        DIAG("player: audio flag set but fields invalid - video only\n");

    uint32_t vframe = 0, shown = 0, frame_us_acc = 0;
    uint32_t ring_low = sring_avail();
    absolute_time_t next = get_absolute_time();
    absolute_time_t sec_mark = get_absolute_time();

    for (;;) {
        fwmv_record_hdr_t rh;
        if (!read_exact(&rh, sizeof rh)) { audio_stop(); return PLAY_ABORT; }
        const uint32_t pad =
            (FWMV_REC_ALIGN - rh.size % FWMV_REC_ALIGN) % FWMV_REC_ALIGN;

        if (rh.type == FWMV_REC_END) {
            if (has_audio) {
                audio_stream_end();        // dry ring = end of track, not underrun
                absolute_time_t deadline = make_timeout_time_ms(2000);
                while (audio_samples_played() < audio_stream_samples_fed() &&
                       !time_reached(deadline))
                    tight_loop_contents();
                audio_stop();
            }
            DIAG("player: file done (%u frames)\n", (unsigned)vframe);
            return PLAY_END;
        }
        if (rh.reserved != 0 || rh.size > FWMV_MAX_RECORD ||
            (rh.type != FWMV_REC_VIDEO && rh.type != FWMV_REC_AUDIO)) {
            DIAG("player: bad record type=%u size=%u @frame %u\n",
                 rh.type, (unsigned)rh.size, (unsigned)vframe);
            audio_stop();
            return PLAY_ERR;
        }

        if (rh.type == FWMV_REC_AUDIO) {
            if (!has_audio) {
                if (!skip_bytes(rh.size + pad)) { audio_stop(); return PLAY_ABORT; }
            } else {
                if (!feed_audio(rh.size) || !skip_bytes(pad)) {
                    audio_stop();
                    return PLAY_ABORT;
                }
            }
            continue;
        }

        // VIDEO record
        if (!read_exact(frame_buf, rh.size) || !skip_bytes(pad)) {
            audio_stop();
            return PLAY_ABORT;
        }
        // The packer put the whole 1 s audio lead before V_0: start the clock.
        if (has_audio && !audio_stream_running()) audio_stream_go();

        absolute_time_t t0 = get_absolute_time();
        int rc = decode_mjpeg_stream(frame_buf, rh.size, x0, y0,
                                     hdr.width, hdr.height);
        absolute_time_t t1 = get_absolute_time();
        if (rc != 0) {
            DIAG("decode err %d @frame %u\n", rc, (unsigned)vframe);
            vframe++;
            continue;                      // single bad frame: keep going
        }

        if (!backlight_on) {
            sleep_ms(100);
            board_backlight_set(255);
            backlight_on = true;
        }

        shown++;
        frame_us_acc += (uint32_t)absolute_time_diff_us(t0, t1);
        uint32_t avail = sring_avail();
        if (avail < ring_low) ring_low = avail;
        if (absolute_time_diff_us(sec_mark, get_absolute_time()) >= 1000000) {
            DIAG("fps=%u avg_frame=%u us underruns=%u ring_low=%u\n",
                 (unsigned)shown, (unsigned)(frame_us_acc / (shown ? shown : 1)),
                 (unsigned)audio_underruns(), (unsigned)ring_low);
            shown = 0;
            frame_us_acc = 0;
            ring_low = sring_avail();
            sec_mark = get_absolute_time();
        }

        vframe++;
        if (has_audio) {
            // Audio master clock (Stage 3): integer PIO divider is ~0.7% off
            // nominal; timer pacing would drift ~0.6 s over 3 minutes.
            uint64_t target = (uint64_t)vframe * hdr.audio_rate
                              * hdr.fps_den / hdr.fps_num;
            while (audio_samples_played() < target) {
                if (g_source.req_gen != acked_gen) { audio_stop(); return PLAY_ABORT; }
                tight_loop_contents();
            }
        } else {
            next = delayed_by_us(next, frame_us);
            sleep_until(next);
        }
    }
}

void player_loop(void) {
    acked_gen = g_source.req_gen;
    g_source.ack_gen = acked_gen;
    bool waiting_shown = false;
    for (;;) {
        if (g_source.req_gen != acked_gen) {
            audio_stop();
            acked_gen = g_source.req_gen;
            g_source.ack_gen = acked_gen;   // producer may now reset the ring
            waiting_shown = false;
        }
        if (g_source.state != SRC_STREAMING ||
            sring_avail() < FWMV_HEADER_SIZE) {
            if (!waiting_shown) {
                show_wait_screen();
                waiting_shown = true;
                DIAG("player: waiting for source\n");
            }
            sleep_ms(50);
            continue;
        }
        waiting_shown = false;
        play_result_t r = play_file();
        if (r == PLAY_ERR) g_source.skip_req++;   // producer resyncs to next file
        // PLAY_END: next file's header follows in-stream. PLAY_ABORT: top of
        // loop acks the new generation.
    }
}
```

- [ ] **Step 3: `src/main.c`** — replace the whole file:

```c
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "platform/board.h"
#include "platform/diag.h"
#include "display/st7796.h"
#include "audio/audio.h"
#include "player/player.h"
#include "stream/source.h"
#include "hardware/clocks.h"

int main(void) {
    board_init();
    DIAG("FreeWili movie player: boot (stage 4)\n");
    DIAG("clk_sys=%u kHz\n", (unsigned)(clock_get_hz(clk_sys) / 1000));

    st7796_init();
    audio_init();

    multicore_launch_core1(source_run);   // byte source: USB host or flash rig
    player_loop();                        // never returns
}
```

- [ ] **Step 4: `CMakeLists.txt`.** Replace the `add_executable` source list and add the source-select + multicore bits:

```cmake
option(MOVIE_SOURCE_FLASH "core 1 streams the flash blob at 0x10100000 instead of USB" OFF)

add_executable(movieplayer
    src/main.c
    src/platform/board.c
    src/platform/charger_bq25896.c
    src/display/st7796.c
    src/display/font5x7.c
    src/video/fwmv.c
    src/video/decode_mjpeg.c
    src/player/player.c
    src/audio/adpcm.c
    src/audio/codec_nau88c10.c
    src/audio/audio_i2s.c
    src/audio/audio.c
    src/stream/stream_ring.c
    src/stream/source.c
    third_party/tjpgd/tjpgd.c
    third_party/segger_rtt/SEGGER_RTT.c
    third_party/segger_rtt/SEGGER_RTT_printf.c
)

if (MOVIE_SOURCE_FLASH)
    target_sources(movieplayer PRIVATE src/stream/source_flash.c)
    target_compile_definitions(movieplayer PRIVATE MOVIE_SOURCE_FLASH=1)
else()
    target_sources(movieplayer PRIVATE src/stream/source_usb.c)
endif()
```

NOTE: until Task 12 creates `src/stream/source_usb.c`, the default branch can't build — that's fine for this task **only if you build with the flash source**. Also: `src/video/decoder.c` and `src/video/decode_raw.c` leave the list here (deleted in Task 10).

Add `pico_multicore` to `target_link_libraries` and a core-1 stack bump next to the RTT define:

```cmake
target_compile_definitions(movieplayer PRIVATE BUFFER_SIZE_UP=8192 PICO_CORE1_STACK_SIZE=4096)
```

- [ ] **Step 5: `tools/build.ps1`** — add the switch. Param block gains `[switch]$SourceFlash`; the cmake configure line gains (after `-Dpicotool_DIR=...`):

```powershell
    "-DMOVIE_SOURCE_FLASH=$(if ($SourceFlash) { 'ON' } else { 'OFF' })"
```

(One extra argument string; the backtick continuation style stays.)

- [ ] **Step 6: Slim `src/video/decoder.h`** — `decoder_for_codec`/`decode_frame_fn` are still declared and `decoder.c` still compiles (removal is Task 10); nothing to do here, just confirm `player.c` only uses `decode_mjpeg_stream`.

- [ ] **Step 7: Build (flash source)**

Run: `powershell -File tools/build.ps1 -Clean -SourceFlash`
Expected: green. (Default `-SourceFlash`-less build is allowed to fail until Task 12.)

- [ ] **Step 8: Commit**

```bash
git add src/player/ src/main.c CMakeLists.txt tools/build.ps1 src/stream/
git commit -m "feat: stream-fed v2 player on core 0, source on core 1 (flash rig buildable)"
```

---

### Task 10: Delete the v1 dead code

**Files:**
- Modify: `src/video/fwmv.h`, `src/video/fwmv.c`, `src/video/decoder.h`, `src/audio/audio.h`, `src/audio/audio.c`, `src/audio/adpcm.h`, `src/audio/adpcm.c`, `CMakeLists.txt`
- Delete: `src/video/decoder.c`, `src/video/decode_raw.c`
- Test: `tests/test_fwmv_pack.py` (regex updates)

- [ ] **Step 1:** Delete `src/video/decoder.c` and `src/video/decode_raw.c`; remove both from `CMakeLists.txt`. In `src/video/decoder.h` delete `decode_frame_fn` and `decoder_for_codec` (keep `decode_mjpeg_stream`).
- [ ] **Step 2:** In `src/video/fwmv.h/.c` delete `fwmv_open`, `fwmv_get_frame`, and `fwmv_index_entry_t`. Keep `FWMV_CODEC_RAW565`/`RLE565` defines (format history; the Python mirror still names them).
- [ ] **Step 3:** In `src/audio/audio.h/.c` delete `audio_start` and `audio_restart`, the `SRC_ADPCM` enum value + its `refill()` case, and the `dec`/`track`/`track_size` statics. `audio_start_tone`, `audio_stop`, `audio_samples_played`, `audio_underruns`, `audio_set_gain_shift` stay.
- [ ] **Step 4:** In `src/audio/adpcm.h/.c` delete the old `adpcm_dec_t`, `adpcm_dec_init`, `adpcm_decode` (the `adpcm_state_t` API is the only consumer-facing one now). Update the header's top comment to describe the chunk-fed API.
- [ ] **Step 5:** `tests/test_fwmv_pack.py::test_c_header_matches_python` still greps `FWMV_CODEC_RAW565`/`RLE565` — those defines stayed, so no change needed; run `python -m pytest -q` to confirm.
- [ ] **Step 6:** Build: `powershell -File tools/build.ps1 -Clean -SourceFlash` — green. Check the map file or `arm-none-eabi-size` output: total `.bss`+`.data` must be comfortably under 520 KB (expect roughly: 128 KB ring + 64 KB frame_buf + 16 KB audio ring + ~46 KB audio/strip buffers + slack).
- [ ] **Step 7: Commit**

```bash
git add -A
git commit -m "refactor: drop FWMV v1 index playback, flash-blob audio, raw codec"
```

---

### Task 11: GATE A — v2 plays from flash through the streaming pipeline

**CHECKPOINT (user + hardware).** No code; this is the hardware verification of Tasks 1–10.

- [ ] **Step 1:** Re-convert the test movie to v2 within the flash budget:
`powershell -File tools/convert.ps1` (defaults: GiveYouUp, q10, `-MaxBytes 15728640`).
- [ ] **Step 2:** Flash the movie blob: `powershell -File tools/flash_movie.ps1`.
- [ ] **Step 3:** Build + flash firmware: `powershell -File tools/build.ps1 -Clean -SourceFlash` then `powershell -File tools/flash.ps1`.
- [ ] **Step 4:** Capture RTT: `powershell -File tools/rtt.ps1 -Seconds 30`. Expect: `c1: flash source, stream=N bytes`, `player: file 480x270 ...`, per-second `fps=15 ... underruns=0 ring_low=...` lines, and `player: file done` + a new `player: file ...` at the loop point.
- [ ] **Step 5:** **Ask the user to verify on hardware:** movie plays with audio, lip-sync holds over a full loop, loop wraps cleanly (no glitch/silence gap beyond the brief drain), fps stats hold at 15, underruns 0. STOP until confirmed.
- [ ] **Step 6:** Write `docs/superpowers/findings/2026-06-12-stage4-gate-a.md` (what was observed, any deviations) and commit:

```bash
git add docs/superpowers/findings/2026-06-12-stage4-gate-a.md
git commit -m "docs: Stage 4 Gate A findings - v2 streams from flash"
```

---

### Task 12: TinyUSB host skeleton (enumeration only)

**Files:**
- Create: `src/usb/tusb_config.h`
- Create: `src/stream/source_usb.c` (skeleton)
- Modify: `CMakeLists.txt`

- [ ] **Step 1: `src/usb/tusb_config.h`:**

```c
// src/usb/tusb_config.h — TinyUSB HOST config: FreeWili 2 display processor's
// native USB is the upstream host of the on-board hub (thumb drive + USB2244
// SD reader sit behind it). Full-speed only (RP2350 native USB).
#ifndef TUSB_CONFIG_H_
#define TUSB_CONFIG_H_

#define CFG_TUH_ENABLED       1

#ifndef CFG_TUSB_OS
#define CFG_TUSB_OS           OPT_OS_PICO
#endif

#define CFG_TUSB_MEM_ALIGN    __attribute__((aligned(4)))

#define CFG_TUH_ENUMERATION_BUFSIZE 512

#define CFG_TUH_HUB           1
#define CFG_TUH_DEVICE_MAX    4     // hub ports worth of devices
#define CFG_TUH_MSC           1
#define CFG_TUH_HID           0
#define CFG_TUH_CDC           0
#define CFG_TUH_VENDOR        0

#endif
```

- [ ] **Step 2: `src/stream/source_usb.c`** (skeleton — proves enumeration; player stays on the wait screen):

```c
// src/stream/source_usb.c — core-1 source: TinyUSB host (hub + MSC) + FatFs
// streaming *.fwmv files into the stream ring. This revision: enumeration only.
#include "stream/source.h"
#include "stream/stream_ring.h"
#include "platform/diag.h"
#include "pico/stdlib.h"
#include "tusb.h"

void tuh_mount_cb(uint8_t daddr) {
    uint16_t vid = 0, pid = 0;
    tuh_vid_pid_get(daddr, &vid, &pid);
    DIAG("c1: usb device %u mounted vid=%04x pid=%04x\n", daddr, vid, pid);
}

void tuh_umount_cb(uint8_t daddr) {
    DIAG("c1: usb device %u unmounted\n", daddr);
}

void tuh_msc_mount_cb(uint8_t daddr) {
    DIAG("c1: MSC %u ready: %lu blocks x %lu bytes\n", daddr,
         (unsigned long)tuh_msc_get_block_count(daddr, 0),
         (unsigned long)tuh_msc_get_block_size(daddr, 0));
}

void tuh_msc_umount_cb(uint8_t daddr) {
    DIAG("c1: MSC %u gone\n", daddr);
}

void source_run(void) {
    tuh_init(0);                 // binds the USB host IRQ to core 1
    DIAG("c1: usb host up\n");
    for (;;) tuh_task();         // state machine arrives in the next task
}
```

- [ ] **Step 3: CMake.** Add to `target_link_libraries`: `tinyusb_host`. Add `src/usb` to `target_include_directories` (so TinyUSB finds `tusb_config.h`). The `else()` branch from Task 9 already adds `source_usb.c` when `MOVIE_SOURCE_FLASH=OFF`.

- [ ] **Step 4: Build both flavors**

Run: `powershell -File tools/build.ps1 -Clean` (USB default) and `powershell -File tools/build.ps1 -Clean -SourceFlash`.
Expected: both green.

- [ ] **Step 5: GATE B1 — CHECKPOINT (user + hardware).** Flash the USB build (`tools/flash.ps1`), ask the user to plug a FAT32 thumb drive into the hub, capture `tools/rtt.ps1 -Seconds 20`. Expect `c1: usb host up`, a hub/device mount line, and `c1: MSC n ready: ... blocks`. The screen shows `INSERT USB DRIVE` (correct — no streaming yet). If the drive does NOT power/enumerate, this is the spec's hub-power risk: stop and investigate with the user (IO expander / main-proc involvement) before proceeding.

- [ ] **Step 6: Commit**

```bash
git add src/usb/tusb_config.h src/stream/source_usb.c CMakeLists.txt
git commit -m "feat: TinyUSB host bring-up on core 1 (hub + MSC enumeration)"
```

---

### Task 13: FatFs + diskio glue + mount/scan/benchmark

**Files:**
- Create: `third_party/fatfs/` (vendored), `src/usb/msc_diskio.c`, `src/usb/msc_diskio.h`
- Modify: `src/stream/source_usb.c`, `CMakeLists.txt`

- [ ] **Step 1: Vendor FatFs R0.15.** Download and extract (try in order until one exists):

```powershell
Invoke-WebRequest -Uri "http://elm-chan.org/fsw/ff/arc/ff15b.zip" -OutFile "$env:TEMP/ff.zip"
# fallbacks: ff15a.zip, ff15.zip at the same path
Expand-Archive "$env:TEMP/ff.zip" -DestinationPath "$env:TEMP/ff"
New-Item -ItemType Directory -Force third_party/fatfs | Out-Null
Copy-Item "$env:TEMP/ff/source/ff.c","$env:TEMP/ff/source/ff.h","$env:TEMP/ff/source/diskio.h","$env:TEMP/ff/source/ffconf.h","$env:TEMP/ff/source/ffunicode.c" third_party/fatfs/
```

(Do NOT copy their `diskio.c` sample — we write our own glue.) Add a `third_party/fatfs/README.md` noting version + source URL + "ffconf.h modified, see git diff".

- [ ] **Step 2: Configure `third_party/fatfs/ffconf.h`.** Change exactly these option values (leave everything else stock):

```
FF_FS_READONLY   1     // no writes ever
FF_USE_FIND      0
FF_USE_LFN       1     // static LFN work buffer (BSS)
FF_MAX_LFN       255
FF_CODE_PAGE     437
FF_VOLUMES       2     // thumb drive + USB2244 card reader
FF_FS_RPATH      0
FF_FS_NORTC      1     // no clock; fixed timestamp (read-only anyway)
FF_FS_LOCK       0
```

- [ ] **Step 3: `src/usb/msc_diskio.h`:**

```c
// src/usb/msc_diskio.h — FatFs physical-drive table over TinyUSB MSC devices.
// Volume v ("0:", "1:") maps to msc_vols[v]; source_usb.c manages the slots
// from the MSC mount/unmount callbacks. All calls run on core 1 only.
#ifndef MSC_DISKIO_H
#define MSC_DISKIO_H
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint8_t daddr;
    volatile bool mounted;
} msc_vol_t;

extern msc_vol_t msc_vols[2];   // == FF_VOLUMES

#endif
```

- [ ] **Step 4: `src/usb/msc_diskio.c`:**

```c
// src/usb/msc_diskio.c — FatFs diskio over tuh_msc_read10. Blocking-with-
// tuh_task() pump: safe because FatFs and the USB host stack both live on
// core 1 exclusively.
#include "usb/msc_diskio.h"
#include "ff.h"
#include "diskio.h"
#include "tusb.h"

msc_vol_t msc_vols[2];

static volatile bool xfer_busy;
static volatile bool xfer_ok;

static bool xfer_cb(uint8_t daddr, tuh_msc_complete_data_t const *cb_data) {
    (void)daddr;
    xfer_ok = (cb_data->csw->status == 0);
    xfer_busy = false;
    return true;
}

DSTATUS disk_status(BYTE pdrv) {
    return msc_vols[pdrv].mounted ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (!msc_vols[pdrv].mounted) return RES_NOTRDY;
    xfer_busy = true;
    if (!tuh_msc_read10(msc_vols[pdrv].daddr, 0, buff, (uint32_t)sector,
                        (uint16_t)count, xfer_cb, 0))
        return RES_ERROR;
    while (xfer_busy) tuh_task();
    return xfer_ok ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (!msc_vols[pdrv].mounted) return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = tuh_msc_get_block_count(msc_vols[pdrv].daddr, 0);
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = (WORD)tuh_msc_get_block_size(msc_vols[pdrv].daddr, 0);
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    }
    return RES_PARERR;
}
```

(`FF_FS_READONLY=1` removes the need for `disk_write`/`get_fattime`.)

- [ ] **Step 5: Extend `src/stream/source_usb.c`** — replace the MSC callbacks and `source_run` with mount/scan/benchmark (still no streaming):

```c
#include "usb/msc_diskio.h"
#include "ff.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>

static FATFS fatfs[2];
static volatile uint32_t mount_events;    // any MSC change → rescan

#define MAX_FILES 32
#define NAME_MAX_LEN 64
static char file_names[MAX_FILES][NAME_MAX_LEN];
static uint8_t file_vol[MAX_FILES];
static int n_files;

void tuh_msc_mount_cb(uint8_t daddr) {
    for (int v = 0; v < 2; v++) {
        if (!msc_vols[v].mounted) {
            msc_vols[v].daddr = daddr;
            msc_vols[v].mounted = true;
            break;
        }
    }
    mount_events++;
    DIAG("c1: MSC %u ready: %lu blocks x %lu bytes\n", daddr,
         (unsigned long)tuh_msc_get_block_count(daddr, 0),
         (unsigned long)tuh_msc_get_block_size(daddr, 0));
}

void tuh_msc_umount_cb(uint8_t daddr) {
    for (int v = 0; v < 2; v++)
        if (msc_vols[v].mounted && msc_vols[v].daddr == daddr)
            msc_vols[v].mounted = false;
    mount_events++;
    DIAG("c1: MSC %u gone\n", daddr);
}

static void scan_volume(int v) {
    char root[4] = { (char)('0' + v), ':', '/', 0 };
    if (f_mount(&fatfs[v], root, 1) != FR_OK) {
        DIAG("c1: vol %d: no FAT (no media?)\n", v);   // USB2244 with no card
        return;
    }
    DIR dir;
    FILINFO fno;
    if (f_opendir(&dir, root) != FR_OK) return;
    while (n_files < MAX_FILES &&
           f_readdir(&dir, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        size_t len = strlen(fno.fname);
        if (len < 6 || len >= NAME_MAX_LEN) continue;
        if (strcasecmp(fno.fname + len - 5, ".fwmv") != 0) continue;
        strcpy(file_names[n_files], fno.fname);
        file_vol[n_files] = (uint8_t)v;
        n_files++;
    }
    f_closedir(&dir);
}

static void sort_files(void) {
    for (int i = 1; i < n_files; i++) {          // insertion sort, vol then name
        char name[NAME_MAX_LEN];
        strcpy(name, file_names[i]);
        uint8_t vol = file_vol[i];
        int j = i - 1;
        while (j >= 0 && (file_vol[j] > vol ||
               (file_vol[j] == vol && strcasecmp(file_names[j], name) > 0))) {
            strcpy(file_names[j + 1], file_names[j]);
            file_vol[j + 1] = file_vol[j];
            j--;
        }
        strcpy(file_names[j + 1], name);
        file_vol[j + 1] = vol;
    }
}

static void benchmark_first_file(void) {
    if (!n_files) return;
    char path[NAME_MAX_LEN + 4];
    snprintf(path, sizeof path, "%u:/%s", file_vol[0], file_names[0]);
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) return;
    static uint8_t buf[16384];
    uint32_t total = 0;
    uint64_t t0 = time_us_64();
    while (total < 2u * 1024 * 1024) {
        UINT got = 0;
        if (f_read(&f, buf, sizeof buf, &got) != FR_OK || !got) break;
        total += got;
    }
    uint64_t dt = time_us_64() - t0;
    f_close(&f);
    DIAG("c1: bench %s: %u bytes in %u ms = %u KB/s\n", path,
         (unsigned)total, (unsigned)(dt / 1000),
         (unsigned)(dt ? (uint64_t)total * 1000000 / dt / 1024 : 0));
}

void source_run(void) {
    tuh_init(0);
    DIAG("c1: usb host up\n");
    uint32_t scanned_events = 0;
    for (;;) {
        tuh_task();
        if (mount_events != scanned_events) {
            scanned_events = mount_events;
            source_abort_session();
            n_files = 0;
            for (int v = 0; v < 2; v++)
                if (msc_vols[v].mounted) scan_volume(v);
            sort_files();
            DIAG("c1: %d .fwmv file(s) found\n", n_files);
            for (int i = 0; i < n_files; i++)
                DIAG("c1:   [%d] %u:/%s\n", i, file_vol[i], file_names[i]);
            benchmark_first_file();
        }
    }
}
```

Keep the `tuh_mount_cb`/`tuh_umount_cb` device-level DIAGs from Task 12; delete the duplicate MSC callback definitions from Task 12 (they're replaced above).

- [ ] **Step 6: CMake.** Add sources `third_party/fatfs/ff.c`, `third_party/fatfs/ffunicode.c`, `src/usb/msc_diskio.c`; add include dir `third_party/fatfs`.

- [ ] **Step 7: Build** — `powershell -File tools/build.ps1 -Clean` — green.

- [ ] **Step 8: GATE B — CHECKPOINT (user + hardware).** Have the user copy any `.fwmv` (≥ 2 MB) onto the FAT32 drive root, plug in, flash, capture `tools/rtt.ps1 -Seconds 30`. Expect the file listed and `c1: bench ...= N KB/s` with **N ≥ 300** (expect 500–800). If a USB2244 slot with no card is present, expect the `no FAT (no media?)` line, gracefully. STOP for user confirmation; record the measured KB/s.

- [ ] **Step 9: Commit**

```bash
git add third_party/fatfs src/usb/ src/stream/source_usb.c CMakeLists.txt
git commit -m "feat: FatFs over TinyUSB MSC - mount, scan *.fwmv, read benchmark"
```

---

### Task 14: USB streaming source — playlist + hot-plug

**Files:**
- Modify: `src/stream/source_usb.c`

- [ ] **Step 1: Add the streaming machinery.** Insert above `source_run`:

```c
static uint32_t skip_seen;

// Stream one file into the ring. Returns false on device trouble (caller
// rescans); true otherwise (EOF, or consumer skip — caller advances).
static bool stream_file(int idx) {
    char path[NAME_MAX_LEN + 4];
    snprintf(path, sizeof path, "%u:/%s", file_vol[idx], file_names[idx]);
    FIL f;
    if (f_open(&f, path, FA_READ) != FR_OK) {
        DIAG("c1: open failed: %s\n", path);
        return true;                            // skip this file
    }
    DIAG("c1: streaming %s (%lu bytes)\n", path, (unsigned long)f_size(&f));
    static uint8_t buf[16384];
    for (;;) {
        if (!msc_vols[file_vol[idx]].mounted) { f_close(&f); return false; }
        if (g_source.skip_req != skip_seen) { f_close(&f); return true; }
        UINT got = 0;
        if (f_read(&f, buf, sizeof buf, &got) != FR_OK) {
            DIAG("c1: read error: %s\n", path);
            f_close(&f);
            return false;
        }
        if (!got) break;                        // EOF
        uint32_t off = 0;
        while (off < got) {
            if (!msc_vols[file_vol[idx]].mounted) { f_close(&f); return false; }
            if (g_source.skip_req != skip_seen) { f_close(&f); return true; }
            uint32_t w = sring_write(buf + off, got - off);
            off += w;
            if (!w) tuh_task();                 // ring full: keep USB serviced
        }
        tuh_task();
    }
    f_close(&f);
    return true;
}
```

- [ ] **Step 2: Replace `source_run`'s body** with the full state machine:

```c
void source_run(void) {
    tuh_init(0);
    DIAG("c1: usb host up\n");
    uint32_t scanned_events = 0;
    skip_seen = g_source.skip_req;
    for (;;) {
        tuh_task();
        if (mount_events != scanned_events) {
            scanned_events = mount_events;
            source_abort_session();
            n_files = 0;
            for (int v = 0; v < 2; v++)
                if (msc_vols[v].mounted) scan_volume(v);
            sort_files();
            DIAG("c1: %d .fwmv file(s) found\n", n_files);
            for (int i = 0; i < n_files; i++)
                DIAG("c1:   [%d] %u:/%s\n", i, file_vol[i], file_names[i]);
        }
        if (!n_files) continue;

        source_begin_session();
        int i = 0;
        while (mount_events == scanned_events) {
            if (!stream_file(i)) break;          // device trouble → rescan
            if (g_source.skip_req != skip_seen) {
                skip_seen = g_source.skip_req;   // consumer choked on file i:
                source_abort_session();          // fresh ring, move on
                source_begin_session();
            }
            i = (i + 1) % n_files;               // playlist wrap = loop forever
        }
        source_abort_session();                  // unplug/rescan: park consumer
    }
}
```

Remove `benchmark_first_file` and its call (the gate measured it; steady-state DIAG `ring_low` covers throughput from now on).

- [ ] **Step 3: Build both flavors** — `powershell -File tools/build.ps1 -Clean` and `-Clean -SourceFlash` — both green.

- [ ] **Step 4: GATE C — CHECKPOINT (user + hardware).** Produce a LONG clip — beyond the old cap:
`powershell -File tools/convert.ps1 -MaxBytes 0 -OutDir C:/buildfiles/movieplayer/drive` (full GiveYouUp, 3:33). Have the user copy `clip.fwmv` to the drive root, plug in, flash the USB build, watch. Expect: full movie with audio, fps=15, underruns 0, `ring_low` comfortably above 0 in RTT, file loops via the playlist wrap. **A clip longer than 2:20 playing end-to-end is the cap-is-gone proof.** STOP for user confirmation.

- [ ] **Step 5: Commit**

```bash
git add src/stream/source_usb.c
git commit -m "feat: USB source streams the playlist with hot-plug + resync"
```

---

### Task 15: GATE D — UX torture + docs + memory

**CHECKPOINT (user + hardware).**

- [ ] **Step 1:** With the user at the device, verify each (RTT running):
  1. Boot with no drive → `INSERT USB DRIVE` screen.
  2. Insert drive → playback starts within a few seconds, no reflash.
  3. Two+ files on the drive (e.g. `a.fwmv`, `b.fwmv`) → alphabetical order, playlist loops.
  4. Yank mid-play → wait screen (audio stops cleanly, no squeal); RTT shows unmount + abort.
  5. Re-insert → playback resumes from the playlist start.
  6. (If hardware available) USB2244 with no SD card alongside the drive → still works, `no FAT` DIAG for the empty slot.
- [ ] **Step 2:** Write `docs/superpowers/findings/2026-06-12-stage4-usb-streaming.md`: gate results, measured throughput, ring low-water marks, any hub-power findings, deviations from the spec (add an amendment block to the spec if behavior diverged).
- [ ] **Step 3:** Update the project memory (`freewili-movieplayer-status.md`): Stage 4 status, the v2 format facts, USB topology facts, and that `audio_start`/v1 APIs are gone.
- [ ] **Step 4: Commit**

```bash
git add docs/superpowers/
git commit -m "docs: Stage 4 findings - USB thumb-drive streaming (Gates A-D)"
```

---

## Self-review notes (kept for the executor)

- **Spec coverage:** format v2 → Tasks 1–4; two-core ring/control → Task 7; audio fed-stream → Tasks 5–6; player/core-0 → Task 9; flash rig + Gate A → Tasks 7/9/11; wait screen + font → Task 8; USB host → Task 12; FatFs/diskio/bench → Task 13; playlist/hot-plug/Gate C/D → Tasks 14–15; v1 removal → Task 10; `--max-bytes` optional → Tasks 2–3.
- **Type consistency:** `sring_*` (stream ring), `audio_stream_*` (engine), `g_source.req_gen/ack_gen/skip_req/state`, `fwmv_record_hdr_t{type,reserved,size}`, `adpcm_state_t` — used identically across Tasks 5–14.
- Don't forget: default (USB) build is broken between Task 9 and Task 12 by design; always build `-SourceFlash` in that window.
