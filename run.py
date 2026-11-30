#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Ratchet & Clank (PS4, CUSA01047) on PC: prepare the game image and start the probe.

    python run.py            prepare if needed, then start the game
    python run.py check      prepare if needed, then list the PS4 imports the runtime lacks
    python run.py prepare    rebuild the game image only

Options: --game DIR (the decrypted dump; default RNC_GAME_DIR), --update DIR (a game update over it:
default RNC_UPDATE_DIR, else a folder next to the dump named like it plus -patch or -UPDATE; none:
the dump alone), --timeout SECONDS (play only),
--debug (RNC_DEBUG=1: F12 screenshot, Shift+F12 a burst of RNC_SCREENSHOT_BURST frames, default 60),
--out DIR (the game image, default out/game/<APP_VER>: one per version), --dlc DIR (one more folder of DLC next to the save's
addcont, e.g. shadPS4's addcont; default RNC_DLC_DIR). Other arguments go to rnc-pc. Saves land in
user/, shader caches in the folder every copy of the game shares (shared_cache_dir), options in
user/settings.ini, or settings.ini here until that exists (see settings.example.ini).
"""
import argparse
import collections
import os
from pathlib import Path
import shutil
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent / 'scripts'))
from rnc_game import GameFiles, find_update, handling_note  # noqa: E402

WINDOWS = sys.platform == 'win32'
EXE_SUFFIX = '.exe' if WINDOWS else ''
PORT = Path(__file__).resolve().parent
# The eboot and the modules the linker starts at boot (scripts/link_modules.py, DEFAULT_MODULES);
# the deferred ones are every other .prx in IMAGE_MODULE_DIRS.
# R&C ships only libc and Fios2 in sce_module (1.09 adds libSceNpToolkit, deferred); both start at boot.
BOOT_MODULES = ('libc.prx', 'libSceFios2.prx')
IMAGE_INPUTS = ('eboot.bin', *(f'sce_module/{name}' for name in BOOT_MODULES))
IMAGE_MODULE_DIRS = ('sce_module',)


def fail(message):
    print(message, file=sys.stderr)
    sys.exit(1)


def parse_cpu_features(output):
    """Instruction sets `rnc-pc --cpu-features` reports missing ([] when complete)."""
    for line in output.splitlines():
        if line.startswith('CPU: missing '):
            return [name.strip() for name in line[len('CPU: missing '):].split(',') if name.strip()]
    return []


def isa_rewrite_wanted(missing, env):
    """RNC_ISA_REWRITE=1 forces the ISA rewrite table, 0 disables it; otherwise the CPU decides."""
    policy = env.get('RNC_ISA_REWRITE')
    if policy in ('0', '1'):
        return policy == '1'
    return bool(missing)


def shared_cache_dir(env=os.environ):
    """Shader and pipeline caches (and the GPU library's logs): one folder per PC, shared by run.py
    and set-up copies of the game (src/launch.c), whatever their save folder.
    RNC_GPU_USER_DIR overrides it."""
    if env.get('RNC_GPU_USER_DIR'):
        return Path(env['RNC_GPU_USER_DIR'])
    if WINDOWS:
        return Path(env.get('LOCALAPPDATA') or Path.home() / 'AppData' / 'Local') / 'rnc-pc'
    return Path(env.get('XDG_CACHE_HOME') or Path.home() / '.cache') / 'rnc-pc'


def run_script(name, *args, check=True):
    command = [sys.executable, str(PORT / 'scripts' / name), *map(str, args)]
    result = subprocess.run(command, stdin=subprocess.DEVNULL, env={**os.environ, 'PYTHONIOENCODING': 'utf-8'})
    if check and result.returncode:
        sys.exit(result.returncode)
    return result.returncode


def files_of(game):
    """The game folder or a GameFiles (the game with its update over it)."""
    return game if isinstance(game, GameFiles) else GameFiles(game)


def source_stamp(files):
    """What the image in a folder was made from: source.txt there must say the same."""
    return f'game={Path(files.game).resolve()}\nupdate={Path(files.update).resolve() if files.update else ""}\n'


def default_out(files):
    """out/game/<APP_VER>: each version keeps its own image, so switching never mixes them."""
    return PORT / 'out' / 'game' / (files.version() or 'unknown')


def image_is_current(game, out):
    files = files_of(game)
    linked = out / 'boot-linked.bin'
    if not linked.is_file() or not (out / 'content.bin').is_file() or not (out / 'prompts').is_dir() or \
            not (out / 'ui_movies' / 'index.txt').is_file():
        return False
    try:
        if (out / 'source.txt').read_text(encoding='utf-8') != source_stamp(files):
            return False
    except OSError:
        return False
    built = linked.stat().st_mtime
    sources = [files.path(name) for name in IMAGE_INPUTS] + list((PORT / 'scripts').glob('*.py'))
    sources += list((PORT / 'assets' / 'prompts').glob('*/*.bc7'))
    sources += [path for folder in IMAGE_MODULE_DIRS for path in files.folder(folder) if path.suffix == '.prx']
    sources += files.inputs()
    return all(not path.is_file() or path.stat().st_mtime < built for path in sources)


def prepare(game, out, force=False):
    files = files_of(game)
    if not force and image_is_current(files, out):
        print(f'Game image is current: {out / "boot-linked.bin"}', flush=True)
        return
    out.mkdir(parents=True, exist_ok=True)
    (out / 'source.txt').unlink(missing_ok=True)  # the image is this source's only once it is complete
    game = files.args()
    if files.update:
        print(f'Game update {files.update} (version {files.version()}) over {files.game}', flush=True)
    run_script('prepare.py', *game, '--out', out)
    run_script('link_libc.py', *game, '--out', out)
    run_script('link_modules.py', *game, '--out', out, '--modules', *BOOT_MODULES)
    run_script('content_profile.py', *game, '--out', out, '--sku', 'full')
    run_script('prompts.py', *game, '--out', out)  # Xbox / keyboard button prompt glyphs
    run_script('rnc_ui_movies.py', *game, '--out', out)  # UI movies rewritten for the runner (the level map)
    (out / 'source.txt').write_bytes(source_stamp(files).encode('utf-8'))


def version_note(files, out):
    """The game's version line (from the image's analysis.json): a supported build, or which
    handling another one gets. None when the image has no report."""
    try:
        import json
        report = json.loads((out / 'analysis.json').read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return None
    version = report.get('app_version') or files.version()
    return handling_note(version, report.get('source_sha256')) or \
        f'Game {version}: a supported version (1.00 and 1.09 are)'


def find_probe():
    probe = Path(os.environ['RNC_EXE']) if os.environ.get('RNC_EXE') else PORT / 'out' / ('rnc-pc' + EXE_SUFFIX)
    if not probe.is_file():
        fail(f'{probe} not found: build it with build.sh (MSYS2 CLANG64 shell on Windows).')
    # Development builds use the MSYS2 CLANG64 DLLs (SDL3, FFmpeg, ...).
    if WINDOWS and not (probe.parent / 'SDL3.dll').is_file():
        clang64 = Path(os.environ.get('MSYS2_ROOT', r'C:\msys64')) / 'clang64' / 'bin'
        if clang64.is_dir():
            os.environ['PATH'] = f'{clang64}{os.pathsep}{os.environ.get("PATH", "")}'
    return probe


def check(probe, out):
    """--check-imports, summarized by library; the full list goes to out/missing-imports.txt."""
    result = subprocess.run([str(probe), str(out / 'boot-linked.bin'), '--check-imports'], stdin=subprocess.DEVNULL,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
    missing = [line[len('MISSING: '):] for line in result.stdout.splitlines() if line.startswith('MISSING: ')]
    (out / 'missing-imports.txt').write_text(''.join(line + '\n' for line in missing), encoding='utf-8')
    by_library = collections.defaultdict(list)
    for line in missing:
        key, _, name = line.partition(' (')
        nid, _, library = key.partition('#')
        by_library[library].append(nid if name.startswith('name not resolved') else name.rstrip(')'))
    for library, names in sorted(by_library.items(), key=lambda kv: (-len(kv[1]), kv[0])):
        shown = ', '.join(names[:6]) + (', ...' if len(names) > 6 else '')
        print(f'{len(names):4} {library:28} {shown}')
    print(f'{len(missing)} imports missing; full list: {out / "missing-imports.txt"}')
    return 1 if missing else 0


def play(probe, game, out, timeout, user, extra, dlc=None):
    env = os.environ
    files = files_of(game)
    features = subprocess.run([str(probe), '--cpu-features'], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, text=True)
    if features.returncode == 20:
        print(features.stdout, end='', flush=True)
        return 20
    isa_args = []
    if isa_rewrite_wanted(parse_cpu_features(features.stdout), env):
        if run_script('isa_rewrite.py', out / 'boot-linked.bin', '--out', out, check=False) == 0:
            isa_args = ['--isa-rewrite', str(out / 'isa-rewrite.bin')]
    # As the release's launcher: the save folder's settings.ini, else the one next to this script.
    # A first run makes that one from settings.example.ini, as the release's setup does, so there is
    # always a commented settings.ini to edit; the game copies it into the save folder at start.
    if not (user / 'settings.ini').exists() and not (PORT / 'settings.ini').exists():
        shutil.copyfile(PORT / 'settings.example.ini', PORT / 'settings.ini')
        print(f'Settings: made {PORT / "settings.ini"} from settings.example.ini')
    env.setdefault('RNC_CONFIG', str(user / 'settings.ini'))
    env.setdefault('RNC_CONFIG_DEFAULT', str(PORT / 'settings.ini'))
    command = [str(probe), str(out / 'boot-linked.bin'), '--content-profile', str(out / 'content.bin'),
               '--app0', str(files.game), *(['--app0-update', str(files.update)] if files.update else []),
               '--user', str(user), '--timeout', str(timeout), *isa_args,
               *(['--dlc', str(dlc)] if dlc else []), *extra]
    process = subprocess.Popen(command, stdin=subprocess.DEVNULL)
    try:
        return process.wait()
    except KeyboardInterrupt:
        process.terminate()
        return 130


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('command', nargs='?', choices=('play', 'check', 'prepare'), default='play')
    p.add_argument('--game', type=Path, default=os.environ.get('RNC_GAME_DIR'))
    p.add_argument('--update', default=None,
                   help='a game update over the dump (default RNC_UPDATE_DIR, else <game>-patch or <game>-UPDATE '
                        'next to it); none: the dump alone')
    p.add_argument('--timeout', type=int, default=int(os.environ.get('RNC_TIMEOUT', '0')))
    p.add_argument('--user', type=Path, default=PORT / 'user', help='saves, temp0 and data (default: user/)')
    p.add_argument('--out', type=Path, default=None, help='the game image (default: out/game/<APP_VER>)')
    p.add_argument('--debug', action='store_true',
                   help='debug mode (RNC_DEBUG=1): F12 saves the shown frame, Shift+F12 a burst of frames')
    p.add_argument('--dlc', type=Path, default=os.environ.get('RNC_DLC_DIR') or None,
                   help="one more folder of DLC, next to the save's addcont (e.g. shadPS4's addcont)")
    a, extra = p.parse_known_args()
    if a.game is None:
        fail('Pass the decrypted game dump with --game DIR or set RNC_GAME_DIR.')
    game = a.game.resolve()
    if not (game / 'eboot.bin').is_file():
        fail(f'No eboot.bin in {game} (pass --game or set RNC_GAME_DIR).')
    try:
        update = find_update(game, a.update)
    except ValueError as e:
        fail(str(e))
    files = GameFiles(game, update)
    out = (a.out or default_out(files)).resolve()
    prepare(files, out, force=a.command == 'prepare')
    note = version_note(files, out)
    if note:
        print(note, flush=True)
    if a.command == 'prepare':
        return 0
    probe = find_probe()
    # The GPU library's folder (shader caches, logs) reaches every probe run through the environment,
    # the --cpu-features one too: the shared cache, never the save folder, so test boots on a copy
    # of the save do not write to ./user.
    user = a.user.resolve()
    user.mkdir(parents=True, exist_ok=True)
    os.environ['RNC_GPU_USER_DIR'] = str(shared_cache_dir())
    # Development runs log every routine event; installed copies only faults, stops and errors.
    os.environ.setdefault('RNC_VERBOSE', '1')
    if a.debug:
        os.environ['RNC_DEBUG'] = '1'
    # The pipeline binary cache is off on the NVIDIA Linux driver only (vk_instance.cpp, CreateDevice).
    if a.command == 'check':
        return check(probe, out)
    return play(probe, files, out, a.timeout, user, extra, a.dlc.resolve() if a.dlc else None)


if __name__ == '__main__':
    sys.exit(main())
