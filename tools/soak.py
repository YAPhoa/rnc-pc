#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Unattended play test: boots the game on a copy of the save, continues into play and drives it with
a seeded input script through RNC_PAD_FILE, phase after phase (async_compute off/on by default).

    python tools/soak.py --game DIR [--minutes 15] [--phases 0,1,0,1] [--seed 1]

Each phase gets an empty shader cache (or --gpu-dir, kept) (so first-use compiles show up as stalls every time) and
RNC_FRAME_STATS=1. Logs go to out/soak/<time>/: phase-N.log (the game), gpu.csv (nvidia-smi every 5 s,
if present) and summary.txt. A kernel GPU error (NVRM Xid) stops the phase and every later one.
"""
import argparse
import datetime
import os
from pathlib import Path
import random
import re
import shutil
import signal
import subprocess
import sys
import threading
import time

PORT = Path(__file__).resolve().parent.parent
STATE = re.compile(r'Pad: game state (-?\d+)( in the front end)?')
STATS = re.compile(r'Frame stats: ([\d.]+) FPS, worst frame ([\d.]+) ms.*?; (\d+) shader/pipeline compiles')
STALL = re.compile(r'Stall: ([\d.]+) ms frame')
# Play actions (tokens held, seconds). No triangle, options or touchpad: those open menus.
ACTIONS = [
    (['ly=0'], 2.0), (['ly=0', 'lx=40'], 1.5), (['ly=0', 'lx=215'], 1.5), (['ly=255'], 1.0),
    (['ly=0', 'cross'], 0.3), (['ly=0'], 0.2), (['ly=0', 'cross'], 0.3),  # double jump while running
    (['square'], 0.2), ([], 0.2), (['square'], 0.2), ([], 0.3),            # wrench
    (['rx=255'], 0.8), (['rx=0'], 0.8), (['r1'], 0.4), (['lx=0'], 1.0), (['lx=255'], 1.0),
]


class Pad:
    """Writes RNC_PAD_FILE atomically (the game re-reads it when its mtime changes)."""
    def __init__(self, path):
        self.path = path
        self.set([])

    def set(self, tokens):
        tmp = self.path.with_suffix('.tmp')
        tmp.write_text(' '.join(tokens) + '\n')
        os.replace(tmp, self.path)

    def tap(self, tokens, hold=0.15, gap=0.25):
        self.set(tokens); time.sleep(hold); self.set([]); time.sleep(gap)


def xid_lines(since):
    out = subprocess.run(['journalctl', '-k', '--no-pager', '-o', 'short-iso', '--since', since],
                         stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout
    return [line for line in out.splitlines() if 'NVRM: Xid' in line or 'fallen off the bus' in line]


def gpu_logger(path, stop):
    if not shutil.which('nvidia-smi'):
        return
    query = 'timestamp,temperature.gpu,power.draw,clocks.gr,clocks.mem,utilization.gpu,memory.used,pcie.link.gen.current,pcie.link.width.current'
    with open(path, 'a') as f:
        f.write(query + '\n')
        while not stop.is_set():
            r = subprocess.run(['nvidia-smi', f'--query-gpu={query}', '--format=csv,noheader,nounits'],
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            f.write(r.stdout.strip() + '\n'); f.flush()
            stop.wait(5)


def run_phase(n, async_compute, a, out, since):
    work = out / f'phase-{n}'
    gpu = a.gpu_dir or work / 'gpu-cache'  # --gpu-dir: kept after the phase
    user = work / 'user'
    shutil.copytree(PORT / 'user', user, ignore=shutil.ignore_patterns('shader', 'cache', 'log', 'screenshots'))
    pad = Pad(work / 'pad.txt')
    env = {**os.environ, 'RNC_PAD_FILE': str(pad.path), 'RNC_FRAME_STATS': '1',
           'RNC_ASYNC_COMPUTE': str(async_compute), 'RNC_GPU_USER_DIR': str(gpu),
           'PYTHONUNBUFFERED': '1'}
    log_path = out / f'phase-{n}.log'
    seconds = int(a.minutes * 60)
    log = open(log_path, 'w')
    proc = subprocess.Popen([sys.executable, str(PORT / 'run.py'), '--game', str(a.game), '--user', str(user),
                             '--timeout', str(seconds + 120)], stdout=log, stderr=subprocess.STDOUT,
                            stdin=subprocess.DEVNULL, env=env, cwd=PORT, start_new_session=True)
    state = {'top': None, 'front': False, 'play_at': None, 'stats': [], 'stalls': [], 'fault': None}

    def follow():
        with open(log_path, errors='replace') as f:
            while proc.poll() is None or f.tell() < os.path.getsize(log_path):
                line = f.readline()
                if not line:
                    time.sleep(0.2); continue
                if m := STATE.search(line):
                    state['top'], state['front'] = int(m[1]), bool(m[2])
                    if state['top'] == 1 and not state['front'] and state['play_at'] is None:
                        state['play_at'] = time.monotonic() - start
                if m := STATS.search(line):
                    state['stats'].append((float(m[1]), float(m[2]), int(m[3])))
                if m := STALL.search(line):
                    state['stalls'].append(float(m[1]))
                if state['fault'] is None and (line.startswith('STOP:') or line.startswith('Fault:')):
                    state['fault'] = line.strip()
    start = time.monotonic()
    threading.Thread(target=follow, daemon=True).start()
    rng = random.Random(a.seed)
    xid = []
    try:
        # The save's front end: Cross from 48 s (title, Continue, the slot) until play starts.
        while proc.poll() is None and time.monotonic() - start < 48:
            time.sleep(0.5)
        while proc.poll() is None and state['play_at'] is None and time.monotonic() - start < 240:
            pad.tap(['cross']); time.sleep(3.5)
        last_check, off_play = time.monotonic(), None
        while proc.poll() is None and time.monotonic() - start < seconds:
            top = state['top']
            if top in (1, 8, 11) or top is None:   # play, loading, movie: keep going
                off_play = None
                tokens, hold = rng.choice(ACTIONS)
                pad.set(tokens); time.sleep(hold)
            else:                                   # pause, popup, vendor, map...: back out
                off_play = off_play or time.monotonic()
                pad.set([]); time.sleep(1)
                if time.monotonic() - off_play > 3:
                    pad.tap(['cross']); pad.tap(['circle'])
            if time.monotonic() - last_check > 10:
                last_check = time.monotonic()
                if xid := xid_lines(since):
                    break
    finally:
        pad.set([])
        # run.py and the game it started: the whole group, so no window outlives its phase.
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
    xid = xid or xid_lines(since)
    time.sleep(1)
    if not a.gpu_dir:
        shutil.rmtree(gpu, ignore_errors=True)
    shutil.rmtree(user, ignore_errors=True)
    stats = state['stats']
    play = f"{state['play_at']:.0f} s" if state['play_at'] is not None else 'never'
    big = [s for s in state['stalls'] if s >= 50]
    lines = [f"phase {n}: async_compute={async_compute}, exit {proc.returncode}, play from {play}",
             f"  FPS avg {sum(s[0] for s in stats) / len(stats):.1f}, worst frame {max(s[1] for s in stats):.0f} ms, "
             f"compiles {sum(s[2] for s in stats)}" if stats else '  no frame stats',
             f"  stalls {len(state['stalls'])} (>=50 ms: {len(big)}, longest {max(state['stalls'], default=0):.0f} ms, "
             f"total {sum(state['stalls']):.0f} ms)",
             f"  first STOP/Fault: {state['fault'] or 'none'}",
             f"  kernel GPU errors: {len(xid)}" + ''.join(f'\n    {x}' for x in xid[:5])]
    return '\n'.join(lines), bool(xid)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--game', type=Path, default=os.environ.get('RNC_GAME_DIR'))
    p.add_argument('--minutes', type=float, default=15)
    p.add_argument('--phases', default='0,1,0,1', help='async_compute per phase')
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--gpu-dir', type=Path, help='GPU cache folder to use and keep (default: an empty one per phase)')
    a = p.parse_args()
    if not a.game:
        sys.exit('Pass --game DIR or set RNC_GAME_DIR.')
    out = PORT / 'out' / 'soak' / datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    out.mkdir(parents=True)
    stop = threading.Event()
    threading.Thread(target=gpu_logger, args=(out / 'gpu.csv', stop), daemon=True).start()
    summary = out / 'summary.txt'
    for n, value in enumerate(int(v) for v in a.phases.split(',')):
        since = datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S')
        text, gpu_error = run_phase(n, value, a, out, since)
        print(text, flush=True)
        with open(summary, 'a') as f:
            f.write(text + '\n')
        if gpu_error:
            print('GPU error in the kernel log: stopping.', flush=True)
            break
        time.sleep(10)
    stop.set()
    print(f'Logs: {out}')


if __name__ == '__main__':
    main()
