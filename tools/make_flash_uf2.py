# tools/make_flash_uf2.py
import struct, pathlib

UF2_MAGIC_START0 = 0x0A324655
UF2_MAGIC_START1 = 0x9E5D5157
UF2_MAGIC_END    = 0x0AB16F30
UF2_FLAG_FAMILY  = 0x00002000
RP2350_FAMILY_ID = 0xE48BFF59   # rp2350-arm-s family


def convert(in_path, out_path, base_addr=0x10100000, payload_per_block=476):
    if payload_per_block > 476:
        raise ValueError("payload_per_block must be <= 476")
    data = pathlib.Path(in_path).read_bytes()
    if not data:
        raise ValueError(f"Input file is empty: {in_path}")
    nblocks = (len(data) + payload_per_block - 1) // payload_per_block
    out = bytearray()
    for i in range(nblocks):
        chunk = data[i*payload_per_block:(i+1)*payload_per_block]
        addr = base_addr + i*payload_per_block
        block = struct.pack("<IIIIIIII",
            UF2_MAGIC_START0, UF2_MAGIC_START1, UF2_FLAG_FAMILY, addr,
            payload_per_block, i, nblocks, RP2350_FAMILY_ID)
        block += chunk + b"\x00" * (476 - len(chunk))
        block += struct.pack("<I", UF2_MAGIC_END)
        assert len(block) == 512
        out += block
    pathlib.Path(out_path).write_bytes(out)


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--base", default="0x10100000")
    a = ap.parse_args(argv)
    convert(a.inp, a.out, base_addr=int(a.base, 0))
    print(f"wrote {a.out}")


if __name__ == "__main__":
    main()
