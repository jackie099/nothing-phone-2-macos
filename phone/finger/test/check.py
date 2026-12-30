#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""check.py TOOL FIRMWARE WORK: the C client against the Python client that works on the phone under Linux.

The Python side is the real code: Goodix, gp_file and fs_listener out of tools/pong-goodix-qtee.py and the class Engine out of
tools/pong-fpd/pong-fpd, over a pretended /dev/tee0. Both sides write down each call into the secure world in the same words, and the two
lists have to be equal, byte by byte. Only the clock in the header is compared loosely."""
import ast, ctypes, hashlib, importlib.util, os, pathlib, stat, struct, subprocess, sys, threading, time

tool, firmware, work = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
project = pathlib.Path(__file__).resolve().parents[4]
QTEE, FPD = project / "tools/pong-goodix-qtee.py", project / "tools/pong-fpd/pong-fpd"
FINGER, CALI = 0x1234ABCD, "mnt/vendor/persist/goodix/cali_data.so"
lines = []


def need(good, what):
    if not good:
        raise SystemExit(f"FAILED: {what}")


# ---- the Python client ----
def engine(files):
    tree = ast.parse(FPD.read_text())
    keep = [n for n in tree.body if isinstance(n, ast.ClassDef) and n.name in ("Engine", "SensorError", "SensorLost") or
            isinstance(n, ast.Assign) and any(isinstance(x, ast.Name) and (x.id == "CFG" or x.id == "E_SENSOR") for x in n.targets)]
    space = dict(os=os, struct=struct, time=time, ctypes=ctypes, threading=threading, importlib=importlib, log=lambda *a: None)
    exec(compile(ast.Module(keep, []), str(FPD), "exec"), space)
    sysfs = work / "sysfs"
    sysfs.mkdir(exist_ok=True)
    e = space["Engine"](dict(space["CFG"], qtee=str(QTEE), firmware=firmware, fs_root=str(files), sysfs=str(sysfs)))
    gf, sizes = e.gf, {}
    names = {gf.OBJ_NULL: 1, 100: 100}

    class Tee(gf.Tee):
        def __init__(self, dev=""):
            self._keep, self.memory = [], {}

        def shm(self, data):
            sid, m, n = self.shm_map(len(data))
            m[:] = data
            return sid, n

        def shm_map(self, size):
            sid = 1000 + len(self.memory)
            self.memory[sid] = bytearray(size)
            return sid, self.memory[sid], size

        def invoke(self, obj, op, params):
            order = {gf.UBUF_IN: 0, gf.UBUF_OUT: 1, gf.OBJ_IN: 2, gf.OBJ_OUT: 3}
            obj = names.get(obj, obj)
            text = [f"call {obj} {op}"]
            for i, (kind, a, b) in enumerate(sorted(params, key=lambda p: order[p[0]])):
                if kind == gf.UBUF_IN:
                    text.append("in:" + (ctypes.string_at(a, b).hex() if b else ""))
                elif kind == gf.UBUF_OUT:
                    text.append(f"out:{b}")
                elif kind == gf.OBJ_OUT:
                    text.append("new")
                elif a == gf.OBJ_NULL:
                    text.append("none")
                elif b == gf.OBJ_FLAG_USER:
                    text.append(f"listener:{a}")
                elif obj == 300:
                    text.append("sha256:" + hashlib.sha256(self.memory[a]).hexdigest())
                elif obj == 400 and i == 6:
                    text.append(f"memory:{len(self.memory[a])}:" + bytes(self.memory[a]).rstrip(b"\0").hex())
                else:
                    text.append(f"memory:{len(self.memory[a])}")
            lines.append(" ".join(text))
            new = {1: 100, 300: 400}.get(obj, 0)
            if obj == 100:              # a service: 87 registers listeners, 122 loads
                new = 200 if ctypes.string_at(params[0][1], 4) == struct.pack("<I", 87) else 300
            return 0, [(k, new if k == gf.OBJ_OUT else a, b, 0) for k, a, b in params]

    gf.Tee = Tee
    gf.Supplicant.loop = lambda self: None
    return e


def by_python(files, what):
    lines.clear()
    e = engine(files)
    e.start()
    what(e)
    return list(lines)


def enroll(e):
    e.enroll_begin()
    for _ in range(5):
        e.enroll_step()
    e.enroll_save(0, FINGER)
    e.cancel()


def match(e):
    e.auth_begin()
    for _ in range(3):
        e.auth_step()
    e.cmd(0, 12, 0x30)              # POST_AUTHENTICATE, as in tenroll
    e.cancel()


# ---- the C client ----
def by_c(home, *words, event=None, more={}):
    log = work / "log"
    log.unlink(missing_ok=True)
    env = dict(os.environ, FAKE_LOG=str(log), **more)
    if event:
        env["FAKE_EVENT"] = event
    r = subprocess.run([tool, "--any-owner", "--home", str(home), "--firmware", firmware, "--screen", "/bin/cat", "--seconds", "8", *words],
                       env=env, capture_output=True, text=True, timeout=20)
    return r, log.read_text().splitlines() if log.exists() else []


def clock(line):                    # takes the time out of a command's header
    w = line.split(" ")
    if w[:2] != ["call", "400"] or len(w[3]) != 3 + 128:
        return line, None
    ms = struct.unpack("<Q", bytes.fromhex(w[3][3 + 32:3 + 48]))[0]
    w[3] = w[3][:3 + 32] + "*" + w[3][3 + 48:]
    return " ".join(w), ms


def same(name, c, python):
    c = [clock(x) for x in c if x.startswith("call")]
    python = [clock(x) for x in python]
    for i, ((a, ta), (b, tb)) in enumerate(zip(c, python)):
        need(a == b, f"{name}, call {i}:\n  C      {a[:700]}\n  Python {b[:700]}")
        need(ta is None or abs(ta - tb) < 60000 or abs(ta - tb) > 86340000, f"{name}, call {i}: the clock says {ta}, Python {tb}")
    need(len(c) == len(python), f"{name}: {len(c)} calls, Python makes {len(python)}")
    print(f"{name}: {len(c)} calls, all as in Python")


def folder(name):
    home = work / name
    (home / "fs" / CALI).parent.mkdir(parents=True)
    (home / "fs" / CALI).write_bytes(bytes(i * 7 & 255 for i in range(50000)))
    return home


def commands():
    home = folder("home")
    r, log = by_c(home, "enroll")
    need(r.returncode == 0 and "enrolled: 0x1234abcd" in r.stdout, "enroll\n" + r.stdout + r.stderr)
    same("enroll", log, by_python(home / "fs", enroll))
    need(log[0] == "open" and log[1] == "power 1 3" and log[-2:] == ["power 0 0", "close"], f"power {log[:2]} {log[-2:]}")
    lights = [x for x in log if x.startswith("light")]
    need(lights == ["light draw 1", "light draw 2", "light 3000", "light 0", "light draw 0"] * 5, f"lights {lights}")
    need(log.count("tick") == 4, f"{log.count('tick')} ticks for 4 good pictures")
    r, log = by_c(home, "match")
    need(r.returncode == 0 and "match: 0x1234abcd" in r.stdout and "no match" in r.stdout and "bad picture 0x3f6" in r.stdout, "match\n" + r.stdout + r.stderr)
    same("match", log, by_python(home / "fs", match))
    r, log = by_c(home, "match", more=dict(FAKE_DARK="4"))
    first = log.index("dark")
    need(r.returncode == 0 and log[first:first + 5] == ["dark"] * 4 + ["light draw 1"], f"a dark panel: {log[first:first + 6]}")
    listed = home / "fingers"
    need(listed.read_text() == "1234abcd\n" and stat.S_IMODE(listed.stat().st_mode) == 0o600, "the list")
    r, log = by_c(home, "delete", "0x1234abcd")
    need(r.returncode == 0 and listed.read_text() == "", "delete\n" + r.stderr)
    same("delete", log, by_python(home / "fs", lambda e: e.remove(0, FINGER)))
    listed.write_text("1234abcd\n")
    return home


# ---- when things go wrong ----
def trouble(home):
    for event, code in (("2:3:0:timeout", 1), ("2:3:0:term", -15), ("2:3:0:segv", -11)):
        r, log = by_c(home, "match", event=event)
        lights = [x for x in log if x.startswith("light")]
        need(r.returncode == code and "light 3000" in lights and [x for x in lights if "draw" not in x][-1] == "light 0", f"{event}: exit {r.returncode}, {lights}\n{r.stderr}")
    r, log = by_c(home, "match", event="2:3:0:0x404")
    need(r.returncode == 0 and "match: 0x1234abcd" in r.stdout and log.count("open") == 2 and log.count("close") == 2, "sensor lost\n" + r.stdout + r.stderr)
    r, _ = by_c(home, "enroll", event="2:3:1:0x404")
    need(r.returncode == 1 and (home / "fingers").read_text() == "1234abcd\n", "sensor lost while enrolling\n" + r.stdout)
    r = subprocess.run([tool, "--home", str(home), "list"], capture_output=True, text=True)
    need(r.returncode == 1 and "0700" in r.stderr, "a folder that is not root's")
    print("time-out, SIGTERM and a crash in a picture leave the light off; a lost sensor is loaded again; a foreign folder is refused")


# ---- files ----
class LinuxOs:                      # `os` as the Python client knows it: Linux's flags
    O_WRONLY, O_RDWR, O_CREAT, O_TRUNC = 1, 2, 0x40, 0x200

    def __getattr__(self, name):
        return getattr(os, name)

    def open(self, path, flags, mode=0o777):
        return os.open(path, flags & 3 | (os.O_CREAT if flags & 0x40 else 0) | (os.O_TRUNC if flags & 0x200 else 0), mode)


def gp(op, path, offset=0, length=0, data=b""):
    return 0x7000, 0, struct.pack("<I256siII", op, path, offset, length, 0) + data


def fs(op, path=None, flags=0, a=0, b=0, data=b""):
    if path is not None:
        return 10, 0, struct.pack("<I256sI", op, path, flags)
    if op == 0x208:
        return 10, 1, struct.pack("<II", op, 0) + data.ljust(20000, b"\0") + struct.pack("<I", len(data))
    return 10, 1, struct.pack("<IIiI", op, 0, a, b)


def run_c(home, requests):
    (work / "requests").write_bytes(b"".join(struct.pack("<III", l, f, len(m)) + m for l, f, m in requests))
    r, _ = by_c(home, "init", more=dict(FAKE_REQUESTS=str(work / "requests"), FAKE_ANSWERS=str(work / "answers")))
    need(r.returncode == 0, "init with files\n" + r.stderr)
    data, out = (work / "answers").read_bytes(), []
    for l, _, _ in requests:
        n = 0x10000 if l == 10 else 0x7E000
        out.append(data[:n])
        data = data[n:]
    return out


def listeners():
    cali, new = b"/" + CALI.encode(), b"/data/vendor_de/0/fpdata/finger_0_0.so"
    blob = bytes(range(256)) * 60
    requests = [
        gp(12, b""), gp(0, cali, 0, 0x7DFF4), gp(0, cali, 49000, 5000), gp(0, cali, 60000, 10), gp(0, b"/none.so", 0, 9), gp(3, cali), gp(0, b"/../x", 0, 9),
        gp(1, new, 0, 300, blob[:300]), gp(1, new, 200, len(blob), blob), gp(0, new, 100, 600), gp(1, b"/a/b/c.so", 5, 4, b"four"), gp(2, b"/a/b/c.so"), gp(2, b"/a/b/c.so"),
        fs(0x202, cali), fs(0x20A, a=0, b=2), fs(0x20A, a=-10, b=0), fs(0x20A, a=100, b=0), fs(0x207, a=20000), fs(0x207, a=70000), fs(0x208, data=b"no"), fs(0x209), fs(0x209),
        fs(0x202, new, 0x242), fs(0x208, data=blob), fs(0x208, data=blob[:77]), fs(0x20A, a=7, b=0), fs(0x207, a=90), fs(0x216), fs(0x205), fs(0x209),
        fs(0x206, b"/new/one.so", 0o600), fs(0x208, data=blob[:99]), fs(0x209), fs(0x202, b"/new/none.so"), fs(0x202, b"/../x", 0x42), fs(0x20C, b"/none"),
        fs(0x21C, b"/new"), fs(0x202, new, 0x201), fs(0x209), fs(0x20C, new)]
    one, two = folder("files-c"), folder("files-python")
    answers = run_c(one, requests)
    gf = engine(two / "fs").gf
    gf.os, gf.FS_ROOT, last = LinuxOs(), str(two / "fs"), 0
    for i, ((listener, use, request), c) in enumerate(zip(requests, answers)):
        m = bytearray(len(c))
        m[:len(request)] = request
        op = struct.unpack_from("<I", request)[0]
        if use:
            struct.pack_into("<i", m, 4, last)
        said = gf.gp_file(m, len(m)) if listener == 0x7000 else gf.fs_listener(m, len(m))
        if listener == 10 and op in (0x202, 0x206):
            last, theirs = struct.unpack_from("<i", m, 4)[0], struct.unpack_from("<i", c, 4)[0]
            need((last < 0) == (theirs < 0) and theirs != 0, f"request {i} ({said}): file {theirs}")
            c = c[:4] + m[4:8] + c[8:]          # the numbers of open files may differ
        need(bytes(m) == c, f"request {i} ({said}): answers differ, C {c[:16].hex()} Python {bytes(m[:16]).hex()}")

    def tree(home):
        return {str(p.relative_to(home)): p.read_bytes() if p.is_file() else None for p in sorted(home.rglob("*"))}
    need(tree(one / "fs") == tree(two / "fs"), "the files differ afterwards")
    modes = {stat.S_IMODE(p.stat().st_mode) for p in ((one / "fs/data"), (one / "fs/data/vendor_de/0/fpdata"), (one / "fs/new"))}
    need(modes == {0o700} and stat.S_IMODE((one / "fs/new/one.so").stat().st_mode) == 0o600, f"modes {modes}")
    print(f"files: {len(requests)} requests answered as in Python")


def escapes():
    home, outside = folder("escape"), work / "outside"
    outside.mkdir()
    (outside / "secret").write_bytes(b"PRIVATE")
    os.symlink(outside, home / "fs/way")
    os.symlink(outside / "secret", home / "fs/file")
    os.symlink("../../outside/secret", home / "fs/short")
    ways = [b"/../../outside/secret", b"mnt/../../../outside/secret", b"/way/secret", b"/file", b"/short", b"/way/new", b"/way/dir/new", b"/", b""]
    requests = [r for w in ways for r in (gp(0, w, 0, 99), gp(1, w, 0, 3, b"bad"), fs(0x202, w), fs(0x202, w, 0x242), fs(0x206, w))]
    requests += [r for w in ways if w not in (b"/file", b"/short") for r in (gp(2, w), fs(0x20C, w))]   # removing a link removes only the link
    for (listener, _, request), c in zip(requests, run_c(home, requests)):
        error = struct.unpack_from("<i", c, 4)[0]
        need(error == -1 if listener == 10 else error > 0, f"not refused: {request[:40]}")
        need(b"PRIVATE" not in c, f"it got out: {request[:40]}")
    need([p.name for p in outside.iterdir()] == ["secret"] and (outside / "secret").read_bytes() == b"PRIVATE", "something outside changed")
    print(f"files: {len(requests)} ways out refused")


trouble(commands())
listeners()
escapes()
