"""Button prompt glyphs in the hint movies (scripts/rnc_prompt_movies.py): the shape codec, the letters,
the rewrite of a made-up movie (same size, every glyph a sprite of one frame per set whose shapes and
texts parse, the classes linked and their code's stacks and locals within bounds, a movie that is not
the one the rewrite was made for left alone), and with the dump (RNC_GAME_DIR; RNC_UPDATE_DIR or
<game>-patch for 1.09) every hint movie the same way."""
from paths import ROOT  # noqa: F401 (puts scripts/ on sys.path)
import os
import struct
import unittest
from pathlib import Path
import test_options_page
from rnc_options_page import OPS
from rnc_prompt_movies import (CALL, DO_ABC, EDIT_TEXT, LETTERS, MOVIES, ORDER, SETS, SYMBOLS, BitReader, BitWriter,
                               Shape, area, colours, label_table, movie_start, read_rect, relabel_text,
                               rewrite_glyphs, rewrite_prompts, sprite_frames, symbol_classes, tags, text_pieces,
                               write_rect)
from rnc_ui_movies import Abc, abc_tags, u30

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None


def tag(code, body):
    return struct.pack('<HI', code << 6 | 63, len(body)) + body


def rect(*values):
    w = BitWriter()
    write_rect(w, values)
    return w.bytes()


def disc_shape(cid, colour=(156, 162, 208)):
    """A DefineShape4 like the game's Cross glyph: a dark square 'disc' (layer 1), then the symbol as
    a stroke of `colour` across it (layer 2)."""
    w = BitWriter()
    w.raw(struct.pack('<H', cid) + rect(-340, 340, -340, 350) + rect(-340, 340, -340, 350) + b'\0')
    w.raw(bytes([1, 0, 34, 30, 31, 255]) + b'\0')  # one fill (the disc), no lines
    w.u(1, 4)
    w.u(0, 4)
    w.u(0, 1)
    w.u(0b00101, 5)  # move, fill1
    w.u(10, 5)
    w.s(-300, 10)
    w.s(-300, 10)
    w.u(1, 1)
    for dx, dy in ((600, 0), (0, 600), (-600, 0), (0, -600)):
        w.u(3, 2)
        w.u(9, 4)  # 11 bits
        w.u(0, 1)
        w.u(dx == 0, 1)
        w.s(dy if dx == 0 else dx, 11)
    # new styles: no fills, one 2 px line of the symbol's colour
    w.u(0, 1)
    w.u(0x1f, 5)
    w.u(1, 5)
    w.u(0, 2)
    w.u(0, 2)  # fill0 and fill1 (1 bit each; no line styles yet: 0 bits), as Flash writes them
    w.raw(b'\0' + bytes([1]) + struct.pack('<H', 40) + bytes([0, 0]) + bytes(colour) + b'\xff')
    w.u(0, 4)
    w.u(1, 4)
    w.u(0, 1)
    w.u(0b01001, 5)  # move, line
    w.u(9, 5)
    w.s(-200, 9)
    w.s(-200, 9)
    w.u(1, 1)
    w.u(3, 2)
    w.u(8, 4)
    w.u(1, 1)
    w.s(400, 10)
    w.s(400, 10)
    w.u(0, 6)
    return tag(83, w.bytes())


def edit_text(cid, text):
    body = struct.pack('<H', cid) + rect(-40, 1067, -40, 431) + bytes([0x8c, 0xb3]) + b'$Font2\0'
    body += struct.pack('<H', 320) + b'\xff' * 4 + bytes(9) + b'\0' + text + b'\0'
    return struct.pack('<H', EDIT_TEXT << 6 | len(body)) + body if len(body) < 63 else tag(EDIT_TEXT, body)


def abc_block(debug):
    """A DoABC tag: the string 'L2' and one method whose code has `debug` debugline opcodes."""
    out = bytearray(struct.pack('<HH', 16, 46)) + u30(0) + u30(0) + u30(0)
    out += u30(2) + u30(2) + b'L2'
    out += u30(0) * 3  # namespaces, ns sets, multinames
    out += u30(1) + u30(0) + u30(0) + u30(0) + b'\0'  # one method: no params, no name, no flags
    out += u30(0) + u30(0) + u30(0)  # metadata, classes, scripts
    code = bytes([0xf0, 1]) * debug + bytes([0x47])
    out += u30(1) + u30(0) + u30(1) + u30(1) + u30(0) + u30(1) + u30(len(code)) + code + u30(0) + u30(0)
    return tag(DO_ABC, b'\1\0\0\0' + b'\0' + bytes(out))


