"""Build host: makes the starting point base45d, which is to UniXNU 45d3308 what merge7p is to 185d7ba, without our syscall trace and WindowServer observer
in the kernel (pong-systrace.patch, pong-metal-observe.patch; the display driver's part of the second is pong-page-attributes.patch).
Run with HOME=~/pong-uefi-work/unibase2-home, a root of its own, so that nothing of an earlier base is touched (they are only read). The Mac has the files
beside this script, programs.py and expect.py one folder up. The first base45d, with those two patches, is in unibase-home (tag works-2026-12-29c).

  start.py checkout   UniXNU 45d3308 with our changes (unixnu.patch)
  start.py copy       the parts of merge7p under the new name, with start.patch
  start.py warm       XNU cloned and patched afresh, kernel built once from nothing (takes longer than the chain's time limit)
  start.py pins       the records of the new XNU tree; what they may differ in is written down here
  start.py chain      base45d's own complete chain with all its checks
"""
import hashlib
import json
import os
import pwd
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

os.umask(0o077)
HERE = Path(__file__).resolve().parent
BASE = Path.home() / 'pong-uefi-work'
MAIN = Path(pwd.getpwuid(os.getuid()).pw_dir) / 'pong-uefi-work'  # HOME is a root of its own here
LOOP = MAIN / 'unibase-home/pong-uefi-work/loop'  # the kit in use: its fastprelink.py knows the segment for read-only data that UniXNU has since 2f32611
OLD, NEW = 'merge7p', 'base45d'
COMMIT = '45d3308c932cc32ee3b604900ed4e347a4ba59d1'
DISPLAY = '8bb92fc1e1704e56be1f21cc49e606846bc11f9b'  # the display driver stays: our patches for this panel are proven on this one
REL = 'pong/macos-27.3-26C5035r/pong_macos'
CLI, TRACK, SCRIPTS, BOARD = BASE / f'UniXNU-{NEW}', BASE / f'track-{NEW}', BASE / f'track-{NEW}/scripts', BASE / f'track-{NEW}/board-pmos'
O, CHAIN = BASE / f'out-{NEW}' / REL, BASE / f'pong-root-chain-{NEW}.sh'
# 197, 12 new ones of UniXNU, less 3 that moved (counted once), csops-entitlements-teamid and our pong-dyld-flags-commpage; then two gone and one new
PATCHES = 203
GONE = [f'patches/xnu-12377/pong-{n}.patch' for n in ('dyld-flags-commpage', 'metal-observe', 'systrace')]  # what merge7p's board has and this one has not
ADDED = ['patches/xnu-12377/pong-page-attributes.patch']
# The camera extension. The workspace merge8src got it by hand (notes/camext/host/trust.py), so merge7p itself lacks it; every image since 2026-12-21 has it.
CAMERA = '730abd81ba217b909e704b93ae152330a2ad0a9f'
# Kernel sources that are pinned and that UniXNU changed between the two bases, and those that pong-systrace and pong-metal-observe
# had changed. Every other pinned source must stay as it was, byte for byte.
MOVED = {'bsd/kern/ubc_subr.c', 'osfmk/arm64/arm_vm_init.c', 'iokit/Kernel/IOUserClient.cpp', 'bsd/kern/kern_exec.c', 'bsd/vfs/vfs_syscalls.c'} | {
    'osfmk/console/serial_console.c', 'bsd/dev/arm/systemcalls.c', 'osfmk/arm64/bsd_arm64.c', 'bsd/kern/kern_exit.c', 'osfmk/arm64/sleh.c',
    'osfmk/arm/pmap/pmap.c'}


# HOME/loop.py is what build.py calls: the kit, with this root as its home. HOME/docker-limits, if it is there, holds options for `docker run`,
# for example "--cpus 24 --cpu-shares 256 -e JOBS=24" while somebody else needs the machine.
KIT = '''import os, runpy, sys
from pathlib import Path
here = Path(__file__).resolve().parent
limits = here / 'docker-limits'
os.environ.update(HOME=str(here), PONG_DOCKER=limits.read_text().strip() if limits.exists() else '')
sys.argv[0] = str(here / 'pong-uefi-work/loop/kit/loop.py')
runpy.run_path(sys.argv[0], run_name='__main__')
'''


