#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Draw and encode Ratchet & Clank's button prompt glyphs for Xbox pads and the keyboard.

    python tools/encode_prompts.py

R&C draws each prompt from one of 21 small textures, ui\\textures\\buttons\\ps4\\key_0..20:
64x64 BC7, or 64x40 / 64x24 stored in 64x64 / 64x32,
tiled like every PS4 BC texture (8x8 blocks per tile, Morton order inside). This draws the
replacement glyphs from scratch in the game's style (dark caps, light outline and label), so no
game art is in the repository, and writes for each set:

    assets/prompts/<set>/key_N.bc7   the texture data as it lands in guest memory
    assets/prompts/<set>.png         a preview sheet (2x)

A key a set leaves alone (the Xbox set keeps the stick move glyphs) has no file: the game's
own glyph stays. scripts/prompts.py lays the sets out next to the game image and
src/runtime_prompts.c swaps them in. Labels follow the default key map in src/runtime_pad.c.

The text scales a glyph's whole texture into the slot IconMap gives its tag (configs\\uiconfig\\
iconmap.config Width x Height, e.g. BTN_START's 64 x 21 for key_14's 64 x 24 texels). The runner
gives BTN_START a narrower slot in the Xbox and keyboard sets (SLOT_WIDTH, the same numbers as
slot_width in src/runtime_prompts.c), so those glyphs are drawn anamorphically: on a canvas as wide
as the slot in square texels, then stretched to the texture's 64 columns, so that squeezed into the
slot they come out in proportion.

