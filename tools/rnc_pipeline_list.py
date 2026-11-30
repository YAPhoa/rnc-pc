#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Turns local shader caches into the pipeline list a release ships, merged with the list already there.

    python tools/rnc_pipeline_list.py [--cache DIR] [--level N] [--out FILE] [--serial CUSA01047] [--version 01.09]
    python tools/rnc_pipeline_list.py --merge LIST [--level N] [--out FILE] [--version 01.09]
    python tools/rnc_pipeline_list.py --rebuild DIR [--out FILE] [--version 01.09]
    python tools/rnc_pipeline_list.py --dedupe CLASSES [--out FILE] [--version 01.09]
    python tools/rnc_pipeline_list.py --check FILE

The runner records, per shader permutation it builds, what translating it again needs (<hash>.rec in
the cache: user data, flattened resource descriptors, the parsed vertex fetch layout and its V#s,
tessellation constants), next to the pipeline keys (g_/c_*.key). The list holds those records and the
keys whose shaders all have one, and no shader code: no GCN, no SPIR-V (the auxiliary tessellation
shaders a rect or quad list key carries are cut; the runner makes them again). The runner finds each
listed shader in the player's own dump by its hash and builds it
(gpu/shadps4/video_core/renderer_vulkan/rnc_prebuild.cpp).

A list has sections. Section 0 (the start) is built at the first start of a cache: the front end, the
start of the game and what the graphics options switch. Section N (a LevelEnum: 4 Aridia, 6 Rilgar,
...) is built while level N's loading screen is up, the first time the game loads it. --level N merges
into section N (default 0). Records and keys are stored once and listed by index in each section that
uses them. Within a section a permutation (shader hash, index) names one record: a merged cache that
numbered a permutation another way gets a free index for it, and its keys follow. Permutations of two
sections may name one translation twice; the runner matches them by what they translate to.

The list grows as more of the game is played: entries already in --out are kept, new ones added. A list
made under other cache versions (the header holds the record, shader meta, shader binary and pipeline
key versions and the key layout size) is replaced, and the runner ignores one that does not match its
own. --report takes F8 bug report zips (the cache each carries in shaders/<serial>/), into section 0
unless --level says otherwise. --merge takes another list (this format, or version 1: one section of named keys) instead of a
cache; with --level every section of it goes into section N.

Merged caches hold one translation many times over: each run records its own copies, with its own V#
addresses and user data. The runner translates them all only to find they match, so a list is deduped
before it ships: run the runner once on it with RNC_PIPELINE_LIST=FILE RNC_PREBUILD_CLASSES=CLASSES (it
translates every record from the dump, writes CLASSES and leaves the cache alone), then --dedupe CLASSES
--out FILE keeps one record per translation and one key per pipeline the runner would save (dedupe()).
The classes belong to that very file: dedupe again after each --rebuild or --merge.

--cache defaults to <RNC_GPU_USER_DIR or the per-PC folder>/cache/<serial>, --out to
assets/pipelines/<serial>.bin. Game 1.09 (and builds after it) has shaders of its own: its cache and list
are <serial>-01.09 (--version 01.09); 1.00 and the builds before 1.09 use <serial>. --check parses a
list completely and fails on anything that looks like shader code. No third-party modules.

