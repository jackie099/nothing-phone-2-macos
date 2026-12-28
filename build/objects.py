"""Runs on the build host: python3 - OLD_TREE NEW_TREE: which compiled files (*.o, XNU's *.cpo, and those inside *.a) differ in code or data. Debug information,
build paths, names of static functions and variables and the order of the symbol table do not count, so a clean-up that changes no behaviour shows nothing here."""
import hashlib
from pathlib import Path
import struct
import sys

ARM64, ADDEND = 0x0100000c, 10  # cpu type, ARM64_RELOC_ADDEND: its number is no section
ZEROED = (0x01, 0x0c, 0x12)     # S_ZEROFILL, S_GB_ZEROFILL, S_THREAD_LOCAL_ZEROFILL: a size without bytes in the file
STAB, EXT, SECT, WEAK_DEF = 0xe0, 0x01, 0x0e, 0x80


def content(d):
    """part -> digest: for each section its size, alignment, kind, bytes and what they refer to; for the file what other files can see. None when it is
    no arm64 Mach-O file. A reference to something in this file is a place and not a name: two variables that change places with their values differ."""
    if len(d) < 32 or d[:4] != b'\xcf\xfa\xed\xfe' or struct.unpack_from('<I', d, 4)[0] != ARM64:
        return None
    commands, _, flags = struct.unpack_from('<III', d, 16)
    sections, table, at = [], (0, 0, 0, 0), 32
    for _ in range(commands):
        cmd, size = struct.unpack_from('<II', d, at)
        if cmd == 0x19:  # LC_SEGMENT_64
            for i in range(struct.unpack_from('<I', d, at + 64)[0]):
                name, segment, *numbers = struct.unpack_from('<16s16sQQIIIIIII', d, at + 72 + 80 * i)
                sections.append((','.join(x.rstrip(b'\0').decode() for x in (segment, name)), *numbers))
        elif cmd == 2:  # LC_SYMTAB
            table = struct.unpack_from('<IIII', d, at + 8)
        at += size
    targets, seen = [], []
    offset, count, strings, _ = table
    for i in range(count):
        n, kind, sect, description, value = struct.unpack_from('<IBBHQ', d, offset + 16 * i)
        name = d[strings + n:d.index(b'\0', strings + n)].decode(errors='replace')
        place = f'{sections[sect - 1][0]}+{value - sections[sect - 1][1]}' if kind & SECT == SECT and sect else ''
        targets.append(name if not place or description & WEAK_DEF else place)
        if kind & EXT and not kind & STAB:
            seen.append(f'{name} {kind} {description} {place or value}')
    parts = {'symbols': digest(str(flags), *sorted(seen))}
    for name, _, size, offset, align, relocs, count, kind, *_ in sections:
        if name.startswith('__DWARF,') or name.endswith((',__compact_unwind', ',__eh_frame')):
            continue
        said = [f'{size} {align} {kind}', '' if kind & 0xff in ZEROED else d[offset:offset + size]]
        for i in range(count):
            where, what = struct.unpack_from('<iI', d, relocs + 8 * i)
            number, how = what & 0xffffff, what >> 24
            said.append(f'{where} {targets[number] if how >> 3 & 1 else number if how >> 4 == ADDEND else sections[number - 1][0]} {how}')
        while name in parts:
            name += '*'
        parts[name] = f'{size} {digest(*said)}'
    return parts


def digest(*texts):
    h = hashlib.sha256()
    for text in texts:
        data = text if isinstance(text, bytes) else text.encode()
        h.update(b'%d\n' % len(data) + data)
    return h.hexdigest()


def compiled(root):
    """name -> bytes of every compiled file below root. A file of an archive is ARCHIVE(NAME), with its number if there are several of that name."""
    out = {}
    for path in sorted(p for p in root.rglob('*') if p.suffix in ('.o', '.cpo', '.a') and p.is_file()):
        data, name = path.read_bytes(), str(path.relative_to(root))
        if not data.startswith(b'!<arch>\n'):
            out[name] = data
            continue
        at = 8
        while at + 60 <= len(data):
            member, size = data[at:at + 16].decode().strip(), int(data[at + 48:at + 58])
            body, at = data[at + 60:at + 60 + size], at + 60 + size + size % 2
            if member.startswith('#1/'):  # BSD: the name comes before the content
                length = int(member[3:])
                member, body = body[:length].rstrip(b'\0').decode(), body[length:]
            member = member.rstrip('/')
            if not member or member.startswith('__.SYMDEF'):
                continue
            key, n = f'{name}({member})', 2
            while key in out:
                key, n = f'{name}({member} {n})', n + 1
            out[key] = body
    return out


def main():
    a, b = (compiled(Path(root)) for root in sys.argv[1:3])
    if not a or not b:
        sys.exit(f'nothing to compare: {len(a)} and {len(b)} compiled files')
    same = different = 0
    known = {}  # an object is often there twice, by itself and in an archive

    def parts(data):
        key = hashlib.sha256(data).digest()
        if key not in known:
            known[key] = content(data)
        return known[key]
    for name in sorted(set(a) | set(b)):
        if name not in a or name not in b:
            print(f'ONLY {"new" if name in b else "old"}  {name}')
            different += 1
            continue
        if a[name] == b[name] or (x := parts(a[name])) is not None and x == parts(b[name]):
            same += 1
            continue
        different += 1
        x, y = x or {}, parts(b[name]) or {}
        print(f'DIFFERS  {name}  ' + ', '.join(s if s == 'symbols' else f'{s} {x.get(s, "-").split()[0]}->{y.get(s, "-").split()[0]}'
                                               for s in sorted(set(x) | set(y)) if x.get(s) != y.get(s)))
    print(f'{same} compiled files the same, {different} not')
    sys.exit(bool(different))


main()