Needs Pillow and numpy; the outputs are checked in, so the game image does not. BC7 is encoded
per 4x4 block in mode 6 (one RGBA line, 4-bit indices) or mode 5 (an RGB line and a separate alpha
line, 2-bit indices), whichever is closer: mode 6 alone cannot hold a block mixing the transparent
background with a dark cap and its light rim, and speckled every glyph's outline.
"""
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageDraw

PORT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(PORT / 'scripts'))
from rnc_prompt_movies import (LETTER_HEIGHT, SETS as MOVIE_SETS, bumper_contour, is_curve,  # noqa: E402
                               text_pieces, trigger_contour)
OUT = PORT / 'assets' / 'prompts'
SCALE = 4  # drawn at 4x, then downsampled: smooth edges
# The PS4 glyphs' colours: matte charcoal cap (with subtle satin gradient), 3D lower bevel, subtle collar, white label.
CAP_FACE, CAP_TOP, CAP_BOT = (34, 30, 31, 255), (45, 42, 43, 255), (29, 26, 27, 255)
CAP_BEVEL, CAP_COLLAR, WHITE = (125, 127, 128, 255), (78, 80, 82, 255), (248, 248, 248, 255)
# Rows of each key's texture (64 x HEIGHT); the rest of the stored surface is padding.
HEIGHT = {5: 40, 6: 40, 7: 40, 8: 40, 20: 40, 14: 24}
STORED = {14: 32}  # rows stored; 64 for the others
# IconMap's slot (Width x Height) for keys whose slot a set changes; the texture fills it.
ICONMAP = {14: (64, 21)}
# The slot widths the runner gives instead (src/runtime_prompts.c slot_width, in IconMap units):
# BTN_START (key_14) as wide as it is tall for the Xbox Menu button, about 3:2 for the Esc key cap.
SLOT_WIDTH = {'xbox': {14: 21}, 'keyboard': {14: 32}}
WEIGHTS = np.array([0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64])


def canvas_width(key, slot):
    """Width of the canvas a glyph is drawn on, in texels as tall as the texture's rows: 64, or for a
    slot `slot` IconMap units wide, as wide as that slot shows them (done() stretches it to 64)."""
    if slot is None:
        return 64
    return slot * HEIGHT.get(key, 64) / ICONMAP[key][1]


class Glyph:
    """One key's picture at SCALE, in texel units: 64 wide, or the canvas of a changed slot."""

    def __init__(self, key, slot=None):
        self.rows = HEIGHT.get(key, 64)
        self.stored = STORED.get(key, 64)
        self.width = canvas_width(key, slot)
        self.image = Image.new('RGBA', (round(self.width * SCALE), self.stored * SCALE), (0, 0, 0, 0))
        if self.stored > self.rows:  # the PS4 glyphs pad with opaque black
            ImageDraw.Draw(self.image).rectangle((0, self.rows * SCALE, self.image.width, self.stored * SCALE),
                                                 fill=(0, 0, 0, 255))
        self.draw = ImageDraw.Draw(self.image)

    def _flatten(self, contour, ox=0.0, oy=0.0, kx=SCALE, ky=SCALE):
        """Flattens a quadratic-bezier contour into polygon points in canvas pixel coordinates."""
        points, at = [], contour[-1] if not is_curve(contour[-1]) else contour[-1][2]
        for item in contour:
            if is_curve(item):  # quadratic: 12 straight steps for smooth curves at 4x
                (qx, qy), (ex, ey) = item[1], item[2]
                points += [(ox + ((1 - t) ** 2 * at[0] + 2 * (1 - t) * t * qx + t * t * ex) * kx,
                            oy + ((1 - t) ** 2 * at[1] + 2 * (1 - t) * t * qy + t * t * ey) * ky)
                           for t in (j / 12 for j in range(1, 13))]
                at = (ex, ey)
            else:
                points.append((ox + item[0] * kx, oy + item[1] * ky))
                at = item
        return points

    def _paste_gradient(self, mask, y0, y1, top_col, bot_col):
        """Composites a smooth vertical gradient between `top_col` and `bot_col` through `mask`."""
        W, H = self.image.size
        ys = np.clip((np.arange(H, dtype=np.float32) - y0 * SCALE) / max((y1 - y0) * SCALE, 1.0), 0.0, 1.0)
        t = np.asarray(top_col, dtype=np.float32)
        b = np.asarray(bot_col, dtype=np.float32)
        row_rgba = np.round(t[None, :] * (1.0 - ys[:, None]) + b[None, :] * ys[:, None]).astype(np.uint8)
        grad = Image.fromarray(np.broadcast_to(row_rgba[:, None, :], (H, W, 4)).copy(), 'RGBA')
        self.image.paste(grad, (0, 0), mask)

    def fill_contour(self, contour, colour):
        self.draw.polygon(self._flatten(contour), fill=colour)

    def fill_contour_grad(self, contour, y0, y1, top_col=CAP_TOP, bot_col=CAP_BOT):
        mask = Image.new('L', self.image.size, 0)
        ImageDraw.Draw(mask).polygon(self._flatten(contour), fill=255)
        self._paste_gradient(mask, y0, y1, top_col, bot_col)

    def bevel_disc(self, cx, cy, r, bevel=2.2, collar=1.0, contained=False):
        """A 3D beveled dark circular button matching the game's PS4 disc style (metallic lower
        bevel, subtle outer collar, satin-shaded matte charcoal face). When `contained` is True,
        the lower bevel stays inside the exact circle (cx, cy, r) so the silhouette is perfectly
        round."""
        s = SCALE
        if contained:
            # Outer silhouette is strictly circular at (cx, cy, r); cap sits slightly higher inside.
            self.draw.ellipse(((cx - r) * s, (cy - r) * s, (cx + r) * s, (cy + r) * s), fill=CAP_BEVEL)
            ccy, cr = cy - bevel * 0.5, r - bevel * 0.5
        else:
            self.draw.ellipse(((cx - r) * s, (cy + bevel - r) * s, (cx + r) * s, (cy + bevel + r) * s),
                              fill=CAP_BEVEL)
            ccy, cr = cy, r
        self.draw.ellipse(((cx - cr) * s, (ccy - cr) * s, (cx + cr) * s, (ccy + cr) * s), fill=CAP_COLLAR)
        fr = cr - collar
        mask = Image.new('L', self.image.size, 0)
        ImageDraw.Draw(mask).ellipse(((cx - fr) * s, (ccy - fr) * s, (cx + fr) * s, (ccy + fr) * s), fill=255)
        self._paste_gradient(mask, ccy - fr, ccy + fr, CAP_TOP, CAP_BOT)
        return ccy, fr

    def vector_text(self, label, cx, cy, max_w, max_h, colour=WHITE, prefix=''):
        """Draws `rnc_prompt_movies` vector text centred on (cx, cy), fitting within max_w x max_h,
        composited via an alpha mask so counters reveal the shaded button face underneath."""
        pieces, width = text_pieces(label, prefix)
        k = min(max_h / 1000.0, max_w / width) * SCALE
        ox = cx * SCALE - width * k / 2
        oy = cy * SCALE - 1000.0 * k / 2
        mask = Image.new('L', self.image.size, 0)
        md = ImageDraw.Draw(mask)
        for piece in pieces:
            for i, contour in enumerate(piece):
                md.polygon(self._flatten(contour, ox, oy, k, k), fill=255 if i == 0 else 0)
        self.image.paste(Image.new('RGBA', self.image.size, colour), (0, 0), mask)

    def bevel_box(self, x0, y0, x1, y1, radius, bevel=2.6, collar=1.1):
        """A 3D beveled dark key cap in (x0, y0, x1, y1) matching the game's PS4 cap style
        (metallic lower bevel, subtle outer collar, satin-shaded matte charcoal face). Returns the
        face's box."""
        s = SCALE
        self.draw.rounded_rectangle((x0 * s, (y0 + bevel) * s, x1 * s, y1 * s), radius * s, fill=CAP_BEVEL)
        self.draw.rounded_rectangle((x0 * s, y0 * s, x1 * s, (y1 - bevel) * s), radius * s, fill=CAP_COLLAR)
        fx0, fy0, fx1, fy1 = x0 + collar, y0 + collar, x1 - collar, y1 - bevel - collar * 0.5
        fr = max(radius - collar * 0.8, 1.0)
        mask = Image.new('L', self.image.size, 0)
        ImageDraw.Draw(mask).rounded_rectangle((fx0 * s, fy0 * s, fx1 * s, fy1 * s), fr * s, fill=255)
        self._paste_gradient(mask, fy0, fy1, CAP_TOP, CAP_BOT)
        return fx0, fy0, fx1, fy1

    def triangle(self, points, colour=WHITE):
        self.draw.polygon([(x * SCALE, y * SCALE) for x, y in points], fill=colour)

    def view(self, cx, cy, h):
        """Authentic Xbox View icon: back frame top-left, front frame overlapping bottom-right."""
        s = SCALE
        fw, fh = h * 0.72, h * 0.56
        dx, dy = h * 0.34, h * 0.30
        stroke = max(1.75, h * 0.115)
        r = max(1.6, h * 0.11)
        back = (cx - (fw + dx) / 2, cy - (fh + dy) / 2, cx - (fw + dx) / 2 + fw, cy - (fh + dy) / 2 + fh)
        front = (back[0] + dx, back[1] + dy, back[2] + dx, back[3] + dy)
        for x0, y0, x1, y1 in (back, front):
            self.draw.rounded_rectangle((x0 * s, y0 * s, x1 * s, y1 * s), r * s,
                                        fill=CAP_FACE, outline=WHITE, width=round(stroke * s))

    def menu(self, cx, cy, w, h):
        """Three bars (the Menu button's symbol) in a `w` x `h` texel box."""
        s, t = SCALE, max(h / 5.4, 1.55)
        for i in range(3):
            y = cy - h / 2 + t / 2 + i * (h - t) / 2
            self.draw.rounded_rectangle(((cx - w / 2) * s, (y - t / 2) * s, (cx + w / 2) * s, (y + t / 2) * s),
                                        t / 2 * s, fill=WHITE)

    def done(self):
        """The texture: 64 texels wide (a changed slot's canvas stretched to them) by the stored rows."""
        return self.image.resize((64, self.stored), Image.Resampling.LANCZOS)