Layout (little endian): "RNCPIPES", the header (list version 2, the five cache versions, records, keys,
sections, body bytes), then the body, zlib-compressed: each record and each key as a u32 size and its
bytes, then each section as u32 level, records, keys and the u32 indices of its records and keys.
"""
import argparse
import os
from pathlib import Path
import struct
import sys
import zipfile
import zlib

PORT = Path(__file__).resolve().parent.parent
LIST_MAGIC = b'RNCPIPES'
LIST_VERSION = 2
RECORD_MAGIC = 0x52434E52  # "RNCR"
RECORD_HEADER = struct.Struct('<6I')  # magic, record, shader meta, shader binary, pipeline key versions, key size
LIST_HEADER = struct.Struct('<10I')   # list version, the five above (less the magic), records, keys, sections, body
LIST_HEADER_V1 = struct.Struct('<8I') # list version 1, the five versions, records, keys
STAGES = 6                            # GraphicsPipelineKey::stage_hashes
TESS_CONSTANTS = 36                   # Shader::TessellationDataConstantBuffer
BUFFER_SHARP = 16                     # AmdGpu::Buffer
SPIRV_MAGIC = 0x07230203
GCN_FIRST = 0xBEEB03FF                # s_mov_b32 vcc_hi, imm: how every game shader starts
SHDR = 0x72646853                     # "Shdr": the shader file header the game's shaders carry
MAX_LEVEL = 18                        # LevelEnum: 1 Veldin ... 18 Museum
PERM_INDEX_AT = RECORD_HEADER.size + 8


def default_cache(serial):
    if os.environ.get('RNC_GPU_USER_DIR'):
        root = Path(os.environ['RNC_GPU_USER_DIR'])
    elif sys.platform == 'win32':
        root = Path(os.environ.get('LOCALAPPDATA') or Path.home() / 'AppData' / 'Local') / 'rnc-pc'
    else:
        root = Path(os.environ.get('XDG_CACHE_HOME') or Path.home() / '.cache') / 'rnc-pc'
    return root / 'cache' / serial


def record_versions(record):
    """(record, meta, binary, key versions, key size) of a record, or None if it is not one."""
    if len(record) < RECORD_HEADER.size + 12:
        return None
    magic, *versions = RECORD_HEADER.unpack_from(record)
    return tuple(versions) if magic == RECORD_MAGIC else None


def record_perm(record):
    """(shader hash, permutation index) of a record."""
    return struct.unpack_from('<QI', record, RECORD_HEADER.size)


def renumber(record, index):
    """The record with another permutation index."""
    return record[:PERM_INDEX_AT] + struct.pack('<I', index) + record[PERM_INDEX_AT + 4:]


def perm_hash(shader, index):
    """HashCombine(shader, index) of gpu/shadps4/common/hash.h: the cache's permutation key."""
    mask = (1 << 64) - 1
    return (shader ^ ((index + 0x9E3779B9 + ((shader << 12) & mask) + (shader >> 4)) & mask)) & mask


def parse_record(record):
    """Every field of a record (the layout of RecordPermutation); ValueError if it holds more."""
    at = RECORD_HEADER.size
    def take(fmt):
        nonlocal at
        values = struct.unpack_from(fmt, record, at)
        at += struct.calcsize(fmt)
        return values
    shader, index, hw_stage, sw_stage, code_dwords, code_hash, pgm_base = take('<QIIIIQQ')
    user_data = take('<16I')
    flat = take(f'<{take("<I")[0]}I')
    runtime_size = take('<I')[0]
    runtime = record[at:at + runtime_size]
    at += runtime_size
    binding = take('<3I')
    fetch = None
    if take('<I')[0]:
        size, vertex_sgpr, instance_sgpr, count = take('<IbbH')
        attributes = [take('<9B') for _ in range(count)]
        buffers = [record[at + i * BUFFER_SHARP:at + (i + 1) * BUFFER_SHARP] for i in range(take('<I')[0])]
        at += len(buffers) * BUFFER_SHARP
        if len(buffers) != count:
            raise ValueError('fetch buffers do not match the attributes')
        fetch = dict(size=size, attributes=attributes, buffers=buffers)
    tess = None
    if take('<I')[0]:
        tess = record[at:at + TESS_CONSTANTS]
        at += TESS_CONSTANTS
    if at != len(record):
        raise ValueError(f'record of {len(record)} bytes holds {len(record) - at} more than its fields')
    return dict(shader=shader, index=index, hw_stage=hw_stage, sw_stage=sw_stage, code_dwords=code_dwords,
                code_hash=code_hash, pgm_base=pgm_base, user_data=user_data, flat=flat, runtime=runtime,
                binding=binding, fetch=fetch, tess=tess)


