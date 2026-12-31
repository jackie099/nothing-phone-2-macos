#!/usr/bin/python3 -I
"""build.py [--list | --base | --track] [--bundle NativeAdrenoMetalV2.bundle]: the phone's macOS image from the files in port/image.

 1  base    image/ is the whole board (a path there is the path on the board, xnu/PATH is a kernel source), mine.py adds the values of this phone. What differs from the build host's
            starting point base45d (build/base.sha256) and the graphics driver go to the build host and are built in the workspace src45d, without a
            patch door. This build must pass every check on its own.
 2  track   build/make.py on the build host makes the track desk45d from that workspace, adds image/package/Ufs (storage), renews all pins and runs the
            track's complete chain. If anything fails, the track that was there before is put back.
--list only shows what would be sent, with digests; --base stops after 1, --track does 2 alone from the last base, which must have been built from the files
as they are now. The kernel is UniXNU 45d3308; all of this lies in a root of its own on the build host (HOME below, docs/upstream-kernel.md).
Never touches the phone: boot the result with tools/pong-loop --image NAME --accept touch16. One quick image with a changed file: tools/pong-loop desk45d BOARD/PATH=FILE --no-boot.
"""
import argparse
import contextlib
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = next((p for p in HERE.parents if (p / 'tools/pong-loop').is_file()), Path(os.environ.get('PONG_ROOT', HERE.parent)))  # the folder of port/, also from a worktree elsewhere
IMAGE = HERE / 'image'
STORAGE = 'package/Ufs/'
OLD, NEW, SRC = 'base45d', 'desk45d', 'src45d'  # the starting point, the finished track, and the workspace between them; as in build/make.py
HOME = 'pong-uefi-work/unibase2-home'  # the root on the build host that has the three; build/base.sha256 is the base in there
# build/base.sha256 decides what is sent, so a file must never look the same there when the host has another: 64 zeros stand for "the host has another version".
# make.py compares the finished board with image/ again.
RENEWED = {'scripts/verify-pong-root-image.py', 'scripts/build-pong-display.py', 'patches/xnu-12377/pong-nmetal.patch', 'patches/xnu-12377/pong-reset.patch'}  # by the kit: pins, bundle, xnu/
ABSENT = {'proprietary-files.txt'}  # in the base's list, but never copied to this Mac


def sources():
    """Board path -> file, for what differs from the base. The storage files are not in it: they go with build_track()."""
    base = listed(HERE / 'build/base.sha256')
    found, seen = {}, set()
    for f in sorted(IMAGE.rglob('*')):
        if f.is_symlink():
            sys.exit(f'{f} is a link')
        path = f.relative_to(IMAGE).as_posix()
        if not f.is_file() or f.name == '.DS_Store':
            continue
        seen.add(path)
        if not path.startswith(STORAGE) and base.get(path) != digest(f):
            found['xnu:' + path[4:] if path.startswith('xnu/') else path] = f
    if gone := sorted(set(base) - seen - ABSENT):
        sys.exit(f'the base has files that image/ lacks: {gone}')  # the build host would still have them
    return found


def board():
    """Digests of all files that the workspace's board must have exactly as image/ has them."""
    names = {f.relative_to(IMAGE).as_posix(): f for f in IMAGE.rglob('*') if f.is_file() and f.name != '.DS_Store'}
    return {n: digest(f) for n, f in names.items() if n not in RENEWED and not n.startswith(('xnu/', STORAGE))}