# ---- the sets -----------------------------------------------------------------------------------
FACE = {15: ('A', MOVIE_SETS['xbox']['colour']['A']),
        16: ('X', MOVIE_SETS['xbox']['colour']['X']),
        17: ('Y', MOVIE_SETS['xbox']['colour']['Y']),
        18: ('B', MOVIE_SETS['xbox']['colour']['B'])}


def _xbox_dpad(g, key):
    """Unified Xbox cross D-pad inside the game's 3D beveled dark dish (keys 0..4: all, down, left,
    right, up)."""
    s = SCALE
    cx, cy = 31.5, 30.5
    ccy, _ = g.bevel_disc(cx, cy, 30.0, bevel=2.4, collar=1.0)
    # Subtle concave circular dish inside the disc.
    dish_r = 23.5
    g.draw.ellipse(((cx - dish_r) * s, (ccy - dish_r) * s, (cx + dish_r) * s, (ccy + dish_r) * s),
                   fill=(26, 23, 24, 255), outline=(54, 54, 56, 255), width=round(1.1 * s))
    # Unified cross (+) outline with soft rounded tips.
    arm_w, arm_l, tip_r = 6.2, 18.8, 2.6
    dark_pad = (16, 14, 15, 255)
    idle = (118, 120, 122, 255)
    lit = (238, 240, 242, 255)
    # Dark outer recess around the cross so it reads crisply on the dish.
    for pad, col in ((1.3, dark_pad), (0.0, idle)):
        w, l, r = arm_w + pad, arm_l + pad, tip_r + pad * 0.5
        g.draw.rounded_rectangle(((cx - l) * s, (ccy - w) * s, (cx + l) * s, (ccy + w) * s), r * s, fill=col)
        g.draw.rounded_rectangle(((cx - w) * s, (ccy - l) * s, (cx + w) * s, (ccy + l) * s), r * s, fill=col)
    # Highlight active arm with a 45-degree miter toward the center + directional rim triangle.
    if key in (1, 2, 3, 4):
        mask = Image.new('L', g.image.size, 0)
        md = ImageDraw.Draw(mask)
        if key in (1, 4):
            md.rounded_rectangle(((cx - arm_w) * s, (ccy - arm_l) * s, (cx + arm_w) * s, (ccy + arm_l) * s),
                                 tip_r * s, fill=255)
        else:
            md.rounded_rectangle(((cx - arm_l) * s, (ccy - arm_w) * s, (cx + arm_l) * s, (ccy + arm_w) * s),
                                 tip_r * s, fill=255)
        # Keep only the active direction's quadrant wedge from the center.
        wedge = Image.new('L', g.image.size, 0)
        wd = ImageDraw.Draw(wedge)
        m = 36
        if key == 1:    # down
            pts = [(cx, ccy), (cx - m, ccy + m), (cx + m, ccy + m)]
            tri = [(cx, ccy + 26.8), (cx - 4.4, ccy + 21.8), (cx + 4.4, ccy + 21.8)]
        elif key == 2:  # left
            pts = [(cx, ccy), (cx - m, ccy - m), (cx - m, ccy + m)]
            tri = [(cx - 26.8, ccy), (cx - 21.8, ccy - 4.4), (cx - 21.8, ccy + 4.4)]
        elif key == 3:  # right
            pts = [(cx, ccy), (cx + m, ccy - m), (cx + m, ccy + m)]
            tri = [(cx + 26.8, ccy), (cx + 21.8, ccy - 4.4), (cx + 21.8, ccy + 4.4)]
        else:           # up
            pts = [(cx, ccy), (cx - m, ccy - m), (cx + m, ccy - m)]
            tri = [(cx, ccy - 26.8), (cx - 4.4, ccy - 21.8), (cx + 4.4, ccy - 21.8)]
        wd.polygon([(x * s, y * s) for x, y in pts], fill=255)
        active = Image.fromarray(np.minimum(np.asarray(mask), np.asarray(wedge)), 'L')
        g.image.paste(Image.new('RGBA', g.image.size, lit), (0, 0), active)
        g.triangle(tri, colour=lit)
    # Subtle concave center hub dimple on the neutral cross.
    if key == 0:
        hub_r = 3.8
        g.draw.ellipse(((cx - hub_r) * s, (ccy - hub_r) * s, (cx + hub_r) * s, (ccy + hub_r) * s),
                       fill=(90, 92, 94, 255))


