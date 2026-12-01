#!/usr/bin/env python3
"""Builds the 3D HOME Menu banner (3ds/banner.cgfx) from make-layers.py's layers, with pycgfx.

  make-banner.py LAYOUTDIR OUT.cgfx [--gltf-only]

Needs pycgfx (github.com/skyfloogle/pycgfx, MIT) cloned next to this repository, or PYCGFX_DIR pointing at it, and
its requirements (gltflib, Pillow). pycgfx is what the community's 3D banners are made with (the Minish Cap port's
banner is one): CGFX written by other tools hang the HOME Menu.

The scene is a glTF that pycgfx converts. Every layer is cut into pieces that fit a texture (at most 256 a side)
and packed into 256 x 256 atlases (one material each: the CGFX must stay under 512 KB, and every material costs
kilobytes). Each piece is a plane placed so that it covers its title screen pixels 1:1 as the HOME Menu's camera sees
it (pycgfx's banner-camera.gltf: at (0, 1, 44.786), 30 degrees of field of view, so 10 pixels a unit at z 0; a
plane in front is made smaller by its perspective so that it looks the same size). The hand's planes are a grid with
a depth per vertex (finger_relief). The finger's pictures are planes that a STEP animation moves into place one at a
time.

The HOME Menu turns the whole scene (tried: nodes outside COMMON turn too), so every piece is a YAxial billboard
node at the origin with its geometry, depth included, in its vertices: a billboard turns only the meshes on its own
node, and so the stack always faces the camera. Moving or scaling those nodes happens in the turning model space (a
faked sway looked like bouncing), so the banner does not sway; the depth shows with the 3D slider.

After the conversion the materials are made unlit (the texture as it is, alpha tested) and the textures RGBA5551
(hard alpha, 5 bits a colour; RGBA8 does not work in the HOME Menu).
"""
import base64, io, json, math, os, struct, sys
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
PYCGFX = os.environ.get("PYCGFX_DIR") or os.path.join(HERE, "..", "..", "..", "pycgfx")
sys.path.insert(0, PYCGFX)

CAMERA_Z, CAMERA_Y = 44.786, 1.0   # banner-camera.gltf
PX_PER_UNIT = 10.0                 # 240 pixels over 2 * 44.786 * tan(15 degrees) units at z 0
HIDDEN_X = 1000.0                  # where a finger picture waits while another one shows
LOOP_SECONDS = 0.5                 # the banner's animation: a whole number of finger waves (one, 30 frames)
MAX_CGFX = 512 * 1024
# Node layout: COMMON holds "world" (the model the HOME Menu turns; empty here, as the community's guide lays banners
# out) and, next to it, every piece as its own billboard node (see the docstring).
ROOT = 0
# The hand's relief (finger_relief): a grid over the picture, the forearm this far in front of the body (not on it:
# the same depth would flicker), rising to the finger at FINGER_TIP_Z. The layers' own depths are in make-layers.py.
RELIEF_GRID = 6
ARM_OFF_BODY = 0.15
FINGER_TIP_Z = 9.5
# Layers drawn bigger than on the title screen: name -> (factor, centre in title screen pixels). For the emblem the
# centre is its entity's position in Title/Scene1.bin, so that it still rings Sonic: {"back": (1.2, (256, 108))}
# (tried on the console, not kept).
LAYER_SCALE = {}

ATLAS = 256   # a texture's side (the most pycgfx keeps)
GUTTER = 2    # transparent pixels between pieces, so that a scaled plane never samples its neighbour

