#!/usr/bin/env python3
"""Does park.cpp notice when a step is missing? Each entry breaks the driver in one place. Every broken one must fail, and the unbroken one pass.
Usage: mutants.py FOLDER-WITH-THE-DRIVER FOLDER-TO-BUILD-IN"""
import subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path as P
here = P(__file__).resolve().parent
gpu = P(sys.argv[1])
CUTS = {
    'nothing': ('PongGpuPark.h', 'struct PongGpuGate {', 'struct PongGpuGate {'),
    'the gate lets everybody in': ('PongGpuPark.h', '            if(seen&Shut) {\n                if(mine(self))return true;', '            if(seen&Shut) {\n                return true;'),
    'the last look at a register is missing': ('PongAdrenoPlatform.cpp', '    if (!gpuGate.shut() || gpuGate.mine(me())', '    if (true || gpuGate.mine(me())'),
    'the gate does not wait for who is inside': ('PongGpuPark.inc', 'for (unsigned ms=0;!gpuGate.tryShut(me());++ms) {', 'for (unsigned ms=0;gpuGate.word=0,!gpuGate.tryShut(me());++ms) {'),
    "the GPU's interrupt stays open": ('PongGpuPark.inc', '        PongAdrenoCpPassIrq(false);\n', ''),
    "the parents' votes go before CX": ('PongGpuPark.inc', '    const bool off=cx_off();\n    if (off) (void)vote(false);', '    (void)vote(false);\n    const bool off=cx_off();'),
    'what was begun is not taken back': ('PongGpuPark.inc', '    if (stage==4) {', '    if (false) {'),
    'the RSC is not woken': ('PongAdrenoGmu.c', '    if(d->rsc_asleep) {', '    if(0) {'),
    "the RSC's program is never written again": ('PongGpuPark.inc', 'up=power_up(tries);', 'up=power_up(false);'),
    'the RSC is sent to sleep under a running GMU': ('PongAdrenoGmu.c', '    if(core_write(d,GEN7_GMU_CM3_SYSRESET,1,&r) || d->io.barrier(d->io.cookie) ||\n       core_write(d,RscRequest', '    if(core_write(d,RscRequest'),
    "the hub's clock goes off": ('PongAdrenoClocks.c', 'PongCxBranches[i].offset==0x93e8 ||', '0 ||'),
    'the hub stays on GPLL0': ('PongAdrenoClocks.c', 'for (unsigned i=0;i<2;i++) {\n            const PongClockStatus status=source', 'for (unsigned i=0;i<1;i++) {\n            const PongClockStatus status=source'),
    'the GMU stays on its PLL': ('PongAdrenoClocks.c', 'for (unsigned i=0;i<2;i++) {\n            const PongClockStatus status=source', 'for (unsigned i=1;i<2;i++) {\n            const PongClockStatus status=source'),
    'old routes stay': ('PongGpuPark.inc', '        wr(m,0x800+4*i,park.smr[i]);', ''),
    "the SMMU's firmware settings are lost": ('PongGpuPark.inc', '    wr(m,0x10,park.acr);', '    if (false) wr(m,0x10,park.acr);'),
    "the GPU's bank is programmed while it is on": ('PongAdrenoCp.cpp', 'if(!context || !sw(bank,0) || sr(bank) ||', 'if(!context ||'),
    'an old word of the mailbox stays': ('PongAdrenoGmu.c', 'core_write(d,GEN7_GMU_HFI_CTRL_INIT,0,r) || core_write', 'core_write'),
    'IFPC thinks that the GPU was only restarted': ('PongGpuPark.inc', '    ifpc.restarted();\n', ''),
    'the SMMU answers to TLB broadcasts': ('PongAdrenoPlatform.cpp', '0x1c06u', '0x406u'),
    'the counters stay off': ('PongGpuPark.inc', '(startCounters() || failed("FAIL resume counters"))', 'true'),
    'the governor is let in too early': ('PongGpuPark.inc', '    else if (stage=1;!pong_reset_enter())', '    else if (stage=1;false)'),
    'the registers of a lost GPU are open': ('PongGpuPark.inc', '    if (up) {\n        ++gmuStarts;\n        gpuGate.open();', '    gpuGate.open();\n    if (up) {\n        ++gmuStarts;'),
}


def notices(item):
    name, (file, a, b) = item
    src = (gpu/file).read_text()
    assert src.count(a) == 1, (name, src.count(a))
    with tempfile.TemporaryDirectory(dir=sys.argv[2]) as t:
        (P(t)/file).write_text(src.replace(a, b))
        subprocess.run(['bash', here/'build.sh', t, '-O1', '-w'], check=True)
        ran = subprocess.run([P(t)/'test', 'quick'], capture_output=True, text=True, errors='replace')
        why = [l for l in ran.stderr.splitlines() if 'THE PHONE RESET' in l]
        return ran.returncode and ((why or ['-'])[0].split(': ', 1)[-1].split('park.cpp:')[-1] + ' | ' +
                                   next((l for l in ran.stdout.splitlines() if l.startswith('FAILED')), '-'))[:170]


with ThreadPoolExecutor(3) as pool:
    found = dict(zip(CUTS, pool.map(notices, CUTS.items())))
print('nothing broken:', found.pop('nothing') or 'passes')
for name, why in found.items():
    print('caught -' if why else 'MISSED -', name, ':', why)
sys.exit(not all(found.values()) or 'nothing' in found)