def _xbox_shoulder(g, key):
    """3D beveled Xbox bumper (LB/RB, keys 5/7) or trigger (LT/RT, keys 6/8) matching the game's
    PS4 cap material and the menu movies' silhouettes."""
    is_trigger = key in (6, 8)
    right = key in (7, 8)
    contour = trigger_contour if is_trigger else bumper_contour
    if is_trigger:
        x0, y0, x1, y1 = 5.5, 1.0, 58.5, 38.5
    else:
        x0, y0, x1, y1 = 1.5, 4.0, 62.5, 35.5
    depth, border = 2.5, 1.1
    g.fill_contour(contour(x0, y0 + depth, x1, y1, right), CAP_BEVEL)
    g.fill_contour(contour(x0, y0, x1, y1 - depth, right), CAP_COLLAR)
    fx0, fy0, fx1, fy1 = x0 + border, y0 + border, x1 - border, y1 - depth - border * 0.5
    g.fill_contour_grad(contour(fx0, fy0, fx1, fy1, right), fy0, fy1)
    label = ('LB', 'LT', 'RB', 'RT')[key - 5]
    nudge = (-0.03 if right else 0.03) * (fx1 - fx0)
    cx = (fx0 + fx1) / 2 + nudge
    cy = (fy0 + fy1) / 2 + (fy1 - fy0) * (0.04 if is_trigger else 0.01)
    g.vector_text(label, cx, cy, (fx1 - fx0) * 0.68, 16.5 if is_trigger else 15.5, colour=WHITE, prefix='xb_')


