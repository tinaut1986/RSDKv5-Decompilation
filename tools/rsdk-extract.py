#!/usr/bin/env python3
"""Reads files and sprite animations out of a Retro Engine v5 Data.rsdk (read only).

  rsdk-extract.py Data.rsdk file  Data/Sprites/Title/Sonic.bin out.bin
  rsdk-extract.py Data.rsdk anims Title/Sonic.bin                  # list the animations and their frames
  rsdk-extract.py Data.rsdk frames Title/Sonic.bin ANIM OUTDIR      # every frame of one animation (index or name)
                                                                   # as a PNG cut from its sheet, plus frames.json

Same rules as the engine (RSDKv5/RSDK/Core/Reader.cpp, Graphics/Animation.cpp): the pack lists files by the MD5
of their lower-case path; an encrypted file's keys are the MD5 of its upper-case path and of its size.
"""
import hashlib, io, json, os, struct, sys

def md5_words(text):
    """The engine's hash words, as the pack stores them: each 4 bytes of the digest reversed."""
    d = hashlib.md5(text.encode()).digest()
    return b"".join(d[i:i + 4][::-1] for i in range(0, 16, 4))

class Pack:
    def __init__(self, path):
        self.f = open(path, "rb")
        head = self.f.read(8)
        if head[:4] != b"RSDK":
            raise SystemExit("not a Data.rsdk")
        count = struct.unpack("<H", head[6:8])[0]
        self.files = {}
        for _ in range(count):
            e = self.f.read(24)
            off, size = struct.unpack_from("<II", e, 16)
            self.files[e[:16]] = (off, size & 0x7FFFFFFF, bool(size & 0x80000000))

    def read(self, name):
        key = md5_words(name.lower())
        if key not in self.files:
            raise KeyError(name)
        off, size, enc = self.files[key]
        self.f.seek(off)
        data = bytearray(self.f.read(size))
        if enc:
            decrypt(data, name, size)
        return bytes(data)

