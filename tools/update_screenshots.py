#!/usr/bin/env python3
"""Convert the rendered LCD screens (make -C tests shots) to docs/images/*.png.

Only screens that README.md or a guide in docs/ shows are converted. Standard
library only. The PPM files hold exactly two colors, so the PNGs are
written as 1-bit palette images at the display's 128x64 pixels, scaled by 4.
"""

import glob
import os
import re
import struct
import sys
import zlib

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")


def chunk(kind: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def ppm_to_png(src: str, dst: str):
    with open(src, "rb") as f:
        magic, size, depth, px = f.read().split(b"\n", 3)
    w, h = map(int, size.split())
    if magic != b"P6" or depth != b"255" or len(px) != w * h * 3:
        sys.exit(f"{src}: not a P6 PPM as the tests write it")
    colors = sorted({px[i:i + 3] for i in range(0, len(px), 3)}, reverse=True)
    if len(colors) > 2:
        sys.exit(f"{src}: {len(colors)} colors, expected 2")
    rows = bytearray()
    for y in range(h):
        bits = "".join("1" if px[o:o + 3] != colors[0] else "0"
                       for o in range(y * w * 3, (y + 1) * w * 3, 3))
        rows += b"\0" + int(bits, 2).to_bytes(w // 8, "big")
    with open(dst, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 1, 3, 0, 0, 0)) +
                chunk(b"PLTE", b"".join(colors)) + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) +
                chunk(b"IEND", b""))


def main():
    shots = sorted(glob.glob(os.path.join(ROOT, "tests", "screenshots", "*.ppm")))
    if not shots:
        sys.exit("no screens found: run  make -C tests shots  first")
    shots = {os.path.splitext(os.path.basename(s))[0].split("_", 1)[1]: s for s in shots}
    used = set()
    for page in [os.path.join(ROOT, "README.md")] + glob.glob(os.path.join(ROOT, "docs", "*.md")):
        with open(page, encoding="utf-8") as f:
            used |= set(re.findall(r"images/(\w+)\.png", f.read()))
    if used - set(shots):
        sys.exit("no such screen: " + ", ".join(sorted(used - set(shots))))
    out = os.path.join(ROOT, "docs", "images")
    os.makedirs(out, exist_ok=True)
    for name in sorted(used):
        ppm_to_png(shots[name], os.path.join(out, name + ".png"))
    print(f"{len(used)} images written to docs/images")


if __name__ == "__main__":
    main()
