#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build the board HID devices against the pinned 26C5035r IOHIDDevice.
Fixture and binding pattern from sheng c47c499c, see LICENSE.sheng.
"""
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
OUT = TREE / 'build/pong-hid'
HID = TREE / 'refer/IOHIDFamily'
SOURCE = TREE / 'kits/pong/Touch/PongDigitizer.cpp'
INIT = '__GLOBAL__sub_I_PongDigitizer.cpp'
VT = '__ZTV13PongDigitizer'
KC = 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9'
FIXTURE = '76c1f93423c8ca38dbdf30570de2ad602ba0e6c542852717404927ce230e3abe'
board = runpy.run_path(str(HERE / 'build-pong-aes.py'))
macho = board['macho']


def require(ok, why):
    if not ok:
        raise SystemExit('pong HID: ' + why)


def compile_device(obj, SOURCE=SOURCE, extra=()):
    runpy.run_path(str(HERE / 'prepare-storage-headers.py'))['pinned_source'](
        HID, 'e31e90a24c27ad6cbe981650d12a1a4124065b03')
    include = OUT / 'include'
    for subdir, name in [('IOHIDFamily', 'hid'), ('IOHIDSystem/IOKit/hidsystem', 'hidsystem')]:
        dst = include / 'IOKit' / name
        dst.mkdir(exist_ok=True, parents=True)
        for h in (HID / subdir).glob('*.h'):
            shutil.copyfile(h, dst / h.name)
    sdk = Path(os.environ['UNIXNU_SDKROOT'])
    kernel = sdk / 'System/Library/Frameworks/Kernel.framework/Versions/A/Headers'
    rec = json.loads(board['RECORD'].read_text().strip().rstrip(','))
    build = runpy.run_path(str(HERE / 'build-sheng-source-drivers.py'))
    cmd = build['compile_command'](rec, SOURCE, obj,
        ['-I', str(include), '-I', str(TREE / 'build/storage-abi/include'), '-idirafter', str(kernel)],
        ['-I', str(TREE / '.cache/xnu-work/osfmk'), '-Os', '-Wno-missing-designated-field-initializers', *extra])
    subprocess.run(cmd, cwd=rec['directory'], check=True)
    check_object(obj.read_bytes(), SOURCE.name)


def bindings(raw, abi, VT=VT, klass="13PongDigitizer", base=('11IOHIDDevice',)):
    symbols, sections = macho(raw)
    start, = [v + 16 for n, k, v in symbols if n == VT and k & 14 == 14]
    section, = [s for s in sections if s[1] <= start < s[1] + s[2]]
    _, va, size, data, _, relocs, count = section
    slots = abi['slots']
    require(start + len(slots)*8 <= va + size, 'short vtable')
    entries = {}
    for i in range(count):
        offset, bits = struct.unpack_from('<II', raw, relocs + 8*i)
        delta = va + offset - start
        if not 0 <= delta <= len(slots)*8:
            continue
        require(bits >> 24 == 0xbe and delta % 8 == 0 and delta//8 not in entries,
                f'unexpected relocation at {delta:#x}')
        entries[delta//8] = (symbols[bits & 0xffffff][0], struct.unpack_from('<Q', raw, data+offset)[0])
    require(set(entries) == set(range(len(slots))), f'expected exactly {len(slots)} authenticated entries')
    imports = {n for n, k, _ in symbols if k == 1 and any(b in n for b in base)}
    targets = dict(abi['bindings'])
    for i, (target, disc) in enumerate(slots):
        name, word = entries[i]
        require(word == (1 << 63 | 1 << 48 | int(disc, 16) << 32), f'PAC mismatch at {i} ({name})')
        if name.startswith(('__ZN'+klass, '__ZNK'+klass)):
            continue
        require(target != abi['pure_target'], f'abstract method at {i}')
        if any(b in name for b in base):
            require(targets.setdefault(name, target) == target, f'conflicting {name}')
        else:
            require(i < abi['base_slots'], f'unexpected method at {i}: {name}')
    require(base != ('11IOHIDDevice',) or 'newReportDescriptor' in entries[284][0] and klass in entries[284][0],
            'wrong report descriptor slot')
    require(imports <= targets.keys(), f'unknown imports {sorted(imports - targets.keys())}')
    return {k: int(targets[k], 16) + int(abi['collection_slide'], 16) for k in sorted(imports)}


def main():
    require(TRIPLE == 'arm64e-apple-ios27.0' and os.environ['UNIXNU_XNU_TARGET'] == 'macosx'
            and os.environ['UNIXNU_IPSW_BUILD'] == '26C5035r', 'wrong target')
    raw = (HERE / 'hid-device-26C5035r.json').read_bytes()
    require(hashlib.sha256(raw).hexdigest() == FIXTURE, 'unknown IOHIDDevice fixture')
    abi = json.loads(raw)
    require(abi['kernelcache_sha256'] == KC and len(abi['slots']) == 334 and abi['base_slots'] == 272
            and abi['instance_size'] == '0xd0' and abi['collection_slide'] == '0x1f000000000', 'ABI')
    OUT.mkdir(parents=True, exist_ok=True)
    obj, late = OUT / 'PongDigitizer.o', OUT / 'PongDigitizer.late.o'
    compile_device(obj)
    targets = bindings(obj.read_bytes(), abi)
    require([s[2] for s in macho(obj.read_bytes())[1] if s[0] == '__mod_init_func'] == [8], 'initializer')
    subprocess.run([os.environ.get('LLVM_OBJCOPY') or 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                    '--globalize-symbol=' + INIT, obj, late], check=True)
    symbols, sections = macho(late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections)
            and any(n == INIT and k & 1 for n, k, _ in symbols), 'initializer was not deferred')
    require(bindings(late.read_bytes(), abi) == targets, 'objcopy changed imports')
    for hid in (obj,late):
        require(bindings(hid.read_bytes(),abi,'__ZTV12PongKeyboard','12PongKeyboard') == targets,
                'keyboard vtable or binding mismatch')
    objects = [late]
    button = TREE/'kits/pong/Panel/PongPowerButton.cpp'
    bo,bl = OUT/'PongPowerButton.o',OUT/'PongPowerButton.late.o'
    compile_device(bo,button)
    init='__GLOBAL__sub_I_PongPowerButton.cpp'
    require([s[2] for s in macho(bo.read_bytes())[1] if s[0]=='__mod_init_func']==[8],'button initializer')
    subprocess.run([os.environ.get('LLVM_OBJCOPY') or 'llvm-objcopy','--remove-section=__DATA,__mod_init_func',
                    '--globalize-symbol='+init,bo,bl],check=True)
    symbols,sections=macho(bl.read_bytes())
    require(not any(s[0] in ('__mod_init_func','__init_offsets') for s in sections)
            and any(n==init and k&1 for n,k,_ in symbols),'button initializer not deferred')
    for obj in (bo,bl):
        extra=bindings(obj.read_bytes(),abi,'__ZTV15PongPowerButton','15PongPowerButton')
        require(extra.items()<=targets.items(),'unexpected button IOHIDDevice binding')
    objects.append(bl)
    for stem, source in board['assembly'](targets).items():
        path = OUT / (stem.replace('aes-', 'hid-') + '.S')
        path.write_text(source)
        dest = path.with_suffix('.o')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot',
                        '-c', path, '-o', dest], check=True)
        check_object(dest.read_bytes(), stem)
        objects.append(dest)
    archive = OUT / 'libPongHid.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    report = dict(source_sha256=hashlib.sha256(SOURCE.read_bytes()).hexdigest(), slots=len(abi['slots']),
                  fixture=FIXTURE, archive=hashlib.sha256(archive.read_bytes()).hexdigest(), bindings=targets)
    (OUT / 'checked.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Pong HID checked 334 slots, bound {len(targets)} IOHIDDevice symbols')


if __name__ == '__main__':
    main()
