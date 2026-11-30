#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Lay out Ratchet & Clank's button prompt glyph sets next to the game image.

    python scripts/prompts.py GAME --out OUT

R&C draws each prompt from one of 21 small BC7 textures, ui\\textures\\buttons\\ps4\\key_0..20,
loaded at boot and kept resident. This writes OUT/prompts/<set>/key_N.bc7 for the sets ps4 (the
game's own, read from the dump: asset_archive/layout.csv gives each texture's archive and offset;
an entry is a 0x24-byte header, then one LZ4 block holding an 0x54-byte texture header and the
texture data; with a game update its toc says which archive holds each one now: scripts/rnc_game.py),
xbox and keyboard (assets/prompts/<set>/key_N.bc7 from tools/encode_prompts.py; a
key a set leaves alone gets the ps4 glyph). Each file is the texture data exactly as it lands in
guest memory: src/runtime_prompts.c finds the loaded glyphs by the ps4 bytes and writes the set
of the device in use over them.

No third-party modules or Python dependencies.
"""
import argparse
from pathlib import Path
import shutil
import struct
import sys

from rnc_game import Assets, add_arguments, files_of, from_args

PORT = Path(__file__).resolve().parent.parent
ASSETS = PORT / 'assets' / 'prompts'
KEYS = 21
PREFIX = 'ui\\textures\\buttons\\ps4\\key_'
SETS = ('xbox', 'keyboard')


def lz4_block_decompress(src, size):
    """One raw LZ4 block (no frame header) that must give `size` bytes."""
    out = bytearray()
    i = 0
    while i < len(src):
        token = src[i]
        i += 1
        n = token >> 4
        if n == 15:
            while True:
                b = src[i]
                i += 1
                n += b
                if b != 255:
                    break
        out += src[i:i + n]
        i += n
        if i >= len(src):
            break
        offset = src[i] | src[i + 1] << 8
        i += 2
        if not offset or offset > len(out):
            raise ValueError('bad LZ4 match offset')
        n = token & 15
        if n == 15:
            while True:
                b = src[i]
                i += 1
                n += b
                if b != 255:
                    break
        n += 4
        start = len(out) - offset
        for k in range(n):
            out.append(out[start + k])
    if len(out) != size:
        raise ValueError(f'LZ4 block gave {len(out)} bytes, expected {size}')
    return bytes(out)


def game_glyphs(game):
    """key number -> the game's texture data, from the dump's asset archive (`game`: the game
    folder or a rnc_game.GameFiles)."""
    assets = Assets(files_of(game))
    glyphs = {}
    for key in range(KEYS):
        name = f'{PREFIX}{key}.texture'
        try:
            entry = assets.read(name)
        except KeyError:
            raise ValueError(f'{name} is not in the asset archive') from None
        header, data = struct.unpack_from('<2I', entry, 4)
        built = lz4_block_decompress(entry[0x24:], header + data)
        if built[:4] != b'1TAD' or data not in (2048, 4096):
            raise ValueError(f'{PREFIX}{key}.texture is not a built BC7 texture')
        glyphs[key] = bytes(built[header:])
    return glyphs


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_arguments(p)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    try:
        ps4 = game_glyphs(from_args(a))
    except (OSError, ValueError) as e:
        print(f'Button prompts: {e}; the game keeps its PS4 prompts', file=sys.stderr)
        return 0
    out = a.out / 'prompts'
    shutil.rmtree(out, ignore_errors=True)
    (out / 'ps4').mkdir(parents=True)
    for key, data in ps4.items():
        (out / 'ps4' / f'key_{key}.bc7').write_bytes(data)
    for name in SETS:
        (out / name).mkdir()
        replaced = 0
        for key in range(KEYS):
            glyph = ASSETS / name / f'key_{key}.bc7'
            data = glyph.read_bytes() if glyph.is_file() else ps4[key]
            if len(data) != len(ps4[key]):
                print(f'Button prompts: {glyph} is {len(data)} bytes, the game\'s is {len(ps4[key])}; kept the game\'s')
                data = ps4[key]
            replaced += data != ps4[key]
            (out / name / f'key_{key}.bc7').write_bytes(data)
        print(f'Button prompts: {name}: {replaced} of {KEYS} glyphs')
    return 0


if __name__ == '__main__':
    sys.exit(main())
