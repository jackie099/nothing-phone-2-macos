#!/opt/homebrew/bin/python3 -I
"""check.py [--since TAG] [--as NAME] [--lines]: is a clean-up of image/ really only a clean-up?

Builds the last finished image (track desk45d; it must be the one of TAG) with the files of this working tree that differ from TAG (default: the newest tag
works-*), and then compares every compiled file with that image: code, data and what they refer to. Prints each one that differs. Files that are not compiled
are compared here: scripts and tables without their comments. "0 not" at the end and nothing marked NOT means that the phone would run the same program.
Text that is gone moves the line numbers in XNU's assertions. With --lines the build gets empty lines in its place, so that only real differences are left.
Two kinds of files are never part of this build and are only named: the storage code (package/Ufs), and what the build writes numbers into itself. build.py builds them.
Works in any git worktree of this repository, several at a time with different names. The phone is never touched.
"""
import argparse
import ast
import atexit
import difflib
import json
import os
from pathlib import Path
import re
import runpy
import shutil
import subprocess
import sys
import tempfile
import tomllib

HERE = Path(__file__).resolve().parent
ROOT = Path(os.environ.get('PONG_ROOT', HERE.parent))
TRACK = 'desk45d'
OUTPUT = f'out-{TRACK}/pong/macos-27.3-26C5035r/pong_macos/tree/build'
CARRIER = 'patches/xnu-12377/pong-reset.patch'
COMPILED = ('.c', '.cpp', '.h', '.inc', '.s', '.S', '.patch')
# The finished image has these with the numbers of its own driver bundle and firmware; the versions here carry those of the base.
RENEWED = ('scripts/verify-pong-root-image.py', 'patches/xnu-12377/pong-nmetal.patch')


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


def parts(patch):
    """The head of a patch and [(file, its part)]."""
    head, *rest = re.split(r'^(?=--- a/)', patch, flags=re.M)
    return head, [(re.search(r'^\+\+\+ b/(\S+)', part, re.M)[1], part) for part in rest]


def carrier(track, new, sources):
    """pong-reset.patch for this build. The track's carries all of xnu/ besides its own changes: its parts for those files stay, everything else is new.
    With the new file as it is, xnu/ would silently fall back to the versions of the base."""
    head, rest = parts(new)
    return head + ''.join(part for name, part in rest if name not in sources) + ''.join(part for name, part in parts(track)[1] if name in sources)


def same_lines(old, new, patch=False):
    """new with empty lines where text of old is gone, so that everything else has its old line number. More text than before still moves what follows,
    unless there is less further up. In a patch only the added lines count, and its hunks stay where they were."""
    old, new, out, empty = old.splitlines(True), new.splitlines(True), [], []
    added = lambda line: line[0] == '+' and line[:4] != '+++ '  # noqa: E731
    for what, a, b, c, d in difflib.SequenceMatcher(None, old, new, autojunk=False).get_opcodes():
        if what == 'equal':
            out += new[c:d]
        elif patch:
            fresh = [line for line in new[c:d] if added(line)]
            out += [(fresh.pop(0) if fresh else '+\n') if added(line) else line for line in old[a:b]] + fresh
        else:
            out += new[c:d]
            for _ in range((d - c) - (b - a)):
                if empty:
                    out[empty.pop()] = ''
            filler = '\\\n' if out and out[-1].endswith('\\\n') else '\n'  # inside a macro
            empty += range(len(out), len(out) + (b - a) - (d - c))
            out += [filler] * ((b - a) - (d - c))
    if patch and changes(out) != changes(new):  # a new hunk or file, another context: only the patch as it is says that
        return ''.join(new)
    return ''.join(out)


def changes(patch):
    """What a patch does: its files, its hunks, and the lines it takes and gives, without the empty ones and the hunks that give nothing else."""
    found = [line[:2] if line.startswith('@@') else line for line in patch if line[0] in '-+@' and line != '+\n']
    return [line for line, after in zip(found, [*found[1:], '@@']) if line != '@@' or after != '@@' and after[:4] != '--- ']


def request(rows, image):
    """[(state, path in image/)] -> pong-loop's arguments, whether pong-reset.patch must be made by carrier(), and the paths that this build leaves out."""
    items, left, kernel = [], [], False
    for state, name in rows:
        if name.startswith('package/Ufs/') or name in RENEWED:
            left.append(name)
        elif name == CARRIER or name.startswith('xnu/') and state == 'D':
            kernel = True
        else:
            items.append(f'{name.replace("xnu/", "xnu:", 1) if name.startswith("xnu/") else name}={"-" if state == "D" else image / name}')
    return items, kernel, left


def doubts(rows, left, since):
    """What the comparison of the compiled files does not answer."""
    for state, name in rows:
        if name.endswith((*COMPILED, '.md')) and name not in left:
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
    p.add_argument('--lines', action='store_true')
    a = p.parse_args()
    git('add', '--intent-to-add', 'image')  # new files are part of the difference
    rows = [line.split('\t') for line in git('diff', '--name-status', '--no-renames', a.since, '--', 'image').splitlines()]
    rows = [(state, name.removeprefix('image/')) for state, name in rows]
    if not rows:
        sys.exit(f'image/ is the same as {a.since}')
    print(f'{len(rows)} files differ from {a.since}', flush=True)
    image = board = runpy.run_path(str(HERE / 'mine.py'))['board']('board-check')
    if a.lines:
        image = Path(tempfile.mkdtemp(prefix='pong-lines-'))
        atexit.register(shutil.rmtree, image)
        shutil.copytree(board, image, dirs_exist_ok=True)
        for state, name in rows:
            if state == 'M' and name.endswith(COMPILED):
                (image / name).write_text(same_lines(git('show', f'{a.since}:image/{name}'), (image / name).read_text(), name.endswith('.patch')))
    items, kernel, left = request(rows, image)
    loop = runpy.run_path(str(ROOT / 'tools/pong-loop'), run_name='loop')
    ssh, there = loop['SSH'], f"{loop['ROOTS'][TRACK]}/pong-uefi-work"
    code = 0
    if items or kernel:
        out = ROOT / 'port/out'  # not pmos/out/loop: pong-loop keeps only the last 12 images there
        out.mkdir(exist_ok=True)
        with tempfile.NamedTemporaryFile('w', suffix='.patch') as made:
            if kernel:
                track = subprocess.run([*ssh, f'cat {there}/track-{TRACK}/board-pmos/{CARRIER}'], capture_output=True, text=True, check=True).stdout
                made.write(carrier(track, (image / CARRIER).read_text(), {f.relative_to(image / 'xnu').as_posix() for f in (image / 'xnu').rglob('*')}))
                made.flush()
                items.append(f'{CARRIER}={made.name}')
            if subprocess.run([ROOT / 'tools/pong-loop', TRACK, *items, '--as', a.name, '--no-boot'],
                              env={**os.environ, 'PONG_LOOP_OUT': str(out)}).returncode:
                sys.exit('it does not build, or a check of the build refuses it')
        with (HERE / 'build/objects.py').open('rb') as script:
            code = subprocess.run([*ssh, f'cd {there} && python3 -IB - {OUTPUT} loop/ws/{a.name}/pong-uefi-work/{OUTPUT}'], stdin=script).returncode
    open_questions = list(doubts(rows, left, a.since))
    if open_questions:
        print(*open_questions, sep='\n')
    sys.exit(bool(code or open_questions))


if __name__ == '__main__':
    main()
