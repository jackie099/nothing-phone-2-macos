#!/opt/homebrew/bin/python3 -I
"""The Mac's side of build.py and check.py, without the build host: which files they send, what they refuse, and that the build host's text changes still fit
the files of image/ that they change."""
import contextlib
import hashlib
import io
import json
from pathlib import Path
import runpy
import shutil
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


def request():
    """check.py: what goes to the build, and that an edited pong-reset.patch does not take back the kernel sources that the track carries in it."""
    tool = runpy.run_path(str(PORT / 'check.py'))
    ask = lambda *rows: tool['request']([tuple(r.split()) for r in rows], Path('/i'))  # noqa: E731
    expect('a board file', ask('M package/Gpu/x.c', 'A package/Gpu/new.c'), (['package/Gpu/x.c=/i/package/Gpu/x.c', 'package/Gpu/new.c=/i/package/Gpu/new.c'], False, []))
    expect('a deleted board file', ask('D package/Gpu/old.c'), (['package/Gpu/old.c=-'], False, []))
    expect('a kernel source', ask('M xnu/osfmk/b.h'), (['xnu:osfmk/b.h=/i/xnu/osfmk/b.h'], False, []))
    expect('a patch', ask('M patches/xnu-12377/pong-smp.patch'), (['patches/xnu-12377/pong-smp.patch=/i/patches/xnu-12377/pong-smp.patch'], False, []))
    expect('the patch that carries kernel sources', ask(f'M {RESET}'), ([], True, []))
    expect('a kernel source back to the original', ask('D xnu/bsd/kern/gone.c'), ([], True, []))
    expect('storage', ask('M package/Ufs/y.c', 'M package/Gpu/x.c'), (['package/Gpu/x.c=/i/package/Gpu/x.c'], False, ['package/Ufs/y.c']))
    expect('what the build renews', ask(f'M {NMETAL}'), ([], False, [NMETAL]))
    part = lambda name, text: f'--- a/{name}\n+++ b/{name}\n@@ -1,1 +1,2 @@\n x\n+{text}\n'  # noqa: E731
    track = 'old head\n' + part('a.c', 'old') + part('k.c', 'folded source') + part('gone.c', 'folded source')
    new = 'head\n' + part('a.c', 'new') + part('k.c', 'base') + part('b.c', 'new') + part('gone.c', 'base')
    expect('both together', tool['carrier'](track, new, {'k.c'}), 'head\n' + part('a.c', 'new') + part('b.c', 'new') + part('gone.c', 'base') + part('k.c', 'folded source'))


def lines():
    """check.py --lines: what stays keeps its line number."""
    pad = runpy.run_path(str(PORT / 'check.py'))['same_lines']
    old = 'a\n/* one\n * two */\nb\n#define M \\\n\tx \\\n\ty \\\n\tz\nc\n'
    new = 'a\n/* one */\nb\n#define M \\\n\tx \\\n\tz\nc\n'
    got = pad(old, new)
    expect('lines', [(line, n) for n, line in enumerate(got.splitlines()) if line in 'abc' and line], [(line, n) for n, line in enumerate(old.splitlines()) if line in 'abc'])
    expect('text', [line for line in got.splitlines() if line.strip('\\')], new.splitlines())
    expect('a macro stays whole', got.count('\\\n'), old.count('\\\n'))
    expect('moved text', pad('m\nm\na\nb\nc\n', 'a\nm\nm\nb\nc\n').splitlines()[-2:], ['b', 'c'])
    patch = '--- a/f\n+++ b/f\n@@ -1,2 +1,5 @@\n x\n+one\n+two\n+three\n y\n@@ -9,1 +12,2 @@\n z\n+gone\n'
    clean = '--- a/f\n+++ b/f\n@@ -1,2 +1,4 @@\n x\n+1\n+three\n y\n'
    expect('a patch', pad(patch, clean, True), patch.replace('+one\n+two', '+1\n+').replace('+gone', '+'))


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
    # the kit takes other comments in the list of patches, not another list
    patches = [entry for line in here['patches/xnu-12377/series'].read_text().splitlines() if (entry := line.split('#')[0].strip())]
    expect('the list of patches', hashlib.sha256('\n'.join(patches).encode()).hexdigest(), 'a7973e2b1f0e48989fd5f47faa5d63a9df21ed441d1b53c8c7defcfa4def41bf')
    # make.py refuses a base whose kernel file is not the one that the whole file here was made from
    expect('whole kernel files, tied to what they were made from', set(tool['listed'](PORT / 'build/xnu.sha256')), {n.removeprefix('xnu/') for n in here if n.startswith('xnu/')})