PROGRAMS = '''        if v2.GATE in changed:
            import programs
            pairs = programs.replace(self, say, die)
            for path in [self.board / v2.GATE, *self.scripts.glob('*.py'), *self.scripts.glob('*.sh'), self.chain] if pairs else []:
                write(path, v2.rewrite(path.read_text(), pairs))
        if plugin:
'''
NAMES = ("        parent = re.findall(r'^PASS (.*)$', (self.pristine / 'image.log').read_text(), re.M)\n",
         "        import expect\n        parent = expect.names(re.findall(r'^PASS (.*)$', (self.pristine / 'image.log').read_text(), re.M), passed)\n")
EXPECT = '''        import expect
        expect.apply(self, write, say, die)
        self.display(before, changed)
        self.pins(before, changed)
'''


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def run(command, cwd=BASE, **kw):
    print('+', *map(str, command), flush=True)
    return subprocess.run(command, cwd=cwd, check=True, stdin=subprocess.DEVNULL, **kw)


def swap(path, *pairs):
    text = path.read_text()
    for old, new in pairs:
        assert text.count(old) == 1, (path, text.count(old), old[:90])
        text = text.replace(old, new)
    path.write_text(text)


def files(root):
    return {'./' + str(p.relative_to(root)): p for p in sorted(root.rglob('*')) if p.is_file()}


def root():
    assert BASE != MAIN and MAIN in BASE.parents
    BASE.mkdir(exist_ok=True)
    for name in ('UniXNU', 'uefi-pong', 'ref', 'ipsw', 'root-signing', 'private', 'bootspeed-uefi'):
        if not (BASE / name).is_symlink():
            (BASE / name).symlink_to(MAIN / name)
    if not (BASE / 'loop').exists():
        (BASE / 'loop/cache').mkdir(parents=True)
        shutil.copytree(LOOP / 'kit', BASE / 'loop/kit', ignore=shutil.ignore_patterns('*.bak-*', '__pycache__'))
        shutil.copytree(LOOP / 'cache/sdk', BASE / 'loop/cache/sdk')
        # Since 29 December the kit refuses a file in a folder that the base has not, against typing errors. build.py sends all of image/ and says so.
        swap(BASE / 'loop/kit/loop.py', ('def pick(name, wanted, board):', 'def pick(name, wanted, board, whole=False):'),
             ('if wanted not in board and str(Path(wanted).parent) not in folders:', 'if not whole and wanted not in board and str(Path(wanted).parent) not in folders:'),
             ("name = pick(item['name'], wanted, before)", "name = pick(item['name'], wanted, before, request.get('whole', False))"))
        # Our own programs in the trust list follow the gate, and the checks that count ours follow the board.
        for name in ('programs.py', 'expect.py'):
            shutil.copyfile(HERE / name, BASE / 'loop/kit' / name)
        swap(BASE / 'loop/kit/loop.py', NAMES, ('        if plugin:\n', PROGRAMS), ('        self.display(before, changed)\n        self.pins(before, changed)\n', EXPECT))
    (Path.home() / 'loop.py').write_text(KIT)


def checkout():
    root()
    if not CLI.exists():
        run(['git', 'clone', '-q', 'https://github.com/UniXNU/UniXNU.git', CLI])
    run(['git', 'checkout', '-q', '--force', '--detach', COMMIT], CLI)
    run(['git', 'submodule', 'update', '-q', '--init', '--force', '--recursive'], CLI)
    run(['git', 'clean', '-q', '-fdx'], CLI)
    run(['git', 'submodule', 'foreach', '-q', '--recursive', 'git checkout -q --force HEAD; git clean -q -fdx'], CLI)
    run(['git', 'checkout', '-q', DISPLAY], CLI / 'drivers/GopFramebuffer')
    run(['git', 'add', 'drivers/GopFramebuffer'], CLI)  # unixnu checks out what the index says before every build
    run(['patch', '--batch', '--fuzz=0', '--no-backup-if-mismatch', '-p1', '-i', HERE / 'unixnu.patch'], CLI)
    (CLI / f'.{NEW}-track').write_text('')


