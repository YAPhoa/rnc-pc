#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Fetch the FSR 4 add-on's model files (upscaler=fsr4) into the add-on folder.

    python tools/fetch_fsr4_models.py [--out out/fsr4] [--from DIR]

The files (SPIR-V passes and INT8 weights of the FSR 4 v07 model: the 1080 output tier and the
2160 tier for output_resolution above 1080p, ~28 MB)
are listed with their SHA-256 in tools/fsr4_models.sha256 and downloaded from a pinned commit of
FireBurn/Q2RTX (or copied from a local checkout of its baseq2/fsr4_shaders with --from). They are
generated from AMD's MIT-licensed FSR 4 source; LICENSE-FSR4-v07.txt comes with them. Nothing is
written unless every file matches its hash. They stay out of the repository.
"""
import argparse
import hashlib
from pathlib import Path
import sys
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
LIST = ROOT / 'tools' / 'fsr4_models.sha256'
COMMIT = 'ae8d628fae208813172446d1e49ed94150b04658'
URL = f'https://raw.githubusercontent.com/FireBurn/Q2RTX/{COMMIT}/baseq2/fsr4_shaders/'


def entries():
    for line in LIST.read_text().splitlines():
        if line and not line.startswith('#'):
            digest, name = line.split(None, 1)
            yield digest, name


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--out', type=Path, default=ROOT / 'out' / 'fsr4')
    parser.add_argument('--from', dest='source', type=Path, help='local baseq2/fsr4_shaders folder')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    fetched = 0
    for digest, name in entries():
        target = args.out / name
        if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == digest:
            continue
        if args.source:
            data = (args.source / name).read_bytes()
        else:
            with urllib.request.urlopen(URL + name, timeout=60) as response:
                data = response.read()
        if hashlib.sha256(data).hexdigest() != digest:
            sys.exit(f'{name}: SHA-256 mismatch, nothing more written')
        tmp = target.with_suffix(target.suffix + '.tmp')
        tmp.write_bytes(data)
        tmp.replace(target)
        fetched += 1
    print(f'FSR 4 model files: {fetched} fetched, all present in {args.out}')


if __name__ == '__main__':
    main()
