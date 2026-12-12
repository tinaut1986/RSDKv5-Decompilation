#!/usr/bin/env python3
"""Builds the achievements' pictures the ports draw from icons/NN.png (240x240, one per achievement, in the game's
order: GameProgress.c's achievementList, idPS4 0..17; the PS4 version's trophy icons).

  make-icons.py

Writes, as RGB565 arrays (row by row, the icons are opaque):
  RSDKv5/RSDK/Dev/CTR/AchIcons.inc   48x48 and 24x24 (the 3DS's bottom screen: the opened one, the rows)
  RSDKv5/RSDK/Dev/Vita/AchIcons.inc  96x96 (the Vita's SELECT menu reduces it to the sizes it draws)
Reduced here with Lanczos (the consoles only copy or reduce by whole steps). Needs Pillow. Run it again after an icon
changes and commit what it writes.
"""
import os, sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
COUNT = 18


def load(i):
    path = os.path.join(HERE, "icons", "%02d.png" % i)
    im = Image.open(path).convert("RGBA")
    base = Image.new("RGBA", im.size, (0, 0, 0, 255))
    base.alpha_composite(im)
    return base.convert("RGB")


def rgb565(im):
    d = im.tobytes()
    return [((d[k] >> 3) << 11) | ((d[k + 1] >> 2) << 5) | (d[k + 2] >> 3) for k in range(0, len(d), 3)]


def array(name, size, icons):
    lines = ["const uint16 %s[%d][%d * %d] = {" % (name, COUNT, size, size)]
    for im in icons:
        px = rgb565(im.resize((size, size), Image.LANCZOS))
        lines.append("    {")
        for k in range(0, len(px), 16):
            lines.append("        " + ",".join("0x%04X" % v for v in px[k:k + 16]) + ",")
        lines.append("    },")
    lines.append("};")
    return "\n".join(lines)


def write(path, sizes, icons):
    head = ("// Made by tools/achievements/make-icons.py from tools/achievements/icons/ (do not edit): the achievements'\n"
            "// pictures, RGB565 row by row, in the game's order (idPS4).\n\n")
    body = "\n\n".join(array("kAchIcon%d" % s, s, icons) for s in sizes)
    with open(os.path.join(ROOT, path), "w", newline="\n") as f:
        f.write(head + "enum { ACH_ICONS = %d };\n\n" % COUNT + body + "\n")
    print("wrote", path)


def main():
    icons = [load(i) for i in range(COUNT)]
    write("RSDKv5/RSDK/Dev/CTR/AchIcons.inc", (48, 24), icons)
    write("RSDKv5/RSDK/Dev/Vita/AchIcons.inc", (96,), icons)


if __name__ == "__main__":
    sys.exit(main())
