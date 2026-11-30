from paths import ROOT  # noqa: F401 (puts scripts/ on sys.path)
import hashlib
import os
import unittest
from pathlib import Path

import rnc_ui_movies
from rnc_options_page import (CATEGORIES_Y, CATEGORY_PITCH, GRAPHICS_KEY, OPS, OPTIONS, OPTIONS_SHA256,
                              RUNNER_CATEGORIES, place_categories, rewrite_options)
from rnc_ui_movies import Abc, abc_tags, movies

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None
CALLS = (OPS['callproperty'], OPS['callpropvoid'], OPS['constructprop'])
# Stack effect (pops, pushes) of the opcodes the added methods use, a runtime-named multiname (a[i])
# popping its name as well; calls and newobject by their argument counts.
STACK = {OPS[name]: effect for name, effect in {
    'getlocal0': (0, 1), 'getlocal1': (0, 1), 'getlocal2': (0, 1), 'getlocal3': (0, 1), 'getlocal': (0, 1),
    'setlocal1': (1, 0), 'setlocal2': (1, 0), 'setlocal3': (1, 0), 'setlocal': (1, 0), 'pushscope': (1, 0),
    'returnvoid': (0, 0), 'getproperty': (1, 1), 'setproperty': (2, 0), 'getlex': (0, 1), 'findpropstrict': (0, 1),
    'pushstring': (0, 1), 'pushbyte': (0, 1), 'pushshort': (0, 1), 'subtract': (2, 1), 'pushfalse': (0, 1),
    'coerce_a': (1, 1), 'coerce_s': (1, 1),
    'convert_i': (1, 1), 'convert_d': (1, 1), 'inclocal_i': (0, 0), 'label': (0, 0), 'jump': (0, 0),
    'iffalse': (1, 0), 'iftrue': (1, 0), 'iflt': (2, 0), 'ifne': (2, 0), 'ifeq': (2, 0), 'ifstricteq': (2, 0),
    'ifnge': (2, 0),
    'pushnull': (0, 1), 'pushtrue': (0, 1), 'returnvalue': (1, 0)}.items()}


def max_depth(abc, insns):
    """The deepest operand stack over every path, checking each path agrees where they meet, and
    that every backward branch lands on a label (as the AVM2 verifier wants)."""
    index = {insn: i for i, insn in enumerate(insns)}
    depth, todo, deepest = {insns[0]: 0}, [0], 0
    while todo:
        i = todo.pop()
        insn, d = insns[i], depth[insns[i]]
        if insn.op in CALLS:
            pops, pushes = 1 + insn.args[1], 0 if insn.op == OPS['callpropvoid'] else 1
        elif insn.op == OPS['newobject']:
            pops, pushes = 2 * insn.args[0], 1
        elif insn.op == OPS['newarray']:
            pops, pushes = insn.args[0], 1
        else:
            pops, pushes = STACK[insn.op]
        if insn.op in (OPS['getproperty'], OPS['setproperty']) and abc.multinames[insn.args[0] - 1][0] == 0x1b:
            pops += 1
        assert d >= pops, f'stack underflow at {i}'
        d = d - pops + pushes
        deepest = max(deepest, d)
        nexts = [] if insn.op in (OPS['returnvoid'], OPS['returnvalue'], OPS['jump']) else [i + 1]
        for t in insn.targets or ():
            if index[t] <= i:
                assert t.op == OPS['label'], f'a backward branch at {i} to a non-label'
            nexts.append(index[t])
        for n in nexts:
            if n < len(insns):
                if insns[n] in depth:
                    assert depth[insns[n]] == d, f'stack mismatch at {n}'
                else:
                    depth[insns[n]] = d
                    todo.append(n)
    return deepest


