#!/usr/bin/python3 -I
"""build/objects.py: says "same" exactly when it should. Small C files are compiled in pairs, and the answer about each pair is compared."""
from pathlib import Path
import subprocess
import sys
import tempfile

TOOL = Path(__file__).resolve().parents[2] / 'build/objects.py'
BASE = '''extern int ask(int), other(int);
extern int table[8];
static int spill = 1, overflow = 0;
static char buffer[64];
int *where = &table[1];
const char *text(void) { return "one text"; }
static __attribute__((noinline)) int twice(int x) { return x * 2 + spill; }
static __attribute__((noinline)) int half(int x) { return x / 2 + overflow; }
int policy(int x) { buffer[x & 63]++; return ask(twice(x)) + 45 + table[2] + buffer[x & 31]; }
int second(int x) { return half(x); }
void set(int x) { spill = x; overflow = x; }
'''
SAME = {
    'a comment and an empty line': ('int policy', '/* why */\n\nint policy'),
    'another name for a static function': ('twice', 'two_times'),
    'another name for a static variable': ('spill', 'may_spill'),
}
DIFFERENT = {
    'one constant': ('+ 45', '+ 46'),
    'another function called': ('ask(twice', 'other(twice'),
    'another static function called': ('ask(twice(x))', 'ask(half(x))'),
    'another element of a table read': ('table[2]', 'table[3]'),
    'another start value': ('spill = 1', 'spill = 2'),
    'a pointer to another element': ('&table[1]', '&table[2]'),
    'a pointer to another table': ('&table[1]', '&spare[1]'),
    'two variables with their values exchanged': ('spill = 1, overflow = 0', 'overflow = 1, spill = 0'),
    'another text': ('one text', 'two text'),
    'a larger buffer': ('buffer[64]', 'buffer[65]'),
    'another alignment': ('int spill = 1', 'int __attribute__((aligned(256))) spill = 1'),
    'another exported name': ('second', 'third'),
    'an export less': ('int second', 'static __attribute__((used)) int second'),
    'a weak function': ('int second', '__attribute__((weak)) int second'),
    'another section': ('int policy', '__attribute__((section("__TEXT,__other"))) int policy'),
}


def compiled(folder, source, *options):
    folder.mkdir(parents=True)
    (folder / 'x.c').write_text(source)
    subprocess.run(['clang', '-target', 'arm64-apple-macos13', '-O1', '-g', *options, '-c', 'x.c', '-o', 'x.o'], cwd=folder, check=True)
    (folder / 'x.c').unlink()


def ask(old, new):
    r = subprocess.run([sys.executable, '-I', TOOL, old, new], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def main():
    wrong = 0

    def expect(what, same, old, new):
        nonlocal wrong
        code, said = ask(old, new)
        if (code == 0) != same or same != said.strip().endswith(' 0 not'):
            wrong += 1
            print(f'{what}: expected {"same" if same else "different"}, got {code}: {said}')
    base = BASE.replace('extern int table[8];', 'extern int table[8], spare[8];')
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        compiled(t / 'base', base)
        for same, pairs in ((True, SAME), (False, DIFFERENT)):
            for what, (old, new) in pairs.items():
                changed = base.replace(old, new)
                assert changed != base, what
                folder = t / what.replace(' ', '-')
                compiled(folder, changed)
                expect(what, same, t / 'base', folder)
                expect(what + ', backwards', same, folder, t / 'base')
                for f in (t / 'base', folder):  # the same pair, only as archives
                    (t / 'packed' / folder.name / f.name).mkdir(parents=True)
                    subprocess.run(['libtool', '-static', '-o', t / 'packed' / folder.name / f.name / 'x.a', f / 'x.o'], check=True, capture_output=True)
                expect(what + ', in an archive', same, t / 'packed' / folder.name / 'base', t / 'packed' / folder.name / folder.name)
        compiled(t / 'two', base)
        compiled(t / 'two/more', base)
        expect('a file more', False, t / 'base', t / 'two')
        expect('a file less', False, t / 'two', t / 'base')
        (t / 'empty').mkdir()
        expect('nothing at all', False, t / 'empty', t / 'empty')
        expect('a folder that is not there', False, t / 'base', t / 'missing')
        (t / 'intel').mkdir()
        (t / 'intel/x.o').write_bytes(b'something else')
        expect('no object file', False, t / 'base', t / 'intel')
    print(f'{len(SAME)} kinds of harmless and {len(DIFFERENT) + 5} of real changes, {wrong} wrong answers')
    sys.exit(bool(wrong))


main()
