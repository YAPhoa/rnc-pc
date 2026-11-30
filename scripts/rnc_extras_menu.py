#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The Extras menu's labels centred on their frames: a rewrite of ui\\export\\pause\\extrasmenu.gfx
(class pause.menus.ExtrasMenu, opened from the pause menu; the same bytes in 1.00 and 1.09) for
scripts/rnc_ui_movies.py.

The menu's category rows (IMAGE GALLERIES, APPEARANCE SETTINGS, CHEATS) are ExtrasCategoryItem
movie clips: a frame centred on the clip's origin (shapes 1 and 3, x -236..236 and -241..241) and a
"label" clip whose "txt" TextField centres the text (align center). The game's own layout puts that
field off centre: the field is x 16.45..448 inside "label" and placed at x -220, so it spans
-203.55..228 and its middle is 12.225 stage units (1920x1080) right of the frame's: about 16 pixels
at 1440p, in every language (centred text in an off-centre field). ExtrasSubOptionItem has the same
layout. The game's other centred rows (the gallery items, RESET TO DEFAULTS) are centred.

The rewrite moves the "label" placement in both item clips left by the field's offset (only the
PlaceObject2 translation; it keeps its bit widths, so the movie keeps its size and the archive's
offsets hold). The field keeps its width and its shrink-to-fit, so long labels fit as before.
"""
import hashlib

from rnc_ui_movies import movie_start, tags

EXTRAS = 'ui\\export\\pause\\extrasmenu.gfx'
# SHA-256 of the movie (183053 bytes, 1.00 and 1.09) the rewrite below was written for.
EXTRAS_SHA256 = '39ce37590b79545194bda2c21f2213ad86b45389a5709e0c6ade896c0eb9a1f0'
# Character ids: the label clip (its TextField "txt") and the item clips that place it ("label").
LABEL, LABEL_TEXT = 6, 5
ITEMS = {7: 'ExtrasSubOptionItem', 8: 'ExtrasCategoryItem'}


class Bits:
    """Big-endian bit fields from `pos` (SWF RECT and MATRIX records)."""

    def __init__(self, data, pos):
        self.data, self.bit = data, pos * 8

    def take(self, n, signed=False):
        v = 0
        for _ in range(n):
            v = (v << 1) | (self.data[self.bit >> 3] >> (7 - (self.bit & 7)) & 1)
            self.bit += 1
        return v - (1 << n) if signed and n and v >> (n - 1) else v


def sprites(data):
    """{sprite id: its tags} of the movie's DefineSprites."""
    out = {}
    for code, _, body, _ in tags(data, movie_start(data)):
        if code == 39:
            out[int.from_bytes(data[body:body + 2], 'little')] = tags(data, body + 4)
    return out


def text_field_x(data, cid):
    """(xmin, xmax) of DefineEditText `cid`'s bounds, in twips."""
    for code, _, body, _ in tags(data, movie_start(data)):
        if code == 37 and int.from_bytes(data[body:body + 2], 'little') == cid:
            b = Bits(data, body + 2)
            n = b.take(5)
            return b.take(n, True), b.take(n, True)
    raise ValueError(f'no text field {cid}')


def placement(data, sprite_tags, cid, name):
    """Offset of the matrix of the PlaceObject2 (character, matrix and name, with or without a colour
    transform: flags 0x26 / 0x2e) that places `cid` as `name` among `sprite_tags`."""
    found = [body + 5 for code, _, body, length in sprite_tags
             if code == 26 and data[body] & ~0x08 == 0x26 and int.from_bytes(data[body + 3:body + 5], 'little') == cid
             and data[body + length - len(name) - 1:body + length] == name.encode() + b'\0']
    if len(found) != 1:
        raise ValueError(f'{len(found)} placements of {name}, not one')
    return found[0]


def translation(data, m):
    """(n, tx, ty, bit offset of tx) of the translation-only matrix at `m`."""
    b = Bits(data, m)
    if b.take(1) or b.take(1):
        raise ValueError('the matrix has scale or rotation')
    n = b.take(5)
    at = b.bit - m * 8
    return n, b.take(n, True), b.take(n, True), at


def with_tx(data, m, tx):
    """`data` with the translation-only matrix at `m` given x `tx` (twips), in the same bits."""
    n, _, _, at = translation(data, m)
    if not -(1 << (n - 1)) <= tx < 1 << (n - 1):
        raise ValueError('the new x does not fit the matrix')
    size = (at + 2 * n + 7) // 8
    bits = int.from_bytes(data[m:m + size], 'big')
    shift = size * 8 - at - n
    bits = (bits & ~(((1 << n) - 1) << shift)) | ((tx & ((1 << n) - 1)) << shift)
    return data[:m] + bits.to_bytes(size, 'big') + data[m + size:]


def label_offset(data):
    """The middle of the label's text field, in twips from the label clip's origin."""
    xmin, xmax = text_field_x(data, LABEL_TEXT)
    _, field_x, _, _ = translation(data, placement(data, sprites(data)[LABEL], LABEL_TEXT, 'txt'))
    return field_x + (xmin + xmax) / 2


def rewrite_extras(data):
    """The Extras movie with the item labels centred (same size), or ValueError when it is not the
    expected movie."""
    if hashlib.sha256(data).hexdigest() != EXTRAS_SHA256:
        raise ValueError('not the Extras movie this rewrite was made for')
    tx = -round(label_offset(data))
    found = sprites(data)
    for item in ITEMS:
        m = placement(data, found[item], LABEL, 'label')
        if translation(data, m)[1] != 0:
            raise ValueError(f'{ITEMS[item]}: the label is not at x 0')
        data = with_tx(data, m, tx)
    return data


if __name__ == '__main__':
    import sys
    with open(sys.argv[1], 'rb') as f:
        old = f.read()
    new = rewrite_extras(old)
    print(f'label offset {label_offset(old) / 20} px; {len(new)} bytes, sha256 {hashlib.sha256(new).hexdigest()}')
    if len(sys.argv) > 2:
        with open(sys.argv[2], 'wb') as f:
            f.write(new)
