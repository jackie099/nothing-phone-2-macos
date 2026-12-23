#!/usr/bin/env python3
"""Offline release gate for the pong stage-2 RAM-only boot image. Exits 1 on any failed check.

Runs in the unixnu-xnu-toolchain:4 container with the build directory mounted at /work, Mu BaseTools (TianoCompress)
and llvm-objdump on PATH. /work/ref/Mu-pong.img is the image that RAM-booted on 2026-12-19 (header comparison).

Checks: boot.img header and size guards; gzip span + appended DTB; BootShim recompiled from the patched uefi-pong and
compared byte for byte, with the mailbox at FD_BASE+FD_SIZE-0x1000 (never 0xA70FF000); the FD equals the build and
its mailbox page is erased free space; the FV nested in the FD equals FVMAIN.Fv and its driver list passes the
allow/deny lists; the effective build defines; UniXNURamDiskDxe built with the same mailbox (flag and disassembly);
UNXNFAT1 geometry, every chunk inside the mailbox span, decoding = payload.img; the payload span inside the reserved
Kernel region for both plausible ABL load addresses; payload FAT contents; ADT CPU, GIC, identity and memory values.
"""
import hashlib
import json
import lzma
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

sys.path.insert(0, '/work/UniXNU/scripts')
from unixnu import ramdisk as codec  # noqa: E402
from unixnu.bootimg import compile_shim  # noqa: E402

OUT = Path('/work/UniXNU/out/pong/macos-27.3-26C5035r/pong_macos')
UEFI = Path('/work/uefi-pong')
BUILD = UEFI / 'Build/pongPkg/DEBUG_CLANGPDB'
FD_BASE, FD_SIZE = 0xA7100000, 0x300000
MAILBOX = FD_BASE + FD_SIZE - 0x1000
OLD_MAILBOX = 0xA70FF000
KERNEL_REGION = (0xA8000000, 0xA8000000 + 0x10000000)
LOADS = (0xA8000000, 0xA8080000)  # Android's kernel code start; Qualcomm reference ABL's base + 0x80000
MAX_IMAGE, MAX_PACKED = 50331648, 49283072  # board.toml [bootimg] guards
DENY = {'UFSDxe', 'SdccDxe', 'PartitionDxe', 'EmmcDxe', 'SdDxe', 'UsbMassStorageDxe', 'UsbMsdDxe', 'MassStorage',
        'UFPLoader', 'ufpdevicefw', 'PongBootMemoryDxe', 'NvmExpressDxe', 'AtaBusDxe', 'ScsiDisk'}
REQUIRE = {'UniXNURamDiskDxe', 'DarwinBoot', 'UniXNUDxe', 'UniXNU', 'Fat', 'DiskIoDxe', 'EnglishDxe', 'RamManagerDxe',
           'DxeCore', 'BdsDxe', 'DisplayDxe', 'GraphicsConsoleDxe'}
DEFINES = {'PONG_RAM_ONLY': '1', 'PONG_UNIXNU_RAMDISK': '1', 'PONG_INITRD_DISK_ENABLED': '0'}

failures = []


def check(cond, msg):
    print(('PASS ' if cond else 'FAIL ') + msg)
    if not cond:
        failures.append(msg)
    return bool(cond)


def sha(data):
    return hashlib.sha256(data).hexdigest()


# ---------- boot.img ----------
boot = (OUT / 'boot/boot.img').read_bytes()
ref = Path('/work/ref/Mu-pong.img').read_bytes()
fd = (BUILD / 'FV/SILICIUM_UEFI.fd').read_bytes()
dtb = (UEFI / 'Resources/DTBs/pong.dtb').read_bytes()
payload_img = (OUT / 'payload/payload.img').read_bytes()


