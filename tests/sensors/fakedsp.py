"""A stand-in for the sensor DSP, written from the Linux and hexagonrpc definitions, not from the daemon's code.
Runs the real daemon binary against it and checks both sides of every exchange."""
import os, select, shutil, signal, socket, stat, struct, subprocess, sys, tempfile, time
from pathlib import Path

HERE = Path(__file__).resolve().parent
BASE, SIZE = 0x90000000, 4 << 20
failures = []
def check(ok, what):
    if not ok:
        failures.append(what)
        print('FAIL', what)
    return ok

# protobuf
def vi(n):
    out = b''
    while n > 127: out += bytes([n & 127 | 128]); n >>= 7
    return out+bytes([n])
def pb(field, value):
    if isinstance(value, bool): return vi(field << 3)+vi(int(value))
    if isinstance(value, int): return vi(field << 3)+vi(value)
    if isinstance(value, float): return vi(field << 3 | 5)+struct.pack('<f', value)
    if isinstance(value, str): value = value.encode()
    return vi(field << 3 | 2)+vi(len(value))+value
f64 = lambda f, v: vi(f << 3 | 1)+struct.pack('<Q', v)
f32 = lambda f, v: vi(f << 3 | 5)+struct.pack('<I', v)
def parse(b):
    out, i = {}, 0
    def num():
        nonlocal i
        v = s = 0
        while True:
            c = b[i]; i += 1; v |= (c & 127) << s; s += 7
            if c < 128: return v
    while i < len(b):
        k = num(); f, w = k >> 3, k & 7
        if w == 0: v = num()
        elif w == 1: v = struct.unpack_from('<Q', b, i)[0]; i += 8
        elif w == 5: v = struct.unpack_from('<I', b, i)[0]; i += 4
        elif w == 2: n = num(); v = b[i:i+n]; i += n; assert len(v) == n
        else: raise ValueError(w)
        out.setdefault(f, []).append(v)
    return out

SUID = (0xabababababababab,)*2
SENSORS = {
    'registry': (1, 11), 'accel': (2, 22), 'ambient_light': (3, 33), 'proximity': (4, 44), 'gyro': (5, 55),
    'rgb': (6, 66)}
ATTRS = {'accel': ('lsm6dso', 'STMicro', 0), 'ambient_light': ('stk3bcx', 'SensorTek', 1), 'proximity': ('stk3bcx', 'SensorTek', 1),
         'gyro': ('lsm6dso', 'STMicro', 0), 'rgb': ('stk3bcx', 'SensorTek', 1), 'registry': ('registry', 'QTI', 1)}

