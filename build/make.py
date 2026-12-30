"""Build host: the track desk45d from the loop workspace src45d (a finished build of base45d with everything our images have) and the storage files
beside this script. Run by build.py, with HOME=~/pong-uefi-work/unibase2-home. The track that was there before stays until the new chain has passed: see
generations()."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import time

os.umask(0o077)
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import checks  # noqa: E402
import fastkernel  # noqa: E402

BASE = Path.home() / 'pong-uefi-work'
OLD, NEW, SRC = 'base45d', 'desk45d', 'src45d'
WS = BASE / 'loop/ws' / SRC / 'pong-uefi-work'
REL = 'pong/macos-27.3-26C5035r/pong_macos'
OUTPUT = f'out-{OLD}/{REL}'
TRACK, SCRIPTS, BOARD = BASE / f'track-{NEW}', BASE / f'track-{NEW}/scripts', BASE / f'track-{NEW}/board-pmos'
PARTS = [f'track-{NEW}', f'out-{NEW}', f'UniXNU-{NEW}', f'pong-volatile-{NEW}', f'pong-root-chain-{NEW}.sh']
# These differ from base45d (GPU, USB, Ethernet, Wi-Fi and display sources); HID, config, policies and fixtures must not.
PRODUCTS = ['kernel.macho', 'libPongGpu.a', 'libPongUsb.a', 'libPongEthernet.a', 'libPongWifi.a', 'libNativeLegacyDisplay.late.a', 'build-report.json',
            'checked.json']  # only the digest of PongDigitizer.cpp, two comments differ: compare.py proves the rest, and libPongHid.a must stay the same
T0 = time.monotonic()


def say(text):
    print(f'{time.monotonic() - T0:6.1f} {text}', flush=True)


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def rows(path):
    return dict(reversed(l.split('  ')) for l in Path(path).read_text().splitlines())


def files(root):
    return {'./' + str(p.relative_to(root)): p for p in sorted(root.rglob('*')) if p.is_file()}


def run(command, cwd=BASE, **kw):
    subprocess.run(command, cwd=cwd, check=True, stdin=subprocess.DEVNULL, **kw)


def generations(action):
    """begin: the present track moves to desk45d.before. back: it returns, the failed one stays in desk45d.failed. done: the old one goes."""
    before, failed = BASE / f'{NEW}.before', BASE / f'{NEW}.failed'
    if action == 'begin':
        if before.exists():
            sys.exit(f'{before} exists: an earlier run was cut off. Look at it first.')
        target, source = before, BASE
    elif action == 'back':
        shutil.rmtree(failed, ignore_errors=True)
        failed.mkdir()
        for name in PARTS:
            if (BASE / name).exists():
                os.rename(BASE / name, failed / name)
        target, source = BASE, before
    else:
        shutil.rmtree(before)
        shutil.rmtree(failed, ignore_errors=True)
        for folder in BASE.glob(f'pong-{NEW}-dev7-pmos.????????'):  # logs of chains that never finished
            if not (folder / 'boot.sha256').exists() and (folder / '.run').is_file():
                shutil.rmtree(folder)
        return
    target.mkdir(exist_ok=True)
    for name in PARTS:
        if (source / name).exists():
            os.rename(source / name, target / name)
    if action == 'back':
        before.rmdir()


def unlike(board, wanted):
    return sorted(n for n, digest in wanted.items() if not (board / n).is_file() or sha(board / n) != digest)


def verify_base():
    """The newest build of the workspace is the one that build.py asks for, passed everything, has no patch door, and the workspace is still exactly that build."""
    runs = sorted((f for f in (BASE / 'loop/runs' / SRC).glob('*/loop.json')), key=lambda f: f.stat().st_mtime)
    result, folder = json.loads(runs[-1].read_text()), runs[-1].parent
    assert folder.name == (HERE / 'base').read_text().strip(), f'{folder.name} was built since, from other files'
    assert (result['track'], result['kind'], result['door']) == (OLD, 'DEV', False)
    assert not result['blocked'] and not result['needs_accept'] and not result['accepted'], 'the base did not pass'
    assert 'RESULT PASS' in (folder / 'image.log').read_text().splitlines()
    run(['sha256sum', '-c', '--strict', '--quiet', folder / 'kernel.sha256'])
    run(['sha256sum', '-c', '--strict', '--quiet', WS / f'track-{OLD}/scripts/board-pmos.sha256'], cwd=WS / f'track-{OLD}/board-pmos')
    run(['sha256sum', '-c', '--strict', '--quiet', 'inputs.sha256'], cwd=WS / f'pong-volatile-{OLD}')
    assert (WS / f'track-{OLD}/loop-kept').read_text().split('\n')[:-1] == [n for n in result['changed'] if n != 'NativeAdrenoMetalV2.bundle' and not n.startswith('unixnu:')]
    assert not [n for n in result['changed'] if n.startswith('package/Ufs/')]
    wrong = unlike(WS / f'track-{OLD}/board-pmos', json.loads((HERE / 'board.json').read_text()))
    assert not wrong, f'the base was built with other files than image/ has: {wrong}'
    # A whole kernel file in image/xnu undoes whatever a newer UniXNU changes in that file. So each is tied to the file that it was made from.
    wrong = unlike(BASE / OUTPUT / 'tree/.cache/xnu-work', rows(HERE / 'xnu.sha256'))
    assert not wrong, f'UniXNU or our patches changed kernel files that image/xnu replaces as a whole; make those again from the new ones: {wrong}'
    say(f'base {folder.name}: {result["checks"]} checks, {len(result["changed"])} changes')
    return result, folder


def copy():
    """No images, keys or outputs of the image stage."""
    keep = ['--exclude=boot.img', '--exclude=/private', '--exclude=keys', '--exclude=*.key', '--exclude=*.pem', '--exclude=*.aea', '--exclude=root-signing']
    old = WS / f'track-{OLD}'
    TRACK.mkdir()
    for name in ('probe..config probe.xnu-inputs.json probe.xnu-patches.list mt.ngpu mt.json v2.ngpu v2.json layout.json addon.json '
                 'test-metal.py test-boot.py xnu.json xnu.patch').split():
        shutil.copy2(old / name, TRACK / name)
    for name in ('board-pmos', 'scripts', 'fw', 'linux', 'radio', 'legacy'):
        run(['rsync', '-a', *keep, f'{old}/{name}/', f'{TRACK}/{name}/'])
    for part in ('UniXNU', 'pong-volatile'):
        run(['rsync', '-a', *keep, f'{WS}/{part}-{OLD}/', f'{BASE}/{part}-{NEW}/'])
    run(['rsync', '-a', *keep, *(f'--exclude=/{REL}/{d}' for d in ('boot', 'payload', 'device-tree', 'logs')), f'{WS}/out-{OLD}/', f'{BASE}/out-{NEW}/'])
    for last in (BASE / f'{NEW}.before', BASE / f'{NEW}.failed'):  # what Xcode compiled for the last track; the build checks if it still fits
        objects = last / f'out-{NEW}/{REL}/tree/build/sdk-relay/objects'
        if objects.is_dir():
            run(['rsync', '-a', f'{objects}/', f'{BASE}/out-{NEW}/{REL}/tree/build/sdk-relay/objects/'])
            break
    (BASE / f'out-{NEW}/{REL}/boot').mkdir(mode=0o700)
    for place in (BASE / f'UniXNU-{NEW}', BASE / f'out-{NEW}', BASE / f'pong-volatile-{NEW}', BOARD):
        os.rename(place / f'.{OLD}-track', place / f'.{NEW}-track')
    (TRACK / 'changed').write_text('')
    (TRACK / 'copy.log').write_text('COPY PASS\n')


def parent():
    """The records of the finished base45d chain, which compare.py holds against the new one."""
    folder = Path((WS / '.ready').read_text().strip())
    assert re.fullmatch(rf'pong-{OLD}-dev7-pmos\.\w+', folder.name) and folder.parent == BASE
    to, made = TRACK / 'parent', BASE / OUTPUT / 'tree/build/pong-hid'
    (to / 'pong-hid').mkdir(parents=True)
    for source, name in ((folder / 'boot.sha256', 'boot.sha256'), (folder / 'kernel.sha256', 'kernel.sha256'), (folder / 'image.log', 'gate.log'),
                         (WS / 'pristine/scripts/board-pmos.sha256', 'board-pmos.sha256'), (BASE / f'pong-volatile-{OLD}/inputs.sha256', 'inputs.sha256'),
                         *((made / n, f'pong-hid/{n}') for n in ('libPongHid.a', 'checked.json', 'PongPowerButton.o', 'PongPowerButton.late.o'))):
        shutil.copy2(source, to / name)
    (to / 'directory').write_text(folder.name + '\n')
    recorded = rows(to / 'kernel.sha256')
    for name in ('libPongHid.a', 'checked.json'):
        assert recorded[str(made / name)] == sha(to / 'pong-hid' / name)


def storage():
    """The storage files on top, and their list: the same files as before in the same order, plus the new ones. Returns what changed."""
    pins, old = SCRIPTS / 'storage-pmos.sha256', rows(SCRIPTS / 'storage-pmos.sha256')
    for name, digest in old.items():
        assert sha(BOARD / name) == digest, f'{name} is not the storage file that base45d has'
    changed = set()
    for path in sorted((HERE / 'Ufs').iterdir()):
        name = f'./package/Ufs/{path.name}'
        if old.get(name) != sha(path):
            shutil.copyfile(path, BOARD / name)
            changed.add(name)
            say(f'storage {path.name}' + ('' if name in old else ' (new file)'))
    now = {n for n in files(BOARD) if n.startswith('./package/Ufs/')}
    assert now >= {n for n in old if n.startswith('./package/Ufs/')}
    pins.write_text(''.join(f'{sha(BOARD / n)}  {n}\n' for n in [*old, *sorted(now - set(old))]))
    return changed


def texts():
    """Names, then the scripts that say something new (checks.py)."""
    for path in sorted(p for p in SCRIPTS.iterdir() if p.suffix in ('.py', '.sh')):
        path.write_text(path.read_text().replace(OLD, NEW))
    for name, edit in (('check-pmos.py', checks.pmos), ('check-dev5.py', checks.dev5), ('compare.py', lambda s: checks.compare(s, PRODUCTS))):
        (SCRIPTS / name).write_text(edit((SCRIPTS / name).read_text()))
    layouts = [json.loads((BASE / f'track-{t}/layout.json').read_text()) for t in (OLD, NEW)]
    (TRACK / 'test-boot.py').write_text(checks.boot((TRACK / 'test-boot.py').read_text(), *layouts))
    run(['sha256sum', '-c', '--strict', '--quiet', 'inputs.sha256'], cwd=BASE / f'pong-volatile-{NEW}')
    chain = BASE / f'pong-root-chain-{NEW}.sh'
    chain.write_text((WS / 'chain.now').read_text().replace(OLD, NEW))
    chain.chmod(0o700)
    for path in sorted(SCRIPTS.glob('*.py')):
        compile(path.read_text(), str(path), 'exec')
    for path in (chain, *SCRIPTS.glob('*.sh')):
        run(['bash', '-n', path])


def pins(base, stored):
    """board-pmos.sha256 and changed.txt from the files as they are. What differs from base45d must be what the base build and storage() say."""
    order, now = list(rows(SCRIPTS / 'board-pmos.sha256')), files(BOARD)
    order = [n.replace(f'.{OLD}-track', f'.{NEW}-track') for n in order]
    assert set(order) <= set(now)
    (SCRIPTS / 'board-pmos.sha256').write_text(''.join(f'{sha(now[n])}  {n}\n' for n in [*order, *sorted(set(now) - set(order))]))
    was, new = rows(TRACK / 'parent/board-pmos.sha256'), rows(SCRIPTS / 'board-pmos.sha256')
    differ = sorted(n[2:] for n in new if was.get(n) != new[n] and n != f'./.{NEW}-track')
    said = {n for n in base['changed'] if n != 'NativeAdrenoMetalV2.bundle' and not n.startswith('unixnu:')} | {n[2:] for n in stored}
    assert set(differ) == said, sorted(set(differ) ^ said)
    assert set(was) - set(new) == {f'./.{OLD}-track'}
    (SCRIPTS / 'changed.txt').write_text('\n'.join(differ) + '\n')
    say(f'{len(new)} board files pinned, {len(differ)} differ from {OLD}: {len(said) - len(stored)} of the base, {len(stored)} storage')


def run_chain():
    """The track's own chain from start to end. 75: Xcode must compile a source first (build.py does that and calls `make.py chain`)."""
    say(f'chain, log in {TRACK}/chain.log')
    env = dict(os.environ, PONG_NAME=f'-{Path.home().name}')  # the containers' names end with it: another root may build a track of the same name now
    with (TRACK / 'chain.log').open('w') as log:
        code = subprocess.run(['bash', BASE / f'pong-root-chain-{NEW}.sh', 'pmos'], cwd=BASE, env=env, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT).returncode
    text = (TRACK / 'chain.log').read_text()
    if code == 0 and text.splitlines()[-1].startswith('CHAIN: OK '):
        say(text.splitlines()[-1])
        generations('done')
        return
    print('\n'.join(text.splitlines()[-15:]))
    folder = Path(re.search(r'^New run directory (\S+)$', text, re.M).group(1))
    if 'kernel failed (' in text and "needs Xcode's macOS SDK: request " in (folder / 'kernel.log').read_text():
        sys.exit(75)
    raise SystemExit(f'the chain stopped ({code})')