def copy():
    for old in (TRACK, BASE / f'out-{NEW}', BASE / f'pong-volatile-{NEW}', CHAIN):
        if old.is_dir():
            shutil.rmtree(old)
    old = MAIN / f'track-{OLD}'
    TRACK.mkdir()
    for name in 'probe..config probe.xnu-inputs.json probe.xnu-patches.list mt.ngpu mt.json v2.ngpu v2.json layout.json addon.json test-metal.py test-boot.py xnu.json xnu.patch'.split():
        shutil.copy2(old / name, TRACK / name)
    for name in ('board-pmos', 'scripts', 'fw', 'linux', 'radio', 'legacy'):
        run(['rsync', '-a', f'{old}/{name}/', f'{TRACK}/{name}/'])
    run(['rsync', '-a', f'{MAIN}/pong-volatile-{OLD}/', f'{BASE}/pong-volatile-{NEW}/'])
    run(['rsync', '-a', '--delete', f'{MAIN}/pong-volatile-merge5/', f'{BASE}/pong-volatile-merge5/'])  # runtime.py compares with it
    run(['rsync', '-a', '--exclude=boot.img', *(f'--exclude=/{REL}/{d}' for d in ('boot', 'payload', 'device-tree', 'logs', 'tree/.cache/xnu-work', 'tree/build/xnu')),
         f'{MAIN}/out-{OLD}/', f'{BASE}/out-{NEW}/'])
    (O / 'boot').mkdir(mode=0o700)
    for place in (BASE / f'out-{NEW}', BASE / f'pong-volatile-{NEW}', BOARD):
        os.rename(place / f'.{OLD}-track', place / f'.{NEW}-track')
    (TRACK / 'changed').write_text('')
    (TRACK / 'copy.log').write_text('COPY PASS\n')
    # merge7p's finished chain is what compare.py holds the new one against
    parent = next(d for d in sorted(MAIN.glob(f'pong-{OLD}-dev7-pmos.*'), key=lambda d: -d.stat().st_mtime) if (d / 'boot.sha256').is_file())
    to, made = TRACK / 'parent', MAIN / f'out-{OLD}/{REL}/tree/build/pong-hid'
    (to / 'pong-hid').mkdir(parents=True)
    for source, name in ((parent / 'boot.sha256', 'boot.sha256'), (parent / 'kernel.sha256', 'kernel.sha256'), (parent / 'image.log', 'gate.log'),
                         (old / 'scripts/board-pmos.sha256', 'board-pmos.sha256'), (MAIN / f'pong-volatile-{OLD}/inputs.sha256', 'inputs.sha256'),
                         *((made / n, f'pong-hid/{n}') for n in ('libPongHid.a', 'checked.json', 'PongPowerButton.o', 'PongPowerButton.late.o'))):
        shutil.copy2(source, to / name)
    (to / 'directory').write_text(parent.name + '\n')
    board()
    texts()
    trust()


def board():
    run(['rsync', '-a', '--delete', f'--exclude=.{NEW}-track', f'--exclude=.{OLD}-track', f'{MAIN}/track-{OLD}/board-pmos/', f'{BOARD}/'])
    run(['patch', '--batch', '--fuzz=0', '--no-backup-if-mismatch', '-p1', '-i', HERE / 'start.patch'], BOARD)


