#!/opt/homebrew/bin/python3 -I
"""The Mac's side of build.py and check.py, without the build host: which files they send, what they refuse, and that the build host's text changes still fit
the files of image/ that they change."""
import hashlib
import json
from pathlib import Path
import runpy
import sys
import tempfile

PORT = Path(__file__).resolve().parents[2]
RESET, NMETAL = 'patches/xnu-12377/pong-reset.patch', 'patches/xnu-12377/pong-nmetal.patch'
wrong = 0


def expect(what, got, want):
    global wrong
    if got != want:
        wrong += 1
        print(f'{what}: expected {want!r}, got {got!r}')


def refused(what, function, *arguments):
    try:
        function(*arguments)
    except (SystemExit, AssertionError):
        return
    expect(what, 'accepted', 'refused')


def request(folder):
    """check.py: kernel sources live in the track inside pong-reset.patch, so one edited patch needs all of them beside it."""
    tool = runpy.run_path(str(PORT / 'check.py'))
    for name in ('xnu/bsd/kern/a.c', 'xnu/osfmk/b.h', RESET, NMETAL, 'patches/xnu-12377/pong-smp.patch', 'package/Gpu/x.c', 'package/Ufs/y.c'):
        (folder / name).parent.mkdir(parents=True, exist_ok=True)
        (folder / name).write_text('x')
    ask = lambda *rows: tool['request']([tuple(r.split()) for r in rows], folder)  # noqa: E731
    path = lambda *names: [f'{n.replace("xnu/", "xnu:", 1) if n.startswith("xnu/") else n}={folder / n}' for n in names]  # noqa: E731
    both = path('xnu/bsd/kern/a.c', 'xnu/osfmk/b.h')
    expect('a board file', ask('M package/Gpu/x.c'), (path('package/Gpu/x.c'), []))
    expect('a deleted board file', ask('D package/Gpu/old.c'), (['package/Gpu/old.c=-'], []))
    expect('a kernel source', ask('M xnu/osfmk/b.h'), (both[1:], []))
    expect('a patch', ask('M patches/xnu-12377/pong-smp.patch'), (path('patches/xnu-12377/pong-smp.patch', RESET) + both, []))
    expect('the patch that carries them', ask(f'M {RESET}', 'M xnu/osfmk/b.h'), (path(RESET) + both, []))
    expect('a kernel source back to the original', ask('D xnu/bsd/kern/gone.c'), (path(RESET) + both, []))
    expect('storage', ask('M package/Ufs/y.c', 'M package/Gpu/x.c'), (path('package/Gpu/x.c'), ['package/Ufs/y.c']))
    expect('what the build renews', ask(f'M {NMETAL}'), ([], [NMETAL]))


def meaning():
    same = lambda name, a, b: runpy.run_path(str(PORT / 'check.py'))['meaning'](name, a) == runpy.run_path(str(PORT / 'check.py'))['meaning'](name, b)  # noqa: E731
    expect('a comment in a table', same('b.toml', 'a = 1 # old\n', '# new\na = 1\n'), True)
    expect('a value in a table', same('b.toml', 'a = 1\n', 'a = 2\n'), False)
    expect('a # inside a text', same('b.toml', 'a = """\n# x\n"""\n', 'a = """\n# y\n"""\n'), False)
    expect('a comment in a script', same('b.py', '"""old"""\nx = 1  # a\n', '"""new"""\nx = 1\n'), True)
    expect('a number in a script', same('b.py', 'x = 1\n', 'x = 2\n'), False)
    expect('anything else', runpy.run_path(str(PORT / 'check.py'))['meaning']('b.sh', 'x'), None)


def sources():
    """build.py sends every kernel source and every file that differs from the base, and nothing that is missing here goes unseen."""
    tool = runpy.run_path(str(PORT / 'build.py'))
    found = tool['sources']()
    base = dict(reversed(line.split('  ', 1)) for line in (PORT / 'build/base.sha256').read_text().splitlines())
    here = {f.relative_to(PORT / 'image').as_posix(): f for f in (PORT / 'image').rglob('*') if f.is_file() and f.name != '.DS_Store'}
    for name, f in here.items():
        sent = name in found or 'xnu:' + name.removeprefix('xnu/') in found
        differs = hashlib.sha256(f.read_bytes()).hexdigest() != base.get(name)
        expect(name, sent, differs and not name.startswith('package/Ufs/'))
    expect('sent, but not in image/', [n for n, f in found.items() if f not in here.values()], [])


def fitting():
    """The gate as image/ has it still takes the changes for the plain kernel section; another firmware than the tested one is refused."""
    fast = runpy.run_path(str(PORT / 'build/fastkernel.py'), run_name='fastkernel')
    gate = (PORT / 'image/scripts/verify-pong-root-image.py').read_text()
    own = {k: '1' for k in fast['SWITCHES']}
    text = fast['gate'](gate, 'f' * 64, own)
    compile(text, 'gate', 'exec')
    expect('the firmware in the gate', (text.count('f' * 64), text.count(fast['OLD_FD'])), (1, 0))
    refused('a gate that was changed already', fast['gate'], text, 'f' * 64, own)
    refused('an unknown firmware switch', fast['switches'], {'PONG_LZ4': '1', **own})
    for name in ('make.py', 'checks.py', 'damage.py', 'relay.py', 'objects.py'):
        compile((PORT / 'build' / name).read_text(), name, 'exec')


def last_base(folder):
    """build.py --track takes the last base only if it was built from the files as they are now."""
    tool = runpy.run_path(str(PORT / 'build.py'))
    tool = tool['main'].__globals__
    built = []
    (folder / 'x').write_text('1')
    bundle = folder / 'NativeAdrenoMetalV2.bundle'
    bundle.mkdir()
    (bundle / 'code').write_text('1')

    class Answer:
        returncode = 1  # no other build is running
    tool.update(HERE=folder, sources=lambda: {'package/x': folder / 'x'}, build_base=lambda loop, items: built.append(items) or 'merge8src-1',
                build_track=lambda ssh, base: built.append(base) or 0, runpy=type('', (), dict(run_path=staticmethod(lambda *a, **k: dict(SSH=['no', 'host'], KIT='kit')))),
                subprocess=type('', (), dict(run=staticmethod(lambda *a, **k: Answer), DEVNULL=None)))

    def run(*words):
        sys.argv = ['build.py', *words, '--bundle', str(bundle)]
        built.clear()
        try:
            tool['main']()
        except SystemExit as e:
            return e.code or 0
        return 0
    (folder / 'driver.path').write_text('.')
    refused('no base yet', lambda: sys.exit(1) if run('--track') and not built else None)
    expect('a whole build', (run(), built[1:]), (0, ['merge8src-1']))
    expect('the track again', (run('--track'), built), (0, ['merge8src-1']))
    (bundle / 'code').write_text('2')
    expect('another driver', (bool(run('--track')), built), (True, []))
    (bundle / 'code').write_text('1')
    (folder / 'x').write_text('2')
    expect('another source', (bool(run('--track')), built), (True, []))
    expect('only the base', (run('--base'), len(built)), (0, 1))
    expect('then the track', (run('--track'), built), (0, ['merge8src-1']))
    assert json.loads((folder / 'out/base.json').read_text())['tag'] == 'merge8src-1'


with tempfile.TemporaryDirectory() as t:
    for number, part in enumerate((request, last_base)):
        (Path(t) / str(number)).mkdir()
        part(Path(t) / str(number))
meaning()
sources()
fitting()
print(f'what is sent, refused and changed: {wrong} wrong')
sys.exit(bool(wrong))
