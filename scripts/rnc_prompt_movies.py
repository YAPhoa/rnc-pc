#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Every button prompt set in Ratchet & Clank's menu and HUD hint movies, for scripts/rnc_ui_movies.py.

The hints of the menus and the HUD (the Cross "Select" of the main menu, the pause screen's bar, the
POI interact prompt, the help hints of the HUD and the vendor) are vector shapes in 14 Scaleform
movies, not the key_N textures src/runtime_prompts.c swaps (those serve only the <img> tokens in
texts). A hint sprite (HelpButtonHint, MainMenuHint, POIs interact_button...) has one frame per
button (button_a/b/x/y, trigger_left/right, bumper_left/right, stick_left/right...), each showing a
small glyph sprite drawn with DefineShape tags in the PlayStation look. This rewrite draws them for
Xbox pads and the keyboard, in the same places:

  face buttons  every small shape drawing a PlayStation symbol, found by the symbol's colour (the
                four colours of each art style; Cross, Circle, Square, Triangle -> A, B, X, Y by
                position, as the pad code maps them). Xbox: the symbol's edges go, the game's own
                disc and rim stay, and a letter in the button's Xbox colour is drawn on top, centred
                where the symbol was, 0.55 of the disc high. Keyboard: a key cap with the key's name.
  shoulders     key caps with the label drawn in white shapes (R2, L2, R1, L1), found by their
                colours and shape: the label's edges go and LT/RT/LB/RB (or the key, or a mouse) is
                drawn in the same box. Which label it was comes from the drawing: R has a closed
                counter, 2 has curves.
  text labels   key caps whose label is a text field (the race screens, the POI wrench hint, the
                stick press hints L3/R3): LB/LT/RB/RT/LS/RS or the key's name, and the POI
                tutorial's and the progress bar's AS3 strings L1/L2/R1/R2 the same.

The d-pad, stick and touchpad glyphs stay as they are (as with the key_N textures). The letters are
outlines drawn here from simple geometry (no font or other artwork is used).