def pieces(img):
    """img cut into pieces that fit an atlas: (x, y, piece)."""
    limit = ATLAS - GUTTER
    nx, ny = -(-img.width // limit), -(-img.height // limit)
    out = []
    for j in range(ny):
        for i in range(nx):
            x0, x1 = img.width * i // nx, img.width * (i + 1) // nx
            y0, y1 = img.height * j // ny, img.height * (j + 1) // ny
            out.append((x0, y0, img.crop((x0, y0, x1, y1))))
    return out

class Atlases:
    """Shelf packing of pieces into ATLAS x ATLAS textures."""
    def __init__(self):
        self.pages = []   # [image, shelves [(y, height, next x)]]

    def place(self, piece):
        w, h = piece.width + GUTTER, piece.height + GUTTER
        for n, (page, shelves) in enumerate(self.pages):
            for k, (y, sh, x) in enumerate(shelves):
                if h <= sh and x + w <= ATLAS:
                    shelves[k] = (y, sh, x + w)
                    page.paste(piece, (x, y))
                    return n, x, y
            top = shelves[-1][0] + shelves[-1][1] if shelves else 0
            if top + h <= ATLAS:
                shelves.append((top, h, w))
                page.paste(piece, (0, top))
                return n, 0, top
        self.pages.append([Image.new("RGBA", (ATLAS, ATLAS)), []])
        return self.place(piece)

class Scene:
    def __init__(self):
        self.g = {"asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}],
                  "nodes": [{"name": "COMMON", "children": [1]}, {"name": "world"}], "meshes": [], "materials": [], "textures": [],
                  "images": [], "samplers": [{"magFilter": 9728, "minFilter": 9728, "wrapS": 33071, "wrapT": 33071}],
                  "accessors": [], "bufferViews": [], "buffers": []}
        self.bin = bytearray()

    def view(self, data, target):
        while len(self.bin) % 4:
            self.bin.append(0)
        self.g["bufferViews"].append({"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data), "target": target})
        self.bin += data
        return len(self.g["bufferViews"]) - 1

    def accessor(self, values, kind, comp, target):
        flat = [c for v in values for c in (v if isinstance(v, tuple) else (v,))]
        fmt = {5126: "f", 5123: "H"}[comp]
        a = {"bufferView": self.view(struct.pack(f"<{len(flat)}{fmt}", *flat), target), "componentType": comp,
             "count": len(values), "type": kind}
        if kind == "VEC3":
            a["min"] = [min(v[i] for v in values) for i in range(3)]
            a["max"] = [max(v[i] for v in values) for i in range(3)]
        self.g["accessors"].append(a)
        return len(self.g["accessors"]) - 1

    def material(self, page, img):
        """One material a page: texture page, alpha tested."""
        while len(self.g["materials"]) <= page:
            self.g["materials"].append(None)
        if self.g["materials"][page] is None:
            buf = io.BytesIO(); img.save(buf, "PNG")
            self.g["images"].append({"name": f"atlas{page}", "uri": "data:image/png;base64," + base64.b64encode(buf.getvalue()).decode()})
            self.g["textures"].append({"source": len(self.g["images"]) - 1, "sampler": 0})
            self.g["materials"][page] = {"name": f"atlas{page}", "alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True,
                                         "pbrMetallicRoughness": {"baseColorTexture": {"index": len(self.g["textures"]) - 1},
                                                                  "metallicFactor": 0, "roughnessFactor": 1}}
        return page

    def plane(self, name, page, ax, ay, w_px, h_px, px0, py0, depth, to_units, grid=1, parent=ROOT):
        """A grid of grid x grid quads showing the atlas page's (ax, ay, w_px, h_px) pixels, placed where the title
        screen's pixels (px0, py0)... are, each vertex at depth(x, y) of its screen pixel. Returns its node index."""
        pos, uv = [], []
        for j in range(grid + 1):
            for i in range(grid + 1):
                sx, sy = px0 + w_px * i / grid, py0 + h_px * j / grid
                z = depth(sx, sy)
                x, y = to_units(sx, sy, z)
                pos.append((x, y, z))
                uv.append(((ax + w_px * i / grid) / ATLAS, (ay + h_px * j / grid) / ATLAS))   # glTF: v 0 at the top
        idx = []
        for j in range(grid):
            for i in range(grid):
                a, b = j * (grid + 1) + i, j * (grid + 1) + i + 1
                c, d = a + grid + 1, b + grid + 1
                idx += [c, d, a, d, b, a]
        prim = {"attributes": {"POSITION": self.accessor(pos, "VEC3", 5126, 34962),
                               "NORMAL": self.accessor([(0.0, 0.0, 1.0)] * len(pos), "VEC3", 5126, 34962),
                               "TEXCOORD_0": self.accessor(uv, "VEC2", 5126, 34962)},
                "indices": self.accessor(idx, "SCALAR", 5123, 34963),
                "material": page}
        self.g["meshes"].append({"name": name, "primitives": [prim]})
        self.g["nodes"].append({"name": name, "mesh": len(self.g["meshes"]) - 1})
        node = len(self.g["nodes"]) - 1
        self.g["nodes"][parent].setdefault("children", []).append(node)
        return node

    @staticmethod
    def scale_for(z):
        """Pixels a unit at depth z: farther planes are made bigger so that they look the same size."""
        return PX_PER_UNIT * CAMERA_Z / (CAMERA_Z - z)

    def save(self, path):
        self.g["buffers"] = [{"byteLength": len(self.bin), "uri": "data:application/octet-stream;base64," +
                              base64.b64encode(bytes(self.bin)).decode()}]
        with open(path, "w") as f:
            json.dump(self.g, f)

def build(layout_dir, out, gltf_only=False):
    layout = json.load(open(os.path.join(layout_dir, "layout.json")))
    cx = (layout["content"][0] + layout["content"][2]) / 2
    cy = (layout["content"][1] + layout["content"][3]) / 2
    s = Scene()

    def to_units(px, py, z):
        k = Scene.scale_for(z)
        return (px - cx) / k, CAMERA_Y + (cy - py) / k

    atlases, pending = Atlases(), []
    body_z = next(l["z"] for l in layout["layers"] if l["name"] == "sonic")

    def finger_relief(rect):
        """The hand's depth: the forearm (bottom left) just in front of the body, rising to FINGER_TIP_Z at the
        top right (the raised finger). One map for every picture, so that the hand does not jump while it waves."""
        def depth(sx, sy):
            u = (sx - rect[0]) / (rect[2] - rect[0])
            v = (sy - rect[1]) / (rect[3] - rect[1])
            f = min(1.0, max(0.0, (u + (1 - v)) / 1.4))
            f = f * f * (3 - 2 * f)   # smoothstep: eases off the body and into the finger
            return body_z + ARM_OFF_BODY + (FINGER_TIP_Z - body_z - ARM_OFF_BODY) * f
        return depth

    def add_layer(name, png, rect, z, parent=ROOT, relief=None):
        img = Image.open(os.path.join(layout_dir, png)).convert("RGBA")
        for px, py, piece in pieces(img):
            if not piece.getbbox():
                continue
            page, ax, ay = atlases.place(piece)
            pending.append((f"{name}_{px}_{py}", page, ax, ay, piece.width, piece.height, rect[0] + px, rect[1] + py, z, parent, relief))

    for l in layout["layers"]:
        add_layer(l["name"], l["png"], l["rect"], l["z"])

    # The finger: one group node a picture, its pieces inside. The animation moves the shown picture's group to 0
    # and the others out of view, in steps.
    frames, pictures = layout["finger"]["frames"], layout["finger"]["pictures"]
    groups = []
    for i, p in enumerate(pictures):
        s.g["nodes"].append({"name": f"finger{i}", "children": [], "translation": [0.0 if i == frames[0]["picture"] else HIDDEN_X, 0.0, 0.0]})
        g = len(s.g["nodes"]) - 1
        s.g["nodes"][ROOT]["children"].append(g)
        groups.append(g)
        add_layer(f"finger{i}", p["png"], p["rect"], p["z"], parent=g, relief=finger_relief(p["rect"]))
    billboards = []   # every piece's node: a billboard (the HOME Menu turns the whole scene: see the docstring)
    for name, page, ax, ay, w, h, px, py, z, parent, relief in pending:
        depth = relief or (lambda sx, sy, z=z: z)
        k, (ox, oy) = LAYER_SCALE.get(name.rsplit("_", 2)[0], (1.0, (0, 0)))
        place = lambda sx, sy, z, k=k, ox=ox, oy=oy: to_units(ox + (sx - ox) * k, oy + (sy - oy) * k, z)
        node = s.plane(name, s.material(page, atlases.pages[page][0]), ax, ay, w, h, px, py, depth, place,
                       grid=RELIEF_GRID if relief else 1, parent=parent)
        billboards.append(node)
    for n, (page, _) in enumerate(atlases.pages):
        page.save(os.path.join(os.path.dirname(os.path.abspath(out)), f"atlas{n}.png"))
    wave = sum(f["duration"] for f in frames)
    waves = round(LOOP_SECONDS * 60 / wave)
    times, shown, t = [], [], 0
    for _ in range(waves):
        for f in frames:
            times.append(t / 60.0); shown.append(f["picture"]); t += f["duration"]
    times.append(t / 60.0); shown.append(frames[0]["picture"])  # the loop's end: the first picture again
    time_acc = s.accessor(times, "SCALAR", 5126, None)
    s.g["accessors"][time_acc]["min"], s.g["accessors"][time_acc]["max"] = [times[0]], [times[-1]]
    channels, samplers = [], []
    for i, g in enumerate(groups):
        positions = s.accessor([(0.0 if k == i else HIDDEN_X, 0.0, 0.0) for k in shown], "VEC3", 5126, None)
        samplers.append({"input": time_acc, "output": positions, "interpolation": "STEP"})
        channels.append({"sampler": len(samplers) - 1, "target": {"node": g, "path": "translation"}})
    for v in s.g["bufferViews"]:
        if v.get("target") is None:
            v.pop("target", None)
    s.g["animations"] = [{"name": "finger", "channels": channels, "samplers": samplers}]

    gltf_path = os.path.splitext(out)[0] + ".gltf"
    s.save(gltf_path)
    print(f"{len(s.g['meshes'])} planes on {len(atlases.pages)} atlases, {len(groups)} finger pictures, {len(frames)} frames ({waves} waves, {t} frames at 60 a second) -> {gltf_path}")
    if gltf_only:
        return

    import gltflib
    from main import convert_gltf, write

    gltf = gltflib.GLTF.load(gltf_path, load_file_resources=True)
    cgfx = convert_gltf(gltf)
    model = cgfx.data.models["COMMON"]
    from cgfx.sobj import BillboardMode
    for node in billboards:
        model.skeleton.bones[s.g["nodes"][node]["name"]].billboard_mode = BillboardMode.YAxial
    unlit(model)
    to_rgba5551(cgfx, s)
    data = write(cgfx)
    with open(out, "wb") as f:
        f.write(data)
    print(f"{len(data)} bytes -> {out}" + ("  (OVER the 512 KB limit!)" if len(data) > MAX_CGFX else ""))

def unlit(model):
    """The texture as it is: no lighting, alpha from the texture (for the alpha test)."""
    from cgfx.mtob import MTOBFlag
    for mtob in iter_dict(model.materials):
        c = mtob.fragment_shader.texture_combiners
        c[0].src_rgb = c[0].src_alpha = 0x003      # texture 0
        c[0].combine_rgb = c[0].combine_alpha = 0  # replace
        for k in range(1, len(c)):
            c[k].src_rgb = c[k].src_alpha = 0xFFF  # previous
            c[k].combine_rgb = c[k].combine_alpha = 0
        mtob.flags = MTOBFlag(0)

def to_rgba5551(cgfx, scene):
    from cgfx.swizzler import swizzle
    from cgfx.txob import TextureFormat
    images = {img["name"]: img for img in scene.g["images"]}
    for txob in iter_dict(cgfx.data.textures):
        src = images[txob.name]
        im = Image.open(io.BytesIO(base64.b64decode(src["uri"].split(",", 1)[1]))).convert("RGBA")
        txob.hw_format = TextureFormat.RGBA5551
        txob.pixel_based_image.data = swizzle(im.transpose(Image.Transpose.FLIP_TOP_BOTTOM), TextureFormat.RGBA5551)

def iter_dict(d):
    """The values of a pycgfx DictInfo (its DICT's nodes after the root)."""
    return [n.content for n in d.dict.nodes[1:]]

if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 2:
        raise SystemExit(__doc__)
    build(args[0], args[1], gltf_only="--gltf-only" in sys.argv)
