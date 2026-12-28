#!/usr/bin/env python3
"""Builds the Vita's LiveArea pictures from the game's title screen (read only from Data.rsdk).

  make-livearea.py Data.rsdk OUTDIR

Writes OUTDIR/sce_sys/icon0.png (128x128), pic0.png (960x544, the picture behind the LiveArea while the game starts)
and livearea/contents/bg0.png (840x500) and startup.png (280x158, the gate). The art is the title screen's, as
tools/banner3d/make-layers.py composes it (the emblem, Sonic waving, the SONIC MANIA ribbon), scaled by whole
numbers where it can (nearest: the pixels stay sharp), on the yellow and orange rays of the 3DS icon. The icon is Sonic's face, the gate the ribbon.
Needs Pillow. The pictures go to vita/sce_sys/ (platforms/Vita.cmake packs them in the VPK).
"""
import importlib.util, math, os, sys
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("layers", os.path.join(HERE, "..", "banner3d", "make-layers.py"))
layers = importlib.util.module_from_spec(spec); spec.loader.exec_module(layers)

YELLOW, ORANGE, DEEP = (255, 214, 0), (255, 150, 0), (240, 96, 0)

def rays(size, centre, count=24, ss=4):
    """Yellow and orange rays from centre, an orange glow to the edges (drawn larger, then reduced: smooth edges)."""
    w, h = size[0] * ss, size[1] * ss
    cx, cy = centre[0] * ss, centre[1] * ss
    img = Image.new("RGB", (w, h), ORANGE)
    d = ImageDraw.Draw(img)
    r = math.hypot(w, h) * 2
    step = 2 * math.pi / count
    for i in range(0, count, 2):
        a0, a1 = i * step - math.pi / 2, (i + 1) * step - math.pi / 2
        d.polygon([(cx, cy), (cx + r * math.cos(a0), cy + r * math.sin(a0)), (cx + r * math.cos(a1), cy + r * math.sin(a1))], fill=YELLOW)
    img = img.resize(size, Image.LANCZOS)
    # darker towards the corners
    glow = Image.new("L", size)
    gp = glow.load()
    far = math.hypot(max(centre[0], size[0] - centre[0]), max(centre[1], size[1] - centre[1]))
    for y in range(size[1]):
        for x in range(size[0]):
            t = math.hypot(x - centre[0], y - centre[1]) / far
            gp[x, y] = int(150 * max(0.0, t - 0.35) / 0.65)
    return Image.composite(Image.new("RGB", size, DEEP), img, glow).convert("RGBA")

def title(pack):
    """The title screen's composition (emblem, Sonic waving, ribbon) cropped to its content; Sonic alone (uncropped);
    the ribbon alone (cropped)."""
    logo, sonic = layers.Sprites(pack, "Title/Logo.bin"), layers.Sprites(pack, "Title/Sonic.bin")
    img = Image.new("RGBA", layers.SCREEN)
    layers.draw(img, logo, 0, 0, 256, 108, mirror=True)
    layers.draw(img, logo, 7, 0, 256, 148)
    layers.draw(img, logo, 5, 0, 256, 154)
    last = len(sonic.anims[0]["frames"]) - 1
    layers.draw(img, sonic, 0, last, 252, 104, clip_y=layers.SONIC_CLIP_Y)
    layers.draw(img, sonic, 1, 0, 252, 104)
    ribbon = len(logo.anims[1]["frames"]) - 1
    layers.draw(img, logo, 1, ribbon, 256, 144, mirror=True)
    layers.draw(img, logo, 3, 0, 256, 144)
    layers.draw(img, logo, 4, 0, 256, 182)
    body = Image.new("RGBA", layers.SCREEN)
    layers.draw(body, sonic, 0, last, 252, 104)
    front = Image.new("RGBA", layers.SCREEN)
    layers.draw(front, logo, 1, ribbon, 256, 144, mirror=True)
    layers.draw(front, logo, 3, 0, 256, 144)
    layers.draw(front, logo, 4, 0, 256, 182)
    return img.crop(img.getbbox()), body, front.crop(front.getbbox())

