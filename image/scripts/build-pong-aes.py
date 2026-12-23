#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Board-local 26C5035r SoftwareAES archive. Invoke through kernel.archives.
Adapted from UniXNU-sheng c47c499c, scripts/build-gop-legacy-display-27.py.
The adjacent fixture is from the same revision. See LICENSE.sheng.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess

from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
OUT = TREE / 'build/pong-aes'
DRIVER = TREE / 'drivers/SoftwareAES'
RECORD = TREE / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
KC = 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9'
FIXTURE = 'b90a887071351683d819434644bc36f782a8fbc4ad5a423c720e3c3e5a1e1f10'
INIT = '__GLOBAL__sub_I_NativeAES.cpp'
# AppleImage4's image4_kernel_v2_complete (26C5035r KC, pinned by KC above): sets the userspace cork flag that the
# security.mac.img4.ignition_blob sysctl polls. com.apple.security.Image4 calls it from Image4::start on a Mac; that
# kext panics here (no mutable NVRAM, "unable to initialize magazine: 7", r18), so PongSoftwareAES.cpp calls it.
IMAGE4_COMPLETE = 0xfffffe0009591364
KEYSTORE = TREE / 'kits/pong/KeyStore'
KEYSTORE_INIT = '__GLOBAL__sub_I_NativeKeyStoreEvents.cpp'
VT = '__ZTV9NativeAES'


def require(ok, message):
    if not ok:
        raise SystemExit('pong AES: ' + message)


def fixture():
    raw = (HERE / 'software-aes-26C5035r.json').read_bytes()
    require(hashlib.sha256(raw).hexdigest() == FIXTURE, 'unrecognized sheng fixture')
    abi = json.loads(raw)
    require(abi['kernelcache_sha256'] == KC and int(abi['collection_slide'], 16) == 0x1f000000000
            and int(abi['instance_size'], 16) == 0x120 and len(abi['slots']) == 285
            and abi['base_slots'] == 272, 'wrong collection or class layout')
    return abi


def compile_cpp(src, dst, record):
    args = record['arguments']
    command = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == record['file']:
            command.append(str(src))
        elif arg == '-o':
            command.extend(['-o', str(dst)])
            i += 1
        elif arg in ('-MF', '-MT', '-MQ', '-MJ', '--serialize-diagnostics'):
            i += 1
        elif arg == '-Xclang' and args[i+1].startswith('-W'):
            i += 1
        elif arg not in ('-MMD', '-MD', '-MP') and not arg.startswith('-W'):
            command.append(arg)
        i += 1
    require(str(src) in command and str(dst) in command and '-mkernel' in command,
            'unexpected IOPlatformExpert compile record')
    command += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-unnecessary-virtual-specifier',
                '-Wno-deprecated-enum-enum-conversion', '-DNATIVE_AES_DARWIN26=1',
                '-I', str(DRIVER), '-I', str(TREE / '.cache/xnu-work/osfmk')]
    subprocess.run(command, cwd=record['directory'], check=True)
    check_object(dst.read_bytes(), src.name)


def macho(raw):
    # nlist_64 entries in relocation order, and section_64 file offsets.
    sections, symbols = {}, []
    at = 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        cmd, size = struct.unpack_from('<II', raw, at)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', raw, at + 64)[0]):
                sec = at + 72 + i * 80
                name = raw[sec:sec + 16].rstrip(b'\0').decode()
                sections[sec] = (name, *struct.unpack_from('<QQIIII', raw, sec + 32))
        elif cmd == 2:
            sym, count, strings, _ = struct.unpack_from('<4I', raw, at + 8)
            for i in range(count):
                off, kind, _, _, value = struct.unpack_from('<IBBHQ', raw, sym + 16*i)
                begin = strings + off
                symbols.append((raw[begin:raw.index(b'\0', begin)].decode(), kind, value))
        at += size
    return symbols, list(sections.values())


