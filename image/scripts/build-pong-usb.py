#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Board-local USB debug console archive (package/Usb/PongUsb.cpp -> build/pong-usb/libPongUsb.a).

PongUsb uses only the kernel's own IOKit/Mach interfaces (no collection kext, no vtable of a KC class), so unlike
build-pong-aes.py / build-pong-ethernet.py there is nothing to bind or PAC-check: the source is compiled with the
kernel's IOPlatformExpert compile record, must carry no static initializer, and exports touch controls and pong_usb_probe, which
PongSoftwareAES.cpp's after-IOKitBSDInit probe entry calls (pong-usb=1|2 only). Invoke through kernel.archives.
The host role (package/Usb/Host, only with the boot argument pong_usb_host=1) does need a class of the collection: build-pong-usb-host.py.
"""
import json
import os
from pathlib import Path
import runpy
import struct
import subprocess

from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
SOURCE = TREE / 'kits/pong/Usb/PongUsb.cpp'
OUT = TREE / 'build/pong-usb'
RECORD = TREE / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json'
EXPORTS = ['_pong_panel_get', '_pong_panel_request', '_pong_panel_skip', '_pong_panel_ui_target', '_pong_pmic_format', '_pong_touch_before_reset', '_pong_touch_corner_fixture', '_pong_touch_finger', '_pong_touch_hz', '_pong_touch_inject', '_pong_touch_input_ready', '_pong_touch_lead', '_pong_touch_lifted_at', '_pong_touch_mimic', '_pong_touch_request', '_pong_touch_state', '_pong_usb_host_dma_mapped', '_pong_usb_probe']


def require(ok, message):
    if not ok:
        raise SystemExit('pong usb: ' + message)


def compile_cpp(src, dst, record, extra=()):
    args = record['arguments']
    command = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == record['file']:
            command += [*extra, str(src)]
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
    # -Wno-missing-designated-field-initializers: XNU's own kalloc-type macros (IOLib.h, OSValueObject.h) under -Wextra.
    command += ['-Os', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-c99-designator',
                '-Wno-missing-designated-field-initializers',
                '-I', str(src.parent), '-I', str(TREE / '.cache/xnu-work/osfmk')]
    subprocess.run(command, cwd=record['directory'], check=True)
    check_object(dst.read_bytes(), src.name)


def macho(raw):
    sections, symbols = [], []
    at = 32
    for _ in range(struct.unpack_from('<I', raw, 16)[0]):
        cmd, size = struct.unpack_from('<II', raw, at)
        if cmd == 0x19:
            for i in range(struct.unpack_from('<I', raw, at + 64)[0]):
                sec = at + 72 + i * 80
                sections.append(raw[sec:sec + 16].rstrip(b'\0').decode())
        elif cmd == 2:
            sym, count, strings, _ = struct.unpack_from('<4I', raw, at + 8)
            for i in range(count):
                off, kind, _, _, value = struct.unpack_from('<IBBHQ', raw, sym + 16*i)
                begin = strings + off
                symbols.append((raw[begin:raw.index(b'\0', begin)].decode(), kind))
        at += size
    return sections, symbols


def main():
    env = os.environ
    require(TRIPLE == 'arm64e-apple-ios27.0' and env['UNIXNU_XNU_TARGET'] == 'macosx'
            and env['UNIXNU_IPSW_BUILD'] == '26C5035r', 'wrong kernel profile')
    require(SOURCE.is_file() and (SOURCE.parent / 'Dwc3Registers.h').is_file()
            and (TREE / 'kits/pong/Ufs/SmmuTakeover.h').is_file(), 'missing kits/pong/Usb sources')
    record = json.loads(RECORD.read_text().strip().rstrip(','))
    OUT.mkdir(parents=True, exist_ok=True)
    obj = OUT / 'PongUsb.o'
    compile_cpp(SOURCE, obj, record)
    sections, symbols = macho(obj.read_bytes())
    require(not any(s in ('__mod_init_func', '__init_offsets') for s in sections), 'unexpected static initializer')
    exported = sorted(n for n, k in symbols if (k & 0x0e) == 0x0e and k & 1)
    require(exported == EXPORTS, f'expected exactly {EXPORTS} exported, got {exported}')
    io = OUT / 'PongTouchIO.o'
    subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-c', SOURCE.parent.parent / 'Touch/PongTouchIO.S',
                    '-o', io], check=True)
    check_object(io.read_bytes(), io.name)
    require(sorted(n for n, k in macho(io.read_bytes())[1] if (k & 0x0e) == 0x0e and k & 1) ==
            sorted('_pong_touch_' + op + size + suffix for op, suffix in
                   [('ld',''), ('st',''), ('ldr','_insn'), ('str','_insn')] for size in ('32','64')),
            'unexpected SMMU accessors')
    host = runpy.run_path(str(HERE / 'build-pong-usb-host.py'))['build'](OUT, compile_cpp, record)
    archive = OUT / 'libPongUsb.a'
    archive.unlink(missing_ok=True)
    subprocess.run(['xcrun', 'ar', 'rcs', archive, obj, io, *host], check=True)
    undefined = sorted(n for n, k in symbols if k == 1)
    print(f'pong usb: {archive} ({obj.stat().st_size} B object, {len(undefined)} kernel imports)')


if __name__ == '__main__':
    main()
