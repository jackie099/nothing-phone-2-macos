# SPDX-License-Identifier: BSD-2-Clause-Patent
"""The GPU driver and what else is in package/ (libPongGpu.a), compiled with the options of two of the kernel's own files. No firmware in source."""
from pathlib import Path
import hashlib, json, os, subprocess
from concurrent.futures import ThreadPoolExecutor
from kernel_target import TRIPLE,check_object
os.umask(0o077)
tree=Path('/work/UniXNU/out-root/pong/macos-27.3-26C5035r/pong_macos/tree')
src=Path('/work/UniXNU-pong-root/package/Gpu')
out=tree/'build/pong-gpu'
fw=Path('/track/fw')
out.mkdir(exist_ok=True,mode=0o700)
rec=tree/'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837'
assert TRIPLE=='arm64e-apple-ios27.0'
records=[json.loads((rec/f).read_text().strip().rstrip(',')) for f in ['bsd/DEVELOPMENT/bsd_init.o.json','iokit/DEVELOPMENT/IOPlatformExpert.cpo.json']]
def compile_file(f,extra=()):
    recipe=records[int(f.suffix=='.cpp')]
    args=recipe['arguments']
    dest=out/(f.stem+'.o')
    cmd=[]
    i=0
    while i<len(args):
        arg=args[i]
        if arg==recipe['file']: cmd.append(str(f))
        elif arg=='-o':
            cmd+=['-o',str(dest)]
            i+=1
        elif arg in ('-MF','-MT','-MQ','-MJ','--serialize-diagnostics'):i+=1
        elif arg=='-Xclang' and args[i+1].startswith('-W'):i+=1
        elif arg not in ('-MMD','-MD','-MP') and not arg.startswith('-W'):cmd.append(arg)
        i+=1
    assert str(f) in cmd and str(dest) in cmd and '-mkernel' in cmd
    for sub in ('.','ArmSmmu4K','AdrenoFirmware','AdrenoPM4','Native'):
        cmd+=['-I',str(src/sub)]
    cmd+=['-I',str(tree/'.cache/xnu-work/osfmk'),'-Os','-Wall','-Wextra','-Werror','-Wno-unused-parameter',
          '-Wno-c99-designator','-Wno-missing-designated-field-initializers','-Wno-reorder-init-list',
          '-Wno-deprecated-enum-enum-conversion','-Wno-unnecessary-virtual-specifier','-Wno-incompatible-sysroot']
    cmd+=['-Dnative_adreno_arm_display_watch=pong_gpu1_offscreen_native_adreno_arm_display_watch', '-Dnative_adreno_both_rings_fences=pong_gpu1_offscreen_native_adreno_both_rings_fences', '-Dnative_adreno_disarm_display_watch=pong_gpu1_offscreen_native_adreno_disarm_display_watch', '-Dnative_adreno_fences=pong_gpu1_offscreen_native_adreno_fences', '-Dnative_adreno_fences_detail=pong_gpu1_offscreen_native_adreno_fences_detail', '-Dnative_adreno_register_display_wake=pong_gpu1_offscreen_native_adreno_register_display_wake', '-Dnative_adreno_ring_done_lockfree=pong_gpu1_offscreen_native_adreno_ring_done_lockfree', '-Dnative_adreno_scanout_released=pong_gpu1_offscreen_native_adreno_scanout_released', '-Dnative_adreno_surface_fence=pong_gpu1_offscreen_native_adreno_surface_fence', '-Dnative_gpu_trace_enabled=pong_gpu1_offscreen_native_gpu_trace_enabled', '-Dnative_gpu_trace_record=pong_gpu1_offscreen_native_gpu_trace_record']
    cmd+=list(extra)
    run=subprocess.run(cmd,cwd=recipe['directory'],stderr=subprocess.PIPE)
    if run.returncode:
        print(f.name,run.stderr.decode(),flush=True)
        raise RuntimeError(f)
    check_object(dest.read_bytes(),dest.name)
    return dest