def is_compute(key):
    return struct.unpack_from('<I', key, 4)[0] != 0


def key_stages(key):
    """Permutation hashes a key blob's pipeline uses (nonzero only)."""
    if is_compute(key):
        return [struct.unpack_from('<Q', key, 8)[0]]
    return [h for h in struct.unpack_from(f'<{STAGES}Q', key, 8) if h]


def rename_stages(key, renamed):
    """The key with its stages' permutation hashes replaced through `renamed` (old: new)."""
    count = 1 if is_compute(key) else STAGES
    stages = [renamed.get(h, h) if h else 0 for h in struct.unpack_from(f'<{count}Q', key, 8)]
    return key[:8] + struct.pack(f'<{count}Q', *stages) + key[8 + 8 * count:]


def strip_key(key, fixed):
    """The key blob without its auxiliary tessellation SPIR-V: two empty vectors in place of them."""
    if is_compute(key):
        return key  # compute: version, kind, the key value
    rest, at = key[fixed:], 0
    for _ in range(2):
        if len(rest) < at + 8:
            raise ValueError('truncated key')
        at += 8 + 4 * struct.unpack_from('<Q', rest, at)[0]
    if at != len(rest):
        raise ValueError('key of an unexpected layout')
    return key[:fixed] + bytes(16)


class PipelineList:
    """Records and keys stored once; sections (level: [record indices], [key indices])."""

    def __init__(self, versions):
        self.versions = tuple(versions)
        self.records, self.keys = [], []
        self.record_at, self.key_at = {}, {}
        self.sections = {}

    def section(self, level):
        return self.sections.setdefault(level, ([], []))

    def add_record(self, record):
        at = self.record_at.get(record)
        if at is None:
            at = self.record_at[record] = len(self.records)
            self.records.append(record)
        return at

    def add_key(self, key):
        at = self.key_at.get(key)
        if at is None:
            at = self.key_at[key] = len(self.keys)
            self.keys.append(key)
        return at

    def section_records(self, level):
        """{permutation hash: record} of a section."""
        return {perm_hash(*record_perm(self.records[i])): self.records[i] for i in self.section(level)[0]}

    def section_keys(self, level):
        return [self.keys[i] for i in self.section(level)[1]]

    def merge(self, level, records, keys):
        """Adds a cache's or list's records ({permutation hash: record}) and keys (blobs whose stages all
        have a record) to section `level`."""
        section_records, section_keys = self.section(level)
        known_records, known_keys = set(section_records), set(section_keys)
        taken = {}       # shader: indices the section's records and the incoming ones use
        same = {}        # (shader, the record less its index): index in the section
        for i in section_records:
            shader, index = record_perm(self.records[i])
            taken.setdefault(shader, set()).add(index)
            same[(shader, renumber(self.records[i], 0))] = index
        for record in records.values():
            shader, index = record_perm(record)
            taken.setdefault(shader, set()).add(index)
        current = self.section_records(level)
        renamed = {}
        for h, record in sorted(records.items(), key=lambda item: record_perm(item[1])):
            shader, index = record_perm(record)
            plain = renumber(record, 0)
            if (shader, plain) in same:
                target = same[(shader, plain)]
            elif h not in current:
                target = index
            else:  # the section numbers this permutation another way: a free index
                target = 0
                while target in taken[shader]:
                    target += 1
                taken[shader].add(target)
            same[(shader, plain)] = target
            current[perm_hash(shader, target)] = renumber(record, target)
            if target != index:
                renamed[h] = perm_hash(shader, target)
            at = self.add_record(renumber(record, target))
            if at not in known_records:
                known_records.add(at)
                section_records.append(at)
        for key in keys:
            at = self.add_key(rename_stages(key, renamed) if renamed else key)
            if at not in known_keys:
                known_keys.add(at)
                section_keys.append(at)

    def counts(self, level=None):
        if level is None:
            return len(self.records), len(self.keys)
        return len(self.section(level)[0]), len(self.section(level)[1])