def _xbox_stick(g, key):
    """3D foreshortened thumbstick (LS/RS, keys 9/11) matching the game's PS4 L/R stick anatomy."""
    s = SCALE
    cx = 31.5
    # Stem peeking out below the thumbstick head.
    g.draw.ellipse(((cx - 12.6) * s, 44.5 * s, (cx + 12.6) * s, 59.8 * s), fill=(100, 102, 104, 255))
    g.draw.ellipse(((cx - 12.6) * s, 43.2 * s, (cx + 12.6) * s, 58.3 * s), fill=CAP_FACE)
    # 3D rubber skirt / underside of the tilted thumbstick head.
    g.draw.ellipse(((cx - 27.4) * s, 6.4 * s, (cx + 27.4) * s, 53.0 * s), fill=(96, 98, 100, 255))
    g.draw.ellipse(((cx - 27.4) * s, 4.8 * s, (cx + 27.4) * s, 51.4 * s), fill=(31, 28, 29, 255))
    # Foreshortened elliptical thumbstick top with crisp light-silver rim (matches PS4 L/R).
    cy, rx, ry = 26.2, 25.4, 22.0
    g.draw.ellipse(((cx - rx) * s, (cy - ry) * s, (cx + rx) * s, (cy + ry) * s),
                   fill=CAP_FACE, outline=(202, 204, 206, 255), width=round(1.35 * s))
    # Concave recessed inner dish.
    irx, iry = 18.8, 16.0
    mask = Image.new('L', g.image.size, 0)
    ImageDraw.Draw(mask).ellipse(((cx - irx) * s, (cy - iry) * s, (cx + irx) * s, (cy + iry) * s), fill=255)
    g._paste_gradient(mask, cy - iry, cy + iry, (24, 22, 23, 255), (37, 34, 35, 255))
    g.draw.ellipse(((cx - irx) * s, (cy - iry) * s, (cx + irx) * s, (cy + iry) * s),
                   outline=(102, 104, 106, 255), width=round(1.3 * s))
    g.vector_text(('LS', 'RS')[key == 11], cx, cy + 0.3, 22.5, 14.0, colour=WHITE, prefix='xb_')


def xbox(key):
    g = Glyph(key, SLOT_WIDTH['xbox'].get(key))
    if key in (0, 1, 2, 3, 4):  # d-pad: all, down, left, right, up
        _xbox_dpad(g, key)
    elif key in FACE:  # Cross Square Triangle Circle -> A X Y B, by position
        letter, colour = FACE[key]
        ccy, _ = g.bevel_disc(31.0, 30.0, 26.0, bevel=2.3, collar=1.0)
        size = 52 * LETTER_HEIGHT
        dy = {'A': -0.03, 'Y': 0.02}.get(letter, 0.0) * size
        g.vector_text('face_' + letter, 31.0, ccy + dy, size * 2, size, colour=colour + (255,))
    elif key in (5, 6, 7, 8):  # L1 L2 R1 R2 -> LB LT RB RT
        _xbox_shoulder(g, key)
    elif key in (9, 11):  # L3 R3 -> LS RS, as a 3D tilted thumbstick matching L/R
        _xbox_stick(g, key)
    elif key == 14:  # OPTIONS -> Menu: three bars on a round 3D button in a square slot
        ccy, _ = g.bevel_disc(g.width / 2, 12.0, 11.2, bevel=1.3, collar=0.8, contained=True)
        g.menu(g.width / 2, ccy, 10.2, 7.6)
    elif key in (13, 20):  # touchpad -> View: two overlapping frames on a round 3D button
        top, bottom = (12, 50) if key == 13 else (1, 38)
        r = (bottom - top) / 2
        ccy, _ = g.bevel_disc(32.0, top + r, r, bevel=2.0, collar=1.0, contained=True)
        g.view(32.0, ccy, r * 0.92)
    else:
        return None  # stick moves (L, R) and stick-up hint: the game's glyphs match Xbox pads too
    return g.done()


