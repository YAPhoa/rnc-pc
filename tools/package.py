#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Assembles the release folder (dist/) from the build, and optionally zips it.

    python tools/package.py [--out dist] [--python EMBEDDABLE] [--zip] [--debug]

On Linux the same folder holds rnc-pc and rnc-pc-setup (rpath $ORIGIN/lib), the
shared libraries they need in lib/ (ldd, less the host's: glibc, libstdc++, Vulkan, the display
and audio stacks, which must match its drivers), rnc-pc.png for the desktop entry and
prepare/ without Python: the setup runs the system's python3. --zip writes <release>-linux-x64.tar.gz
(and -symbols, -debug), which keeps the files' exec bits and symlinks. Needs ldd, patchelf and strip.

The folder is what a player unpacks: they need neither this repo nor MSYS2. They run
rnc-pc-setup.exe, which prepares the game image from their own dump (prepare/run.py), and then
start rnc-pc.exe or the desktop shortcut it offers.

    rnc-pc.exe, rnc-pc-setup.exe (debug info stripped), the DLLs the game needs
                    (from MSYS2 CLANG64)
    release.txt     this release; the setup stamps the image it prepares with it (src/launch.c)
    assets/pipelines/
                    the pipeline lists (tools/rnc_pipeline_list.py): the first start of a shader cache
                    builds their shaders from the player's dump (no shader code is shipped)
    README.txt, LICENSE.txt
    prepare/        run.py, scripts/, the patch assets and settings.example.ini, run by the setup;
                    prepare/python/ holds Python for it when --python names the python.org
                    "embeddable package" (folder or .zip); otherwise the player needs Python 3.10+.

--debug packages for chasing a bug on someone's PC instead: the exes keep their debug info and
diagnose/ holds the glitch kit (packaging/windows/diagnose: start.bat arms the frame capture,
optimization toggles and reload trigger). Its zip is <release>-windows-x64-debug.zip. A plain --zip also
writes <release>-windows-x64-symbols.zip with the unstripped exes, which resolve the exe+0x... offsets of a
player's rnc-pc.log (llvm-addr2line -fe rnc-pc.exe 0x140000000+offset).

Archive names end in the system and architecture (windows-x64, linux-x64): launchers that install
from GitHub releases, such as Quiver Launcher, pick the file for a computer by its name.

What the setup adds later (game/, paths.ini, settings.ini) and what the kit writes (diagnose/
captures, its log) is left alone, so dist/ also works as the developer's own install. Never ship
game/: it is built from a player's own dump.
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import time
import zipfile

PORT = Path(__file__).resolve().parent.parent
LINUX = sys.platform.startswith('linux')
EXES = ('rnc-pc', 'rnc-pc-setup') if LINUX else ('rnc-pc.exe', 'rnc-pc-setup.exe')
# In every archive's name, after the release: what launchers tell a download's computer by.
PLATFORM = 'linux-x64' if LINUX else 'windows-x64'
# Linux libraries the host provides: bundled, they break its GPU drivers, display connection or audio
# (libstdc++ too: Mesa needs the one it was built with, at least as new as this build's).
HOST_LIBS = re.compile(r'^(linux-vdso|ld-linux.*|libc|libm|libdl|librt|libpthread|libresolv|libutil|libnsl|libanl'
                       r'|libstdc\+\+|libgcc_s|libvulkan|libGL|libGLX|libGLdispatch|libEGL|libOpenGL|libgbm|libdrm.*'
                       r'|libX11|libX11-xcb|libxcb.*|libXau|libXdmcp|libXext|libXfixes|libXrender|libXi|libXcursor'
                       r'|libXrandr|libwayland-.*|libasound|libudev|libpulse.*|libfontconfig|libfreetype'
                       r'|libnvidia-.*|libcuda|libz)\.so')
ICON = PORT / 'packaging' / 'windows' / 'rnc-pc.ico'
# What prepare/run.py needs: the scripts, the assets they read and the template of settings.ini.
PREPARE_FILES = ['run.py', 'settings.example.ini', *sorted(f'scripts/{p.name}' for p in (PORT / 'scripts').glob('*.py')),
                 *sorted(f'assets/prompts/{p.parent.name}/{p.name}' for p in (PORT / 'assets' / 'prompts').glob('*/*.bc7'))]