files=sorted([*src.rglob('*.cpp'),*src.rglob('*.c')])
assert len({f.stem for f in files})==len(files)
with ThreadPoolExecutor(max_workers=10) as pool:objects=list(pool.map(compile_file,files))
asm=['.section __DATA,__const']
pins=json.loads((fw/'pins.json').read_text())
for name,f,size in [('GmuFirmware','gmu_gen70000.bin',57272),('SqeFirmware','a730_sqe.fw',75924),('ZapMdt','a730_zap.mdt',4044),('ZapCode','a730_zap.b01',2236),('ZapSignature','a730_zap.b02',3896)]:
    file=fw/f
    assert file.stat().st_mode&0o777==0o600 and file.stat().st_size==size
    assert hashlib.sha256(file.read_bytes()).hexdigest()==pins[f]
    s='_PongAdreno'+name
    asm+=['.p2align 12',f'.globl {s}',s+':',f'.incbin "{file}"',f'{s}End:','.p2align 3',f'.globl {s}Bytes',s+'Bytes:',f'.quad {s}End-{s}']
(out/'Firmware.S').write_text('\n'.join(asm)+'\n')
subprocess.run(['xcrun','clang','-target',TRIPLE,'-c',out/'Firmware.S','-o',out/'Firmware.o'],check=True)
objects.append(out/'Firmware.o')
subprocess.run(['xcrun','clang','-target',TRIPLE,'-c',src/'PongGpuIO.S','-o',out/'PongGpuIO.o'],check=True)
objects.append(out/'PongGpuIO.o')
# The staged AGXAccelerator (UniXNU drivers/Adreno740/NativeAdrenoAccelerator.cpp) for the macOS Metal
# discovery, built as UniXNU scripts/build-adreno740-accelerator.py builds it for a 26C5035r fileset: the static initializer is
# taken out of __mod_init_func and exported (pongPublishMetal runs it once IOGraphicsFamily is loaded), and the three original
# IOAccelerator imports are bound to the collection (constructor and destructor through owned BTI stubs, metaclass as data).
import shutil, struct
ws=src.parent/'GpuWs'
abi=json.loads((ws/'ioaccelerator-base-abi-26C5035r.json').read_text())
assert (abi['kernelcache_sha256']=='d1003b5143ffd88439b4d45b6017f587171cfe6855660bed05370a2ea5db9fe9' and
        abi['base_class']=='IOAccelerator' and abi['instance_bytes']==136 and abi['virtual_entries']==272 and
        not abi['operational_overrides'] and int(abi['collection_slide'],16)==0x1f000000000)
def symbols(raw):
    at,out_=32,[]
    for _ in range(struct.unpack_from('<I',raw,16)[0]):
        cmd,size=struct.unpack_from('<II',raw,at)
        if cmd==2:
            sym,count,strings,_=struct.unpack_from('<4I',raw,at+8)
            for k in range(count):
                off,kind,_,_,_=struct.unpack_from('<IBBHQ',raw,sym+16*k)
                out_.append((raw[strings+off:raw.index(b'\0',strings+off)].decode(),kind))
        at+=size
    return out_
acc=compile_file(ws/'NativeAdrenoAccelerator.cpp',('-Wno-overloaded-virtual',))
init='__GLOBAL__sub_I_NativeAdrenoAccelerator.cpp'
base='13IOAccelerator'
bind={f'__ZN{base}C2EPK11OSMetaClass':int(abi['protected_compatible_constructor_aliases'][0],16),
      f'__ZN{base}D2Ev':int(abi['nondeleting_destructor'],16),
      f'__ZN{base}10gMetaClassE':int(abi['metaclass'],16)}
syms=symbols(acc.read_bytes())
undefined={n for n,k in syms if k==1 and base in n}
assert undefined and undefined<=set(bind),sorted(undefined)
assert any(n==init for n,_ in syms) and b'__mod_init_func' in acc.read_bytes()
objcopy=os.environ.get('LLVM_OBJCOPY') or shutil.which('llvm-objcopy')
assert objcopy,'llvm-objcopy'
late=out/'NativeAdrenoAccelerator.late.o'
subprocess.run([objcopy,'--remove-section=__DATA,__mod_init_func','--globalize-symbol='+init,acc,late],check=True)
late.chmod(0o600)
raw=late.read_bytes()
assert b'__mod_init_func' not in raw and any(n==init and k&1 for n,k in symbols(raw))
assert {n for n,k in symbols(raw) if k==1 and base in n}==undefined
check_object(raw,late.name)
objects.append(late)
slide=int(abi['collection_slide'],16)
code,data=['.text','.p2align 2'],[]
for n in sorted(undefined):
    a=bind[n]+slide
    if n.endswith('10gMetaClassE'):
        data+=['.globl '+n,f'.set {n}, {a:#x}']
    else:
        code+=['.globl '+n,n+':','  bti c',f'  b {n}.original']
        data+=[f'.globl {n}.original',f'.set {n}.original, {a:#x}']
