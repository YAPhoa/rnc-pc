"""Button prompt textures (tools/encode_prompts.py, assets/prompts): BTN_START's slot widths agree
with the runner's (src/runtime_prompts.c slot_width); the checked-in key_14 of the Xbox and keyboard
sets, decoded (Pillow's BC7 decoder) and scaled into its slot as the text scales it, comes out in
proportion: the Menu button round and centred, the Esc key cap centred, both spread over the
texture's 64 columns; and with the dump (RNC_GAME_DIR), IconMap gives BTN_START the 64 x 21 slot the
encoder draws for."""
from paths import ROOT
import io
import os
import re
import struct
import sys
import unittest
from pathlib import Path

try:
    import numpy as np
    from PIL import Image
except ImportError:  # the glyph checks need them, as the encoder does
    np = Image = None

GAME = Path(os.environ['RNC_GAME_DIR']) if os.environ.get('RNC_GAME_DIR') else None
if str(ROOT / 'tools') not in sys.path:
    sys.path.insert(0, str(ROOT / 'tools'))


def morton(t):
    x = y = 0
    for bit in range(3):
        x |= ((t >> (2 * bit)) & 1) << bit
        y |= ((t >> (2 * bit + 1)) & 1) << bit
    return x, y


def decode(data):
    """Texture data as it lands in guest memory (64 wide, tiled BC7) -> RGBA array."""
    bw, bh = 16, len(data) // 16 // 16
    blocks = {}
    i = 0
    for ty in range(bh // 8):
        for tx in range(bw // 8):
            for t in range(64):
                mx, my = morton(t)
                blocks[(tx * 8 + mx, ty * 8 + my)] = data[i * 16:i * 16 + 16]
                i += 1
    linear = b''.join(blocks[(x, y)] for y in range(bh) for x in range(bw))
    w, h = 64, bh * 4
    header = struct.pack('<4sIIIIIII44xIIIIIIIIIIIII', b'DDS ', 124, 0x1007 | 0x80000, h, w, len(linear), 0, 1,
                         32, 4, 0x30315844, 0, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0)
    dx10 = struct.pack('<IIIII', 98, 3, 0, 1, 0)  # BC7_UNORM, 2D
    return np.asarray(Image.open(io.BytesIO(header + dx10 + linear)).convert('RGBA'))


def in_slot(data, rows, slot, height, scale=8):
    """Opaque box (x0, x1, y0, y1, in IconMap units) of a glyph whose `rows` texture rows the text
    scales into a `slot` x `height` box."""
    image = Image.fromarray(decode(data)[:rows], 'RGBA').resize((slot * scale, height * scale),
                                                                Image.Resampling.BICUBIC)
    ys, xs = np.nonzero(np.asarray(image)[:, :, 3] > 128)
    return xs.min() / scale, (xs.max() + 1) / scale, ys.min() / scale, (ys.max() + 1) / scale


class SlotWidthTests(unittest.TestCase):
    @unittest.skipUnless(np is not None, 'needs numpy and Pillow (encode_prompts imports them)')
    def test_runner_agrees(self):
        source = (ROOT / 'src' / 'runtime_prompts.c').read_text(encoding='utf-8')
        m = re.search(r'slot_width\[BUTTON_ICONS_SETS\]=\{(\d+),(\d+),(\d+)\}', source)
        self.assertTrue(m)
        ps4, xbox, keyboard = map(int, m.groups())
        import encode_prompts as E
        self.assertEqual(ps4, 0)  # the game's own
        self.assertEqual({'xbox': {14: xbox}, 'keyboard': {14: keyboard}}, E.SLOT_WIDTH)

    @unittest.skipUnless(np is not None, 'needs numpy and Pillow')
    def test_canvas(self):
        import encode_prompts as E
        self.assertEqual(E.canvas_width(14, None), 64)
        self.assertEqual(E.canvas_width(14, 21), 24)  # a square slot: 24 rows, 24 columns
        self.assertAlmostEqual(E.canvas_width(14, 32), 32 * 24 / 21)


@unittest.skipUnless(np is not None, 'needs numpy and Pillow')
class GlyphTests(unittest.TestCase):
    def glyph(self, name):
        data = (ROOT / 'assets' / 'prompts' / name / 'key_14.bc7').read_bytes()
        self.assertEqual(len(data), 2048)  # 64 x 32 stored
        return data

    def test_menu_round(self):
        import encode_prompts as E
        slot, height = E.SLOT_WIDTH['xbox'][14], E.ICONMAP[14][1]
        x0, x1, y0, y1 = in_slot(self.glyph('xbox'), E.HEIGHT[14], slot, height)
        self.assertLess(abs((x1 - x0) - (y1 - y0)), 0.75, (x0, x1, y0, y1))  # round
        self.assertLess(abs(x0 - (slot - x1)), 0.5)  # centred
        self.assertGreater(x1 - x0, slot * 0.85)  # fills the slot: no gap beside it
        # Drawn stretched over the texture: the round button spans nearly all 64 columns.
        opaque = np.nonzero(decode(self.glyph('xbox'))[:E.HEIGHT[14], :, 3].max(0) > 128)[0]
        self.assertGreaterEqual(opaque.max() - opaque.min() + 1, 56)

    def test_esc_cap(self):
        import encode_prompts as E
        slot, height = E.SLOT_WIDTH['keyboard'][14], E.ICONMAP[14][1]
        x0, x1, y0, y1 = in_slot(self.glyph('keyboard'), E.HEIGHT[14], slot, height)
        self.assertLess(abs(x0 - (slot - x1)), 0.5)
        self.assertGreater(x1 - x0, slot * 0.9)
        self.assertTrue(1.4 < (x1 - x0) / (y1 - y0) < 1.8)  # a key cap about 3:2


@unittest.skipUnless(GAME and (GAME / 'asset_archive' / 'toc').is_file(), 'needs the game dump (RNC_GAME_DIR)')
class IconMapTests(unittest.TestCase):
    def test_btn_start_slot(self):
        """configs\\uiconfig\\iconmap.config: each mapping's small values follow its name (padded to 4
        bytes), one signed byte per field in name order: Height, MaxHeight, MinHeight[, Vspace], Width."""
        from rnc_game import Assets, GameFiles
        from prompts import lz4_block_decompress
        import encode_prompts as E
        entry = Assets(GameFiles(GAME)).read('configs\\uiconfig\\iconmap.config')
        built = lz4_block_decompress(entry[0x24:], sum(struct.unpack_from('<2I', entry, 4)))
        at = built.index(b'BTN_START\0')
        values = struct.unpack_from('<5b', built, (at + 10 + 3) & ~3)
        self.assertEqual(values, (21, 25, 21, -5, 64))
        self.assertEqual(E.ICONMAP[14], (values[4], values[0]))


if __name__ == '__main__':
    unittest.main()