def header(img):
    ks, rs, osv, hs = struct.unpack_from('<4I', img, 8)
    return dict(magic=img[:8], kernel_size=ks, ramdisk_size=rs, os_version=osv, header_size=hs,
                version=struct.unpack_from('<I', img, 40)[0], cmdline=img[44:44 + 1536].split(b'\0')[0],
                sig=struct.unpack_from('<I', img, 1580)[0])


h, r = header(boot), header(ref)
check(h['magic'] == b'ANDROID!' and h['version'] == 4, 'Android boot image, header v4')
for key in ('version', 'os_version', 'header_size', 'cmdline', 'ramdisk_size', 'sig'):
    check(h[key] == r[key], f'header {key} = {h[key]!r}, as in the image that RAM-booted on 2026-12-19')
check(len(boot) <= MAX_IMAGE, f'boot.img {len(boot)} bytes <= guard {MAX_IMAGE}')
check(len(boot) == 4096 + -(-h['kernel_size'] // 4096) * 4096 + 4096, 'layout: header page + kernel pages + v4 signature page, no ramdisk')

stream = zlib.decompressobj(16 + zlib.MAX_WBITS)
span = stream.decompress(boot[4096:4096 + h['kernel_size']])
check(stream.eof and stream.unused_data == dtb, f'kernel = gzip(span) + Resources/DTBs/pong.dtb (sha {sha(dtb)[:12]})')
rstream = zlib.decompressobj(16 + zlib.MAX_WBITS)
rstream.decompress(ref[4096:4096 + r['kernel_size']])
check(rstream.unused_data == dtb, 'the 2026-12-19 image appended the same DTB')

# ---------- BootShim ----------
with tempfile.TemporaryDirectory() as scratch:
    shim = compile_shim(UEFI, FD_BASE, FD_SIZE, True, Path(scratch))
# bootimg rewrites image_size (offset 0x10) to the whole span after compiling; compare everything else.
check(span[:0x10] + span[0x18:len(shim)] == shim[:0x10] + shim[0x18:],
      f'BootShim in the image = fresh compile of the patched BootShim.S ({len(shim)} bytes, image_size field aside)')
check(b'UNIXNU_RAMDISK_MAILBOX (FD_BASE + FD_SIZE - 0x1000)' in (UEFI / 'BootShim/BootShim.S').read_bytes(),
      'patched BootShim.S defines the mailbox as FD_BASE + FD_SIZE - 0x1000')
literals = {struct.unpack_from('<Q', shim, o)[0] for o in range(0, len(shim) - 7, 8)}
check(MAILBOX in literals and OLD_MAILBOX not in literals, f'shim literal pool holds mailbox {MAILBOX:#x}, not {OLD_MAILBOX:#x}')
check({0x315441464E584E55, 0x314B44524E584E55, FD_BASE} <= literals, 'shim holds the UNXNFAT1/UNXNRDK1 magics and FD_BASE')
# The shim makes no SMC calls: Gunyah's watchdog is armed by XNU (pong-ramlog.patch, pong-wdt), within Gunyah's u16-ms
# limit; r6's shim asked for 240 s, outside the interface (bite after ~32 s, during boot).
check(shim.count(bytes.fromhex('030000d4')) == 0 and not ({0x86000008, 0x86000005} & literals),
      'shim makes no SMC calls (watchdog armed in XNU, not in the shim)')
text_offset, image_size = struct.unpack_from('<QQ', span, 8)
check(span[56:60] == b'ARM\x64' and text_offset == FD_BASE, f'ARM64 header, text_offset {text_offset:#x} = FD_BASE')
check(image_size == len(span), f'image_size {image_size:#x} = shim + FD + payload')

# ---------- FD, mailbox page, nested FV ----------
check(span[len(shim):len(shim) + FD_SIZE] == fd, f'FD in the image = built SILICIUM_UEFI.fd (sha {sha(fd)[:12]})')
page = MAILBOX - FD_BASE
check(fd[page:page + 0x1000] == b'\xff' * 0x1000, f'mailbox page FD+{page:#x} is erased in the FD')


def fv_files(fv):
    assert fv[0x28:0x2C] == b'_FVH', 'no FV header'
    length = struct.unpack_from('<Q', fv, 0x20)[0]
    ext = struct.unpack_from('<H', fv, 0x34)[0]
    off = struct.unpack_from('<H', fv, 0x30)[0]
    if ext:
        off = ext + struct.unpack_from('<I', fv, ext + 16)[0]
    files, used_end = [], off
    while True:
        off = (off + 7) & ~7
        if off + 24 > length or fv[off:off + 24] == b'\xff' * 24:
            return files, used_end, length
        size = int.from_bytes(fv[off + 20:off + 23], 'little')
        hdr = 24
        if fv[off + 19] & 0x01:
            size, hdr = struct.unpack_from('<Q', fv, off + 24)[0], 32
        assert hdr <= size <= length - off, f'FFS file at {off:#x}: bad size {size:#x}'
        files.append((fv[off:off + 16], fv[off + 18], fv[off + hdr:off + size]))
        off += size
        used_end = off


def sections(data):
    off = 0
    while off + 4 <= len(data):
        off = (off + 3) & ~3
        if off + 4 > len(data):
            break
        size, kind = int.from_bytes(data[off:off + 3], 'little'), data[off + 3]
        hdr = 4
        if size == 0xFFFFFF:
            size, hdr = struct.unpack_from('<I', data, off + 4)[0], 8
        if size < hdr:
            break
        yield kind, data[off:off + size], hdr
        off += size


LZMA_GUID = uuid.UUID('EE4E5898-3914-4259-9D6E-DC7BD79403CF').bytes_le


def nested_fvs(files):
    for _, _, body in files:
        for kind, sec, hdr in sections(body):
            if kind == 0x02 and sec[hdr:hdr + 16] == LZMA_GUID:
                data_off = struct.unpack_from('<H', sec, hdr + 16)[0]
                inner = lzma.decompress(sec[data_off:], format=lzma.FORMAT_ALONE)
                for ikind, isec, ihdr in sections(inner):
                    if ikind == 0x17:
                        yield isec[ihdr:]
            elif kind == 0x17:
                yield sec[hdr:]


outer, outer_end, outer_len = fv_files(fd)
check(outer_len == FD_SIZE and outer_end <= page, f'FVMAIN_COMPACT spans the FD; files end at {outer_end:#x}, below the mailbox page')
check(fd[outer_end:] == b'\xff' * (FD_SIZE - outer_end),
      f'FD erased from {outer_end:#x} to its end: FV walkers stop at an erased header before the mailbox page')
inner = list(nested_fvs(outer))
fvmain = (BUILD / 'FV/FVMAIN.Fv').read_bytes()
check(len(inner) == 1 and inner[0][:len(fvmain)] == fvmain, 'the LZMA-compressed FV inside the FD = FVMAIN.Fv')
xref = {}
for line in (BUILD / 'FV/Guid.xref').read_text(errors='replace').splitlines():
    parts = line.split()
    if len(parts) >= 2 and re.fullmatch(r'[0-9A-Fa-f-]{36}', parts[0]):
        xref.setdefault(parts[0].upper(), parts[1])


def guid_text(raw):
    a, b, c = struct.unpack_from('<IHH', raw)
    return f'{a:08X}-{b:04X}-{c:04X}-{raw[8:10].hex().upper()}-{raw[10:16].hex().upper()}'


names = set()
for raw, kind, body in fv_files(inner[0] if inner else fvmain)[0] + outer:
    ui = [sec[hdr:].decode('utf-16-le').rstrip('\0') for k, sec, hdr in sections(body) if k == 0x15]
    names.add(ui[0] if ui else xref.get(guid_text(raw), guid_text(raw)))
check(not (names & DENY), f'no denied drivers/apps in the firmware ({len(names)} files; denied present: {sorted(names & DENY)})')
check(REQUIRE <= names, f'required drivers present (missing: {sorted(REQUIRE - names)})')

# UniXNU records the defines of the last firmware build (board + UNIXNU_FIRMWARE_DEFINES overrides) next to the FD.
effective = json.loads((BUILD / '.unixnu-defines.json').read_text())
for key, value in DEFINES.items():
    check(effective.get(key) == value, f'effective firmware define {key}={effective.get(key)!r} (want {value!r})')
check(effective.get('FD_BASE') == hex(FD_BASE) and effective.get('FD_SIZE') == hex(FD_SIZE), 'effective FD_BASE/FD_SIZE match the gate')

# ---------- UniXNURamDiskDxe mailbox ----------
makefiles = list((BUILD / 'AARCH64').rglob('UniXNURamDiskDxe/*akefile'))
flags = '\n'.join(m.read_text() for m in makefiles)  # GNUmakefile carries the CLANGPDB flags
WANT_FLAGS = [f'-DUNIXNU_RAMDISK_MAILBOX={FD_BASE:#x}+{FD_SIZE:#x}-0x1000',
              f'-DUNIXNU_RAMDISK_SOURCE_BASE={KERNEL_REGION[0]:#X}', f'-DUNIXNU_RAMDISK_SOURCE_LIMIT={KERNEL_REGION[1]:#X}',
              '-DUNIXNU_RAMDISK_EMBEDDED_ONLY']
missing = [f for f in WANT_FLAGS if f.lower().replace('0x', '') not in flags.lower().replace('0x', '')]
check(not missing, f'UniXNURamDiskDxe compiled with the mailbox, the Kernel region as source range, embedded-only (missing: {missing})')
efis = sorted((BUILD / 'AARCH64').rglob('UniXNURamDiskDxe.efi'))
check(len({e.read_bytes() for e in efis}) == 1, f'UniXNURamDiskDxe.efi: {len(efis)} build copies, identical')
asm = subprocess.run(['llvm-objdump', '-d', str(efis[0])], capture_output=True, text=True).stdout if efis else ''


def constants(listing):
    # Values built in registers by mov/movz/movn + movk sequences (llvm-objdump prints movz/movn as mov).
    regs, seen = {}, set()
    for line in listing.splitlines():
        m = re.search(r'\bmov\s+[xw](\d+), #(-?(?:0x[0-9a-f]+|\d+))\b', line)
        if m:
            regs[m[1]] = int(m[2], 0) & (1 << 64) - 1
            seen.add(regs[m[1]])
            continue
        m = re.search(r'\bmovk\s+[xw](\d+), #(0x[0-9a-f]+|\d+)(?:, lsl #(\d+))?', line)
        if m and m[1] in regs:
            shift = int(m[3] or 0)
            regs[m[1]] = regs[m[1]] & ~(0xFFFF << shift) | int(m[2], 0) << shift
            seen.add(regs[m[1]])
    return seen


built = constants(asm)
check(bool(asm) and any(MAILBOX <= v < MAILBOX + 24 for v in built) and not any(OLD_MAILBOX <= v < OLD_MAILBOX + 24 for v in built),
      f'driver code builds an address in the {MAILBOX:#x} mailbox and none in {OLD_MAILBOX:#x}')
driver = efis[0].read_bytes() if efis else b''
check(b'UNIXNURAMDISK: no valid embedded payload in the mailbox' in driver,
      'driver built embedded-only (no /chosen initrd fallback, no device tree needed)')
bds = list({p.read_bytes() for p in (BUILD / 'AARCH64').rglob('BdsDxe.efi')})  # OUTPUT/, DEBUG/ and top-level copies
check(len(bds) == 1 and b'Failed to Read EFI Application Section from %g' in bds[0]
      and b'Failed to Read EFI Application Section from %a' not in bds[0],
      'BdsDxe (all build copies identical) prints missing boot-app GUIDs with %g, not %a')

# ---------- PIL configuration ----------
# PILDxe loads every image in uefipil.cfg's [AUTO] list when it starts and calls a target panic when one fails (pong lists
# ABL, read from the abl partition: crash-dump mode on the first RAM boots). The RAM-only FD carries pong's file with an
# empty [AUTO] list.
PIL_CFG_GUID = uuid.UUID('21E9BDD9-6C3F-4F10-84A5-BBEC322741F1').bytes_le


def ini(text):
    sections_, current = {}, None
    for line in text.replace('\r', '').splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        m = re.fullmatch(r'\[([^\]]+)\]', line)
        if m:
            current = m[1]
            sections_.setdefault(current, [])
        else:
            sections_.setdefault(current, []).append(' '.join(line.split()))
    return sections_


pil_raw = [sec[hdr:] for raw, kind, body in fv_files(inner[0] if inner else fvmain)[0] + outer if raw == PIL_CFG_GUID
           for k, sec, hdr in sections(body) if k == 0x19]
pil_ref = ini((UEFI / 'Binaries/pong/RawFiles/uefipil.cfg').read_text())
pil_got = ini(pil_raw[0].decode()) if len(pil_raw) == 1 else {}
others = lambda cfg: {k: v for k, v in cfg.items() if k != 'AUTO'}
check(len(pil_raw) == 1 and pil_ref.get('AUTO') == ['ABL'] and pil_got.get('AUTO') == [] and others(pil_got) == others(pil_ref),
      f'uefipil.cfg in the FD: [AUTO] empty (pong\'s lists ABL), the other {len(others(pil_ref))} sections = pong\'s')

# ---------- UNXNFAT1 payload ----------
p0 = len(shim) + FD_SIZE
packed = span[p0:]
magic, size, chunk, count = struct.unpack_from('<8sQII', packed, 0)
check(magic == b'UNXNFAT1' and chunk == 1 << 20 and size == len(payload_img) and count == -(-size // chunk) and 1 <= count <= 1024,
      f'UNXNFAT1 right after the FD: {size} bytes in {count} chunks of 1 MiB')
table = [struct.unpack_from('<II', packed, 24 + 8 * i) for i in range(count)]
data_end = table[-1][0] + table[-1][1]
mbox_size = (data_end + 4095) & ~4095
check(table[0][0] >= 24 + 8 * count and all(n >= 8 for _, n in table)
      and all(a[0] + a[1] <= b[0] for a, b in zip(table, table[1:])),
      'chunk descriptors ordered, non-overlapping, after the table')
check(len(packed) == mbox_size and packed[data_end:] == bytes(mbox_size - data_end),
      f'payload region {len(packed):#x} = the span the shim records (last chunk end rounded to 4 KiB), zero padded')
check(mbox_size <= min(256 << 20, MAX_PACKED), f'payload {mbox_size:#x} within the driver limit and the board guard')
for load in LOADS:
    check(KERNEL_REGION[0] <= load and load + len(span) <= KERNEL_REGION[1],
          f'loaded at {load:#x}: image {load:#x}-{load + len(span):#x}, payload from {load + p0:#x}, inside the reserved Kernel region')
with tempfile.TemporaryDirectory(dir='/work/UniXNU/out') as scratch:
    src, dst = Path(scratch) / 'packed', Path(scratch) / 'decoded'
    src.write_bytes(packed[:mbox_size])
    codec.decode(src, dst, Path('/work/UniXNU'))
    check(dst.read_bytes() == payload_img, 'decoding all chunks reproduces payload.img byte for byte')

# ---------- payload FAT ----------
env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
image = OUT / 'payload/payload.img'
listing = subprocess.run(['mdir', '-/', '-b', '-i', str(image), '::'], capture_output=True, text=True, env=env).stdout.split()
check(sorted(listing) == sorted(['::/EFI/', '::/EFI/UniXNU/', '::/EFI/UniXNU/Payloads/', '::/EFI/UniXNU/unixnu.toml',
                                 '::/EFI/UniXNU/Payloads/kernel.macho', '::/EFI/UniXNU/Payloads/kernel.macho.adt',
                                 '::/EFI/UniXNU/Payloads/kernel.macho.trustcache', '::/EFI/UniXNU/Payloads/scratch-data.img']),
      'payload FAT holds unixnu.toml, kernel.macho , ADT, trust bundle and md0 only')
with tempfile.TemporaryDirectory() as scratch:
    for name in ('unixnu.toml', 'Payloads/kernel.macho', 'Payloads/kernel.macho.adt', 'Payloads/kernel.macho.trustcache', 'Payloads/scratch-data.img'):
        subprocess.run(['mcopy', '-n', '-i', str(image), f'::/EFI/UniXNU/{name}', f'{scratch}/{Path(name).name}'], check=True, env=env)
    config = Path(scratch, 'unixnu.toml').read_text()
    kc = Path(scratch, 'kernel.macho').read_bytes()
    adt = Path(scratch, 'kernel.macho.adt').read_bytes()
    tc = Path(scratch, 'kernel.macho.trustcache').read_bytes()
    disk = Path(scratch, 'scratch-data.img').read_bytes()
    report = json.loads((OUT / 'payload/payload.json').read_text())
    check(sha(tc) == '49d865eb57509ca2a2bf65014cbe7e1930522c2371e1bd2320ef3dc18c8cdc58', 'restore v2 bundle pin')
    check(sha(disk) == report['data_ramdisk_sha256'] and (disk[:8] == b'DBRDISK1' or disk[1024:1026] == b'H+')
          and len(disk) <= 256 << 20, 'md0 image equals build input')
check(kc == (OUT / 'kernel/kernel.macho').read_bytes(), f'kernel.macho in the FAT = the prelinked kernel (sha {sha(kc)[:12]})')
check(config.count('type = "xnu"') == 1 and 'install' not in config and config.count('initrd = "Payloads/scratch-data.img"') == 1
      and not any(s in config for s in ('native-ufs', 'data-persist', 'data-reset', 'userdata')),
      'unixnu.toml: one RAM-root entry without persistent Data or install')
args_line = next((l for l in config.splitlines() if l.strip().startswith('args')), '')
check([a for a in args_line.split('"')[1].split() if a.startswith(('rd=', 'rootdev='))] == ['rd=md0'], 'only rd=md0')
want = ['pong-ramoops=0x85200000', 'pong-wdt=', 'pong-quiet=', 'pong-panic-reset=', 'pong-dload-off=1', 'debug=0x144']
check(all(w in args_line for w in want) and 'debug=0x14e' not in args_line,
      'kernel args: pong-ramoops, pong-wdt, pong-quiet, pong-panic-reset, pong-dload-off (unattended loop) and debug=0x144')
check(all(s in kc for s in (b'_pong_ramlog_init', b'_pong_panic_reset', b'pong-ramoops', b'pong-panic-reset', b'pong-dload-off',
                           b'pong-quiet', b'SYSTEM_RESET2 warm', b'pong-systrace', b'pong_systrace_log', b'published in the commpage',
                           b'pong AES registered IOAESAccelerator', b'NativeAES',
                           b'image4 kernel v2 complete', b'PONG step %u GCC before MMIO')),
      'kernel built with pong-ramlog.patch r8+ (symbols and boot-arg names present)')
# IIG dispatch: every generated _Dispatch must authenticate with the discriminator it signed with (r5 panicked in
# IOService::_Dispatch: signed IA 0xa2a5 as a member-function pointer, authenticated 0xbcad as a C function pointer).
import subprocess
iig = subprocess.run([sys.executable, str(Path(__file__).with_name('check-iig-dispatch.py')), str(OUT / 'kernel/kernel.macho')],
                     capture_output=True, text=True)
check(iig.returncode == 0 and 'mismatches 0' in iig.stdout,
      'IIG dispatch: 0 PAC discriminator mismatches in kernel.macho (' + ' '.join(iig.stdout.split()[-12:]) + ')')

fstool = shutil.which('fsck.fat') or shutil.which('fsck.vfat')
if fstool:  # not in unixnu-xnu-toolchain:4; the wrapper runs it on the host
    check(subprocess.run([fstool, '-n', str(image)], capture_output=True).returncode == 0, 'fsck.fat -n reports a clean FAT')
else:
    print('NOTE fsck.fat is not in this container: run it on the host (the gate output says so)')

# ---------- ADT ----------


def adt_parse(data, off=0):
    nprops, nchild = struct.unpack_from('<II', data, off)
    off += 8
    props = {}
    for _ in range(nprops):
        key = data[off:off + 32].split(b'\0')[0].decode()
        length = struct.unpack_from('<I', data, off + 32)[0] & 0x7fffffff
        props[key] = data[off + 36:off + 36 + length]
        off += 36 + ((length + 3) & ~3)
    kids = []
    for _ in range(nchild):
        kid, off = adt_parse(data, off)
        kids.append(kid)
    return (props, kids), off


root, end = adt_parse(adt)
check(end == len(adt), f'ADT parses completely ({len(adt)} bytes)')


def node(tree, path):
    for part in path.strip('/').split('/'):
        tree = next(k for k in tree[1] if k[0].get('name', b'').split(b'\0')[0].decode() == part)
    return tree[0]


chosen = node(root, 'chosen')
mm = node(root, 'chosen/memory-map')
check(mm.get('RAMDisk') == bytes(16) and mm.get('TrustCache') == bytes(16)
      and 'PackedRAMDisk' not in mm and chosen.get('ephemeral-storage') == struct.pack('<I', 1)
      and not {'root-matching', 'boot-uuid', 'apfs-preboot-uuid'}.intersection(chosen), 'dense md0 and trust handoff')
u64 = lambda v: struct.unpack('<Q', v)[0]  # noqa: E731
check(struct.unpack('<I', chosen['chip-id'])[0] == 0x6050, 'chosen/chip-id 0x6050')
check(len(chosen['unique-chip-id']) == 8 and any(chosen['unique-chip-id']), 'chosen/unique-chip-id present and nonzero (value not printed)')
check(u64(chosen['dram-base']) == 0x80000000 and u64(chosen['dram-size']) == 0x80000000, 'dram-base 0x80000000, dram-size 2 GiB (sheng layout)')
check(u64(chosen['darwinboot-memory-size']) == 0x100000000, 'darwinboot-memory-size 4 GiB')
cpus = node(root, 'cpus')
cpu_nodes = [node(root, f'cpus/cpu{i}') for i in range(8)]
check([struct.unpack('<I', c['reg'])[0] for c in cpu_nodes] == [i << 8 for i in range(8)], 'cpu0-cpu7 reg = MPIDR 0x000-0x700')
check([c['state'].rstrip(b'\0') for c in cpu_nodes] == [b'running'] + [b'waiting'] * 7, 'cpu0 running, cpu1-7 waiting')
intc = node(root, 'arm-io/intc')
check(struct.unpack('<4Q', intc['reg']) == (0x100000, 0x10000, 0x180000, 0x200000) and
      int.from_bytes(intc['redistributor-stride'], 'little') == 0x40000 and
      struct.unpack('<3Q', node(root, 'arm-io')['ranges']) == (0, 0x17000000, 0x1000000),
      'GICv3: distributor 0x17100000, redistributors 0x17180000 + 8 x 0x40000')

print(f'boot.img sha256 {sha(boot)}')
print('RESULT', 'PASS' if not failures else f'FAIL ({len(failures)} checks)')
sys.exit(1 if failures else 0)