def keycap(g, label, top=3.0, bottom=60.5, max_w=42.0, max_h=25.0):
    fx0, fy0, fx1, fy1 = g.bevel_box(3.0, top, 60.0, bottom, radius=8.5, bevel=2.8, collar=1.1)
    g.vector_text(label, (fx0 + fx1) / 2, (fy0 + fy1) / 2, max_w, max_h, colour=WHITE)


def keyboard(key):
    """Labels of runtime_pad.c's default key_map, in the game's 3D beveled keycap style."""
    g = Glyph(key, SLOT_WIDTH['keyboard'].get(key))
    if key in (0, 1, 2, 3, 4):  # d-pad: all, down, left, right, up -> 1-4, 3, 4, 2, 1
        label = ('1-4', '3', '4', '2', '1')[key]
        keycap(g, label, max_w=43.0 if key == 0 else 36.0, max_h=20.0 if key == 0 else 26.0)
    elif key in (5, 7):  # L1 R1 -> Shift, C
        fx0, fy0, fx1, fy1 = g.bevel_box(1.5, 1.0, 62.5, 39.0, radius=7.5, bevel=2.6, collar=1.1)
        g.vector_text(('SHIFT', 'C')[key == 7], (fx0 + fx1) / 2, (fy0 + fy1) / 2,
                      47.0 if key == 5 else 34.0, 14.5 if key == 5 else 18.0, colour=WHITE)
    elif key in (6, 8):  # L2 R2 -> right / left mouse button
        fx0, fy0, fx1, fy1 = g.bevel_box(1.5, 1.0, 62.5, 39.0, radius=7.5, bevel=2.6, collar=1.1)
        g.vector_text('mouse_right' if key == 6 else 'mouse_left',
                      (fx0 + fx1) / 2, (fy0 + fy1) / 2, 36.0, 27.0, colour=WHITE)
    elif key in (9, 11):  # L3 R3 -> Z, V
        keycap(g, ('Z', 'V')[key == 11], max_h=26.0)
    elif key == 10:  # left stick -> WASD in an inverted-T layout inside the keycap
        fx0, fy0, fx1, fy1 = g.bevel_box(3.0, 3.0, 60.0, 60.5, radius=8.5, bevel=2.8, collar=1.1)
        cx, cy = (fx0 + fx1) / 2, (fy0 + fy1) / 2
        g.vector_text('W', cx, cy - 10.5, 22.0, 14.5, colour=WHITE)
        g.vector_text('ASD', cx, cy + 10.5, 44.0, 14.5, colour=WHITE)
    elif key == 12:  # right stick -> mouse look (sculpted mouse with directional ticks)
        fx0, fy0, fx1, fy1 = g.bevel_box(3.0, 3.0, 60.0, 60.5, radius=8.5, bevel=2.8, collar=1.1)
        cx, cy = (fx0 + fx1) / 2, (fy0 + fy1) / 2
        g.vector_text('mouse_none', cx, cy, 24.0, 32.0, colour=WHITE)
        tick = (195, 198, 202, 255)
        g.triangle([(cx - 21.5, cy), (cx - 15.8, cy - 3.8), (cx - 15.8, cy + 3.8)], colour=tick)
        g.triangle([(cx + 21.5, cy), (cx + 15.8, cy - 3.8), (cx + 15.8, cy + 3.8)], colour=tick)
        g.triangle([(cx, cy - 23.0), (cx - 3.8, cy - 18.6), (cx + 3.8, cy - 18.6)], colour=tick)
        g.triangle([(cx, cy + 23.0), (cx - 3.8, cy + 18.6), (cx + 3.8, cy + 18.6)], colour=tick)
    elif key == 14:  # OPTIONS -> Esc, a 3D key cap about 3:2 in its narrowed slot
        fx0, fy0, fx1, fy1 = g.bevel_box(1.0, 0.8, g.width - 1.0, 23.0, radius=5.2, bevel=1.8, collar=0.9)
        g.vector_text('ESC', (fx0 + fx1) / 2, (fy0 + fy1) / 2, g.width - 10.0, 11.5, colour=WHITE)
    elif key in (13, 20):  # touchpad -> Tab
        top, bottom = (12.0, 50.0) if key == 13 else (1.0, 38.5)
        fx0, fy0, fx1, fy1 = g.bevel_box(1.5, top, 62.5, bottom, radius=7.5, bevel=2.6, collar=1.1)
        g.vector_text('TAB', (fx0 + fx1) / 2, (fy0 + fy1) / 2, 42.0, 16.0, colour=WHITE)
    elif key == 15:  # Cross -> Space (word + subtle spacebar bracket, matching the menu movies)
        fx0, fy0, fx1, fy1 = g.bevel_box(3.0, 3.0, 60.0, 60.5, radius=8.5, bevel=2.8, collar=1.1)
        cx, cy = (fx0 + fx1) / 2, (fy0 + fy1) / 2
        g.vector_text('SPACE', cx, cy - 5.2, 44.0, 12.2, colour=WHITE)
        s = SCALE
        bw, bh, bt, by = 13.5, 4.2, 1.9, cy + 11.2
        pts = [(cx - bw, by - bh), (cx - bw + bt, by - bh), (cx - bw + bt, by - bt),
               (cx + bw - bt, by - bt), (cx + bw - bt, by - bh), (cx + bw, by - bh),
               (cx + bw, by), (cx - bw, by)]
        g.draw.polygon([(x * s, y * s) for x, y in pts], fill=WHITE)
    elif key in (16, 17, 18):  # Square Triangle Circle -> F, E, Q
        keycap(g, ('F', 'E', 'Q')[key - 16], max_h=26.0)
    elif key == 19:  # left stick up -> W, with a crisp arrow above
        g.triangle([(31.5, 1.0), (19.5, 13.5), (43.5, 13.5)], colour=WHITE)
        fx0, fy0, fx1, fy1 = g.bevel_box(8.5, 16.5, 54.5, 61.5, radius=8.0, bevel=2.6, collar=1.0)
        g.vector_text('W', (fx0 + fx1) / 2, (fy0 + fy1) / 2, 31.0, 20.5, colour=WHITE)
    return g.done()