def sprite(cid, placed):
    """A one-frame DefineSprite placing (character, name or None) at depths 1, 2..."""
    body = bytearray(struct.pack('<HH', cid, 1))
    for depth, (character, name) in enumerate(placed, 1):
        place = bytes([0x22 if name else 0x02]) + struct.pack('<HH', depth, character)
        place += name.encode() + b'\0' if name else b''
        body += struct.pack('<H', 26 << 6 | len(place)) + place
    body += b'\x40\0\0\0'  # ShowFrame, End
    return tag(39, bytes(body))


def movie(debug=2000):
    """A Cross glyph (1) and a stick press label L3 (2) in a glyph sprite (3), and a key cap (5) whose
    R1 text field (4) the code names "txt"."""
    body = (disc_shape(1) + edit_text(2, b'<p><font>L3</font></p>') + sprite(3, [(1, None), (2, None)]) +
            edit_text(4, b'<p><font>R1</font></p>') + sprite(5, [(4, 'txt')]) + abc_block(debug) +
            tag(76, struct.pack('<H', 0)) + b'\x40\0' + b'\0\0')
    data = b'GFX\x0c' + b'\0' * 4 + rect(0, 38400, 0, 21600) + struct.pack('<HH', 30 << 8, 1) + body
    return data[:4] + struct.pack('<I', len(data)) + data[8:]


# The opcodes the movie's added code uses, beyond the Options page's (pops, pushes).
test_options_page.STACK.update({0x49: (1, 0), 0x65: (0, 1), 0x58: (1, 1), 0x1d: (0, 0), 0x68: (2, 0), 0xc0: (1, 1),
                                0x74: (1, 1), 0xa4: (2, 1), 0xa0: (2, 1), 0x0c: (2, 0), 0x0e: (2, 0), 0xb3: (2, 1),
                                0xc3: (0, 0), 0x82: (1, 1), OPS['ifeq']: (2, 0)})
LOCALS = {0xd1: 1, 0xd2: 2, 0xd3: 3, 0xd5: 1, 0xd6: 2, 0xd7: 3}


def check_live(case, old, new, done, package):
    """The checks every rewritten movie passes: same size; each glyph a sprite with its id and one
    frame per set showing that set's shape or text (the PlayStation one the game's own bytes); the
    classes linked; the ABC re-encodes, every body decodes, the added code's stacks and locals fit."""
    case.assertEqual(len(new), len(old))
    defined = {struct.unpack_from('<H', new, b)[0]: (code, b, n) for code, _, b, n in tags(new, movie_start(new))
               if code in (22, 32, 83, 37, 39)}
    original = {struct.unpack_from('<H', old, b)[0]: (code, b, n) for code, _, b, n in tags(old, movie_start(old))
                if code in (22, 32, 83, 37)}
    links = symbol_classes(new)
    faces = {cid for cid, _ in done['face']}
    case.assertTrue(done['glyphs'])
    for cid, variants in done['glyphs'].items():
        code, b, n = defined[cid]
        case.assertEqual(code, 39, cid)
        frames = sprite_frames(new, b, n)
        case.assertEqual([shown for _, shown in frames], [{1: v} for v in variants], cid)
        kind, ob, on = original[cid]
        for set_, v in zip(ORDER, variants):
            vcode, vb, vn = defined[v]
            case.assertEqual(vcode, kind, (cid, set_))
            if set_ == 'ps4':
                case.assertEqual(new[vb + 2:vb + vn], old[ob + 2:ob + on], cid)  # the game's own glyph
            if kind != EDIT_TEXT:
                shape = Shape(vcode, new, vb, vn)
                case.assertEqual(shape.bounds, Shape(kind, old, ob, on).bounds, (cid, set_))
                if cid in faces:  # the PlayStation symbol in the game's glyph only
                    case.assertEqual(bool(colours(shape) & set(SYMBOLS)), set_ == 'ps4', (cid, set_))
        case.assertEqual(links[cid], f'{package}.G{cid}')
    for owner in done['texts']:
        case.assertEqual(links[owner], f'{package}.T{owner}')
    (abc_body, abc_length, at), = abc_tags(new)
    raw = new[at:abc_body + abc_length]
    abc = Abc(raw)
    case.assertEqual(abc.encode(), raw)
    (old_body, old_length, old_at), = abc_tags(old)
    first = len(Abc(old[old_at:old_body + old_length]).methods)
    classes = {abc.name_of(inst[0]) for inst in abc.instances}
    case.assertTrue({f'{package}::Glyph'} | {f'{package}::G{c}' for c in done['glyphs']} <= classes)
    case.assertIn(CALL.encode(), abc.strings)
    for b in abc.bodies:
        insns = b.decode()
        if b.method >= first:  # the added code (the main menu's exit entry's too)
            case.assertLessEqual(test_options_page.max_depth(abc, insns), b.max_stack, b.method)
            used = [i.args[0] for i in insns if i.op in (OPS['getlocal'], OPS['setlocal'], 0xc3)]
            used += [LOCALS[i.op] for i in insns if i.op in LOCALS]
            case.assertLess(max(used, default=0), b.locals, b.method)
    # rncTick (and its gotoAndStop) runs only as the ENTER_FRAME listener: never called directly, so
    # never from the constructor or ADDED_TO_STAGE, which run inside Scaleform's play list advance
    # (a goto there re-walks that list: the RIP 0 crash of 2026-11-30).
    calls = [(b.method, abc.name_of(i.args[0])) for b in abc.bodies if b.method >= first
             for i in b.decode() if i.op in (OPS['callproperty'], OPS['callpropvoid'])]
    case.assertFalse([c for c in calls if c[1].endswith('rncTick')])
    case.assertEqual(len({m for m, n in calls if n.endswith(('gotoAndStop', 'gotoAndPlay'))}), 1)
    return abc


