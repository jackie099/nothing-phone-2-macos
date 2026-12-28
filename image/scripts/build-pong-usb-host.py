#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The USB host controller (package/Usb/Host) on Apple's AppleUSBXHCI: objects for libPongUsb.a. build-pong-usb.py calls build().

From Chengdong-Yu/UniXNU-pong 93c2abb, scripts/build-pong-macos-usb-host.py and read_vtable() of scripts/build-pong-macos-aes.py. The header with
Apple's class is made from the fixture usb-xhci-26C5035r.json, the same file as in UniXNU-sheng. Every one of the 427 entries of our class's table
must have the signature that Apple's has, and what we do not override is bound to Apple's code in the 26C5035r collection. Left out: the ADSP
firmware that theirs packs here, and an archive of its own.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess

from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
SOURCE = TREE / 'kits/pong/Usb/Host'
KC = 'd1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9'
FIXTURE = 'b9e4f3052e2cf2d92485b72507795aadcb4eb656562c96645bc447347154e7d1'

SERVICE_OVERRIDES = (
    'void free() override;',
    'bool init(OSDictionary *properties=nullptr) override;',
    'IOReturn setProperties(OSObject *) override;',
    'bool didTerminate(IOService *,IOOptionBits,bool *) override;',
    'void systemWillShutdown(IOOptionBits) override;',
    'void registerService(IOOptionBits options=0) override;',
    'bool start(IOService *) override;',
    'void stop(IOService *) override;',
    'bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;',
    'void close(IOService *,IOOptionBits options=0) override;',
    'bool handleOpen(IOService *,IOOptionBits,void *) override;',
    'void handleClose(IOService *,IOOptionBits) override;',
    'bool handleIsOpen(const IOService *) const override;',
    'bool terminate(IOOptionBits options=0) override;',
    'bool matchPropertyTable(OSDictionary *,SInt32 *) override;',
    'bool attach(IOService *) override;',
    'IOWorkLoop *getWorkLoop() const override;',
    'IOReturn message(UInt32,IOService *,void *arg=nullptr) override;',
    'void PMstop() override;',
    'IOReturn setPowerState(unsigned long,IOService *) override;',
    'unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;',
    'unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;',
    'IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;',
    'IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;',
)

BOARD_OVERRIDES = {
    188: '15registerServiceEj',
    190: '5startEP9IOService',
    191: '4stopEP9IOService',
    259: '13setPowerStateEmP9IOService',
    260: '27maxCapabilityForDomainStateEm',
    276: '16opaque276_105669EP11thread_call',
    360: '16opaque360_127335Ev',
    398: '12ringDoorbellEjj',
}

REGISTERED_THREAD_CALL = 276
INHERITED_POWER_REGISTRATION = 251
CREATE_PORTS = 360


def read_vtable(data, name, count):
    commands, sections, cursor = {}, [], 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, length = struct.unpack_from('<II', data, cursor)
        if command == 0x19:  # LC_SEGMENT_64
            first = cursor + 72
            sections.extend(first + index * 80
                            for index in range(struct.unpack_from('<I', data, cursor + 64)[0]))
        commands[command] = cursor
        cursor += length
    table, size, strings, _ = struct.unpack_from('<4I', data, commands[2] + 8)
    symbols = []
    for index in range(size):
        name_offset, kind, _, _, address = struct.unpack_from('<IBBHQ', data, table + 16 * index)
        start = strings + name_offset
        symbols.append((data[start:data.index(b'\0', start)].decode(), kind, address))
    vtable = next(address for symbol, kind, address in symbols if symbol == name and kind & 0x0e)
    for section in sections:
        address, length, offset = struct.unpack_from('<QQI', data, section + 32)
        if address <= vtable < address + length:
            break
    else:
        raise ValueError(f'{name}: vtable section missing')
    relocations, nreloc = struct.unpack_from('<II', data, section + 56)
    entries = {}
    for index in range(nreloc):
        relative, bits = struct.unpack_from('<II', data, relocations + index * 8)
        if bits >> 28 == 11 and (bits >> 25) & 7 == 7:  # External authenticated 64-bit pointer.
            target = symbols[bits & 0xffffff][0]
            word = struct.unpack_from('<Q', data, offset + relative)[0]
            entries[address + relative] = target, word
    return symbols, [entries.get(vtable + 16 + 8 * index) for index in range(count)]


def header(abi):
    size = abi['instance_size']
    lines = [
        '#pragma once',
        '#include <IOKit/IOService.h>',
        '#include <kern/thread_call.h>',
        'class IOInterruptEventSource;',
        '#define XHCI_REGISTERED_THREAD_CALL opaque276_105669',
    ]
    for slot, macro in abi['macros'].items():
        lines.append(f'#define {macro} {abi["methods"][slot]["name"]}')
    lines.extend((
        'class AppleUSBXHCI : public IOService {',
        '    OSDeclareAbstractStructors(AppleUSBXHCI)',
        f'    unsigned char nativePrivate[{size}-sizeof(IOService)];',
        'public:',
    ))
    lines.extend(f'    {declaration}' for declaration in SERVICE_OVERRIDES)
    for slot in range(abi['base_slots'], len(abi['slots'])):
        if slot == REGISTERED_THREAD_CALL:
            lines.append('    virtual void XHCI_REGISTERED_THREAD_CALL(thread_call_t);')
            continue
        method = abi['methods'][str(slot)]
        if slot == CREATE_PORTS:
            lines.extend((f'#define XHCI_CREATE_PORTS {method["name"]}',
                          '    virtual IOReturn XHCI_CREATE_PORTS();'))
            continue
        lines.append(f'    virtual {method["returns"]} {method["name"]}({method["parameters"]});')
    lines.extend(('};', f'static_assert(sizeof(AppleUSBXHCI) == {size});', ''))
    return '\n'.join(lines)


