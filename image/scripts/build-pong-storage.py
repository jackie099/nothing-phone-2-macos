# board/scripts/build-pong-storage.py for the archive list. Based on UniXNU 185d7bab
# scripts/build-sheng-source-storage.py, retaining the 26C5035r ABI and deferred constructors.
# SPDX-License-Identifier: BSD-2-Clause-Patent
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import uuid
from unixnu.util import tool
import kernel_target

root = Path(__file__).resolve().parents[1]
kit = root / 'kits/pong/Ufs'
obj = root / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
out = root / 'build/pong-storage'
out.mkdir(parents=True, exist_ok=True)
if sys.argv[1:] not in (['probe'], ['root']):
    raise SystemExit('choose probe or root')
probe = sys.argv[1] == 'probe'
if os.environ.get('UNIXNU_XNU_TARGET') != 'macosx' or os.environ.get('UNIXNU_IPSW_BUILD') != '26C5035r':
    raise SystemExit('wrong target')
if os.environ.get('UNIXNU_XNU_ARCH') != 'arm64e':
    raise SystemExit('require arm64e')


def helper(filename):
    spec = importlib.util.spec_from_file_location('aux', root / 'scripts' / filename)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def record(path):
    return json.loads((obj/path).read_text().strip().rstrip(','))


def policies():
    # Require one owner key, three verified header-only policies, tied to this profile.
    directory = root / 'build/verified-root-26C5035r'
    key = (directory/'OS/trusted-key.bin').read_bytes()
    if len(key) != 395 or os.environ.get('XNU_SOURCE_STORAGE_TABLES') != 'userdata':
        raise SystemExit('expected 395-byte owner anchor and external tables')
    digest = hashlib.sha256(key).hexdigest()
    expected_key = os.environ.get('PONG_OWNER_ANCHOR_SHA256')
    if expected_key != digest:
        raise SystemExit('independently pin PONG_OWNER_ANCHOR_SHA256')
    data = []
    for name in ('OS','SystemOS','App'):
        base = directory / name
        r = json.loads((base/'verification.json').read_text())
        h = (base/'manifest.header.bin').read_bytes()
        prefix = 'UNIXNU_ROOT_' + name.upper()
        image = os.environ[prefix+'_SHA256']
        ident = os.environ[prefix+'_UUID']
        if not (r['real_c_signature_and_block_verification'] and
                (base/'trusted-key.bin').read_bytes() == key and
                r['trusted_key_sha256'] == digest == h[120:152].hex() and
                len(h)==544 and h[56:88].hex()==image==r['image_sha256'] and
                uuid.UUID(ident).bytes==h[40:56] and ident==r['volume_uuid']):
            raise SystemExit('policy mismatch '+name)
        data.append(h)
    offset = 32 + 16*len(data)
    bundle = struct.pack('<8sQQQ',b'VROOTB01',1,len(data),offset+sum(map(len,data)))
    for h in data:
        bundle += struct.pack('<QQ',offset,len(h))
        offset += len(h)
    (out/'root-policies.bin').write_bytes(bundle+b''.join(data))
    (out/'RootAnchor.c').write_text('#include <stdint.h>\nconst uint8_t verified_root_key[395] = {' +
                                    ','.join(map(str,key))+'};\n')