def read_list(path):
    """The PipelineList of a file: version 2, or version 1 as section 0."""
    data = Path(path).read_bytes()
    if data[:8] != LIST_MAGIC:
        raise ValueError(f'{path}: not a pipeline list')
    list_version = struct.unpack_from('<I', data, 8)[0]
    if list_version == 1:
        _, *versions, records, keys = LIST_HEADER_V1.unpack_from(data, 8)
        body, at = data, 8 + LIST_HEADER_V1.size
    elif list_version == LIST_VERSION:
        _, *versions, records, keys, sections, size = LIST_HEADER.unpack_from(data, 8)
        try:
            body = zlib.decompress(data[8 + LIST_HEADER.size:])
        except zlib.error as error:
            raise ValueError(f'{path}: {error}') from None
        if len(body) != size:
            raise ValueError(f'{path}: body of {len(body)} bytes, {size} in the header')
        at = 0
    else:
        raise ValueError(f'{path}: list version {list_version}')
    def u32():
        nonlocal at
        if at + 4 > len(body):
            raise ValueError(f'{path}: truncated')
        at += 4
        return struct.unpack_from('<I', body, at - 4)[0]
    def blob():
        nonlocal at
        size = u32()
        at += size
        if at > len(body):
            raise ValueError(f'{path}: truncated')
        return body[at - size:at]
    out = PipelineList(versions)
    if list_version == 1:
        level_records = [out.add_record(blob()) for _ in range(records)]
        level_keys = []
        for _ in range(keys):
            blob()  # the name: the runner names a key by its contents
            level_keys.append(out.add_key(blob()))
        out.sections[0] = (level_records, level_keys)
    else:
        for _ in range(records):
            if out.add_record(blob()) != len(out.records) - 1:
                raise ValueError(f'{path}: a record listed twice')
        for _ in range(keys):
            if out.add_key(blob()) != len(out.keys) - 1:
                raise ValueError(f'{path}: a key listed twice')
        for _ in range(sections):
            level, nrecords, nkeys = u32(), u32(), u32()
            if level in out.sections or level > MAX_LEVEL:
                raise ValueError(f'{path}: section {level} twice or out of range')
            indices = [u32() for _ in range(nrecords + nkeys)]
            if any(i >= len(out.records) for i in indices[:nrecords]) or \
                    any(i >= len(out.keys) for i in indices[nrecords:]):
                raise ValueError(f'{path}: section {level} lists an entry the list lacks')
            out.sections[level] = (indices[:nrecords], indices[nrecords:])
    if at != len(body):
        raise ValueError(f'{path}: trailing bytes')
    return out


def write_list(path, plist):
    body = bytearray()
    for record in plist.records:
        body += struct.pack('<I', len(record)) + record
    for key in plist.keys:
        body += struct.pack('<I', len(key)) + key
    for level in sorted(plist.sections):
        records, keys = plist.sections[level]
        body += struct.pack(f'<3I{len(records)}I{len(keys)}I', level, len(records), len(keys), *records, *keys)
    out = LIST_MAGIC + LIST_HEADER.pack(LIST_VERSION, *plist.versions, len(plist.records), len(plist.keys),
                                        len(plist.sections), len(body)) + zlib.compress(bytes(body), 9)
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(out)


