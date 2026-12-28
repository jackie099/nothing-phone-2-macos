#!/usr/bin/env python3
"""Host test of the strict key store: which calls answer, which refuse, and the wrapped form (pinned: saved items depend on it).

It also runs old/ (an earlier version, whose keys are still in use on the phone) next to the present one: every answer but call 31
must be the same, and keys wrapped by one must open with the other. The identity here is a made-up one."""
import hashlib, os, re, subprocess, tempfile
from pathlib import Path
here = Path(__file__).resolve().parent
OLD = '651e1078'   # start of the sha256 of old/NativeKeyStoreEvents.cpp


def der(raw):
    """SET { SEQUENCE { UTF8String, INTEGER | OCTET STRING } ... } the way libaks reads it (all lengths here are below 256)."""
    def item(at):
        size, at2 = (raw[at + 2], at + 3) if raw[at + 1] == 0x81 else (raw[at + 1], at + 2)
        assert raw[at + 1] <= 0x81 and at2 + size <= len(raw)
        return raw[at], at2, at2 + size
    tag, at, end = item(0); assert tag == 0x31 and end == len(raw)
    found = {}
    while at < end:
        tag, a, stop = item(at); assert tag == 0x30
        k, ka, ke = item(a); v, va, ve = item(ke); assert k == 0x0c and v in (2, 4) and ve == stop
        name = raw[ka:ke].decode(); assert name not in found
        found[name] = int.from_bytes(raw[va:ve], 'big', signed=True) if v == 2 else raw[va:ve].hex()
        at = stop
    return found


with tempfile.TemporaryDirectory() as d:
    w = Path(d)
    for name, src in (('new', here.parents[2] / 'image/package/KeyStore'), ('old', here / 'old')):
        subprocess.run(['xcrun', 'clang++', '-std=c++20', '-DNATIVE_AKS_HOST_TEST', '-fsanitize=address,undefined', '-I', here, '-I', src, here / 'main.cpp', '-o', w / name], check=True)

    def run(which, *args, given=None):
        p = subprocess.run([w / which, *args], input=given, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        assert p.returncode in (0, 42), p.stderr
        return p
    out, big, oldbig = run('new').stdout, run('new', 'big'), run('old', 'big')
    calls = {k: run(k, 'shapes').stdout.splitlines() for k in ('new', 'old')}
    # Keys of every length the store takes (1 to 256), and 40 more of the usual lengths; random, made here.
    keys = [os.urandom(n).hex() for n in [*range(1, 257), *[16, 32, 40, 64] * 10]]
    lines = lambda items: ''.join(i + '\n' for i in items)
    blobs = {k: run(k, 'wrap', given=lines(keys)).stdout.split('\n')[:-1] for k in ('new', 'old')}
    good = ['0 ' + k for k in keys]
    opens = lambda reader, writer, who='1': run(reader, 'unwrap', who, given=lines(b[2:] for b in blobs[writer])).stdout.split('\n')[:-1]
    crossed = {(r, b): opens(r, b) == good for r in ('new', 'old') for b in ('new', 'old')}
    stranger = opens('new', 'old', '9')
rc = {int(a): b for a, b in re.findall(r'^sel (\d+) (\w+)$', out, re.M)}
answered = {k for k, v in rc.items() if v != 'e00002bc'}
dk = hashlib.sha256(b'UniXNU AppleKeyStore v1' + bytes(range(1, 9))).digest(); plain = bytes(range(40))
tag = hashlib.sha256(dk + b'T' + plain).digest()[:8]
ks = b''.join(hashlib.sha256(dk + b'S' + tag + i.to_bytes(4, 'little')).digest() for i in range(2))
blob = (tag + bytes(a ^ b for a, b in zip(plain, ks))).hex()
config = {int(a): (b, c) for a, b, c in re.findall(r'^config (-?\d+) (\w+) (\w*)$', out, re.M)}
same = lambda: [(a, b) for a, b in zip(calls['new'], calls['old']) if a != b]
refused = lambda sel: {l.split(': ')[1].strip() for k in calls for l in calls[k] if l.startswith(f'{sel} ')}
want = {'etp': 172800, 'epp': 604800, 'guuid': hashlib.sha256(dk + b'G').hexdigest()[:32], 'mua': 10, 'cf': 1, 'bd': 5,
        'uuuid': hashlib.sha256(dk + b'U').hexdigest()[:32], 'gp': 0, 'cpg': 0}
checks = {
    'only the listed calls answer': answered == {0, 7, 10, 11, 14, 17, 23, 26, 27, 31, 35, 40, 101, 160},
    'unlock, lock and password calls refuse': all(rc[k] == 'e00002bc' for k in (1, 2, 3, 4, 5, 6, 8, 9, 12, 13, 15, 32, 42, 43, 55, 84, 102)),
    'unlocked since boot': 'unlocked 0 4' in out, 'device state answers': 'device 0 31' in out,
    'a user bag is not found': 'user e00002f0' in out, 'the system keychain handle is a device': 'system 0' in out,
    'wrapped form is the pinned one': f'wrap 0 6 {blob}' in out, 'unwrap gives the key back': 'unwrap 0 1' in out,
    'a damaged blob is refused': 'damaged e00002bc' in out,
    'call 31: the nine settings, for the device handles and without a handle':
        all(config[k][0] == '0' and der(bytes.fromhex(config[k][1])) == want for k in (0, -1, -3, -6, 99)),
    'call 31: a user bag is not found': config[-501] == ('e00002f0', ''),
    'a 32 KB output buffer (31, 17, 35, 23, 10, 11) is wired once, filled and let go':
        big.returncode == 0 and big.stdout.split('\n')[:5] == ['big 31 1', 'big 17 1', 'big 35 1', 'big 23 1', 'big keys 1'],
    'a buffer that cannot be wired, a short write and a small buffer are errors': 'big errors 1' in big.stdout,
    'the old code is the one of the earlier images': hashlib.sha256((here / 'old/NativeKeyStoreEvents.cpp').read_bytes()).hexdigest().startswith(OLD),
    'the old code panics with the 32 KB buffer (so this test can see it)': oldbig.returncode == 42 and 'not wired' in oldbig.stderr,
    f'{len(calls["new"])} calls: only 31 differs from the old code':
        len(calls['new']) == len(calls['old']) == 256 * 5 * 3 * 13 * 2 * 3 and {a.split()[0] for a, _ in same()} == {'31'},
    '8, 9, 32 and 42 refuse in every form and write nothing': all(refused(k) <= {f'e00002bc 77 77 {n}' for n in (0, 16, 512)} and refused(k) for k in (8, 9, 32, 42)),
    f'{len(keys)} keys: old and new wrap to the same bytes': blobs['new'] == blobs['old'] and all(b.startswith('0 ') for b in blobs['new']) and len(blobs['new']) == len(keys),
    'wrapped by the old code, opened by the new': crossed['new', 'old'], 'wrapped by the new code, opened by the old': crossed['old', 'new'],
    'each opens its own': crossed['new', 'new'] and crossed['old', 'old'],
    'another identity opens none of them': len(stranger) == len(keys) and not any(a.startswith('0 ') for a in stranger)}
for k, v in checks.items(): print('ok  ' if v else 'FAIL', k)
if not all(checks.values()): print(sorted(answered)); print(out[-1500:]); print(big.stdout, big.stderr); print(same()[:5]); raise SystemExit(1)
