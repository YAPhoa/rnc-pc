"""Both supported builds of the game, end to end without a boot: run.py prepares each one into its
own image, and the runner finds every patch site of that build in it (rnc-pc --check-sites).

Needs the dump (RNC_GAME_DIR, the game's 1.00), its 1.09 update (RNC_UPDATE_DIR, or the folder next
to the dump named like it plus -patch) and a built runner (RNC_EXE, else out/rnc-pc); skips
without them. Each preparation takes a few seconds and writes only to a temporary folder."""
from paths import ROOT
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from rnc_game import GameFiles, find_update

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None
EXE = Path(os.environ['RNC_EXE']) if os.environ.get('RNC_EXE') else ROOT / 'out' / (
    'rnc-pc.exe' if sys.platform == 'win32' else 'rnc-pc')


def update_folder():
    if not GAME or not (GAME / 'eboot.bin').is_file():
        return None
    try:
        return find_update(GAME)
    except ValueError:
        return None


UPDATE = update_folder()


def prepare(out, update):
    command = [sys.executable, str(ROOT / 'run.py'), 'prepare', '--game', str(GAME), '--out', str(out),
               '--update', str(update) if update else 'none']
    result = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                            encoding='utf-8', errors='replace')
    return result.returncode, result.stdout


def check_sites(out):
    result = subprocess.run([str(EXE), str(out / 'boot-linked.bin'), '--check-sites'], stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8',
                            errors='replace', timeout=120)
    return result.returncode, result.stdout


@unittest.skipUnless(GAME and (GAME / 'eboot.bin').is_file() and EXE.is_file(),
                     'needs the game dump (RNC_GAME_DIR) and a built runner (RNC_EXE or out/rnc-pc)')
class VersionTests(unittest.TestCase):
    def check(self, update, version):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / 'image'
            code, log = prepare(out, update)
            self.assertEqual(code, 0, log[-2000:])
            self.assertEqual(GameFiles(GAME, update).version(), version)
            self.assertNotIn('not 1.00 or 1.09', log)
            code, log = check_sites(out)
            self.assertIn(f'Game: build {version[1:]}, one of the two this runner supports', log)
            self.assertNotIn('SITE MISSING', log, log)
            self.assertRegex(log, re.compile(r'^Sites: (\d+) of \1 found', re.M))
            self.assertEqual(code, 0, log[-2000:])

    def test_100_every_site(self):
        self.check(None, '01.00')

    @unittest.skipUnless(UPDATE, 'needs the 1.09 update (RNC_UPDATE_DIR or <game>-patch next to the dump)')
    def test_109_every_site(self):
        self.check(UPDATE, '01.09')


if __name__ == '__main__':
    unittest.main()