SETS = {'xbox': xbox, 'keyboard': keyboard}


# ---- BC7 mode 6 and the PS4 tiling -------------------------------------------------------------
def encode_block(px):
    """16 RGBA texels (16x4 uint8) -> 16 bytes of BC7: mode 6 or mode 5, whichever is closer."""
    err6, block6 = encode_mode6(px)
    if err6 == 0:
        return block6
    err5, block5 = encode_mode5(px)
    return block5 if err5 < err6 else block6


def encode_mode5(px):
    """16 RGBA texels -> (squared error, BC7 mode 5): one RGB line (7-bit endpoints) and a separate
    alpha line (8-bit), 2-bit indices each, no rotation. Holds what mode 6's single RGBA line cannot:
    a block mixing transparent texels with dark and light opaque ones (a rim between the background
    and a dark cap)."""
    rgb, alpha = px[:, :3].astype(np.float64), px[:, 3].astype(int)
    mean = rgb.mean(0)
    centred = rgb - mean
    axis = np.linalg.svd(centred, full_matrices=False)[2][0] if np.abs(centred).max() > 0 else np.ones(3)
    t = centred @ axis
    q = [np.clip(np.round(np.clip(mean + v * axis, 0, 255) / 2), 0, 127).astype(int) for v in (t.min(), t.max())]
    e8 = [(c << 1) | (c >> 6) for c in q]
    w = np.array([0, 21, 43, 64])
    palette = ((64 - w[:, None]) * e8[0] + w[:, None] * e8[1] + 32) >> 6
    err = ((px[:, None, :3].astype(int) - palette[None]) ** 2).sum(2)
    cidx = err.argmin(1)
    total = int(err[np.arange(16), cidx].sum())
    a = [int(alpha.min()), int(alpha.max())]
    apal = ((64 - w) * a[0] + w * a[1] + 32) >> 6
    aerr = (alpha[:, None] - apal[None]) ** 2
    aidx = aerr.argmin(1)
    total += int(aerr[np.arange(16), aidx].sum())
    if cidx[0] >= 2:  # each anchor index has an implicit 0 top bit: swap that line's endpoints
        q, cidx = q[::-1], 3 - cidx
    if aidx[0] >= 2:
        a, aidx = a[::-1], 3 - aidx
    bits, pos = 0, 0

    def put(value, n):
        nonlocal bits, pos
        bits |= (int(value) & ((1 << n) - 1)) << pos
        pos += n
    put(1 << 5, 6)  # mode 5
    put(0, 2)  # no channel rotation
    for c in range(3):
        put(q[0][c], 7)
        put(q[1][c], 7)
    put(a[0], 8)
    put(a[1], 8)
    for indices in (cidx, aidx):
        put(indices[0], 1)
        for i in indices[1:]:
            put(i, 2)
    assert pos == 128
    return total, bits.to_bytes(16, 'little')


