from pathlib import Path
import sys,subprocess,json,struct,os,hashlib
os.umask(0o077)
tree=Path('/work/UniXNU/out-root/pong/macos-27.3-26C5035r/pong_macos/tree')
sys.path.insert(0,str(tree/'scripts'))
from kernel_target import TRIPLE,check_object
root=Path(__file__).resolve().parents[1]
src=root/'drivers/PongWifi'
out=tree/'build/pong-wifi'
out.mkdir(exist_ok=True,mode=0o700)
ath=out/'linux'
if not os.getenv('WIFI_CPP_ONLY'):
    subprocess.run(['python3','-IB',root/'scripts/build-pong-ath11k.py','--output-dir',ath,'--jobs','16'],check=True)
members=[Path(x) for x in (ath/'members').read_text().splitlines()]
for m in members:check_object(m.read_bytes(),m.name)
pins={
'amss.bin':'8cb5e63877c7cfdc5002a7d28bc5d7f7d20368183e6f93b12c977bfd0351c7b7',
'm3.bin':'d20460e104b85a7be9cdb5199c4d8b94a9787912e3f920acd845694d4d71f730',
'board-2.bin':'13b19b9d349f3f70e7e304f2220337f7b7ff00c48fd7d97383ca0c6f383b4f9c',
'regdb.bin':'e1b774b1feda4cab01f5a26089124059539fc31544ac34129dce45c8ff26d645'}
pack=bytearray(b'PWF2'+struct.pack('<I',len(pins))+bytes(40*len(pins)))
for i,(name,pin) in enumerate(pins.items()):
    f=Path('/wifi/radio')/name
    assert f.stat().st_mode&0o777==0o600
    data=f.read_bytes()
    assert hashlib.sha256(data).hexdigest()==pin
    if i==0:assert b'WLAN.HSP.1.1-04866.5-' in data
    if i==2:assert b'bus=pci,vendor=17cb,device=1103,subsystem-vendor=17cb,subsystem-device=0108,qmi-chip-id=18,qmi-board-id=255' in data
    pack+=bytes(-len(pack)%16384)
    struct.pack_into('<32sII',pack,8+i*40,name.encode(),len(pack),len(data))
    pack+=data
    print('PASS pinned',name,len(data))
(out/'radio.bin').write_bytes(pack)
(out/'Radio.S').write_text(f""".section __DATA,__pongwifi
.p2align 14
.globl _pong_wifi_firmware
_pong_wifi_firmware:
.incbin "{out}/radio.bin"
.globl _pong_wifi_firmware_end
_pong_wifi_firmware_end:
""")
subprocess.run(['xcrun','clang','-target',TRIPLE,'-c',out/'Radio.S','-o',out/'Radio.o'],check=True)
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
    cmd+=['-I','/wifi/legacy/include','-I','/wifi/legacy/src','-I',str(tree/'.cache/xnu-work/osfmk'),'-Os','-Wall','-Werror',
          '-Wno-c99-designator','-Wno-reorder-init-list','-Wno-missing-designated-field-initializers','-Wno-deprecated-declarations','-Wno-incompatible-sysroot','-Wno-unnecessary-virtual-specifier',
          '-Wno-deprecated-enum-enum-conversion']
    cmd+=list(extra)
    run=subprocess.run(cmd,cwd=recipe['directory'],stderr=subprocess.PIPE)
    if run.returncode:
        print(f.name,run.stderr.decode(),flush=True)
        raise RuntimeError(f)
    check_object(dest.read_bytes(),dest.name)
    return dest

sys.path.insert(0,str(root/'scripts'))
import pong_wifi_awdl as awdl
link=awdl.shared_files(Path('/wifi/legacy'))
objects=[compile_file(*awdl.board(link,out/'awdl')),compile_file(src/'Awdl.cpp',awdl.headers(link)),
         compile_file(src/'PongWifiPlatform.cpp'),compile_file(src/'ScanNet.cpp'),compile_file(src/'WifiControl.c'),compile_file(src/'BtTty.c'),compile_file(src/'BtIdentity.c'),compile_file(src/'Crypto.c'),compile_file(src/'Sae.cpp'),out/'Radio.o',*members]
ar=out/'libPongWifi.a'
ar.unlink(missing_ok=True)
subprocess.run(['llvm-ar','rcs',ar,*objects],check=True)
print('PASS libPongWifi',len(objects),'members',ar.stat().st_size)
