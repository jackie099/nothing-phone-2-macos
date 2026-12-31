#!/usr/bin/python3 -I
"""mine.py: prints the folder with the board to build: image/ itself, or out/board, a copy of it with the values of one phone.

Those values are in mine/values.patch, which git ignores (docs/your-own-phone.md says what belongs there; make it with diff -ru, paths a/image/...).
It has to fit exactly: when a line beside a value has changed, nothing is built until somebody has looked at it.
"""
import hashlib
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent


def digests(folder):
    return {f.relative_to(folder).as_posix(): hashlib.sha256(f.read_bytes()).hexdigest() for f in folder.rglob('*') if f.is_file()}


def board(name='board', here=HERE):
    """Each user has a folder of its own: a quick build must not take the files away from a whole one."""
    image, patch, out = here / 'image', here / 'mine/values.patch', here / 'out' / name
    if not patch.is_file():
        return image
    shutil.rmtree(out, ignore_errors=True)
    shutil.copytree(image, out, symlinks=True)
    p = subprocess.run(['patch', '-d', out, '-p2', '-F0', '-N', '-s', '-V', 'none', '-i', patch], stdin=subprocess.DEVNULL, capture_output=True, text=True)
    if p.returncode:
        shutil.rmtree(out)
        sys.exit(f'{patch} does not fit any more:\n{p.stdout}{p.stderr}')
    for copy in out.rglob('*.~*~'):  # macOS' patch leaves one, -V none or not, where lines came or went above a place
        copy.unlink()
    known = digests(image)
    while new := {known[n]: d for n, d in digests(out).items() if known[n] != d}:  # scripts name files by digest
        old, known = known, digests(out)
        pattern = re.compile('|'.join(new).encode())
        for n in known:
            data = (out / n).read_bytes()
            if (text := pattern.sub(lambda m: new[m[0].decode()].encode(), data)) != data:
                (out / n).write_bytes(text)
    return out


if __name__ == '__main__':
    print(board())
