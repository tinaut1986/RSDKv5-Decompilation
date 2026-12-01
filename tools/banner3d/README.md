# 3D HOME Menu banner

`3ds/banner.cgfx` is the HOME Menu's 3D banner: the title screen's emblem, Sonic rising out of it and waving his
finger, and the SONIC MANIA ribbon, in layers at different depths (the 3D slider shows them). `3ds/build_cia.sh`
packs it with bannertool when it is there; without it the CIA gets the flat `3ds/banner.png`.

It is built from your own `Data.rsdk` (nothing of the game is read from anywhere else), in two steps:

```sh
python tools/banner3d/make-layers.py "path/to/Data.rsdk" debug/banner3d/build
python tools/banner3d/make-banner.py debug/banner3d/build 3ds/banner.cgfx
```

`make-banner.py` needs [pycgfx](https://github.com/skyfloogle/pycgfx) (MIT) cloned next to this repository (or
`PYCGFX_DIR`), and `pip install gltflib Pillow`. Both scripts explain their choices at the top; in short:

- The CGFX must be written by pycgfx: files written by other tools (SPICA was tried) hang the HOME Menu, even when
  their contents are the same. It must stay under 512 KB.
- The HOME Menu turns the whole model; every piece is a billboard so that the stack always faces the camera. The
  banner cannot sway: moving the pieces happens in the turning space and looks like bouncing.
- Depths: `DEPTH` in `make-layers.py`; the hand's relief (forearm on the body, finger out): `make-banner.py`.

Test on a New 3DS (the 2DS has no 3D): install the CIA, then select the icon on the HOME Menu without opening it.
