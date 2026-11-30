from paths import ROOT  # noqa: F401 (puts scripts/ on sys.path)
import os
import struct
import unittest
from pathlib import Path
from rnc_ui_movies import (Abc, Body, Insn, MAP, OP, OPERANDS, TICK_EVENT, abc_tags, assemble, decode, fnv64, movies,
                           pad_strings, rewrite_map, u30)

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None


def minimal_abc(strings=(b'a', b'bb')):
    """An ABC block with `strings` and nothing else."""
    out = bytearray(struct.pack('<HH', 16, 46))
    out += u30(0) + u30(0) + u30(0)  # ints, uints, doubles
    out += u30(len(strings) + 1) + b''.join(u30(len(s)) + s for s in strings)
    out += u30(0) + u30(0) + u30(0)  # namespaces, ns sets, multinames
    out += u30(0) + u30(0) + u30(0) + u30(0) + u30(0)  # methods, metadata, classes, scripts, bodies
    return bytes(out)


# Stack effect (pops, pushes) of the opcodes the added methods use; mn operands: plus the call's args.
STACK = {OP['getlocal0']: (0, 1), OP['getlocal1']: (0, 1), OP['getlocal2']: (0, 1), OP['setlocal1']: (1, 0),
         OP['setlocal2']: (1, 0), OP['pushscope']: (1, 0), OP['returnvoid']: (0, 0), OP['getproperty']: (1, 1),
         OP['setproperty']: (2, 0), OP['pushstring']: (0, 1), OP['pushbyte']: (0, 1), OP['pushdouble']: (0, 1),
         OP['pushtrue']: (0, 1), OP['pushfalse']: (0, 1), OP['pushnan']: (0, 1), OP['multiply']: (2, 1),
         OP['subtract']: (2, 1), OP['add']: (2, 1), OP['divide']: (2, 1), OP['convert_d']: (1, 1),
         OP['findpropstrict']: (0, 1), OP['iffalse']: (1, 0), OP['iftrue']: (1, 0), OP['ifngt']: (2, 0),
         OP['jump']: (0, 0)}


def max_depth(insns):
    """The deepest operand stack over every path, checking each path agrees where they meet."""
    depth, todo, deepest = {insns[0]: 0}, [0], 0
    index = {insn: i for i, insn in enumerate(insns)}
    while todo:
        i = todo.pop()
        d = depth[insns[i]]
        insn = insns[i]
        if insn.op in (OP['callproperty'], OP['callpropvoid'], OP['constructprop']):
            pops, pushes = 1 + insn.args[1], 0 if insn.op == OP['callpropvoid'] else 1
        else:
            pops, pushes = STACK[insn.op]
        assert d >= pops, f'stack underflow at {i}'
        d = d - pops + pushes
        deepest = max(deepest, d)
        nexts = [] if insn.op in (OP['returnvoid'], OP['jump']) else [i + 1]
        nexts += [index[t] for t in insn.targets or ()]
        for n in nexts:
            if n < len(insns):
                if insns[n] in depth:
                    assert depth[insns[n]] == d, f'stack mismatch at {n}'
                else:
                    depth[insns[n]] = d
                    todo.append(n)
    return deepest


class Bytecode(unittest.TestCase):
    def test_u30(self):
        self.assertEqual(u30(0), b'\0')
        self.assertEqual(u30(127), b'\x7f')
        self.assertEqual(u30(128), b'\x80\x01')
        self.assertEqual(u30(-1), b'\xff\xff\xff\xff\x0f')  # a negative int: its 32 bits

    def test_abc_round_trip(self):
        data = minimal_abc()
        self.assertEqual(Abc(data).encode(), data)
        with self.assertRaises(ValueError):
            Abc(data + b'\0')

    def test_branches_survive_debug_stripping(self):
        # 0: debugline 1; 2: pushtrue; 3: iffalse -> 9; 7: debugline 2; 9: returnvoid. The handler
        # covers 0..9 and starts at the second debugline.
        code = bytes([0xf0, 1, 0x26, 0x12]) + (2).to_bytes(3, 'little', signed=True) + bytes([0xf0, 2, 0x47])
        insns, at = decode(code)
        self.assertIs(insns[2].targets[0], at[9])
        body = Body(0, 1, 1, 0, 1, code, [[0, 9, 7, 0, 0]], [])
        body.strip_debug()
        new, offsets = assemble(body.insns)
        self.assertEqual(new, bytes([0x26, 0x12, 0, 0, 0, 0x47]))  # iffalse falls to the returnvoid
        self.assertEqual([offsets[x] for x in body.exceptions[0][:3]], [0, 5, 5])

    def test_branch_past_the_end_keeps_its_distance(self):
        code = bytes([0x10]) + (10).to_bytes(3, 'little', signed=True) + bytes([0x47])
        insns, _ = decode(code)
        self.assertEqual(assemble(insns)[0], code)

    def test_padding_keeps_the_size(self):
        for room in (0, 1, 2, 3, 60, 127, 128, 129, 130, 200, 1000):
            abc = Abc(minimal_abc())
            before = len(abc.encode())
            pad_strings(abc, room)
            self.assertEqual(len(abc.encode()), before + room, room)

    def test_operands_cover_the_lookupswitch_free_set(self):
        for op in (OP['getproperty'], OP['callpropvoid'], OP['pushbyte'], OP['ifngt']):
            self.assertIn(op, OPERANDS)
        self.assertEqual(Insn(OP['callpropvoid'], 300, 2).encode(0, {}), bytes([0x4f, 0xac, 0x02, 2]))

    def test_fnv64(self):
        self.assertEqual(fnv64(b''), 0xcbf29ce484222325)
        self.assertEqual(fnv64(b'a'), 0xaf63dc4c8601ec8c)


