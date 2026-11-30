"""The game's files with an update over them, which build's handling a version gets, and the asset
archive's toc (scripts/rnc_game.py), without game files."""
from paths import ROOT
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(ROOT))
import rnc_game
from rnc_game import GameFiles, find_update, handling, handling_note, read_toc


def sfo(values):
    """A param.sfo with UTF-8 string values (prepare.load_sfo's format)."""
    keys, data, entries = b'', b'', b''
    for name, value in values.items():
        raw = value.encode() + b'\0'
        entries += struct.pack('<HHIII', len(keys), 0x0204, len(raw), len(raw), len(data))
        keys += name.encode() + b'\0'
        data += raw
    key_offset = 20 + len(entries)
    data_offset = key_offset + len(keys)
    return struct.pack('<4sIIII', b'\0PSF', 0x101, key_offset, data_offset, len(values)) + entries + keys + data


def game_folder(root, name, title='CUSA01047', version='01.00', files=('eboot.bin',)):
    folder = Path(root) / name
    (folder / 'sce_sys').mkdir(parents=True)
    (folder / 'sce_sys' / 'param.sfo').write_bytes(sfo({'TITLE_ID': title, 'APP_VER': version}))
    for f in files:
        (folder / f).parent.mkdir(parents=True, exist_ok=True)
        (folder / f).write_bytes(f'{name}:{f}'.encode())
    return folder


def toc(archives, assets):
    """An asset_archive/toc: archives [(name)], assets [(id, archive index, offset, size)]."""
    names = b''.join(struct.pack('<II', 0, i) + n.encode().ljust(16, b'\0') for i, n in enumerate(archives))
    ids = b''.join(struct.pack('<Q', a[0]) for a in assets)
    sizes = b''.join(struct.pack('<III', 1, a[3], i) for i, a in enumerate(assets))
    offsets = b''.join(struct.pack('<II', a[1], a[2]) for a in assets)
    sections = [(rnc_game.SECTION_ARCHIVES, names), (rnc_game.SECTION_IDS, ids),
                (rnc_game.SECTION_SIZES, sizes), (rnc_game.SECTION_OFFSETS, offsets)]
    header = b'1TAD' + struct.pack('<III', 0, 0, len(sections))
    at = len(header) + 12 * len(sections)
    table, body = b'', b''
    for key, data in sections:
        table += struct.pack('<III', key, at + len(body), len(data))
        body += data
    block = header + table + body
    packed = zlib.compress(block)[:-4]  # the game's streams are not closed: no adler32
    return struct.pack('<II', rnc_game.TOC_MAGIC, len(block)) + packed


class HandlingTests(unittest.TestCase):
    def test_known_eboots_are_exact(self):
        for sha, version in rnc_game.KNOWN_EBOOTS.items():
            self.assertEqual(handling('01.04', sha), (version, True))
            self.assertIsNone(handling_note('01.04', sha))

    def test_other_builds_fall_back_by_version(self):
        for version in ('01.00', '01.01', '01.04', '01.08'):
            self.assertEqual(handling(version), ('01.00', False))
        for version in ('01.09', '01.10', '02.00'):
            self.assertEqual(handling(version), ('01.09', False))
        for version in ('', None, '1.4', 'xx.yy', '01.4'):
            self.assertEqual(handling(version), ('01.00', False))
        self.assertEqual(handling_note('01.04'), 'Game 01.04: not 1.00 or 1.09; using 1.00 handling '
                         '(features whose code differs are off; errors in this version are not handled)')
        self.assertIn('using 1.09 handling', handling_note('01.12'))
        self.assertIn('of unknown version', handling_note(''))


