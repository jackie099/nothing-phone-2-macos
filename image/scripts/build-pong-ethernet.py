#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Board-local 26C5035r en0 archive (PongEthernet.cpp). Invoke through kernel.archives.
Adapted from UniXNU-sheng c47c499c, scripts/build-gop-legacy-display-27.py (its Ethernet section), and build-pong-aes.py.
The adjacent fixture net-ether-26C5035r.json is sheng's, from the same revision. See LICENSE.sheng.

PongEthernet is an IOEthernetController of the collection's IONetworkingFamily, compiled into the kernel with Apple's
IONetworkingFamily-188 headers (scripts/IONetworkingFamily-188, __PRIVATE_SPI__). Its vtable must be the collection's
slot for slot: every one of the 400 entries signed with the original diversity, every inherited entry bound to the
original target, every family import bound to the collection's symbol (native BTI/B stubs that XnuPrelink retargets).
The module initializer is deferred to the worker PongEthernet.cpp starts after IOKitBSDInit.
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
OUT = TREE / 'build/pong-ethernet'
HEADERS = HERE / 'IONetworkingFamily-188'
RECORD = TREE / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
KC = 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9'
FIXTURE = '60026416c10909af0d814ad142aeb6c31c51cec029a8c46fc58b683e2745ee22'
HEADER_SUMS = '2f363c330993ab6e3a9ed84ce8c0080b4927626f688e30dd3e1ad4a37ab2426f'
INIT = '__GLOBAL__sub_I_PongEthernet.cpp'
CLASS = 'PongEthernet'
FAMILY = tuple(f'{len(c)}{c}' for c in ('IONetworkController', 'IOEthernetController', 'IONetworkMedium',
                                        'IONetworkInterface', 'IOEthernetInterface', 'IOOutputQueue'))


def require(ok, message):
    if not ok:
        raise SystemExit('pong ethernet: ' + message)


def fixture():
    raw = (HERE / 'net-ether-26C5035r.json').read_bytes()
    require(hashlib.sha256(raw).hexdigest() == FIXTURE, 'unrecognized sheng fixture')
    abi = json.loads(raw)
    require(abi['kernelcache_sha256'] == KC and int(abi['collection_slide'], 16) == 0x1f000000000
            and int(abi['instance_size'], 16) == 0x118 and int(abi['interface_instance_size'],16)==0x148 and len(abi['slots']) == 400
            and abi['base_slots'] == 272, 'wrong collection or class layout')
    return abi


def headers():
    sums = (HEADERS / 'SHA256SUMS').read_bytes()
    require(hashlib.sha256(sums).hexdigest() == HEADER_SUMS, 'unrecognized IONetworkingFamily-188 header list')
    for line in sums.decode('ascii').splitlines():
        digest, name = line.split()
        require(hashlib.sha256((HEADERS / name).read_bytes()).hexdigest() == digest, f'changed header {name}')
    return HEADERS / 'include'


def compile_cpp(src, dst, record, extra):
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
    # The family's classes overload virtual methods (getHardwareAddress, enable, setMulticastList): overriding one form hides
    # the others, which is what the family's own drivers do.
    command += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-overloaded-virtual',
                '-Wno-missing-designated-field-initializers', '-Wno-c99-designator', '-Wno-reorder-init-list', '-Wno-unnecessary-virtual-specifier',
                '-Wno-deprecated-enum-enum-conversion', '-I', str(TREE / '.cache/xnu-work/osfmk'), *extra]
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