def check_list(path):
    """Parses every entry of a list and returns (records, keys); ValueError on anything like shader code."""
    plist = read_list(path)
    if 0 not in plist.sections:
        raise ValueError(f'{path}: no start section')
    for record in plist.records:
        if record_versions(record) != plist.versions:
            raise ValueError('a record of other versions')
        parse_record(record)
    for key in plist.keys:
        if struct.unpack_from('<I', key)[0] != plist.versions[3] or (not key_stages(key)) or \
                len(key) > plist.versions[4] + 16:
            raise ValueError('a key that is not a stripped key')
    for level in plist.sections:
        records = plist.section_records(level)
        if len(records) != len(plist.sections[level][0]):
            raise ValueError(f'section {level}: two records of one permutation')
        for key in plist.section_keys(level):
            if any(h not in records for h in key_stages(key)):
                raise ValueError(f'section {level}: a key uses a shader the section has no record of')
    data = Path(path).read_bytes()
    body = zlib.decompress(data[8 + LIST_HEADER.size:])
    for blob in (data, body):
        if b'OrbShdr' in blob:
            raise ValueError(f'{path}: holds a shader binary footer (OrbShdr)')
        # Dwords at any byte offset: entries are not 4-byte aligned.
        for shift in range(4):
            words = set(struct.unpack_from(f'<{(len(blob) - shift) // 4}I', blob, shift))
            for marker, what in ((SPIRV_MAGIC, 'SPIR-V'), (GCN_FIRST, 'GCN code'), (SHDR, 'a Shdr header')):
                if marker in words:
                    raise ValueError(f'{path}: holds what looks like {what}')
    return plist.counts()


def read_cache(cache):
    """(versions, {permutation hash: record}, [stripped keys whose stages all have a record]) of a cache
    folder; versions None when it has no records."""
    return read_blobs({path.name: path.read_bytes() for path in sorted(cache.glob('*'))
                       if path.suffix in ('.rec', '.key')})


def read_report(report, serial):
    """read_cache() of the cache an F8 bug report carries (its zip's shaders/<serial>/: .rec and .key)."""
    folder = f'shaders/{serial}/'
    with zipfile.ZipFile(report) as z:
        return read_blobs({name[len(folder):]: z.read(name) for name in sorted(z.namelist())
                           if name.startswith(folder) and '/' not in name[len(folder):]
                           and name.endswith(('.rec', '.key'))})


def read_blobs(files):
    """read_cache() of {file name: bytes}."""
    by_version = {}
    for name, record in sorted(files.items()):
        versions = record_versions(record) if name.endswith('.rec') else None
        if versions:
            by_version.setdefault(versions, {})[perm_hash(*record_perm(record))] = record
    if not by_version:
        return None, {}, []
    versions = max(by_version, key=lambda v: len(by_version[v]))
    for other in by_version:
        if other != versions:
            print(f'Skipped {len(by_version[other])} records of other cache versions {other}')
    records, keys = by_version[versions], []
    for name, key in sorted(files.items()):
        if not (name.endswith('.key') and name[:2] in ('g_', 'c_')):
            continue
        if len(key) < 16 or struct.unpack_from('<I', key)[0] != versions[3]:
            continue
        stages = key_stages(key)
        if stages and all(h in records for h in stages):
            try:
                keys.append(strip_key(key, versions[4]))
            except ValueError as error:
                print(f'Skipped {name}: {error}')
    return versions, records, keys


def merge_into(out, versions, sources):
    """Merges sources [(level, records, keys)] into the list at `out`; returns the PipelineList."""
    plist = read_list(out) if out.is_file() else None
    if plist is not None and plist.versions != versions:
        print(f'{out} was made for cache versions {plist.versions}; the input has {versions}: replaced')
        plist = None
    plist = plist or PipelineList(versions)
    plist.section(0)
    for level, records, keys in sources:
        before = plist.counts(level)
        plist.merge(level, records, keys)
        after = plist.counts(level)
        print(f'Section {level}: {after[0]} records (+{after[0] - before[0]}), '
              f'{after[1]} keys (+{after[1] - before[1]})')
    write_list(out, plist)
    return plist


def export(cache, out, level=0):
    """Merges the cache into section `level` of the list at `out`; returns (records, keys, new records,
    new keys) of that section."""
    versions, records, keys = read_cache(cache)
    if versions is None:
        if not out.is_file():
            raise SystemExit(f'{cache}: no shader records (play with a build that records them)')
        print(f'{cache}: no shader records; {out} left as it is')
        return read_list(out).counts(level) + (0, 0)
    before = read_list(out).counts(level) if out.is_file() and read_list(out).versions == versions else (0, 0)
    after = merge_into(out, versions, [(level, records, keys)]).counts(level)
    return after + (after[0] - before[0], after[1] - before[1])


