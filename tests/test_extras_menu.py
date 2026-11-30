"""The Extras menu's labels centred (scripts/rnc_extras_menu.py): registered in its own group, other
bytes refused, and with the dump (RNC_GAME_DIR) the game's offset found, the frames centred, only the
two label placements changed (same size, same bytes every run), the label's middle on the frame's."""
from paths import ROOT  # noqa: F401 (puts scripts/ on sys.path)
import hashlib
import os
import unittest
from pathlib import Path

import rnc_ui_movies
from rnc_extras_menu import (EXTRAS, EXTRAS_SHA256, ITEMS, LABEL, Bits, label_offset, placement,
                             rewrite_extras, sprites, translation)
from rnc_ui_movies import movie_start, movies, tags

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None


class Registration(unittest.TestCase):
    def test_extras_movie_is_rewritten_in_its_own_group(self):
        (group, prefix), = [(g, p) for path, g, _, p in rnc_ui_movies.REWRITES if path == EXTRAS]
        self.assertEqual((group, prefix), ('layout', ''))

    def test_other_movies_are_left_alone(self):
        with self.assertRaises(ValueError):
            rewrite_extras(b'GFX' + bytes(100))


@unittest.skipUnless(GAME, 'RNC_GAME_DIR is not set')
class ExtrasMovie(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert GAME is not None
        found = {p: (a, o, s) for p, a, o, s in movies(GAME)}
        archive, offset, size = found[EXTRAS]
        with open(GAME / 'asset_archive' / archive, 'rb') as f:
            f.seek(offset)
            cls.old = f.read(size)

    def test_the_games_layout(self):
        self.assertEqual(hashlib.sha256(self.old).hexdigest(), EXTRAS_SHA256)
        # The text field's middle: 12.225 stage units right of the label clip's origin.
        self.assertEqual(label_offset(self.old), 244.5)
        # The frames (DefineShape 1 and 3, the items' bg and highlight) are centred on the origin.
        frames = set()
        for code, _, body, _ in tags(self.old, movie_start(self.old)):
            if code in (2, 22, 32, 83) and int.from_bytes(self.old[body:body + 2], 'little') in (1, 3):
                frames.add(int.from_bytes(self.old[body:body + 2], 'little'))
                b = Bits(self.old, body + 2)
                n = b.take(5)
                xmin, xmax = b.take(n, True), b.take(n, True)
                self.assertEqual(xmin, -xmax)
        self.assertEqual(frames, {1, 3})

    def test_rewrite(self):
        new = rewrite_extras(self.old)
        self.assertEqual(len(new), len(self.old))
        self.assertEqual(rewrite_extras(self.old), new)  # the same bytes on every run
        with self.assertRaises(ValueError):
            rewrite_extras(new)  # already rewritten: refused
        old_items, new_items = sprites(self.old), sprites(new)
        changed = [i for i, (a, b) in enumerate(zip(self.old, new)) if a != b]
        matrices = []
        for item in ITEMS:
            m = placement(new, new_items[item], LABEL, 'label')
            self.assertEqual(m, placement(self.old, old_items[item], LABEL, 'label'))
            n, tx, ty, _ = translation(new, m)
            old_n, old_tx, old_ty, _ = translation(self.old, m)
            self.assertEqual((n, old_tx, ty), (old_n, 0, old_ty))  # the bit widths and y kept
            self.assertLess(abs(tx + label_offset(self.old)), 1)  # within a twip of the frame's middle
            matrices.append(m)
        self.assertTrue(changed and all(any(m <= i < m + 6 for m in matrices) for i in changed))


if __name__ == '__main__':
    unittest.main()