builder = helper('build-sheng-source-drivers.py')
cpp = record('iokit/DEVELOPMENT/IOPlatformExpert.cpo.json')
c = record('osfmk/DEVELOPMENT/startup.o.json')
sources = [kit/'PongProbe.cpp']
includes = []
flags = []
if not probe:
    if any(os.environ.get(k) != '1' for k in ('XNU_SOURCE_STORAGE','XNU_NATIVE_RAM_BLOCK','XNU_OWNER_DATA_MOUNT')):
        raise SystemExit('Pong volatile Data requires source storage, RamBlock and owner Data')
    policies()
    storage = root / 'refer/IOStorageFamily'
    helper('prepare-storage-headers.py').prepare(storage, '7edb88fbae296fb7c8ce2f64e115e116e566d51c', out/'headers')
    original = (storage/'IOBlockStorageDevice.cpp').read_text()
    macro = 'OSDefineMetaClassAndAbstractStructors(IOBlockStorageDevice,IOService)'
    if original.count(macro)!=1:
        raise SystemExit('unexpected IOStorageFamily registration')
    (out/'IOBlockStorageDevice.cpp').write_text(original.replace(macro, '''
extern "C" const OSMetaClass *native_source_storage_parent(void);
OSDefineMetaClassWithInit(IOBlockStorageDevice, IOService, )
IOBlockStorageDevice::MetaClass::MetaClass()
    : OSMetaClass("UniXNUBlockStorageDevice", native_source_storage_parent(), sizeof(IOBlockStorageDevice)) {}
OSDefineAbstractStructors(IOBlockStorageDevice, IOService)
OSDefineOperatorMethods(IOBlockStorageDevice)
'''))
    includes = ['-I',str(out/'headers/include'),'-I',str(root/'kits/VerifiedRoot/include'),
                '-I',str(root/'drivers/VirtioMmioBlock'),'-I',str(root/'.cache/xnu-work/osfmk')]
    (out/'macos-target.h').write_text('#include <TargetConditionals.h>\n#undef TARGET_OS_OSX\n#define TARGET_OS_OSX 1\n')
    flags = ['-DNATIVE_UFS_SOURCE_API=1','-DNATIVE_VERIFIED_BLOCK=1',
             '-DNATIVE_VERIFIED_BLOCK_MULTI_POLICY=1','-DNATIVE_VERIFIED_POLICY_HANDOFF=1',
             '-DPONG_PACKED_DATA=1','-include',str(out/'macos-target.h')]
    ram = root/'drivers/RamBlock/NativeRamBlock.cpp'
    if hashlib.sha256(ram.read_bytes()).hexdigest() != 'ff0d0beb7d01d66326e68b4f32603de5982b4f1f74d2ae3d00e6d92976424280':
        raise SystemExit('unexpected RamBlock source')
    (out/ram.name).write_bytes(ram.read_bytes())
    subprocess.run(['git','apply','--whitespace=nowarn',str(kit/'NativeRamBlock.patch')],cwd=out,check=True)
    includes.extend(['-I',str(kit),'-I',str(ram.parent)])
    sources = [out/'IOBlockStorageDevice.cpp',kit/'NativeUfs.cpp',kit/'SourceStorage.cpp',kit/'PerfControl.c',
               out/ram.name,
               kit/'SourceRootPolicies.cpp',kit/'SourceRootBinding.cpp',out/'RootAnchor.c',
               root/'kits/VerifiedRoot/src/verified_root.c',root/'kits/VerifiedRoot/adapters/xnu_crypto.c']
objects = []
for source in sources:
    rec = c if source.suffix=='.c' else cpp
    if source.name == 'PerfControl.c':
        rec = record('bsd/DEVELOPMENT/bsd_init.o.json')
    dest = out / (source.stem+'.o')
    cmd = builder.compile_command(rec,source,dest,includes,flags)
    if source.name=='IOBlockStorageDevice.cpp':
        cmd.append('-Wno-error')
    subprocess.run(cmd, cwd=rec['directory'],check=True)
    kernel_target.check_object(dest.read_bytes(),source.name)
    if source.name in ('IOBlockStorageDevice.cpp','NativeUfs.cpp','NativeRamBlock.cpp'):
        late = dest.with_suffix('.late.o')
        subprocess.run([tool('llvm-objcopy'),'--remove-section=__DATA,__mod_init_func',
                        '--globalize-symbol=__GLOBAL__sub_I_'+source.name,dest,late],check=True)
        dest=late
    objects.append(dest)
archive = out / ('libPongProbe.a' if probe else 'libPongRoot.a')
archive.unlink(missing_ok=True)
subprocess.run(['xcrun','ar','rcs',archive,*objects],check=True)