def same_board(folder):
    """make.py refuses a workspace whose board is not image/; build.py names every file for that, but those that the kit writes itself."""
    tool, make = runpy.run_path(str(PORT / 'build.py')), runpy.run_path(str(PORT / 'build/make.py'), run_name='make')
    wanted, unlike = tool['board'](), make['unlike']
    names = {f.relative_to(PORT / 'image').as_posix() for f in (PORT / 'image').rglob('*') if f.is_file() and f.name != '.DS_Store'}
    expect('not compared', {n for n in names - set(wanted) if not n.startswith(('xnu/', 'package/Ufs/'))}, tool['RENEWED'])
    shutil.copytree(PORT / 'image', folder)
    expect('the same board', unlike(folder, wanted), [])
    (folder / 'package/PongMode.h').write_text('older')
    (folder / 'package/Gpu/PongCameraPart.h').unlink()
    expect('an older and a missing file', unlike(folder, wanted), ['package/Gpu/PongCameraPart.h', 'package/PongMode.h'])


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


def one_phone(folder):
    """mine.py: the values of one phone go into a copy; what does not fit exactly is refused, and digests of a changed file follow."""
    board = runpy.run_path(str(PORT / 'mine.py'))['board']
    image, patch = folder / 'image', folder / 'mine/values.patch'
    image.mkdir()
    (image / 'gate.h').write_text('// place\nfirst = 0\n// end\n')
    (image / 'check.py').write_text(f"GATE = '{hashlib.sha256((image / 'gate.h').read_bytes()).hexdigest()}'\n")
    expect('without values', board(here=folder), image)
    patch.parent.mkdir()
    patch.write_text('--- a/image/gate.h\n+++ b/image/gate.h\n@@ -1,3 +1,3 @@\n // place\n-first = 0\n+first = 7\n // end\n')
    out = board(here=folder)
    expect('the copy has the value', (out / 'gate.h').read_text(), '// place\nfirst = 7\n// end\n')
    expect('its digest follows', (out / 'check.py').read_text(), f"GATE = '{hashlib.sha256((out / 'gate.h').read_bytes()).hexdigest()}'\n")
    expect('the source has not', (image / 'gate.h').read_text(), '// place\nfirst = 0\n// end\n')
    expect('a folder for each', board('other', folder).name, 'other')
    (image / 'gate.h').write_text('// one\n// more\n// place\nfirst = 0\n// end\n')
    out = board(here=folder)
    expect('two lines came above it', (out / 'gate.h').read_text(), '// one\n// more\n// place\nfirst = 7\n// end\n')
    expect('no copy is left', sorted(f.name for f in out.iterdir()), ['check.py', 'gate.h'])
    (image / 'gate.h').write_text('// moved\nfirst = 0\n// end\n')
    refused('a line beside the value has changed', board, 'board', folder)
    expect('and nothing half done', (folder / 'out/board').exists(), False)


def last_base(folder):
    """build.py --track takes the last base only if it was built from the files as they are now."""
    tool = runpy.run_path(str(PORT / 'build.py'))
    tool = tool['main'].__globals__
    built, roots = [], {tool['NEW']: 'another root'}
    (folder / 'x').write_text('1')
    bundle = folder / 'NativeAdrenoMetalV2.bundle'
    bundle.mkdir()
    (bundle / 'code').write_text('1')

    class Answer:
        returncode = 1  # no other build is running
    tool.update(HERE=folder, sources=lambda: {'package/x': folder / 'x'}, build_base=lambda loop, items: built.append(items) or 'src45d-1',
                build_track=lambda loop, base: built.append(base) or 0, runpy=type('', (), dict(run_path=lambda *a, **k: dict(SSH=['no', 'host'], ROOTS=roots, board=lambda name: folder))),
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
    with contextlib.redirect_stdout(io.StringIO()) as said:
        refused('no base yet', lambda: sys.exit(1) if run('--track') and not built else None)
    expect('its own root on the build host, whatever pong-loop says', (roots, 'another root' in said.getvalue()), ({t: tool['HOME'] for t in (tool['OLD'], tool['NEW'])}, True))
    expect('a whole build', (run(), built[1:]), (0, ['src45d-1']))
    expect('the track again', (run('--track'), built), (0, ['src45d-1']))
    (bundle / 'code').write_text('2')
    expect('another driver', (bool(run('--track')), built), (True, []))
    (bundle / 'code').write_text('1')
    (folder / 'x').write_text('2')
    expect('another source', (bool(run('--track')), built), (True, []))
    expect('only the base', (run('--base'), len(built)), (0, 1))
    expect('then the track', (run('--track'), built), (0, ['src45d-1']))
    assert json.loads((folder / 'out/base.json').read_text())['tag'] == 'src45d-1'


with tempfile.TemporaryDirectory() as t:
    last_base(Path(t))
with tempfile.TemporaryDirectory() as t:
    one_phone(Path(t))
with tempfile.TemporaryDirectory() as t:
    same_board(Path(t) / 'board')
request()
lines()
meaning()
sources()
fitting()
print(f'what is sent, refused and changed: {wrong} wrong')
sys.exit(bool(wrong))