def merge_reports(reports, serial, out, level=0):
    """Merges the caches F8 bug reports carry (zips) into section `level` of the list at `out`, each
    report as its own cache (its own numbering); reports without the serial's records are skipped."""
    sources, versions = [], None
    for report in reports:
        v, records, keys = read_report(report, serial)
        if v is None:
            print(f'{report}: no shader records of {serial}')
            continue
        if versions not in (None, v):
            print(f'{report}: made for cache versions {v}, not {versions}: skipped')
            continue
        versions = v
        sources.append((level, records, keys))
    if not sources:
        raise SystemExit('no report holds shader records')
    return merge_into(out, versions, sources)


def merge_list(source, out, level=None):
    """Merges another list into the list at `out` (every section of it into `level` when given)."""
    other = read_list(source)
    sources = [(level if level is not None else lv, other.section_records(lv), other.section_keys(lv))
               for lv in sorted(other.sections)]
    return merge_into(out, other.versions, sources)


def key_signature(key, records):
    """What a key is whatever its permutations are numbered: kind, its stages' shader hashes and
    the rest of its state."""
    count = 1 if is_compute(key) else STAGES
    stages = struct.unpack_from(f'<{count}Q', key, 8)
    shaders = tuple(record_perm(records[h])[0] if h else 0 for h in stages)
    return (is_compute(key), shaders, key[8 + 8 * count:])


def promote(plist, share=0.5):
    """Moves to section 0 the keys (with their records) that more than `share` of the level
    sections hold: what every planet draws (the hero, the HUD, menus) is built at the start. The
    level sections keep the rest and the records it uses. Returns the number of keys moved."""
    levels = [lv for lv in plist.sections if lv]
    if len(levels) < 2:
        return 0
    seen = {}
    per_level = {}
    for lv in levels:
        records = plist.section_records(lv)
        sigs = {}
        for i in plist.sections[lv][1]:
            sigs.setdefault(key_signature(plist.keys[i], records), []).append(i)
        per_level[lv] = (records, sigs)
        for sig in sigs:
            seen[sig] = seen.get(sig, 0) + 1
    need = max(2, int(len(levels) * share) + 1)
    common = {sig for sig, n in seen.items() if n >= need}
    if not common:
        return 0
    start = plist.section_records(0)
    moved = {key_signature(plist.keys[i], start) for i in plist.sections[0][1]} & common
    for lv in levels:
        records, sigs = per_level[lv]
        # Once each: the first level that has a key gives its copy.
        keys = [plist.keys[i] for sig in sigs if sig in common and sig not in moved for i in sigs[sig]]
        used = {h for key in keys for h in key_stages(key)}
        plist.merge(0, {h: records[h] for h in used}, keys)
        kept = [i for sig, idx in sigs.items() if sig not in common for i in idx]
        kept_used = {h for i in kept for h in key_stages(plist.keys[i])}
        plist.sections[lv] = ([plist.record_at[records[h]] for h in sorted(kept_used)], kept)
        moved |= common & set(sigs)
    return len(common)


