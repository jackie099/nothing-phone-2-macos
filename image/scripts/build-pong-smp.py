#!/usr/bin/env python3
"""Overlay pong's SMP counters on a *copy* of the selected ArmCpu component."""
import hashlib
import json
from pathlib import Path
import subprocess

from kernel_target import check_object

tree = Path(__file__).resolve().parents[1]
out = tree / 'build/armcpu'
src = tree / 'drivers/ArmCpu/ArmCpu.cpp'
kit = tree / 'kits/pong/Smp'
if hashlib.sha256(src.read_bytes()).hexdigest() != '96300386eca49befa23fb8690e7adf7b0c4469a8283716155a45aa1a658fb842':
    raise SystemExit('Review ArmCpu overlay against this version first')
copy = out / 'ArmCpu.cpp'
copy.write_bytes(src.read_bytes())
(out / 'ArmCpuSleep.h').write_bytes((src.parent / 'ArmCpuSleep.h').read_bytes())   # patched too, and found before the original
subprocess.run(['patch', '--batch', '--fuzz=0', '-p1', '-i', kit / 'ArmCpu.patch'], cwd=out, check=True)

# component:ArmCpu directly precedes us. Reuse its compiler, ABI, flags and output.
cmd = json.loads((out / 'compile-command.json').read_text())
obj = out / 'ArmCpu.o'
if cmd.count(str(src)) != 1 or cmd[cmd.index('-o') + 1] != str(obj) or '-mkernel' not in cmd:
    raise SystemExit('Unexpected ArmCpu compile record')
cmd[cmd.index(str(src))] = str(copy)
cmd.extend(['-I', str(src.parent), '-I', str(kit)])
(out / 'pong-compile.json').write_text(json.dumps(cmd, indent=2) + '\n')
recipe = tree / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
cwd = json.loads(recipe.read_text().strip().rstrip(','))['directory']
subprocess.run(cmd, cwd=cwd, check=True)
check_object(obj.read_bytes(), obj.name)
archive = out / 'libArmCpu.a'
archive.unlink()
subprocess.run(['xcrun', 'ar', 'rcs', archive, obj], check=True)
print('Pong SMP: instrumented ArmCpu built from 3c8744f with component ABI checks')
