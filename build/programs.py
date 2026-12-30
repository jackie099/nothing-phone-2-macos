"""Part of the kit on the build host (loop/kit/programs.py), beside bundle.py: our own signed programs in the trust list, the camera extension for example.

The image gate names the CDHashes that it wants. When an edited gate names others than the list has, one for one, replace() exchanges
them there and returns what has to change in the texts: the hashes, and the digest of the list of inputs. The programs themselves are not
in the image. The hash of the Metal plug-in follows its bundle (bundle.py), after this."""
import re
import struct
import subprocess
import tempfile
from pathlib import Path

import bundle


def replace(build, say, die):
    gate = (build.board / bundle.GATE).read_text()
    runtime = build.w / f'pong-volatile-{build.t}'
    line = next((l for l in gate.splitlines() if "'trust-append-module.py', apple, expected" in l), '')
    fixed = [(runtime / f'{n}.cdhash').read_text().strip() for n in ('shim', 'absentd', 'health')]
    want = {*fixed, *re.findall(r"'([0-9a-f]{40})'", line)}
    trust = (runtime / 'owner-trust.bundle').read_bytes()
    count = struct.unpack_from('<I', trust)[0]
    starts = struct.unpack_from(f'<{count}I', trust, 4)
    have = {trust[i:i + 20].hex() for i in range(starts[-1] + 24, len(trust), 24)}
    gone, new = sorted(have - want), sorted(want - have)
    if not gone and not new:
        return []
    if len(gone) != 1 or len(new) != 1:
        die(f'the gate wants other programs than the trust list has: not {gone}, but {new}; one at a time can be exchanged')
    for live, saved in bundle.places(build):
        bundle.store(live, saved)
    manifest = (runtime / 'inputs.sha256').read_bytes()
    apple = struct.pack(f'<{count}I', count - 1, *[s - 4 for s in starts[:-1]]) + trust[starts[0]:starts[-1]]
    with tempfile.TemporaryDirectory(dir=build.run) as t:
        a, b = Path(t, 'apple'), Path(t, 'owner')
        a.write_bytes(apple)
        tool = build.w / f'UniXNU-{build.t}/scripts/trust-append-module.py'
        for names, same in ((have, True), (want, False)):  # the old list first: it must come out as it is
            subprocess.run(['python3', '-IB', str(tool), str(a), str(b), *sorted(names)], check=True, stdout=subprocess.DEVNULL)
            if (b.read_bytes() == trust) != same:
                die('the trust list was not made the way this knows')
        fresh = b.read_bytes()
    if fresh[:starts[-1]] != trust[:starts[-1]] or len(fresh) != len(trust):
        die('the trust modules moved')
    (runtime / 'owner-trust.bundle').write_bytes(fresh)
    names = [l.split()[1] for l in manifest.decode().splitlines()]
    (runtime / 'inputs.sha256').write_text(''.join(f'{bundle.sha((runtime / n).read_bytes())}  {n}\n' for n in names))
    say(f'edit trust list: {gone[0][:12]} is now {new[0][:12]}')
    return [(gone[0], new[0]), (bundle.sha(manifest), bundle.sha((runtime / 'inputs.sha256').read_bytes()))]
