#!/usr/bin/env python3
"""Render the tile layers of a debug/layers.bin dump (gpu.txt "cmdstats", VitaDev::DumpLayers) to PNG files.

Each layer is drawn whole with palette bank 0. A strip on the left shows the scroll info index of each pixel row
(alternating colours where it changes), so the parallax bands of a background can be read off the picture.

usage: layers.py layers.bin out_prefix [--max-group N]
"""
import struct
import sys

from PIL import Image, ImageDraw

TILE = 16
TILE_COUNT = 0x400
PAL_BANKS, PAL_SIZE = 8, 256
SCREEN_YSIZE = 240


def rgb565(c):
    return ((c >> 11 & 31) * 255 // 31, (c >> 5 & 63) * 255 // 63, (c & 31) * 255 // 31)


def main():
    args = sys.argv[1:]
    max_group = 16
    if '--max-group' in args:
        i = args.index('--max-group')
        max_group = int(args[i + 1])
        del args[i:i + 2]
    src, prefix = args
    d = open(src, 'rb').read()
    assert d[:4] == b'RSLY', 'not a layers dump'
    o = 4
    pal = struct.unpack_from('<%dH' % (PAL_BANKS * PAL_SIZE), d, o)
    o += PAL_BANKS * PAL_SIZE * 2
    o += SCREEN_YSIZE
    tiles = d[o:o + TILE_COUNT * TILE * TILE]
    o += TILE_COUNT * TILE * TILE
    lut = [rgb565(c) for c in pal[:PAL_SIZE]]
    while o < len(d):
        l, typ, group, wshift, xs, ys, par, speed, spos, ninfo = struct.unpack_from('<10i', d, o)
        o += 40
        n = ys << wshift
        layout = struct.unpack_from('<%dH' % n, d, o)
        o += n * 2
        lines = d[o:o + ys * TILE]
        o += ys * TILE
        infos = [struct.unpack_from('<5i', d, o + 20 * k) for k in range(ninfo)]
        o += 20 * ninfo
        print('layer %d type %d group %d %dx%d tiles parallax %d speed %d scroll %d infos %d' % (l, typ, group, xs, ys, par, speed, spos, ninfo))
        for k, s in enumerate(infos):
            print('   info %d: parallax %d speed %d deform %d' % (k, s[1], s[2], s[4]))
        if group >= max_group:
            continue
        W, H = xs * TILE, ys * TILE
        strip = 24
        im = Image.new('RGB', (W + strip, H), (255, 0, 255))
        px = im.load()
        for ty in range(ys):
            for tx in range(xs):
                t = layout[tx + (ty << wshift)]
                if t == 0xFFFF:
                    continue
                idx = t & 0x3FF
                fx, fy = t >> 10 & 1, t >> 11 & 1
                base = idx * TILE * TILE
                for y in range(TILE):
                    sy = TILE - 1 - y if fy else y
                    row = tiles[base + sy * TILE:base + sy * TILE + TILE]
                    for x in range(TILE):
                        c = row[TILE - 1 - x if fx else x]
                        if c:
                            px[strip + tx * TILE + x, ty * TILE + y] = lut[c]
        dr = ImageDraw.Draw(im)
        prev = -1
        for y in range(H):
            k = lines[y]
            col = ((60, 60, 60), (200, 200, 200))[k & 1]
            dr.line([(0, y), (strip - 2, y)], fill=col)
            if k != prev:
                dr.text((2, y), str(k), fill=(255, 0, 0))
                prev = k
        im.save('%s_L%d.png' % (prefix, l))


if __name__ == '__main__':
    main()