def texts():
    for path in sorted(p for p in SCRIPTS.iterdir() if p.suffix in ('.py', '.sh')):
        path.write_text(path.read_text().replace(OLD, NEW))
    CHAIN.write_text((MAIN / f'pong-root-chain-{OLD}.sh').read_text().replace(OLD, NEW))
    CHAIN.chmod(0o700)
    swap(CHAIN, ('197 patches', f'{PATCHES} patches'),
         ('48e074d233be2f616f4e6cda45ac75f63ca5825a2f6054cb1a0a61eab8e8f8fe', sha(CLI / 'scripts/unixnu/devicetree.py')),
         ('docker run --pull=never', 'docker run ${PONG_DOCKER:-} --pull=never'),
         # make.py gives the containers of this root names of their own, so that the same track can be built in another root at the same time
         (f'--name "unixnu-pong-{NEW}"', f'--name "unixnu-pong-{NEW}"${{PONG_NAME:-}}'))
    swap(SCRIPTS / 'pong-kernel-root-n.sh', ('-j 60', '-j "${JOBS:-60}"'))
    swap(SCRIPTS / 'stage.py', ('len(plan)==197', f'len(plan)=={PATCHES}'), ('results, 197 patches', f'results, {PATCHES} patches'))
    swap(SCRIPTS / 'check-stamp.py', ('len(paths) != 197', f'len(paths) != {PATCHES}'), ("'pong-metal-observe.patch'", "'pong-page-attributes.patch'"))
    swap(SCRIPTS / 'pong-image-root-n.sh', (' --kernel-arg pong-systrace=0', ''))
    # What the observer took is gone from kern.pong_metal: 3 printed its numbers and is refused now. The tests ask for everything else as before.
    swap(TRACK / 'test-metal.py', ('assert(!command(3)&&dumps==1&&command(4)==EINVAL', 'assert(command(3)==EINVAL&&command(4)==EINVAL'), ('static int dumps,dirs', 'static int dirs'),
         ('#define pong_metal_summary(cb) (++dumps)\n', ''), ('invalid input, dump, USB', 'invalid input, USB'))
    for name in ('test-metal.py', 'test-boot.py'):
        text = (TRACK / name).read_text()
        assert 'pong_metal_observe' in text
        (TRACK / name).write_text(text.replace('pong_metal_observe', 'pong_metal_mode'))
    text = (SCRIPTS / 'compare.py').read_text()
    products = text[text.index('KERNEL={'):text.index('}', text.index('KERNEL={')) + 1]
    swap(SCRIPTS / 'compare.py', (f"removeprefix('{MAIN}/')", f"removeprefix('{BASE}/').removeprefix('{MAIN}/')"),
         ("rows(t/'parent'/f.name,'dpu5')", f"rows(t/'parent'/f.name,'{OLD}')"),
         ("    assert a.keys()<=b.keys()\n", f"    assert [sorted(a.keys()-b.keys()),sorted(b.keys()-a.keys())]==([{GONE},{ADDED}] if k=='board' else [[],[]])\n"),
         # another XNU, and drivers that call the observer no more: GPU and display. The archives of USB, Ethernet, Wi-Fi and HID come out byte for byte
         # as merge7p has them.
         (products, "KERNEL={'kernel.macho','libPongGpu.a','libNativeLegacyDisplay.late.a','build-report.json'}"),
         ("list(diff)==['boot-shims.bin','owner-trust.bundle']", "list(diff)==['owner-trust.bundle']"),
         ("# dpu5's own HID build, copied when this track was made: main keeps working in track-dpu5.", f"# {OLD}'s own HID build, copied when this track was made."),
         ("for base,rep in [('dpu5',a)", f"for base,rep in [('{OLD}',a)"), ("if base=='dpu5' else", f"if base=='{OLD}' else"),
         ("(old/'pong-hid'/obj).read_bytes()!=(new/'pong-hid'/obj).read_bytes()", "(old/'pong-hid'/obj).read_bytes()==(new/'pong-hid'/obj).read_bytes()"),
         ('both button objects differ from dpu5 (display sleep chord)', f'both button objects identical to {OLD}'))
    for path in SCRIPTS.glob('*.py'):
        compile(path.read_text(), str(path), 'exec')
    for path in (CHAIN, *SCRIPTS.glob('*.sh')):
        run(['bash', '-n', path])