class Dsp:
    def __init__(self, work, root, args=(), v2=False, attach_error=0, wire_answer=True):
        self.dir, self.v2, self.attach_error = work, v2, attach_error
        self.ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
        for s in (self.ours, theirs):
            s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 18)
            s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
        arena = work/'arena'
        if not arena.exists(): arena.write_bytes(bytes(SIZE))
        self.mem = open(arena, 'r+b', buffering=0)
        self.put('kern.pong_slpi_status', 'slpi=5 (live) ipcrtr=up fastrpc=up')
        self.put('kern.bootsessionuuid', 'TEST-BOOT')
        if not (work/'kern.pong_sensors_mode').exists(): self.put('kern.pong_sensors_mode', '0')
        self.rot = work/'rotate.log'
        self.rot.touch()
        script = work/'rotate'
        script.write_text(f'#!/bin/sh\necho "$1" >>"{self.rot}"\n'); script.chmod(0o700)
        self.log = open(work/'daemon.log', 'ab')
        self.p = subprocess.Popen([os.environ['SENSORD'], '-v', '-T', str(work), '-r', str(root), '-R', str(script), *args],
                                  pass_fds=(), stdin=subprocess.DEVNULL, stderr=self.log, preexec_fn=lambda: (os.dup2(theirs.fileno(), 3), os.set_inheritable(3, True)), close_fds=False)
        theirs.close()
        self.state, self.pending, self.client, self.requests, self.answers = 'attach', None, None, [], []
        self.hello = self.lookups = 0
        self.port = 7; self.node = 9
        self.streams, self.disabled, self.resumed, self.dropped_clients, self.released = {}, [], 0, [], []
        self.accel = (0.0, 9.8, 0.0)
        self.next_sample = 0
        self.script = iter(())
        self.registry_after = 2
        self.maps = []
    def put(self, name, text):
        t = self.dir/(name+'.tmp'); t.write_text(text); t.rename(self.dir/name)
    def get(self, name):
        try: return (self.dir/name).read_text()
        except FileNotFoundError: return ''
    def rd(self, at, n): self.mem.seek(at); return self.mem.read(n)
    def wr(self, at, b): self.mem.seek(at); self.mem.write(b)
    def frame(self, ch, data): self.ours.send(struct.pack('<HHI', ch, 0, len(data))+data)
    # --- FastRPC as the DSP sees it
    def args(self, addr, size, sc):
        n_in, n_out = sc >> 16 & 255, sc >> 8 & 255
        check(addr >> 32 == 1, 'session id in message address')
        base = (addr & 0xffffffff)-BASE
        check(0 <= base and base+size <= SIZE and not base & 4095 and not size & 4095, 'message address and size')
        n, out = n_in+n_out, []
        check(40*n+388 <= size, 'metadata fits')
        for i in range(n):
            pv, ln = struct.unpack('<QQ', self.rd(base+16*i, 16))
            num, idx = struct.unpack('<II', self.rd(base+16*n+8*i, 8))
            pa, psz = struct.unpack('<QQ', self.rd(base+24*n+16*i, 16))
            if not ln:
                check(num == 0, 'empty argument has no page'); out.append((0, 0)); continue
            check(num == 1 and idx == i, 'page index')
            check(pa >> 32 == 1 and not pa & 4095 and not psz & 4095, 'page entry')
            at = (pa & 0xffffffff)-BASE+(pv & 4095)
            check((pv & 4095)+ln <= psz, 'pages cover the argument')
            check(at >= base+((40*n+388+127) & ~127) and at+ln <= base+size and not at & 127, 'argument placement')
            out.append((at, ln))
        for i, (a, l) in enumerate(out):
            for b, m in out[i+1:]: check(not l or not m or a+l <= b or b+m <= a, 'arguments do not overlap')
        return out[:n_in], out[n_in:]
    def done(self, ctx, code=0): self.frame(1, struct.pack('<QiI', ctx, code, 0))
    def rpc(self, m):
        if not check(len(m) == 40, 'message is 40 bytes'): return
        client, tid, ctx, handle, sc, addr, size = struct.unpack('<iiQIIQQ', m)
        ins, outs = self.args(addr, size, sc)
        method = sc >> 24
        check(ctx & 15 == 2 and ctx >> 4 < 256, 'context names the sensors domain')
        data = [self.rd(a, l) for a, l in ins]
        if handle == 1:
            check(client == 0, 'kernel calls carry client 0')
            if method == 0:
                self.client = struct.unpack('<i', data[0])[0]
                check(self.client > 0, 'client id')
                self.frame(1, struct.pack('<QiI', 0xABCDABCD, 1, 0))          # a notice to ignore
                self.done(ctx, self.attach_error)
                self.state = 'open'
            elif method == 1:
                self.released.append(struct.unpack('<i', data[0])[0]); self.done(ctx)
            elif method == 4:
                who, flags, vaddr, num = struct.unpack('<iIQi', data[0][:20])
                pa, psz = struct.unpack('<QQ', data[1])
                check(who == self.client and flags == 0x1000 and vaddr == 0 and num == 16, 'mmap request')
                check(pa >> 32 == 1 and (pa & 0xffffffff) >= BASE+(1 << 20) and (pa & 0xffffffff)+psz <= BASE+SIZE, 'lent pages')
                self.maps.append((pa, psz))
                self.wr(outs[0][0], struct.pack('<Q', 0xb4000000+len(self.maps)*0x100000)); self.done(ctx)
            else: check(False, f'init method {method}')
            return
        check(client == self.client, 'client id on calls')
        if handle == 0 and method == 0:
            check(self.state == 'open' and data[1] == b'adsp_default_listener\0', 'opens the default listener')
            check(struct.unpack('<II', data[0]) == (len(data[1]), outs[1][1]), 'open lengths')
            self.wr(outs[0][0], struct.pack('<II', 0x5a5a, 0)); self.done(ctx); self.state = 'register'
        elif handle == 0x5a5a and method == 0:
            check(self.state == 'register' and sc & 0xffffff == 0, 'register'); self.done(ctx); self.state = 'close'
        elif handle == 0 and method == 1:
            check(self.state == 'close' and struct.unpack('<II', data[0])[0] == 0x5a5a, 'close')
            self.wr(outs[0][0], struct.pack('<I', 0)); self.done(ctx); self.state = 'init'
        elif handle == 3 and method == 3:
            check(self.state == 'init', 'init2 order'); self.done(ctx); self.state = 'next'
        elif handle == 3 and method == 4:
            rctx, result, n, room = struct.unpack('<IIII', data[0])
            check(n == len(data[1]) and room == outs[1][1] == 256, 'next2 lengths')
            if self.state == 'next': check((rctx, result, n) == (0, 0xffffffff, 0), 'first next2'); self.state = 'serving'
            else: check(rctx == self.rctx, 'reply context'); self.answers.append((result, data[1]))
            self.pending = (ctx, outs)
        else: check(False, f'handle {handle} method {method}')
    def ask(self, interface, method, bufs, n_out, timeout=5):
        """One reverse call. Returns (result, [buffers])."""
        assert self.until(lambda: self.pending, timeout), 'no pending next2'
        blob = b''
        for b in bufs:
            blob += struct.pack('<I', len(b))
            if b: blob += bytes(-len(blob) % 8)+b
        self.rctx = getattr(self, 'rctx', 100)+1
        m = min(method, 31)
        sc = m << 24 | len(bufs) << 16 | n_out << 8
        ctx, outs = self.pending; self.pending = None
        self.wr(outs[0][0], struct.pack('<IIII', self.rctx, interface, sc, len(blob)))
        self.wr(outs[1][0], blob[:256])
        before = len(self.answers)
        self.done(ctx)
        assert self.until(lambda: len(self.answers) > before, timeout), f'no answer to {interface}.{method}'
        result, raw = self.answers[-1]
        out, at = [], 0
        while len(out) < n_out and at < len(raw):
            n, = struct.unpack_from('<I', raw, at); at += 4
            if n: at = (at+7) & ~7
            out.append(raw[at:at+n]); at += n
        return result, out
    # --- QRTR
    def route(self, kind, data, port=0xfffffffe, to=0xfffffffe, confirm=0):
        pad = data+bytes(-len(data) % 4)
        if self.v2: h = struct.pack('<BBBBIHHHH', 3, kind, confirm, 0, len(data), self.node, port & 0xffff, 1, to & 0xffff)
        else: h = struct.pack('<8I', 1, kind, self.node, port, confirm, len(data), 1, to)
        self.frame(0, h+pad)
    def router(self, m):
        v, kind, node, port, confirm, size, dn, dp = struct.unpack('<8I', m[:32])
        body = m[32:32+size]
        check(v == 1 and node == 1 and len(m) == 32+(size+3 & ~3) and len(body) == size, 'QRTR header')
        if kind == 2:
            check(port == dp == 0xfffffffe and size == 20 and struct.unpack('<I', body[:4])[0] == 2, 'HELLO')
            self.hello += 1
            if self.hello == 1 and getattr(self, 'announce', True):
                self.route(2, struct.pack('<5I', 2, 0, 0, 0, 0))
                self.route(4, struct.pack('<5I', 4, 66, 0x5a01, self.node, 3))
                self.route(4, struct.pack('<5I', 4, 400, 1, self.node, self.port))
        elif kind == 6: self.dropped_clients.append(struct.unpack('<5I', body)[2])
        elif kind == 7:
            cmd, n, p, _, _ = struct.unpack('<5I', body)
            check(cmd == 7 and n == 1 and p == port == self.user and dp == self.port, 'RESUME_TX'); self.resumed += 1
        elif kind == 1:
            check(dn == self.node and dp == self.port, 'request address'); self.user = port; self.qmi(body)
        else: check(False, f'QRTR type {kind}')
    def report(self, uid, events, large=True, confirm=0):
        p = pb(1, f64(1, uid[0])+f64(2, uid[1]))+b''.join(pb(2, f32(1, i)+f64(2, 1234567)+pb(3, b)) for i, b in events)
        tlv = b'\x01'+struct.pack('<HQ', 8, 77)+b'\x02'+struct.pack('<HH', len(p)+2, len(p))+p
        self.route(1, struct.pack('<BHHH', 4, 1, 0x22 if large else 0x21, len(tlv))+tlv, self.port, self.user, confirm)
    def light(self, lux): self.report(SENSORS['ambient_light'], [(1025, pb(1, struct.pack('<ff', lux, 900.0))+pb(2, 3))])
    def colour(self, kelvin, clear=535.0): self.report(SENSORS['rgb'], [(1025, pb(1, struct.pack('<6f', 115, 197, 235, clear, kelvin, clear))+pb(2, 3))])
    def qmi(self, q):
        kind, txn, msg, ln = struct.unpack('<BHHH', q[:7])
        check(kind == 0 and msg == 0x20 and ln == len(q)-7, 'QMI header')
        tlvs, at = {}, 7
        while at < len(q):
            t, n = struct.unpack_from('<BH', q, at); tlvs[t] = q[at+3:at+3+n]; at += 3+n
        check(at == len(q) and set(tlvs) == {1, 0x10} and tlvs[0x10] == b'\x01', 'QMI fields')
        n, = struct.unpack('<H', tlvs[1][:2]); p = tlvs[1][2:]
        check(n == len(p), 'QMI array length')
        ok = b'\x02'+struct.pack('<HHH', 4, 0, 0)+b'\x10'+struct.pack('<HQ', 8, 77)+b'\x11'+struct.pack('<HI', 4, 0)
        self.route(1, struct.pack('<BHHH', 2, txn, 0x20, len(ok))+ok, self.port, self.user)
        r = parse(p)
        u = parse(r[1][0]); uid = (u[1][0], u[2][0]); mid = r[2][0]
        cfg = parse(r[3][0]); check(cfg == {1: [1], 2: [0]}, 'client configuration')
        body = parse(r[4][0]).get(2, [None])[0]
        if uid == SUID:
            check(mid == 512, 'lookup message')
            a = parse(body); kind = a[1][0].decode()
            check(a[2] == [0] and a[3] == [int(kind != '')], 'lookup flags')
            self.lookups += 1
            if self.lookups <= self.registry_after: found = []
            elif not kind: found = list(SENSORS.values())
            else: found = [SENSORS[kind]] if kind in SENSORS else []
            self.report(SUID, [(768, pb(1, kind)+b''.join(pb(2, f64(1, l)+f64(2, h)) for l, h in found))], confirm=int(kind == 'accel'))
            return
        name = {v: k for k, v in SENSORS.items()}[uid]
        if mid == 1:
            chip, vendor, change = ATTRS[name]
            s = lambda i, t: pb(1, pb(1, i)+pb(2, pb(1, pb(2, t+'\0'))))
            a = s(0, chip)+s(1, vendor)+s(2, name)+pb(1, pb(1, 3)+pb(2, pb(1, pb(5, True))))
            a += pb(1, pb(1, 6)+pb(2, b''.join(pb(1, pb(3, x)) for x in (13.0, 26.0))))+pb(1, pb(1, 16)+pb(2, pb(1, f64(4, change))))
            self.report(uid, [(128, a)], large=name != 'gyro')
        elif mid == 513:
            check(name == 'accel', 'only the accelerometer streams')
            rate, = struct.unpack('<f', struct.pack('<I', parse(body)[1][0])); check(rate == 10, 'rate')
            self.streams[name] = True; self.report(uid, [(768, pb(1, 13.0)+pb(5, 'LPM'))])
        elif mid == 514:
            check(ATTRS[name][2] == 1 and body is None, 'on-change request has no payload')
            self.streams[name] = True
            if name == 'ambient_light': self.light(123.5)                      # packed
            elif name == 'rgb': self.colour(4971.3)
            else: self.report(uid, [(769, pb(1, 1)+pb(2, 40)+pb(3, 3))])
        elif mid == 10: self.disabled.append(name); self.streams.pop(name, None)
        else: check(False, f'message {mid}')
    # --- the loop
    def pump(self, wait=0.02):
        if self.streams.get('accel') and time.time() >= self.next_sample:
            self.next_sample = time.time()+0.05
            self.report(SENSORS['accel'], [(1025, b''.join(pb(1, float(x)) for x in self.accel)+pb(2, 3))])
        if select.select([self.ours], [], [], wait)[0]:
            try: m = self.ours.recv(1 << 16)
            except ConnectionResetError: return
            if not m: return
            ch, zero, n = struct.unpack('<HHI', m[:8])
            check(zero == 0 and n == len(m)-8 and ch < 2, 'frame')
            (self.router if ch == 0 else self.rpc)(m[8:])
    def until(self, condition, timeout=5):
        end = time.time()+timeout
        while time.time() < end:
            if condition(): return True
            if self.p.poll() is not None: return bool(condition())
            self.pump()
        return False
    def run(self, seconds):
        end = time.time()+seconds
        while time.time() < end: self.pump()
    def stop(self):
        self.p.send_signal(signal.SIGTERM)
        end = time.time()+5
        while self.p.poll() is None and time.time() < end: self.pump()
        for _ in range(10): self.pump(0.01)
        self.log.close()
        return self.p.wait(1)
    def rotations(self): return self.rot.read_text().split()

