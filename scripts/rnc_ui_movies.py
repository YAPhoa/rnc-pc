#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Rewrite Ratchet & Clank's Scaleform UI movies for the runner.

    python scripts/rnc_ui_movies.py GAME --out OUT

Every menu and HUD screen is an AS3 movie loaded into one root movie, UIManagerAS3.swf, which runs
at 30 movie frames a second: timelines and ENTER_FRAME code step 30 times a second whatever the
game's frame rate (the UI tick, 1.00 0x1886a40). At frame_rate=60 the runtime takes the UI
snapshot every game frame and lets the movie clock (the one AS3 intervals and getTimer use) follow
real time (src/runtime_frame_rate.c), but code that moves things in ENTER_FRAME handlers still moves
them 30 times a second.

The level map (ui\\export\\pause\\map.gfx, class pause.menus.MapMenu) pans, zooms and lerps in such
handlers: CheckAnalogInput moves the cursor by stick x _moveSpeed per call, AutoZoomMap zooms by
_zoomDelta per call, LerpMapPosition and LerpCursor add 1 / stage.frameRate to their elapsed time per
call. This rewrite moves those five handlers from ENTER_FRAME to an event "rncTick" that a new
method, rncTick, dispatches from a 1 ms setInterval (GFx runs an interval at most once per Advance,
so once per game frame), and scales each step by the time since the last tick:
_rncScale = ms x 30 / 1000 (1 at 30 Hz) multiplies the stick values given to PanAcrossMap and the
zoom step, and _rncRate = 1000 / ms replaces stage.frameRate in the lerps. ms is getTimer's
difference, smoothed (getTimer counts whole milliseconds) and limited to 100. At 30 Hz the scale is
1 and the map behaves as shipped; the distances per second are the same at any tick rate. Nothing
else changes: the root keeps 30 frames a second, so every timeline keeps its speed.

The rewritten ABC keeps the movie's size (the archive is read by offset): the debug opcodes of
MapMenu's methods are dropped to make room and an unused constant-pool string fills what is left.

OUT/ui_movies/index.txt lists the rewritten movies, one line each:
    group archive offset size fnv64-of-original file