class Codec(unittest.TestCase):
    def test_bits_round_trip(self):
        w = BitWriter()
        for v, n in ((5, 3), (-3, 4), (1023, 11), (-1024, 11), (0, 1)):
            (w.s if v < 0 or n == 11 else w.u)(v, n)
        r = BitReader(w.bytes(), 0)
        self.assertEqual([r.u(3), r.s(4), r.s(11), r.s(11), r.u(1)], [5, -3, 1023, -1024, 0])
        with self.assertRaises(ValueError):
            BitWriter().s(512, 10)
        self.assertEqual(read_rect(rect(-680, 680, -680, 700), 0)[0], [-680, 680, -680, 700])

    def test_shape_round_trip(self):
        data = disc_shape(7)
        (code, _, body, length), = tags(data, 0)
        shape = Shape(code, data, body, length)
        self.assertEqual(shape.id, 7)
        self.assertEqual(len(shape.layers), 2)
        self.assertEqual(colours(shape), {(34, 30, 31), (156, 162, 208)})
        again = shape.encode()
        self.assertEqual(again, data[body:body + length])  # the same bytes Flash's layout gives

    def test_letters(self):
        for name, (advance, pieces) in LETTERS.items():
            self.assertGreater(advance, 0, name)
        pieces, width = text_pieces('SHIFT')
        self.assertGreater(width, 0)
        for piece in pieces:
            self.assertGreater(area(piece[0]), 0)  # outlines clockwise on screen (fill on the right)
            for hole in piece[1:]:
                self.assertLess(area(hole), 0)
        self.assertEqual(len(text_pieces('B')[0][0]), 3)  # B: outline and two counters
        self.assertEqual(len(text_pieces('Q')[0]), 2)  # Q: the ring, then its tail over it

    def test_text_labels(self):
        html = edit_text(5, b'<p><font>R3</font></p>')
        (_, _, body, length), = tags(html, 0)
        self.assertIn(b'>RS<', relabel_text(html, body, length, 'xbox'))
        self.assertIn(b'>V<', relabel_text(html, body, length, 'keyboard'))
        plain = edit_text(6, b'R2\r')
        (_, _, body, length), = tags(plain, 0)
        self.assertTrue(relabel_text(plain, body, length, 'xbox').endswith(b'\0RT\r\0'))
        other = edit_text(7, b'<p>Select</p>')
        (_, _, body, length), = tags(other, 0)
        self.assertIsNone(relabel_text(other, body, length, 'xbox'))