def tree(at, version=b'version=1\0'):
    (at/'registry/registry').mkdir(parents=True); (at/'config').mkdir(); (at/'soc0').mkdir(); (at/'sdsp').mkdir(); (at/'acdb').mkdir()
    (at/'registry/sns_reg_version').write_bytes(version)
    for i in range(310): (at/f'registry/registry/item_{i:03}').write_bytes(b'{"n":%d}' % i)
    for i in range(110): (at/f'config/part_{i:03}.json').write_bytes(b'x'*i)
    (at/'config/big.json').write_bytes(os.urandom(70001))
    (at/'sns_reg.conf').write_bytes(b'version=1\nfile=output=/mnt/vendor/persist/sensors/registry/registry\n')
    (at/'soc0/soc_id').write_bytes(b'530\n')
    return at
z = lambda s: s.encode()+b'\0'

def test_files(d, root):
    name = lambda env, path, mode='r': [struct.pack('<IIII', len(env)+1, 2, len(path)+1, len(mode)+1), z(env), z(';'), z(path), z(mode)]
    r, o = d.ask(0, 0, [struct.pack('<II', 9, 255), z('apps_std')], 2)
    check(r == 0 and struct.unpack('<II', o[0]) == (1, 0) and o[1] == bytes(255), 'apps_std has handle 1')
    r, o = d.ask(0, 0, [struct.pack('<II', 5, 255), z('nope')], 2)
    check(r == 0xfffffffb and struct.unpack('<Ii', o[0]) == (0, -5), 'unknown interface refused')
    def slurp(path, chunk=4096, env='ADSP_LIBRARY_PATH'):
        r, o = d.ask(1, 19, name(env, path), 1)
        if r: return r
        fd = o[0]; out = b''
        while True:
            r, o = d.ask(1, 4, [fd+struct.pack('<I', chunk)], 2)
            check(r == 0 and len(o) == 2 and len(o[1]) == chunk, 'fread shape')
            n, eof = struct.unpack('<II', o[0]); out += o[1][:n]
            check(o[1][n:] == bytes(chunk-n) and eof == (n < chunk), 'fread end')
            if eof: break
        check(d.ask(1, 3, [fd], 0)[0] == 0, 'fclose')
        check(d.ask(1, 3, [fd], 0)[0] == 1, 'second fclose fails')
        return out
    check(slurp('/vendor/etc/sensors/sns_reg_config') == (root/'sns_reg.conf').read_bytes(), 'configuration')
    check(slurp('/mnt/vendor/persist/sensors/registry/registry/../sns_reg_version') == b'version=1\0', 'registry version one level up')
    check(slurp('/vendor/etc/sensors/config/big.json') == (root/'config/big.json').read_bytes(), 'large file')
    check(slurp('/vendor/etc/sensors/config/big.json', 300000) == (root/'config/big.json').read_bytes(), 'large read')
    check(slurp('/sys/devices/soc0/soc_id') == b'530\n', 'soc id')
    for bad in ('/vendor/etc/sensors/config/../../../../etc/passwd', '/etc/passwd', '../../../../../etc/passwd', '/vendor/etc/sensors/configx',
                'missing.so', '/vendor/etc/sensors/config'):
        check(slurp(bad) == 1, f'refuses {bad}')
    os.symlink('/etc/passwd', root/'config/link.json')
    check(slurp('/vendor/etc/sensors/config/link.json') == 1, 'does not follow links')
    (root/'config/link.json').unlink()
    r, o = d.ask(1, 19, name('ADSP_LIBRARY_PATH', '/mnt/vendor/persist/sensors/registry/registry/temp.json', 'w'), 1)
    check(r == 20 and len(o) == 1, 'writing is unsupported')
    check(d.ask(1, 19, name('ADSP_LIBRARY_PATH', '/vendor/etc/sensors/config/part_001.json', 'r+'), 1)[0] == 20, 'updating is unsupported')
    r, o = d.ask(1, 26, [struct.pack('<I', 28), z('/vendor/etc/sensors/config/')], 1)
    check(r == 0 and len(o[0]) == 8, 'opendir'); seen = []
    while True:
        r, e = d.ask(1, 28, [o[0]], 1)
        check(r == 0 and len(e[0]) == 264, 'readdir shape')
        if struct.unpack('<I', e[0][260:])[0]: break
        seen.append(e[0][4:].split(b'\0')[0].decode())
    check(sorted(seen) == sorted(p.name for p in (root/'config').iterdir()), 'readdir lists the directory')
    check(d.ask(1, 27, [o[0]], 0)[0] == 0, 'closedir')
    r, o = d.ask(1, 31, [struct.pack('<II', 31, 36), z('/vendor/etc/sensors/config/big.json')], 1)
    v = struct.unpack('<QQQIIQQ', o[0][:48]); check(r == 0 and len(o[0]) == 96 and v[6] == 70001 and stat.S_ISREG(v[3]), 'stat')
    r, o = d.ask(1, 31, [struct.pack('<II', 31, 7), z('/nope/')], 1)
    check(r == 1 and len(o[0]) == 96, 'stat of nothing')
    r, o = d.ask(1, 19, name('ADSP_LIBRARY_PATH', '/sys/devices/soc0/soc_id'), 1); fd = o[0]
    check(d.ask(1, 9, [fd+struct.pack('<II', 1, 0)], 0)[0] == 0 and d.ask(1, 4, [fd+struct.pack('<I', 2)], 2)[1][1] == b'30', 'fseek')
    check(d.ask(1, 2, [fd], 0)[0] == 0, 'fflush'); d.ask(1, 3, [fd], 0)
    check(d.ask(1, 4, [struct.pack('<II', 50, 16)], 2)[0] == 1, 'read of a closed file')
    check(d.ask(1, 4, [struct.pack('<II', 1 << 31, 16)], 2)[0] == 1, 'read of a wild descriptor')
    check(d.ask(1, 4, [struct.pack('<II', 1, 0xfffffff0)], 2)[0] == 2, 'huge read refused')
    check(d.ask(1, 17, [b'1234'], 0)[0] == 20 and d.ask(9, 1, [b'1234'], 0)[0] == 20, 'unknown method and interface')
    check(d.ask(1, 19, [b'12'], 1)[0] == 14, 'short request')
    r, o = d.ask(2, 2, [struct.pack('<IIIIQQ', 0, 0, 0x1000, 0, 0, 0x10001)], 1)
    check(r == 0 and struct.unpack('<QQ', o[0]) == (0, 0xb4100000) and d.maps == [(1 << 32 | BASE+(1 << 20), 0x11000)], 'lends memory')
    check(d.ask(2, 2, [struct.pack('<IIIIQQ', 0, 0, 0x1000, 0, 0, 4 << 20)], 1)[0] == 20, 'refuses too much memory')