def rebuild(folder, out):
    """The shipped list from a harvest folder: section 0 of `out` as it is (version 1 or 2) and
    folder/common.bin merged into it, each folder/L<n>.bin as section n (in place of the old one),
    then promote(). Run again as the folder grows: the same inputs give the same list."""
    sources = []
    base = read_list(out) if out.is_file() else None
    if base:
        sources.append((0, base.section_records(0), base.section_keys(0), base.versions))
    if (folder / 'common.bin').is_file():
        other = read_list(folder / 'common.bin')
        for lv in sorted(other.sections):
            sources.append((0, other.section_records(lv), other.section_keys(lv), other.versions))
    for path in sorted(folder.glob('L*.bin'), key=lambda p: int(p.stem[1:]) if p.stem[1:].isdigit() else 99):
        if not path.stem[1:].isdigit() or not 1 <= int(path.stem[1:]) <= MAX_LEVEL:
            continue
        other = read_list(path)
        for lv in sorted(other.sections):
            sources.append((int(path.stem[1:]), other.section_records(lv), other.section_keys(lv), other.versions))
    if not sources:
        raise SystemExit(f'{folder}: nothing to build from')
    versions = max({s[3] for s in sources}, key=lambda v: sum(len(s[1]) for s in sources if s[3] == v))
    plist = PipelineList(versions)
    plist.section(0)
    for level, records, keys, v in sources:
        if v != versions:
            print(f'Skipped a section {level} input made for cache versions {v}')
            continue
        plist.merge(level, records, keys)
    moved = promote(plist)
    # Drop what no section lists any more.
    final = PipelineList(versions)
    for lv in sorted(plist.sections):
        final.merge(lv, plist.section_records(lv), plist.section_keys(lv))
    write_list(out, final)
    for lv in sorted(final.sections):
        r, k = final.counts(lv)
        print(f'Section {lv}: {r} records, {k} keys')
    print(f'{moved} pipelines most levels share moved to section 0')
    return final


def read_classes(path, plist, size):
    """The classes file the runner wrote for this list (RNC_PREBUILD_CLASSES, ClassifyList in
    rnc_prebuild.cpp): ([translation index or None per record], {(level, key index): name or None}).
    ValueError if it was made from another list (`size`: the list file's bytes)."""
    lines = Path(path).read_text().splitlines()
    head = lines[0].split() if lines else []
    if head[:2] != ['rnc-prebuild-classes', '1'] or \
            [int(v) for v in head[2:]] != [len(plist.records), len(plist.keys), size]:
        raise ValueError(f'{path}: made from another list (records, keys, bytes: {head[2:]}; this list '
                         f'{len(plist.records)} {len(plist.keys)} {size})')
    classes, names = [None] * len(plist.records), {}
    for line in lines[1:]:
        kind, *fields = line.split()
        if kind == 'r':
            index, shader, perm, translation = int(fields[0]), int(fields[1], 16), int(fields[2]), int(fields[3])
            if record_perm(plist.records[index]) != (shader, perm):
                raise ValueError(f'{path}: record {index} is another permutation')
            classes[index] = translation if translation >= 0 else None
        elif kind == 'k':
            names[(int(fields[0]), int(fields[1]))] = None if fields[2] == '-' else fields[2]
    return classes, names


