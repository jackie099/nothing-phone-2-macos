# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The light sensor as a HID event service of macOS: UniXNU-sheng's package/Light/ShengAlsHidService.cpp against their table of the 326 slots of IOHIDEventService
(hid-event-service-26C5035r.json). Called by build-pong-display.py, which puts the objects into its archive."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess
from kernel_target import TRIPLE, check_object

HERE = Path(__file__).resolve().parent
TREE = HERE.parent
SOURCE = TREE / 'kits/pong/Light/ShengAlsHidService.cpp'
FIXTURE = 'c97faaef96595e5b349ab6f6c94b37a4641f68354892b688fd492a0f14522392'
NAME = '18ShengAlsHidService'
INIT = '__GLOBAL__sub_I_ShengAlsHidService.cpp'
# The published IOHIDFamily leaves this header out. The types are Apple's ABI (from UniXNU-sheng's build-gop-legacy-display-27.py); the table checks them.
TYPES = '''#pragma once
#include <stdint.h>
typedef uint32_t IOHIDEventType, IOHIDEventField, IOHIDEventOptionBits, IOHIDEventTimestampType, IOHIDBiometricEventType, IOHIDDigitizerTransducerType;
typedef uint32_t IOHIDUnicodeEncodingType, IOHIDGenericGestureType, IOHIDMotionType, IOHIDMotionPath, IOHIDPowerType, IOHIDPowerSubType, IOHIDProximityDetectionMask;
typedef uint8_t IOHIDEventPhaseBits, IOHIDEventColorSpace;
typedef double IOHIDDouble, IOHIDFloat;
enum {kIOHIDEventTypeNULL = 0, kIOHIDEventTypeAmbientLightSensor = 12};
enum {kIOHIDEventOptionNone = 0, kIOHIDEventOptionContinuousTime = 1u << 23};
'''
# The kernel's C++ has no floating point registers, two functions of IOHIDEvent want them (UniXNU-sheng pull request 377): the numbers come in ready-made.
COLOUR = ('__ZN10IOHIDEvent23ambientLightSensorEventEyjhdddj', '__ZN10IOHIDEvent14setDoubleValueEjdj')
BRIDGE = f'''.text
.p2align 2
.globl _sheng_als_ambient_event_color
_sheng_als_ambient_event_color:
  bti c
  fmov d0, x3
  fmov d1, x4
  fmov d2, x5
  mov x3, x6
  b {COLOUR[0]}
.globl _sheng_als_event_set_double
_sheng_als_event_set_double:
  bti c
  fmov d0, x2
  mov w2, w3
  b {COLOUR[1]}
'''
SIZE = '#include <IOKit/hid/IOHIDEventService.h>\nstatic_assert(sizeof(IOHIDEventService) == 0xc8);\n'


def build(out):
    """[objects], {name: address}"""
    hid = runpy.run_path(str(HERE / 'build-pong-hid.py'))
    require, macho, assembly = hid['require'], hid['macho'], hid['board']['assembly']
    raw = (HERE / 'hid-event-service-26C5035r.json').read_bytes()
    require(hashlib.sha256(raw).hexdigest() == FIXTURE, 'unknown IOHIDEventService table')
    abi, device = json.loads(raw), json.loads((HERE / 'hid-device-26C5035r.json').read_text())
    require(abi['kernelcache_sha256'] == hid['KC'] and len(abi['slots']) == 326 and abi['instance_size'] == '0xc8', 'IOHIDEventService table')
    # Both classes begin with the same 272 slots of IOService.
    base = device['base_slots']
    require([d for _, d in abi['slots'][:base]] == [d for _, d in device['slots'][:base]], 'IOService slots')
    abi.update(base_slots=base, pure_target=device['pure_target'])
    include = out / 'light'
    (include / 'IOKit/hid').mkdir(parents=True, exist_ok=True)
    (include / 'IOKit/hid/IOHIDEventTypes.h').write_text(TYPES)
    (include / 'light-size.h').write_text(SIZE)
    obj, late = include / 'ShengAlsHidService.o', include / 'ShengAlsHidService.late.o'
    hid['compile_device'](obj, SOURCE, ['-I', str(include), '-include', str(include / 'light-size.h')])
    targets = hid['bindings'](obj.read_bytes(), abi, '__ZTV' + NAME, NAME, ('17IOHIDEventService', '10IOHIDEvent'))
    require([s[2] for s in macho(obj.read_bytes())[1] if s[0] == '__mod_init_func'] == [8], 'light initializer')
    subprocess.run([os.environ.get('LLVM_OBJCOPY') or 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=' + INIT, obj, late], check=True)
    symbols, sections = macho(late.read_bytes())
    require(not any(s[0] in ('__mod_init_func', '__init_offsets') for s in sections) and any(n == INIT and k & 1 for n, k, _ in symbols), 'light initializer not deferred')
    targets.update({name: int(abi['bindings'][name], 16) + int(abi['collection_slide'], 16) for name in COLOUR})
    objects = [late]
    for stem, source in {**assembly(targets), 'light-colour': BRIDGE}.items():
        path = include / (stem.replace('aes-', 'light-') + '.S')
        path.write_text(source)
        dest = path.with_suffix('.o')
        subprocess.run(['xcrun', 'clang', '-target', TRIPLE, '-Wno-incompatible-sysroot', '-c', path, '-o', dest], check=True)
        check_object(dest.read_bytes(), stem)
        objects.append(dest)
    print(f'light sensor: {len(abi["slots"])} slots checked, {len(targets)} IOHIDEventService symbols bound')
    return objects, targets