# The glitch kit that --debug ships in diagnose/.
DIAGNOSE = PORT / 'packaging' / 'windows' / 'diagnose'

README = """Ratchet & Clank (PS4) on PC
Release {release}

You need a decrypted dump of your own copy of the game (PS4, CUSA01047): the folder with
eboot.bin, sce_module, sce_sys and asset_archive. No game files are included.
Supported game versions: 1.00 (the dump) and 1.09 (the dump with its decrypted 1.09 update).
Keep the update as its own folder next to the dump, named like it plus -patch (CUSA01047 and
CUSA01047-patch): setup finds it there. Other versions start but are untested: 1.01 to 1.08 get
1.00's handling, later ones 1.09's; features whose code differs are off and errors in them are
not handled (setup and rnc-pc.log say so).

1. Run rnc-pc-setup.exe. Pick the game folder, its update folder for 1.09 (empty: the -patch
   folder next to it, if any; none: 1.00) and where your saves go, then press Install.
   It prepares the game from your dump (a few seconds) and offers a desktop shortcut.
2. Press Play Game, or later start rnc-pc.exe or the shortcut.

Run rnc-pc-setup.exe again to change the game, update or save folder. After unpacking a newer release
over this folder, run it once more: it keeps your folders and settings.

settings.ini (below) also sets the size of the picture (output_resolution: 1080p, 1440p, 4k or auto)
and an optional, experimental upscaler (upscaler: FSR 3.1, FSR 4 in fsr4\\, AMD FSR 4.1 in amd_fsr\\,
or DLSS/DLAA); each key is explained there. DLSS is not included (NVIDIA's files are not redistributed).
To add it, build rnc_dlss.dll from this release's source with NVIDIA's DLSS SDK
(github.com/NVIDIA/DLSS) and copy it and the SDK's nvngx_dlss.dll into this folder (the project
README's "Adding DLSS" says how).

settings.ini (made by the setup) holds the window, audio and control options; the game copies it
into your save folder, and that copy is the one read at start: edit it while the game is closed.
If the game stops, the reason is in
rnc-pc.log, in the log folder of your save folder. Shader caches are kept per PC in
%LOCALAPPDATA%\\rnc-pc.

Needs Windows 10/11 x64, a CPU with AVX and a GPU with Vulkan 1.3.{python_note}
Source and license (GPL-2.0-or-later): see LICENSE.txt.
{debug_note}"""
LINUX_README = """Ratchet & Clank (PS4) on PC (Linux)
Release {release}

You need a decrypted dump of your own copy of the game (PS4, CUSA01047): the folder with
eboot.bin, sce_module, sce_sys and asset_archive. No game files are included.
Supported game versions: 1.00 (the dump) and 1.09 (the dump with its decrypted 1.09 update).
Keep the update as its own folder next to the dump, named like it plus -patch (CUSA01047 and
CUSA01047-patch): setup finds it there. Other versions start but are untested: 1.01 to 1.08 get
1.00's handling, later ones 1.09's; features whose code differs are off and errors in them are
not handled (setup and rnc-pc.log say so).

1. Run rnc-pc-setup (from a file manager, or ./rnc-pc-setup). In its window pick the game
   folder, its update folder (empty: the -patch folder next to it; none: 1.00) and where your saves
   go, then press Install. It prepares the game from your dump (a few seconds) and offers an entry
   in your application menu (Steam's "Add a Non-Steam Game" lists it too). With no display it asks
   in the terminal instead. It also takes:
   ./rnc-pc-setup --game <dump> [--update <folder>|--no-update] [--save <folder>]
2. Start the game from the menu entry, or run ./rnc-pc.

Run rnc-pc-setup again to change the game, update or save folder. After unpacking a newer release
over this folder, run it once more: it keeps your folders and settings.

settings.ini (below) also sets the size of the picture (output_resolution: 1080p, 1440p, 4k or auto)
and an optional, experimental upscaler (upscaler: FSR 3.1, FSR 4 in fsr4/, AMD FSR 4.1 in amd_fsr/,
or DLSS/DLAA); each key is explained there. DLSS is not included (NVIDIA's files are not redistributed).
To add it, build rnc_dlss.so from this release's source with NVIDIA's DLSS SDK
(github.com/NVIDIA/DLSS) and copy it and the SDK's libnvidia-ngx-dlss.so.* into this folder (the
project README's "Adding DLSS" says how).

settings.ini (made by the setup) holds the window, audio and control options; the game copies it
into your save folder, and that copy is the one read at start: edit it while the game is closed.
If the game stops, the reason is in
rnc-pc.log, in the log folder of your save folder. Shader caches are kept per PC in
~/.cache/rnc-pc.

Needs Linux x86-64 with glibc 2.39 or newer (SteamOS 3.7, Ubuntu 24.04, Debian 13, Fedora 40 or
newer), python3 3.10+ for the setup, a CPU with AVX and a GPU with a Vulkan 1.3 driver.
Source and license (GPL-2.0-or-later): see LICENSE.txt.
"""
PYTHON_NOTE = '\nThe setup needs Python 3.10 or newer (python.org) to prepare the game.'
DEBUG_NOTE = """
This is a debugging build. To catch a rendering glitch, start the game with diagnose\\start.bat
(its log goes to diagnose\\rnc-pc.log). While the glitch shows, run 1-capture.bat, then
2-optimizations-off.bat, then 3-reload.bat, noting after each whether the glitch changed. Restart
the game afterwards, and send the diagnose folder (log and captures).
"""