def test_light():
    with tempfile.TemporaryDirectory() as t:
        work = Path(t); root = tree(work/'root')
        d = Dsp(work, root); d.registry_after = 0
        given, status = lambda: d.get('kern.pong_lux'), lambda: d.get('kern.pong_sensors')
        d.put('kern.pong_brightness', '957'); d.put('kern.pong_panel_state', '2'); d.put('kern.pong_panel_dark', '0')
        d.put('kern.pong_sensors_mode', '8')
        check(d.until(lambda: 'lux=123.5' in d.get('kern.pong_light')), 'light reading'); d.run(1.2)
        check(not given() and 'bright=off' in status(), 'macOS gets nothing without bit 32')
        d.put('kern.pong_sensors_mode', '0'); d.run(0.5); d.put('kern.pong_sensors_mode', '32')
        check(d.until(lambda: d.streams.get('ambient_light')), 'bit 32 alone starts the light sensor')
        check(d.until(lambda: given() == '123500'), 'macOS gets the reading'); d.run(1.2)
        check('bright=macos' in status(), 'says so')
        colour = lambda: d.get('kern.pong_kelvin')
        check(d.until(lambda: colour() == '4971') and 'kelvin=4971' in d.get('kern.pong_light'), 'and its colour')
        for kelvin, clear in ((2700.0, 5.0), (float('nan'), 535.0), (0.0, 535.0), (40000.0, 535.0)): d.colour(kelvin, clear); d.run(0.3); check(colour() == '4971', f'no colour out of {kelvin} at {clear}')
        d.colour(2856.0); check(d.until(lambda: colour() == '2856'), 'a lamp')
        d.light(0.0); check(d.until(lambda: given() == '0'), 'darkness is a reading'); d.light(1e30); check(d.until(lambda: given() == '100000000'), 'not more than 100000 lux')
        d.light(float('nan')); d.run(0.6); d.light(-1.0); d.run(0.6); check(given() == '100000000', 'no reading that is not a number')
        d.put('kern.pong_panel_state', '4'); d.run(0.3); d.light(5.0); d.run(1.3)
        check(given() == '100000000' and 'bright=screen-off' in status() and d.streams.get('ambient_light'), 'nothing while the screen wakes')
        d.put('kern.pong_panel_state', '2'); check(d.until(lambda: given() == '5000'), 'the latest one when it is lit')
        d.put('kern.pong_sensors_mode', '36'); check(d.until(lambda: d.streams.get('accel')), 'rotation too')
        d.put('kern.pong_rotation_lock', '1'); check(d.until(lambda: not d.streams.get('accel')), 'the rotation lock')
        d.put('kern.pong_rotation_lock', '0'); check(d.until(lambda: d.streams.get('accel')), 'rotation again')
        for name, off, on in (('kern.pong_panel_state', '3', '2'), ('kern.pong_panel_dark', '1', '0')):
            d.put(name, off); check(d.until(lambda: not d.streams, 1), 'all sensors rest with a dark screen: '+name); d.run(1.2)
            check(not d.streams and given() != '123500' and 'mode=36' in status(), 'and stay so')
            d.put(name, on); check(d.until(lambda: len(d.streams) == 3 and given() == '123500', 1), 'all at once when it is lit'); d.light(5.0)
            check(d.until(lambda: given() == '5000'), 'and go on')
        d.put('kern.pong_sensors_mode', '10'); d.put('kern.pong_panel_state', '3'); d.run(1); check(len(d.streams) == 3, 'who asks for the raw readings gets them in the dark')
        check(d.get('kern.pong_brightness') == '957', 'never sets the brightness itself')
        check(d.stop() == 0, 'clean exit')
        if failures: print((work/'daemon.log').read_text()[-3000:])

