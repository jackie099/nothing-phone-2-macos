#!/opt/homebrew/bin/python3 -I
"""check.py [--since TAG] [--as NAME]: is a clean-up of image/ really only a clean-up?

Builds the last finished image (track merge8p; it must be the one of TAG) with the files of this working tree that differ from TAG (default: the newest tag
works-*), and then compares every compiled file with that image: code, data and what they refer to. Prints each one that differs. Files that are not compiled
are compared here: scripts and tables without their comments. "0 not" at the end and nothing marked NOT means that the phone would run the same program.
Two kinds of files are never part of this build and are only named: the storage code (package/Ufs), and what the build writes numbers into itself. build.py builds them.
Works in any git worktree of this repository, several at a time with different names. The phone is never touched.
"""
import argparse
import ast
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tomllib

HERE = Path(__file__).resolve().parent
ROOT = Path('/path/to/project')
OUTPUT = 'out-merge8p/pong/macos-27.3-26C5035r/pong_macos/tree/build'
PATCHES = 'patches/xnu-12377/'
COMPILED = ('.c', '.cpp', '.h', '.inc', '.s', '.S', '.patch')
# The finished image has these with the numbers of its own driver bundle and firmware; the versions here carry those of the base.
RENEWED = ('scripts/verify-pong-root-image.py', PATCHES + 'pong-nmetal.patch')


def git(*words):
    return subprocess.run(['git', '-C', HERE, *words], capture_output=True, text=True, check=True).stdout


def meaning(name, text):
    """What is left of a script or table without comments and layout; None when this tool cannot tell."""
    if name.endswith('.toml'):
        return tomllib.loads(text)
    if name.endswith('.json'):
        return json.loads(text)
    if name.endswith('.py'):
        tree = ast.parse(text)
        for node in ast.walk(tree):
            if isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef)) and ast.get_docstring(node) is not None:
                node.body = node.body[1:]
        return ast.dump(tree)


def request(rows, image):
    """[(state, path in image/)] -> pong-loop's arguments, and the board paths that this build leaves out."""
    items, left, kernel = [], [], False
    for state, name in rows:
        if name.startswith('package/Ufs/') or name in RENEWED:
            left.append(name)
        elif name.startswith(PATCHES) or name.startswith('xnu/') and state == 'D':
            kernel = True
        if name in left or name.startswith('xnu/'):
            continue
        items.append(f'{name}={"-" if state == "D" else image / name}')
    changed = {name for state, name in rows if name.startswith('xnu/') and state != 'D'}
    if kernel:
        # The track carries all of xnu/ inside pong-reset.patch. Patches from here do not have it: without the sources beside them the build would
        # silently fall back to the base's versions.
        carrier = f'{PATCHES}pong-reset.patch={image / PATCHES / "pong-reset.patch"}'
        items += [] if carrier in items else [carrier]
        changed |= {f.relative_to(image).as_posix() for f in (image / 'xnu').rglob('*') if f.is_file() and f.name != '.DS_Store'}
    return items + [f'xnu:{name[4:]}={image / name}' for name in sorted(changed)], left


def doubts(rows, left, since):
    """What the comparison of the compiled files does not answer."""
    for state, name in rows:
        if name.endswith(COMPILED) and name not in left:
            continue
        old = meaning(name, git('show', f'{since}:image/{name}')) if state != 'A' else None
        new = meaning(name, (HERE / 'image' / name).read_text()) if state != 'D' else None
        if old is None or new is None or old != new:
            yield (f'NOT CHECKED  {name}: only build.py builds it' if name in left else
                   f'NOT COMPARED  {name}: not a compiled file, look at it yourself' if old is None or new is None else f'NOT THE SAME  {name}')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--since', default=(git('tag', '--list', 'works-*', '--sort=-creatordate').split('\n') or [''])[0])
    p.add_argument('--as', dest='name', default='clean-' + HERE.name)
    a = p.parse_args()
    git('add', '--intent-to-add', 'image')  # new files are part of the difference
    rows = [line.split('\t') for line in git('diff', '--name-status', '--no-renames', a.since, '--', 'image').splitlines()]
    rows = [(state, name.removeprefix('image/')) for state, name in rows]
    if not rows:
        sys.exit(f'image/ is the same as {a.since}')
    print(f'{len(rows)} files differ from {a.since}', flush=True)
    items, left = request(rows, HERE / 'image')
    code = 0
    if items:
        out = ROOT / 'port/out'  # not pmos/out/loop: pong-loop keeps only the last 12 images there
        out.mkdir(exist_ok=True)
        if subprocess.run([ROOT / 'tools/pong-loop', 'merge8p', *items, '--as', a.name, '--no-boot'], env={**os.environ, 'PONG_LOOP_OUT': str(out)}).returncode:
            sys.exit('it does not build, or a check of the build refuses it')
        ssh = runpy.run_path(str(ROOT / 'tools/pong-loop'), run_name='loop')['SSH']
        with (HERE / 'build/objects.py').open('rb') as script:
            code = subprocess.run([*ssh, f'cd ~/pong-uefi-work && python3 -IB - {OUTPUT} loop/ws/{a.name}/pong-uefi-work/{OUTPUT}'], stdin=script).returncode
    open_questions = list(doubts(rows, left, a.since))
    if open_questions:
        print(*open_questions, sep='\n')
    sys.exit(bool(code or open_questions))


if __name__ == '__main__':
    main()
