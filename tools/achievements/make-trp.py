#!/usr/bin/env python3
"""Builds the Vita's trophy pack: vita/sce_sys/trophy/SMNA00001_00/TROPHY.TRP (platforms/Vita.cmake ships it).

  make-trp.py

The trophies are the game's 18 achievements (GameProgress.c's achievementList, idPS4 0..17) as trophies 1..18, with
the PS4 version's grades and icons (icons/NN.png), and a platinum, trophy 0, for all of them. The set's icon
(ICON0.PNG, 320x176) is the middle of vita/sce_sys/pic0.png, the platinum's that of vita/sce_sys/icon0.png.

The pack is not signed: the system takes it only with Rinnegatamante's NoTrpDrm plugin, which turns off the checks of
the pack's and the game's NP signatures (RSDKv5/RSDK/Dev/Vita/VitaTrophies.cpp). Format (TRP version 2): a 0x40-byte
header (magic DC A2 4D 00, version, file size, entry count, entry size 0x40, the SHA-1 of the whole file with its own
20 bytes zeroed), the entries (name, offset, size), then the files, each 16-byte aligned. TROPCONF.SFM lists the
trophies and grades, TROP.SFM holds the names and descriptions (English: the system shows them in every language).
Needs Pillow. Run it again after a change and commit what it writes.
"""
import hashlib, io, os, struct, sys
from xml.sax.saxutils import escape
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
COMM_ID = "SMNA00001_00"  # the title id: 4 capitals and 5 digits (the system refuses other shapes)
OUT = os.path.join(ROOT, "vita", "sce_sys", "trophy", COMM_ID, "TROPHY.TRP")

PLATINUM = ("Mania Master", "Unlock every other trophy")
# (name, description, grade) in the game's order; the names and descriptions as UserCore.cpp registers them
ACHIEVEMENTS = [
    ("No Way? No Way!", "Collect gold medallions in Blue Spheres Bonus stage", "S"),
    ("Full Medal Jacket", "Collect silver medallions in Blue Spheres Bonus stage", "S"),
    ("Magnificent Seven", "Collect all seven Chaos Emeralds", "S"),
    ("See You Next Game", "Achieve any ending", "B"),
    ("Superstar", "Spin the Star Post!", "B"),
    ("That's a Two-fer", "Find the hidden item boxes at the end of the Zone", "B"),
    ("Now It Can't Hurt You Anymore", "What would happen if you cross a bridge with a fire shield?", "B"),
    ("Triple Trouble", "Try for a 3 chain combo!", "B"),
    ("The Most Famous Hedgehog in the World", "Have your photos taken in Studiopolis Zone", "B"),
    ("Window Shopping", "Let the wind take you through", "B"),
    ("Crate Expectations", "Wreak havoc at the propaganda factory", "B"),
    ("King of Speed", "Get through Stardust Speedway Zone as quickly as possible", "B"),
    ("Boat Enthusiast", "We really like boats", "B"),
    ('The Password is "Special Stage"', "Try pushing a barrel to see how far it goes", "B"),
    ("Secret Sub", "You might have to submerge to find it", "B"),
    ("Without a Trace", "Barrel through the lava, don't let anything stop you", "B"),
    ("Collect 'Em All", "Gotta gacha 'em all", "B"),
    ("Professional Hedgehog", "That elusive perfect run, only a professional can achieve", "B"),
]
TITLE = "Sonic Mania"
DETAIL = "The PC game's achievements as trophies, in the Vita port of the Sonic Mania decompilation."

# The signature line the files carry (the plugin skips its check; its length as Sony's)
SIGNATURE = "<!--Sce-Np-Trophy-Signature: " + "x" * 320 + "-->\n"


def sfm(with_text):
    out = [SIGNATURE, '<trophyconf version="1.1" platform="psp2" policy="large">\n',
           " <npcommid>%s</npcommid>\n" % COMM_ID, " <trophyset-version>01.00</trophyset-version>\n",
           ' <parental-level license-area="default">0</parental-level>\n']
    if with_text:
        out.append(" <title-name>%s</title-name>\n <title-detail>%s</title-detail>\n" % (escape(TITLE), escape(DETAIL)))
    rows = [(PLATINUM[0], PLATINUM[1], "P")] + ACHIEVEMENTS
    for i, (name, desc, grade) in enumerate(rows):
        head = ' <trophy id="%03d" hidden="no" ttype="%s" pid="%s"' % (i, grade, "-1" if i == 0 else "000")
        if with_text:
            out.append(head + ">\n  <name>%s</name>\n  <detail>%s</detail>\n </trophy>\n" % (escape(name), escape(desc)))
        else:
            out.append(head + "/>\n")
    out.append("</trophyconf>\n")
    return "".join(out).encode("utf-8")


def png(im):
    buf = io.BytesIO()
    im.save(buf, "PNG", optimize=True)
    return buf.getvalue()


def opaque(path):
    im = Image.open(path).convert("RGBA")
    base = Image.new("RGBA", im.size, (0, 0, 0, 255))
    base.alpha_composite(im)
    return base.convert("RGB")


def files():
    yield "TROPCONF.SFM", sfm(False)
    yield "TROP.SFM", sfm(True)
    pic = opaque(os.path.join(ROOT, "vita", "sce_sys", "pic0.png"))  # 960x544: the middle at 320x176's shape
    h = round(pic.width * 176 / 320)
    top = (pic.height - h) // 2
    yield "ICON0.PNG", png(pic.crop((0, top, pic.width, top + h)).resize((320, 176), Image.LANCZOS))
    yield "TROP000.PNG", png(opaque(os.path.join(ROOT, "vita", "sce_sys", "icon0.png")).resize((240, 240), Image.LANCZOS))
    for i in range(len(ACHIEVEMENTS)):
        yield "TROP%03d.PNG" % (i + 1), png(opaque(os.path.join(HERE, "icons", "%02d.png" % i)).resize((240, 240), Image.LANCZOS))


def align(n):
    return (n + 15) & ~15


def main():
    entries = list(files())
    offset = align(0x40 + 0x40 * len(entries))
    table, body = b"", b""
    for name, data in entries:
        table += struct.pack(">32sQQI12x", name.encode(), offset + len(body), len(data), 0)
        body += data + b"\0" * (align(len(data)) - len(data))
    body_start = 0x40 + len(table)
    pad = offset - body_start
    size = offset + len(body)
    header = struct.pack(">IIQII", 0xDCA24D00, 2, size, len(entries), 0x40) + b"\0" * 4 + b"\0" * 20 + b"\0" * 16
    data = bytearray(header + table + b"\0" * pad + body)
    data[0x1C:0x30] = hashlib.sha1(bytes(data)).digest()
    os.makedirs(os.path.dirname(OUT), exist_ok=True)
    with open(OUT, "wb") as f:
        f.write(data)
    print("wrote %s: %d files, %d bytes" % (os.path.relpath(OUT, ROOT), len(entries), len(data)))


if __name__ == "__main__":
    sys.exit(main())
