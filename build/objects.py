"""Runs on the build host: python3 - OLD_TREE NEW_TREE: which compiled files differ in code or data. Debug information, build paths and the order of the
symbol table do not count, so a clean-up that changes no behaviour shows nothing here."""
import hashlib
from pathlib import Path
import struct
import sys


def content(path):
    """section name -> digest of its bytes and relocations, with symbols by name; None when it is no arm64 Mach-O object."""
    d = path.read_bytes()
    if d[:4] != b'\xcf\xfa\xed\xfe':
        return None
    sections, symbols, at = [], None, 32
    for _ in range(struct.unpack_from('<I', d, 16)[0]):
        cmd, size = struct.unpack_from('<II', d, at)
        if cmd == 0x19:  # LC_SEGMENT_64
            for i in range(struct.unpack_from('<I', d, at + 64)[0]):
                s = struct.unpack_from('<16s16sQQIIIIIII', d, at + 72 + 80 * i)
                sections.append((s[1].rstrip(b'\0').decode(), s[0].rstrip(b'\0').decode(), s[2], s[3], s[4], s[6], s[7], s[8]))
        elif cmd == 2:
            symbols = struct.unpack_from('<IIII', d, at + 8)
        at += size
    names = []
    if symbols:
        offset, count, strings, _ = symbols
        for i in range(count):
            n, kind, sect, _, value = struct.unpack_from('<IBBHQ', d, offset + 16 * i)
            text = d[strings + n:d.index(b'\0', strings + n)].decode(errors='replace')
            if text[:1] in 'lL' and sect:  # a local label: its place counts, not its number
                text = f'{sections[sect - 1][1]}+{value - sections[sect - 1][2]}'
            names.append(text)
    out = {}
    for segment, name, _, size, offset, relocs, count, flags in sections:
        if segment == '__DWARF' or name in ('__compact_unwind', '__eh_frame'):
            continue
        h = hashlib.sha256(b'' if flags & 0xff in (1, 12) else d[offset:offset + size])
        for i in range(count):
            where, what = struct.unpack_from('<iI', d, relocs + 8 * i)
            target = names[what & 0xffffff] if what >> 27 & 1 else str(what & 0xffffff)
            h.update(f'{where} {target} {what >> 24}\n'.encode())
        out[f'{segment},{name}'] = f'{size} {h.hexdigest()}'
    return out


def main():
    old, new = map(Path, sys.argv[1:3])
    a, b = ({str(p.relative_to(root)): p for p in root.rglob('*.o') if p.is_file()} for root in (old, new))
    same = different = 0
    for name in sorted(set(a) | set(b)):
        if name not in a or name not in b:
            print(f'ONLY {"new" if name in b else "old"}  {name}')
            different += 1
            continue
        if a[name].read_bytes() == b[name].read_bytes() or (x := content(a[name])) == (y := content(b[name])) and x is not None:
            same += 1
            continue
        different += 1
        x, y = x or {}, y or {}
        print(f'DIFFERS  {name}  ' + ', '.join(f'{s} {x.get(s, "-").split()[0]}->{y.get(s, "-").split()[0]}' for s in sorted(set(x) | set(y)) if x.get(s) != y.get(s)))
    print(f'{same} compiled files the same, {different} not')
    sys.exit(bool(different))


main()