def verify_table(raw, abi, cls, slot_key):
    VT = f'__ZTV{len(cls)}{cls}'
    OWN = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
    symbols, sections = macho(raw)
    table, = [v + 16 for name, kind, v in symbols if name == VT and (kind & 14) == 14]
    section, = [s for s in sections if s[1] <= table < s[1] + s[2]]
    _, va, size, data, _, relocs, count = section
    slots = [(int(t, 16), int(d, 16)) for t, d in abi[slot_key]]
    pure = int(abi['pure_target'], 16)
    require(table + len(slots)*8 <= va + size, f'short {cls} vtable')
    entries = {}
    for i in range(count):
        offset, bits = struct.unpack_from('<II', raw, relocs + 8*i)
        delta = va + offset - table
        if not 0 <= delta <= len(slots)*8:
            continue
        # ARM64_RELOC_AUTHENTICATED_POINTER, external, 8-byte, non-PC-relative
        require(bits >> 24 == 0xbe and delta % 8 == 0 and delta//8 not in entries,
                f'invalid relocation at {cls} + {delta:#x}')
        entries[delta//8] = (symbols[bits & 0xffffff][0], struct.unpack_from('<Q', raw, data + offset)[0])
    # Exactly the collection's slots, and no entry after them.
    require(set(entries) == set(range(len(slots))), f'expected exactly {len(slots)} authenticated slots')

    addresses = {name: int(value, 16) for name, value in abi['bindings'].items()}
    used = {name for name, k, _ in symbols if k == 1 and any(c in name for c in FAMILY)}
    override = {}
    for i, (target, diversity) in enumerate(slots):
        name, word = entries[i]
        # IA, address diversity, exact discriminator and zero addend.
        require(word == (1 << 63 | 1 << 48 | diversity << 32), f'PAC mismatch at {i} ({name})')
        if name.startswith(OWN):
            override[name[len(OWN[0]) if name.startswith(OWN[0]) else len(OWN[1]):]] = i
        elif any(c in name for c in FAMILY):
            # An inherited family entry: the collection's own target for this slot (its diversity matched above).
            require(target != pure, f'slot {i} ({name}): the abstract original slot is implemented')
            require(addresses.get(name) == target, f'slot {i} ({name}) is the original entry')
            used.add(name)
        else:
            require(i < abi['base_slots'], f'unexpected kernel method {i} ({name})')
    if cls == 'PongAirInterface':
        require(len(slots)==346 and addresses['__ZTV19IOEthernetInterface']==int(abi['interface_vtable'],16)-16,
                'wrong interface base')
        require({'performCommand','attachToDataLinkLayer','newUserClient'} <=
                {t.split('E',1)[0].lstrip('0123456789') for t in override}, 'missing Apple80211 methods')
        require(used <= addresses.keys(), f'unknown interface imports {sorted(used - addresses.keys())}')
        return {name: addresses[name] + int(abi['collection_slide'],16) for name in sorted(used)}, len(override)
    # Qualified base calls (IOEthernetController::start/stop/free): -mkernel implies -fapple-kext, which loads them from
    # the base class's vtable (__ZTV20IOEthernetController, bound to the collection's) instead of naming the method. A
    # direct reference, if one appears, must be IONetworkController::start at the collection's slot-190 target. Never
    # infer an unknown symbol from a same-named override of a different class or cv qualifier.
    start = '__ZN19IONetworkController5startEP9IOService'
    vtable = '__ZTV20IOEthernetController'
    require(override.get('5startEP9IOService') == 190 and slots[190][0] != pure and
            (start not in used or addresses.get(start) == slots[190][0]) and
            vtable in used and addresses.get(vtable) == int(abi['vtable'], 16) - 16, 'wrong qualified start')
    require(override.get('18getHardwareAddressEP17IOEthernetAddress') == 362 and
            slots[362][0] == pure, 'missing Ethernet address override')
    require(used <= addresses.keys(), f'unknown imports {sorted(used - addresses.keys())}')
    require({'start', 'createInterface', 'createWorkLoop', 'getHardwareAddress', 'outputPacket', 'enable', 'disable', 'getFeatures'} <=
            {t.split('E', 1)[0].lstrip('0123456789') for t in override}, f'missing overrides {sorted(override)}')
    return {name: addresses[name] + int(abi['collection_slide'], 16) for name in sorted(used)}, len(override)


def bindings(raw,abi):
    targets,n = verify_table(raw,abi,CLASS,'slots')
    iface,m = verify_table(raw,abi,'PongAirInterface','interface_slots')
    require(targets==iface, 'different family imports')
    print(f'PASS 346 interface slots ({m} overridden)')
    return targets,n

def assembly(targets):
    code, data = ['.text', '.p2align 2'], []
    for name, address in targets.items():
        symbol = name
        if not (name.endswith('10gMetaClassE') or name.startswith('__ZTV')):
            symbol += '.original'
            code += ['.globl ' + name, name + ':', '  bti c', '  b ' + symbol]
        data += ['.globl ' + symbol, f'.set {symbol}, {address:#x}']
    return {'eth-bindings': '\n'.join(code) + '\n', 'eth-addresses': '\n'.join(data) + '\n'}


def main():
    env = os.environ
    require(TRIPLE == 'arm64e-apple-ios27.0' and env['UNIXNU_XNU_TARGET'] == 'macosx'
            and env['UNIXNU_IPSW_BUILD'] == '26C5035r', 'wrong kernel profile')
    require(env['XNU_KERNEL_CHAINED_FIXUPS'] == '1', 'check pong defconfig')
    abi = fixture()
    include = headers()
    objcopy = env.get('LLVM_OBJCOPY') or shutil.which('llvm-objcopy')
    require(objcopy, 'set LLVM_OBJCOPY to llvm-objcopy with Mach-O support')
    record = json.loads(RECORD.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    obj, late = OUT / 'PongEthernet.o', OUT / 'PongEthernet.late.o'
    compile_cpp(HERE / 'PongEthernet.cpp', obj, record,
                ['-I', str(include), f'-DPONG_ETHERNET_INTERFACE_SIZE={abi["interface_instance_size"]}',  f'-DPONG_ETHERNET_CONTROLLER_SIZE={abi["instance_size"]}'])
    raw = obj.read_bytes()
    targets, overrides = bindings(raw, abi)
    require([s[2] for s in macho(raw)[1] if s[0] == '__mod_init_func'] == [8], 'expected one PongEthernet initializer')
    subprocess.run([objcopy, '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=' + INIT, obj, late],
                   check=True)
    symbols, sections = macho(late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections)
            and any(n == INIT and k & 1 for n, k, _ in symbols), 'initializer was not deferred')
    require(bindings(late.read_bytes(), abi)[0] == targets, 'objcopy changed PongEthernet imports')
    objects = [late]
    for stem, source in assembly(targets).items():
        path = OUT / (stem + '.S')
        path.write_text(source)
        dest = path.with_suffix('.o')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot',
                        '-c', path, '-o', dest], check=True)
        check_object(dest.read_bytes(), stem)
        objects.append(dest)
    archive = OUT / 'libPongEthernet.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, *objects], check=True)
    print(f'pong ethernet checked 400 slots ({overrides} overridden) and bound {len(targets)} family symbols in {archive}')


if __name__ == '__main__':
    main()
