#!/usr/bin/env python3
"""(UniXNU-pong gate helper, written by GPT-6.3-Astra on 2026-12-20 for the IOService::_Dispatch PAC panic.)
Offline regression check for Pong DEVELOPMENT arm64e, 26C5035r, Clang 24.
Pass kernel.macho or a directory of the 19 *.iig.cpo files.
Checks the observed constant-IA dispatch forms, including outlined _Invoke
calls. Stops on unfamiliar forms. Not a general ARM data-flow verifier.
"""

from collections import Counter
from pathlib import Path
import mmap
import struct
import sys


def require(test, why):
    if not test:
        raise SystemExit("REVIEW " + why)


def read_code(path):
    """Read __text symbols, instructions and extern BRANCH26 relocations."""
    with path.open("rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:

        def get(fmt, p):
            return struct.unpack_from("<" + fmt, d, p)

        def string(p):
            return d[p : d.find(b"\0", p)].decode()

        def commands(base):
            require(get("I", base)[0] == 0xFEEDFACF, "expected Mach-O 64")
            p = base + 32
            for _ in range(get("I", base + 16)[0]):
                cmd, step = get("II", p)
                yield cmd, p
                p += step

        base = next(
            (
                get("Q", p + 16)[0]
                for c, p in commands(0)
                if c == 0x80000035
                and string(p + get("I", p + 24)[0]) == "com.apple.kernel"
            ),
            0,
        )
        obj = get("I", base + 12)[0] == 1
        sec = 0
        textsec = None
        for c, p in commands(base):
            if c == 2:
                symoff, ns, strings, _ = get("4I", p + 8)
            if c != 25:
                continue
            for i in range(get("I", p + 64)[0]):
                sec += 1
                q = p + 72 + i * 80
                if string(q) == "__text" and string(q + 16) == (
                    "__TEXT" if obj else "__TEXT_EXEC"
                ):
                    textsec = sec
                    va, size, off, _, rel, nrel = get("QQIIII", q + 32)
        require(textsec is not None, "missing __text")
        names, funcs = {}, {}
        for i in range(ns):
            s, t, sc, _, v = get("IBBHQ", symoff + i * 16)
            if sc == textsec and t & 0xEE == 0x0E:
                name = string(strings + s)
                if name.startswith("__ZN") or v not in names:
                    names[v] = name
        relocated = {}
        if obj:
            for j in range(nrel):
                at, flags = get("II", rel + j * 8)
                if flags >> 28 == 2 and flags & 0x08000000:
                    relocated[va + at] = string(
                        strings + get("I", symoff + 16 * (flags & 0xFFFFFF))[0]
                    )
        order = sorted(names) + [va + size]
        for start, end in zip(order, order[1:]):
            name = names[start]
            if not name.startswith("__ZN") or not (
                "_InvokeE5IORPC" in name
                or "8DispatchE5IORPC" in name
                or "9_DispatchEP" in name
            ):
                continue
            words = get(str((end - start) // 4) + "I", off + start - va)
            calls = {}
            for j, w in enumerate(words):
                if w & 0x7C000000 == 0x14000000:
                    pc = start + 4 * j
                    target = pc + (((w & 0x3FFFFFF) ^ 0x2000000) - 0x2000000) * 4
                    calls[j] = relocated.get(pc, names.get(target, ""))
            funcs[name] = start, words, calls
        return funcs


def mov17(w):
    require(w & 0xFFE0001F == 0xD2800011, f"expected movz x17, got {w:#x}")
    return (w >> 5) & 65535


def movreg(w, src):
    return (w & 0xFFFFFFE0) == (0xAA0003E0 | src << 16)


def blraa(w):
    return (w & 0xFFFFFC1F) == 0xD73F0811


def check(path):
    files = sorted(path.glob("*.iig.cpo")) if path.is_dir() else [path]
    if path.is_dir():
        require(len(files) == 19, "expected 19 IIG objects")
    funcs = {}
    for p in files:
        funcs.update(read_code(p))
    tally = Counter()
    for name, (base, words, calls) in funcs.items():
        if "_InvokeE5IORPC" in name:
            continue
        meta = "9MetaClass8Dispatch" in name
        kind = "static" if meta else "instance"
        pending = {j for j, t in calls.items() if "_InvokeE5IORPC" in t}
        tally[kind, "direct"] += sum("_ImplE" in t for t in calls.values())
        for j, w in enumerate(words):
            if w & 0xFFFFF800 not in (0xDAC10000, 0xDAC12000):
                continue
            where = f"{name}+{j * 4:#x}"
            require(w == 0xDAC10230 and movreg(words[j + 1], 16), where)
            signed = mov17(words[j - 1])
            reg = words[j + 1] & 31
            for k in range(j + 2, min(j + 20, len(words))):
                ins = words[k]
                if blraa(ins):
                    require((ins >> 5) & 31 == reg, where)
                    auth = mov17(words[k - 1])
                    route = "inline"
                    break
                if k in calls:
                    require(k in pending and reg == (1 if meta else 2), where)
                    pending.remove(k)
                    t = calls[k]
                    require(t in funcs, "missing " + t)
                    _, callee, _ = funcs[t]
                    branch = [i for i, x in enumerate(callee) if blraa(x)]
                    require(len(branch) == 1, t)
                    b = branch[0]
                    dst = (callee[b] >> 5) & 31
                    require(
                        dst == reg
                        or any(movreg(x, reg) and x & 31 == dst for x in callee[:b]),
                        t,
                    )
                    auth = mov17(callee[b - 1])
                    route = "outlined"
                    break
            else:
                raise SystemExit("REVIEW unresolved " + where)
            tally[kind, route] += 1
            if signed != auth:
                print(f"FAIL {where} {route} IA {signed:#06x} -> {auth:#06x}")
                tally["errors"] += 1
        require(not pending, "unpaired _Invoke in " + name)
    for kind in ("instance", "static"):
        print(
            kind, *(f"{r}={tally[kind, r]}" for r in ("direct", "inline", "outlined"))
        )
    print("mismatches", tally["errors"])
    for k, n in [("instance", 102), ("static", 16)]:
        require(
            sum(tally[k, r] for r in ("direct", "inline", "outlined")) == n,
            f"expected {n} {k} routes on this build",
        )
    return int(bool(tally["errors"]))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: check_iig.py kernel.macho | path/to/iokit/DEVELOPMENT")
    sys.exit(check(Path(sys.argv[1])))
