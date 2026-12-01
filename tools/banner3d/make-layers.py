#!/usr/bin/env python3
"""Builds the 3D HOME Menu banner's layers from the game's title screen (read only from Data.rsdk).

  make-layers.py Data.rsdk OUTDIR

Writes one PNG per layer, cropped to its content, and OUTDIR/layout.json: for each layer its rectangle in title
screen pixels and its depth; the finger's frames share one rectangle and carry their durations. make-banner.py
turns that into the CGFX.

Everything is placed as Title/Scene1.bin places it (TitleLogo, TitleSonic), and drawn as their Draw functions draw
it: the emblem and the ribbon are half sprites drawn twice (FLIP_X), Sonic is clipped at y 160 (he rises out of the
emblem), palette index 55 is 0x202030 (TitleBG_StageLoad; the sheet has 0x00FF00).
"""
import importlib.util, io, json, os, sys
from PIL import Image, ImageOps

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("rsdk", os.path.join(HERE, "..", "rsdk-extract.py"))
rsdk = importlib.util.module_from_spec(spec); spec.loader.exec_module(rsdk)

SCREEN = (512, 240)   # wide enough for the scene's coordinates (the logo is at x 256)
SONIC_CLIP_Y = 160    # TitleSonic_Draw
PALETTE_FIX = {55: (0x20, 0x20, 0x30)}

# Depth of each layer in banner units, towards the viewer (tuned on a New 3DS).
DEPTH = {"back": 3.0, "sonic": 7.0, "finger": 8.0, "front": 11.0}

class Sprites:
    def __init__(self, pack, path):
        self.pack, self.anims, self.sheets = pack, rsdk.parse_animation(pack.read("Data/Sprites/" + path)), {}

    def frame(self, anim, index):
        f = self.anims[anim]["frames"][index]
        if f["sheet"] not in self.sheets:
            self.sheets[f["sheet"]] = Image.open(io.BytesIO(self.pack.read("Data/Sprites/" + f["sheet"])))
        sheet = self.sheets[f["sheet"]]
        crop = sheet.crop((f["x"], f["y"], f["x"] + f["w"], f["y"] + f["h"]))
        pal, idx = crop.getpalette(), crop.load()
        img = Image.new("RGBA", crop.size); px = img.load()
        for y in range(crop.height):
            for x in range(crop.width):
                i = idx[x, y]
                if i:  # index 0 is transparent
                    px[x, y] = PALETTE_FIX.get(i, tuple(pal[3 * i:3 * i + 3])) + (255,)
        return f, img

def draw(canvas, sprites, anim, index, x, y, mirror=False, clip_y=None):
    f, img = sprites.frame(anim, index)
    layer = Image.new("RGBA", canvas.size)
    layer.alpha_composite(img, (x + f["pivot_x"], y + f["pivot_y"]))
    if mirror:  # FLIP_X mirrors the pivot around the entity's position
        layer.alpha_composite(ImageOps.mirror(img), (x - f["pivot_x"] - f["w"], y + f["pivot_y"]))
    if clip_y is not None:
        layer.paste((0, 0, 0, 0), (0, clip_y, layer.width, layer.height))
    canvas.alpha_composite(layer)

def main(pack_path, out):
    pack = rsdk.Pack(pack_path)
    os.makedirs(out, exist_ok=True)
    logo, sonic = Sprites(pack, "Title/Logo.bin"), Sprites(pack, "Title/Sonic.bin")

    # Positions from Title/Scene1.bin (tools/rsdk-extract.py ... scene Data/Stages/Title/Scene1.bin TitleLogo TitleSonic).
    back = Image.new("RGBA", SCREEN)
    draw(back, logo, 0, 0, 256, 108, mirror=True)   # emblem (wings)
    draw(back, logo, 7, 0, 256, 148)                # ring bottom
    draw(back, logo, 5, 0, 256, 154)                # power LED
    body = Image.new("RGBA", SCREEN)
    last = len(sonic.anims[0]["frames"]) - 1
    draw(body, sonic, 0, last, 252, 104, clip_y=SONIC_CLIP_Y)
    front = Image.new("RGBA", SCREEN)
    ribbon = len(logo.anims[1]["frames"]) - 1          # "Ribbon Unfurl", unfurled
    draw(front, logo, 1, ribbon, 256, 144, mirror=True)
    draw(front, logo, 3, 0, 256, 144)               # ribbon centre: SONIC
    draw(front, logo, 4, 0, 256, 182)               # game title: MANIA

    # The finger wave: one picture per distinct sprite, the animation's frames point at them.
    wave = sonic.anims[1]["frames"]
    keys, pictures, frames = {}, [], []
    for i, f in enumerate(wave):
        key = (f["x"], f["y"])
        if key not in keys:
            keys[key] = len(pictures)
            c = Image.new("RGBA", SCREEN); draw(c, sonic, 1, i, 252, 104); pictures.append(c)
        frames.append({"picture": keys[key], "duration": f["duration"]})

    layout = {"screen": SCREEN, "layers": [], "finger": {"frames": frames, "pictures": []}}
    def save(img, name, rect=None):
        rect = rect or img.getbbox()
        img.crop(rect).save(os.path.join(out, name + ".png"))
        return {"png": name + ".png", "rect": list(rect)}
    for name, img in (("back", back), ("sonic", body), ("front", front)):
        layout["layers"].append(dict(save(img, name), name=name, z=DEPTH[name]))
    union = None
    for p in pictures:
        b = p.getbbox(); union = b if union is None else (min(union[0], b[0]), min(union[1], b[1]), max(union[2], b[2]), max(union[3], b[3]))
    for i, p in enumerate(pictures):
        layout["finger"]["pictures"].append(dict(save(p, f"finger{i}", union), z=DEPTH["finger"]))
    # Everything drawn, for the scale and the centre.
    every = [back, body, front] + pictures
    box = None
    for img in every:
        b = img.getbbox(); box = b if box is None else (min(box[0], b[0]), min(box[1], b[1]), max(box[2], b[2]), max(box[3], b[3]))
    layout["content"] = list(box)
    preview = Image.new("RGBA", SCREEN, (40, 90, 200, 255))
    for img in (back, body, pictures[0], front):
        preview.alpha_composite(img)
    preview.crop(box).save(os.path.join(out, "preview.png"))
    json.dump(layout, open(os.path.join(out, "layout.json"), "w"), indent=1)
    print(f"{len(layout['layers'])} layers, {len(pictures)} finger pictures, {len(frames)} frames; content {box}")

if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    main(sys.argv[1], sys.argv[2])