def pe_imports(path):
    """The DLLs a PE file imports, normal and delay-loaded."""
    data = path.read_bytes()
    fh = struct.unpack_from('<I', data, 0x3C)[0] + 4
    sections, opt_size = struct.unpack_from('<H', data, fh + 2)[0], struct.unpack_from('<H', data, fh + 16)[0]
    opt = fh + 20
    if struct.unpack_from('<H', data, opt)[0] != 0x20B:
        raise SystemExit(f'{path}: not a 64-bit PE file')
    table = opt + opt_size

    def offset(rva):
        for i in range(sections):
            vsize, va, raw, ptr = struct.unpack_from('<4I', data, table + i * 40 + 8)
            if va <= rva < va + max(vsize, raw):
                return ptr + rva - va
        raise SystemExit(f'{path}: bad import table')

    names = []
    # Import descriptors are 20 bytes with the name at +12; delay-load descriptors 32 with it at +4.
    for directory, size, name_at in ((1, 20, 12), (13, 32, 4)):
        rva = struct.unpack_from('<I', data, opt + 112 + directory * 8)[0]
        if not rva:
            continue
        at = offset(rva)
        while (name := struct.unpack_from('<I', data, at + name_at)[0]):
            start = offset(name)
            names.append(data[start:data.index(b'\0', start)].decode('ascii'))
            at += size
    return names


def dll_closure(exes, bin_dir):
    """The DLLs `exes` need from MSYS2, and theirs. What Windows has (System32, API sets) stays
    Windows': vulkan-1.dll is the driver's, as when run.py starts the game, also on a build machine
    without a GPU driver (CI), where System32 has none."""
    system = Path(os.environ.get('SYSTEMROOT', r'C:\Windows')) / 'System32'
    queue, seen, found, missing = [name for exe in exes for name in pe_imports(exe)], set(), [], []
    while queue:
        name = queue.pop(0)
        key = name.lower()
        if (key in seen or key.startswith(('api-ms-', 'ext-ms-')) or key == 'vulkan-1.dll'
                or (system / name).exists()):
            continue
        seen.add(key)
        source = bin_dir / name
        if not source.is_file():
            missing.append(name)
            continue
        found.append(source)
        queue += pe_imports(source)
    if missing:
        raise SystemExit(f'Not in {bin_dir}: {", ".join(missing)} (packages in docs/building.md)')
    return found


def linux_tool(*names):
    for name in names:
        if (path := shutil.which(name)):
            return path
    raise SystemExit(f'Need {names[0]} (packaging/linux/ci-deps.sh installs it).')


def so_closure(exes):
    """The shared libraries `exes` load, theirs included (ldd lists them all), less the host's."""
    found, missing = {}, []
    for exe in exes:
        listing = subprocess.run(['ldd', str(exe)], capture_output=True, text=True, check=True).stdout
        for name, path in re.findall(r'^\s*(\S+)\s+=>\s+(\S+)', listing, re.MULTILINE):
            if HOST_LIBS.match(name):
                continue
            if path == 'not':
                missing.append(name)
            else:
                found[name] = Path(path)
    if missing:
        raise SystemExit(f'ldd cannot find {", ".join(sorted(set(missing)))}')
    return [found[name] for name in sorted(found)]


