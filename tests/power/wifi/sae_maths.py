# SPDX-License-Identifier: BSD-2-Clause-Patent
"""sae_maths.py PROGRAM [ROUNDS]: an access point for the sums of WPA3 that shares no line with them. Written from IEEE 802.11-2020, 12.4 and 12.7.1.6.2, and RFC 9380,
with Python's integers and hashes. PROGRAM is sae_maths.cpp, the station."""
import hashlib, hmac, random, struct, subprocess, sys

P = 2**256 - 2**224 + 2**192 + 2**96 - 1; A = P - 3; Q = 0xffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551
B = 0x5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b
def on_curve(p): return (p[1]**2 - p[0]**3 - A * p[0] - B) % P == 0
def add(p, q):
    if p is None or q is None: return p or q
    if p[0] == q[0]:
        if (p[1] + q[1]) % P == 0: return None
        m = (3 * p[0]**2 + A) * pow(2 * p[1], -1, P)
    else: m = (q[1] - p[1]) * pow(q[0] - p[0], -1, P)
    x = (m * m - p[0] - q[0]) % P
    return x, (m * (p[0] - x) - p[1]) % P
def times(k, p):
    r = None
    while k:
        if k & 1: r = add(r, p)
        p = add(p, p); k >>= 1
    return r
def root(v):
    r = pow(v, (P + 1) // 4, P)
    return r if r * r % P == v % P else None
def b32(n): return n.to_bytes(32, 'big')
def mac(key, data): return hmac.new(key, data, hashlib.sha256).digest()
def kdf(key, label, context, bits):
    n = (bits + 255) // 256
    return b''.join(mac(key, struct.pack('<H', i) + label + context + struct.pack('<H', bits)) for i in range(1, n + 1))[:bits // 8]

def searched(password, one, two):
    found = None; seed0 = max(one, two) + min(one, two)
    for n in range(1, 256):
        seed = mac(seed0, password + bytes([n])); x = int.from_bytes(kdf(seed, b'SAE Hunting and Pecking', b32(P), 256), 'big')
        if x >= P: continue
        y = root(x**3 + A * x + B)
        if y is not None: return (x, y if y & 1 == seed[31] & 1 else P - y), n
def swu(u):
    z = P - 10; m = (z * z * pow(u, 4, P) + z * u * u) % P
    x = -B * pow(A, -1, P) * (1 + pow(m, -1, P)) % P if m else B * pow(z * A, -1, P) % P
    y = root(x**3 + A * x + B)
    if y is None: x = z * u * u * x % P; y = root(x**3 + A * x + B)
    return x, y if y & 1 == u & 1 else P - y
def hashed(password, ssid, one, two):
    seed = mac(ssid, password); points = []
    for label in (b'SAE Hash to Element u1 P1', b'SAE Hash to Element u2 P2'):
        a = mac(seed, label + b'\1'); points.append(swu(int.from_bytes((a + mac(seed, a + label + b'\2'))[:48], 'big') % P))
    return times(int.from_bytes(mac(bytes(32), max(one, two) + min(one, two)), 'big') % (Q - 1) + 1, add(*points))
assert hashed(b'mekmitasdigoatpsk4internet', b'byteme', bytes.fromhex('00095b66ec1e'), bytes.fromhex('000b6bd90246'))[0] == 0xc93049b9e64000f848201649e999f2b5c22dea69b5632c9df4d633b8aa1f6c1e

class Side:
    """One side of the exchange. pwe: the password's point."""
    def __init__(self, pwe):
        self.rand, mask = random.randrange(2, Q), random.randrange(2, Q); self.pwe = pwe; self.scalar = (self.rand + mask) % Q
        x, y = times(mask, pwe); self.element = x, P - y; self.sums = b32(self.scalar) + b32(x) + b32(P - y)
    def heard(self, sums):
        s, x, y = (int.from_bytes(sums[i:i + 32], 'big') for i in (0, 32, 64)); assert 1 < s < Q and on_curve((x, y)), 'its commit'
        k = times(self.rand, add(times(s, self.pwe), (x, y)))[0]; both = b32((self.scalar + s) % Q); keys = kdf(mac(bytes(32), b32(k)), b'SAE KCK and PMK', both, 512)
        self.kck, self.pmk, self.peer = keys[:32], keys[32:], sums
    def confirm(self, n): return struct.pack('<H', n) + mac(self.kck, struct.pack('<H', n) + self.sums + self.peer)
    def right(self, body): return body[2:34] == mac(self.kck, body[:2] + self.peer + self.sums)

random.seed(19); most = 0
with subprocess.Popen([sys.argv[1]], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as station:
    print(station.stdout.readline().strip())
    def ask(*words): station.stdin.write(' '.join(w.hex() or '-' if isinstance(w, bytes) else str(w) for w in words) + '\n'); station.stdin.flush(); return station.stdout.readline().split()
    def data(n): return random.randbytes(n)
    rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    for i in range(rounds):
        h2e = i & 1; own, peer = data(6), data(6); ssid = data(random.randint(1, 32)); password = bytes(random.choices(range(32, 127), k=random.choice([8, 63, random.randint(8, 63)])))
        if h2e: pwe = hashed(password, ssid, own, peer)
        else: pwe, n = searched(password, own, peer); most = max(most, n)
        ok, commit = ask('begin', h2e, own, peer, ssid, password, data(64)); commit = bytes.fromhex(commit); head = struct.pack('<HHHH', 3, 1, 126 if h2e else 0, 19)
        assert ok == '1' and commit[4:10] == peer and commit[10:16] == own and commit[16:22] == peer and commit[24:32] == head and len(commit) == 128, 'our commit'
        if i % 5 == 2:
            token = data(random.randint(1, 64)); r, again = ask('commit', struct.pack('<HHHH', 3, 1, 76, 19) + (bytes([255, len(token) + 1, 93]) if h2e else b'') + token); again = bytes.fromhex(again)
            assert r == '1' and again[24:] == (head + commit[32:] + bytes([255, len(token) + 1, 93]) + token if h2e else head + token + commit[32:]), 'with the token'
        ap = Side(pwe if i % 7 else times(2, pwe)); ap.heard(commit[32:]); wrong = [head + ap.sums[:32] + b32(5) + b32(5), head + bytes(32) + ap.sums[32:], head + b32(Q) + ap.sums[32:], head + commit[32:], (head + ap.sums)[:-1], head[:6] + b'\x14\0' + ap.sums, head + ap.sums[:64] + b32(int.from_bytes(ap.sums[64:], 'big') + P if int.from_bytes(ap.sums[64:], 'big') + P < 2**256 else P)]
        if i % 3 == 0: assert ask('commit', random.choice(wrong))[0] in ('0', '4'), 'a commit that makes no sense'
        r, confirm = ask('commit', head + ap.sums); confirm = bytes.fromhex(confirm); assert r == '2' and confirm[24:30] == struct.pack('<HHH', 3, 2, 0) and len(confirm) == 64, 'our confirm'
        assert confirm[30:32] == b'\1\0' and ap.right(confirm[30:]) == bool(i % 7), 'its check'
        again = bytes.fromhex(ask('again')[0]); assert again[30:32] == b'\2\0' and ap.right(again[30:]) == bool(i % 7), 'the second one'
        theirs = struct.pack('<HHH', 3, 2, 0) + ap.confirm(random.choice([1, 7, 65535])); spoiled = bytearray(theirs); spoiled[random.randrange(6, 40)] ^= 1 << random.randrange(8)
        if i % 7: assert ask('confirm', bytes(spoiled))[0] == '4', 'a wrong confirm'
        got = ask('confirm', theirs); assert got == (['3', ap.pmk.hex()] if i % 7 else ['4']), 'the key'
        an, sn = data(32), data(32); assert ask('ptk', ap.pmk, peer, own, an, sn) == [kdf(ap.pmk, b'Pairwise key expansion', min(own, peer) + max(own, peer) + min(an, sn) + max(an, sn), 384).hex()], 'the keys of the link'
    station.stdin.close(); assert station.wait() == 0
print(f'{rounds} exchanges with an access point of its own, the point found after up to {most} rounds')
