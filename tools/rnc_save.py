#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Reads and changes Ratchet & Clank (PS4, CUSA01047) campaign saves (rcps4.save).

    python tools/rnc_save.py dump SAVE                  # fields, inventory
    python tools/rnc_save.py levels                     # level ids (LevelEnum)
    python tools/rnc_save.py checkpoints LEVEL          # a level's checkpoints (needs the dump)
    python tools/rnc_save.py write SAVE OUT [--level L] [--checkpoint 0|keep|NAME|INDEX] [--unlock-all]
                     [--bolts N] [--raritanium N] [--visit-all]
                     [--all-weapons] [--weapon-level N] [--ammo N] [--all-gadgets] [--preorder]
  e.g. write rcps4.save out.save --level Rilgar --checkpoint RIL_1_04 --all-weapons --all-gadgets
  (every weapon at level 5 in the weapon wheel, full ammo, all gadgets incl. Box Breaker)

The save is savedata/1/CUSA01047/rcps4/rcps4.save in the save folder (rcps4.save.backup is the one
before it; rcps4_userprefs.save holds the options). Write to another file, close the game, then copy it
over rcps4.save. Checkpoint names and ids come from the level files of the decrypted dump: set
RNC_GAME_DIR or pass --game DIR (base game folder, the one with asset_archive/). Standard library only.

Format (game 1.00 and 1.09 write the same file):
  DAT1 container: '1TAD', u32 version (1, checked against the save manager), u32 file size,
  u32 section count, then {u32 name hash, u32 offset, u32 size} per section (sorted by hash),
  then a string table (field names of serialized nodes), then the sections.
  Name hash = CRC-32 table (poly 0xEDB88320) with init 0xEDB88320 and no final xor.
  No checksum: the save manager can append a CRC-64 (ECMA, seed 0xC96C5795D7870F42) but the game
  turns that off at init (1.00 0x33896c / 1.09 0x31bda4 `mov byte [mgr+0x96c],0`), so edited saves
  load as they are.