class Registration(unittest.TestCase):
    def test_options_movie_is_rewritten_in_its_own_group(self):
        (group, rewrite), = [(g, r) for path, g, r, _ in rnc_ui_movies.REWRITES if path == OPTIONS]
        self.assertEqual(group, 'display_page')
        with self.assertRaises(ValueError):
            rewrite(b'GFX' + bytes(100))  # not the Options movie: the game keeps its own


@unittest.skipUnless(GAME, 'RNC_GAME_DIR is not set')
class OptionsMovie(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        assert GAME is not None
        found = {p: (a, o, s) for p, a, o, s in movies(GAME)}
        archive, offset, size = found[OPTIONS]
        with open(GAME / 'asset_archive' / archive, 'rb') as f:
            f.seek(offset)
            cls.old = f.read(size)

    def test_original_round_trips(self):
        self.assertEqual(hashlib.sha256(self.old).hexdigest(), OPTIONS_SHA256)
        (body, length, at), = abc_tags(self.old)
        self.assertEqual(Abc(self.old[at:body + length]).encode(), self.old[at:body + length])

    def test_category_list_placement(self):
        # The placement's translation, read back: raised by half a pitch per runner category.
        placed = place_categories(self.old)
        m = placed.find(b'categories_list\0')
        start = placed.rfind(b'\x26\x05\x00', 0, m) + 5  # PlaceObject2 flags, depth 5, the character, the matrix
        bits = int.from_bytes(placed[start:start + 8], 'big')
        n = (bits >> 57) & 31
        ty = (bits >> (64 - 7 - 2 * n)) & ((1 << n) - 1)
        self.assertEqual(ty, (CATEGORIES_Y - RUNNER_CATEGORIES * CATEGORY_PITCH // 2) * 20)
        with self.assertRaises(ValueError):
            place_categories(placed)  # already moved: refused

    def test_rewrite(self):
        new = rewrite_options(self.old)
        self.assertEqual(len(new), len(self.old))
        self.assertEqual(rewrite_options(self.old), new)  # the same bytes on every run
        (body, length, at), = abc_tags(new)
        # Before the code, only the category list's placement moves (raised to stay centred).
        placed = place_categories(self.old)
        self.assertEqual(new[:at], placed[:at])
        changed = [i for i, (a, b) in enumerate(zip(placed, self.old)) if a != b]
        name = self.old.find(b'categories_list\0')
        self.assertTrue(changed and all(name - 8 <= i < name for i in changed))  # the matrix before the name
        self.assertEqual(new[body + length:], self.old[body + length:])
        abc = Abc(new[at:body + length])
        self.assertEqual(abc.encode(), new[at:body + length])
        inst, = [i for i in abc.instances if abc.name_of(i[0]) == 'pause.menus::Options']
        methods = {abc.strings[abc.multinames[n - 1][2] - 1].decode(): d[1] for n, k, d, _ in inst[6] if k & 0x0f == 1}
        bodies = {b.method: b for b in abc.bodies}
        for name, params in (('rncSync', 2), ('rncAdd', 3), ('rncRefresh', 0), ('rncOrder', 1), ('rncOurs', 0),
                             ('rncDescribe', 0), ('rncLeave', 0), ('rncAlertDone', 0)):
            b = bodies[methods[name]]
            self.assertEqual(len(abc.methods[methods[name]][1]), params, name)
            self.assertLessEqual(max_depth(abc, b.decode()), b.max_stack, name)
            self.assertGreaterEqual(b.locals, params + 1, name)
            used = [i.args[0] for i in b.decode() if i.op in (OPS['getlocal'], OPS['setlocal'], OPS['inclocal_i'])]
            self.assertLess(max(used, default=0), b.locals, name)
        self.assertTrue(abc.methods[methods['rncAlertDone']][3] & 0x04)  # takes any arguments
        # Where the game's methods call them.
        own = lambda name: [abc.strings[abc.multinames[i.args[0] - 1][2] - 1].decode()
                            for i in bodies[methods[name]].decode() if i.op == OPS['callpropvoid']]
        self.assertEqual(own('SetOptionsInfo')[0], 'rncSync')
        self.assertIn('rncAdd', own('rncSync'))  # list rows: before RESET TO DEFAULTS on the CONTROL page
        self.assertIn('splice', own('rncAdd'))
        self.assertIn('rncRefresh', own('rncSync'))  # the rows again after a change (SetOptionsInfo resent)
        # No added method changes a frame or makes a display object (the Scaleform play list
        # hazard): the refresh only sets the rows' data before the game's SetData.
        for name in ('rncSync', 'rncAdd', 'rncRefresh', 'rncOrder', 'rncOurs', 'rncDescribe', 'rncLeave'):
            self.assertFalse({'gotoAndStop', 'gotoAndPlay', 'addChild', 'nextFrame'} & set(own(name)), name)
        self.assertEqual(own('UpdateOptionDescriptions')[0], 'rncDescribe')
        # DIFFICULTY's description goes above the rows (not under the list's top, where the runner's
        # GAME OPTIONS rows are): the game's method reads _opt_desc_normal_y for it, never categories_list.
        read = lambda name: [abc.strings[abc.multinames[i.args[0] - 1][2] - 1].decode()
                             for i in bodies[methods[name]].decode() if i.op == OPS['getproperty']
                             and abc.multinames[i.args[0] - 1][0] == 0x07]
        self.assertNotIn('categories_list', read('UpdateOptionDescriptions'))
        self.assertEqual(read('UpdateOptionDescriptions').count('_opt_desc_normal_y'), 2)
        self.assertEqual(own('ShowCategories')[0], 'rncLeave')
        # The categories' order goes through rncOrder just before SetOptionsInfo hands them over.
        called = lambda name: [abc.strings[abc.multinames[i.args[0] - 1][2] - 1].decode()
                               for i in bodies[methods[name]].decode() if i.op == OPS['callproperty']
                               and abc.multinames[i.args[0] - 1][0] == 0x07]
        self.assertIn('rncOrder', called('SetOptionsInfo'))
        self.assertIn('rncOurs', called('rncDescribe'))
        self.assertNotIn('rncOurs', called('rncLeave'))  # every page: LANGUAGE is on GAME OPTIONS
        strings = {s.decode('utf-8', 'replace') for s in abc.strings}
        self.assertIn(GRAPHICS_KEY, strings)
        for call in ('rncDisplayRows', 'rncDisplayRow', 'rncDisplayInfo', 'rncDisplayAlert'):
            self.assertIn(call, strings)
        # The Options code keeps no debug opcodes; the other classes' bodies still decode.
        for b in abc.bodies:
            b.decode()

    def interpreter(self, this, external):
        """run(method, args): the rewritten movie's Options method `method`, run by a small AVM2
        interpreter on `this` (a dict), with ExternalInterface answered by `external`; constructed
        rows are dicts of their properties."""
        new = rewrite_options(self.old)
        (body, length, at), = abc_tags(new)
        abc = Abc(new[at:body + length])
        inst, = [i for i in abc.instances if abc.name_of(i[0]) == 'pause.menus::Options']
        methods = {abc.strings[abc.multinames[n - 1][2] - 1].decode(): d[1] for n, k, d, _ in inst[6] if k & 0x0f == 1}
        bodies = {b.method: b for b in abc.bodies}
        ops = {v: k for k, v in OPS.items()}

        def name(index):
            m = abc.multinames[index - 1]
            at = {0x07: 2, 0x0d: 2, 0x09: 1, 0x0e: 1}.get(m[0])
            return abc.strings[m[at] - 1].decode() if at else None  # None: the runtime name (a[i])

        def call(receiver, method_name, args):
            if receiver is this:
                return run(method_name, args)
            if isinstance(receiver, list) and method_name == 'push':
                receiver.extend(args)
            elif isinstance(receiver, list) and method_name == 'splice':
                receiver[args[0]:args[0] + args[1]] = args[2:]
            else:
                return getattr(receiver, method_name)(*args)

        def run(method, args):
            insns = bodies[methods[method]].decode()
            index = {insn: i for i, insn in enumerate(insns)}
            local, stack, i = [this, *args] + [None] * 16, [], 0
            for _ in range(100000):
                insn = insns[i]
                op, i = ops.get(insn.op), i + 1
                jump = lambda: index[insn.targets[0]]
                if op in ('getlocal0', 'getlocal1', 'getlocal2', 'getlocal3'):
                    stack.append(local[int(op[-1])])
                elif op in ('setlocal1', 'setlocal2', 'setlocal3'):
                    local[int(op[-1])] = stack.pop()
                elif op == 'getlocal':
                    stack.append(local[insn.args[0]])
                elif op == 'setlocal':
                    local[insn.args[0]] = stack.pop()
                elif op == 'inclocal_i':
                    local[insn.args[0]] += 1
                elif op in ('pushscope', 'label'):
                    stack.pop() if op == 'pushscope' else None
                elif op == 'getlex':
                    stack.append(external)
                elif op == 'findpropstrict':
                    stack.append(('class', name(insn.args[0])))
                elif op == 'pushstring':
                    stack.append(abc.strings[insn.args[0] - 1].decode())
                elif op in ('pushbyte', 'pushshort'):
                    stack.append(insn.args[0])
                elif op in ('pushtrue', 'pushfalse'):
                    stack.append(op == 'pushtrue')
                elif op in ('coerce_a', 'coerce_s'):
                    pass
                elif op == 'convert_i':
                    stack.append(int(float(stack.pop())))
                elif op == 'convert_d':
                    stack.append(float(stack.pop()))
                elif op == 'subtract':
                    b, a = stack.pop(), stack.pop()
                    stack.append(a - b)
                elif op == 'newarray':
                    n = insn.args[0]
                    items = stack[len(stack) - n:]
                    del stack[len(stack) - n:]
                    stack.append(items)
                elif op == 'newobject':
                    n = 2 * insn.args[0]
                    pairs = stack[len(stack) - n:]
                    del stack[len(stack) - n:]
                    stack.append(dict(zip(pairs[::2], pairs[1::2])))
                elif op == 'constructprop':
                    props, cls = stack.pop(), stack.pop()
                    assert insn.args[1] == 1 and cls == ('class', name(insn.args[0]))
                    stack.append(dict(props))
                elif op == 'getproperty':
                    key = name(insn.args[0])
                    key = stack.pop() if key is None else key
                    obj = stack.pop()
                    stack.append(len(obj) if key == 'length' else obj[key] if isinstance(obj, list)
                                 else obj.get(key) if isinstance(obj, dict) else getattr(obj, key))
                elif op == 'setproperty':
                    value = stack.pop()
                    key = name(insn.args[0])
                    key = stack.pop() if key is None else key
                    stack.pop()[key] = value
                elif op in ('callproperty', 'callpropvoid'):
                    n = insn.args[1]
                    args_, receiver = stack[len(stack) - n:], stack[len(stack) - n - 1]
                    del stack[len(stack) - n - 1:]
                    result = call(receiver, name(insn.args[0]), args_)
                    if op == 'callproperty':
                        stack.append(result)
                elif op == 'jump':
                    i = jump()
                elif op in ('iffalse', 'iftrue'):
                    if bool(stack.pop()) == (op == 'iftrue'):
                        i = jump()
                elif op in ('iflt', 'ifne', 'ifeq', 'ifstricteq'):
                    b, a = stack.pop(), stack.pop()
                    if {'iflt': a < b, 'ifne': a != b, 'ifeq': a == b, 'ifstricteq': a is b}[op]:
                        i = jump()
                elif op == 'returnvoid':
                    return None
                else:
                    raise AssertionError(f'{method}: {op or hex(insn.op)} not modelled')
            raise AssertionError('no end')
        return run

    @staticmethod
    def external(rows, calls, alert=''):
        class External:
            @staticmethod
            def call(name, *args):
                calls.append(name)
                if name == 'rncDisplayAlert':
                    return alert
                return len(rows) if name == 'rncDisplayRows' else rows[args[0]]
        return External

    def test_build_runs(self):
        """rncSync on the first SetOptionsInfo (VIDEO empty): each row goes into its category, as the
        game's own row objects: a category the movie lacks is made with the row's title; on the
        CONTROL page before RESET TO DEFAULTS; on GAME OPTIONS after DIFFICULTY, which the game's
        SetOptionsInfo keeps setting by its index (DIFFICULTY_INDEX 0)."""
        rows = ['e\t200\tFRAME RATE\t1\t30 FPS|60 FPS\tvideo\tVIDEO',
                's\t8\tBRIGHTNESS\t0.5\t\tvideo\tVIDEO',
                'e\t211\tTEXTURE FILTERING\t0\tDEFAULT|2X\tgraphics\tGRAPHICS OPTIONS',
                'e\t221\tCAMERA SENSITIVITY\t3\t25%|50%|75%|100%\tcontrols\tCONTROLS',
                'e\t208\tLANGUAGE\t2\tAUTOMATIC|ENGLISH|FRANÇAIS\tgameplay\tGAME OPTIONS']
        calls = []
        difficulty = {'label': 'DIFFICULTY', 'enum': 18, 'values': ['casual', 'normal', 'difficult'], 'selectedIndex': 1}
        reset = {'label': 'RESET TO DEFAULTS', 'enum': 102}
        video, game, controls = [], [difficulty], [{'enum': 0}, reset]
        data = {'video': {'label': 'VIDEO OPTIONS', 'options': video}, 'gameplay': {'label': 'GAME OPTIONS', 'options': game},
                'controls': {'label': 'CONTROL OPTIONS', 'options': controls}}
        this = {'_optionsData': data, 'VIDEO_KEY': 'video'}
        run = self.interpreter(this, self.external(rows, calls))
        run('rncSync', [None, None])  # no option lists: no brightness to take
        enum = lambda label, enum, values, selected: {'label': label, 'enum': enum, 'values': values,
                                                      'selectedIndex': selected, 'looping': False}
        self.assertEqual(video, [enum('FRAME RATE', 200, ['30 FPS', '60 FPS'], 1),
                                 {'label': 'BRIGHTNESS', 'enum': 8, 'value': 0.5}])
        self.assertEqual(data['graphics'], {'label': 'GRAPHICS OPTIONS',
                                            'options': [enum('TEXTURE FILTERING', 211, ['DEFAULT', '2X'], 0)]})
        self.assertEqual(controls, [{'enum': 0}, enum('CAMERA SENSITIVITY', 221, ['25%', '50%', '75%', '100%'], 3), reset])
        self.assertEqual(game, [difficulty, enum('LANGUAGE', 208, ['AUTOMATIC', 'ENGLISH', 'FRANÇAIS'], 2)])
        self.assertIs(game[0], difficulty)  # GAME OPTIONS' own row stays at DIFFICULTY_INDEX 0
        self.assertEqual(data['gameplay']['label'], 'GAME OPTIONS')  # the game's own category, kept
        self.assertEqual(calls, ['rncDisplayRows'] + ['rncDisplayRow'] * len(rows))
        # Built: the next SetOptionsInfo refreshes in place and adds nothing.
        run('rncSync', [None, None])
        self.assertEqual(len(game), 2)
        self.assertEqual(len(controls), 3)

    def test_leave_alerts_on_every_page(self):
        """rncLeave asks for the restart alert on leaving any page (LANGUAGE is on the game's GAME
        OPTIONS page) and shows the game's OK alert only when the runner gives one (getlex gives one
        stand-in for ExternalInterface, alertManager and AlertMenu)."""
        for page in ('gameplay', 'video', 'controls'):
            for alert in ('', 'GAME OPTIONS\tSome of the changes apply at the next start.'):
                shown, calls = [], []

                class Alerts:
                    @staticmethod
                    def ShowAlert(*args):
                        shown.append(args[:2])
                external = self.external([], calls, alert)
                external.ShowAlert = Alerts.ShowAlert
                external.SEVERITY_INFO, external.TYPE_OK = 'info', 'ok'
                this = {'_currentCategory': page, 'VIDEO_KEY': 'video', 'rncAlertDone': None}
                self.interpreter(this, external)('rncLeave', [])
                self.assertEqual(calls, ['rncDisplayAlert'], page)
                self.assertEqual(shown, [tuple(alert.split('\t'))] if alert else [], page)

    def test_refresh_runs(self):
        """rncSync on a page built before, run by a small AVM2 interpreter: every runner row takes its
        label, choices and selection from rncDisplayRow again (found by id, wherever its category put
        it); the slider, the game's own rows and a category the movie lacks are left alone."""
        rows = ['e\t204\tUPSCALER\t3\tNON|AUTO|FSR 3.1|DLSS\tvideo\tVIDEO',
                'e\t206\tANTI-ALIASING\t0\tDLSS\tvideo\tVIDEO',
                's\t8\tBRIGHTNESS\t0.5\t\tvideo\tVIDEO',
                'e\t230\tCAMERA\t1\tA|B\tcontrols\tCONTROL',
                'e\t208\tLANGUAGE\t2\tAUTO|EN|FR\tgameplay\tGAME OPTIONS',
                'e\t240\tNOWHERE\t0\tA\tmissing\tX']
        calls = []
        row = lambda enum, values, selected=0: {'label': '?', 'enum': enum, 'values': values, 'selectedIndex': selected}
        aa = row(206, ['TAA'])
        video = [row(204, ['NON', 'AUTO', 'FSR 3.1', 'DLSS'], 2), aa, {'label': 'B', 'enum': 8, 'value': 0.3}]
        controls = [row(3, ['X']), row(230, ['A', 'B']), row(22, ['RESET'])]
        game = [row(18, ['casual', 'normal', 'difficult'], 1), row(208, ['AUTO', 'EN', 'FR'])]
        data = {'video': {'options': video}, 'controls': {'options': controls}, 'gameplay': {'options': game}}
        this = {'_optionsData': data, 'VIDEO_KEY': 'video'}
        self.interpreter(this, self.external(rows, calls))('rncSync', [None, None])  # a refresh, no brightness
        self.assertEqual(video[0], row(204, ['NON', 'AUTO', 'FSR 3.1', 'DLSS'], 3) | {'label': 'UPSCALER'})
        self.assertIs(video[1], aa)  # the same object, so the list keeps its place
        self.assertEqual(aa, row(206, ['DLSS']) | {'label': 'ANTI-ALIASING'})
        self.assertEqual(video[2], {'label': 'B', 'enum': 8, 'value': 0.3})  # the slider: the game's value
        self.assertEqual(controls, [row(3, ['X']), row(230, ['A', 'B'], 1) | {'label': 'CAMERA'}, row(22, ['RESET'])])
        # GAME OPTIONS: the game's DIFFICULTY untouched, LANGUAGE refreshed in place.
        self.assertEqual(game, [row(18, ['casual', 'normal', 'difficult'], 1),
                                row(208, ['AUTO', 'EN', 'FR'], 2) | {'label': 'LANGUAGE'}])
        self.assertEqual(calls, ['rncDisplayRows'] + ['rncDisplayRow'] * len(rows))

    def test_other_versions_are_left_alone(self):
        old = bytearray(self.old)
        old[-10] ^= 1
        with self.assertRaises(ValueError):
            rewrite_options(bytes(old))


if __name__ == '__main__':
    unittest.main()