def bindings(raw, abi):
    symbols, sections = macho(raw)
    table, = [v + 16 for name, kind, v in symbols if name == VT and (kind & 14) == 14]
    section, = [s for s in sections if s[1] <= table < s[1] + s[2]]
    _, va, size, data, _, relocs, count = section
    slots = abi['slots']
    require(table + len(slots)*8 <= va + size, 'short NativeAES vtable')
    entries = {}
    for i in range(count):
        offset, bits = struct.unpack_from('<II', raw, relocs + 8*i)
        delta = va + offset - table
        if not 0 <= delta <= len(slots)*8:
            continue
        # ARM64_RELOC_AUTHENTICATED_POINTER, external, 8-byte, non-PC-relative
        require(bits >> 24 == 0xbe and delta % 8 == 0 and delta//8 not in entries,
                f'invalid relocation at NativeAES + {delta:#x}')
        entries[delta//8] = (symbols[bits & 0xffffff][0], struct.unpack_from('<Q', raw, data + offset)[0])
    require(set(entries) == set(range(len(slots))), 'expected exactly 285 authenticated slots')

    family = ('16IOAESAccelerator', '19IOCryptoAccelerator')
    addresses = {name: int(value, 16) for name, value in abi['bindings'].items()}
    used = {name for name, k, _ in symbols if k == 1 and any(c in name for c in family)}
    for i, (target, diversity) in enumerate(slots):
        name, word = entries[i]
        # IA, address diversity, exact discriminator and zero addend.
        require(word == (1 << 63 | 1 << 48 | int(diversity, 16) << 32), f'PAC mismatch at {i} ({name})')
        if name.startswith(('__ZN9NativeAES', '__ZNK9NativeAES')):
            continue
        if any(c in name for c in family):
            require(target != abi['pure_target'] and addresses.get(name) == int(target, 16),
                    f'unexpected inherited method {i} ({name})')
            used.add(name)
        else:
            require(i < abi['base_slots'], f'unexpected kernel method {i} ({name})')
    require(used <= addresses.keys(), f'unknown imports {sorted(used - addresses.keys())}')
    return {name: addresses[name] + int(abi['collection_slide'], 16) for name in sorted(used)}


def assembly(targets):
    code, data = ['.text', '.p2align 2'], []
    for name, address in targets.items():
        symbol = name
        if not (name.endswith('10gMetaClassE') or name.startswith('__ZTV')):
            symbol += '.original'
            code += ['.globl ' + name, name + ':', '  bti c', '  b ' + symbol]
        data += ['.globl ' + symbol, f'.set {symbol}, {address:#x}']
    return {'aes-bindings': '\n'.join(code) + '\n', 'aes-addresses': '\n'.join(data) + '\n'}


def main():
    env = os.environ
    require(TRIPLE == 'arm64e-apple-ios27.0' and env['UNIXNU_XNU_TARGET'] == 'macosx'
            and env['UNIXNU_IPSW_BUILD'] == '26C5035r', 'wrong kernel profile')
    require(env.get('XNU_NATIVE_AES', '0') == '0' and env['XNU_KERNEL_CHAINED_FIXUPS'] == '1'
            and env['XNU_CRYPTO_BOOTSTRAP'] == 'source' and env['XNU_SOURCE_CORECRYPTO14'] == '1',
            'check pong defconfig')
    abi = fixture()
    objcopy = env.get('LLVM_OBJCOPY') or shutil.which('llvm-objcopy')
    require(objcopy, 'set LLVM_OBJCOPY to llvm-objcopy with Mach-O support')
    record = json.loads(RECORD.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    obj, late, probe = (OUT / n for n in ('NativeAES.o', 'NativeAES.late.o', 'PongSoftwareAES.o'))
    compile_cpp(DRIVER / 'NativeAES.cpp', obj, record)
    compile_cpp(HERE / 'PongSoftwareAES.cpp', probe, record)
    raw = obj.read_bytes()
    targets = bindings(raw, abi)
    require([s[2] for s in macho(raw)[1] if s[0] == '__mod_init_func'] == [8],
            'expected one NativeAES initializer')
    subprocess.run([objcopy, '--remove-section=__DATA,__mod_init_func',
                    '--globalize-symbol=' + INIT, obj, late], check=True)
    symbols, sections = macho(late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections)
            and any(n == INIT and k & 1 for n, k, _ in symbols), 'initializer was not deferred')
    require(bindings(late.read_bytes(), abi) == targets, 'objcopy changed NativeAES imports')
    objects = [late, probe]
    # The software key store: its own classes on kernel base classes only, so nothing to bind.
    aks, aks_late, aks_probe = (OUT / n for n in ('NativeKeyStoreEvents.o', 'NativeKeyStoreEvents.late.o', 'PongKeyStore.o'))
    compile_cpp(KEYSTORE / 'NativeKeyStoreEvents.cpp', aks, record)
    compile_cpp(KEYSTORE / 'PongKeyStore.cpp', aks_probe, record)
    require([s[2] for s in macho(aks.read_bytes())[1] if s[0] == '__mod_init_func'] == [8],
            'expected one key store initializer')
    subprocess.run([objcopy, '--remove-section=__DATA,__mod_init_func',
                    '--globalize-symbol=' + KEYSTORE_INIT, aks, aks_late], check=True)
    symbols, sections = macho(aks_late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections)
            and any(n == KEYSTORE_INIT and k & 1 for n, k, _ in symbols), 'key store initializer was not deferred')
    objects += [aks_late, aks_probe]
    # A native BTI/B stub like the family bindings: XnuPrelink retargets <stub>.original after placing native text.
    stubs = dict(targets, _image4_kernel_v2_complete=IMAGE4_COMPLETE + int(abi['collection_slide'], 16))
    for stem, source in assembly(stubs).items():
        path = OUT / (stem + '.S')
        path.write_text(source)
        dest = path.with_suffix('.o')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot',
                        '-c', path, '-o', dest], check=True)
        check_object(dest.read_bytes(), stem)
        objects.append(dest)
    archive = OUT / 'libPongAES.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    print(f'pong AES checked 285 slots and bound {len(targets)} family symbols in {archive}')


if __name__ == '__main__':
    main()