The runtime serves a movie in place of the archive's bytes (runtime_file_overlay) when its group is
enabled and the archive still holds the original (src/runtime_ui_movies.c). Groups: "ui_rate"
(frame_rate other than 30), "display_page" (always: the Options menu's Display page), "prompts"
(always: the menu and HUD hint movies with every button prompt set, each glyph showing the set the
runner reports while it is on screen, scripts/rnc_prompt_movies.py; the main menu also has the
runner's exit entry, scripts/rnc_main_menu.py) and "layout" (always: the pause menu's Extras with its
labels centred on their frames, scripts/rnc_extras_menu.py). A movie that is not the expected version
is left out, with a message: the game then uses its own.

No third-party modules or Python dependencies. Nothing from the dump is kept in the repository.
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

from rnc_game import Assets, add_arguments, files_of, from_args

PREFIX = 'ui\\export\\'
MAP = 'ui\\export\\pause\\map.gfx'
# SHA-256 of the 1.00 map movie (327909 bytes) the rewrite below was written for.
MAP_SHA256 = '4a238303d243b60d1baff51fc08b7c03d0a1bb7c441a8a8053cedf0dbbd708a5'
TICK_EVENT = 'rncTick'


# --- SWF / GFX tags -----------------------------------------------------------------------------

def movie_start(data):
    """Offset of the first tag of an uncompressed SWF/GFX movie."""
    if data[:3] not in (b'FWS', b'GFX'):
        raise ValueError('not an uncompressed SWF/GFX movie')
    nbits = data[8] >> 3
    return 8 + (5 + 4 * nbits + 7) // 8 + 4


def tags(data, pos):
    """(code, tag start, body start, body length) up to and including End."""
    out = []
    while pos < len(data):
        start = pos
        head, = struct.unpack_from('<H', data, pos)
        pos += 2
        code, length = head >> 6, head & 63
        if length == 63:
            length, = struct.unpack_from('<I', data, pos)
            pos += 4
        out.append((code, start, pos, length))
        pos += length
        if code == 0:
            break
    return out


def fnv64(data):
    """FNV-1a 64 (src/runtime_ui_movies.c checks the archive's bytes with it)."""
    h = 0xcbf29ce484222325
    for b in data:
        h = ((h ^ b) * 0x100000001b3) & 0xffffffffffffffff
    return h


# --- ABC (AVM2 bytecode) -------------------------------------------------------------------------

class Reader:
    def __init__(self, data, pos=0):
        self.d, self.p = data, pos

    def u8(self):
        self.p += 1
        return self.d[self.p - 1]

    def u16(self):
        self.p += 2
        return struct.unpack_from('<H', self.d, self.p - 2)[0]

    def s24(self):
        v = self.d[self.p] | self.d[self.p + 1] << 8 | self.d[self.p + 2] << 16
        self.p += 3
        return v - (1 << 24) if v & 0x800000 else v

    def u30(self):
        v = shift = 0
        while True:
            b = self.d[self.p]
            self.p += 1
            v |= (b & 0x7f) << shift
            shift += 7
            if not b & 0x80 or shift >= 35:
                return v & 0xffffffff

    def raw(self, n):
        self.p += n
        return self.d[self.p - n:self.p]


def u30(v):
    v &= 0xffffffff
    out = bytearray()
    while True:
        b = v & 0x7f
        v >>= 7
        if v:
            out.append(b | 0x80)
        else:
            out.append(b)
            return bytes(out)


def s24(v):
    return (v & 0xffffff).to_bytes(3, 'little')


# Operand kinds per opcode: u30 (index or count), s24 (branch), u8; lookupswitch is special.
OPERANDS = {}
for code in (0x01, 0x02, 0x03, 0x07, 0x09, 0x1c, 0x1d, 0x1e, 0x1f, 0x20, 0x21, 0x23, 0x26, 0x27, 0x28, 0x29,
             0x2a, 0x2b, 0x30, 0x47, 0x48, 0x50, 0x51, 0x52, 0x57, 0x64, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75,
             0x76, 0x77, 0x78, 0x81, 0x82, 0x83, 0x84, 0x85, 0x87, 0x88, 0x89, 0x90, 0x91, 0x93, 0x95, 0x96,
             0x97, 0xc0, 0xc1, 0xc4, 0xc5, 0xc6, 0xc7, 0xf3, *range(0xa0, 0xb2), 0xb3, 0xb4,
             *range(0xd0, 0xd8)):
    OPERANDS[code] = ()
for code in range(0x0c, 0x1b):
    OPERANDS[code] = ('s24',)
for code in (0x04, 0x05, 0x06, 0x08, 0x25, 0x2c, 0x2d, 0x2e, 0x2f, 0x31, 0x40, 0x41, 0x42, 0x49, 0x53, 0x55,
             0x56, 0x58, 0x59, 0x5a, 0x5d, 0x5e, 0x5f, 0x60, 0x61, 0x62, 0x63, 0x66, 0x67, 0x68, 0x6a, 0x6c,
             0x6d, 0x6e, 0x6f, 0x80, 0x86, 0x92, 0x94, 0xb2, 0xc2, 0xc3, 0xf0, 0xf1, 0xf2):
    OPERANDS[code] = ('u30',)
for code in (0x32, 0x43, 0x44, 0x45, 0x46, 0x4a, 0x4c, 0x4e, 0x4f):
    OPERANDS[code] = ('u30', 'u30')
OPERANDS[0x24] = OPERANDS[0x65] = ('u8',)
OPERANDS[0xef] = ('u8', 'u30', 'u8', 'u30')
DEBUG_OPS = (0xef, 0xf0, 0xf1)  # debug, debugline, debugfile: no effect on execution
OP = dict(getlocal0=0xd0, getlocal1=0xd1, getlocal2=0xd2, setlocal1=0xd5, setlocal2=0xd6, pushscope=0x30,
          returnvoid=0x47, getproperty=0x66, setproperty=0x61, getlex=0x60, pushstring=0x2c, pushbyte=0x24,
          pushdouble=0x2f, pushtrue=0x26, pushfalse=0x27, pushnan=0x28, multiply=0xa2, subtract=0xa1,
          add=0xa0, divide=0xa3, convert_d=0x75, findpropstrict=0x5d, callproperty=0x46,
          callpropvoid=0x4f, constructprop=0x4a, iffalse=0x12, iftrue=0x11, ifngt=0x0e, ifnlt=0x0c,
          jump=0x10, dup=0x2a, pop=0x29, label=0x09)


class Insn:
    """One instruction; branch operands are Insn targets (None: the end of the code)."""
    __slots__ = ('op', 'args', 'targets')

    def __init__(self, op, *args, targets=None):
        self.op, self.args, self.targets = op, list(args), targets

    def encode(self, at, offsets):
        if self.op == 0x1b:
            assert self.targets is not None  # lookupswitch: default, then case_count + 1 cases
            n = len(self.targets) - 2
            body = bytes([0x1b]) + s24(offsets[self.targets[0]] - at) + u30(n)
            return body + b''.join(s24(offsets[t] - at) for t in self.targets[1:])
        out = bytearray([self.op])
        for kind, value in zip(OPERANDS[self.op], self.args):
            out += u30(value) if kind == 'u30' else bytes([value & 0xff])
        if self.targets:
            out += s24(offsets[self.targets[0]] - (at + 4))
        return bytes(out)

    def size(self):
        if self.op == 0x1b:
            assert self.targets is not None
            return 1 + 3 + len(u30(len(self.targets) - 2)) + 3 * (len(self.targets) - 1)
        return len(self.encode(0, dict.fromkeys(self.targets or (), 0)))


def decode(code):
    """Instructions, and the instruction (or None at the end) that each code offset starts."""
    r, raw = Reader(code), []
    while r.p < len(code):
        at, op = r.p, r.u8()
        if op == 0x1b:
            base = at
            default = r.s24()
            n = r.u30()
            raw.append((at, Insn(op), [base + default] + [base + r.s24() for _ in range(n + 1)]))
            continue
        if op not in OPERANDS:
            raise ValueError(f'unknown opcode 0x{op:02x}')
        args, target = [], None
        for kind in OPERANDS[op]:
            if kind == 's24':
                target = r.s24()
            else:
                args.append(r.u30() if kind == 'u30' else r.u8())
        raw.append((at, Insn(op, *args), [r.p + target] if target is not None else None))
    at_offset = {at: insn for at, insn, _ in raw}
    at_offset[len(code)] = None
    for _, insn, targets in raw:
        if targets is not None:
            # A branch past the end (dead code some compilers leave) keeps its distance from the end;
            # this does not rewrite code that branches into the middle of an instruction.
            if any(t < len(code) and t not in at_offset for t in targets):
                raise ValueError('a branch into the middle of an instruction')
            insn.targets = [at_offset[t] if t <= len(code) else ('end', t - len(code)) for t in targets]
    return [insn for _, insn, _ in raw], at_offset


def assemble(insns):
    """Code bytes and the offset of each instruction (None: the end)."""
    offsets, at = {}, 0
    for insn in insns:
        offsets[insn] = at
        at += insn.size()
    offsets[None] = at
    for insn in insns:
        for t in insn.targets or ():
            if isinstance(t, tuple):
                offsets[t] = at + t[1]
    return b''.join(insn.encode(offsets[insn], offsets) for insn in insns), offsets


class Body:
    def __init__(self, method, max_stack, locals_, init_scope, max_scope, code, exceptions, traits):
        self.method, self.max_stack, self.locals, self.init_scope, self.max_scope = \
            method, max_stack, locals_, init_scope, max_scope
        self.code, self.exceptions, self.traits = code, exceptions, traits
        self.insns = None  # decoded on demand; encoded back by Abc.encode

    def decode(self):
        if self.insns is None:
            self.insns, at = decode(self.code)
            self.exceptions = [[at[f], at[t], at[g], ty, nm] for f, t, g, ty, nm in self.exceptions]
        return self.insns

    def strip_debug(self):
        """Drops debug opcodes; branches and handlers to one go to the next kept instruction."""
        insns = self.decode()
        keep, nxt = [], {}
        pending = []
        for insn in insns:
            if insn.op in DEBUG_OPS:
                pending.append(insn)
                continue
            for p in pending:
                nxt[p] = insn
            pending = []
            keep.append(insn)
        for p in pending:
            nxt[p] = None
        fix = lambda t: nxt.get(t, t)
        for insn in keep:
            if insn.targets:
                insn.targets = [fix(t) for t in insn.targets]
        self.exceptions = [[fix(f), fix(t), fix(g), ty, nm] for f, t, g, ty, nm in self.exceptions]
        self.insns = keep


class Abc:
    """The whole ABC block, kept field by field so that encode() gives back the input unchanged."""

    def __init__(self, data):
        r = Reader(data)
        self.minor, self.major = r.u16(), r.u16()
        self.ints = [r.u30() for _ in range(max(r.u30() - 1, 0))]
        self.uints = [r.u30() for _ in range(max(r.u30() - 1, 0))]
        self.doubles = [r.raw(8) for _ in range(max(r.u30() - 1, 0))]
        self.strings = []
        for _ in range(max(r.u30() - 1, 0)):
            self.strings.append(r.raw(r.u30()))
        self.namespaces = [(r.u8(), r.u30()) for _ in range(max(r.u30() - 1, 0))]
        self.ns_sets = []
        for _ in range(max(r.u30() - 1, 0)):
            self.ns_sets.append([r.u30() for _ in range(r.u30())])
        self.multinames = []
        for _ in range(max(r.u30() - 1, 0)):
            kind = r.u8()
            if kind in (0x07, 0x0d, 0x09, 0x0e):
                self.multinames.append((kind, r.u30(), r.u30()))
            elif kind in (0x0f, 0x10, 0x1b, 0x1c):
                self.multinames.append((kind, r.u30()))
            elif kind in (0x11, 0x12):
                self.multinames.append((kind,))
            elif kind == 0x1d:
                q = r.u30()
                self.multinames.append((kind, q, [r.u30() for _ in range(r.u30())]))
            else:
                raise ValueError(f'unknown multiname kind 0x{kind:02x}')
        self.methods = []
        for _ in range(r.u30()):
            count = r.u30()
            ret = r.u30()
            params = [r.u30() for _ in range(count)]
            name, flags = r.u30(), r.u8()
            options = [(r.u30(), r.u8()) for _ in range(r.u30())] if flags & 0x08 else None
            names = [r.u30() for _ in range(count)] if flags & 0x80 else None
            self.methods.append([ret, params, name, flags, options, names])
        self.metadata = []
        for _ in range(r.u30()):
            name = r.u30()
            self.metadata.append((name, [(r.u30(), r.u30()) for _ in range(r.u30())]))
        count = r.u30()
        self.instances = []
        for _ in range(count):
            name, sup, flags = r.u30(), r.u30(), r.u8()
            protected = r.u30() if flags & 0x08 else None
            interfaces = [r.u30() for _ in range(r.u30())]
            self.instances.append([name, sup, flags, protected, interfaces, r.u30(), self.read_traits(r)])
        self.classes = [[r.u30(), self.read_traits(r)] for _ in range(count)]
        self.scripts = [[r.u30(), self.read_traits(r)] for _ in range(r.u30())]
        self.bodies = []
        for _ in range(r.u30()):
            method, max_stack, locals_, init_scope, max_scope = (r.u30() for _ in range(5))
            code = r.raw(r.u30())
            exceptions = [[r.u30() for _ in range(5)] for _ in range(r.u30())]
            self.bodies.append(Body(method, max_stack, locals_, init_scope, max_scope, code, exceptions,
                                    self.read_traits(r)))
        if r.p != len(data):
            raise ValueError('trailing bytes after the ABC')

    @staticmethod
    def read_traits(r):
        out = []
        for _ in range(r.u30()):
            name, kind = r.u30(), r.u8()
            k = kind & 0x0f
            if k in (0, 6):
                slot, type_name, vindex = r.u30(), r.u30(), r.u30()
                data = [slot, type_name, vindex, r.u8() if vindex else None]
            elif k in (1, 2, 3, 4, 5):
                data = [r.u30(), r.u30()]
            else:
                raise ValueError(f'unknown trait kind {k}')
            meta = [r.u30() for _ in range(r.u30())] if kind & 0x40 else None
            out.append([name, kind, data, meta])
        return out

    @staticmethod
    def write_traits(traits):
        out = bytearray(u30(len(traits)))
        for name, kind, data, meta in traits:
            out += u30(name) + bytes([kind])
            if kind & 0x0f in (0, 6):
                out += u30(data[0]) + u30(data[1]) + u30(data[2])
                if data[2]:
                    out.append(data[3])
            else:
                out += u30(data[0]) + u30(data[1])
            if kind & 0x40:
                out += u30(len(meta)) + b''.join(u30(m) for m in meta)
        return bytes(out)

    def encode(self):
        out = bytearray(struct.pack('<HH', self.minor, self.major))
        def pool(items, write):
            nonlocal out
            out += u30(len(items) + 1 if items else 0)
            for item in items:
                out += write(item)
        pool(self.ints, u30)
        pool(self.uints, u30)
        pool(self.doubles, bytes)
        pool(self.strings, lambda s: u30(len(s)) + s)
        pool(self.namespaces, lambda n: bytes([n[0]]) + u30(n[1]))
        pool(self.ns_sets, lambda s: u30(len(s)) + b''.join(u30(n) for n in s))
        def multiname(m):
            if m[0] == 0x1d:
                return bytes([m[0]]) + u30(m[1]) + u30(len(m[2])) + b''.join(u30(p) for p in m[2])
            return bytes([m[0]]) + b''.join(u30(v) for v in m[1:])
        pool(self.multinames, multiname)
        out += u30(len(self.methods))
        for ret, params, name, flags, options, names in self.methods:
            out += u30(len(params)) + u30(ret) + b''.join(u30(p) for p in params) + u30(name) + bytes([flags])
            if flags & 0x08:
                out += u30(len(options)) + b''.join(u30(v) + bytes([k]) for v, k in options)
            if flags & 0x80:
                out += b''.join(u30(n) for n in names)
        out += u30(len(self.metadata))
        for name, items in self.metadata:
            out += u30(name) + u30(len(items)) + b''.join(u30(k) + u30(v) for k, v in items)
        out += u30(len(self.instances))
        for name, sup, flags, protected, interfaces, iinit, traits in self.instances:
            out += u30(name) + u30(sup) + bytes([flags])
            if flags & 0x08:
                out += u30(protected)
            out += u30(len(interfaces)) + b''.join(u30(i) for i in interfaces) + u30(iinit)
            out += self.write_traits(traits)
        for cinit, traits in self.classes:
            out += u30(cinit) + self.write_traits(traits)
        out += u30(len(self.scripts))
        for init, traits in self.scripts:
            out += u30(init) + self.write_traits(traits)
        out += u30(len(self.bodies))
        for b in self.bodies:
            code, exceptions = b.code, b.exceptions
            if b.insns is not None:
                code, offsets = assemble(b.insns)
                exceptions = [[offsets[f], offsets[t], offsets[g], ty, nm] for f, t, g, ty, nm in b.exceptions]
            out += b''.join(u30(v) for v in (b.method, b.max_stack, b.locals, b.init_scope, b.max_scope))
            out += u30(len(code)) + code + u30(len(exceptions))
            out += b''.join(u30(v) for e in exceptions for v in e)
            out += self.write_traits(b.traits)
        return bytes(out)

    # Constant pool helpers (indices are 1-based; 0 is "any").
    def string(self, s, add=True):
        raw = s.encode()
        if raw in self.strings:
            return self.strings.index(raw) + 1
        if not add:
            raise KeyError(s)
        self.strings.append(raw)
        return len(self.strings)

    def namespace(self, kind, name):
        key = (kind, self.string(name))
        if key not in self.namespaces:
            self.namespaces.append(key)
        return self.namespaces.index(key) + 1

    def qname(self, ns_kind, ns_name, name):
        key = (0x07, self.namespace(ns_kind, ns_name), self.string(name))
        if key not in self.multinames:
            self.multinames.append(key)
        return self.multinames.index(key) + 1

    def name_of(self, index):
        """'ns::name' of a QName (or 'name' of other kinds) for matching."""
        m = self.multinames[index - 1]
        name = self.strings[m[2] - 1].decode() if m[0] in (0x07, 0x0d, 0x09, 0x0e) and m[2] else '*'
        if m[0] in (0x07, 0x0d) and m[1]:
            ns = self.namespaces[m[1] - 1]
            return (self.strings[ns[1] - 1].decode() if ns[1] else '') + '::' + name
        return name


def abc_tags(data):
    """(body start, length, abc offset) of each DoABC tag."""
    out = []
    for code, _, body, length in tags(data, movie_start(data)):
        if code == 82:
            out.append((body, length, data.index(b'\0', body + 4, body + length) + 1))
        elif code == 72:
            out.append((body, length, body))
    return out


def pad_strings(abc, room):
    """Adds unused strings that make encode() exactly `room` bytes longer (room >= 0)."""
    def grows(n):  # bytes one string of n characters adds, the string count included
        before = len(u30(len(abc.strings) + 1))
        return len(u30(n)) + n + len(u30(len(abc.strings) + 2)) - before
    while room:
        n = max(0, room - 3)
        while n and grows(n) > room:
            n -= 1
        if grows(n) > room:
            raise ValueError('cannot pad the ABC to its size')
        room -= grows(n)
        abc.strings.append(b'_' * n)


# --- the level map -------------------------------------------------------------------------------

class MapRewrite:
    """pause.menus.MapMenu: the five ENTER_FRAME handlers tick on elapsed time (see the docstring)."""
    CLASS = 'pause.menus::MapMenu'

    def __init__(self, abc):
        self.abc = a = abc
        found = [inst for inst in a.instances if a.name_of(inst[0]) == self.CLASS]
        if len(found) != 1:
            raise ValueError('MapMenu not found')
        self.inst = found[0]
        self.bodies = {b.method: b for b in a.bodies}
        self.methods = {'<init>': self.inst[5]}
        for name, kind, data, _ in self.inst[6]:
            if kind & 0x0f == 1:
                self.methods[self.simple(name)] = data[1]
        self.event_type = a.string(TICK_EVENT)

    def simple(self, index):
        return self.abc.name_of(index).split('::')[-1]

    def is_(self, insn, op, name=None, *rest):
        """Whether `insn` is `op` on a multiname called `name` (any namespace), then `rest` args."""
        return insn.op == op and (name is None or (insn.args and self.simple(insn.args[0]) == name)) and \
            list(insn.args[1:]) == list(rest)

    def body(self, name):
        b = self.bodies[self.methods[name]]
        b.strip_debug()
        return b

    def member(self, name):
        """The QName (public namespace) of the members this adds."""
        return self.abc.qname(0x16, '', name)

    def add_slot(self, name, type_name):
        type_index = self.abc.qname(0x16, '', type_name) if type_name else 0
        self.inst[6].append([self.member(name), 0, [0, type_index, 0, None], None])

    def add_method(self, name, insns, max_stack, locals_):
        """An instance method (no parameters) with a body shaped like AutoZoomMap's."""
        a = self.abc
        like = self.bodies[self.methods['AutoZoomMap']]
        a.methods.append([0, [], a.string(name), 0, None, None])
        index = len(a.methods) - 1
        body = Body(index, max_stack, locals_, like.init_scope, like.max_scope, b'', [], [])
        body.insns = insns
        a.bodies.append(body)
        self.inst[6].append([self.member(name), 1, [0, index], None])
        self.methods[name] = index
        self.bodies[index] = body

    @staticmethod
    def targeted(body):
        return {t for insn in body.insns if insn.targets for t in insn.targets} | \
            {x for e in body.exceptions for x in e[:3]}

    @staticmethod
    def retarget(body, old, new):
        for insn in body.insns:
            if insn.targets:
                insn.targets = [new if t is old else t for t in insn.targets]
        body.exceptions = [[new if x is old else x for x in e[:3]] + e[3:] for e in body.exceptions]

    def replace_pair(self, body, first, second, new):
        """Replaces each instruction pair matching (first, second) by `new()`; returns the count."""
        count, i = 0, 0
        while i < len(body.insns) - 1:
            if first(body.insns[i]) and second(body.insns[i + 1]):
                if body.insns[i + 1] in self.targeted(body):
                    raise ValueError('a branch into a rewritten pair')
                repl = new()
                self.retarget(body, body.insns[i], repl[0])
                body.insns[i:i + 2] = repl
                count += 1
            i += 1
        return count

    def insert_after(self, body, index, insns):
        if index + 1 < len(body.insns) and body.insns[index + 1] in self.targeted(body):
            raise ValueError('a branch to where code is inserted')
        body.insns[index + 1:index + 1] = insns
        body.max_stack += 2

    def scale(self):
        """getlocal0; getproperty _rncScale; multiply."""
        return [Insn(OP['getlocal0']), Insn(OP['getproperty'], self.member('_rncScale')), Insn(OP['multiply'])]

    def call_self(self, body, name):
        """getlocal0; callpropvoid `name` 0, after the method's getlocal0; pushscope."""
        if [i.op for i in body.insns[:2]] != [OP['getlocal0'], OP['pushscope']] or body.insns[2] in self.targeted(body):
            raise ValueError('unexpected method start')
        body.insns[2:2] = [Insn(OP['getlocal0']), Insn(OP['callpropvoid'], self.member(name), 0)]
        body.max_stack = max(body.max_stack, 1)

    def apply(self):
        event = None
        for name in ('InputReady', 'InputUnready', 'CleanUp', 'OnReleaseZoom', 'Trigger', 'StartSnapLerp',
                     'LerpMapPosition', 'StartCursorLerp', 'LerpCursor', 'KillLerps'):
            b = self.body(name)
            for insn in b.insns:
                if self.is_(insn, OP['getlex'], 'Event'):
                    event = insn.args[0]
            n = self.replace_pair(b, lambda i: self.is_(i, OP['getlex'], 'Event'),
                                  lambda i: self.is_(i, OP['getproperty'], 'ENTER_FRAME'),
                                  lambda: [Insn(OP['pushstring'], self.event_type)])
            if not n:
                raise ValueError(f'{name}: no ENTER_FRAME')
        if self.abc.name_of(event) != 'flash.events::Event':
            raise ValueError('unexpected Event class name')
        # The stick values CheckAnalogInput gives PanAcrossMap (DPad's steps stay as they are).
        b = self.body('CheckAnalogInput')
        calls = [i for i, insn in enumerate(b.insns) if self.is_(insn, OP['callpropvoid'], 'PanAcrossMap', 3)]
        if len(calls) != 2:
            raise ValueError('CheckAnalogInput: PanAcrossMap calls')
        shape = [OP['getlocal1'], OP['pushbyte'], OP['getproperty'], OP['getlocal1'], OP['pushbyte'], OP['getproperty']]
        for call in reversed(calls):
            args = b.insns[call - 7:call]
            if [i.op for i in args[:6]] != shape or args[6].op not in (OP['pushtrue'], OP['pushfalse']):
                raise ValueError('CheckAnalogInput: unexpected PanAcrossMap arguments')
            self.insert_after(b, call - 2, self.scale())
            self.insert_after(b, call - 5, self.scale())
        # The zoom step.
        b = self.body('AutoZoomMap')
        at = [i for i in range(len(b.insns) - 1) if self.is_(b.insns[i], OP['getproperty'], '_zoomDelta') and
              self.is_(b.insns[i + 1], OP['callpropvoid'], 'ZoomMap', 1)]
        if len(at) != 1:
            raise ValueError('AutoZoomMap: unexpected code')
        self.insert_after(b, at[0], self.scale())
        # The lerps: 1 / stage.frameRate becomes 1 / _rncRate (the seconds since the last tick).
        for name in ('LerpMapPosition', 'LerpCursor'):
            n = self.replace_pair(self.body(name), lambda i: self.is_(i, OP['getlex'], 'stage'),
                                  lambda i: self.is_(i, OP['getproperty'], 'frameRate'),
                                  lambda: [Insn(OP['getlocal0']), Insn(OP['getproperty'], self.member('_rncRate'))])
            if n != 1:
                raise ValueError(f'{name}: no stage.frameRate')
        self.call_self(self.body('CleanUp'), 'rncStop')
        for name in ('InputReady', 'Trigger', 'StartSnapLerp', 'StartCursorLerp'):
            self.call_self(self.body(name), 'rncStart')
        for slot, type_name in (('_rncOn', 'Boolean'), ('_rncId', None), ('_rncLast', 'Number'),
                                ('_rncMs', 'Number'), ('_rncScale', 'Number'), ('_rncRate', 'Number')):
            self.add_slot(slot, type_name)
        self.add_tick_methods(event)
        # The other MapMenu methods lose their debug opcodes too (room for the above).
        for index in set(self.methods.values()):
            if index in self.bodies:
                self.bodies[index].strip_debug()

    def double(self, value):
        raw = struct.pack('<d', value)
        if raw not in self.abc.doubles:
            self.abc.doubles.append(raw)
        return self.abc.doubles.index(raw) + 1

    def add_tick_methods(self, event):
        a, m, I = self.abc, self.member, Insn
        set_interval = a.qname(0x16, 'flash.utils', 'setInterval')
        clear_interval = a.qname(0x16, 'flash.utils', 'clearInterval')
        get_timer = a.qname(0x16, 'flash.utils', 'getTimer')
        dispatch = a.qname(0x16, '', 'dispatchEvent')
        quarter, per_ms, thousand = self.double(0.25), self.double(0.03), self.double(1000.0)

        # rncStart: starts the 1 ms interval once (rncStop clears it).
        go = I(OP['getlocal0'])
        start = [I(OP['getlocal0']), I(OP['pushscope']),
                 I(OP['getlocal0']), I(OP['getproperty'], m('_rncOn')), I(OP['iffalse'], targets=[go]),
                 I(OP['returnvoid']),
                 go, I(OP['pushtrue']), I(OP['setproperty'], m('_rncOn')),
                 I(OP['getlocal0']), I(OP['findpropstrict'], set_interval), I(OP['getlocal0']),
                 I(OP['getproperty'], m('rncTick')), I(OP['pushbyte'], 1),
                 I(OP['callproperty'], set_interval, 2), I(OP['setproperty'], m('_rncId')), I(OP['returnvoid'])]
        end = I(OP['returnvoid'])
        stop = [I(OP['getlocal0']), I(OP['pushscope']),
                I(OP['getlocal0']), I(OP['getproperty'], m('_rncOn')), I(OP['iffalse'], targets=[end]),
                I(OP['findpropstrict'], clear_interval), I(OP['getlocal0']), I(OP['getproperty'], m('_rncId')),
                I(OP['callpropvoid'], clear_interval, 1),
                I(OP['getlocal0']), I(OP['pushfalse']), I(OP['setproperty'], m('_rncOn')),
                I(OP['getlocal0']), I(OP['pushnan']), I(OP['setproperty'], m('_rncLast')), end]
        # rncTick: local1 = getTimer(), local2 = ms since the last tick.
        done, clamped, first, fire = I(OP['returnvoid']), I(OP['getlocal0']), I(OP['getlocal0']), I(OP['getlocal0'])
        tick = [I(OP['getlocal0']), I(OP['pushscope']),
                I(OP['findpropstrict'], get_timer), I(OP['callproperty'], get_timer, 0), I(OP['convert_d']),
                I(OP['setlocal1']),
                I(OP['getlocal1']), I(OP['getlocal0']), I(OP['getproperty'], m('_rncLast')), I(OP['subtract']),
                I(OP['convert_d']), I(OP['setlocal2']),
                I(OP['getlocal0']), I(OP['getlocal1']), I(OP['setproperty'], m('_rncLast')),
                # no time passed, or the first tick (_rncLast was NaN): nothing moves
                I(OP['getlocal2']), I(OP['pushbyte'], 0), I(OP['ifngt'], targets=[done]),
                # 100 ms (3 movie frames) at most
                I(OP['getlocal2']), I(OP['pushbyte'], 100), I(OP['ifngt'], targets=[clamped]),
                I(OP['pushbyte'], 100), I(OP['convert_d']), I(OP['setlocal2']),
                # _rncMs: the first tick's ms, then smoothed (getTimer counts whole ms)
                clamped, I(OP['getproperty'], m('_rncMs')), I(OP['pushbyte'], 0), I(OP['ifngt'], targets=[first]),
                I(OP['getlocal0']), I(OP['getlocal0']), I(OP['getproperty'], m('_rncMs')), I(OP['getlocal2']),
                I(OP['getlocal0']), I(OP['getproperty'], m('_rncMs')), I(OP['subtract']),
                I(OP['pushdouble'], quarter), I(OP['multiply']), I(OP['add']), I(OP['setproperty'], m('_rncMs')),
                I(OP['jump'], targets=[fire]),
                first, I(OP['getlocal2']), I(OP['setproperty'], m('_rncMs')),
                # _rncScale = ms x 30 / 1000, _rncRate = 1000 / ms; then the handlers run
                fire, I(OP['getlocal0']), I(OP['getproperty'], m('_rncMs')), I(OP['pushdouble'], per_ms),
                I(OP['multiply']), I(OP['setproperty'], m('_rncScale')),
                I(OP['getlocal0']), I(OP['pushdouble'], thousand), I(OP['getlocal0']), I(OP['getproperty'], m('_rncMs')),
                I(OP['divide']), I(OP['setproperty'], m('_rncRate')),
                I(OP['getlocal0']), I(OP['findpropstrict'], event), I(OP['pushstring'], self.event_type),
                I(OP['constructprop'], event, 1), I(OP['callpropvoid'], dispatch, 1), done]
        self.add_method('rncStart', start, 4, 1)
        self.add_method('rncStop', stop, 3, 1)
        self.add_method('rncTick', tick, 5, 3)


def rewrite_map(data):
    """The rewritten map movie (same size), or ValueError when it is not the expected one."""
    if hashlib.sha256(data).hexdigest() != MAP_SHA256:
        raise ValueError('not the 1.00 map movie this rewrite was made for')
    found = abc_tags(data)
    if len(found) != 1:
        raise ValueError('expected one DoABC tag')
    body, length, at = found[0]
    end = body + length
    abc = Abc(data[at:end])
    MapRewrite(abc).apply()
    new = abc.encode()
    if len(new) > end - at:
        raise ValueError(f'the rewritten ABC is {len(new) - (end - at)} bytes too long')
    pad_strings(abc, end - at - len(new))
    new = abc.encode()
    assert len(new) == end - at
    return data[:at] + new + data[end:]


def rewrite_options(data):
    """The Options menu with the Display page (scripts/rnc_options_page.py, which imports this)."""
    from rnc_options_page import rewrite_options as rewrite
    return rewrite(data)


def rewrite_extras(data):
    """The Extras menu with its labels centred (scripts/rnc_extras_menu.py)."""
    from rnc_extras_menu import rewrite_extras as rewrite
    return rewrite(data)


def prompt_rewrite(path):
    """Every prompt set in one hint movie (scripts/rnc_prompt_movies.py, which imports this). The main
    menu also gets its exit entry (scripts/rnc_main_menu.py) in the same bytes; a movie the entry does
    not fit keeps the prompts alone."""
    def rewrite(data):
        from rnc_main_menu import MAIN, rewrite_main_menu
        from rnc_prompt_movies import rewrite_prompts
        if path == MAIN:
            try:
                return rewrite_main_menu(data)
            except (ValueError, KeyError, IndexError) as e:
                print(f'UI movies: {path}: no exit entry ({e})')
        return rewrite_prompts(data, path)[0]
    return rewrite


def prompt_movies():
    from rnc_prompt_movies import MOVIES
    return list(MOVIES)


# (asset path, group, rewrite, file name prefix): each rewrite's movie is OUT/ui_movies/<prefix><name>.
REWRITES = [(MAP, 'ui_rate', rewrite_map, ''),
            ('ui\\export\\pause\\options.gfx', 'display_page', rewrite_options, ''),  # rnc: the Display page
            ('ui\\export\\pause\\extrasmenu.gfx', 'layout', rewrite_extras, ''),  # rnc: Extras labels centred
            *((path, 'prompts', prompt_rewrite(path), 'prompts_') for path in prompt_movies())]


def movies(game):
    """(asset path, archive, offset, size) of every ui\\export movie in the asset archive, the
    game's or its update's (`game`: the game folder or a rnc_game.GameFiles)."""
    assets = Assets(files_of(game))
    for name in assets.find(PREFIX, ('.gfx', '.swf')):
        if assets.names[name] in assets.toc:
            yield (name, *assets.locate(name))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_arguments(p)
    p.add_argument('--out', type=Path, required=True)
    a = p.parse_args()
    files = from_args(a)
    out = a.out / 'ui_movies'
    out.mkdir(parents=True, exist_ok=True)
    for old in out.glob('*'):
        old.unlink()
    index = []
    try:
        found = {path: (archive, offset, size) for path, archive, offset, size in movies(files)}
    except (OSError, ValueError) as e:
        print(f'UI movies: {e}; the game keeps its own', file=sys.stderr)
        found = {}
    for path, group, rewrite, prefix in REWRITES:
        if path not in found:
            print(f'UI movies: {path} is not in the asset archive; the game keeps its own')
            continue
        archive, offset, size = found[path]
        try:
            with open(files.path(f'asset_archive/{archive}'), 'rb') as f:
                f.seek(offset)
                data = f.read(size)
            if len(data) != size:
                raise ValueError('short read')
            new = rewrite(data)
        except (OSError, ValueError, KeyError, IndexError, struct.error) as e:
            print(f'UI movies: {path}: {e}; the game keeps its own')
            continue
        name = prefix + path[len(PREFIX):].replace('\\', '_')
        (out / name).write_bytes(new)
        index.append(f'{group} {archive} {offset} {size} {fnv64(data):016x} {name}\n')
        print(f'UI movies: {path} rewritten for {group}')
    with open(out / 'index.txt', 'w', newline='\n', encoding='utf-8') as f:
        f.writelines(index)
    return 0


if __name__ == '__main__':
    sys.exit(main())