class UpdateTests(unittest.TestCase):
    def test_sibling_named_update_or_none(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = game_folder(tmp, 'CUSA01047')
            self.assertIsNone(find_update(game, env={}))
            patch = game_folder(tmp, 'CUSA01047-patch', version='01.09')
            self.assertEqual(find_update(game, env={}), patch.resolve())
            self.assertIsNone(find_update(game, 'none', env={}))
            self.assertIsNone(find_update(game, env={'RNC_UPDATE_DIR': 'none'}))
            other = game_folder(tmp, 'elsewhere', version='01.09')
            self.assertEqual(find_update(game, str(other), env={}), other.resolve())
            self.assertEqual(find_update(game, env={'RNC_UPDATE_DIR': str(other)}), other.resolve())

    def test_upper_case_suffix_and_wrong_title(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = game_folder(tmp, 'CUSA01047')
            game_folder(tmp, 'CUSA01047-patch', title='CUSA00000')  # another game's: skipped
            upper = game_folder(tmp, 'CUSA01047-UPDATE', version='01.09')
            self.assertEqual(find_update(game, env={}), upper.resolve())
            with self.assertRaises(ValueError):
                find_update(game, str(Path(tmp) / 'CUSA01047-patch'), env={})
            with self.assertRaises(ValueError):
                find_update(game, str(Path(tmp) / 'missing'), env={})

    def test_merged_view(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = game_folder(tmp, 'g', files=('eboot.bin', 'sce_module/libc.prx', 'sce_module/libSceFios2.prx'))
            patch = game_folder(tmp, 'p', version='01.09', files=('eboot.bin', 'sce_module/libc.prx',
                                                                  'sce_module/libSceNpToolkit.prx'))
            files = GameFiles(game, patch)
            self.assertEqual(files.path('eboot.bin').read_bytes(), b'p:eboot.bin')
            self.assertEqual(files.path('sce_module/libSceFios2.prx'), game / 'sce_module/libSceFios2.prx')
            self.assertEqual(files.version(), '01.09')
            self.assertEqual([p.name for p in files.folder('sce_module')],
                             ['libSceFios2.prx', 'libSceNpToolkit.prx', 'libc.prx'])
            self.assertEqual(files.folder('sce_module')[2].parent.parent, patch)
            self.assertEqual(files.args(), [str(game), '--update', str(patch)])
            self.assertEqual(GameFiles(game).version(), '01.00')
            self.assertEqual(GameFiles(game).args(), [str(game)])


class TocTests(unittest.TestCase):
    def test_assets_resolve_through_the_update_toc(self):
        with tempfile.TemporaryDirectory() as tmp:
            game = game_folder(tmp, 'g')
            patch = game_folder(tmp, 'p', version='01.09')
            archive = game / 'asset_archive'
            archive.mkdir()
            (archive / 'g000001').write_bytes(b'..old-a..old-b')
            (patch / 'asset_archive').mkdir()
            (patch / 'asset_archive' / 'p000035').write_bytes(b'new-b')
            (archive / 'layout.csv').write_text(
                'Asset Path,Built Path\n'
                'ui\\a.texture,built/00000000000000aa.texture\n'
                'ui\\b.texture,built/00000000000000bb.texture\n', encoding='utf-8')
            (archive / 'toc').write_bytes(toc(['g000001'], [(0xaa, 0, 2, 5), (0xbb, 0, 9, 5)]))
            (patch / 'asset_archive' / 'toc').write_bytes(
                toc(['g000001', 'p000035'], [(0xaa, 0, 2, 5), (0xbb, 1, 0, 5)]))
            base = rnc_game.Assets(GameFiles(game))
            self.assertEqual(base.read('ui\\a.texture'), b'old-a')
            self.assertEqual(base.read('ui\\b.texture'), b'old-b')
            merged = rnc_game.Assets(GameFiles(game, patch))
            self.assertEqual(merged.read('ui\\a.texture'), b'old-a')
            self.assertEqual(merged.locate('ui\\b.texture'), ('p000035', 0, 5))
            self.assertEqual(merged.read('ui\\b.texture'), b'new-b')
            self.assertEqual(sorted(merged.find('ui\\', ('.texture',))), ['ui\\a.texture', 'ui\\b.texture'])

    def test_bad_tocs_are_refused(self):
        good = toc(['g000001'], [(1, 0, 0, 4)])
        self.assertEqual(read_toc(good), {1: ('g000001', 0, 4)})
        with self.assertRaises(ValueError):
            read_toc(b'\0' * 8 + good[8:])
        with self.assertRaises(ValueError):
            read_toc(good[:8] + zlib.compress(b'not a dat1 block'))


if __name__ == '__main__':
    unittest.main()
