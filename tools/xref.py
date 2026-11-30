#!/usr/bin/env python3
"""Find code that references a guest address: RIP-relative operands and direct call/jmp rel32.

    python3 tools/xref.py TARGET [TARGET...] [--elf out/game/01.00/eboot.elf]

The default ELF is out/game/01.00's (game 1.09's with RNC_GAME_VERSION=01.09).

Brute force over every byte of the executable segments: a 32-bit displacement d at guest offset p
refers to TARGET when p + 4 + tail + d == TARGET, where tail is 0 (operand last), 1 (imm8 follows)
or 4 (imm32 follows). Each hit prints the guest offset of the displacement; confirm it with
tools/dis.py (a hit can be a coincidence inside other bytes; real ones decode cleanly). call/jmp
rel32 hits are those whose byte before the displacement is e8/e9.
"""
import argparse
from pathlib import Path
import struct

import numpy as np

ROOT = Path(__file__).resolve().parent.parent


def image_dir():
    """The prepared game image: out/game/<RNC_GAME_VERSION, default 01.00> (run.py keeps one per
    version), or out/game itself from before that."""
    import os
    folder = ROOT / 'out' / 'game' / os.environ.get('RNC_GAME_VERSION', '01.00')
    return folder if folder.is_dir() else ROOT / 'out' / 'game'


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('targets', nargs='+', type=lambda s: int(s, 16))
    p.add_argument('--elf', type=Path, default=image_dir() / 'eboot.elf')
    a = p.parse_args()
    elf = a.elf.read_bytes()
    phoff, = struct.unpack_from('<Q', elf, 0x20)
    phnum, = struct.unpack_from('<H', elf, 0x38)
    for i in range(phnum):
        p_type, flags, off, vaddr, _, filesz, _, _ = struct.unpack_from('<IIQQQQQQ', elf, phoff + i * 56)
        if p_type != 1 or not flags & 1 or not filesz:
            continue
        code = np.frombuffer(elf, dtype=np.uint8, count=filesz, offset=off)
        n = filesz - 4
        disp = (code[0:n].astype(np.int64) | code[1:n + 1].astype(np.int64) << 8 |
                code[2:n + 2].astype(np.int64) << 16 | code[3:n + 3].astype(np.int64) << 24)
        disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
        where = np.arange(n, dtype=np.int64) + vaddr
        for target in a.targets:
            for tail in (0, 1, 4):
                for hit in np.nonzero(where + 4 + tail + disp == target)[0]:
                    kind = {0xe8: 'call', 0xe9: 'jmp'}.get(int(code[hit - 1]), 'rip') if hit else 'rip'
                    if kind != 'rip' and tail:
                        continue
                    print(f'{target:#x} <- {int(where[hit]):#x} ({kind}{", imm" + str(tail * 8) if tail else ""})')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