def listed(path):
    """name -> digest"""
    return dict(reversed(line.split('  ', 1)) for line in path.read_text().splitlines())


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def back(ssh):
    """Waits for the build host: the tunnel is sometimes away for a minute."""
    for _ in range(20):
        time.sleep(6)
        if not subprocess.run([*ssh, 'true'], stdin=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
            return
    sys.exit('the build host does not answer; what runs there goes on')


def distant(ssh, folder, command):
    """Runs a command over there that does not end with the connection, shows what it says and returns its exit code.
    folder: for its log, new for each run. command: for sh, without single quotes."""
    start = f"mkdir -p {Path(folder).parent}; mkdir -m 700 {folder} 2>/dev/null || exit 0; " \
            f"setsid nohup sh -c 'echo $$ > {folder}/pid; ({command}) > {folder}/log 2>&1; echo $? > {folder}/code.new; mv {folder}/code.new {folder}/code' < /dev/null > /dev/null 2>&1 &"
    while subprocess.run([*ssh, start], stdin=subprocess.DEVNULL).returncode == 255:  # once more is harmless: the folder is there already
        back(ssh)
    read = 0
    while True:
        p = subprocess.Popen([*ssh, f'until [ -s {folder}/pid ] && [ -e {folder}/log ]; do sleep 0.2; done; tail -c +{read + 1} -f --pid=$(cat {folder}/pid) {folder}/log'],
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
        while part := p.stdout.read1(65536):
            read += len(part)
            sys.stdout.buffer.write(part)
            sys.stdout.flush()
        if not p.wait():  # tail ends well when the run has ended
            code = subprocess.run([*ssh, f'cat {folder}/code'], stdin=subprocess.DEVNULL, capture_output=True, text=True)
            if code.returncode != 255:
                return int(code.stdout or 1)  # no code: it was killed
        print('    connection lost, reading on', flush=True)
        back(ssh)


def build_base(loop, items):
    """The kit's own incremental build with all checks; what only Xcode can compile goes through pong-loop's relay. Returns its name."""
    loop['request'].__globals__['fold'] = lambda data: (data, {})  # leave the cache of pong-loop's transfers alone
    data = loop['request'](items, whole=True)  # new folders are meant: the kit takes them only from a whole board
    for _ in range(4):
        tag = f'{SRC}-{time.strftime("%m%d%H%M%S")}'
        p = subprocess.Popen([*loop['SSH'], f'python3 -IB {loop["kit"](OLD)} build {OLD} --as {SRC} --tag {tag}'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        with contextlib.suppress(BrokenPipeError):  # the connection is gone already: the code below says so
            p.stdin.write(data)
            p.stdin.close()
        result = relay = None
        for raw in p.stdout:
            line = raw.decode(errors='replace')
            if line.startswith('RESULT {'):
                result = json.loads(line[7:])
            elif line.startswith('SDK '):
                relay = line.split()[1:]
            else:
                print('    ' + line, end='', flush=True)
        p.wait()
        if relay:
            loop['sdk'](*relay)
            continue
        if p.returncode == 255 and not result:  # ssh lost the connection; what runs there would wait for ever and hold up every later build
            print('    connection lost, once more')
            back(loop['SSH'])
            subprocess.run([*loop['SSH'], f"pkill -f '[l]oop.py build {OLD} --as {SRC} --tag {tag}'"], stdin=subprocess.DEVNULL)
            continue
        if not result or p.returncode or result['blocked'] or result['needs_accept'] or result['accepted']:
            sys.exit(f'the base does not build or does not pass: {result and (result["blocked"] + result["needs_accept"])}')
        print(f'base {tag}: {result["checks"]} checks passed, {len(result["changed"])} files differ from {OLD}')
        return tag
    sys.exit('no base after four tries')


def relay(loop, home):
    """Xcode compiles what the Linux clang cannot; the build then checks every input."""
    there = subprocess.run([*loop['SSH'], 'printf %s "$HOME"'], stdin=subprocess.DEVNULL, capture_output=True, text=True, check=True).stdout
    with tempfile.TemporaryDirectory(prefix='port-') as t:
        script = shutil.copy(HERE / 'build/relay.py', Path(t).resolve())  # its mirror of the headers goes beside it, and away with it
        return subprocess.run(['nice', '-n', '15', '/opt/homebrew/bin/python3', '-I', script, '--host', loop['HOST'], '--host-root', f'{there}/{home}/pong-uefi-work'],
                              stdin=subprocess.DEVNULL).returncode == 0  # needs 3.10


def build_track(loop, base):
    ssh, home = loop['SSH'], HOME
    there = f'{home}/pong-uefi-work/{NEW}-make'
    with tempfile.TemporaryDirectory(prefix='port-') as t:
        shutil.copytree(IMAGE / STORAGE, f'{t}/Ufs')
        for name in ('make.py', 'checks.py', 'damage.py', 'fastkernel.py', 'xnu.sha256'):
            shutil.copy(HERE / 'build' / name, t)
        Path(t, 'base').write_text(base + '\n')  # make.py takes no other
        Path(t, 'board.json').write_text(json.dumps(board()))
        subprocess.run([*ssh, f'mkdir -p -m 700 {there}'], check=True, stdin=subprocess.DEVNULL)
        subprocess.run(['rsync', '-rt', '--delete', '-e', ' '.join(ssh[:-1]), f'{t}/', f'{ssh[-1]}:{there}/'], check=True, stdin=subprocess.DEVNULL)

    def make(step=''):
        return distant(ssh, f'{there}.run/{time.strftime("%m%d%H%M%S")}', f'HOME=$HOME/{home} PONG_DOCKER="$(cat {home}/docker-limits 2>/dev/null)" nice -n 10 python3 -IB {there}/make.py {step}')
    code = make()
    for _ in range(3):  # one source at a time: the build stops at the first that only Xcode can compile
        if code != 75:
            break
        code = make('chain' if relay(loop, home) else 'back')
    return make('back') if code == 75 else code


def main():
    global IMAGE
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--bundle', type=Path, default=ROOT / (HERE / 'driver.path').read_text().strip())
    for flag in ('--list', '--base', '--track'):
        p.add_argument(flag, action='store_true')
    a = p.parse_args()
    IMAGE = runpy.run_path(str(HERE / 'mine.py'))['board']('board-build')
    files = sources()
    if a.list:
        for path, f in [*files.items(), *((STORAGE + f.name, f) for f in sorted((IMAGE / STORAGE).iterdir()))]:
            print(f'{digest(f)}  {path}')
        return
    bundle = a.bundle.resolve()
    sent = {path: digest(f) for path, f in [*files.items(), *((f'bundle:{f.relative_to(bundle)}', f) for f in sorted(bundle.rglob('*')) if f.is_file())]}
    record = HERE / 'out/base.json'  # which files the last base was built from
    loop = runpy.run_path(str(ROOT / 'tools/pong-loop'), run_name='loop')
    if (other := loop['ROOTS'].get(NEW)) != HOME:
        print(f'note: ROOTS in tools/pong-loop says {other}, this builds in {HOME}: pong-loop finds the image only when both say the same', flush=True)
    loop['ROOTS'].update({OLD: HOME, NEW: HOME})  # for what is called here
    if not a.track:
        while subprocess.run([*loop['SSH'], "pgrep -u $USER -f '[l]oop.py build' >/dev/null"], stdin=subprocess.DEVNULL).returncode == 0:
            print('another pong-loop build is running, waiting', flush=True)
            time.sleep(20)
        record.unlink(missing_ok=True)
        tag = build_base(loop, [f'{path}={f}' for path, f in files.items()] + [str(bundle)])
        record.parent.mkdir(exist_ok=True)
        record.write_text(json.dumps(dict(tag=tag, files=sent), indent=1))
    if not a.base:
        last = json.loads(record.read_text()) if record.is_file() else {}
        if last.get('files') != sent:
            sys.exit('the last base was not built from these files: leave out --track')
        sys.exit(build_track(loop, last['tag']))


if __name__ == '__main__':
    main()