def main():
    test_light()
    for v2 in (False, True):
        with tempfile.TemporaryDirectory() as t:
            work = Path(t); root = tree(work/'root')
            d = Dsp(work, root, v2=v2)
            check(d.until(lambda: d.state == 'serving'), 'listener starts')
            test_files(d, root)
            d.run(1.5)
            check(d.lookups == 0 and not d.streams, 'mode 0 asks for nothing')
            check('mode=0' in d.get('kern.pong_sensors') and 'rpc=serving' in d.get('kern.pong_sensors'), 'status line')
            d.put('kern.pong_sensors_mode', '1')
            check(d.until(lambda: 'sensors=6/6' in d.get('kern.pong_sensors'), 15), 'lists the sensors')
            check('types=registry,accel,ambient_light,proximity,gyro,rgb' in d.get('kern.pong_sensors'), 'types in the status')
            d.put('kern.pong_sensors_mode', '2')
            check(d.until(lambda: 'x=0.00 y=9.80 z=0.00' in d.get('kern.pong_accel')), 'accelerometer sample')
            check(d.resumed > 0, 'confirms receipt when asked')
            check(not d.rotations(), 'no rotation in mode 2')
            d.put('kern.pong_sensors_mode', '6')
            check(d.until(lambda: d.rotations() == ['0']), 'first steady reading')
            d.accel = (-9.8, 0.3, 0.2); check(d.until(lambda: d.rotations() == ['0', '90']), 'top edge right is 90')
            d.accel = (0.0, 0.2, 9.8); d.run(1.2); check(d.rotations() == ['0', '90'], 'flat keeps the angle')
            d.accel = (0.0, -9.8, 0.0); d.run(1.2); check(d.rotations() == ['0', '90'], 'upside down is off')
            d.accel = (9.8, 0.0, 0.0); check(d.until(lambda: d.rotations() == ['0', '90', '270']), 'top edge left is 270')
            d.put('kern.pong_sensors_mode', '2'); d.run(0.4); d.accel = (0.0, 9.8, 0.0); d.run(1.2)
            check(len(d.rotations()) == 3, 'the off switch stops rotation')
            d.put('kern.pong_sensors_mode', '24')
            check(d.until(lambda: 'lux=123.5 raw=900.0' in d.get('kern.pong_light') and 'near=1 distance=40' in d.get('kern.pong_light')), 'light and proximity')
            check(d.until(lambda: d.disabled == ['accel']), 'accelerometer switched off')
            check(d.stop() == 0, 'clean exit')
            check(d.released == [d.client] and sorted(d.disabled) == ['accel', 'ambient_light', 'proximity', 'rgb'], 'lets go of the DSP')
            check(d.get('kern.pong_sensors') == 'daemon stopped', 'says so')
            check(len((root/'sensors.txt').read_text().splitlines()) == 6, 'sensor list file')
            # A second daemon in the same boot hears no announcement and must use the saved service.
            e = Dsp(work, root, v2=v2); e.announce = False; e.registry_after = 0
            e.put('kern.pong_sensors_mode', '2')
            check(e.until(lambda: e.streams.get('accel'), 10), 'restart finds the service again')
            check(e.user == d.user+1 and d.user not in e.dropped_clients, 'new port, nothing left to drop')
            e.p.kill(); e.p.wait(); e.log.close()
            f = Dsp(work, root, v2=v2)
            check(f.until(lambda: f.state == 'serving' and f.dropped_clients), 'starts after a crash')
            check(f.released == [e.client] and f.dropped_clients == [e.user], 'releases the crashed client first')
            f.stop()
            if failures: print((work/'daemon.log').read_text()[-6000:])
    with tempfile.TemporaryDirectory() as t:
        work = Path(t); root = tree(work/'root')
        d = Dsp(work, root, attach_error=-5); d.put('kern.pong_sensors_mode', '2')
        check(d.until(lambda: 'rpc=failed(0xfffffffb)' in d.get('kern.pong_sensors')), 'a refused attach is shown')
        check(d.until(lambda: d.streams.get('accel'), 10), 'and the sensor client still runs'); d.stop()
    for how in ('version', 'files'):
        with tempfile.TemporaryDirectory() as t:
            work = Path(t); root = tree(work/'root', b'' if how == 'version' else b'version=1\0')
            if how == 'files':
                for p in list((root/'registry/registry').iterdir())[:20]: p.unlink()
            d = Dsp(work, root); check(d.p.wait(5) == 4 and not d.hello, f'refuses to start with a bad registry ({how})')
    print('FAIL' if failures else 'PASS', 'daemon against the stand-in DSP')
    sys.exit(bool(failures))
main()