def dedupe(plist, classes, names):
    """The list with one record per translation and one key per name the runner gives it.

    The runner builds a program the cache lacks from all its records in list order and numbers
    its distinct translations 0.. by StageSpecialization equality (SectionState::Write); records
    of one translation are one permutation to it, and of a program the cache has, it matches each
    record to the saved permutation it equals (SectionState::Match). Keys it saves by name: c_ and
    the permutation, or g_ and the hash of the GraphicsPipelineKey with the cache's permutations
    as stages (BuildListSection); a second key of one name is "in the cache". Harvest runs record
    one translation many times over (V# addresses, user data, flattened descriptors differ while
    the parts StageSpecialization compares do not), and which ones translate alike only the
    translation tells, from the shader code the list does not hold: the runner classifies
    (`classes`, `names`: read_classes()). Here each program's records become its translations,
    numbered as the runner numbers them, each as the first record (list order) that translates
    to it; a record the runner could not classify (not in the dump, failed) stays, after them.
    Each section keeps the translations its records were, its keys renamed to them, the first key
    of each name. The records stay in list order, so the runner numbers them as before."""
    count = {}
    for i, record in enumerate(plist.records):
        if classes[i] is not None:
            shader = record_perm(record)[0]
            count[shader] = max(count.get(shader, 0), classes[i] + 1)
    new_of, first = [], {}  # record -> (shader, index) it becomes; that -> its first record
    for i, record in enumerate(plist.records):
        shader = record_perm(record)[0]
        if classes[i] is None:
            index = count.get(shader, 0)
            count[shader] = index + 1
        else:
            index = classes[i]
        new_of.append((shader, index))
        first.setdefault((shader, index), i)
    used = {new_of[i] for records, _ in plist.sections.values() for i in records}
    out = PipelineList(plist.versions)
    at = {}
    for perm, i in sorted(first.items(), key=lambda item: item[1]):
        if perm in used:
            at[perm] = out.add_record(renumber(plist.records[i], perm[1]))
    for level in sorted(plist.sections):
        records, keys = plist.sections[level]
        section_records, section_keys = out.section(level)
        renamed = {}
        for i in records:
            renamed[perm_hash(*record_perm(plist.records[i]))] = perm_hash(*new_of[i])
            if at[new_of[i]] not in section_records:
                section_records.append(at[new_of[i]])
        seen = set()  # names, and the blobs of keys without one
        for k in keys:
            key = rename_stages(plist.keys[k], renamed)
            name = names.get((level, k)) or key
            if name not in seen and key not in seen:
                seen.update((name, key))
                section_keys.append(out.add_key(key))
    return out


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--serial', default='CUSA01047')
    p.add_argument('--version', choices=['01.00', '01.09'], default='01.00',
                   help='whose cache and list: 01.09 for game 1.09 (<serial>-01.09)')
    p.add_argument('--cache', type=Path)
    p.add_argument('--merge', type=Path, help='merge this list instead of a cache')
    p.add_argument('--report', type=Path, nargs='+', metavar='ZIP',
                   help='merge the caches of F8 bug reports (shaders/<serial>/ in each zip) instead')
    p.add_argument('--level', type=int, choices=range(MAX_LEVEL + 1), metavar='N',
                   help='the section: 0 the start (default), N the LevelEnum built on its loading screen')
    p.add_argument('--out', type=Path)
    p.add_argument('--check', type=Path, help='parse and check a list instead')
    p.add_argument('--rebuild', type=Path, metavar='DIR',
                   help='make --out again from its section 0, DIR/common.bin and DIR/L<n>.bin (rebuild())')
    p.add_argument('--dedupe', type=Path, metavar='CLASSES',
                   help='keep one record per translation and one key per name in --out, from the classes '
                        'file the runner wrote for it (RNC_PREBUILD_CLASSES; dedupe())')
    a = p.parse_args()
    if a.check:
        plist = read_list(a.check)
        records, keys = check_list(a.check)
        print(f'{a.check}: {records} shader records, {keys} pipeline keys, no shader code')
        for level in sorted(plist.sections):
            r, k = plist.counts(level)
            print(f'  section {level}: {r} records, {k} keys')
        return
    serial = a.serial + ('-01.09' if a.version == '01.09' else '')
    out = a.out or PORT / 'assets' / 'pipelines' / f'{serial}.bin'
    if a.dedupe:
        plist = read_list(out)
        final = dedupe(plist, *read_classes(a.dedupe, plist, out.stat().st_size))
        write_list(out, final)
        for lv in sorted(final.sections):
            print(f'Section {lv}: {plist.counts(lv)[0]} -> {final.counts(lv)[0]} records, '
                  f'{plist.counts(lv)[1]} -> {final.counts(lv)[1]} keys')
    elif a.rebuild:
        rebuild(a.rebuild, out)
    elif a.report:
        merge_reports(a.report, serial, out, a.level or 0)
    elif a.merge:
        merge_list(a.merge, out, a.level)
    else:
        export(a.cache or default_cache(serial), out, a.level or 0)
    records, keys = check_list(out)
    print(f'{out}: {records} shader records, {keys} pipeline keys, {out.stat().st_size} bytes')


if __name__ == '__main__':
    main()
