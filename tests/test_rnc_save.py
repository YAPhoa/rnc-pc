"""Save editor (tools/rnc_save.py): the name hash the save's section table uses, the LZ4 block reader
the level assets need, a save written back unchanged when nothing is asked, and with the dump
(RNC_GAME_DIR) every level's checkpoint table, named, with at most one default (Quartu's
names none)."""
from paths import ROOT
import os
import struct
import sys
import tempfile
import unittest
from argparse import Namespace
from pathlib import Path

if str(ROOT / 'tools') not in sys.path:
    sys.path.insert(0, str(ROOT / 'tools'))
import rnc_save as R

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None


def tiny_save():
    """A DAT1 file with one empty Checkpoint-less section: enough for the container code."""
    body = b'\0' * 16
    head = struct.pack('<4sIII', b'1TAD', 1, 0, 1) + struct.pack('<III', R.name_hash('XPSystem'), 32, 16)
    data = bytearray(head + b'\0' * (32 - len(head)) + body)
    struct.pack_into('<I', data, 8, len(data))
    return bytes(data)


class RncSaveTest(unittest.TestCase):
    def test_name_hash(self):
        # the section names hash as the game's save manager does (CRC-32 table, init = poly, no xor)
        self.assertEqual(R.name_hash('Checkpoint'), 0xd436a987)
        self.assertEqual(R.name_hash('HeroSystem'), 0x00d0a9df)

    def test_lz4_block(self):
        # literals 'abc', then a match of 6 at offset 3 -> 'abcabcabc'; then the last literals 'x'
        src = bytes([0x32]) + b'abc' + struct.pack('<H', 3) + bytes([0x10]) + b'x'
        self.assertEqual(R.lz4_block(src, 10), b'abcabcabcx')

    def test_container(self):
        s = R.Save(tiny_save())
        self.assertEqual(s.sections['XPSystem'], (32, 16))
        with self.assertRaises(ValueError):
            R.Save(b'XXXX' + tiny_save()[4:])

    @unittest.skipUnless(GAME, 'needs the dump (RNC_GAME_DIR)')
    def test_checkpoints(self):
        for lv in R.LEVEL_FILES:
            table = R.checkpoints(lv)
            self.assertTrue(table, R.lvname(lv))
            self.assertLessEqual(sum(c['default'] for c in table), 1, R.lvname(lv))
            self.assertTrue(all(not c['name'].startswith('?') for c in table), R.lvname(lv))
        self.assertEqual(R.find_checkpoint(6, 'RIL_1_04')['hash'], R.name_hash('RIL_1_04'))

    def test_write_unchanged(self):
        save = ROOT / 'user/savedata/1/CUSA01047/rcps4/rcps4.save'
        if not save.exists():
            self.skipTest('no campaign save in user/')
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'out.save'
            args = Namespace(save=str(save), out=str(out), level=None, checkpoint='keep', unlock_all=False,
                             visit_all=False, bolts=None, raritanium=None, all_weapons=False, all_gadgets=False,
                             weapon_level=None, ammo=None, preorder=False)
            with open(os.devnull, 'w') as null:
                stdout, sys.stdout = sys.stdout, null
                try:
                    R.write(args)
                finally:
                    sys.stdout = stdout
            self.assertEqual(out.read_bytes(), save.read_bytes())


if __name__ == '__main__':
    unittest.main()
