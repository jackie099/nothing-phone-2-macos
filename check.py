#!/usr/bin/python3 -I
"""check.py [--since TAG] [--as NAME]: is a clean-up of image/ really only a clean-up?

Builds the last finished image (track merge8p) with the files of this working tree that differ from TAG (default: the newest tag works-*), and then compares
every compiled file with that image: code, data and what they refer to. Prints each one that differs; nothing printed and "0 not" means the phone would run
exactly the same program. Works in any git worktree of this repository, several at a time with different names. The phone is never touched.
"""
import argparse
import os
from pathlib import Path
import runpy
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = Path('/path/to/project')
OUTPUT = 'out-merge8p/pong/macos-27.3-26C5035r/pong_macos/tree/build'


def git(*words):
    return subprocess.run(['git', '-C', HERE, *words], capture_output=True, text=True, check=True).stdout.split('\n')[:-1]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--since', default=(git('tag', '--list', 'works-*', '--sort=-creatordate') or [''])[0])
    p.add_argument('--as', dest='name', default='clean-' + HERE.name)
    a = p.parse_args()
    git('add', '--intent-to-add', 'image')  # new files are part of the difference
    rows = [line.split('\t') for line in git('diff', '--name-status', '--no-renames', a.since, '--', 'image')]
    files = []
    for state, name in rows:
        board = name.removeprefix('image/')
        board = 'xnu:' + board[4:] if board.startswith('xnu/') else board
        files.append(f'{board}={"-" if state == "D" else HERE / name}')
    if not files:
        sys.exit(f'image/ is the same as {a.since}')
    print(f'{len(files)} files differ from {a.since}', flush=True)
    out = ROOT / 'port/out'  # not pmos/out/loop: pong-loop keeps only the last 12 images there
    out.mkdir(exist_ok=True)
    build = subprocess.run([ROOT / 'tools/pong-loop', 'merge8p', *files, '--as', a.name, '--no-boot'], env={**os.environ, 'PONG_LOOP_OUT': str(out)})
    if build.returncode:
        sys.exit('it does not build, or a check of the build refuses it')
    ssh = runpy.run_path(str(ROOT / 'tools/pong-loop'), run_name='loop')['SSH']
    with (HERE / 'build/objects.py').open('rb') as script:
        sys.exit(subprocess.run([*ssh, f'cd ~/pong-uefi-work && python3 -IB - {OUTPUT} loop/ws/{a.name}/pong-uefi-work/{OUTPUT}'], stdin=script).returncode)


if __name__ == '__main__':
    main()
