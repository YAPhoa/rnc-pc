#!/usr/bin/env python3
"""Disassemble guest code by guest offset (the offsets the runner's Fault/STOP lines print).

objdump refuses the PS4 ELF types (ET_SCE_EXEC 0xfe00 and friends), so this maps the offset to
file bytes through the program headers and runs `objdump -b binary` on them. Calls and jumps into
a PLT stub (jmp [rip+d]) are annotated with the import's name, from the image's boot.bin
relocations and src/import_names.inc. The image is out/game/01.00 (game 1.09's: RNC_GAME_VERSION=01.09).

    python3 tools/dis.py OFFSET [--before N] [--after N] [--elf out/game/01.00/eboot.elf]

OFFSET is hex (0x177cc6a). --before/--after are byte counts around it (default 96 / 48, decimal or
0x...); the listing starts at OFFSET-before, so the first lines may decode mid-instruction.
"""
import argparse
import re
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CALL = re.compile(r'\b(call|jmp)\s+0x([0-9a-f]+)$')
PAIR = re.compile(r'\{"([^"]+)","([^"]+)"\}')


def image_dir():
    """The prepared game image: out/game/<RNC_GAME_VERSION, default 01.00> (run.py keeps one per
    version), or out/game itself from before that."""
    import os
    folder = ROOT / 'out' / 'game' / os.environ.get('RNC_GAME_VERSION', '01.00')
    return folder if folder.is_dir() else ROOT / 'out' / 'game'


def segments(elf):
    phoff, = struct.unpack_from('<Q', elf, 0x20)
    phnum, = struct.unpack_from('<H', elf, 0x38)
    for i in range(phnum):
        p_type, _, off, vaddr, _, filesz, _, _ = struct.unpack_from('<IIQQQQQQ', elf, phoff + i * 56)
        if p_type == 1 and filesz:
            yield vaddr, off, filesz


def import_slots():
    """GOT slot (guest offset) -> import name (or NID#lib when unnamed)."""
    boot = image_dir() / 'boot.bin'
    if not boot.is_file():
        return {}
    raw = boot.read_bytes()
    _, _, _, ns, nr, ni, _ = struct.unpack_from('<8s6Q', raw, 0)
    pos = 56 + ns * 24
    names = [raw[pos + i * 128:pos + i * 128 + 128].split(b'\0', 1)[0].decode() for i in range(ni)]
    pos += ni * 128
    by_nid = {key.split('#')[0]: name for key, name in PAIR.findall((ROOT / 'src' / 'import_names.inc').read_text())}
    slots = {}
    for i in range(nr):
        target, kind, value, _ = struct.unpack_from('<QQqq', raw, pos + i * 32)
        if kind:
            slots[target] = by_nid.get(names[value].split('#')[0], names[value])
    return slots


def plt_name(elf, segs, slots, target):
    for vaddr, off, size in segs:
        if vaddr <= target <= vaddr + size - 6:
            code = elf[off + target - vaddr:off + target - vaddr + 6]
            if code[:2] == b'\xff\x25':
                return slots.get(target + 6 + struct.unpack_from('<i', code, 2)[0])
    return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('offset', type=lambda s: int(s, 16))
    p.add_argument('--before', type=lambda s: int(s, 0), default=96)
    p.add_argument('--after', type=lambda s: int(s, 0), default=48)
    p.add_argument('--elf', type=Path, default=image_dir() / 'eboot.elf')
    a = p.parse_args()
    elf = a.elf.read_bytes()
    segs = list(segments(elf))
    slots = import_slots()
    for vaddr, off, size in segs:
        if vaddr <= a.offset < vaddr + size:
            start = max(vaddr, a.offset - a.before)
            end = min(vaddr + size, a.offset + a.after)
            # A closed file in a temporary folder: Windows does not let objdump open a
            # NamedTemporaryFile this process still holds open (it then printed nothing).
            with tempfile.TemporaryDirectory() as tmp:
                code = Path(tmp) / 'code.bin'
                code.write_bytes(elf[off + start - vaddr:off + end - vaddr])
                result = subprocess.run(['objdump', '-D', '-b', 'binary', '-m', 'i386:x86-64', '-M', 'intel',
                                         f'--adjust-vma={start:#x}', str(code)], capture_output=True, text=True)
            if result.returncode:
                raise SystemExit(f'objdump failed: {result.stderr.strip()}')
            out = result.stdout
            for line in out.splitlines():
                if line.strip().endswith(':') or not line.startswith(' '):
                    continue
                call = CALL.search(line)
                name = call and plt_name(elf, segs, slots, int(call.group(2), 16))
                mark = '=>' if line.strip().startswith(f'{a.offset:x}:') else '  '
                print(mark, line + (f'  <{name}>' if name else ''))
            return 0
    raise SystemExit(f'{a.offset:#x} is in no loaded segment of {a.elf}')


if __name__ == '__main__':
    raise SystemExit(main())