def trust():
    """CAMERA in the owner's module of the trust list, which holds the programs that are not Apple's; Apple's modules stay byte for byte. The list and the
    number of its entries are checked in three places, which say the new ones."""
    runtime, tool = BASE / f'pong-volatile-{NEW}', CLI / 'scripts/trust-append-module.py'
    bundle = (MAIN / f'pong-volatile-{OLD}/owner-trust.bundle').read_bytes()
    count = struct.unpack_from('<I', bundle)[0]
    starts = struct.unpack_from(f'<{count}I', bundle, 4)
    owner = [bundle[i:i + 20].hex() for i in range(starts[-1] + 24, len(bundle), 24)]
    assert struct.unpack_from('<I', bundle, starts[-1] + 20)[0] == len(owner) == 10 and CAMERA not in owner
    with tempfile.TemporaryDirectory(dir=TRACK) as t:
        apple, made = Path(t, 'apple'), Path(t, 'made')
        apple.write_bytes(struct.pack(f'<{count}I', count - 1, *[s - 4 for s in starts[:-1]]) + bundle[starts[0]:starts[-1]])
        for names in (owner, [*owner, CAMERA]):
            run(['python3', '-IB', tool, apple, made, *sorted(names)], stdout=subprocess.DEVNULL)
            assert (made.read_bytes() == bundle) == (names is owner)
        new = made.read_bytes()
    assert new[:starts[-1]] == bundle[:starts[-1]] and len(new) == len(bundle) + 24
    (runtime / 'owner-trust.bundle').write_bytes(new)
    manifest = (MAIN / f'pong-volatile-{OLD}/inputs.sha256').read_text()
    (runtime / 'inputs.sha256').write_text(manifest)
    swap(runtime / 'inputs.sha256', (hashlib.sha256(bundle).hexdigest(), sha(runtime / 'owner-trust.bundle')))
    before, after = hashlib.sha256(manifest.encode()).hexdigest(), sha(runtime / 'inputs.sha256')
    last, bt = "'b1923bda8b71ad21fcd3019d0378788726b7c787'", "'90e909005a3fdfadbd7c238051b171a840485939'"
    swap(CHAIN, (before, after))
    swap(SCRIPTS / 'runtime.py', (f'{bt}])\nassert len(set(full))==len(full)==10', f"{bt}, '{CAMERA}'])\nassert len(set(full))==len(full)==11"),
         ('off[-1]+20)[0]==10', 'off[-1]+20)[0]==11'))
    swap(BOARD / 'scripts/verify-pong-root-image.py', (f'{last}])]', f"{last}, '{CAMERA}'])]"), (f'{last}}}) == 7', f"{last}, '{CAMERA}'}}) == 8"),
         ('+20)[0]==10 and tc == expected', '+20)[0]==11 and tc == expected'), ('only the 10 Mac-verified', 'only the 11 Mac-verified'), (before, after))


def boardlist():
    pins, now = SCRIPTS / 'board-pmos.sha256', files(BOARD)
    order = [l.split('  ', 1)[1].replace(f'.{OLD}-track', f'.{NEW}-track') for l in pins.read_text().splitlines()]
    pins.write_text(''.join(f'{sha(now[n])}  {n}\n' for n in [*(n for n in order if n in now), *sorted(set(now) - set(order))]))
    was = dict(reversed(l.split('  ')) for l in (TRACK / 'parent/board-pmos.sha256').read_text().splitlines())
    differ = sorted(n[2:] for n in was.keys() | now.keys() if '-track' not in n and (n not in now or was.get(n) != sha(now[n])))
    (SCRIPTS / 'changed.txt').write_text('\n'.join(differ) + '\n')
    print('board files that differ from', OLD, *differ, sep='\n  ')


# In the container, before the first build: XNU cloned and patched as unixnu does it. Apple's headers that newer XNU leaves out come from merge7p's tree
# instead of the network; each must have the git blob hash that unixnu's own list has for it.
SOURCES = '''
import hashlib, json, os, shutil, sys
from pathlib import Path
sys.path.insert(0, '/work/UniXNU/scripts')
from unixnu import cli, feeds, kernel, patches
from unixnu.config import Context
ctx = Context(cli.parser().parse_args(['status', '-D', '/work/UniXNU-pong-root', '--os', 'macos-27']))
modules = feeds.resolve(ctx)
original = patches.run
def run(command, **kw):
    if str(command[-1]).endswith('/prepare-xnu-source.py'):
        for name, folder in (('driverkit-crypto-*', 'iokit/DriverKit/crypto'), ('driverkit-[0-9]*', 'iokit/DriverKit'), ('trustcache-*', 'EXTERNAL_HEADERS/TrustCache')):
            lists = list((ctx.tree / '.cache/sources').glob(f'xnu-{name}.json'))
            assert len(lists) == 1, lists
            for entry in json.loads(lists[0].read_text()):
                to, old = ctx.tree / '.cache/xnu-work' / folder / entry['name'], Path('/old-xnu') / folder / entry['name']
                if entry['type'] != 'file' or not entry['name'].endswith('.h') or to.exists():
                    continue
                data = old.read_bytes()
                assert hashlib.sha1(b'blob ' + str(len(data)).encode() + bytes(1) + data).hexdigest() == entry['sha'], old
                to.parent.mkdir(parents=True, exist_ok=True)
                to.write_bytes(data)
    return original(command, **kw)
patches.run = run
patches.prepare(ctx, modules, env=dict(os.environ, **kernel.version_env(modules, ctx)))
'''


