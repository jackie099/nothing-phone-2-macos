#!/usr/bin/python3 -I
"""build.py [--list | --base | --track] [--upstream COMMIT] [--bundle NativeAdrenoMetalV2.bundle]: the phone's macOS image from the files in port/image.

 1  base    image/ is the whole board (a path there is the path on the board, xnu/PATH is a kernel source). What differs from the build host's
            starting point merge7p (build/base.sha256) and the graphics driver go to buildhost and are built in the workspace merge8src, without a
            patch door. This build must pass every check on its own.
 2  track   build/make.py on the build host makes the track merge8p from that workspace, adds image/package/Ufs (storage), renews all pins and runs the
            track's complete chain. If anything fails, the track that was there before is put back.
--list only shows what would be sent, with digests; --base stops after 1, --track does 2 alone from the last base, which must have been built from the files
as they are now. --upstream 45d3308 builds on that commit of UniXNU instead of 185d7ba: with build/45d3308 on top of image/, and with names and a folder of its
own on the build host, so that both exist side by side (docs/upstream-kernel.md). Never touches the phone: boot the result with tools/pong-loop --image NAME --accept touch16. One quick image with a changed file: tools/pong-loop merge8p BOARD/PATH=FILE --no-boot.
"""
import argparse
import atexit
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = next(p for p in HERE.parents if (p / 'tools/pong-loop').is_file())  # the folder of port/, also from a worktree in port/.work
IMAGE = HERE / 'image'
STORAGE = 'package/Ufs/'
# The UniXNU that the kernel is built from: the build host's starting point, the finished track and the workspace between them, the home directory there that
# holds all three, and the folder here with the starting point's list of files.
BASES = {'185d7ba': dict(old='merge7p', new='merge8p', src='merge8src', home='', folder='build'),
         '45d3308': dict(old='base45d', new='desk45d', src='src45d', home='pong-uefi-work/unibase-home', folder='build/45d3308')}
BASE = BASES['185d7ba']
# build/base.sha256 decides what is sent, so a file must never look the same there when the host has another: 64 zeros stand for "the host has another version".
# make.py compares the finished board with image/ again.
RENEWED = {'scripts/verify-pong-root-image.py', 'scripts/build-pong-display.py', 'patches/xnu-12377/pong-nmetal.patch', 'patches/xnu-12377/pong-reset.patch'}  # by the kit: pins, bundle, xnu/
ABSENT = {'proprietary-files.txt'}  # in the base's list, but never copied to this Mac


def sources():
    """Board path -> file, for what differs from the base. The storage files are not in it: they go with build_track()."""
    base = listed(HERE / BASE['folder'] / 'base.sha256')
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


def assemble(folder, image):
    """image/ for another UniXNU: without what that has itself (removed), and with image.patch. Whatever changed in image/ since then must still fit exactly."""
    shutil.copytree(IMAGE, image, ignore=shutil.ignore_patterns('.DS_Store'))
    for name, was in listed(folder / 'removed').items():
        if digest(image / name) != was:
            sys.exit(f'{name} is not needed on that UniXNU, but it has changed since that was found: look at it again')
        (image / name).unlink()
    done = subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', folder / 'image.patch'], cwd=image, capture_output=True, text=True)
    if done.returncode or list(image.rglob('*.rej')):
        sys.exit(f'{folder}/image.patch does not fit image/ any more:\n{done.stdout}')
    for left in image.rglob('*.orig'):  # patch keeps one of a file that moved under it
        left.unlink()


