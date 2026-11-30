"""The main menu's exit entry (scripts/rnc_main_menu.py): in the main menu with every prompt set, and
with the dump (RNC_GAME_DIR; RNC_UPDATE_DIR or <game>-patch for 1.09) the rewrite: same size and
bytes on every run, the ABC parses, the added methods' stacks and locals fit, the game's methods call
them where they should, the movie keeps the prompt rewrite's glyphs, and the list has the slot for a
fourth entry."""
from paths import ROOT  # noqa: F401 (puts scripts/ on sys.path)
import hashlib
import os
import struct
import unittest
from pathlib import Path

import rnc_ui_movies
import test_options_page
from rnc_main_menu import CLASS, EXIT_ENUM, MAIN, MAIN_SHA256, OPS, rewrite_main_menu
from rnc_prompt_movies import movie_start, rewrite_prompts, tags
from rnc_ui_movies import Abc, abc_tags

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None
test_options_page.STACK.update({OPS['initproperty']: (2, 0)})


class Registration(unittest.TestCase):
    def test_one_main_menu_for_every_set(self):
        found = [(g, p) for path, g, _, p in rnc_ui_movies.REWRITES if path == MAIN]
        self.assertEqual(found, [('prompts', 'prompts_')])

    def test_other_movies_are_left_alone(self):
        with self.assertRaises(ValueError):
            rewrite_main_menu(b'GFX' + bytes(100))


def update_folder():
    if not GAME:
        return None
    from rnc_game import find_update
    try:
        return find_update(GAME)
    except ValueError:
        return None


def assets(update=None):
    from rnc_game import Assets, GameFiles
    return Assets(GameFiles(GAME, update))


def name(abc, index):
    return abc.strings[abc.multinames[index - 1][2] - 1].decode()


@unittest.skipUnless(GAME, 'RNC_GAME_DIR is not set')
class MainMenuMovie(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.old = assets().read(MAIN)
        cls.new = rewrite_main_menu(cls.old)

    def parsed(self, data):
        (body, length, at), = abc_tags(data)
        abc = Abc(data[at:body + length])
        self.assertEqual(abc.encode(), data[at:body + length])
        inst, = [i for i in abc.instances if abc.name_of(i[0]) == CLASS]
        methods = {name(abc, n): d[1] for n, k, d, _ in inst[6] if k & 0x0f == 1}
        return abc, methods, {b.method: b for b in abc.bodies}

    def test_original(self):
        self.assertEqual(hashlib.sha256(self.old).hexdigest(), MAIN_SHA256)

    def test_movie(self):
        for new in (self.new,):
            with self.subTest():
                self.assertEqual(len(new), len(self.old))
                self.assertEqual(rewrite_main_menu(self.old), new)  # the same bytes on every run
                abc, methods, bodies = self.parsed(new)
                for method, params in (('rncExitEntry', 1), ('rncExitPressed', 0), ('rncExitAnswer', 1)):
                    b = bodies[methods[method]]
                    self.assertEqual(len(abc.methods[methods[method]][1]), params, method)
                    self.assertLessEqual(test_options_page.max_depth(abc, b.decode()), b.max_stack, method)
                    used = [i.args[0] for i in b.decode() if i.op in (OPS['getlocal'], OPS['setlocal'])]
                    self.assertLess(max(used, default=params), b.locals, method)
                # ButtonA asks rncExitPressed first and returns when it took the press.
                first = bodies[methods['ButtonA']].decode()
                self.assertEqual([i.op for i in first[:6]], [OPS['getlocal0'], OPS['pushscope'], OPS['getlocal0'],
                                                             OPS['callproperty'], OPS['iffalse'], OPS['returnvoid']])
                self.assertEqual(name(abc, first[3].args[0]), 'rncExitPressed')
                self.assertIs(first[4].targets[0], first[6])  # not taken: the game's own ButtonA
                # The entry goes into the list right before SetMainMenuListData takes it.
                calls = [name(abc, i.args[0]) for i in bodies[methods['ShowGameTypeSelection']].decode()
                         if i.op == OPS['callpropvoid'] and abc.multinames[i.args[0] - 1][0] == 0x07]
                self.assertIn('rncExitEntry', calls)
                self.assertEqual(calls[calls.index('rncExitEntry') + 1], 'SetMainMenuListData')
                # Its enum and the runner's calls.
                entry = bodies[methods['rncExitEntry']].decode()
                self.assertIn(EXIT_ENUM, [i.args[0] for i in entry if i.op == OPS['pushshort']])
                strings = {s.decode('utf-8', 'replace') for s in abc.strings}
                self.assertTrue({'rncExitText', 'rncExitGame'} <= strings)
                # MainMenu keeps no debug opcodes; every body still decodes.
                for index in methods.values():
                    if index in bodies:
                        self.assertFalse([i for i in bodies[index].decode() if i.op in (0xef, 0xf0, 0xf1)])
                for b in abc.bodies:
                    b.decode()

    def test_hints(self):
        """Every tag but the ABC is the prompt rewrite's (every set's glyphs and their classes' links)."""
        def others(data):
            return [data[tag:body + length] for code, tag, body, length in tags(data, movie_start(data)) if code != 82]
        self.assertEqual(others(self.new), others(rewrite_prompts(self.old, MAIN)[0]))
        self.assertNotEqual(others(self.new), others(self.old))

    def test_four_item_slots(self):
        """The list's first frame, "four_items", places four list items (the game uses three at most)."""
        data = self.old
        symbols = {}
        for code, _, body, length in tags(data, movie_start(data)):
            if code == 76:
                count, = struct.unpack_from('<H', data, body)
                p = body + 2
                for _ in range(count):
                    cid, = struct.unpack_from('<H', data, p)
                    end = data.index(b'\0', p + 2)
                    symbols[data[p + 2:end].decode()] = cid
                    p = end + 1
        lists = [(body, length) for code, _, body, length in tags(data, movie_start(data))
                 if code == 39 and struct.unpack_from('<H', data, body)[0] == symbols['MainMenuList']]
        (body, length), = lists
        label, placed = None, []
        for code, _, b, n in tags(data, body + 4, body + length):
            if code == 1:
                break
            if code == 43:
                label = data[b:data.index(b'\0', b)].decode()
            if code in (26, 70) and data[b] & 0x02:  # PlaceObject2/3 with a character (no class name)
                placed.append(struct.unpack_from('<H', data, b + (3 if code == 26 else 4))[0])
        self.assertEqual(label, 'four_items')
        self.assertEqual(placed, [symbols['MainMenuListItem']] * 4)

    @unittest.skipUnless(update_folder(), 'needs the 1.09 update (RNC_UPDATE_DIR or <game>-patch next to the dump)')
    def test_109_ships_the_same_movie(self):
        base, update = assets(), assets(update_folder())
        self.assertEqual(update.locate(MAIN), base.locate(MAIN))
        self.assertEqual(update.read(MAIN), self.old)


if __name__ == '__main__':
    unittest.main()
