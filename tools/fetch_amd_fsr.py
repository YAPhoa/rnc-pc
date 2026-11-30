#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Fetch AMD's FSR SDK 2.4.0 Vulkan DLLs (upscaler=amdfsr4) into amd_fsr/.

    python tools/fetch_amd_fsr.py [--out out/amd_fsr] [--from DIR]

amd_fidelityfx_loader_vk.dll and amd_fidelityfx_upscaler_vk.dll (AMD-signed, ~36 MB) come from
Kits/FidelityFX/signedbin of the FidelityFX SDK at tag v2.4.0 (pinned commit below), or from a
local copy of that folder with --from, with the SDK's licence (docs/license.md: the signedbin DLLs
are among the files it lists under MIT). Windows loads them directly; on Linux
libffx_vk_linux.so (third_party/ffx-vk-linux) runs them. Nothing is written unless every file
matches its SHA-256. They never go into the repository.
"""
import argparse
import hashlib
from pathlib import Path
import sys
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
COMMIT = '7539ae8b6568ad29ed78a753404351daf3b5cca7'  # GPUOpen-LibrariesAndSDKs/FidelityFX-SDK v2.4.0
URL = f'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/{COMMIT}/Kits/FidelityFX/'
FILES = [  # SHA-256, path in the SDK, name in amd_fsr/
    ('38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9', 'signedbin/amd_fidelityfx_loader_vk.dll',
     'amd_fidelityfx_loader_vk.dll'),
    ('4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7', 'signedbin/amd_fidelityfx_upscaler_vk.dll',
     'amd_fidelityfx_upscaler_vk.dll'),
    ('32357259b965d6a8001e9e508ba60eda6034027c5923a7d226ffbaff813c2bfb', 'docs/license.md', 'LICENSE-FidelityFX-SDK.md'),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--out', type=Path, default=ROOT / 'out' / 'amd_fsr')
    parser.add_argument('--from', dest='source', type=Path, help='local Kits/FidelityFX folder of the SDK')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    fetched = 0
    for digest, path, name in FILES:
        target = args.out / name
        if target.is_file() and hashlib.sha256(target.read_bytes()).hexdigest() == digest:
            continue
        if args.source:
            data = (args.source / path).read_bytes()
        else:
            with urllib.request.urlopen(URL + path, timeout=120) as response:
                data = response.read()
        if hashlib.sha256(data).hexdigest() != digest:
            sys.exit(f'{path}: SHA-256 mismatch, nothing more written')
        tmp = target.with_suffix(target.suffix + '.tmp')
        tmp.write_bytes(data)
        tmp.replace(target)
        fetched += 1
    print(f'AMD FSR SDK 2.4.0 files: {fetched} fetched, all present in {args.out}')


if __name__ == '__main__':
    main()