def pong_loop():
    """The functions of tools/pong-loop, for the folder on the build host that belongs to the base."""
    path = ROOT / 'tools/pong-loop'
    text = path.read_text()
    if BASE['home']:
        for old, new in (("KIT = 'pong-uefi-work/loop/kit/loop.py'", f"KIT = '{BASE['home']}/loop.py'"),
                         ('/home/you/pong-uefi-work/loop/ws/', f"/home/you/{BASE['home']}/pong-uefi-work/loop/ws/")):
            assert text.count(old) == 1, old
            text = text.replace(old, new)
    loop = {'__file__': str(path), '__name__': 'loop'}
    exec(compile(text, str(path), 'exec'), loop)
    return loop


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build_base(loop, items):
    """The kit's own incremental build with all checks; what only Xcode can compile goes through pong-loop's relay. Returns its name."""
    loop['request'].__globals__['fold'] = lambda data: (data, {})  # leave the cache of pong-loop's transfers alone
    data = loop['request'](items)
    for _ in range(4):
        tag = f'{BASE["src"]}-{time.strftime("%m%d%H%M%S")}'
        p = subprocess.Popen([*loop['SSH'], f'python3 -IB {loop["KIT"]} build {BASE["old"]} --as {BASE["src"]} --tag {tag}'], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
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
        if not result or p.returncode or result['blocked'] or result['needs_accept'] or result['accepted']:
            sys.exit(f'the base does not build or does not pass: {result and (result["blocked"] + result["needs_accept"])}')
        print(f'base {tag}: {result["checks"]} checks passed, {len(result["changed"])} files differ from {BASE["old"]}')
        return tag
    sys.exit('the base still needs Xcode after three relays')


def relay():
    """Xcode compiles what the Linux clang cannot; the build then checks every input."""
    with tempfile.TemporaryDirectory(prefix='port-') as t:
        script = shutil.copy(HERE / 'build/relay.py', Path(t).resolve())  # its mirror of the headers goes beside it, and away with it
        names = ['--track', BASE['new'], '--host-root', f'/home/you/{BASE["home"]}/pong-uefi-work'.replace('//', '/')]
        return subprocess.run(['nice', '-n', '15', '/opt/homebrew/bin/python3', '-I', script, *names], stdin=subprocess.DEVNULL).returncode == 0  # needs 3.10


def build_track(ssh, base):
    home = f'$HOME/{BASE["home"]}'.rstrip('/')
    there = f'{BASE["home"]}/pong-uefi-work/{BASE["new"]}-make'.lstrip('/')
    with tempfile.TemporaryDirectory(prefix='port-') as t:
        shutil.copytree(IMAGE / STORAGE, f'{t}/Ufs')
        for name in ('make.py', 'checks.py', 'damage.py', 'fastkernel.py'):
            shutil.copy(HERE / 'build' / name, t)
        Path(t, 'base').write_text(base + '\n')  # make.py takes no other
        Path(t, 'board.json').write_text(json.dumps(board()))
        Path(t, 'names.json').write_text(json.dumps([BASE[n] for n in ('old', 'new', 'src')]))
        shutil.copy(HERE / BASE['folder'] / 'xnu.sha256', t)
        subprocess.run([*ssh, f'mkdir -p -m 700 {there}'], check=True, stdin=subprocess.DEVNULL)
        subprocess.run(['rsync', '-rt', '--delete', '-e', ' '.join(ssh[:-1]), f'{t}/', f'{ssh[-1]}:{there}/'], check=True, stdin=subprocess.DEVNULL)

    def make(step=''):
        return subprocess.run([*ssh, f'HOME={home} PONG_DOCKER="$(cat {home}/docker-limits 2>/dev/null)" nice -n 10 python3 -IB {there}/make.py {step}'], stdin=subprocess.DEVNULL).returncode
    code = make()
    for _ in range(3):  # one source at a time: the build stops at the first that only Xcode can compile
        if code != 75:
            break
        code = make('chain' if relay() else 'back')
    return make('back') if code == 75 else code


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--bundle', type=Path, default=ROOT / (HERE / 'driver.path').read_text().strip())
    p.add_argument('--upstream', choices=BASES, default='185d7ba')
    p.add_argument('--image', type=Path, help='only write the assembled image/ of --upstream there, for tests')
    for flag in ('--list', '--base', '--track'):
        p.add_argument(flag, action='store_true')
    a = p.parse_args()
    global BASE, IMAGE
    BASE = BASES[a.upstream]
    if a.image and not (HERE / BASE['folder'] / 'image.patch').exists():
        p.error('that one is built from image/ as it is')
    if (HERE / BASE['folder'] / 'image.patch').exists():
        made = a.image or Path(tempfile.mkdtemp(prefix='pong-image-')) / 'image'
        assemble(HERE / BASE['folder'], made)
        if a.image:
            return
        atexit.register(shutil.rmtree, made.parent)
        IMAGE = made
    files = sources()
    if a.list:
        for path, f in [*files.items(), *((STORAGE + f.name, f) for f in sorted((IMAGE / STORAGE).iterdir()))]:
            print(f'{digest(f)}  {path}')
        return
    bundle = a.bundle.resolve()
    sent = {path: digest(f) for path, f in [*files.items(), *((f'bundle:{f.relative_to(bundle)}', f) for f in sorted(bundle.rglob('*')) if f.is_file())]}
    record = HERE / ('out/base.json' if not BASE['home'] else f'out/base-{a.upstream}.json')  # which files the last base was built from
    loop = pong_loop()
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
        sys.exit(build_track(loop['SSH'], last['tag']))


if __name__ == '__main__':
    main()