class MadeUpMovie(unittest.TestCase):
    def test_rewrite_keeps_the_size_and_parses(self):
        old = movie()
        new, done = rewrite_prompts(old)
        self.assertEqual(done['face'], [(1, 'A')])
        self.assertEqual(sorted(done['glyphs']), [1, 2])  # the Cross shape and the unnamed L3 text
        self.assertEqual(done['texts'], [5])                # the key cap of the named R1 text
        abc = check_live(self, old, new, done, 'rnc.movie')
        defined = {struct.unpack_from('<H', new, b)[0]: new[b:b + n] for code, _, b, n in tags(new, movie_start(new))
                   if code == EDIT_TEXT}
        self.assertEqual([b'>' + SETS[s]['shoulder']['L3'].encode() + b'<' in defined[v] if s != 'ps4' else
                          b'>L3<' in defined[v] for s, v in zip(ORDER, done['glyphs'][2])], [True] * 3)
        self.assertIn(b'>R1<', defined[4])  # the named field keeps its text: its key cap's class names it
        t5, = [inst for inst in abc.instances if abc.name_of(inst[0]) == 'rnc.movie::T5']
        self.assertEqual([abc.name_of(t[0]) for t in t5[6]], ['::txt'])  # its child, declared as Flex does
        self.assertEqual(label_table()[:3], ['L1', 'LB', 'SHIFT'])
        self.assertEqual(rewrite_prompts(old)[0], new)  # the same bytes on every run

    def test_no_room_and_no_glyphs(self):
        with self.assertRaises(ValueError):
            rewrite_prompts(movie(debug=0))  # no debug opcodes to drop: no room
        empty = movie()
        empty = empty.replace(bytes((156, 162, 208)), bytes((1, 2, 3)))
        empty = empty.replace(b'>L3<', b'>xx<').replace(b'>R1<', b'>xx<')
        with self.assertRaises(ValueError):
            rewrite_prompts(empty)

    def test_other_movies_are_left_alone(self):
        with self.assertRaises(ValueError):
            rewrite_prompts(movie(), 'ui\\export\\lobby\\main.gfx')  # not that movie's SHA-256


def update_folder():
    if not GAME:
        return None
    from rnc_game import find_update
    try:
        return find_update(GAME)
    except ValueError:
        return None


@unittest.skipUnless(GAME, 'RNC_GAME_DIR is not set')
class GameMovies(unittest.TestCase):
    """Every hint movie of the dump, in every set."""

    def assets(self, update=None):
        from rnc_game import Assets, GameFiles
        return Assets(GameFiles(GAME, update))

    def test_every_hint_movie(self):
        assets = self.assets()
        expected = {'button_a': 'A', 'button_b': 'B', 'button_x': 'X', 'button_y': 'Y'}
        for path in MOVIES:
            old = assets.read(path)
            # The labelled hint frames show the glyphs found by colour.
            faces = {}
            for code, _, body, length in tags(old, movie_start(old)):
                if code == 39:
                    for label, shown in sprite_frames(old, body, length):
                        if label in expected:
                            faces[label] = shown
            new, done = rewrite_prompts(old, path)
            self.assertEqual(len(done['face']), 4, path)
            shoulders = 0 if path.endswith(('pois.gfx', 'racescreens.gfx')) else 4
            self.assertEqual(len(done['shoulder']), shoulders, path)
            package = 'rnc.' + path[len('ui\\export\\'):-4].replace('\\', '_')
            check_live(self, old, new, done, package)
            self.assertEqual(done['texts'], [18, 23, 26, 31] if path.endswith('pois.gfx') else [], path)
            self.assertEqual(done['strings'], {'pois.gfx': 8, 'progressbar.gfx': 2}.get(path.rsplit('\\', 1)[1], 0))
            # Only glyphs, their sprites, text settings, the classes' links and the ABC are new.
            kinds = lambda data: {code for code, *_ in tags(data, movie_start(data))}
            self.assertEqual(kinds(new), kinds(old), path)
            # Each labelled face frame's glyph sprite holds the shape found for that button.
            _, done = rewrite_glyphs(old, 'xbox')
            letters = dict(done['face'])
            sprites = {struct.unpack_from('<H', old, body)[0]: (body, length)
                       for code, _, body, length in tags(old, movie_start(old)) if code == 39}
            for label, shown in faces.items():
                inner = set()
                for cid in shown.values():
                    if cid in sprites:
                        for _, s in sprite_frames(old, *sprites[cid]):
                            inner.update(s.values())
                self.assertIn(expected[label], {letters[c] for c in inner if c in letters}, (path, label))

    def test_a_changed_movie_is_left_alone(self):
        path = 'ui\\export\\pauseshell.gfx'
        old = bytearray(self.assets().read(path))
        old[-10] ^= 1
        with self.assertRaises(ValueError):
            rewrite_prompts(bytes(old), path)

    @unittest.skipUnless(update_folder(), 'needs the 1.09 update (RNC_UPDATE_DIR or <game>-patch next to the dump)')
    def test_109_ships_the_same_movies(self):
        base, update = self.assets(), self.assets(update_folder())
        for path in MOVIES:
            self.assertEqual(update.locate(path), base.locate(path), path)
            self.assertEqual(update.read(path), base.read(path), path)


if __name__ == '__main__':
    unittest.main()
