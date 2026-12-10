#!/usr/bin/env python3
"""Ask the running Vita build for a screenshot and save it as PNG.

The game polls <data>/debug/shot.req twice a second and answers with <data>/debug/shot.raw
(u16 width, u16 height, RGB565 rows). <data> is a local folder (Vita3K's ux0:data/SonicMania).

    python tools/vita-shot.py DATA_DIR out.png
"""
import os
import struct
import sys
import time
import zlib


def png(path, w, h, rgb):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)

    rows = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(rows, 6)))
        f.write(chunk(b"IEND", b""))


def main():
    data, out = sys.argv[1], sys.argv[2]
    dbg = os.path.join(data, "debug")
    os.makedirs(dbg, exist_ok=True)
    raw = os.path.join(dbg, "shot.raw")
    if os.path.exists(raw):
        os.remove(raw)
    open(os.path.join(dbg, "shot.req"), "wb").close()
    for _ in range(100):
        time.sleep(0.1)
        if os.path.exists(raw) and not os.path.exists(os.path.join(dbg, "shot.req")):
            time.sleep(0.2)
            break
    else:
        sys.exit("no answer (is the game running?)")
    buf = open(raw, "rb").read()
    w, h = struct.unpack_from("<HH", buf)
    px = struct.unpack_from("<%dH" % (w * h), buf, 4)
    rgb = bytearray(w * h * 3)
    for i, p in enumerate(px):
        r, g, b = (p >> 11) & 31, (p >> 5) & 63, p & 31
        rgb[i * 3:i * 3 + 3] = bytes(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)))
    png(out, w, h, bytes(rgb))
    print(f"{out} {w}x{h}")


if __name__ == "__main__":
    main()
