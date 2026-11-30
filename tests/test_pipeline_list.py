from paths import ROOT
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(ROOT / 'tools'))
import rnc_pipeline_list as pl  # noqa: E402

VERSIONS = (1, 7, 7, 5, 600)  # record, shader meta, shader binary, pipeline key versions, key size
SHIPPED = sorted((ROOT / 'assets' / 'pipelines').glob('*.bin'))


def record(shader, index, versions=VERSIONS, fetch=False, tess=False, flat=(1, 2, 3)):
    """A record laid out as RecordPermutation (rnc_prebuild.cpp) writes it."""
    out = struct.pack('<6I', pl.RECORD_MAGIC, *versions)
    out += struct.pack('<QIIIIQQ', shader, index, 0, 0, 64, 0x1234, 0x10000000)
    out += struct.pack('<16I', *range(16))
    out += struct.pack(f'<I{len(flat)}I', len(flat), *flat)
    out += struct.pack('<I', 8) + bytes(8)  # runtime info
    out += struct.pack('<3I', 0, 1, 2)
    if fetch:
        out += struct.pack('<IIbbH', 1, 32, -1, -1, 2) + bytes(18) + struct.pack('<I', 2) + bytes(32)
    else:
        out += struct.pack('<I', 0)
    out += struct.pack('<I', 1) + bytes(36) if tess else struct.pack('<I', 0)
    return out


def graphics_key(stages, aux=(), state=0):
    """A graphics key blob: version, kind, stage hashes, the rest of the fixed part, tcs and tes."""
    fixed = struct.pack('<II6QI', VERSIONS[3], 0, *stages, state)
    fixed += bytes(VERSIONS[4] - len(fixed))
    tcs = struct.pack(f'<Q{len(aux)}I', len(aux), *aux)
    return fixed + tcs + struct.pack('<Q', 0)


def compute_key(stage):
    return struct.pack('<IIQ', VERSIONS[3], 1, stage)


def v1_list(path, records, keys):
    """A version 1 list (one section of named keys), as the tool wrote before sections."""
    out = bytearray(pl.LIST_MAGIC + pl.LIST_HEADER_V1.pack(1, *VERSIONS, len(records), len(keys)))
    for rec in records:
        out += struct.pack('<I', len(rec)) + rec
    for name, key in keys.items():
        out += struct.pack('<I', len(name)) + name.encode() + struct.pack('<I', len(key)) + key
    Path(path).write_bytes(bytes(out))


class ExportTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.cache = Path(self.dir.name) / 'cache'
        self.cache.mkdir()
        self.out = Path(self.dir.name) / 'list.bin'

    def tearDown(self):
        self.dir.cleanup()

    def save(self, name, data):
        (self.cache / name).write_bytes(data)

    def clear(self):
        for name in self.cache.glob('*'):
            name.unlink()

    def test_records_and_keys_merge_without_shader_code(self):
        vs, fs = pl.perm_hash(0xAAAA, 0), pl.perm_hash(0xBBBB, 1)
        self.save(f'{vs:#018x}.rec', record(0xAAAA, 0, fetch=True))
        self.save(f'{fs:#018x}.rec', record(0xBBBB, 1, tess=True))
        # A rect list key carries its auxiliary tessellation shader (SPIR-V): it is cut.
        self.save('g_0x0000000000000001.key', graphics_key([fs, 0, 0, vs, 0, 0], aux=(pl.SPIRV_MAGIC, 5, 6)))
        self.save('g_0x0000000000000002.key', graphics_key([pl.perm_hash(0xCCCC, 0), 0, 0, vs, 0, 0]))
        self.save(f'c_{vs:#018x}.key', compute_key(vs))
        self.save('0x00000000aaaa_0.spv', struct.pack('<I', pl.SPIRV_MAGIC))  # never read
        self.assertEqual(pl.export(self.cache, self.out), (2, 2, 2, 2))
        self.assertEqual(pl.check_list(self.out), (2, 2))
        plist = pl.read_list(self.out)
        self.assertEqual(plist.versions, VERSIONS)
        self.assertEqual(set(plist.sections), {0})
        keys = plist.section_keys(0)  # key 2 lacks a record
        self.assertEqual(sorted(len(k) for k in keys), [16, VERSIONS[4] + 16])
        self.assertNotIn(struct.pack('<I', pl.SPIRV_MAGIC), self.out.read_bytes())
        self.assertEqual(pl.parse_record(plist.section_records(0)[vs])['fetch']['size'], 32)

        # Played further: one new permutation, one again; the list grows, each entry once.
        other = pl.perm_hash(0xCCCC, 0)
        self.save(f'{other:#018x}.rec', record(0xCCCC, 0))
        self.assertEqual(pl.export(self.cache, self.out), (3, 3, 1, 1))
        self.assertEqual(pl.export(self.cache, self.out), (3, 3, 0, 0))

    def test_levels_get_sections_and_other_numberings_a_free_index(self):
        a0, b0 = pl.perm_hash(0xAAAA, 0), pl.perm_hash(0xBBBB, 0)
        self.save(f'{a0:#018x}.rec', record(0xAAAA, 0))
        self.save(f'{b0:#018x}.rec', record(0xBBBB, 0))
        self.save('g_0x01.key', graphics_key([b0, 0, 0, a0, 0, 0]))
        pl.export(self.cache, self.out)
        # Level 6, played from an empty cache: its permutation 0 of 0xAAAA is another one.
        self.clear()
        self.save(f'{a0:#018x}.rec', record(0xAAAA, 0, flat=(7, 7)))
        self.save('g_0x02.key', graphics_key([0, 0, 0, a0, 0, 0]))
        self.assertEqual(pl.export(self.cache, self.out, 6)[:2], (1, 1))
        # Merged into section 0 too: the section numbers it 1 there, and its key follows.
        self.assertEqual(pl.export(self.cache, self.out, 0)[:2], (3, 2))
        plist = pl.read_list(self.out)
        start = plist.section_records(0)
        a1 = pl.perm_hash(0xAAAA, 1)
        self.assertEqual(pl.parse_record(start[a1])['flat'], (7, 7))
        self.assertIn(graphics_key([0, 0, 0, a1, 0, 0]), plist.section_keys(0))
        self.assertEqual(plist.section_keys(6), [graphics_key([0, 0, 0, a0, 0, 0])])
        # Once more: nothing new (the record is the one numbered 1).
        self.assertEqual(pl.export(self.cache, self.out, 0)[2:], (0, 0))
        self.assertEqual(pl.check_list(self.out), (4, 3))  # the renumbered copy is its own record

    def test_other_versions_replace_the_list(self):
        h = pl.perm_hash(0xAAAA, 0)
        self.save(f'{h:#018x}.rec', record(0xAAAA, 0))
        pl.export(self.cache, self.out)
        newer = (1, 8, 7, 5, 600)
        h2 = pl.perm_hash(0xDDDD, 0)
        (self.cache / f'{h:#018x}.rec').unlink()
        self.save(f'{h2:#018x}.rec', record(0xDDDD, 0, versions=newer))
        self.assertEqual(pl.export(self.cache, self.out)[:2], (1, 0))
        plist = pl.read_list(self.out)
        self.assertEqual((plist.versions, set(plist.section_records(0))), (newer, {h2}))

    def test_check_rejects_code(self):
        plist = pl.PipelineList(VERSIONS)
        plist.merge(0, {pl.perm_hash(0xAAAA, 0): record(0xAAAA, 0, flat=(pl.GCN_FIRST,))}, [])
        pl.write_list(self.out, plist)  # a GCN instruction in the data (compressed in the file)
        with self.assertRaises(ValueError):
            pl.check_list(self.out)
        plist = pl.PipelineList(VERSIONS)
        plist.merge(0, {pl.perm_hash(0xAAAA, 0): record(0xAAAA, 0) + b'extra'}, [])
        pl.write_list(self.out, plist)
        with self.assertRaises(ValueError):
            pl.check_list(self.out)

    def test_bug_report_caches_merge_into_the_start(self):
        import zipfile
        a0, b0 = pl.perm_hash(0xAAAA, 0), pl.perm_hash(0xBBBB, 0)
        reports = []
        for i, (serial, flat) in enumerate((('CUSA01047', (1,)), ('CUSA01047', (2,)), ('CUSA01047-01.09', (3,)))):
            path = Path(self.dir.name) / f'report{i}.zip'
            with zipfile.ZipFile(path, 'w') as z:
                z.writestr('log.txt', 'not shaders')
                z.writestr(f'shaders/{serial}/{a0:#018x}.rec', record(0xAAAA, 0, flat=flat))
                z.writestr(f'shaders/{serial}/{b0:#018x}.rec', record(0xBBBB, 0))
                z.writestr(f'shaders/{serial}/g_0x01.key', graphics_key([b0, 0, 0, a0, 0, 0], aux=(pl.SPIRV_MAGIC,)))
                z.writestr(f'shaders/{serial}/{a0:#018x}_0.spv', struct.pack('<I', pl.SPIRV_MAGIC))
            reports.append(path)
        pl.merge_reports(reports, 'CUSA01047', self.out)
        plist = pl.read_list(self.out)
        # Two 1.00 reports, each its own numbering: 0xAAAA twice (0 and 1), 0xBBBB once; two keys.
        self.assertEqual(set(plist.sections), {0})
        self.assertEqual(plist.counts(0), (3, 2))
        flats = {pl.parse_record(r)['flat'] for r in plist.section_records(0).values()}
        self.assertEqual(flats, {(1,), (2,), (1, 2, 3)})
        self.assertEqual(pl.check_list(self.out), (3, 2))
        # 1.09's folder, into level 6 when asked.
        out109 = Path(self.dir.name) / 'list109.bin'
        pl.merge_reports(reports, 'CUSA01047-01.09', out109, 6)
        self.assertEqual(pl.read_list(out109).counts(6), (2, 1))
        with self.assertRaises(SystemExit):
            pl.merge_reports(reports[:1], 'CUSA01073', out109)

    def test_rebuild_from_a_harvest_folder(self):
        folder = Path(self.dir.name) / 'levels'
        folder.mkdir()
        hero = lambda shader: record(shader, 0, flat=(shader & 0xff,))
        # Version 1 lists: the start, then levels 4, 5 and 6, each numbered from an empty cache.
        start = pl.perm_hash(0x1111, 0)
        v1_list(self.out, [record(0x1111, 0)], {'c_1': compute_key(start)})
        for level, own in ((4, 0x4444), (5, 0x5555), (6, 0x6666)):
            h, mine = pl.perm_hash(0x7777, 0), pl.perm_hash(own, 0)
            v1_list(folder / f'L{level}.bin', [hero(0x7777), record(own, 0)],
                    {'g_1': graphics_key([h, 0, 0, 0, 0, 0], state=1), 'g_2': graphics_key([mine, 0, 0, 0, 0, 0])})
        # The arsenal: into section 0.
        gun = pl.perm_hash(0x9999, 0)
        v1_list(folder / 'common.bin', [record(0x9999, 0)], {'c_9': compute_key(gun)})
        pl.rebuild(folder, self.out)
        first = self.out.read_bytes()
        plist = pl.read_list(self.out)
        self.assertEqual(set(plist.sections), {0, 4, 5, 6})
        # The key every level has moved to the start, once; each level keeps its own.
        self.assertEqual(plist.counts(0), (3, 3))
        self.assertIn(graphics_key([pl.perm_hash(0x7777, 0), 0, 0, 0, 0, 0], state=1), plist.section_keys(0))
        self.assertIn(compute_key(gun), plist.section_keys(0))
        for level, own in ((4, 0x4444), (5, 0x5555), (6, 0x6666)):
            self.assertEqual(plist.section_keys(level), [graphics_key([pl.perm_hash(own, 0), 0, 0, 0, 0, 0])])
            self.assertEqual(set(plist.section_records(level)), {pl.perm_hash(own, 0)})
        self.assertEqual(pl.check_list(self.out), (6, 6))
        # Run again (the folder as it was): the same list.
        pl.rebuild(folder, self.out)
        self.assertEqual(self.out.read_bytes(), first)

    def test_dedupe_keeps_one_record_per_translation_and_one_key_per_name(self):
        A, B = 0xAAAA, 0xBBBB
        plist = pl.PipelineList(VERSIONS)
        # Shader A: five copies of two translations (0 and 1) and one the runner could not translate;
        # B is not in the dump. Section 6 numbers A its own way: its A 0 is translation 1.
        records = [record(A, 0, flat=(1,)), record(A, 1, flat=(2,)), record(A, 2, flat=(3,)),
                   record(A, 0, flat=(4,)), record(B, 0), record(A, 1, flat=(5,))]
        classes = [0, 0, 1, 1, None, None]
        for rec in records:
            plist.add_record(rec)
        a = lambda index: pl.perm_hash(A, index)
        b0 = pl.perm_hash(B, 0)
        keys = [graphics_key([a(0), 0, 0, b0, 0, 0]), graphics_key([a(1), 0, 0, b0, 0, 0]),
                graphics_key([a(2), 0, 0, b0, 0, 0]), compute_key(a(2)),
                graphics_key([a(0), 0, 0, b0, 0, 0], state=1), graphics_key([a(1), 0, 0, b0, 0, 0], state=1)]
        for key in keys:
            plist.add_key(key)
        plist.sections[0] = ([0, 1, 2, 4], [0, 1, 2, 3])
        plist.sections[6] = ([3, 4, 5], [4, 5])
        pl.write_list(self.out, plist)
        # The runner's names: keys 0 and 1 are one pipeline (their stages translate alike); in
        # section 6, key 4's A 0 is translation 1, and key 5 uses the record it could not classify.
        lines = [f'rnc-prebuild-classes 1 6 6 {self.out.stat().st_size}']
        lines += [f'r {i} {pl.record_perm(rec)[0]:#018x} {pl.record_perm(rec)[1]} '
                  f'{-1 if classes[i] is None else classes[i]}' for i, rec in enumerate(records)]
        lines += ['k 0 0 g_1', 'k 0 1 g_1', 'k 0 2 g_2', 'k 0 3 c_3', 'k 6 4 g_4', 'k 6 5 -']
        path = Path(self.dir.name) / 'classes.txt'
        path.write_text('\n'.join(lines) + '\n')
        read = pl.read_list(self.out)
        out = pl.dedupe(read, *pl.read_classes(path, read, self.out.stat().st_size))
        # A's translations are A 0 and A 1, as the first record of each; the unclassified record
        # of A comes after them (A 2), B as it was; list order kept.
        self.assertEqual(out.records, [pl.renumber(records[0], 0), pl.renumber(records[2], 1), records[4],
                                       pl.renumber(records[5], 2)])
        self.assertEqual(sorted(out.section_records(0)), sorted([a(0), a(1), b0]))
        self.assertEqual(sorted(out.section_records(6)), sorted([a(1), b0, a(2)]))
        self.assertEqual(out.section_keys(0), [graphics_key([a(0), 0, 0, b0, 0, 0]),
                                               graphics_key([a(1), 0, 0, b0, 0, 0]), compute_key(a(1))])
        self.assertEqual(out.section_keys(6), [graphics_key([a(1), 0, 0, b0, 0, 0], state=1),
                                               graphics_key([a(2), 0, 0, b0, 0, 0], state=1)])
        pl.write_list(self.out, out)
        self.assertEqual(pl.check_list(self.out), (4, 5))
        # Classes of another list are refused.
        with self.assertRaises(ValueError):
            pl.read_classes(path, read, self.out.stat().st_size + 1)


@unittest.skipUnless(SHIPPED, 'no pipeline list in assets/pipelines')
class ShippedListTests(unittest.TestCase):
    def test_shipped_lists_hold_no_shader_code(self):
        for path in SHIPPED:
            records, keys = pl.check_list(path)
            self.assertGreater(records, 0)
            self.assertGreater(keys, 0)
            plist = pl.read_list(path)
            self.assertGreater(plist.counts(0)[1], 0)
            self.assertTrue(all(1 <= level <= pl.MAX_LEVEL for level in plist.sections if level))


if __name__ == '__main__':
    unittest.main()