"""
import argparse, csv, os, re, struct, sys

POLY = 0xEDB88320
_T = []
for _i in range(256):
    _c = _i
    for _ in range(8):
        _c = (_c >> 1) ^ (POLY if _c & 1 else 0)
    _T.append(_c)


def name_hash(s):
    """Insomniac name hash: CRC-32 table, init 0xEDB88320, no final xor."""
    c = POLY
    for x in s.encode():
        c = _T[(c ^ x) & 0xff] ^ (c >> 8)
    return c


# LevelEnum (eboot 1.00 descriptor 0x3ba6768): value = index; kNone = 0.
LEVELS = ['None', 'Veldin', 'PreQuartu', 'Novalis', 'Aridia', 'Metropolis', 'Rilgar', 'Nebula', 'Gaspar',
          'Batalia', 'Quartu', 'Pokitaru', 'DeplanetizerExterior', 'Phoenix', 'Deplanetizer', 'Kalebo',
          'DeplanetizerUmbris', 'DeplanetizerNefarious', 'Museum']
SHORT = ['NONE', 'VEL', 'PQU', 'NOV', 'ARI', 'MET', 'RIL', 'NEB', 'GAS', 'BAT', 'QUA', 'POK', 'DPX', 'PHO',
         'DEP', 'KAL', 'DPU', 'DPN', 'IGM']
PLANET = {'Metropolis': 'Kerwan (Aleero City)', 'Nebula': 'Nebula G34', 'Kalebo': 'Kalebo III',
          'Phoenix': 'Phoenix (Clank)', 'Museum': 'Insomniac Museum', 'PreQuartu': '(role unknown)'}

SECTION_NAMES = ['Checkpoint', 'RCPS4MacroSystem', 'HeroSystem', 'WeaponUpgradeSystem', 'CardTradingSystem',
                 'ActorSaveSystem', 'XPSystem', 'EmergentVOSystem', 'UserPrefs'] + \
                ['MissionSaveLvl%02d' % i for i in range(len(LEVELS))]
SECTIONS = {name_hash(n): n for n in SECTION_NAMES}

NODE_MAGIC = 0x07201969
# serialized field type (top byte of the field word) -> (struct code, size)
SCALAR = {0x0: ('B', 1), 0x2: ('I', 4), 0x3: ('Q', 8), 0x6: ('i', 4), 0x8: ('f', 4), 0x9: ('d', 8),
          0xb: ('I', 4), 0xf: ('?', 1)}
# element counts of array fields (from the game's reflection tables, e.g. 1.00 0x3a81890)
ARRAY_COUNT = {name_hash(n): c for n, c in [('LevelBolts', 18), ('LevelGoldBolts', 18), ('LevelRaritanium', 18),
                                            ('LevelExp', 18), ('LevelWeaponExp', 18), ('Cards', 128)]}


class Save:
    def __init__(self, data):
        self.d = bytearray(data)
        magic, self.version, size, n = struct.unpack_from('<4sIII', self.d, 0)
        if magic != b'1TAD':
            raise ValueError('not a DAT1 save')
        if size != len(self.d):
            raise ValueError('size field %d != file size %d' % (size, len(self.d)))
        self.sections = {}
        for i in range(n):
            h, o, s = struct.unpack_from('<III', self.d, 16 + 12 * i)
            self.sections[SECTIONS.get(h, '%08x' % h)] = (o, s)

    def cstr(self, o):
        return self.d[o:self.d.index(0, o)].decode()

    # --- serialized nodes (0x07201969) -----------------------------------------------------------
    def node(self, o):
        """Parse the node at o: {u32 0, u32 magic, u32 count, u32 size} + count {u32 hash, u32 type}
        + count u32 name offsets (into the file's string table) + packed field data.
        Returns (fields, end); each field = dict(name, hash, type, off, count, value)."""
        _, magic, n, size = struct.unpack_from('<IIII', self.d, o)
        if magic != NODE_MAGIC:
            raise ValueError('no node at 0x%x' % o)
        end = o + 16 + size
        ents = [struct.unpack_from('<II', self.d, o + 16 + 8 * i) for i in range(n)]
        p = o + 16 + 8 * n
        names = struct.unpack_from('<%dI' % n, self.d, p)
        p += 4 * n
        fields = []
        for (h, t), no in zip(ents, names):
            kind, flags = t >> 24, t & 0xffffff
            cnt = ARRAY_COUNT.get(h, 1) if flags & 0x20 or kind == 0xd and flags & 0x800 else 1
            f = dict(name=self.cstr(no), hash=h, type=kind, flags=flags, off=p, count=cnt)
            if kind == 0xd:
                f['value'] = []
                for _ in range(cnt):
                    sub, p = self.node(p)
                    f['value'].append(sub)
                if cnt == 1:
                    f['value'] = f['value'][0]
            else:
                code, sz = SCALAR[kind]
                vals = struct.unpack_from('<%d%s' % (cnt, code), self.d, p)
                f['value'] = vals[0] if cnt == 1 else list(vals)
                p += sz * cnt
            fields.append(f)
        if p > end:
            raise ValueError('node at 0x%x overruns (0x%x > 0x%x)' % (o, p, end))
        return fields, end

    def checkpoint(self):
        """Checkpoint section = CampaignSave node {CurrentLevel, CurrentCheckpoint, CurrentCheckpointId}
        then RCPS4CampaignSave node (the 'Save' struct: bolts, XP, per-level stats, cards...)."""
        o, s = self.sections['Checkpoint']
        hdr, p = self.node(o)
        body, p = self.node(p)
        return {f['name']: f for f in hdr}, {f['name']: f for f in body}

    def put(self, f, value, index=None):
        code, sz = SCALAR[f['type']]
        off = f['off'] + (sz * index if index is not None else 0)
        struct.pack_into('<' + code, self.d, off, value)

    # --- RCPS4MacroSystem (fixed layout, writer 1.00 0x4ed100 / reader 0x4ed3a0) ------------------
    MACRO = [('current_level', 0, 'I'), ('unlocked_mask', 4, 'I'), ('visited_mask', 8, 'I'),
             ('arr58', 12, '10s'), ('arr62', 22, '10s'), ('arr6c', 32, '15s'), ('b30', 47, 'B'),
             ('bdd', 48, '4s'), ('unlock_order', 52, '19s'), ('arr8e', 71, '79s')]

    def replace_section(self, name, data):
        """Swap a section's bytes and re-pack every section (file order kept, 16-byte aligned)."""
        n = struct.unpack_from('<I', self.d, 12)[0]
        hdr = [list(struct.unpack_from('<III', self.d, 16 + 12 * i)) for i in range(n)]
        key = next(h for h in hdr if SECTIONS.get(h[0]) == name)
        blobs = {h[0]: bytes(self.d[h[1]:h[1] + h[2]]) for h in hdr}
        blobs[key[0]] = bytes(data)
        order = sorted(hdr, key=lambda h: h[1])
        out = bytearray(self.d[:order[0][1]])
        for h in order:
            out += b'\0' * (-len(out) % 16)
            h[1], h[2] = len(out), len(blobs[h[0]])
            out += blobs[h[0]]
        for i, h in enumerate(hdr):
            struct.pack_into('<III', out, 16 + 12 * i, *h)
        struct.pack_into('<I', out, 8, len(out))
        self.d = out
        self.sections = {SECTIONS.get(h[0], '%08x' % h[0]): (h[1], h[2]) for h in hdr}

    def macro(self):
        o, s = self.sections['RCPS4MacroSystem']
        out = {}
        for k, off, code in self.MACRO:
            out[k] = struct.unpack_from('<' + code, self.d, o + off)[0]
        return out

    def macro_put(self, key, value):
        o, s = self.sections['RCPS4MacroSystem']
        for k, off, code in self.MACRO:
            if k == key:
                struct.pack_into('<' + code, self.d, o + off, value)
                return
        raise KeyError(key)


# --- HeroSystem inventory (weapons, gadgets) ---------------------------------------------------------
# Item asset ids = CRC-64/ECMA (seed 0xC96C5795D7870F42, no xor) of the lowercase '/' config path, >> 2,
# top bit set. Table from configs/inventory/inv_dpadquickselectlist.config (the 16 quick-select
# weapons, in its slot order), inv_mastergadgetlist.config and each *_Weapon.config LevelList
# (XPRequired per level: 1-5 normal, 6-10 Omega) / AmmoList (MaxAmmo at level 1).
# (name, asset id, kind, UIDisplayObject, display name, max ammo, XP per level)
WEAPONS = [
    ('FusionGrenade', 0xa74236af892d1b3e, 'Fusion Grenade', 10, [0, 1536, 5351, 11102, 18634, 18635, 19276, 29858, 45812, 66706]),
    ('PredatorLauncher', 0x8034ef9f017cd311, 'Predator Launcher', 20, [0, 2133, 7429, 15413, 25870, 25871, 27172, 42785, 66325, 97153]),
    ('Bouncer', 0x81fa2b260e7d7fcd, 'Bouncer', 5, [0, 1753, 6104, 12665, 21257, 21258, 25538, 36162, 52180, 73157]),
    ('GloveOfDoom', 0xa6ce79f243ee4a69, 'Glove of Doom', 5, [0, 2501, 8709, 18070, 30329, 30330, 32994, 57478, 94394, 142737]),
    ('Blaster', 0xa348b82e699e1784, 'Combuster', 40, [0, 1536, 5351, 11102, 18634, 18635, 19276, 29858, 45812, 66706]),
    ('PlasmaStriker', 0xba5b6153256c7d58, 'Plasma Striker', 12, [0, 2221, 7736, 16050, 26938, 26939, 28575, 45761, 71672, 105604]),
    ('Zurkon', 0xab89b400b3149799, 'Mr. Zurkon', 5, [0, 1933, 6731, 13966, 23440, 23441, 24208, 37204, 56798, 82458]),
    ('Sheepinator', 0xba3b8c1f25cac5f0, 'Sheepinator', 0, [0, 2556, 8901, 18467, 30995, 30996, 35592, 62019, 101862, 154041]),
    ('Pyrocitor', 0xb07d79717fa41309, 'Pyrocitor', 30, [0, 1677, 5840, 12117, 20338, 20339, 20939, 32037, 48770, 70683]),
    ('Warmonger', 0xb29993da27515a36, 'Warmonger', 10, [0, 2368, 8247, 17111, 28718, 28719, 31386, 51912, 82859, 123388]),
    ('Groovitron', 0x8398b6b9ae3eb7b3, 'Groovitron', 5, [0, 2023, 7047, 14621, 24539, 24540, 25503, 39535, 60691, 88398]),
    ('Hologuise', 0xa1c27ef6199a91b2, 'Hologuise', 0, []),
    ('Thumper', 0xbf3863dd1ebff180, 'Thumper', 5, [0, 1677, 5840, 12117, 20338, 20339, 20939, 32037, 48770, 70683]),
    ('BuzzBlades', 0x8b01a641f040fbda, 'Buzz Blades', 60, [0, 2404, 8372, 17370, 29154, 29155, 32105, 53606, 86024, 128478]),
    ('Pixelizer', 0x8b712add01660024, 'Pixelizer', 12, [0, 2113, 7358, 15267, 25625, 25626, 32337, 45736, 65938, 92395]),
    ('RYNO', 0xb1740e5ec0a2bf83, 'R.Y.N.O.', 1000, [0, 2609, 9085, 18851, 31639, 31640, 48897, 77392, 120355, 176618]),
]
# pre-order bonus weapons (item config IsPreorder, MaxCount 0): the game drops them from the inventory
# at load without the pre-order entitlement (boot-verified on 1.00: Bouncer gone from the autosave)
PREORDER = {'Bouncer'}
# gadgets that are WeaponItemPrius items in GameEquipInventory (gadget quick-select slots)
GADGET_WEAPONS = [('Swingshot', 0xbb2d719850ee70ab), ('Hydrodisplacer', 0x899ef54edf8abe06),
                  ('Trespasser', 0xb2a571832ea39ffc)]
# gadgets that are GameItemPrius items in GameGeneralInventory (passive: boots, packs, mask...)
GADGET_ITEMS = [('Grindboots', 0xa37a7a2cbd0df9b4), ('Magneboots', 0x9d2b016270140d8d),
                ('Hydropack', 0xbc5cb95c818d1230), ('Helipack', 0x87e5325bfd92e3c2),
                ('Thrusterpack', 0x80d25de2a6530dd9), ('O2Mask', 0xa9a4a3c043301106),
                ('MapOMatic', 0xb6c7cf3bb19c86b9), ('BoxBreaker', 0xaf74b7c4bd080fea),
                ('TeslablastRocket', 0xa428cc5b342e1014), ('Protosuit', 0xa048b93626e39db5)]
# left out of --all-gadgets (level-scripted: Jetpack 0xa480c6079bf1eb1b, Hoverboard 0xa266734464e97e00,
# Clank's GadgetbotTransformer 0x84d99eb7f5d955c4)
WRENCH = 0xa178983a0ccbec09
T_GAME_ITEM, T_WEAPON_ITEM, T_MELEE_ITEM = 0x4e5ce3cb, 0xa89e9c3c, 0x2f1e071f   # GameItemPrius, WeaponItemPrius, MeleeWeaponItemPrius
INV_GENERAL, INV_MISSION, INV_EQUIP = 0x78cb152e, 0x272e811f, 0x62d731c8      # Game{General,Mission,Equip}Inventory
QS_WEAPON_SLOTS, QS_GADGET_SLOTS = 16, 9


class Hero:
    """HeroSystem section: u8 0, then the inventories, each {u32 name hash, u32 size, 'TVNI', u32 item
    count, items, inventory data}; between them raw u32s are kept as they are (saves seen have a
    u32 0 after General). Seen: GameGeneralInventory (bolts, raritanium, passive gadgets; data =
    u32 0), GameMissionInventory (empty), GameEquipInventory (weapons; data = 0xf4 bytes below),
    then u32 0, u32 handle of the equipped weapon.
    GameEquipInventory data (offsets from its start, after the last item):
      +0x00 u8 1, u8 0, u8 0, u8 0xff, 3 u64 0
      +0x1c u64[16] weapon quick-select ring (item asset ids, LE; ring order = order acquired)
      +0x9c u64[9]  gadget quick-select slots (Swingshot, ...)
      +0xe4 u64     melee (Wrench), +0xec u32 0x19, u32 0
    Item = {u32 Prius type hash, u32 size, payload}; payloads are mostly big-endian (Prius net format):
      GameItemPrius (0x17): u8 field mask 0x0f, u64 instance id, u64 config asset id, u32 count (LE),
                           u16 handle (general items 1, 2, ...)
      WeaponItemPrius / MeleeWeaponItemPrius (0x77): u16 mask 0x3fff (LE), u64 instance id, u64 asset id,
                           u32 count (LE) 1, u16 handle (1001, ...), u32 XP, f32 ammo, f32 ammo,
                           then 0x53 bytes of upgrade/state (zero for a fresh weapon).
    The instance id is an opaque per-item value (not a hash of the config)."""

    def __init__(self, data):
        self.parts = [bytes(data[:1])]       # raw bytes or [hash, items, extra]
        p = 1
        while p + 12 <= len(data):
            h, size = struct.unpack_from('<II', data, p)
            if data[p + 8:p + 12] != b'TVNI':
                self.parts.append(bytes(data[p:p + 4])); p += 4
                continue
            blk = data[p + 8:p + 8 + size]
            n = struct.unpack_from('<I', blk, 4)[0]
            q, items = 8, []
            for _ in range(n):
                t, sz = struct.unpack_from('<II', blk, q)
                items.append([t, bytearray(blk[q + 8:q + 8 + sz])])
                q += 8 + sz
            self.parts.append([h, items, bytearray(blk[q:])])
            p += 8 + size
        self.parts.append(bytes(data[p:]))
        self.invs = [x for x in self.parts if isinstance(x, list)]
        self.tail = next(x for x in self.invs if x[0] == INV_EQUIP)[2]
        assert len(self.tail) == 0xf4, hex(len(self.tail))

    def bytes(self):
        out = bytearray()
        for x in self.parts:
            if isinstance(x, list):
                h, items, extra = x
                blk = b'TVNI' + struct.pack('<I', len(items)) + b''.join(struct.pack('<II', t, len(p)) + p for t, p in items) + extra
                out += struct.pack('<II', h, len(blk)) + blk
            else:
                out += x
        return bytes(out)

    def inv(self, h):
        return next(i[1] for i in self.invs if i[0] == h)

    @staticmethod
    def handle(p):
        return struct.unpack_from('>H', p, 22 if len(p) == 0x77 else 21)[0]

    def owned(self):
        return {Hero.aid(p): p for _, items, _ in self.invs for t, p in items}

    @staticmethod
    def aid(p):
        return struct.unpack_from('>Q', p, 10 if len(p) == 0x77 else 9)[0]

    @staticmethod
    def instance_id(asset):
        # deterministic, unique per item; the game treats it as opaque
        return (asset * 0x9E3779B97F4A7C15 + 0x726e63) & 0xFFFFFFFFFFFFFFFF | 1

    def weapon(self, asset, xp, ammo, melee=False):
        inv = self.inv(INV_EQUIP)
        for t, p in inv:
            if Hero.aid(p) == asset:
                break
        else:
            hd = max([Hero.handle(p) for t, p in inv] + [1000]) + 1
            p = bytearray(0x77)
            struct.pack_into('<H', p, 0, 0x3fff)
            struct.pack_into('>QQ', p, 2, Hero.instance_id(asset), asset)
            struct.pack_into('<I', p, 18, 1)
            struct.pack_into('>H', p, 22, hd)
            inv.append([T_MELEE_ITEM if melee else T_WEAPON_ITEM, p])
        if xp is not None:
            struct.pack_into('>I', p, 24, xp)
        if ammo is not None:
            struct.pack_into('>ff', p, 28, ammo, ammo)
        return p

    def item(self, asset, count=1):
        inv = self.inv(INV_GENERAL)
        for t, p in inv:
            if Hero.aid(p) == asset:
                return p
        hd = max([Hero.handle(p) for t, p in inv] + [0]) + 1
        p = bytearray(0x17)
        p[0] = 0x0f
        struct.pack_into('>QQ', p, 1, Hero.instance_id(asset), asset)
        struct.pack_into('<I', p, 17, count)
        struct.pack_into('>H', p, 21, hd)
        inv.append([T_GAME_ITEM, p])
        return p

    def slots(self, off, n):
        return list(struct.unpack_from('<%dQ' % n, self.tail, off))

    def put_slots(self, off, ids):
        struct.pack_into('<%dQ' % len(ids), self.tail, off, *ids)

    def slot(self, off, n, asset):
        ids = self.slots(off, n)
        if asset not in ids and 0 in ids:
            ids[ids.index(0)] = asset
            self.put_slots(off, ids)


ITEM_NAMES = {a: n for n, a, *_ in WEAPONS}
ITEM_NAMES.update({a: n for n, a in GADGET_WEAPONS + GADGET_ITEMS})
ITEM_NAMES.update({WRENCH: 'Wrench', 0xa480c6079bf1eb1b: 'Jetpack', 0xa266734464e97e00: 'Hoverboard',
                   0x84d99eb7f5d955c4: 'GadgetbotTransformer', 0x947dc517d343ad64: 'Bolts',
                   0x95ffa4c1254a6f29: 'Raritanium'})


def weapon_level(xp, table):
    return max([i + 1 for i, x in enumerate(table) if xp >= x] or [1])


def dump_hero(s):
    o, n = s.sections['HeroSystem']
    h = Hero(bytes(s.d[o:o + n]))
    names = {INV_GENERAL: 'General', INV_MISSION: 'Mission', INV_EQUIP: 'Equip'}
    xpt = {a: x for _, a, _, _, x in WEAPONS}
    for ih, items, _ in h.invs:
        print('inventory %s: %d items' % (names.get(ih, hex(ih)), len(items)))
        for t, p in items:
            a = Hero.aid(p)
            nm = ITEM_NAMES.get(a, '%016x' % a)
            if len(p) == 0x77:
                xp, am = struct.unpack_from('>Iff', p, 24)[0], struct.unpack_from('>f', p, 28)[0]
                lv = (' level %d' % weapon_level(xp, xpt[a])) if xpt.get(a) else ''
                extra = ' +state' if any(p[36:]) else ''
                print('  %5d %-18s xp %6d%s ammo %g%s' % (Hero.handle(p), nm, xp, lv, am, extra))
            else:
                print('  %5d %-18s count %d' % (Hero.handle(p), nm, struct.unpack_from('<I', p, 17)[0]))
    nm = lambda a: ITEM_NAMES.get(a, '%x' % a)
    print('quick select:', [nm(a) for a in h.slots(0x1c, QS_WEAPON_SLOTS) if a])
    print('gadget slots:', [nm(a) for a in h.slots(0x9c, QS_GADGET_SLOTS) if a])
    print('after inventories:', ' '.join(x.hex() for x in h.parts[1:] if not isinstance(x, list)))
    return h


def lvname(i):
    return LEVELS[i] if 0 <= i < len(LEVELS) else '?%d' % i


def bits(mask):
    return [lvname(i) for i in range(32) if mask >> i & 1]


def dump(path):
    s = Save(open(path, 'rb').read())
    print('%s: DAT1 version %d, %d bytes' % (path, s.version, len(s.d)))
    for name, (o, sz) in sorted(s.sections.items(), key=lambda x: x[1][0]):
        print('  section %-20s @0x%05x size 0x%x' % (name, o, sz))
    hdr, body = s.checkpoint()
    cl = hdr['CurrentLevel']['value']
    print('CampaignSave: CurrentLevel %d (%s = LevelEnum %d)  CurrentCheckpoint 0x%08x  CurrentCheckpointId 0x%016x'
          % (cl, lvname(cl + 1), cl + 1, hdr['CurrentCheckpoint']['value'], hdr['CurrentCheckpointId']['value']))
    b = {k: v['value'] for k, v in body.items()}
    print('Bolts: %d (career %d - spent %d)  Raritanium %.2f  CareerExp %d  WeaponExp %d  Playtime %.0f s'
          % (b['CareerBolts'] - b['SpentBolts'], b['CareerBolts'], b['SpentBolts'], b['CareerRaritanium'],
             b['CareerExp'], b['CareerWeaponExp'], b['Playtime']))
    print('CampaignSaveID 0x%08x  GameFlags 0x%x  GameFlagsProjectSpecific 0x%x  PlayerClass 0x%08x  '
          'GoldBoltsCollected 0x%x' % (b['CampaignSaveID'], b['GameFlags'], b['GameFlagsProjectSpecific'],
                                       b['PlayerClass'], b['GoldBoltsCollected']))
    print('per level (index = LevelEnum): bolts / gold / raritanium / exp / weapon exp')
    for i in range(18):
        row = [b['LevelBolts'][i], b['LevelGoldBolts'][i], b['LevelRaritanium'][i], b['LevelExp'][i],
               b['LevelWeaponExp'][i]]
        if any(row):
            print('  %2d %-12s %s' % (i, lvname(i), row))
    m = s.macro()
    print('RCPS4MacroSystem: current level %d (%s)  unlocked %s  visited %s'
          % (m['current_level'], lvname(m['current_level']), bits(m['unlocked_mask']), bits(m['visited_mask'])))
    print('  unlock order (galactic map): %s' % {lvname(i): v for i, v in enumerate(m['unlock_order']) if v})
    print('  other: 58=%s 62=%s 6c=%s 30=%d dd=%s 8e=%s' % (m['arr58'].hex(), m['arr62'].hex(), m['arr6c'].hex(),
                                                          m['b30'], m['bdd'].hex(), m['arr8e'].hex()))
    if 'XPSystem' in s.sections:
        o, _ = s.sections['XPSystem']
        print('XPSystem: %d' % struct.unpack_from('<Q', s.d, o))
    missions = [n for n in s.sections if n.startswith('MissionSaveLvl')]
    print('Mission saves: %s' % ', '.join('%s (%s)' % (n, lvname(int(n[-2:]))) for n in sorted(missions)))
    dump_hero(s)


# --- checkpoints, from the dump's level assets ---------------------------------------------------------
# levels\<name>\<name>.level in asset_archive/layout.csv, per LevelEnum (DeplanetizerUmbris has none)
LEVEL_FILES = {1: 'veldin', 2: 'prequartu', 3: 'novalis', 4: 'aridia', 5: 'metropolis', 6: 'rilgar',
               7: 'nebula', 8: 'gaspar', 9: 'batalia', 10: 'quartu', 11: 'pokitaru', 12: 'deplanetizer_exterior',
               13: 'phoenix', 14: 'deplanetizer', 15: 'kalebo', 17: 'deplanetizer_nefarious', 18: 'museum'}
SEC_CHECKPOINTS, SEC_LEVEL_DEFAULTS = 0x3395aec1, 0x7ca7267d
GAME_DIR = None    # --game; else RNC_GAME_DIR


def lz4_block(src, size):
    """One raw LZ4 block (no frame) that decompresses to `size` bytes."""
    out, i, n = bytearray(), 0, len(src)
    while i < n:
        tok = src[i]; i += 1
        lit = tok >> 4
        if lit == 15:
            while True:
                b = src[i]; i += 1; lit += b
                if b != 255:
                    break
        out += src[i:i + lit]; i += lit
        if i >= n or len(out) >= size:
            break
        off = src[i] | src[i + 1] << 8; i += 2
        ml = tok & 15
        if ml == 15:
            while True:
                b = src[i]; i += 1; ml += b
                if b != 255:
                    break
        st = len(out) - off
        for k in range(ml + 4):
            out.append(out[st + k])
    return bytes(out)


def level_asset(lv):
    """A level's .level asset from the dump: the layout.csv row gives the archive file and offset; the
    entry is a 0x24-byte header {u32 type hash, u32 decompressed size, ...} + one LZ4 block (or the
    bytes as they are when the sizes match)."""
    game = GAME_DIR or os.environ.get('RNC_GAME_DIR')
    if not game:
        sys.exit('checkpoint names need the dump: set RNC_GAME_DIR or pass --game DIR')
    arch = os.path.join(game, 'asset_archive')
    want = 'levels\\%s\\%s.level' % (LEVEL_FILES[lv], LEVEL_FILES[lv])
    try:
        with open(os.path.join(arch, 'layout.csv'), newline='') as f:
            row = next((r for r in csv.DictReader(f) if r['Asset Path'] == want), None)
    except OSError as e:
        sys.exit('cannot read %s: %s' % (e.filename, e.strerror))
    if row is None:
        sys.exit('%s is not in %s' % (want, os.path.join(arch, 'layout.csv')))
    with open(os.path.join(arch, row['Archive File']), 'rb') as f:
        f.seek(int(row['Segment Offset']))
        d = f.read(int(row['File Size']))
    size = struct.unpack_from('<I', d, 4)[0]
    return d[0x24:] if size == len(d) - 0x24 else lz4_block(d[0x24:], size)


def checkpoints(lv):
    """Checkpoint table of a level (LevelEnum) from its .level asset (DAT1): section 0x3395aec1 =
    {u64 id, u64, u64 level id, u32 name hash, u16 index, u16 segment, float x, y, z, u32} per
    checkpoint, section 0x7ca7267d +0 = the default checkpoint's id; names are the asset's strings.
    The save's CurrentCheckpoint = name hash, CurrentCheckpointId = id."""
    if lv not in LEVEL_FILES:
        return []
    d = level_asset(lv)
    secs = {}
    for i in range(struct.unpack_from('<I', d, 12)[0]):
        h, o, s = struct.unpack_from('<III', d, 16 + 12 * i)
        secs[h] = (o, s)
    names = {name_hash(m.group(1).decode()): m.group(1).decode() for m in re.finditer(rb'([ -~]{2,})\x00', d)}
    default = struct.unpack_from('<Q', d, secs[SEC_LEVEL_DEFAULTS][0])[0]
    o, s = secs[SEC_CHECKPOINTS]
    out = []
    for k in range(s // 0x30):
        cid, _, _, h, idx, _, x, y, z = struct.unpack_from('<QQQIHHfff', d, o + 0x30 * k)
        out.append(dict(id=cid, hash=h, name=names.get(h, '?%08x' % h), index=idx,
                        pos=(round(x, 1), round(y, 1), round(z, 1)), default=cid == default))
    return out


def find_checkpoint(lv, key):
    for c in checkpoints(lv):
        if c['name'].lower() == key.lower() or key.isdigit() and c['index'] == int(key):
            return c
    sys.exit('no checkpoint %s in level %d (%s)' % (key, lv, lvname(lv)))


def write(args):
    s = Save(open(args.save, 'rb').read())
    hdr, body = s.checkpoint()
    m = s.macro()
    if args.level is not None:
        lv = int(args.level) if args.level.isdigit() else [x.lower() for x in LEVELS].index(args.level.lower())
        if not 1 <= lv < len(LEVELS):
            sys.exit('bad level')
        s.put(hdr['CurrentLevel'], lv - 1)          # CampaignSave numbering = LevelEnum - 1
        s.macro_put('current_level', lv)
        s.macro_put('visited_mask', m['visited_mask'] | 1 << lv)
        s.macro_put('unlocked_mask', s.macro()['unlocked_mask'] | 1 << lv)
        order = bytearray(s.macro()['unlock_order'])
        if not order[lv]:
            order[lv] = max(order) + 1
        s.macro_put('unlock_order', bytes(order))
        if args.checkpoint != 'keep':
            # 0/0 = the level's default checkpoint (boot-verified: Metropolis, Rilgar, Pokitaru)
            if args.checkpoint == '0':
                cp, cid = 0, 0
            else:
                c = find_checkpoint(lv, args.checkpoint)
                cp, cid = c['hash'], c['id']
                print('checkpoint %s (index %d)' % (c['name'], c['index']))
            s.put(hdr['CurrentCheckpoint'], cp)
            s.put(hdr['CurrentCheckpointId'], cid)
    if args.unlock_all:
        # SetLevelUnlocked (1.00 0x4ee090): mask bit + next unlock-order slot; galactic map planets only
        order = bytearray(s.macro()['unlock_order'])
        mask = s.macro()['unlocked_mask']
        for lv in [1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 15]:
            mask |= 1 << lv
            if not order[lv]:
                order[lv] = max(order) + 1
        s.macro_put('unlocked_mask', mask)
        s.macro_put('unlock_order', bytes(order))
    if args.visit_all:
        s.macro_put('visited_mask', s.macro()['visited_mask'] | s.macro()['unlocked_mask'])
    if args.bolts is not None:
        s.put(body['CareerBolts'], body['SpentBolts']['value'] + args.bolts)
    if args.raritanium is not None:
        s.put(body['CareerRaritanium'], float(args.raritanium))
    if args.all_weapons or args.all_gadgets or args.weapon_level is not None:
        o, n = s.sections['HeroSystem']
        h = Hero(bytes(s.d[o:o + n]))
        lv = args.weapon_level
        for name, a, _, mx, xp in (WEAPONS if args.all_weapons else []):
            if name == 'Hologuise' and not args.all_gadgets or name in PREORDER and not args.preorder:
                continue
            want = xp[min(max(lv or 5, 1), len(xp)) - 1] if xp else 0
            h.weapon(a, want, float(args.ammo if args.ammo is not None else mx))
            h.slot(0x1c, QS_WEAPON_SLOTS, a)
        if not args.all_weapons and lv is not None:      # re-level the weapons already owned
            for name, a, _, mx, xp in WEAPONS:
                if xp and a in h.owned():
                    h.weapon(a, xp[min(max(lv, 1), len(xp)) - 1], None)
        if args.all_gadgets:
            for name, a in GADGET_WEAPONS:
                h.weapon(a, None, None)
                h.slot(0x9c, QS_GADGET_SLOTS, a)
            for name, a in GADGET_ITEMS:
                h.item(a)
        h.weapon(WRENCH, None, None, melee=True)
        s.replace_section('HeroSystem', h.bytes())
    open(args.out, 'wb').write(s.d)
    print('wrote', args.out)
    dump(args.out)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    game = argparse.ArgumentParser(add_help=False)
    game.add_argument('--game', help='the decrypted base game folder (default RNC_GAME_DIR)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('dump').add_argument('save')
    sub.add_parser('levels')
    sub.add_parser('checkpoints', parents=[game]).add_argument('level')
    w = sub.add_parser('write', parents=[game])
    w.add_argument('save'); w.add_argument('out')
    w.add_argument('--level', help='LevelEnum value or name (Veldin, Novalis, Metropolis = Kerwan, ...)')
    w.add_argument('--checkpoint', default='0', help="0 (the level's default, the default), 'keep', or a checkpoint NAME|INDEX (see 'checkpoints LEVEL'; needs the dump)")
    w.add_argument('--unlock-all', action='store_true')
    w.add_argument('--visit-all', action='store_true')
    w.add_argument('--bolts', type=int)
    w.add_argument('--raritanium', type=float)
    w.add_argument('--all-weapons', action='store_true', help='own every weapon (RYNO included; 14 without the pre-order Bouncer), each in a quick-select slot')
    w.add_argument('--preorder', action='store_true', help='also add the pre-order Bouncer (dropped by the game without the entitlement)')
    w.add_argument('--weapon-level', type=int, help='weapon level 1-10 by XP (default 5 = max before Omega); alone: re-level owned weapons')
    w.add_argument('--ammo', type=float, help='ammo for --all-weapons (default: each weapon\'s level-1 MaxAmmo)')
    w.add_argument('--all-gadgets', action='store_true', help='Swingshot, Hydrodisplacer, Trespasser, Hologuise, boots, packs, O2 mask, Map-O-Matic, Box Breaker...')
    a = ap.parse_args()
    global GAME_DIR
    GAME_DIR = getattr(a, 'game', None)
    if a.cmd == 'dump':
        dump(a.save)
    elif a.cmd == 'levels':
        for i, n in enumerate(LEVELS):
            print('%2d %-4s %-22s %s' % (i, SHORT[i], n, PLANET.get(n, '')))
    elif a.cmd == 'checkpoints':
        lv = int(a.level) if a.level.isdigit() else [x.lower() for x in LEVELS].index(a.level.lower())
        for c in sorted(checkpoints(lv), key=lambda c: c['name']):
            print('%3d %-34s %08x %016x %s%s' % (c['index'], c['name'], c['hash'], c['id'], c['pos'],
                                                 ' (level default)' if c['default'] else ''))
    else:
        write(a)


if __name__ == '__main__':
    main()
