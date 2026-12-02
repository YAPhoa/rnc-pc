#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Fetch AMD's signed FSR 3.1 DLL (upscaler=fsr3 on Windows) into out/.

    python tools/fetch_fsr3_dll.py [--out out] [--from DIR]

amd_fidelityfx_vk.dll (AMD-signed, ~9 MB) comes from PrebuiltSignedDLL of the FidelityFX SDK at
tag v1.1.4 (pinned commit below), or from a local copy of that folder with --from. Linux builds the
same library from source (third_party/fidelityfx, gpu/CMakeLists.txt RNC_BUILD_FSR3); the Windows
build uses AMD's until a MinGW build of it is checked. The SDK's MIT licence ships from
third_party/fidelityfx/LICENSE.txt (tools/package.py). Nothing is written unless the file matches
its SHA-256. It never goes into the repository.
"""
import argparse
import hashlib
from pathlib import Path
import sys
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
COMMIT = 'c6efa6bf7f2027b3ec94f28578bb5965eabb9e55'  # GPUOpen-LibrariesAndSDKs/FidelityFX-SDK v1.1.4
URL = f'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/{COMMIT}/PrebuiltSignedDLL/'
NAME = 'amd_fidelityfx_vk.dll'
DIGEST = 'a1624cc4238fef046f30c4d80ce3f47be63fc5f5373f49e3ee9edb9960f54c78'


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--out', type=Path, default=ROOT / 'out')
    parser.add_argument('--from', dest='source', type=Path, help='local PrebuiltSignedDLL folder of the SDK')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    target = args.out / NAME
    if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == DIGEST:
        print(f'FSR 3.1 DLL: already in {args.out}')
        return
    if args.source:
        data = (args.source / NAME).read_bytes()
    else:
        with urllib.request.urlopen(URL + NAME, timeout=120) as response:
            data = response.read()
    if hashlib.sha256(data).hexdigest() != DIGEST:
        sys.exit(f'{NAME}: SHA-256 mismatch, nothing written')
    tmp = target.with_suffix('.tmp')
    tmp.write_bytes(data)
    tmp.replace(target)
    print(f'FSR 3.1 DLL (FidelityFX SDK v1.1.4): fetched into {args.out}')


if __name__ == '__main__':
    main()