def warm():
    """The chain's kernel stage without its two checks of records that do not exist yet."""
    boardlist()
    text = (SCRIPTS / 'pong-kernel-root-n.sh').read_text()
    guard = (SCRIPTS / 'guard.sh').read_text()
    for line in ('cmp "$W/xnu-inputs.json" /track/probe.xnu-inputs.json\n', 'cmp "$W/xnu-patches.list" /track/probe.xnu-patches.list\n'):
        assert guard.count(line) == 1
        guard = guard.replace(line, '')
    text, n = re.subn(r'^python3 -IB /track/scripts/check-stamp.py \w+\n', '', text, flags=re.M)
    assert n == 2 and text.count('. /track/scripts/guard.sh\n') == 1
    warm = BASE / 'warm'
    shutil.rmtree(warm, ignore_errors=True)
    (warm / 'home').mkdir(parents=True)
    build = 'echo "STAGE build kernel ($(date +%H:%M:%S))"\n'
    assert text.count(build) == 1
    text = text.replace(build, './unixnu tree -D "$D" --os macos-27\npython3 -IB /sources.py\n' + build)
    (warm / 'warm.sh').write_text(text.replace('. /track/scripts/guard.sh\n', guard))
    (warm / 'sources.py').write_text(SOURCES)
    old_xnu = MAIN / f'out-{OLD}/{REL}/tree/.cache/xnu-work'
    chain = CHAIN.read_text()
    cut = lambda a, b: chain[chain.index(a):chain.index(b, chain.index(a)) + len(b)]  # noqa: E731
    head = cut('track=$base/', 'done\n').replace('variant=${1:-pmos}', 'variant=pmos').replace('board-$1', 'board-pmos')
    builder = cut('builder() {', '\n}\n')
    for old, new in (('timeout -k 25 640 ', ''), ('"/track/scripts/pong-$stage-root-n.sh"', '/warm.sh'), ('"${mounts[@]}"', f'--mount type=bind,src={warm}/warm.sh,dst=/warm.sh,readonly '
                      f'--mount type=bind,src={warm}/sources.py,dst=/sources.py,readonly --mount type=bind,src={old_xnu},dst=/old-xnu,readonly "${{mounts[@]}}"')):
        assert builder.count(old) == 1, old
        builder = builder.replace(old, new)
    (warm / 'run.sh').write_text(f'set -euo pipefail\numask 077\ncd {BASE}\nbase=$PWD\n{head}logs={warm}\n{builder}builder kernel\n')
    run(['bash', warm / 'run.sh'])


def pins():
    """Only after `warm`: the stamp, the list of patches and the digests of the pinned kernel sources."""
    old = json.loads((MAIN / f'track-{OLD}/scripts/sources.json').read_text())
    work, was, now = O / 'tree/.cache/xnu-work', old['after'], {}
    for name, digest in was.items():
        now[name] = sha(work / name)
        assert (now[name] != digest) == (name in MOVED), f'{name}: {"changed" if now[name] != digest else "the same"}, which is not what UniXNU did to it'
    (SCRIPTS / 'sources.json').write_text(json.dumps({'after': now}, indent=1) + '\n')
    for name in ('xnu-inputs.json', 'xnu-patches.list'):
        shutil.copyfile(O / name, TRACK / f'probe.{name}')
    names = [Path(l).name for l in (O / 'xnu-patches.list').read_text().splitlines()]
    assert len(names) == PATCHES and not {'csops-entitlements-teamid.patch', *(Path(n).name for n in GONE)} & set(names), len(names)
    gate = BOARD / 'scripts/verify-pong-root-image.py'
    text = gate.read_text()
    for name in sorted(MOVED):
        if was[name] in text:
            print(f'gate: {name} {was[name][:12]} -> {now[name][:12]}, {text.count(was[name])} places')
            text = text.replace(was[name], now[name])
    gate.write_text(text)
    boardlist()


def chain():
    shutil.rmtree(TRACK / 'image-started', ignore_errors=True)
    run(['python3', '-IB', SCRIPTS / 'runtime.py', 'check'], stdout=subprocess.DEVNULL)
    run(['python3', '-IB', SCRIPTS / 'stage.py', 'pmos'])
    run(['bash', CHAIN, 'pmos'])


if __name__ == '__main__':
    for step in sys.argv[1:]:
        {'checkout': checkout, 'copy': copy, 'warm': warm, 'pins': pins, 'chain': chain}[step]()
