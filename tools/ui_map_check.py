#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Live check of the level map's pan and zoom: how often it updates, and how fast it moves.

    python tools/ui_map_check.py --game DIR [--rates 60,30] [--keep]

For each frame rate (RNC_FRAME_RATE) it boots the game in debug mode on a copy of user/, continues
from the save (Cross from 48 s until play), opens the map (touchpad), pans right with the left stick
and zooms out with L2, and takes a burst of screenshots during each (the RNC_PAD_FILE token
screenshots=N) into a temporary folder (RNC_SCREENSHOT_DIR, under /tmp) that is deleted afterwards
unless --keep. It prints, per burst, the share of frame steps in which the map did not move (about
50 % at 60 FPS while the map ran on movie frames, about 0 % now) and its speed: the pan in pixels
per second (phase correlation between consecutive frames), the zoom as the change of the map's size
per second (both should match between rates).
Logs go to out/ui-map-check/<time>/. Needs numpy and Pillow (development machines only).
"""
import argparse
import datetime
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time

import numpy as np
from PIL import Image

PORT = Path(__file__).resolve().parent.parent
STATE = re.compile(r'Pad: game state (-?\d+)( in the front end)?')
STATS = re.compile(r'Frame stats: ([\d.]+) FPS')


class Pad:
    def __init__(self, path):
        self.path = path
        self.set([])

    def set(self, tokens):
        tmp = self.path.with_suffix('.tmp')
        tmp.write_text(' '.join(tokens) + '\n')
        os.replace(tmp, self.path)

    def tap(self, tokens, hold=0.15, gap=0.4):
        self.set(tokens); time.sleep(hold); self.set([]); time.sleep(gap)


def frames(folder):
    return sorted(folder.glob('*.png'))


def shift(a, b):
    """(dx, dy) that moves image a onto b (phase correlation, whole pixels)."""
    fa, fb = np.fft.fft2(a), np.fft.fft2(b)
    r = fa.conj() * fb
    r /= np.abs(r) + 1e-9
    c = np.fft.ifft2(r).real
    y, x = np.unravel_index(np.argmax(c), c.shape)
    h, w = c.shape
    return (x - w if x > w // 2 else x), (y - h if y > h // 2 else y)


def analyse(folder, fps, pan):
    """Pan: per consecutive pair, the map's shift (phase correlation over the map's area, the left
    part of the screen). Zoom: the map's size (the square root of its light pixels there). A step
    without a change while the stick or trigger is held is a frame the map did not move in."""
    paths = frames(folder)
    if len(paths) < 3:
        return f'{len(paths)} frames: too few'
    grey = []
    for p in paths:
        im = Image.open(p).convert('L')
        w, h = im.size
        grey.append(np.asarray(im.crop((w // 20, h // 6, 3 * w // 5, 5 * h // 6)), dtype=np.float32))
    if pan:
        small = [g[::4, ::4] for g in grey]
        moves = [shift(small[i - 1], small[i])[0] * 4 for i in range(1, len(small))]
        unit = 'px'
    else:
        size = [float(np.sqrt((g > 170).sum())) for g in grey]
        moves = [size[i] - size[i - 1] for i in range(1, len(size))]
        unit = 'size'
    still = sum(abs(m) < 0.5 for m in moves)
    per_frame = sum(moves) / len(moves)
    return (f'{len(paths)} frames, the map still in {still} of {len(moves)} steps ({100 * still / len(moves):.0f} %), '
            f'{per_frame:+.2f} {unit}/frame = {per_frame * fps:+.0f} {unit}/s at {fps:.1f} FPS')


def collect(source, before, count, folder):
    """Moves the burst's screenshots (written on their own thread, later) from `source` to `folder`."""
    folder.mkdir(parents=True, exist_ok=True)
    last, since = -1, time.monotonic()
    while time.monotonic() - since < 4:
        new = set(frames(source)) - before
        if len(new) >= count:
            break
        if len(new) != last:
            last, since = len(new), time.monotonic()
        time.sleep(0.25)
    time.sleep(1)  # the last one's write
    for p in sorted(set(frames(source)) - before):
        p.rename(folder / p.name)