One movie holds every set, and its glyphs switch while they show (see LiveCode): each glyph's
character becomes a three-frame sprite (the game's PlayStation glyph, Xbox, keyboard) whose class
asks the runner for the set (ExternalInterface rncPromptSet, src/runtime_display_page.c, at most every
POLL_MS per movie) and shows that frame. The text fields the game's code sets by name keep their
place; their key cap's class names whatever label they show for the set. Every new shape keeps the
bounds of the game's, so layouts do not move.

Every movie keeps its exact size (the archive is read by offset): the movie's ABC loses debug opcodes
(debugline / debugfile: no effect on execution) until everything fits, and unused constant-pool
strings fill what is left. Each movie is checked by SHA-256 against the 1.00 bytes (1.09 ships the
same ones); another movie is left alone.

scripts/rnc_ui_movies.py writes the rewrites in the "prompts" group; src/runtime_ui_movies.c serves
them whatever button_icons is (a fixed set is what the runner then reports). No third-party modules
or Python dependencies.
"""
import hashlib
import math
import struct

PREFIX = 'ui\\export\\'
# The hint movies (1.00; 1.09 has the same bytes at the same archive offsets) and their SHA-256.
MOVIES = {
    'ui\\export\\hud\\messages.gfx':
        'c109a4717e0a6a3fe5cdfbb99837d3df4ab80ccab6e0d4a6e90645b32b4a2e67',
    'ui\\export\\hud\\objectives.gfx':
        '75a95d1ee87b0f2d2a170129d0eae98722fdd7d02857af244cbec35129257d03',
    'ui\\export\\hud\\pois.gfx':
        'e8e297eedb3b2539aaabdcc892d92e943ec3e7fae8d6e11819305891af6ff934',
    'ui\\export\\hud\\progressbar.gfx':
        'fdc6de941461b6c61880ed7c430ade085e96bfe9df757ea7e72982542197ae6a',
    'ui\\export\\loading.gfx':
        '21a5b0f6d2c0bac912ccd2d84493389c1d6bcd0cd5206041e43cb2c2c3b12e54',
    'ui\\export\\lobby\\main.gfx':
        'ef5c07c3518da66c26ad85f65326f62ddf58f487e86dac37d816696abb9f8a1e',
    'ui\\export\\overlay.gfx':
        '1635f0ce07eba5a0e2b2bfd3282550e3045ae59f434a10f02593fe89cae5693e',
    'ui\\export\\pause\\cardsmenu.gfx':
        'ab2b1fc6a0c5e8111406eab101e5cec6f89085128d6b8e326906b03f046f0aa7',
    'ui\\export\\pauseshell.gfx':
        'e49fe625468764411cb6c0a2dcb3226b53179f739d22fb609d1e226467a3a540',
    'ui\\export\\popup\\galacticmap.gfx':
        'e027b43c9aa3c1d7d635b82577772a70d228d2de0c49e163fea19a3da2883870',
    'ui\\export\\popup\\racescreens.gfx':
        '2d54486c68eed1a0703718f76e3c71560f427f48fcf899d64cf44d26c3a7d5f3',
    'ui\\export\\popup\\trespasser.gfx':
        '622395d9bd4b45264d69662d67fba2adcf021f699046b9f70b249c74c9bbb4b6',
    'ui\\export\\vendor\\weaponupgrademenu.gfx':
        'ad0e1aaad7c853aa037be08b6e25c4b1359ac9da292676e68bf47796accdeeac',
    'ui\\export\\vendor\\weaponvendormenu.gfx':
        'bdbac1910d4c3b8460aa297aad09aa6b9a79ad5960df7fc5daef47932d8b19b3',
}
# PlayStation symbol colours (RGB) of the two art styles -> the button (by its Xbox name: Cross A,
# Circle B, Square X, Triangle Y, by position, as the pad code maps them).
SYMBOLS = {(156, 162, 208): 'A', (155, 177, 222): 'A', (218, 93, 58): 'B', (236, 139, 148): 'B',
           (199, 138, 167): 'X', (220, 180, 205): 'X', (67, 174, 145): 'Y', (91, 191, 209): 'Y'}
# Per set: the face buttons' labels, the shoulder and stick press labels (by the PlayStation name the
# game shows), and the label colours of the face buttons (Xbox: the same as tools/encode_prompts.py's
# textures). Keyboard labels are runtime_pad.c's default key_map (Cross Space, Circle Q, Square F,
# Triangle E, L1 Shift, R1 C, L2 the right mouse button, R2 the left one, L3 Z, R3 V); the mouse
# buttons are drawn as a mouse on key caps and named RMB / LMB in text.
SETS = {
    'xbox': {'face': {'A': 'A', 'B': 'B', 'X': 'X', 'Y': 'Y'},
             'shoulder': {'L1': 'LB', 'L2': 'LT', 'R1': 'RB', 'R2': 'RT', 'L3': 'LS', 'R3': 'RS'},
             'colour': {'A': (92, 204, 62), 'B': (232, 66, 56), 'X': (52, 152, 240), 'Y': (248, 198, 40)}},
    'keyboard': {'face': {'A': 'SPACE', 'B': 'Q', 'X': 'F', 'Y': 'E'},
                 'shoulder': {'L1': 'SHIFT', 'L2': 'RMB', 'R1': 'C', 'R2': 'LMB', 'L3': 'Z', 'R3': 'V'},
                 'icon': {'L2': 'mouse_right', 'R2': 'mouse_left'}},
}
RIM, COLLAR, CAP, WHITE = (125, 127, 128), (68, 68, 68), (34, 30, 31), (255, 255, 255)  # cap bevel, collar, face, label
CAP_COLOURS = {RIM, CAP}
PS_LABELS = ('L1', 'L2', 'R1', 'R2', 'L3', 'R3')
GLYPH_MAX = 2000  # twips: a hint glyph is at most 100 px wide or high (panels are far larger)
LETTER_HEIGHT = 0.54  # of the face button's width, with breathing room matching the PS4 symbols
SHAPE_CODES = (22, 32, 83)  # DefineShape2/3/4 (the hint glyphs use 22 and 83)
EDIT_TEXT, DO_ABC = 37, 82


# --- bits ---------------------------------------------------------------------------------------

class BitReader:
    def __init__(self, data, pos):
        self.data, self.pos, self.byte, self.left = data, pos, 0, 0

    def u(self, n):
        v = 0
        for _ in range(n):
            if not self.left:
                self.byte, self.left = self.data[self.pos], 8
                self.pos += 1
            self.left -= 1
            v = v << 1 | (self.byte >> self.left) & 1
        return v

    def s(self, n):
        v = self.u(n)
        return v - (1 << n) if n and v >> (n - 1) else v

    def align(self):
        self.left = 0


class BitWriter:
    def __init__(self):
        self.out, self.value, self.count = bytearray(), 0, 0

    def u(self, v, n):
        for i in range(n - 1, -1, -1):
            self.value = self.value << 1 | (v >> i) & 1
            self.count += 1
            if self.count == 8:
                self.out.append(self.value)
                self.value = self.count = 0

    def s(self, v, n):
        if not -(1 << (n - 1)) <= v < (1 << (n - 1)):
            raise ValueError(f'{v} does not fit in {n} bits')
        self.u(v & ((1 << n) - 1), n)

    def align(self):
        if self.count:
            self.u(0, 8 - self.count)

    def raw(self, data):
        self.align()
        self.out += data

    def bytes(self):
        self.align()
        return bytes(self.out)


def sbits(*values):
    """Bits a signed field needs to hold every value."""
    return max([1] + [(v if v >= 0 else ~v).bit_length() + 1 for v in values])


def ubits(v):
    return v.bit_length()


def read_rect(data, pos):
    b = BitReader(data, pos)
    n = b.u(5)
    return [b.s(n) for _ in range(4)], b.pos


def write_rect(w, rect):
    n = sbits(*rect)
    w.u(n, 5)
    for v in rect:
        w.s(v, n)
    w.align()


# --- SWF tags -----------------------------------------------------------------------------------

def movie_start(data):
    if data[:3] not in (b'FWS', b'GFX'):
        raise ValueError('not an uncompressed SWF/GFX movie')
    return read_rect(data, 8)[1] + 4


def tags(data, pos, end=None):
    """(code, tag start, body start, body length) up to and including End."""
    end = len(data) if end is None else end
    out = []
    while pos < end:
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


def tag_bytes(code, body, long=False):
    if len(body) < 63 and not long:
        return struct.pack('<H', code << 6 | len(body)) + body
    return struct.pack('<HI', code << 6 | 63, len(body)) + body


def placement(data, code, body):
    """(depth, character or None) of a PlaceObject2/3."""
    flags = data[body]
    pos = body + (1 if code == 26 else 2)
    depth, = struct.unpack_from('<H', data, pos)
    pos += 2
    if code == 70 and (data[body + 1] & 8 or data[body + 1] & 16 and flags & 2):
        pos = data.index(b'\0', pos) + 1  # class name
    cid = struct.unpack_from('<H', data, pos)[0] if flags & 2 else None
    return depth, cid


def sprite_frames(data, body, length):
    """[(label or None, {depth: character})] of each frame of a DefineSprite."""
    frames, shown, label = [], {}, None
    for code, _, pos, n in tags(data, body + 4, body + length):
        if code == 43:
            label = data[pos:pos + n].split(b'\0', 1)[0].decode('latin-1')
        elif code in (26, 70):
            depth, cid = placement(data, code, pos)
            if cid is not None:
                shown[depth] = cid
        elif code in (5, 28):
            shown.pop(struct.unpack_from('<H', data, pos + (2 if code == 5 else 0))[0], None)
        elif code == 1:
            frames.append((label, dict(shown)))
            label = None
    return frames


# --- shapes -------------------------------------------------------------------------------------

class Style:
    """A fill or line style kept as its bytes, with its colour when it is one solid colour."""
    __slots__ = ('raw', 'colour')

    def __init__(self, raw, colour):
        self.raw, self.colour = raw, colour


class Edge:
    """A straight (control None) or quadratic edge in absolute twips, and its styles (per layer)."""
    __slots__ = ('x0', 'y0', 'control', 'x1', 'y1', 'fill0', 'fill1', 'line')

    def __init__(self, x0, y0, control, x1, y1, fill0, fill1, line):
        self.x0, self.y0, self.control, self.x1, self.y1 = x0, y0, control, x1, y1
        self.fill0, self.fill1, self.line = fill0, fill1, line

    def points(self):
        return [(self.x0, self.y0)] + ([self.control] if self.control else []) + [(self.x1, self.y1)]


class Layer:
    def __init__(self, fills, lines):
        self.fills, self.lines, self.edges = fills, lines, []


class Shape:
    """A DefineShape2/3/4: character id, bounds (and DefineShape4's edge bounds and flags), layers
    (the first holds the shape's styles; each further one starts with new styles)."""

    def __init__(self, code, data, body, length):
        self.code = code
        self.id, = struct.unpack_from('<H', data, body)
        self.bounds, pos = read_rect(data, body + 2)
        self.edge_bounds = self.flags = None
        if code == 83:
            self.edge_bounds, pos = read_rect(data, pos)
            self.flags = data[pos]
            pos += 1
        b = BitReader(data, pos)
        self.layers = [self.read_styles(b, data)]
        nf, nl = b.u(4), b.u(4)
        x = y = fill0 = fill1 = line = 0
        while True:
            if not b.u(1):
                flags = b.u(5)
                if not flags:
                    break
                if flags & 1:
                    n = b.u(5)
                    x, y = b.s(n), b.s(n)
                f0 = b.u(nf) if flags & 2 else None
                f1 = b.u(nf) if flags & 4 else None
                ln = b.u(nl) if flags & 8 else None
                if flags & 16:
                    b.align()
                    self.layers.append(self.read_styles(b, data))
                    nf, nl = b.u(4), b.u(4)
                    fill0 = fill1 = line = 0
                fill0 = fill0 if f0 is None else f0
                fill1 = fill1 if f1 is None else f1
                line = line if ln is None else ln
            elif b.u(1):
                n = b.u(4) + 2
                if b.u(1):
                    dx, dy = b.s(n), b.s(n)
                elif b.u(1):
                    dx, dy = 0, b.s(n)
                else:
                    dx, dy = b.s(n), 0
                self.layers[-1].edges.append(Edge(x, y, None, x + dx, y + dy, fill0, fill1, line))
                x, y = x + dx, y + dy
            else:
                n = b.u(4) + 2
                cx, cy = x + b.s(n), y + b.s(n)
                ax, ay = cx + b.s(n), cy + b.s(n)
                self.layers[-1].edges.append(Edge(x, y, (cx, cy), ax, ay, fill0, fill1, line))
                x, y = ax, ay
        b.align()
        if b.pos != body + length:
            raise ValueError(f'shape {self.id}: {body + length - b.pos} bytes after the records')
        for layer in self.layers:
            for e in layer.edges:
                if e.fill0 > len(layer.fills) or e.fill1 > len(layer.fills) or e.line > len(layer.lines):
                    raise ValueError(f'shape {self.id}: a style out of range')

    @property
    def rgba(self):
        return self.code != 22

    def read_styles(self, b, data):
        """A fill style array and a line style array (byte aligned at b)."""
        start = b.pos
        fills = []
        for _ in range(self.count(data, b)):
            at = b.pos
            colour = self.read_fill(b, data)
            fills.append(Style(data[at:b.pos], colour))
        lines = []
        for _ in range(self.count(data, b)):
            at = b.pos
            b.pos += 2  # width
            colour = None
            if self.code == 83:
                join_flags, flags2 = data[b.pos], data[b.pos + 1]
                b.pos += 2
                if (join_flags >> 4) & 3 == 2:
                    b.pos += 2  # miter limit
                if join_flags & 8:
                    colour = self.read_fill(b, data)
                else:
                    colour = tuple(data[b.pos:b.pos + 3])
                    b.pos += 4
                del flags2
            else:
                colour = tuple(data[b.pos:b.pos + 3])
                b.pos += 4 if self.rgba else 3
            lines.append(Style(data[at:b.pos], colour))
        assert b.pos >= start
        return Layer(fills, lines)

    def count(self, data, b):
        n = data[b.pos]
        b.pos += 1
        if n == 0xff:
            n, = struct.unpack_from('<H', data, b.pos)
            b.pos += 2
        return n

    def read_fill(self, b, data):
        """Skips one FILLSTYLE; returns its RGB when it is a solid colour."""
        kind = data[b.pos]
        b.pos += 1
        if kind == 0:
            colour = tuple(data[b.pos:b.pos + 3])
            b.pos += 4 if self.rgba else 3
            return colour
        if kind in (0x10, 0x12, 0x13):
            self.skip_matrix(b)
            count = data[b.pos] & 15
            b.pos += 1 + count * (5 if self.rgba else 4) + (2 if kind == 0x13 else 0)
            return None
        if kind in (0x40, 0x41, 0x42, 0x43):
            b.pos += 2
            self.skip_matrix(b)
            return None
        raise ValueError(f'shape {self.id}: fill type 0x{kind:02x}')

    @staticmethod
    def skip_matrix(b):
        b.align()
        for _ in range(2):
            if b.u(1):
                n = b.u(5)
                b.u(2 * n)
        n = b.u(5)
        b.u(2 * n)
        b.align()

    def encode(self):
        """The tag body."""
        w = BitWriter()
        w.raw(struct.pack('<H', self.id))
        write_rect(w, self.bounds)
        if self.code == 83:
            write_rect(w, self.edge_bounds)
            w.raw(bytes([self.flags]))
        x = y = nf = nl = 0
        for i, layer in enumerate(self.layers):
            if i:  # as Flash writes it: new styles, a move to 0,0 and no styles picked yet
                w.u(0, 1)
                w.u(0x1f, 5)
                w.u(1, 5)
                w.u(0, 2)
                w.u(0, 2 * nf + nl)
                x = y = 0
            nf, nl = ubits(len(layer.fills)), ubits(len(layer.lines))
            w.align()
            for styles in (layer.fills, layer.lines):
                n = len(styles)
                w.raw(bytes([n]) if n < 0xff else b'\xff' + struct.pack('<H', n))
                for s in styles:
                    w.raw(s.raw)
            w.u(nf, 4)
            w.u(nl, 4)
            fill0 = fill1 = line = 0
            for e in layer.edges:
                move = (e.x0, e.y0) != (x, y)
                flags = (move * 1) | ((e.fill0 != fill0) * 2) | ((e.fill1 != fill1) * 4) | ((e.line != line) * 8)
                if flags:
                    w.u(0, 1)
                    w.u(flags, 5)
                    if flags & 1:
                        n = sbits(e.x0, e.y0)
                        w.u(n, 5)
                        w.s(e.x0, n)
                        w.s(e.y0, n)
                    if flags & 2:
                        w.u(e.fill0, nf)
                    if flags & 4:
                        w.u(e.fill1, nf)
                    if flags & 8:
                        w.u(e.line, nl)
                    fill0, fill1, line = e.fill0, e.fill1, e.line
                if e.control is None:
                    dx, dy = e.x1 - e.x0, e.y1 - e.y0
                    if dx == dy == 0:
                        x, y = e.x1, e.y1
                        continue
                    n = max(2, sbits(dx, dy))
                    w.u(3, 2)
                    w.u(n - 2, 4)
                    if dx and dy:
                        w.u(1, 1)
                        w.s(dx, n)
                        w.s(dy, n)
                    else:
                        w.u(0, 1)
                        w.u(1 if dx == 0 else 0, 1)
                        w.s(dy if dx == 0 else dx, n)
                else:
                    cx, cy = e.control
                    deltas = (cx - e.x0, cy - e.y0, e.x1 - cx, e.y1 - cy)
                    n = max(2, sbits(*deltas))
                    w.u(2, 2)
                    w.u(n - 2, 4)
                    for v in deltas:
                        w.s(v, n)
                x, y = e.x1, e.y1
        w.u(0, 6)
        return w.bytes()

    def edges(self):
        return [e for layer in self.layers for e in layer.edges]


def edge_box(edges):
    """(x0, x1, y0, y1) of edges' points (control points included), or None."""
    pts = [p for e in edges for p in e.points()]
    if not pts:
        return None
    xs, ys = [p[0] for p in pts], [p[1] for p in pts]
    return min(xs), max(xs), min(ys), max(ys)


def colours(shape):
    out = set()
    for layer in shape.layers:
        out.update(s.colour for s in layer.fills + layer.lines if s.colour)
    return out


def remove_styles(shape, fill_colours, line_colours):
    """Drops the edges bounding a fill of `fill_colours` (the region becomes what surrounds it) and
    the strokes of `line_colours`, then the unused styles. Returns the dropped edges."""
    dropped = []
    for layer in shape.layers:
        fills = {i + 1 for i, s in enumerate(layer.fills) if s.colour in fill_colours}
        lines = {i + 1 for i, s in enumerate(layer.lines) if s.colour in line_colours}
        kept = []
        for e in layer.edges:
            if e.fill0 in fills or e.fill1 in fills:
                if e.line and e.line not in lines:
                    raise ValueError(f'shape {shape.id}: an outlined symbol edge')
                dropped.append(e)
                continue
            if e.line in lines:
                if e.fill0 == e.fill1:  # a stroke only: no fill changes across it
                    dropped.append(e)
                    continue
                e.line = 0
            kept.append(e)
        layer.edges = kept
    for layer in shape.layers:
        used_f = sorted({i for e in layer.edges for i in (e.fill0, e.fill1) if i})
        used_l = sorted({e.line for e in layer.edges if e.line})
        fmap = {old: new for new, old in enumerate(used_f, 1)}
        lmap = {old: new for new, old in enumerate(used_l, 1)}
        layer.fills = [layer.fills[i - 1] for i in used_f]
        layer.lines = [layer.lines[i - 1] for i in used_l]
        for e in layer.edges:
            e.fill0, e.fill1, e.line = fmap.get(e.fill0, 0), fmap.get(e.fill1, 0), lmap.get(e.line, 0)
    shape.layers = [shape.layers[0]] + [layer for layer in shape.layers[1:] if layer.edges]
    return dropped


# --- letters ------------------------------------------------------------------------------------
# Drawn on a 1000-unit cap height, y down from the top: (advance, pieces). A piece is a list of
# contours, its outline then its counters (holes); pieces may overlap (each is drawn as its own
# layer). A contour is a list of points, ('q', control, point) for a quadratic curve to `point`; it
# closes with a straight edge.

def is_curve(item):
    return isinstance(item, tuple) and len(item) == 3 and item[0] == 'q'


def end(item):
    return item[2] if is_curve(item) else item


def stroke(path, half):
    """The outline of a stroke of width 2 * half along `path` (points, ('q', c, p) curves), butt
    ends: a closed contour. Each curve should turn by 90 degrees at most."""
    segs = []
    at = path[0]
    for item in path[1:]:
        segs.append((at, item[1], item[2]) if is_curve(item) else (at, None, item))
        at = end(item)

    def unit(a, b):
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy)
        return dx / n, dy / n

    def side(sign):
        out = []
        for p0, c, p1 in segs:
            d0 = unit(p0, c if c else p1)
            d1 = unit(c if c else p0, p1)
            a = (p0[0] - d0[1] * sign * half, p0[1] + d0[0] * sign * half)
            b = (p1[0] - d1[1] * sign * half, p1[1] + d1[0] * sign * half)
            cc = (intersect(a, d0, b, d1) or ((a[0] + b[0]) / 2, (a[1] + b[1]) / 2)) if c else None
            out.append([a, cc, b, d0, d1])
        # joins: where neighbours' ends differ, both meet where their tangents cross
        for i in range(len(out) - 1):
            b, d1, na, nd0 = out[i][2], out[i][4], out[i + 1][0], out[i + 1][3]
            if math.hypot(b[0] - na[0], b[1] - na[1]) > 1:
                out[i][2] = out[i + 1][0] = intersect(b, d1, na, nd0) or b
        return [out[0][0]] + [('q', cc, b) if cc else b for _, cc, b, _, _ in out]

    right = side(-1)
    back = [end(right[-1])] + [('q', right[k][1], end(right[k - 1])) if is_curve(right[k]) else end(right[k - 1])
                               for k in range(len(right) - 1, 0, -1)]
    return side(1) + back


def intersect(p, d, q, e):
    den = d[0] * e[1] - d[1] * e[0]
    if abs(den) < 1e-9:
        return None
    t = ((q[0] - p[0]) * e[1] - (q[1] - p[1]) * e[0]) / den
    return p[0] + d[0] * t, p[1] + d[1] * t


def ellipse(cx, cy, rx, ry):
    """An ellipse as eight quadratic curves (each control where the tangents cross)."""
    k = 1 / math.cos(math.pi / 8)
    pts = [(cx + rx, cy)]
    for i in range(1, 9):
        mid, at = (2 * i - 1) * math.pi / 8, i * math.pi / 4
        pts.append(('q', (cx + rx * k * math.cos(mid), cy + ry * k * math.sin(mid)),
                    (cx + rx * math.cos(at), cy + ry * math.sin(at))))
    return pts[:-1] + [pts[-1]]


def rounded(x0, y0, x1, y1, r, corners=(1, 1, 1, 1)):
    """A rectangle with quadratic corners of radius r (top left, top right, bottom right, bottom
    left; 0 for a square corner)."""
    tl, tr, br, bl = (r * c for c in corners)
    out = [(x0 + tl, y0), (x1 - tr, y0)]
    if tr:
        out.append(('q', (x1, y0), (x1, y0 + tr)))
    out.append((x1, y1 - br))
    if br:
        out.append(('q', (x1, y1), (x1 - br, y1)))
    out.append((x0 + bl, y1))
    if bl:
        out.append(('q', (x0, y1), (x0, y1 - bl)))
    out.append((x0, y0 + tl))
    if tl:
        out.append(('q', (x0, y0), (x0 + tl, y0)))
    return out


def mirror_contour(contour, x0, x1):
    """Mirrors a clockwise contour horizontally across [x0, x1] and keeps it clockwise."""
    s = x0 + x1
    flipped = [('q', (s - p[1][0], p[1][1]), (s - p[2][0], p[2][1])) if is_curve(p) else (s - p[0], p[1])
               for p in contour]
    return reverse(flipped)


def bumper_contour(x0, y0, x1, y1, right=False):
    """An Xbox shoulder bumper silhouette (LB, or RB when `right`) in (x0, y0, x1, y1), clockwise."""
    w, h = x1 - x0, y1 - y0
    rx, ry = w * 0.34, h * 0.56
    r_in, r_bl = h * 0.16, h * 0.22
    c = [(x0 + rx, y0), (x1 - r_in, y0), ('q', (x1, y0), (x1, y0 + r_in)),
         (x1, y1 - r_in), ('q', (x1, y1), (x1 - r_in, y1)),
         (x0 + r_bl, y1), ('q', (x0, y1), (x0, y1 - r_bl)),
         (x0, y0 + ry), ('q', (x0, y0), (x0 + rx, y0))]
    return mirror_contour(c, x0, x1) if right else c


def trigger_contour(x0, y0, x1, y1, right=False):
    """An Xbox trigger silhouette (LT, or RT when `right`) in (x0, y0, x1, y1), clockwise: sloped
    outer shoulder tapering toward the top, fuller rounded base."""
    w, h = x1 - x0, y1 - y0
    inset = w * 0.20
    r_tr, r_br, r_bl = h * 0.18, h * 0.18, h * 0.26
    # C1-continuous outer left curve: bottom-left sweeps inward at ~45 deg to the top-left fillet.
    shoulder_y = y0 + h * 0.20
    fillet_ctrl_x = x0 + inset + h * 0.20
    fillet_end_x = min(x1 - r_tr - w * 0.04, fillet_ctrl_x + w * 0.12)
    c = [(fillet_end_x, y0), (x1 - r_tr, y0), ('q', (x1, y0), (x1, y0 + r_tr)),
         (x1, y1 - r_br), ('q', (x1, y1), (x1 - r_br, y1)),
         (x0 + r_bl, y1), ('q', (x0, y1), (x0, y1 - r_bl)),
         ('q', (x0, y0 + h * 0.40), (x0 + inset, shoulder_y)),
         ('q', (fillet_ctrl_x, y0), (fillet_end_x, y0))]
    return mirror_contour(c, x0, x1) if right else c


def mouse(lit):
    """A sculpted mouse seen from above with scroll wheel and its `lit` button ('left' or 'right')
    filled (or None for mouse look)."""
    w, h, t = 640, 1000, 76
    split = 445
    ww, wh = 44, 155  # scroll wheel half-width and height
    wy0, wy1 = 155, 155 + wh
    flip = (lambda c: [('q', (w - p[1][0], p[1][1]), (w - p[2][0], p[2][1])) if is_curve(p) else (w - p[0], p[1])
                       for p in c]) if lit == 'right' else (lambda c: c)
    pieces = [
        [rounded(0, 0, w, h, w / 2), rounded(t, t, w - t, h - t, w / 2 - t)],
        [[(t, split - t * 0.45), (w - t, split - t * 0.45), (w - t, split + t * 0.45), (t, split + t * 0.45)]],
        [[(w / 2 - t * 0.38, t), (w / 2 + t * 0.38, t), (w / 2 + t * 0.38, split), (w / 2 - t * 0.38, split)]],
        [rounded(w / 2 - ww, wy0, w / 2 + ww, wy1, ww)],
    ]
    if lit in ('left', 'right'):
        # Lit click quarter, notched cleanly around the scroll wheel.
        g = 30
        button = [(w / 2 - t * 0.38, t), (w / 2 - t * 0.38, wy0 - g),
                  (w / 2 - ww - g, wy0 - g), (w / 2 - ww - g, wy1 + g),
                  (w / 2 - t * 0.38, wy1 + g), (w / 2 - t * 0.38, split - t * 0.45),
                  (t, split - t * 0.45), (t, w / 2), ('q', (t, t), (w / 2 - t * 0.38, t))]
        pieces.append([flip(button)])
    return (w, pieces)


def _letters():
    q = lambda cx, cy, x, y: ('q', (cx, cy), (x, y))
    one = lambda advance, *contours: (advance, [list(contours)])
    # Sleek geometric medium-bold alphabet (~150 stroke weight) matching R&C's sci-fi UI labels.
    base_L = one(560, [(0, 0), (150, 0), (150, 860), (560, 860), (560, 1000), (0, 1000)])
    base_B = one(680, [(0, 0), (390, 0), q(630, 0, 630, 235), q(630, 425, 470, 468), q(680, 505, 680, 735),
                       q(680, 1000, 415, 1000), (0, 1000)],
                 [(150, 135), (365, 135), q(478, 135, 478, 275), q(478, 415, 365, 415), (150, 415)],
                 [(150, 545), (390, 545), q(525, 545, 525, 705), q(525, 865, 390, 865), (150, 865)])
    base_R = one(680, [(0, 0), (395, 0), q(645, 0, 645, 280), q(645, 485, 455, 540), (690, 1000), (515, 1000),
                       (305, 565), (150, 565), (150, 1000), (0, 1000)],
                 [(150, 135), (375, 135), q(492, 135, 492, 285), q(492, 435, 375, 435), (150, 435)])
    base_T = one(640, [(0, 0), (640, 0), (640, 140), (395, 140), (395, 1000), (245, 1000), (245, 140), (0, 140)])
    base_S = one(630, stroke([(560, 200), q(515, 75, 325, 75), q(125, 75, 125, 255), q(125, 410, 320, 475),
                              q(535, 545, 535, 730), q(535, 925, 315, 925), q(115, 925, 65, 785)], 74))
    return {
        'A': one(760, [(300, 0), (460, 0), (760, 1000), (595, 1000), (532, 780), (228, 780), (165, 1000), (0, 1000)],
                 [(380, 210), (492, 635), (268, 635)]),
        'B': base_B,
        'C': one(680, stroke([(615, 225), q(555, 78, 360, 78), q(108, 78, 108, 500), q(108, 922, 360, 922),
                              q(555, 922, 615, 775)], 76)),
        'D': one(710, [(0, 0), (355, 0), q(710, 0, 710, 500), q(710, 1000, 355, 1000), (0, 1000)],
                 [(152, 142), (350, 142), q(554, 142, 554, 500), q(554, 858, 350, 858), (152, 858)]),
        'E': one(580, [(0, 0), (580, 0), (580, 142), (152, 142), (152, 424), (535, 424), (535, 566), (152, 566),
                       (152, 858), (580, 858), (580, 1000), (0, 1000)]),
        'F': one(560, [(0, 0), (560, 0), (560, 142), (152, 142), (152, 434), (515, 434), (515, 576), (152, 576),
                       (152, 1000), (0, 1000)]),
        'H': one(700, [(0, 0), (152, 0), (152, 424), (548, 424), (548, 0), (700, 0), (700, 1000), (548, 1000),
                       (548, 566), (152, 566), (152, 1000), (0, 1000)]),
        'I': one(160, [(0, 0), (160, 0), (160, 1000), (0, 1000)]),
        'L': base_L,
        'M': one(860, [(0, 0), (195, 0), (430, 625), (665, 0), (860, 0), (860, 1000), (710, 1000), (710, 295),
                       (492, 855), (368, 855), (150, 295), (150, 1000), (0, 1000)]),
        'P': one(650, [(0, 0), (375, 0), q(650, 0, 650, 295), q(650, 590, 375, 590), (152, 590), (152, 1000),
                       (0, 1000)],
                 [(152, 140), (365, 140), q(496, 140, 496, 295), q(496, 450, 365, 450), (152, 450)]),
        'Q': (800, [[ellipse(400, 490, 390, 490), ellipse(400, 490, 236, 348)],
                    [[(475, 765), (600, 680), (795, 965), (670, 1050)]]]),
        'R': base_R,
        'S': base_S,
        'T': base_T,
        'V': one(720, [(0, 0), (168, 0), (360, 775), (552, 0), (720, 0), (442, 1000), (278, 1000)]),
        'W': one(980, [(0, 0), (162, 0), (280, 745), (425, 110), (555, 110), (700, 745), (818, 0), (980, 0),
                       (788, 1000), (622, 1000), (490, 415), (358, 1000), (192, 1000)]),
        'X': one(720, [(15, 0), (185, 0), (360, 360), (535, 0), (705, 0), (445, 490), (715, 1000), (545, 1000),
                       (360, 625), (175, 1000), (5, 1000), (275, 490)]),
        'Y': one(720, [(0, 0), (175, 0), (360, 410), (545, 0), (720, 0), (436, 565), (436, 1000), (284, 1000),
                       (284, 565)]),
        'Z': one(640, [(15, 0), (625, 0), (625, 138), (210, 860), (640, 860), (640, 1000), (0, 1000), (0, 862),
                       (415, 140), (15, 140)]),
        '1': one(460, [(65, 145), (235, 0), (370, 0), (370, 1000), (218, 1000), (218, 190), (65, 295)]),
        '2': one(630, [(45, 295), q(55, 0, 325, 0), q(595, 0, 595, 265), q(595, 435, 455, 585), (232, 858),
                       (610, 858), (610, 1000), (30, 1000), (30, 865), (345, 505), q(442, 395, 442, 270),
                       q(442, 138, 322, 138), q(198, 138, 192, 295)]),
        '3': (630, [[stroke([(100, 210), q(145, 76, 325, 76), q(520, 76, 520, 265), q(520, 468, 320, 468),
                             (245, 468)], 74)],
                    [stroke([(245, 468), (335, 468), q(548, 468, 548, 700), q(548, 924, 320, 924),
                             q(130, 924, 80, 775)], 74)]]),
        '4': one(660, [(378, 0), (540, 0), (540, 650), (655, 650), (655, 790), (540, 790), (540, 1000), (390, 1000),
                       (390, 790), (10, 790), (10, 655)],
                 [(390, 220), (390, 650), (168, 650)]),
        '-': one(360, [(40, 455), (320, 455), (320, 595), (40, 595)]),
        # Authentic Xbox face button letters (face_A ... face_Y): clean modern bold geometric sans,
        # balanced ~195 stroke weight and natural ~0.76-0.84 width-to-height proportions.
        'face_A': one(840, [(330, 0), (510, 0), (840, 1000), (636, 1000), (572, 778), (268, 778), (204, 1000),
                            (0, 1000)],
                      [(420, 225), (533, 628), (307, 628)]),
        'face_B': one(745, [(0, 0), (430, 0), q(685, 0, 685, 238), q(685, 428, 515, 468), q(745, 508, 745, 738),
                            q(745, 1000, 455, 1000), (0, 1000)],
                      [(196, 152), (392, 152), q(496, 152, 496, 278), q(496, 404, 392, 404), (196, 404)],
                      [(196, 552), (420, 552), q(548, 552, 548, 700), q(548, 848, 420, 848), (196, 848)]),
        'face_X': one(780, [(20, 0), (236, 0), (390, 294), (544, 0), (760, 0), (496, 490), (770, 1000), (554, 1000),
                            (390, 686), (226, 1000), (10, 1000), (284, 490)]),
        'face_Y': one(780, [(0, 0), (216, 0), (390, 385), (564, 0), (780, 0), (488, 568), (488, 1000), (292, 1000),
                            (292, 568)]),
        'xb_L': base_L, 'xb_B': base_B, 'xb_R': base_R, 'xb_T': base_T, 'xb_S': base_S,
        'mouse_left': mouse('left'),
        'mouse_right': mouse('right'),
        'mouse_none': mouse(None),
    }


LETTERS = _letters()
TRACKING = 90  # units between letters
KERNING = {('xb_L', 'xb_T'): -65, ('L', 'T'): -65, ('T', 'A'): -50, ('P', 'A'): -40, ('W', 'A'): -45}


def area(contour):
    """Signed area (y down: positive is clockwise on screen) of a contour's points and controls."""
    pts = []
    for p in contour:
        pts += [p[1], p[2]] if is_curve(p) else [p]
    return sum(pts[i][0] * pts[(i + 1) % len(pts)][1] - pts[(i + 1) % len(pts)][0] * pts[i][1]
               for i in range(len(pts))) / 2


def reverse(contour):
    """The same contour traversed the other way (a contour closes with a straight edge)."""
    out = [end(contour[0]), end(contour[-1])]
    for k in range(len(contour) - 1, 0, -1):
        item, target = contour[k], end(contour[k - 1])
        out.append(('q', item[1], target) if is_curve(item) else target)
    return out  # ends where it started: the closing edge has no length


def text_pieces(text, prefix=''):
    """The pieces of `text` (a string of letters, or one icon name) in letter units, outlines
    clockwise on screen and counters anticlockwise, and its width."""
    out, x = [], 0
    chars = [text] if text in LETTERS else [prefix + ch for ch in text]
    for i, ch in enumerate(chars):
        advance, pieces = LETTERS[ch]
        for piece in pieces:
            moved = []
            for j, contour in enumerate(piece):
                c = [('q', (p[1][0] + x, p[1][1]), (p[2][0] + x, p[2][1])) if is_curve(p) else (p[0] + x, p[1])
                     for p in contour]
                moved.append(reverse(c) if (area(c) > 0) != (j == 0) else c)
            out.append(moved)
        x += advance + (TRACKING + KERNING.get((ch, chars[i + 1]), 0) if i + 1 < len(chars) else 0)
    return out, x


def contour_layer(shape, colour, contours, at):
    """A layer filling `contours` (mapped to twips by `at`) with `colour`."""
    raw = b'\0' + bytes(colour) + (b'\xff' if shape.rgba else b'')
    layer = Layer([Style(raw, colour)], [])
    for contour in contours:
        x, y = at(contour[0])
        for item in contour[1:] + [contour[0]]:
            c, p = (at(item[1]), at(item[2])) if is_curve(item) else (None, at(item))
            if p != (x, y):
                layer.edges.append(Edge(x, y, c, p[0], p[1], 0, 1, 0))
            x, y = p
    return layer


def letter_layers(shape, text, colour, box, prefix=''):
    """Layers drawing `text` in `colour`, scaled to fit `box` (x0, x1, y0, y1 twips), centred in it."""
    pieces, width = text_pieces(text, prefix)
    x0, x1, y0, y1 = box
    scale = min((y1 - y0) / 1000, (x1 - x0) / width)
    ox = (x0 + x1) / 2 - width * scale / 2
    oy = (y0 + y1) / 2 - 1000 * scale / 2
    at = lambda p: (round(ox + p[0] * scale), round(oy + p[1] * scale))
    return [contour_layer(shape, colour, piece, at) for piece in pieces]


# --- the glyphs ---------------------------------------------------------------------------------

def small(shape):
    x0, x1, y0, y1 = shape.bounds
    return x1 - x0 <= GLYPH_MAX and y1 - y0 <= GLYPH_MAX


def face_button(shape):
    """'A', 'B', 'X' or 'Y' for a face button glyph (by its symbol's colour), else None."""
    found = {SYMBOLS[c] for c in colours(shape) if c in SYMBOLS}
    if len(found) != 1 or not small(shape):
        return None
    return found.pop()


def contours_of(edges):
    """The closed chains of edges (in order)."""
    out, cur = [], []
    for e in edges:
        if cur and (cur[-1].x1, cur[-1].y1) != (e.x0, e.y0):
            out.append(cur)
            cur = []
        cur.append(e)
        if (e.x1, e.y1) == (cur[0].x0, cur[0].y0):
            out.append(cur)
            cur = []
    if cur:
        out.append(cur)
    return out


def shoulder_label(shape):
    """'L1', 'L2', 'R1' or 'R2' for a key cap with its label drawn in white, else None. The label's
    first character has a closed counter for R; its second has curves for 2."""
    if not small(shape) or not CAP_COLOURS <= colours(shape) or WHITE not in colours(shape):
        return None
    x0, x1, y0, y1 = shape.bounds
    if (x1 - x0) < 1.3 * (y1 - y0):
        return None  # a stick: the left stick glyph has an L drawn on it
    white = []
    for layer in shape.layers:
        fills = {i + 1 for i, s in enumerate(layer.fills) if s.colour == WHITE}
        white += [e for e in layer.edges if e.fill0 in fills or e.fill1 in fills]
    # The label's contours, in runs whose x extents overlap: the letter, then the digit.
    runs = []
    for contour in sorted(contours_of(white), key=lambda c: edge_box(c)[0]):
        cx0, cx1 = edge_box(contour)[:2]
        if runs and cx0 <= runs[-1][1]:
            runs[-1][1] = max(runs[-1][1], cx1)
            runs[-1][2].append(contour)
        else:
            runs.append([cx0, cx1, [contour]])
    if len(runs) != 2:
        return None
    first = 'R' if len(runs[0][2]) > 1 else 'L'
    second = '2' if any(e.control for c in runs[1][2] for e in c) else '1'
    return first + second


def redraw_face(shape, button, set_):
    """The face button for `set_`: Xbox keeps the game's disc and rim and puts the coloured letter
    where the symbol was; keyboard draws a key cap in the glyph's box with the key's name."""
    spec = SETS[set_]
    symbol = {c for c in colours(shape) if c in SYMBOLS}
    dropped = remove_styles(shape, symbol, symbol)
    sx0, sx1, sy0, sy1 = edge_box(dropped)
    bx0, bx1, by0, by1 = edge_box(shape.edges())
    cx, cy = (sx0 + sx1) / 2, (sy0 + sy1) / 2
    label = spec['face'][button]
    if 'colour' in spec:
        size = (bx1 - bx0) * LETTER_HEIGHT
        # Optical vertical centering: A's heavy base sits slightly higher, Y's heavy top slightly lower.
        dy = {'A': -0.03, 'Y': 0.02}.get(label, 0.0) * size
        box = (round(cx - size), round(cx + size), round(cy + dy - size / 2), round(cy + dy + size / 2))
        shape.layers += letter_layers(shape, 'face_' + label, spec['colour'][button], box)
        return
    w = bx1 - bx0
    fx0, fy0, fx1, fy1 = keycap(shape, (bx0 + w * 0.04, by0 + w * 0.04, bx1 - w * 0.04, by1 - w * 0.01))
    cx, cy = (fx0 + fx1) / 2, (fy0 + fy1) / 2
    if label == 'SPACE':
        height = w * 0.19
        ty = cy - w * 0.08
        box = (round(cx - w * 0.35), round(cx + w * 0.35), round(ty - height / 2), round(ty + height / 2))
        shape.layers += letter_layers(shape, label, WHITE, box)
        # Subtle spacebar bracket beneath SPACE for instant recognition at small HUD sizes.
        bw, bh, bt = w * 0.22, w * 0.068, w * 0.030
        by = cy + w * 0.18
        at = lambda p: (round(p[0]), round(p[1]))
        bar = [(cx - bw, by - bh), (cx - bw + bt, by - bh), (cx - bw + bt, by - bt),
               (cx + bw - bt, by - bt), (cx + bw - bt, by - bh), (cx + bw, by - bh),
               (cx + bw, by), (cx - bw, by)]
        shape.layers.append(contour_layer(shape, WHITE, [bar], at))
        return
    height = w * 0.44
    box = (round(cx - w * 0.36), round(cx + w * 0.36), round(cy - height / 2), round(cy + height / 2))
    shape.layers += letter_layers(shape, label, WHITE, box)


def keycap(shape, box):
    """The whole shape becomes a 3D beveled key cap in `box` (x0, y0, x1, y1) matching the game's
    RIM / COLLAR / CAP style. Returns the face's box."""
    x0, y0, x1, y1 = box
    r = (x1 - x0) * 0.16
    depth = (y1 - y0) * 0.06
    border = (y1 - y0) * 0.025
    at = lambda p: (round(p[0]), round(p[1]))
    shape.layers = [shape.layers[0]]
    shape.layers[0].fills, shape.layers[0].lines, shape.layers[0].edges = [], [], []
    collar = (x0, y0, x1, y1 - depth)
    face = (x0 + border, y0 + border, x1 - border, y1 - depth - border * 0.5)
    shape.layers += [
        contour_layer(shape, RIM, [rounded(x0, y0 + depth, x1, y1, r)], at),
        contour_layer(shape, COLLAR, [rounded(*collar, r)], at),
        contour_layer(shape, CAP, [rounded(*face, r * 0.9)], at),
    ]
    return face


def xbox_shoulder(shape, label, box):
    """Redraws a shoulder cap in `box` (x0, y0, x1, y1) as an authentic 3D-beveled Xbox bumper
    (L1/R1: wider, sleeker height) or trigger (L2/R2: taller sculpted paddle) in the game's
    RIM/COLLAR/CAP style. Returns the face box."""
    x0, y0, x1, y1 = box
    w, h = x1 - x0, y1 - y0
    is_trigger = label.endswith('2')
    if is_trigger:
        dx = w * 0.075
        x0, x1 = x0 + dx, x1 - dx
    else:
        dy = h * 0.085
        y0, y1 = y0 + dy, y1 - dy
    depth = (y1 - y0) * 0.075
    border = (y1 - y0) * 0.032
    right = label.startswith('R')
    contour = trigger_contour if is_trigger else bumper_contour
    at = lambda p: (round(p[0]), round(p[1]))
    shape.layers = [shape.layers[0]]
    shape.layers[0].fills, shape.layers[0].lines, shape.layers[0].edges = [], [], []
    collar = (x0, y0, x1, y1 - depth)
    face = (x0 + border, y0 + border, x1 - border, y1 - depth - border * 0.5)
    shape.layers += [
        contour_layer(shape, RIM, [contour(x0, y0 + depth, x1, y1, right)], at),
        contour_layer(shape, COLLAR, [contour(*collar, right)], at),
        contour_layer(shape, CAP, [contour(*face, right)], at),
    ]
    return face


def redraw_shoulder(shape, label, set_):
    """The key cap without its white label, with the set's label (or icon) in the label's box."""
    spec = SETS[set_]
    dropped = remove_styles(shape, {WHITE}, set())
    x0, x1, y0, y1 = edge_box(dropped)
    if set_ == 'xbox':
        bx0, bx1, by0, by1 = edge_box(shape.edges())
        fx0, fy0, fx1, fy1 = xbox_shoulder(shape, label, (bx0, by0, bx1, by1))
        lh = (y1 - y0) * 1.04
        w = fx1 - fx0
        # Nudge slightly away from the curved outer shoulder so the label sits optically centred.
        nudge = (-0.03 if label.startswith('R') else 0.03) * w
        cx = (fx0 + fx1) / 2 + nudge
        cy = (fy0 + fy1) / 2 + (fy1 - fy0) * (0.04 if label.endswith('2') else 0.02)
        hw = w * 0.36
        shape.layers += letter_layers(shape, spec['shoulder'][label], WHITE,
                                      (round(cx - hw), round(cx + hw), round(cy - lh / 2), round(cy + lh / 2)),
                                      prefix='xb_')
        return
    cx = (x0 + x1) / 2
    width = (shape.bounds[1] - shape.bounds[0]) * 0.36  # half the room the new label may take
    text = spec.get('icon', {}).get(label) or spec['shoulder'][label]
    if text.startswith('mouse'):
        y0, y1 = y0 - (y1 - y0) * 0.45, y1 + (y1 - y0) * 0.45  # a mouse is taller than a letter
    shape.layers += letter_layers(shape, text, WHITE, (round(cx - width), round(cx + width), round(y0), round(y1)))


def relabel_text(data, body, length, set_):
    """An EditText's body with an L1/L2/R1/R2/L3/R3 initial text (HTML or plain) named for `set_`,
    or None when it shows none of them."""
    raw = bytes(data[body:body + length])
    for old in PS_LABELS:
        new = SETS[set_]['shoulder'][old].encode()
        for pattern, size in ((b'>' + old.encode() + b'<', 2), (b'\0' + old.encode() + b'\r\0', 2)):
            at = raw.find(pattern)
            if at >= 0 and (pattern[0] != 0 or at + len(pattern) == len(raw)):
                return raw[:at + 1] + new + raw[at + 1 + size:]
    return None


# --- the movie ----------------------------------------------------------------------------------

def rewrite_glyphs(data, set_='xbox'):
    """{tag start: new tag bytes} for one movie's glyphs and labels, and what was done."""
    done = {'face': [], 'shoulder': [], 'text': []}
    new = {}
    for code, tag, body, length in tags(data, movie_start(data)):
        if code in SHAPE_CODES:
            shape = Shape(code, data, body, length)
            button = face_button(shape)
            label = None if button else shoulder_label(shape)
            if button:
                redraw_face(shape, button, set_)
                done['face'].append((shape.id, SETS[set_]['face'][button]))
            elif label:
                redraw_shoulder(shape, label, set_)
                done['shoulder'].append((shape.id, SETS[set_]['shoulder'][label]))
            else:
                continue
            new[tag] = tag_bytes(code, shape.encode(), long=True)
        elif code == EDIT_TEXT:
            raw = relabel_text(data, body, length, set_)
            if raw:
                new[tag] = tag_bytes(code, raw, long=(data[tag] & 63) == 63)
                done['text'].append(struct.unpack_from('<H', data, body)[0])
    return new, done


# --- every set in one movie --------------------------------------------------------------------
# Each glyph (a face or shoulder shape, a key cap's L3/R3 or race screen label) becomes a sprite with
# the glyph's character id and one frame per set (BUTTON_ICONS_*: 1 the game's PlayStation glyph, 2
# Xbox, 3 keyboard), each frame showing that set's shape or text under a new id. The sprite's class
# (G<id>, a subclass of the movie's Glyph) shows the frame of the set the runner reports. Key caps
# whose label the game's code sets by name (the POI tutorial's txt fields) keep their text fields;
# their sprite's class (T<id>, of Text) names whatever label it shows for the set, and the code's L1 /
# L2 / R1 / R2 strings go through Glyph.rncLabel where they are pushed.

ORDER = ('ps4', 'xbox', 'keyboard')  # frame n + 1 is BUTTON_ICONS_* n (src/runtime.h)
CALL = 'rncPromptSet'  # the runner's answer: the set, 0-2 (src/runtime_display_page.c)
POLL_MS = 100          # the set is asked again after this long (one call per movie at most)
CSM_TEXT = 74          # CSMTextSettings: a text's anti-aliasing, by its id
SYMBOL_CLASS, SPRITE = 76, 39
# Tags whose first field is a character id they define (the GFx ones: external images, gradients).
DEFINES = {2, 6, 7, 10, 11, 14, 20, 21, 22, 32, 33, 34, 35, 36, 37, 39, 46, 48, 60, 75, 83, 84, 87, 90,
           1001, 1003, 1005, 1006, 1007, 1008, 1009}
BUILTIN = 'http://adobe.com/AS3/2006/builtin'
# MovieClip's ancestry (the scopes a MovieClip subclass is made in, as Flex compiles it).
CLIP_CHAIN = (('', 'Object'), ('flash.events', 'EventDispatcher'), ('flash.display', 'DisplayObject'),
              ('flash.display', 'InteractiveObject'), ('flash.display', 'DisplayObjectContainer'),
              ('flash.display', 'Sprite'), ('flash.display', 'MovieClip'))


def label_table():
    """Each PlayStation label, then its Xbox and keyboard names (index label * 3 + set)."""
    return [(old if set_ == 'ps4' else SETS[set_]['shoulder'][old]) for old in PS_LABELS for set_ in ORDER]


def placements(data):
    """(sprite id, character id, instance name or None) of every PlaceObject2/3 with a character."""
    out = []

    def walk(start, end, owner):
        for code, _, body, length in tags(data, start, end):
            if code == SPRITE:
                walk(body + 4, body + length, struct.unpack_from('<H', data, body)[0])
            elif code in (26, 70) and data[body] & 2:
                flags = data[body]
                pos = body + (1 if code == 26 else 2) + 2
                if code == 70 and (data[body + 1] & 8 or data[body + 1] & 16 and flags & 2):
                    pos = data.index(b'\0', pos) + 1
                cid, = struct.unpack_from('<H', data, pos)
                pos += 2
                b = BitReader(data, pos)
                if flags & 4:  # MATRIX
                    for _ in range(2):
                        if b.u(1):
                            b.u(2 * b.u(5))
                    b.u(2 * b.u(5))
                    b.align()
                if flags & 8:  # CXFORMWITHALPHA
                    add, mult = b.u(1), b.u(1)
                    b.u(b.u(4) * 4 * (add + mult))
                    b.align()
                pos = b.pos + (2 if flags & 16 else 0)
                name = data[pos:data.index(b'\0', pos)].decode('latin-1') if flags & 32 else None
                out.append((owner, cid, name))
    walk(movie_start(data), len(data), 0)
    return out


def symbol_classes(data):
    """{character id: class name} of the movie's SymbolClass tags."""
    out = {}
    for code, _, body, _ in tags(data, movie_start(data)):
        if code == SYMBOL_CLASS:
            count, = struct.unpack_from('<H', data, body)
            pos = body + 2
            for _ in range(count):
                cid, = struct.unpack_from('<H', data, pos)
                end_ = data.index(b'\0', pos + 2)
                out[cid] = data[pos + 2:end_].decode('latin-1')
                pos = end_ + 1
    return out


def with_id(code, body, cid, long):
    return tag_bytes(code, struct.pack('<H', cid) + body[2:], long)


def switch_sprite(cid, variants):
    """A DefineSprite `cid` whose frame n shows variants[n] at depth 1."""
    body = bytearray(struct.pack('<HH', cid, len(variants)))
    for n, variant in enumerate(variants):
        if n:
            body += tag_bytes(28, struct.pack('<H', 1))  # RemoveObject2
        body += tag_bytes(26, bytes([2]) + struct.pack('<HH', 1, variant)) + tag_bytes(1, b'')
    return tag_bytes(SPRITE, bytes(body + tag_bytes(0, b'')))


class LiveCode:
    """The movie's classes for the glyphs (one script, in package `package`):

      Glyph extends MovieClip   while on the stage, each frame: gotoAndStop(rncCurrent() + 1).
                                Static: rncCurrent(), the set (ExternalInterface rncPromptSet, asked
                                at most every POLL_MS for the whole movie; 0 when unanswered or out of
                                range), and rncLabel(s), the current set's name for any set's label
                                (others unchanged).
      Text extends Glyph        each frame its text fields show rncLabel of their text.
      G<id>, T<id>              one per sprite, so that no class serves two symbols."""
    def __init__(self, abc, package):
        self.abc, self.package = abc, package
        a, q = abc, abc.qname
        self.pub = lambda name: q(0x16, '', name)
        self.mine = lambda name: q(0x16, package, name)
        self.event = q(0x16, 'flash.events', 'Event')
        self.chain = [q(0x16, ns, name) for ns, name in CLIP_CHAIN]
        self.classes = []  # (QName, class index, scopes pushed when it is made, base)
        self.public = a.namespace(0x16, '')
        if [self.public] not in a.ns_sets:
            a.ns_sets.append([self.public])
        self.late = len(a.multinames) + 1
        a.multinames.append((0x1b, a.ns_sets.index([self.public]) + 1))  # a[i]

    def method(self, insns, params, max_stack, locals_, scope, name=''):
        a = self.abc
        a.methods.append([0, [0] * params, a.string(name) if name else 0, 0, None, None])
        index = len(a.methods) - 1
        body = Body(index, max_stack, locals_, scope, scope + 1, b'', [], [])
        body.insns = insns
        a.bodies.append(body)
        return index

    def add_class(self, name, base, scopes, iinit, cinit, itraits=(), ctraits=()):
        """A dynamic class made with `scopes` (QNames) pushed, its methods' bodies given as
        (insns, params, max_stack, locals) or None for a constructor that only calls super()."""
        a, I = self.abc, Insn
        # As Flex makes them: the script's scope, the global object, then `scopes`; the class's
        # methods start there, its instances' one deeper (the class).
        depth = 2 + len(scopes)
        simple = ([I(OP['getlocal0']), I(OP['pushscope']), I(OP['getlocal0']), I(0x49, 0),
                   I(OP['returnvoid'])], 0, 1, 1)
        trivial = ([I(OP['getlocal0']), I(OP['pushscope']), I(OP['returnvoid'])], 0, 1, 1)
        init = self.method(*(iinit or simple), depth + 1, name)
        cls = self.method(*(cinit or trivial), depth)
        traits = []
        for trait, (kind, value) in itraits:
            traits.append([self.pub(trait), kind, value if kind == 0 else [0, self.method(*value, depth + 1)], None])
        statics = []
        for trait, (kind, value) in ctraits:
            statics.append([self.pub(trait), kind, value if kind == 0 else [0, self.method(*value, depth)], None])
        qname = self.mine(name)
        protected = a.namespace(0x18, f'{self.package}:{name}')
        a.instances.append([qname, base, 0x08, protected, [], init, traits])
        a.classes.append([cls, statics])
        self.classes.append((qname, len(a.classes) - 1, scopes, base))
        return qname

    def script(self):
        """The script that makes the classes, put before the movie's own last one (the ABC's entry)."""
        a, I = self.abc, Insn
        code = [I(OP['getlocal0']), I(OP['pushscope'])]
        deepest = 0
        for qname, index, scopes, base in self.classes:
            code.append(I(0x65, 0))  # getscopeobject 0: the global object
            for s in scopes:
                code += [I(OP['getlex'], s), I(OP['pushscope'])]
            code += [I(OP['getlex'], base), I(0x58, index)] + [I(0x1d) for _ in scopes] + \
                [I(0x68, qname)]
            deepest = max(deepest, len(scopes))
        code.append(I(OP['returnvoid']))
        init = self.method(code, 0, 2, 1, 1)
        a.bodies[-1].max_scope = 2 + deepest
        a.scripts.insert(len(a.scripts) - 1, [init, [[q, 4, [0, i], None] for q, i, _, _ in self.classes]])

    def build(self, glyphs, texts):
        """Glyph (and Text when `texts`), then G<id> for each glyph and T<id> (with a slot per named
        child, as Flex declares them) for each text sprite: {id: class name}."""
        a, I, O, pub, mine = self.abc, Insn, OP, self.pub, self.mine
        ops = dict(constructsuper=0x49, increment_i=0xc0, convert_i=0x73, convert_u=0x74,
                   modulo=0xa4, subtract=0xa1, add=0xa0, newarray=0x56, pushnull=0x20, iflt=0x15, ifnlt=0x0c,
                   ifeq=0x13, ifstricteq=0x19, returnvalue=0x48, coerce_s=0x85, coerce_a=0x82,
                   getlocal=0x62, setlocal=0x63, getlocal3=0xd3, setlocal3=0xd7, declocal_i=0xc3,
                   istypelate=0xb3)
        glyph = self.mine('Glyph')
        listen = lambda event, handler, how='addEventListener': [
            I(O['getlocal0']), I(O['getlex'], self.event), I(O['getproperty'], pub(event)), I(O['getlocal0']),
            I(O['getproperty'], pub(handler)), I(O['callpropvoid'], pub(how), 2)]
        on_stage = I(O['returnvoid'])
        ctor = [I(O['getlocal0']), I(O['pushscope']), I(O['getlocal0']), I(ops['constructsuper'], 0),
                I(O['getlocal0']), I(O['callpropvoid'], pub('stop'), 0),
                *listen('ADDED_TO_STAGE', 'rncOn'), *listen('REMOVED_FROM_STAGE', 'rncOff'),
                I(O['getlocal0']), I(O['getproperty'], pub('stage')), I(O['iffalse'], targets=[on_stage]),
                I(O['getlocal0']), I(ops['pushnull']), I(O['callpropvoid'], pub('rncOn'), 1), on_stage]
        # No rncTick (so no gotoAndStop) in the constructor or on ADDED_TO_STAGE: both run while the
        # parent's frame is being built, inside Scaleform's advance of the play list, and a goto there
        # walks that list again (1.09 0x2148210) and can call through a stale entry (RIP 0 crash
        # opening the pause menu in combat, 2026-11-30). The first ENTER_FRAME sets the frame.
        on = [I(O['getlocal0']), I(O['pushscope']), *listen('ENTER_FRAME', 'rncTick'), I(O['returnvoid'])]
        off = [I(O['getlocal0']), I(O['pushscope']), *listen('ENTER_FRAME', 'rncTick', 'removeEventListener'),
               I(O['returnvoid'])]
        same = I(O['returnvoid'])
        tick = [I(O['getlocal0']), I(O['pushscope']),
                I(O['getlex'], glyph), I(O['callproperty'], pub('rncCurrent'), 0), I(ops['increment_i']),
                I(O['setlocal2']),
                I(O['getlocal0']), I(O['getproperty'], pub('currentFrame')), I(O['getlocal2']),
                I(ops['ifeq'], targets=[same]),
                I(O['getlocal0']), I(O['getlocal2']), I(O['callpropvoid'], pub('gotoAndStop'), 1), same]
        get_timer = a.qname(0x16, 'flash.utils', 'getTimer')
        external = a.qname(0x16, 'flash.external', 'ExternalInterface')
        poll, fits = I(O['getlocal0']), I(O['getlocal0'])
        current = [I(O['getlocal0']), I(O['pushscope']),
                   I(O['findpropstrict'], get_timer), I(O['callproperty'], get_timer, 0), I(ops['convert_i']),
                   I(O['setlocal1']),
                   # asked less than POLL_MS ago (and getTimer has not gone back): the set known
                   I(O['getlocal1']), I(O['getlocal0']), I(O['getproperty'], pub('rncStamp')), I(ops['subtract']),
                   I(ops['convert_u']), I(O['pushbyte'], POLL_MS), I(ops['ifnlt'], targets=[poll]),
                   I(O['getlocal0']), I(O['getproperty'], pub('rncSet')), I(O['pushbyte'], 0),
                   I(ops['iflt'], targets=[poll]),
                   I(O['getlocal0']), I(O['getproperty'], pub('rncSet')), I(ops['returnvalue']),
                   poll, I(O['getlocal1']), I(O['setproperty'], pub('rncStamp')),
                   I(O['getlocal0']), I(O['getlex'], external), I(O['pushstring'], a.string(CALL)),
                   I(O['callproperty'], pub('call'), 1), I(ops['convert_i']), I(O['setproperty'], pub('rncSet')),
                   I(O['getlocal0']), I(O['getproperty'], pub('rncSet')), I(ops['convert_u']),
                   I(O['pushbyte'], len(ORDER) - 1), I(O['ifngt'], targets=[fits]),
                   I(O['getlocal0']), I(O['pushbyte'], 0), I(O['setproperty'], pub('rncSet')),
                   fits, I(O['getproperty'], pub('rncSet')), I(ops['returnvalue'])]
        found = I(O['getlocal0'])
        label = [I(O['getlocal0']), I(O['pushscope']),
                 I(O['getlocal0']), I(O['getproperty'], pub('rncLabels')), I(O['getlocal1']),
                 I(O['callproperty'], a.qname(0x08, BUILTIN, 'indexOf'), 1), I(ops['convert_i']), I(O['setlocal2']),
                 I(O['getlocal2']), I(O['pushbyte'], 0), I(ops['ifnlt'], targets=[found]),
                 I(O['getlocal1']), I(ops['returnvalue']),
                 found, I(O['getproperty'], pub('rncLabels')),
                 I(O['getlocal2']), I(O['getlocal2']), I(O['pushbyte'], len(ORDER)), I(ops['modulo']),
                 I(ops['subtract']), I(O['getlocal0']), I(O['callproperty'], pub('rncCurrent'), 0), I(ops['add']),
                 I(O['getproperty'], self.late), I(ops['returnvalue'])]
        table = label_table()
        cinit = [I(O['getlocal0']), I(O['pushscope']),
                 I(O['getlocal0']), I(O['pushbyte'], -1), I(O['setproperty'], pub('rncSet')),
                 I(O['getlocal0'])] + [I(O['pushstring'], a.string(s)) for s in table] + \
                [I(ops['newarray'], len(table)), I(O['setproperty'], pub('rncLabels')), I(O['returnvoid'])]
        slot = (0, [0, 0, 0, None])
        clip = self.chain[-1]
        self.add_class('Glyph', clip, self.chain, (ctor, 0, 3, 1), (cinit, 0, len(table) + 1, 1),
                       [('rncOn', (1, (on, 1, 3, 2))), ('rncOff', (1, (off, 1, 3, 2))),
                        ('rncTick', (1, (tick, 1, 2, 3)))],
                       [('rncSet', slot), ('rncStamp', slot), ('rncLabels', slot),
                        ('rncCurrent', (1, (current, 0, 3, 2))), ('rncLabel', (1, (label, 1, 4, 3)))])
        out = {}
        scopes = self.chain + [glyph]
        for cid in glyphs:
            self.add_class(f'G{cid}', glyph, scopes, None, None)
            out[cid] = f'{self.package}.G{cid}'
        if texts:
            loop, end_ = I(0x09), I(O['returnvoid'])
            relabel = [I(O['getlocal0']), I(O['pushscope']),
                       I(O['getlocal0']), I(O['getproperty'], pub('numChildren')), I(ops['convert_i']),
                       I(O['setlocal2']),
                       loop, I(O['getlocal2']), I(O['pushbyte'], 0), I(O['ifngt'], targets=[end_]),
                       I(ops['declocal_i'], 2),
                       I(O['getlocal0']), I(O['getlocal2']), I(O['callproperty'], pub('getChildAt'), 1),
                       I(ops['coerce_a']), I(ops['setlocal3']),
                       I(ops['getlocal3']), I(O['getlex'], a.qname(0x16, 'flash.text', 'TextField')),
                       I(ops['istypelate']), I(O['iffalse'], targets=[loop]),
                       I(ops['getlocal3']), I(O['getproperty'], pub('text')), I(ops['coerce_s']),
                       I(ops['setlocal'], 4),
                       I(O['getlex'], glyph), I(ops['getlocal'], 4), I(O['callproperty'], pub('rncLabel'), 1),
                       I(ops['coerce_s']), I(O['setlocal1']),
                       I(O['getlocal1']), I(ops['getlocal'], 4), I(ops['ifstricteq'], targets=[loop]),
                       I(ops['getlocal3']), I(O['getlocal1']), I(O['setproperty'], pub('text')),
                       I(O['jump'], targets=[loop]), end_]
            text = self.add_class('Text', glyph, scopes, None, None, [('rncTick', (0x21, (relabel, 1, 3, 5)))])
            for cid, names in texts.items():
                self.add_class(f'T{cid}', text, scopes + [text], None, None, [(n, slot) for n in names])
                out[cid] = f'{self.package}.T{cid}'
        self.script()
        return out

    def map_strings(self):
        """Each push of an L1/L2/R1/R2 string constant (POI tutorial, progress bar; strings no name
        uses) goes through Glyph.rncLabel. Returns how many."""
        a, I, O = self.abc, Insn, OP
        names = set()
        for m in a.multinames:
            names.update(v for v in m[1:] if isinstance(v, int))
        for ns in a.namespaces:
            names.add(ns[1])
        wanted = {i + 1 for i, s in enumerate(a.strings)
                  if s.decode('latin-1') in PS_LABELS and s[1:2] != b'3' and i + 1 not in names}
        count = 0
        for b in a.bodies:
            if b.insns is None and not any(bytes([O['pushstring']]) + u30(i) in b.code for i in wanted):
                continue
            insns = b.decode()
            at = 0
            while at < len(insns):
                insn = insns[at]
                if insn.op == O['pushstring'] and insn.args[0] in wanted:
                    head = I(O['getlex'], self.mine('Glyph'))
                    for other in insns:
                        if other.targets:
                            other.targets = [head if t is insn else t for t in other.targets]
                    b.exceptions = [[head if x is insn else x for x in e[:3]] + e[3:] for e in b.exceptions]
                    insns[at:at + 1] = [head, insn, I(O['callproperty'], self.pub('rncLabel'), 1)]
                    b.max_stack += 1
                    count += 1
                    at += 3
                else:
                    at += 1
        return count


def package_of(path):
    """The package of a movie's classes: its own, so that no two movies define the same class."""
    name = (path or 'movie')[len(PREFIX):] if (path or '').startswith(PREFIX) else (path or 'movie')
    return 'rnc.' + ''.join(c if c.isalnum() else '_' for c in name.rsplit('.', 1)[0])


def rewrite_prompts(data, path=None, abc_edit=None):
    """The movie with every set's prompts (same size), switched by the runner's set while it shows,
    and what changed; ValueError when it is not one of the hint movies this was made for (by
    `path`'s SHA-256), or it has no glyphs or no room. `abc_edit(abc)`, when given, makes another
    rewrite's changes to the movie's parsed ABC first (the main menu's exit entry,
    scripts/rnc_main_menu.py), so that both fit in the movie's size."""
    if path is not None and hashlib.sha256(data).hexdigest() != MOVIES.get(path):
        raise ValueError('not the hint movie this rewrite was made for')
    variants = {set_: rewrite_glyphs(data, set_) for set_ in ORDER[1:]}
    (xbox, done), (keyboard, kdone) = variants['xbox'], variants['keyboard']
    if not xbox:
        raise ValueError('no button prompt glyphs')
    if set(xbox) != set(keyboard) or done['text'] != kdone['text']:
        raise ValueError('the sets found different glyphs')
    found = abc_tags(data)
    if len(found) != 1:
        raise ValueError('expected one DoABC tag')
    all_tags = tags(data, movie_start(data))
    if any(code in (7, 34) for code, *_ in all_tags):
        raise ValueError('a movie with buttons')  # a button's records could show a glyph
    ids = {struct.unpack_from('<H', data, body)[0]: (code, tag, body, length)
           for code, tag, body, length in all_tags if code in DEFINES}
    next_id = max(ids) + 1
    places = placements(data)
    classes = symbol_classes(data)
    # Glyphs: every shape, and the text fields the game's code never names; text fields it names
    # stay, their sprites get the Text class.
    glyphs, texts = {}, {}
    at_tag = {tag: (code, body) for code, tag, body, _ in all_tags}
    for tag in sorted(xbox):
        code, body = at_tag[tag]
        cid, = struct.unpack_from('<H', data, body)
        named = code == EDIT_TEXT and any(name for _, c, name in places if c == cid)
        if named:
            for owner, c, name in places:
                if c == cid:
                    if not owner or owner in classes:
                        raise ValueError(f'text {cid}: its sprite {owner} has a class of its own')
                    texts.setdefault(owner, set()).update(n for o, _, n in places if o == owner and n)
            continue
        glyphs[cid] = (tag, list(range(next_id, next_id + len(ORDER))))
        next_id += len(ORDER)
    if next_id > 0xffff:
        raise ValueError('no character ids left')
    by_tag = {tag: cid for cid, (tag, _) in glyphs.items()}
    texts = {owner: sorted(names) for owner, names in texts.items()}
    body, length, at = found[0]
    abc = Abc(data[at:body + length])
    if abc_edit:
        abc_edit(abc)
    code_ = LiveCode(abc, package_of(path))
    done['strings'] = code_.map_strings()
    linked = code_.build(sorted(glyphs), texts)
    done.update(glyphs={cid: ids_ for cid, (_, ids_) in glyphs.items()}, texts=sorted(texts),
                classes=linked, package=code_.package)
    # The tags around the ABC.
    before, after, in_abc = bytearray(data[:movie_start(data)]), bytearray(), False
    end_ = len(before)
    for code, tag, b, n in all_tags:
        out = after if in_abc else before
        if tag in by_tag:
            cid = by_tag[tag]
            new_ids = glyphs[cid][1]
            long = (data[tag] & 63) == 63
            out += with_id(code, data[b:b + n], new_ids[0], long)
            for set_, new_id in zip(ORDER[1:], new_ids[1:]):
                (_, _, vb, vn), = tags(variants[set_][0][tag], 0)
                out += with_id(code, variants[set_][0][tag][vb:vb + vn], new_id, long)
            out += switch_sprite(cid, new_ids)
        elif code == CSM_TEXT and struct.unpack_from('<H', data, b)[0] in glyphs:
            for new_id in glyphs[struct.unpack_from('<H', data, b)[0]][1]:
                out += with_id(code, data[b:b + n], new_id, (data[tag] & 63) == 63)
        elif code == SYMBOL_CLASS:
            entries = list(classes.items()) + list(linked.items())
            raw = struct.pack('<H', len(entries)) + b''.join(struct.pack('<H', c) + s.encode() + b'\0'
                                                             for c, s in entries)
            out += tag_bytes(code, raw, long=(data[tag] & 63) == 63)
        elif code == DO_ABC:
            in_abc = True
        else:
            out += data[tag:b + n]
        end_ = b + n
    after += data[end_:]
    if SYMBOL_CLASS not in [c for c, *_ in all_tags]:
        raise ValueError('no SymbolClass tag')
    # The ABC may take what is left; debug opcodes go until it fits.
    head = data[body:at]
    room = len(data) - len(before) - len(after) - 6 - len(head)
    needed, saved = len(abc.encode()) - room, 0
    for b in abc.bodies:
        if saved >= needed + 8:  # (code length fields shrink too: a little margin)
            break
        if b.insns is not None and not any(i.op in (0xef, 0xf0, 0xf1) for i in b.insns):
            continue
        before_ = len(b.code) if b.insns is None else len(assemble(b.insns)[0])
        try:
            b.strip_debug()
        except ValueError:  # code this does not decode keeps its debug opcodes
            continue
        saved += before_ - len(assemble(b.insns)[0])
    size = len(abc.encode())
    if size > room:
        raise ValueError(f'every set needs {size - room} more bytes than debug opcodes free')
    pad_strings(abc, room - size)
    done['padding'] = room - size
    done['growth'] = (body + length - at) - room
    out = bytes(before) + tag_bytes(DO_ABC, head + abc.encode(), long=True) + bytes(after)
    if len(out) != len(data):
        raise ValueError(f'the rewritten movie is {len(out) - len(data)} bytes off')
    return out, done


# Last: rnc_ui_movies imports this module while it loads, and this one needs its ABC tools.
from rnc_ui_movies import OP, Abc, Body, Insn, abc_tags, assemble, pad_strings, u30  # noqa: E402
