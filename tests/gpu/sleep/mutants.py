#!/usr/bin/env python3
"""Does ifpc.cpp notice when a rule is missing? Each entry breaks PongGpuIfpc.h in one place. Every broken one must fail, and the unbroken one pass.
Usage: mutants.py PongGpuIfpc.h FOLDER-TO-BUILD-IN"""
import subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path as P
here = P(__file__).resolve().parent
src = P(sys.argv[1]).read_text()
CUTS = {
    'the handler without its keepalive': ('if(write(IfpcKeepalive,1)) {', 'if(true) {'),
    'the handler does not look at the fence': ('*up=!fence && !(gx&3);', '*up=true;'),
    'sleep() waits for nobody': ('ms=0;get(users);++ms', 'ms=0;false;++ms'),
    'an access counts itself after the look at the mode': ('''        __atomic_fetch_add(&users,1u,__ATOMIC_SEQ_CST);
        if(!free())return true;
        __atomic_fetch_sub(&users,1u,__ATOMIC_SEQ_CST);
        return false;''', '''        if(free())return false;
        io.delay_us(io.cookie,50);
        __atomic_fetch_add(&users,1u,__ATOMIC_SEQ_CST);
        return true;'''),
    'the doorbell is given once': ('if(!(status&1)) {', 'if(true) {'),
    'the doorbell does not clear the flag': ('if(!write(IfpcFenceClear,7))return false;', ''),
    'the first owner gives the OOB back': ('if(refs && !--refs && free()) {', 'if(refs && (--refs || true) && free()) {'),
    'an old answer counts': ('if(v>>31)return lost("an old answer to OOB_GPU stays");', ''),
    'no answer is waited for': ('for(uint64_t us=0;;us=io.now_us(io.cookie)-began) {', 'for(uint64_t us=0;us<1;us=io.now_us(io.cookie)-began+1) {'),
    'stay() leaves the flag of a dropped write': ('''                noteFence(true);                        // No write''', '''                // No write'''),
    'a late owner asks although the OOB is there': ('(refs || !free() || wake())', '(refs || wake())'),
    'sleep() after a recovery that came after a nap': ('put(spent,get(slept));', ''),
    'sleep() during a recovery': ('else if(get(barred))why="the GPU is being restarted";', ''),
}


def notices(item):
    name, (a, b) = item
    assert src.count(a) == 1, (name, src.count(a))
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as t:
        t = P(t)
        (t/'PongGpuIfpc.h').write_text(src.replace(a, b))
        subprocess.run(['c++', '-std=c++17', '-O1', '-w', '-I', t, '-I', here, here/'ifpc.cpp', '-o', t/'x'], check=True)
        try: ran = subprocess.run([t/'x', '1000'], capture_output=True, text=True, timeout=20)
        except subprocess.TimeoutExpired: return 'does not end'
        return ran.returncode and (ran.stderr.strip().splitlines() or ['-'])[-1].split(' ', 2)[-1][:90]


with ThreadPoolExecutor(3) as pool:
    found = list(pool.map(notices, [('nothing', ('struct PongIfpc {', 'struct PongIfpc {')), *CUTS.items()]))
print('nothing broken:', found[0] or 'passes')
for name, why in zip(CUTS, found[1:]):
    print('caught -' if why else 'MISSED -', name, ':', why)
sys.exit(bool(found[0]) or not all(found[1:]))
