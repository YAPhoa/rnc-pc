#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The game's files as the PS4 sees them, and which build of the game they are.

A PS4 game update (patch package) holds only what changed: a new eboot.bin, sce_sys, the modules it
replaces or adds, new asset archives (asset_archive/p0000NN) and a new asset_archive/toc. With the
update installed, /app0 is the merged view: an update file wins over the game's own. GameFiles is
that view for the setup scripts; the runtime does the same for the game (src/runtime_file.c).

The update is found next to the game: `<game>-patch` or `<game>-UPDATE` (the folder name of the
dump, with that suffix), or named with --update DIR / RNC_UPDATE_DIR; --update none turns it off.
It must have an eboot.bin and a param.sfo with the game's TITLE_ID.

Builds: 1.00 and 1.09 are the two this runner supports (their eboot SHA-256 below, also in
src/runtime_sites.c). Any other build is handled as 1.00 before APP_VER 01.09 and as 1.09 from it
on (`handling`), with the features whose code differs switched off by the runtime.

The asset archive: layout.csv (in the game only) names every asset and its built file, whose name
is the asset id; the toc (the update's, when there is one) gives each asset id its archive file and
offset. Assets resolves names through both, so an asset the update moved is read from the update.

No third-party modules or Python dependencies.
"""
import csv
import os
from pathlib import Path
import struct
import zlib

from prepare import read_sfo

UPDATE_SUFFIXES = ('-patch', '-UPDATE')
# eboot.bin SHA-256 -> APP_VER of the builds the runner was made for.
KNOWN_EBOOTS = {
    'fdf72d683f305ab1a70adfe246e9ac1dbbd4ceb988b1327157b6bda55476697d': '01.00',
    'd0bbf7a28ff633bf8f80379c00bd12209611cfcafcaaa39598263f34c366113b': '01.09',
}
SUPPORTED = ('01.00', '01.09')


def app_number(version):
    """APP_VER 'MM.mm' as MM*100+mm, or None."""
    try:
        major, minor = str(version).split('.')
        if len(major) == 2 and len(minor) == 2:
            return int(major) * 100 + int(minor)
    except ValueError:
        pass
    return None


def handling(app_version, eboot_sha256=None):
    """(build whose handling the game gets, exact): an exact known eboot, else 01.00 before APP_VER
    01.09 and 01.09 from it on (src/runtime_sites.c rnc_build_choose)."""
    if eboot_sha256 in KNOWN_EBOOTS:
        return KNOWN_EBOOTS[eboot_sha256], True
    n = app_number(app_version)
    return ('01.09' if n is not None and n >= 109 else '01.00'), False


def handling_note(app_version, eboot_sha256=None):
    """The line the setup and run.py print for a build that is not 1.00 or 1.09 (None for those)."""
    build, exact = handling(app_version, eboot_sha256)
    if exact:
        return None
    return (f'Game {app_version or "of unknown version"}: not 1.00 or 1.09; using {build[1:]} handling '
            '(features whose code differs are off; errors in this version are not handled)')


def is_update(folder, title_id=None):
    """Whether `folder` looks like an update of the game `title_id`: eboot.bin and a param.sfo."""
    folder = Path(folder)
    sfo = read_sfo(folder / 'sce_sys' / 'param.sfo')
    if not (folder / 'eboot.bin').is_file() or not sfo:
        return False
    return title_id is None or sfo.get('TITLE_ID') == title_id


def find_update(game, choice=None, env=os.environ):
    """The update folder for `game`, or None. `choice`: a folder, 'none' (no update), or None: then
    RNC_UPDATE_DIR, then a sibling `<game>-patch` / `<game>-UPDATE` holding an update of the game.
    A named folder that is no update of the game raises ValueError."""
    game = Path(game)
    choice = choice if choice is not None else env.get('RNC_UPDATE_DIR') or None
    title = (read_sfo(game / 'sce_sys' / 'param.sfo') or {}).get('TITLE_ID')
    if choice is not None:
        if str(choice).lower() == 'none':
            return None
        folder = Path(choice)
        if not is_update(folder, title):
            raise ValueError(f'{folder} is not an update of {title or "this game"} '
                             '(it needs eboot.bin and sce_sys/param.sfo with the same TITLE_ID)')
        return folder.resolve()
    for suffix in UPDATE_SUFFIXES:
        folder = game.parent / (game.name + suffix)
        if folder.is_dir() and folder.resolve() != game.resolve() and is_update(folder, title):
            return folder.resolve()
    return None


class GameFiles:
    """The game folder with an optional update over it: path() is the file the PS4 would open."""

    def __init__(self, game, update=None):
        self.game = Path(game)
        self.update = Path(update) if update else None

    def path(self, relative):
        """The update's file when it has one, else the game's (which may not exist)."""
        if self.update is not None:
            candidate = self.update / relative
            if candidate.is_file():
                return candidate
        return self.game / relative

    def is_file(self, relative):
        return self.path(relative).is_file()

    def folder(self, relative):
        """Every file in a folder of the merged view, by name (the update's first)."""
        files = {}
        for root in ([self.update] if self.update is not None else []) + [self.game]:
            folder = root / relative
            if folder.is_dir():
                for p in sorted(folder.iterdir()):
                    if p.is_file():
                        files.setdefault(p.name, p)
        return [files[name] for name in sorted(files)]

    def sfo(self):
        return read_sfo(self.path('sce_sys/param.sfo')) or {}

    def version(self):
        return str(self.sfo().get('APP_VER', ''))

    def inputs(self):
        """Every file the prepared image is made from (for its up-to-date check)."""
        names = ['eboot.bin', 'sce_sys/param.sfo', 'asset_archive/toc', 'asset_archive/layout.csv']
        paths = [self.path(n) for n in names]
        paths += self.folder('sce_module')
        return paths

    def args(self):
        """The command-line arguments that name this view for the scripts."""
        return [str(self.game)] + (['--update', str(self.update)] if self.update is not None else [])


def files_of(game):
    """A GameFiles for a game folder (no update), or the GameFiles itself."""
    return game if isinstance(game, GameFiles) else GameFiles(game)


def add_arguments(parser):
    """game and --update, as every setup script takes them."""
    parser.add_argument('game', type=Path)
    parser.add_argument('--update', type=Path, default=None,
                        help='a game update over GAME (the PS4 merged view: its files first)')


def from_args(args):
    return GameFiles(args.game, args.update)


# --- the asset archive ---------------------------------------------------------------------------

TOC_MAGIC = 0x77af12af
SECTION_ARCHIVES, SECTION_IDS, SECTION_SIZES, SECTION_OFFSETS = 0x398abff0, 0x506d7b8a, 0x65bcf461, 0xdcd720b5


def read_toc(data):
    """{asset id: (archive file name, offset, size)} from an asset_archive/toc: an 8-byte header
    (magic, size), then a zlib stream holding a DAT1 block whose sections are the archive files
    (24 bytes each: two u32, a 16-byte name), the asset ids (u64), their sizes (u32 count of
    variants, u32 size, u32 first offset) and the offsets (u32 archive index, u32 offset). An asset
    with several variants (languages) gets the first."""
    magic, size = struct.unpack_from('<II', data, 0)
    if magic != TOC_MAGIC:
        raise ValueError('not an asset archive toc')
    block = zlib.decompressobj().decompress(data[8:])
    if len(block) != size or block[:4] != b'1TAD':
        raise ValueError('bad toc block')
    count, = struct.unpack_from('<I', block, 12)
    sections = {}
    for i in range(count):
        key, offset, length = struct.unpack_from('<III', block, 16 + 12 * i)
        if offset + length > len(block):
            raise ValueError('bad toc section')
        sections[key] = block[offset:offset + length]
    try:
        names = sections[SECTION_ARCHIVES]
        archives = [names[i + 8:i + 24].split(b'\0')[0].decode('ascii') for i in range(0, len(names), 24)]
        ids = struct.unpack(f'<{len(sections[SECTION_IDS]) // 8}Q', sections[SECTION_IDS])
        sizes, offsets = sections[SECTION_SIZES], sections[SECTION_OFFSETS]
    except KeyError as e:
        raise ValueError('toc section missing') from e
    if len(sizes) != 12 * len(ids):
        raise ValueError('bad toc sizes')
    assets = {}
    for i, asset in enumerate(ids):
        variants, length, first = struct.unpack_from('<III', sizes, 12 * i)
        if asset in assets or not variants or 8 * first + 8 > len(offsets):
            continue
        archive, offset = struct.unpack_from('<II', offsets, 8 * first)
        if archive < len(archives):
            assets[asset] = (archives[archive], offset, length)
    return assets


class Assets:
    """Assets by name (layout.csv's asset path), located through the merged view's toc."""

    def __init__(self, files):
        self.files = files
        self.names = {}  # asset path -> asset id
        with open(files.path('asset_archive/layout.csv'), newline='', encoding='utf-8') as f:
            rows = csv.reader(f)
            next(rows, None)
            for row in rows:
                if len(row) > 1 and '/' in row[1]:
                    try:
                        self.names.setdefault(row[0], int(row[1].rsplit('/', 1)[1].split('.')[0], 16))
                    except ValueError:
                        continue
        self.toc = read_toc(files.path('asset_archive/toc').read_bytes())

    def find(self, prefix='', suffixes=('',)):
        """Asset paths starting with `prefix` and ending with one of `suffixes`."""
        return [name for name in self.names if name.startswith(prefix) and name.endswith(tuple(suffixes))]

    def locate(self, name):
        """(archive file name, offset, size) of an asset; KeyError when it is not in the toc."""
        return self.toc[self.names[name]]

    def archive_path(self, archive):
        return self.files.path(f'asset_archive/{archive}')

    def read(self, name):
        """The asset's bytes as stored in its archive."""
        archive, offset, size = self.locate(name)
        with open(self.archive_path(archive), 'rb') as f:
            f.seek(offset)
            data = f.read(size)
        if len(data) != size:
            raise ValueError(f'{name}: short read from {archive}')
        return data
