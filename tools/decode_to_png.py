# tools/decode_to_png.py - decode an FWMV's frames to PNGs to eyeball correctness.
import argparse, io, pathlib, sys
from PIL import Image
from tools import fwmv_format as F


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--max", type=int, default=10)
    a = ap.parse_args(argv)
    blob = pathlib.Path(a.inp).read_bytes()
    hdr = F.parse_header(blob)
    if hdr["magic"] != F.MAGIC:
        sys.exit(f"Bad magic: expected FWMV, got {hdr['magic']!r}")
    if hdr["codec"] != F.CODEC_MJPEG:
        sys.exit(f"decode_to_png only supports MJPEG (codec 1), got {hdr['codec']}")
    outd = pathlib.Path(a.out_dir); outd.mkdir(parents=True, exist_ok=True)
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


if __name__ == "__main__":
    main()