def encode_mode6(px):
    """16 RGBA texels (16x4 uint8) -> (squared error, 16 bytes of BC7 mode 6)."""
    p = px.astype(np.float64)
    mean = p.mean(0)
    centred = p - mean
    axis = np.linalg.svd(centred, full_matrices=False)[2][0] if np.abs(centred).max() > 0 else np.array([1, 1, 1, 1.])
    t = centred @ axis
    ends = [np.clip(mean + t.min() * axis, 0, 255), np.clip(mean + t.max() * axis, 0, 255)]
    best = None
    for p0 in (0, 1):
        for p1 in (0, 1):
            q = [np.clip(np.round((e - pb) / 2), 0, 127).astype(int) for e, pb in zip(ends, (p0, p1))]
            e8 = [qq * 2 + pb for qq, pb in zip(q, (p0, p1))]
            palette = ((64 - WEIGHTS[:, None]) * e8[0] + WEIGHTS[:, None] * e8[1] + 32) >> 6
            err = ((px[:, None, :].astype(int) - palette[None]) ** 2).sum(2)
            idx = err.argmin(1)
            total = err[np.arange(16), idx].sum()
            if best is None or total < best[0]:
                best = (total, q, (p0, p1), idx)
    assert best is not None
    _, q, pbits, idx = best
    if idx[0] >= 8:  # the anchor's index has an implicit 0 top bit: swap the endpoints
        q, pbits, idx = q[::-1], pbits[::-1], 15 - idx
    bits, pos = 0, 0

    def put(value, n):
        nonlocal bits, pos
        bits |= (int(value) & ((1 << n) - 1)) << pos
        pos += n
    put(1 << 6, 7)  # mode 6
    for c in range(4):
        put(q[0][c], 7)
        put(q[1][c], 7)
    put(pbits[0], 1)
    put(pbits[1], 1)
    put(idx[0], 3)
    for i in idx[1:]:
        put(i, 4)
    assert pos == 128
    return int(best[0]), bits.to_bytes(16, 'little')


def morton(t):
    x = y = 0
    for bit in range(3):
        x |= ((t >> (2 * bit)) & 1) << bit
        y |= ((t >> (2 * bit + 1)) & 1) << bit
    return x, y


def encode(image):
    """RGBA image (64 wide, height a multiple of 32) -> tiled BC7 texture data."""
    a = np.asarray(image.convert('RGBA'))
    bw, bh = a.shape[1] // 4, a.shape[0] // 4
    blocks = [[encode_block(a[by * 4:by * 4 + 4, bx * 4:bx * 4 + 4].reshape(16, 4)) for bx in range(bw)]
              for by in range(bh)]
    out = bytearray()
    for ty in range(bh // 8):
        for tx in range(bw // 8):
            for t in range(64):
                mx, my = morton(t)
                out += blocks[ty * 8 + my][tx * 8 + mx]
    return bytes(out)


def main():
    for name, make in SETS.items():
        folder = OUT / name
        folder.mkdir(parents=True, exist_ok=True)
        for old in folder.glob('key_*.bc7'):
            old.unlink()
        sheet = Image.new('RGBA', (64 * 7, 64 * 3), (90, 90, 90, 255))
        for key in range(21):
            image = make(key)
            if image is None:
                continue
            (folder / f'key_{key}.bc7').write_bytes(encode(image))
            sheet.alpha_composite(image, ((key % 7) * 64, (key // 7) * 64))
        sheet.resize((sheet.width * 2, sheet.height * 2), Image.Resampling.NEAREST).save(OUT / f'{name}.png')
        print(f'{name}: {len(list(folder.glob("key_*.bc7")))} glyphs')


if __name__ == '__main__':
    main()