for stem,lines in (('acc-bindings',code),('acc-addresses',data)):
    s_=out/(stem+'.S')
    s_.write_text('\n'.join(lines)+'\n')
    o_=out/(stem+'.o')
    subprocess.run(['xcrun','clang','-target',TRIPLE,'-c',s_,'-o',o_],check=True)
    o_.chmod(0o600)
    check_object(o_.read_bytes(),stem)
    objects.append(o_)
print('pong-gpu ws accelerator bound',len(undefined),'IOAccelerator imports')
adsp=src.parent/'Adsp'
for unit in sorted([*adsp.glob('*.c'),*adsp.glob('*.cpp')]):
    assert unit.stem not in {o.stem for o in objects}
    obj=compile_file(unit,('-I',str(adsp),))
    if unit.name=='Battery.cpp':
        init='__GLOBAL__sub_I_Battery.cpp'
        late=out/'Battery.late.o'
        assert b'__mod_init_func' in obj.read_bytes()
        subprocess.run([objcopy,'--remove-section=__DATA,__mod_init_func','--globalize-symbol='+init,obj,late],check=True)
        late.chmod(0o600)
        assert any(n==init and k&1 for n,k in symbols(late.read_bytes()))
        check_object(late.read_bytes(),late.name)
        obj=late
    objects.append(obj)
    print('pong-adsp compiled',obj.name,flush=True)
# The sensor DSP link: a second instance of the ADSP transport, off until kern.pong_slpi is written.
slpi=src.parent/'Slpi'
for unit in sorted([*slpi.glob('*.c'),*slpi.glob('*.cpp')]):
    assert unit.stem not in {o.stem for o in objects}
    objects.append(compile_file(unit,('-I',str(slpi),'-I',str(adsp))))
    print('pong-slpi compiled',unit.name,flush=True)
# The lights on the back. Their I2C core is the USB host role's, linked from there.
lights=src.parent/'Lights'
for unit in sorted([*lights.glob('*.c'),*lights.glob('*.cpp')]):
    assert unit.stem not in {o.stem for o in objects}
    objects.append(compile_file(unit,('-I',str(lights),'-I',str(src.parent/'Usb/Host'))))
    print('pong-lights compiled',unit.name,flush=True)
# System sleep (the power key as wake source) and the end of a shutdown.
sleep=src.parent/'Sleep'
for unit in sorted([*sleep.glob('*.c'),*sleep.glob('*.cpp')]):
    assert unit.stem not in {o.stem for o in objects}
    objects.append(compile_file(unit,('-I',str(sleep))))
    print('pong-sleep compiled',unit.name,flush=True)
# Classes that are registered late: VideoToolbox's door (Iris/PongVideoToolbox.cpp) when kern.pong_vt is set to 1 for the first time, and
# the word about the heat (PongThermalMac.cpp) and the SMC with its charge limit (Adsp/PongSmc.cpp) with the first reading.
for stem in ('PongVideoToolbox','PongThermalMac','PongSmc'):
    init=f'__GLOBAL__sub_I_{stem}.cpp'
    unit,late=out/f'{stem}.o',out/f'{stem}.late.o'
    assert unit in objects and unit.read_bytes().count(b'__mod_init_func')==1
    subprocess.run([objcopy,'--remove-section=__DATA,__mod_init_func','--globalize-symbol='+init,unit,late],check=True)
    late.chmod(0o600)
    assert any(n==init and k&1 for n,k in symbols(late.read_bytes()))
    check_object(late.read_bytes(),late.name)
    objects[objects.index(unit)]=late
for obj in objects:
    assert obj.stat().st_mode&0o077==0
    raw=obj.read_bytes()
    if obj.name=='NativeAdrenoPublish.o':continue
    assert b'__mod_init_func' not in raw and b'__init_offsets' not in raw,obj
arc=out/'libPongGpu.a'
arc.unlink(missing_ok=True)
subprocess.run(['xcrun','ar','rcs',arc,*objects],check=True)
arc.chmod(0o600)
print('pong-gpu build OK',len(objects),'objects',arc.stat().st_size,'bytes')