def shadow(img, offset, alpha=110):
    """img with a soft dark copy under it (offset down-right)."""
    a = img.getchannel("A").point(lambda v: alpha if v else 0)
    sh = Image.new("RGBA", img.size, (90, 30, 0, 0)); sh.putalpha(a)
    out = Image.new("RGBA", (img.width + offset, img.height + offset))
    out.alpha_composite(sh, (offset, offset)); out.alpha_composite(img)
    return out

def scaled(img, k):
    """Whole k: nearest (sharp pixels). Otherwise x2k nearest, then halved smoothly (even pixels, soft edges)."""
    if k == int(k):
        return img.resize((img.width * int(k), img.height * int(k)), Image.NEAREST)
    big = img.resize((round(img.width * k * 2), round(img.height * k * 2)), Image.NEAREST)
    return big.resize((big.width // 2, big.height // 2), Image.LANCZOS)

def picture(size, art, k, centre, sh, ray_centre=None):
    """art scaled by k on rays, its centre at centre."""
    bg = rays(size, ray_centre or centre)
    a = shadow(scaled(art, k), sh)
    bg.alpha_composite(a, (centre[0] - a.width // 2, centre[1] - a.height // 2))
    return bg

# The credit's letters, 5x7 (rows of 5 bits, the highest on the left), as ../mzm's platform/pc/vita/make-livearea.py
FONT = {
    "A": (0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11), "B": (0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E),
    "I": (0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E), "N": (0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11),
    "O": (0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E), "P": (0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10),
    "R": (0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11), "T": (0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04),
    "U": (0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E), "Y": (0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04),
    "1": (0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E), "6": (0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E),
    "8": (0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E), "9": (0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E), " ": (0,) * 7,
}

def credit(img, text="PORT BY TINAUT1986", k=2):
    """Who makes the port, small, bottom left: the VPK gets shared without the page."""
    d = ImageDraw.Draw(img)
    for off, colour in ((k, (255, 190, 60)), (0, (120, 50, 0))):
        x = 14 + off
        for ch in text:
            for row, bits in enumerate(FONT[ch]):
                for col in range(5):
                    if bits & (0x10 >> col):
                        px, py = x + col * k, img.height - 28 + off + row * k
                        d.rectangle((px, py, px + k - 1, py + k - 1), fill=colour)
            x += 6 * k
    return img

def save8(img, path):
    """LiveArea pictures must be 8-bit (palette) PNGs."""
    img.convert("RGB").quantize(256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).save(path, optimize=True)

def main(pack_path, out):
    pack = layers.rsdk.Pack(pack_path)
    art, body, ribbon = title(pack)
    sys_dir = os.path.join(out, "sce_sys"); live = os.path.join(sys_dir, "livearea", "contents")
    os.makedirs(live, exist_ok=True)
    # icon: Sonic's face (the title's Sonic without the waving hand), x1.5 on rays, as the 3DS icon
    b = body.getbbox()
    icon = rays((128, 128), (64, 72))
    icon.alpha_composite(shadow(scaled(body.crop((b[0], b[1], b[0] + 86, b[1] + 86)), 1.5), 3), (0, 0))
    save8(icon, os.path.join(sys_dir, "icon0.png"))
    # the picture while the game starts: the title screen, x2
    save8(picture((960, 544), art, 2, (480, 272), 6), os.path.join(sys_dir, "pic0.png"))
    # LiveArea (style a5): the gate is on the right, the title on the left
    save8(credit(picture((840, 500), art, 1.5, (250, 255), 5)), os.path.join(live, "bg0.png"))
    # the gate: the SONIC MANIA ribbon on rays
    save8(picture((280, 158), ribbon, 1, (140, 79), 3), os.path.join(live, "startup.png"))
    print("art", art.size, "ribbon", ribbon.size)

if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