def main():
    whole = (BASE / f'.{NEW}-make.lock').open('a')
    fcntl.flock(whole, fcntl.LOCK_EX | fcntl.LOCK_NB)
    space = (BASE / f'loop/ws/.{SRC}.lock').open('a')
    fcntl.flock(space, fcntl.LOCK_EX | fcntl.LOCK_NB)
    chain = (BASE / f'.pong-{NEW}-chain.lock').open('a')
    fcntl.flock(chain, fcntl.LOCK_EX | fcntl.LOCK_NB)
    step = sys.argv[1] if len(sys.argv) > 1 else ''
    if step:  # after 75: go on with the chain, or give up
        assert step in ('chain', 'back') and (BASE / f'{NEW}.before').is_dir()
    else:
        base, _ = verify_base()
        generations('begin')
    try:
        chain.close()  # the chain takes this one itself
        if step == 'back':
            raise SystemExit('given up')
        if step == 'chain':
            return run_chain()
        copy()
        parent()
        stored = storage()
        texts()
        stored |= fastkernel.apply(TRACK, BASE / f'UniXNU-{NEW}', BASE / f'pong-root-chain-{NEW}.sh', BASE / 'bootspeed-uefi/pack/fast')
        pins(base, stored)
        say('track staged')
        run(['python3', '-IB', SCRIPTS / 'runtime.py', 'check'], stdout=subprocess.DEVNULL)
        run(['python3', '-IB', SCRIPTS / 'stage.py', 'pmos'])
        for name in ('test-metal.py', 'test-boot.py'):
            run(['timeout', '200', 'python3', '-IB', TRACK / name, NEW])
        run_chain()
    except BaseException as e:
        if isinstance(e, SystemExit) and e.code == 75:
            raise
        generations('back')
        say(f'the new track failed and is in {BASE}/{NEW}.failed; what was there before is back')
        raise


if __name__ == '__main__':
    main()