def decrypt(data, name, size):
    key_a, key_b = md5_words(name.upper()), md5_words(str(size))
    key_no, pos_a, pos_b, swap = (size // 4) & 0x7F, 0, 8, False
    for i in range(len(data)):
        d = data[i] ^ key_no ^ key_b[pos_b]
        if swap:
            d = ((d << 4) | (d >> 4)) & 0xFF
        data[i] = d ^ key_a[pos_a]
        pos_a += 1; pos_b += 1
        if pos_a <= 15:
            if pos_b > 12:
                pos_b = 0; swap = not swap
        elif pos_b <= 8:
            pos_a = 0; swap = not swap
        else:
            key_no = (key_no + 2) & 0x7F
            if swap:
                swap = False; pos_a = key_no % 7; pos_b = key_no % 12 + 2
            else:
                swap = True; pos_a = key_no % 12 + 3; pos_b = key_no % 7

def parse_animation(data):
    r = io.BytesIO(data)
    u8 = lambda: r.read(1)[0]
    u16 = lambda: struct.unpack("<H", r.read(2))[0]
    s16 = lambda: struct.unpack("<h", r.read(2))[0]
    string = lambda: r.read(u8()).rstrip(b"\0").decode("latin1")
    if r.read(4) != b"SPR\0":
        raise SystemExit("not a sprite animation")
    r.read(4)  # total frames
    sheets = [string() for _ in range(u8())]
    hitboxes = [string() for _ in range(u8())]
    anims = []
    for _ in range(u16()):
        a = {"name": string(), "frames": []}
        n = u16(); a["speed"] = u16(); a["loop"] = u8(); a["rotation"] = u8()
        for _ in range(n):
            f = {"sheet": sheets[u8()], "duration": u16(), "char": u16(), "x": u16(), "y": u16(),
                 "w": u16(), "h": u16(), "pivot_x": s16(), "pivot_y": s16()}
            r.read(8 * len(hitboxes))
            a["frames"].append(f)
        anims.append(a)
    return anims

VAR_SIZES = [1, 2, 4, 1, 2, 4, 4, 4, None, 8, 4, 4]  # Scene.cpp: UINT8 UINT16 UINT32 INT8 INT16 INT32 ENUM BOOL STRING VECTOR2 FLOAT COLOR

def parse_scene(data, names):
    """Entities of the scene's objects whose class name is in `names`: [(class, x, y, {var hash: bytes})]."""
    import zlib
    r = io.BytesIO(data)
    u8 = lambda: r.read(1)[0]
    u16 = lambda: struct.unpack("<H", r.read(2))[0]
    if r.read(4) != b"SCN\0":
        raise SystemExit("not a scene")
    r.read(0x10); r.read(u8() + 1)
    for _ in range(u8()):  # tile layers
        r.read(1); r.read(u8()); r.read(2); r.read(4); r.read(4)
        r.read(6 * u16())
        for _ in range(2):
            size = struct.unpack("<I", r.read(4))[0]; r.read(size)
    by_hash = {hashlib.md5(n.encode()).digest(): n for n in names}  # scenes store the digest as is
    out = []
    for _ in range(u8()):
        h = r.read(16); n = u8()
        types = [None] + [(r.read(16), u8())[1] for _ in range(1, n)]
        for _ in range(u16()):
            r.read(2)
            x, y = struct.unpack("<ii", r.read(8))
            vals = []
            for t in types[1:]:
                if t == 8:
                    vals.append(r.read(2 * u16()))
                else:
                    vals.append(r.read(VAR_SIZES[t]))
            if h in by_hash:
                out.append((by_hash[h], x / 65536, y / 65536, vals))
    return out

def main(argv):
    if len(argv) < 4:
        raise SystemExit(__doc__)
    pack, cmd = Pack(argv[1]), argv[2]
    if cmd == "file":
        open(argv[4], "wb").write(pack.read(argv[3]))
    elif cmd == "anims":
        for i, a in enumerate(parse_animation(pack.read("Data/Sprites/" + argv[3]))):
            print(f"{i:2} {a['name']!r}: {len(a['frames'])} frames, speed {a['speed']}, loop {a['loop']}")
            for f in a["frames"]:
                print(f"     {f['sheet']} {f['x']},{f['y']} {f['w']}x{f['h']} pivot {f['pivot_x']},{f['pivot_y']} dur {f['duration']}")
    elif cmd == "scene":  # scene CLASS... : positions and raw variables of those classes' entities
        for name, x, y, vals in parse_scene(pack.read(argv[3]), argv[4:]):
            print(f"{name:12} {x:8.1f} {y:8.1f}  " + " ".join(v.hex() for v in vals))
    elif cmd == "frames":
        from PIL import Image
        anims = parse_animation(pack.read("Data/Sprites/" + argv[3]))
        sel = argv[4]
        a = anims[int(sel)] if sel.isdigit() else next(x for x in anims if x["name"] == sel)
        out = argv[5]; os.makedirs(out, exist_ok=True)
        sheets = {}
        for i, f in enumerate(a["frames"]):
            if f["sheet"] not in sheets:
                sheets[f["sheet"]] = Image.open(io.BytesIO(pack.read("Data/Sprites/" + f["sheet"])))
            sheet = sheets[f["sheet"]]
            # Palette index 0 is transparent in the engine's sheets.
            crop = sheet.crop((f["x"], f["y"], f["x"] + f["w"], f["y"] + f["h"]))
            rgba = crop.convert("RGBA")
            idx = crop.load() if crop.mode == "P" else None
            if idx:
                px = rgba.load()
                for y in range(crop.height):
                    for x in range(crop.width):
                        if idx[x, y] == 0:
                            px[x, y] = (0, 0, 0, 0)
            rgba.save(os.path.join(out, f"{i:02}.png"))
        json.dump(a, open(os.path.join(out, "frames.json"), "w"), indent=1)
        print(f"{len(a['frames'])} frames of {a['name']!r} -> {out}")
    else:
        raise SystemExit(__doc__)

if __name__ == "__main__":
    main(sys.argv)