def run(rate, a, out, shots):
    work = out / f'rate-{rate}'
    user = work / 'user'
    shutil.copytree(PORT / 'user', user, ignore=shutil.ignore_patterns('shader', 'cache', 'log', 'screenshots'))
    pad = Pad(work / 'pad.txt')
    bursts = {name: shots / f'{rate}-{name}' for name in ('pan', 'zoom')}  # zoom: out, with L2
    log_path = out / f'rate-{rate}.log'
    log = open(log_path, 'w')
    env = {**os.environ, 'RNC_PAD_FILE': str(pad.path), 'RNC_FRAME_STATS': '1', 'RNC_FRAME_RATE': str(rate),
           'RNC_SCREENSHOT_DIR': str(shots / f'{rate}-boot'), 'PYTHONUNBUFFERED': '1'}
    proc = subprocess.Popen([sys.executable, str(PORT / 'run.py'), '--debug', '--game', str(a.game), '--user',
                             str(user), '--timeout', '400'], stdout=log, stderr=subprocess.STDOUT,
                            stdin=subprocess.DEVNULL, env=env, cwd=PORT, start_new_session=True)
    state = {'top': None, 'front': False, 'fps': []}

    def follow():
        with open(log_path, errors='replace') as f:
            while proc.poll() is None:
                line = f.readline()
                if not line:
                    time.sleep(0.1); continue
                if m := STATE.search(line):
                    state['top'], state['front'] = int(m[1]), bool(m[2])
                if m := STATS.search(line):
                    state['fps'].append(float(m[1]))
    threading.Thread(target=follow, daemon=True).start()
    start = time.monotonic()
    result = []
    try:
        while proc.poll() is None and time.monotonic() - start < 48:
            time.sleep(0.5)
        while proc.poll() is None and not (state['top'] == 1 and not state['front']) and time.monotonic() - start < 240:
            pad.tap(['cross']); time.sleep(3.5)
        if state['top'] != 1:
            return f'rate {rate}: play never started (see {log_path})'
        time.sleep(6)
        for _ in range(5):  # the map (a touchpad click opens the pause menu on it)
            pad.tap(['touchpad'], hold=0.3, gap=3)
            if state['top'] not in (1, None):
                break
        time.sleep(3)  # its intro
        pad.tap(['square'], gap=2)  # hide the level info: the map pans only without it
        fps = state['fps'][-1] if state['fps'] else float(rate)
        source = shots / f'{rate}-boot'
        for name, held in (('pan', 'lx=255'), ('zoom', 'l2')):
            pad.set([held]); time.sleep(0.6 if name == 'pan' else 0.1)
            before = set(frames(source))
            pad.set([held, f'screenshots={a.frames}'])
            time.sleep(a.frames / max(fps, 1) + 0.3)
            pad.set([])
            collect(source, before, a.frames, bursts[name])
            result.append(f'  {name}: {analyse(bursts[name], fps, name == "pan")}')
            if name == 'pan':
                pad.tap(['lx=0'], hold=0.6, gap=1.5)  # back towards where it was
        pad.tap(['circle'], gap=1)
        served = 'served' if 'pause_map.gfx served for ui_rate' in log_path.read_text(errors='replace') else 'not served'
        clock = 'on' if 'UI clock follows real time' in log_path.read_text(errors='replace') else 'off'
        return '\n'.join([f'rate {rate}: {fps:.1f} FPS, map movie {served}, UI clock stub {clock}', *result])
    finally:
        pad.set([])
        for sig, wait in ((signal.SIGTERM, 30), (signal.SIGKILL, 10)):
            try:
                os.killpg(proc.pid, sig)
            except ProcessLookupError:
                break
            try:
                proc.wait(wait)
            except subprocess.TimeoutExpired:
                continue
            time.sleep(2)
        log.close()
        shutil.rmtree(user, ignore_errors=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--game', type=Path, default=os.environ.get('RNC_GAME_DIR'))
    p.add_argument('--rates', default='60,30')
    p.add_argument('--frames', type=int, default=40, help='screenshots per burst')
    p.add_argument('--keep', action='store_true', help='keep the screenshots')
    a = p.parse_args()
    if not a.game:
        sys.exit('Pass --game DIR or set RNC_GAME_DIR.')
    out = PORT / 'out' / 'ui-map-check' / datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    out.mkdir(parents=True)
    shots = Path(tempfile.mkdtemp(prefix='rnc-ui-map-check-', dir='/tmp' if Path('/tmp').is_dir() else None))
    try:
        for rate in (int(r) for r in a.rates.split(',')):
            text = run(rate, a, out, shots)
            print(text, flush=True)
            with open(out / 'summary.txt', 'a') as f:
                f.write(text + '\n')
            time.sleep(5)
    finally:
        if a.keep:
            print(f'Screenshots: {shots}')
        else:
            shutil.rmtree(shots, ignore_errors=True)
    print(f'Logs: {out}')


if __name__ == '__main__':
    main()