def original_bindings(raw, abi):
    slots = [(int(address, 16), int(pac, 16)) for address, pac in abi['slots']]
    symbols, entries = read_vtable(raw, '__ZTV11PongUsbXhci', len(slots) + 1)
    if not all(entries[:-1]) or entries[-1] is not None:
        raise ValueError(f'Pong xHCI must declare exactly {len(slots)} authenticated slots')
    slide = int(abi['collection_slide'], 16)
    kernel_text = range(*(int(address, 16) for address in abi['kernel_text']))
    pure = int(abi['pure_target'], 16)
    originals = {name: int(address, 16) + slide for name, address in abi['bindings'].items()}
    owned = {int(slot) for slot in abi['macros']}
    for index, ((name, word), (address, pac)) in enumerate(zip(entries, slots)):
        if not (word >> 63 and (word >> 48) & 7 == 1 and (word >> 32) & 0xffff == pac):
            raise ValueError(f'xHCI slot {index}, {name}: pointer authentication differs')
        if index in owned:
            if '11PongUsbXhci' not in name:
                raise ValueError(f'xHCI slot {index}, {name}: board override missing')
        elif index in BOARD_OVERRIDES:
            method = BOARD_OVERRIDES[index]
            if name != '__ZN11PongUsbXhci' + method or address in kernel_text or address == pure:
                raise ValueError(f'xHCI slot {index}, {name}: expected native service override')
            originals['__ZN12AppleUSBXHCI' + method] = address + slide
        elif index == INHERITED_POWER_REGISTRATION:
            if name != '__ZN11PongUsbXhci19registerPowerDriverEP9IOServiceP14IOPMPowerStatem' or address not in kernel_text:
                raise ValueError(f'xHCI slot {index}, {name}: expected inherited IOKit power registration')
        elif '12AppleUSBXHCI' in name:
            if address == pure or originals.setdefault(name, address + slide) != address + slide:
                raise ValueError(f'xHCI slot {index}, {name}: native target differs')
        elif '11PongUsbXhci' in name:
            if index not in (0, 1, 7):
                raise ValueError(f'xHCI slot {index}, {name}: unexpected board override')
        elif index >= abi['base_slots'] or (address not in kernel_text and index not in (0, 1, 7)):
            raise ValueError(f'xHCI slot {index}, {name}: native override missing')
    imports = {name for name, kind, _ in symbols if kind == 1 and '12AppleUSBXHCI' in name}
    if imports - originals.keys():
        raise ValueError(f'Unbound xHCI imports: {sorted(imports - originals.keys())}')
    return {name: originals[name] for name in sorted(imports)}


def build(out, compile_cpp, record):
    """compile_cpp(source, object, record, extra options) as in build-pong-usb.py. Returns the objects."""
    raw = (HERE / 'usb-xhci-26C5035r.json').read_bytes()
    abi = json.loads(raw)
    if hashlib.sha256(raw).hexdigest() != FIXTURE or abi['kernelcache_sha256'] != KC or len(abi['slots']) != 427:
        raise SystemExit('pong usb host: not the fixture of the 26C5035r collection')
    (out / 'OriginalPongUsbXhciABI.h').write_text(header(abi))
    options = ['-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-Wno-unnecessary-virtual-specifier', '-I', str(out)]
    objects = []
    for name in ('PongUsbUcsi.cpp', 'GeniI2c.c', 'PongUsbHost.cpp'):
        objects.append(out / (Path(name).stem + '.o'))
        compile_cpp(SOURCE / name, objects[-1], record, options + (['-x', 'c++'] if name.endswith('.c') else []))
    native = objects.pop()
    bindings = original_bindings(native.read_bytes(), abi)

    calls, addresses = ['.text', '.p2align 2'], []
    for name, address in bindings.items():
        data = name.endswith('10gMetaClassE') or name.startswith('__ZTV')
        label = name if data else name + '.original'
        addresses.extend((f'.globl {label}', f'.set {label}, {address:#x}'))
        if not data:
            calls.extend((f'.globl {name}', f'{name}:', ' bti c', f' b {label}'))
    for stem, lines in (('xhci-bindings', calls), ('xhci-addresses', addresses)):
        assembly, output = out / (stem + '.S'), out / (stem + '.o')
        assembly.write_text('\n'.join(lines) + '\n')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-c', assembly, '-o', output], check=True)
        check_object(output.read_bytes(), assembly.name)
        objects.append(output)
    late = out / 'PongUsbHost.late.o'
    initializer = '__GLOBAL__sub_I_PongUsbHost.cpp'
    subprocess.run([os.environ.get('LLVM_OBJCOPY') or 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
                    f'--globalize-symbol={initializer}', native, late], check=True)
    symbols, _ = read_vtable(late.read_bytes(), '__ZTV11PongUsbXhci', 0)
    if not any(name == initializer and kind & 1 for name, kind, _ in symbols) or b'__mod_init_func' in late.read_bytes():
        raise SystemExit('pong usb host: the initializer was not deferred')
    print(f'pong usb host: {len(abi["slots"])} authenticated slots and {len(bindings)} original bindings')
    return [*objects, late]