def set_rpath(path, rpath):
    """Bundled libraries find each other through their own RUNPATH: the exe's applies to its direct
    dependencies only."""
    subprocess.run([linux_tool('patchelf'), '--set-rpath', rpath, str(path)], check=True)


def min_glibc(paths):
    """The newest GLIBC_ symbol version the files use: the oldest glibc they start on."""
    objdump = shutil.which('objdump') or shutil.which('llvm-objdump-18')
    if not objdump:
        return None
    versions = set()
    for path in paths:
        dump = subprocess.run([objdump, '-T', str(path)], capture_output=True, text=True).stdout
        versions |= set(re.findall(r'GLIBC_(2\.[0-9.]+)', dump))
    return max(versions, key=lambda v: tuple(map(int, v.split('.'))), default=None)


def ico_png(ico, size=256):
    """The PNG frame of `size` pixels in a .ico (the desktop entry's icon)."""
    data = ico.read_bytes()
    for i in range(struct.unpack_from('<H', data, 4)[0]):
        width, _, _, _, _, _, length, offset = struct.unpack_from('<BBBBHHII', data, 6 + 16 * i)
        if (width or 256) == size and data[offset:offset + 8] == b'\x89PNG\r\n\x1a\n':
            return data[offset:offset + length]
    raise SystemExit(f'{ico}: no {size}px PNG frame')


def release_name():
    """rnc-pc-<commit> (v1.0.6, or v1.0.6-3-g1a2b3c4 after the tag), or -<commit>-dirty-<date>-<time>
    for uncommitted work: what release.txt and the zip are named after. Two releases from one dirty
    tree differ by the packaging time, so the launcher asks for the setup again after either is
    unpacked; a commit names its release by itself."""
    def git(*args):
        return subprocess.run(['git', *args], cwd=PORT, capture_output=True, text=True).stdout.strip()
    described = git('describe', '--tags', '--always', '--dirty') or 'unknown'
    if described.endswith('-dirty'):
        described += time.strftime('-%Y-%m-%d-%H%M')
    return f'rnc-pc-{described}'


def copy(source, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)


def strip(source, target, bin_dir, mode='--strip-all'):
    """Copies an exe without its debug info (RelWithDebInfo DWARF is ~95% of rnc-pc.exe).
    Crash logs give exe+offset, which the unstripped build resolves."""
    target.parent.mkdir(parents=True, exist_ok=True)
    tool = linux_tool('llvm-strip-18', 'llvm-strip', 'strip') if LINUX else str(bin_dir / 'llvm-strip.exe')
    subprocess.run([tool, mode, '-o', str(target), str(source)], check=True)


