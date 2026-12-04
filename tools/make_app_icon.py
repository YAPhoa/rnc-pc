#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Builds packaging/windows/rnc-pc.ico, the icon of the game and setup exes (and so of the
desktop shortcut), from square app artwork in any format Pillow reads (PNG, WebP, ...).

    python tools/make_app_icon.py ARTWORK [--stretch N] [--out packaging/windows/rnc-pc.ico] [--preview PNG]

The artwork is an icon tile (rounded or not) on a plain background: the background that touches the
image's corners becomes transparent, and the tile is cropped and centered on a square. Artwork that is
already transparent, or fills the canvas, is kept as it is. --stretch makes wide artwork, which fills
only a strip of the square, N times taller before it is centered.
"""
import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

PORT = Path(__file__).resolve().parent.parent
SIZES = (256, 128, 64, 48, 40, 32, 24, 20, 16)
# How far (sum of channel differences) a background pixel may be from the corner's colour.
BACKGROUND_TOLERANCE = 40


def cut_background(artwork, stretch=1.0):
    image = artwork.convert('RGBA')
    w, h = image.size
    filled = image.copy()
    for corner in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)):
        if filled.getpixel(corner)[3]:  # a corner already cleared, or transparent, needs no fill
            ImageDraw.floodfill(filled, corner, (0, 0, 0, 0), thresh=BACKGROUND_TOLERANCE)
    # A slightly softened mask, so the cut edge is smooth once scaled down.
    mask = Image.eval(filled.getchannel('A'), lambda a: 255 if a else 0).filter(ImageFilter.GaussianBlur(1))
    image.putalpha(Image.composite(mask, Image.new('L', image.size, 0), image.getchannel('A')))
    box = image.getchannel('A').point(lambda a: 255 if a > 8 else 0).getbbox() or (0, 0, w, h)
    tile = image.crop(box)
    if stretch != 1.0:
        tile = tile.resize((tile.width, min(round(tile.height * stretch), tile.width)), Image.LANCZOS)
    side = max(tile.size)
    square = Image.new('RGBA', (side, side), (0, 0, 0, 0))
    square.paste(tile, ((side - tile.width) // 2, (side - tile.height) // 2))
    return square


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('artwork', type=Path)
    p.add_argument('--stretch', type=float, default=1.0, help='make the artwork this many times taller')
    p.add_argument('--out', type=Path, default=PORT / 'packaging' / 'windows' / 'rnc-pc.ico')
    p.add_argument('--preview', type=Path,
                   help='also write every frame side by side, on a light and a dark background')
    a = p.parse_args()
    icon = cut_background(Image.open(a.artwork), a.stretch)
    frames = [frame(icon, s) for s in SIZES]
    frames[0].save(a.out, format='ICO', sizes=[(s, s) for s in SIZES], append_images=frames[1:])
    print(f'Wrote {a.out}')
    if a.preview:
        width = sum(SIZES) + 8 * (len(SIZES) + 1)
        preview = Image.new('RGBA', (width, 2 * (256 + 16)), (236, 232, 224, 255))
        preview.paste((40, 40, 40, 255), (0, 256 + 16, width, 2 * (256 + 16)))
        for row in range(2):
            x = 8
            for f in frames:
                preview.alpha_composite(f, (x, row * (256 + 16) + 8 + (256 - f.width) // 2))
                x += f.width + 8
        preview.save(a.preview)


def frame(icon, size):
    image = icon.resize((size, size), Image.LANCZOS)
    if size <= 32:  # downscaling softens the edges most at the smallest sizes
        image = image.filter(ImageFilter.UnsharpMask(radius=0.6, percent=80, threshold=0))
    return image


if __name__ == '__main__':
    main()