@unittest.skipUnless(GAME, 'RNC_GAME_DIR is not set')
class GameMovies(unittest.TestCase):
    def read(self, path):
        assert GAME is not None  # the class is skipped without it
        found = {p: (a, o, s) for p, a, o, s in movies(GAME)}
        archive, offset, size = found[path]
        with open(GAME / 'asset_archive' / archive, 'rb') as f:
            f.seek(offset)
            return f.read(size)

    def test_every_movie_round_trips(self):
        assert GAME is not None
        for path, *_ in movies(GAME):
            data = self.read(path)
            for body, length, at in abc_tags(data):
                raw = data[at:body + length]
                self.assertEqual(Abc(raw).encode(), raw, path)

    def test_map_rewrite(self):
        old = self.read(MAP)
        new = rewrite_map(old)
        self.assertEqual(len(new), len(old))
        (body, length, at), = abc_tags(new)
        self.assertEqual(new[:at], old[:at])
        self.assertEqual(new[body + length:], old[body + length:])
        abc = Abc(new[at:body + length])
        self.assertEqual(abc.encode(), new[at:body + length])
        inst, = [i for i in abc.instances if abc.name_of(i[0]) == 'pause.menus::MapMenu']
        methods = {abc.name_of(n).split('::')[-1]: d[1] for n, k, d, _ in inst[6] if k & 0x0f == 1}
        methods['<init>'] = inst[5]
        bodies = {b.method: b for b in abc.bodies}
        for name in ('rncStart', 'rncStop', 'rncTick'):
            b = bodies[methods[name]]
            self.assertLessEqual(max_depth(b.decode()), b.max_stack, name)
        tick = abc.string(TICK_EVENT, add=False)
        for name in ('InputReady', 'InputUnready', 'CleanUp', 'OnReleaseZoom', 'Trigger', 'StartSnapLerp',
                     'LerpMapPosition', 'StartCursorLerp', 'LerpCursor', 'KillLerps'):
            insns = bodies[methods[name]].decode()
            names = [abc.name_of(i.args[0]).split('::')[-1] for i in insns if i.op == OP['getproperty']]
            self.assertNotIn('ENTER_FRAME', names, name)
            self.assertIn(tick, [i.args[0] for i in insns if i.op == OP['pushstring']], name)
        for name in ('LerpMapPosition', 'LerpCursor'):
            names = [abc.name_of(i.args[0]).split('::')[-1] for i in bodies[methods[name]].decode()
                     if i.op == OP['getproperty']]
            self.assertNotIn('frameRate', names)
            self.assertIn('_rncRate', names)
        scaled = lambda name: sum(abc.name_of(i.args[0]) == '::_rncScale'
                                  for i in bodies[methods[name]].decode() if i.op == OP['getproperty'])
        self.assertEqual(scaled('CheckAnalogInput'), 4)  # both PanAcrossMap calls, x and y
        self.assertEqual(scaled('AutoZoomMap'), 1)
        self.assertEqual(scaled('DPad'), 0)  # D-pad steps are per press, not per tick
        self.assertEqual(rewrite_map(old), new)  # the same bytes on every run

    def test_other_versions_are_left_alone(self):
        old = bytearray(self.read(MAP))
        old[-10] ^= 1
        with self.assertRaises(ValueError):
            rewrite_map(bytes(old))


if __name__ == '__main__':
    unittest.main()