def embeddable_python(source, target):
    """Unpacks or copies the python.org embeddable package to target (python.exe at its root), the
    setup's."""
    shutil.rmtree(target, ignore_errors=True)
    if source.suffix.lower() == '.zip':
        with zipfile.ZipFile(source) as z:
            z.extractall(target)
    else:
        shutil.copytree(source, target)
    if not (target / 'python.exe').is_file():
        raise SystemExit(f'{source}: no python.exe (expected the embeddable package from python.org)')
    # Its ._pth file fixes sys.path, without the running script's folder: the setup's scripts import
    # each other (from prepare import ...), so prepare/scripts goes on it.
    for pth in target.glob('python*._pth'):
        lines = pth.read_text().splitlines()
        extra = [line for line in ('../scripts',) if line not in lines]
        pth.write_bytes(('\r\n'.join([*extra, *lines]) + '\r\n').encode())


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--out', type=Path, help='the folder to fill (default dist)')
    p.add_argument('--python', type=Path, help='Python to ship with the setup: the python.org embeddable package (folder or .zip), Windows')
    p.add_argument('--zip', action='store_true', help='also write out/<release>-<platform>.zip (.tar.gz on Linux) and its -symbols')
    p.add_argument('--debug', action='store_true', help='keep debug info in the exes and ship the diagnose/ kit')
    a = p.parse_args()
    bin_dir = Path(os.environ.get('MSYS2_ROOT', r'C:\msys64')) / 'clang64' / 'bin'
    if LINUX and a.python:
        raise SystemExit('--python is the Windows embeddable package; on Linux the setup runs the system python3.')
    for exe in EXES:
        if not (PORT / 'out' / exe).is_file():
            raise SystemExit(f'out/{exe} not found: build first (bash build.sh).')
    out = (a.out or PORT / 'dist').resolve()
    release = release_name()
    shipped = []

    def ship(source, name):
        copy(source, out / name)
        shipped.append(name)

    programs = {exe: PORT / 'out' / exe for exe in EXES}
    for name, source in programs.items():
        if a.debug:
            ship(source, name)
        else:
            strip(source, out / name, bin_dir)
            shipped.append(name)
        if LINUX:
            set_rpath(out / name, '$ORIGIN/lib')
    if LINUX:
        # The upscaler libraries loaded at run time (shipped below) bring their own dependencies
        # into lib/ too, so a new one is never left to the player's system.
        loaded = [lib for lib in (PORT / 'out' / 'libamd_fidelityfx_vk.so', PORT / 'out' / 'fsr4' / 'rnc_fsr4.so')
                  if lib.is_file()]
        libs = so_closure(list(programs.values()) + loaded)
        wanted = {lib.name for lib in libs}
        for old in (out / 'lib').glob('*') if (out / 'lib').is_dir() else ():
            if old.name not in wanted:
                old.unlink()
        for lib in libs:
            target = out / 'lib' / lib.name
            if a.debug:
                copy(lib, target)
            else:
                strip(lib, target, bin_dir, '--strip-unneeded')
            set_rpath(target, '$ORIGIN')
            shipped.append(f'lib/{lib.name}')
        (out / 'rnc-pc.png').write_bytes(ico_png(ICON))
        shipped.append('rnc-pc.png')
        dlls = libs
    else:
        # The kit's own files come and go with --debug; its captures and log stay.
        for bat in sorted(DIAGNOSE.glob('*.bat')):
            if a.debug:
                ship(bat, f'diagnose/{bat.name}')
            else:
                (out / 'diagnose' / bat.name).unlink(missing_ok=True)
        # The FSR 4 add-on (loaded at run time) too: what it needs must be beside the exe.
        dlls = dll_closure([PORT / 'out' / EXES[0]] + [lib for lib in [PORT / 'out' / 'fsr4' / 'rnc_fsr4.dll']
                                                       if lib.is_file()], bin_dir)
        wanted = {dll.name.lower() for dll in dlls}
        for old in out.glob('*.dll'):
            # DLSS (README "Adding DLSS") is added by hand and never shipped (not in `shipped`).
            dlss = old.name.lower() == 'rnc_dlss.dll' or old.name.lower().startswith('nvngx_dlss')
            if old.name.lower() not in wanted and not dlss:
                old.unlink()
        for dll in dlls:
            ship(dll, dll.name)

    prepare = out / 'prepare'
    python = prepare / 'python'
    for item in prepare.iterdir() if prepare.is_dir() else ():
        if item != python:
            shutil.rmtree(item) if item.is_dir() else item.unlink()
    for name in PREPARE_FILES:
        ship(PORT / name, f'prepare/{name}')
    if a.python:
        embeddable_python(a.python, python)
    if python.is_dir():
        shipped += [str(f.relative_to(out)).replace('\\', '/') for f in sorted(python.rglob('*')) if f.is_file()]

    # rnc: the FSR 3.1 upscaler library (third_party/fidelityfx, MIT, built by build.sh on Linux;
    # on Windows AMD's signed amd_fidelityfx_vk.dll of FidelityFX SDK v1.1.4, fetched now by
    # tools/fetch_fsr3_dll.py: pinned, SHA-256 checked, a no-op when out/ has it), loaded at run time
    # from beside the exe, with its licences. Every other upscaler falls back to it; without it (no
    # network) the upscaler setting falls back to off.
    if not LINUX and subprocess.run([sys.executable, str(PORT / 'tools' / 'fetch_fsr3_dll.py')]).returncode:
        print('FSR 3.1 left out: tools/fetch_fsr3_dll.py failed')
    upscaler = PORT / 'out' / ('libamd_fidelityfx_vk.so' if LINUX else 'amd_fidelityfx_vk.dll')
    if upscaler.is_file():
        if LINUX and not a.debug:
            # Without its debug info, as the exes: it names the build's own folders.
            strip(upscaler, out / upscaler.name, bin_dir, '--strip-unneeded')
            shipped.append(upscaler.name)
        else:
            ship(upscaler, upscaler.name)
        if LINUX:
            set_rpath(out / upscaler.name, '$ORIGIN/lib')
        ffx = PORT / 'third_party' / 'fidelityfx'
        ship(ffx / 'LICENSE.txt', 'licenses/AMD-FidelityFX-SDK-MIT.txt')
        ship(ffx / 'LICENSE-FSR-Vulkan.txt', 'licenses/FSR-Vulkan-MIT.txt')

    # rnc: the FSR 4 add-on (gpu/fsr4_addon, upscaler=fsr4) ships in the release: fsr4/ with the
    # library, the model files (tools/fetch_fsr4_models.py, run now: a no-op when out/fsr4 has
    # them) and their licences, beside the exe. Packaged only when out/fsr4 has the library and the
    # models.
    for folder in ('fsr4', 'amd_fsr'):
        shutil.rmtree(out / folder, ignore_errors=True)
    addon = PORT / 'out' / 'fsr4'
    addon_lib = addon / ('rnc_fsr4.so' if LINUX else 'rnc_fsr4.dll')
    if addon_lib.is_file():
        subprocess.run([sys.executable, str(PORT / 'tools' / 'fetch_fsr4_models.py'), '--out', str(addon)])
    if addon_lib.is_file() and (addon / 'fsr4_model_v07_i8_quality_initializers.bin').is_file():
        models = [line.split(None, 1)[1] for line in (PORT / 'tools' / 'fsr4_models.sha256').read_text().splitlines()
                  if line and not line.startswith('#')]
        for name in [addon_lib.name, 'LICENSE-FSR-Vulkan.txt'] + models:
            ship(addon / name, f'fsr4/{name}')
        if LINUX and not a.debug:
            strip(addon_lib, out / 'fsr4' / addon_lib.name, bin_dir, '--strip-unneeded')
        if LINUX:
            set_rpath(out / 'fsr4' / addon_lib.name, '$ORIGIN/../lib')
        print(f'FSR 4 add-on: fsr4/, {len(models) + 2} files')
    else:
        print('FSR 4 add-on left out: out/fsr4 lacks rnc_fsr4 or its model files (build.sh, tools/fetch_fsr4_models.py)')

    # rnc: AMD FSR 4.1 (upscaler=amdfsr4) ships in the release too: amd_fsr/ with AMD's FSR SDK
    # 2.4.0 Vulkan DLLs, fetched now by tools/fetch_amd_fsr.py (pinned, SHA-256 checked; never in
    # the repository), and the SDK's licence. On Linux also ffx-vk-linux
    # (out/gpu/amd_fsr/libffx_vk_linux.so, MIT), which runs them, with the libraries it needs that
    # the host may lack (OpenSSL's libcrypto, SPIRV-Tools) in amd_fsr/lib. Left out when the fetch
    # fails (no network) or, on Linux, when libdrm was missing at build time.
    amd_lib = PORT / 'out' / 'gpu' / 'amd_fsr' / 'libffx_vk_linux.so'
    if amd_lib.is_file() or not LINUX:
        amd_dir = PORT / 'out' / 'amd_fsr'
        fetched = subprocess.run([sys.executable, str(PORT / 'tools' / 'fetch_amd_fsr.py'), '--out', str(amd_dir)])
        if fetched.returncode == 0:
            before = len(shipped)
            for name in ['amd_fidelityfx_loader_vk.dll', 'amd_fidelityfx_upscaler_vk.dll', 'LICENSE-FidelityFX-SDK.md']:
                ship(amd_dir / name, f'amd_fsr/{name}')
            if LINUX:
                # --debug keeps the debug info here too, as for the exes.
                def keep(source, target):
                    copy(source, target) if a.debug else strip(source, target, bin_dir, '--strip-unneeded')
                keep(amd_lib, out / 'amd_fsr' / amd_lib.name)
                set_rpath(out / 'amd_fsr' / amd_lib.name, '$ORIGIN/lib')
                shipped.append(f'amd_fsr/{amd_lib.name}')
                ship(PORT / 'third_party' / 'ffx-vk-linux' / 'LICENSE', 'amd_fsr/LICENSE-ffx-vk-linux.txt')
                for lib in so_closure([amd_lib]):
                    keep(lib, out / 'amd_fsr' / 'lib' / lib.name)
                    set_rpath(out / 'amd_fsr' / 'lib' / lib.name, '$ORIGIN')
                    shipped.append(f'amd_fsr/lib/{lib.name}')
                for package, licence in [('openssl-libs', 'LICENSE.txt'), ('spirv-tools-libs', 'LICENSE')]:
                    source = Path('/usr/share/licenses') / package / licence
                    if source.is_file():
                        ship(source, f'amd_fsr/lib/LICENSE-{package}.txt')
            print(f'AMD FSR 4.1: amd_fsr/, {len(shipped) - before} files')
        else:
            print('AMD FSR 4.1 left out: tools/fetch_amd_fsr.py failed')
    else:
        print('AMD FSR 4.1 left out: ffx-vk-linux was not built (libdrm, OpenSSL or SPIRV-Tools missing)')

    # The pipeline lists (tools/rnc_pipeline_list.py): pipeline keys and shader rebuild records, no
    # shader code. The game reads assets/pipelines/<serial>.bin beside it at the first start of a cache.
    shutil.rmtree(out / 'assets' / 'pipelines', ignore_errors=True)
    for pipelines in sorted((PORT / 'assets' / 'pipelines').glob('*.bin')):
        ship(pipelines, f'assets/pipelines/{pipelines.name}')

    (out / 'release.txt').write_bytes(f'{release}\n'.encode())
    if LINUX:
        (out / 'README.txt').write_bytes(LINUX_README.format(release=release).encode())
    else:
        (out / 'README.txt').write_bytes(README.format(release=release, python_note='' if python.is_dir() else PYTHON_NOTE,
                                                       debug_note=DEBUG_NOTE if a.debug else '')
                                         .replace('\n', '\r\n').encode())
    ship(PORT / 'LICENSE', 'LICENSE.txt')
    shipped += ['release.txt', 'README.txt']
    size = sum((out / name).stat().st_size for name in shipped)
    if LINUX:
        # Every ELF file shipped: the exes, lib/, and the upscalers' libraries (fsr4/, amd_fsr/).
        glibc = min_glibc([out / name for name in shipped
                           if name in programs or name.startswith('lib/') or re.search(r'\.so(\.|$)', name)])
        print(f'{out}: {release}{" (debug)" if a.debug else ""}, {len(dlls)} libraries, {len(shipped)} files, '
              f'{size / 2**20:.0f} MiB, needs glibc {glibc or "?"}')
    else:
        print(f'{out}: {release}{" (debug)" if a.debug else ""}, {len(dlls)} DLLs, {len(shipped)} files, {size / 2**20:.0f} MiB'
              + ('' if python.is_dir() else ' (no Python: the player needs Python 3.10+)'))

    if a.zip and LINUX:
        # tar keeps the exec bits a zip would lose.
        archive = PORT / 'out' / f'{release}-{PLATFORM}{"-debug" if a.debug else ""}.tar.gz'
        with tarfile.open(archive, 'w:gz', compresslevel=9) as t:
            for name in sorted(shipped):
                t.add(out / name, f'{release}/{name}')
        print(f'{archive}: {archive.stat().st_size / 2**20:.0f} MiB')
        if not a.debug:
            symbols = PORT / 'out' / f'{release}-{PLATFORM}-symbols.tar.gz'
            with tarfile.open(symbols, 'w:gz', compresslevel=9) as t:
                for exe in EXES:
                    t.add(PORT / 'out' / exe, exe)
            print(f'{symbols}: {symbols.stat().st_size / 2**20:.0f} MiB (not for players)')
    elif a.zip:
        archive = PORT / 'out' / f'{release}-{PLATFORM}{"-debug" if a.debug else ""}.zip'
        with zipfile.ZipFile(archive, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for name in sorted(shipped):
                z.write(out / name, f'{release}/{name}')
        print(f'{archive}: {archive.stat().st_size / 2**20:.0f} MiB')
        if not a.debug:
            symbols = PORT / 'out' / f'{release}-{PLATFORM}-symbols.zip'
            with zipfile.ZipFile(symbols, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
                for exe in EXES:
                    z.write(PORT / 'out' / exe, exe)
            print(f'{symbols}: {symbols.stat().st_size / 2**20:.0f} MiB (not for players)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
