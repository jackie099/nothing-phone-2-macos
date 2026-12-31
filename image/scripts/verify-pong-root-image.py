#!/usr/bin/env python3
"""Offline release gate for the pong whole-pmos image with gated Data. Exits 1 on any failed check.

Runs in the unixnu-xnu-toolchain:4 container with the build directory mounted at /work, Mu BaseTools (TianoCompress)
and llvm-objdump on PATH. /work/ref/Mu-pong.img is the image that RAM-booted on 2026-12-19 (header comparison).

Checks: boot.img header and size guards; gzip span + appended DTB; BootShim recompiled from the patched uefi-pong and
compared byte for byte, with the mailbox at FD_BASE+FD_SIZE-0x1000 (never 0xA70FF000); the FD equals the build and
its mailbox page is erased free space; the FV nested in the FD equals FVMAIN.Fv and its driver list passes the
allow/deny lists; the effective build defines; UniXNURamDiskDxe built with the same mailbox (flag and disassembly);
UNXNFAT1 geometry, every chunk inside the mailbox span, decoding = payload.img; the payload span inside the reserved
Kernel region for both plausible ABL load addresses; payload FAT contents; ADT CPU, GIC, identity and memory values.

pong-size (2026-12-20): the payload is packed as Brotli chunk frames (UNXNBRT1 + length + CRC32 + BaseTools
BrotliCompress output). The gate checks every frame header, decodes them with BaseTools BrotliCompress and, when a C
compiler is present, with the driver's own BrotliChunk.c (Test/brotli-chunk-test.c); checks the driver was built
with UNIXNU_RAMDISK_BROTLI and the brotli library, and that encoder and firmware use the same brotli sources. Paths
default to the main tree; PONG_GATE_UNIXNU, PONG_GATE_OUT_ROOT, PONG_GATE_UEFI and PONG_GATE_RUNTIME select a copy.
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
import tomllib
import runpy
import uuid
import zlib
from pathlib import Path

UNIXNU = Path(os.environ.get('PONG_GATE_UNIXNU', '/work/UniXNU'))
OUT_ROOT = Path(os.environ.get('PONG_GATE_OUT_ROOT', str(UNIXNU / 'out-root')))
sys.path.insert(0, str(UNIXNU / 'scripts'))
from unixnu import ramdisk as codec  # noqa: E402
from unixnu.bootimg import compile_shim  # noqa: E402
from unixnu.runtime import seed_uuid

RUNTIME = Path(os.environ.get('PONG_GATE_RUNTIME', '/work/pong-volatile'))

# Root variant gate (copy of verify-pong-image.py): out-root tree, read-only UFS root, no md0.
OUT = OUT_ROOT / 'pong/macos-27.3-26C5035r/pong_macos'
UEFI = Path(os.environ.get('PONG_GATE_UEFI', '/work/uefi-pong'))
FEED = (OUT_ROOT / 'feeds/mu_basecore-8f10084c').resolve()  # the Mu basecore the firmware and BaseTools come from
BUILD = UEFI / 'Build/pongPkg/DEBUG_CLANGPDB'
FD_BASE, FD_SIZE = 0xA7100000, 0x300000
MAILBOX = FD_BASE + FD_SIZE - 0x1000
OLD_MAILBOX = 0xA70FF000
KERNEL_REGION = (0xA8000000, 0xA8000000 + 0x10000000)
LOADS = (0xA8000000, 0xA8080000)  # Android's kernel code start; Qualcomm reference ABL's base + 0x80000
# board.toml [bootimg] guards = the largest images ABL has loaded and booted to userspace (pong-size, 2026-12-20):
# boot.img 54,628,352 (root2j; boot v4 has a 4 KiB signature page), runtime span 56,619,344 = shim 0x150 + FD 3 MiB +
# payload region 53,473,280 (root2e-root2k). ABL's real limit is unknown (fastboot max-download-size 805,306,368;
# the firmware's Kernel region and UniXNURamDiskDxe allow 256 MiB). Brotli chunks leave ~13.9 MB of that envelope free (firmware/README.md).
MAX_IMAGE, MAX_PACKED = 58720256, 57565184
MAX_SPAN = 60711248
BROTLI_MAGIC, BROTLI_SCRATCH_LIMIT = b'UNXNBRT1', 8 << 20  # BrotliChunk.h
BROTLI_REVISION = 'e230f474b87134e8c6c85b630084c612057f253e'  # brotli submodule of both BaseTools and MdeModulePkg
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


def git_head(tree):
    result = subprocess.run(['git', '-C', str(tree), 'rev-parse', 'HEAD'], capture_output=True, text=True)
    return result.stdout.strip() if result.returncode == 0 else None


def git_clean(tree):
    result = subprocess.run(['git', '-C', str(tree), 'status', '--porcelain', '--untracked-files=no'], capture_output=True, text=True)
    return result.returncode == 0 and not result.stdout.strip()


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
check(image_size <= MAX_SPAN, f'runtime span {image_size} <= guard {MAX_SPAN}')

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
check(outer_len == FD_SIZE and ((outer_end + 7) & ~7) + 24 <= page,
      f'FVMAIN_COMPACT spans the FD; files end at {outer_end:#x}, an erased FFS header still fits below the mailbox page')
check(fd[outer_end:] == b'\xff' * (FD_SIZE - outer_end),
      f'FD erased from {outer_end:#x} to its end: FV walkers stop at an erased header before the mailbox page')
inner = list(nested_fvs(outer))
fvmain = (BUILD / 'FV/FVMAIN.Fv').read_bytes()
check(len(inner) == 1 and inner[0][:len(fvmain)] == fvmain and struct.unpack_from('<Q', inner[0], 0x20)[0] == len(fvmain),
      'the LZMA-compressed FV inside the FD = FVMAIN.Fv (whole FV length)')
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
              '-DUNIXNU_RAMDISK_EMBEDDED_ONLY', '-DUNIXNU_RAMDISK_BROTLI']
missing = [f for f in WANT_FLAGS if f.lower().replace('0x', '') not in flags.lower().replace('0x', '')]
check(not missing, f'UniXNURamDiskDxe compiled with the mailbox, the Kernel region as source range, embedded-only, Brotli (missing: {missing})')
check('BrotliCustomDecompressLib' in flags and 'DxeExtractGuidedSectionLib' in flags
      and 'PrePiExtractGuidedSectionLib' not in flags,
      'UniXNURamDiskDxe links BrotliCustomDecompressLib with the DXE ExtractGuidedSectionLib (not the PrePi one)')
efis = sorted((BUILD / 'AARCH64').rglob('UniXNURamDiskDxe.efi'))
check(len({e.read_bytes() for e in efis}) == 1, f'UniXNURamDiskDxe.efi: {len(efis)} build copies, identical')
# The driver the FD actually carries: exactly one FFS file with its GUID in the nested FV, whose PE32 section is the
# checked build product (DXE drivers in a compressed FV are not rebased).
RAMDISK_GUID = uuid.UUID('75CA63AD-FBAE-4A06-92A0-F937C671251D').bytes_le
ramdisk_ffs = [body for raw, kind, body in (fv_files(inner[0])[0] if inner else []) + outer if raw == RAMDISK_GUID]
ramdisk_pe = [sec[hdr:] for k, sec, hdr in sections(ramdisk_ffs[0]) if k in (0x10, 0x12)] if len(ramdisk_ffs) == 1 else []
check(len(ramdisk_ffs) == 1 and len(ramdisk_pe) == 1 and efis and ramdisk_pe[0] == efis[0].read_bytes(),
      f'UniXNURamDiskDxe in the FD (one FFS file, {len(ramdisk_pe[0]) if ramdisk_pe else 0} byte PE32) = the checked build product')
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
driver = ramdisk_pe[0] if ramdisk_pe else b''  # the copy inside the FD
check(b'UNIXNURAMDISK: no valid embedded payload in the mailbox' in driver,
      'driver built embedded-only (no /chosen initrd fallback, no device tree needed)')
check(b'brotli+crc32' in driver and b'built without UNIXNU_RAMDISK_BROTLI' not in driver and b'timedownlifeleftback' in driver,
      'driver decodes Brotli chunks: refusal path compiled out, brotli static dictionary linked')
# Encoder round trip (BaseTools BrotliCompress) and firmware decoder (BrotliCustomDecompressLib) build the same brotli.
brotli_trees = [FEED / 'BaseTools/Source/C/BrotliCompress/brotli', FEED / 'MdeModulePkg/Library/BrotliCustomDecompressLib/brotli']
revisions = [git_head(t) for t in brotli_trees] if all(t.is_dir() for t in brotli_trees) else []
check(revisions == [BROTLI_REVISION] * 2, f'brotli at {BROTLI_REVISION[:7]} for BaseTools and the firmware library ({revisions})')
def source_set(tree):
    # Tracked files only: the BaseTools copy also holds its build's objects and dependency files.
    listed = subprocess.run(['git', '-C', str(tree), 'ls-files', '-z', '--', 'c/common', 'c/dec', 'c/include'],
                            capture_output=True, text=True)
    names = [n for n in listed.stdout.split('\0') if n] if listed.returncode == 0 else []
    return {n: (tree / n).read_bytes() for n in names} if names else None


sources = [source_set(t) for t in brotli_trees] if revisions else [None, None]
same = sources[0] is not None and sources[0] == sources[1] and all(git_clean(t) for t in brotli_trees)
check(same, f'brotli c/common, c/dec and c/include ({len(sources[0] or {})} tracked files) identical in the two trees, '
      'both clean at their commit')
decode_h = (brotli_trees[1] / 'c/include/brotli/decode.h').read_text() if revisions else ''
check(all(re.search(p, decode_h) for p in (
          r'BrotliDecoderState\* BrotliDecoderCreateInstance\(\s*brotli_alloc_func alloc_func, brotli_free_func free_func, void\* opaque\);',
          r'void BrotliDecoderDestroyInstance\(BrotliDecoderState\* state\);',
          r'BrotliDecoderResult BrotliDecoderDecompressStream\(\s*BrotliDecoderState\* state, size_t\* available_in, const uint8_t\*\* next_in,'
          r'\s*size_t\* available_out, uint8_t\*\* next_out, size_t\* total_out\);',
          r'BROTLI_DECODER_RESULT_ERROR = 0,', r'BROTLI_DECODER_RESULT_SUCCESS = 1,')),
      'decode.h prototypes = the declarations BrotliChunk.c uses')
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
starts = [24 + 8 * count] + [(o + n + 7) & ~7 for o, n in table[:-1]]
check(all(o == want for (o, _), want in zip(table, starts))
      and all(not any(packed[o + n:want]) for (o, n), want in zip(table, starts[1:] + [(data_end + 7) & ~7])),
      'chunks packed exactly as ramdisk.py writes them: each at the previous end rounded to 8, zero padding')
check(len(packed) == mbox_size and packed[data_end:] == bytes(mbox_size - data_end),
      f'payload region {len(packed):#x} = the span the shim records (last chunk end rounded to 4 KiB), zero padded')
check(mbox_size <= min(256 << 20, MAX_PACKED), f'payload {mbox_size:#x} within the driver limit and the board guard')
for load in LOADS:
    check(KERNEL_REGION[0] <= load and load + len(span) <= KERNEL_REGION[1],
          f'loaded at {load:#x}: image {load:#x}-{load + len(span):#x}, payload from {load + p0:#x}, inside the reserved Kernel region')
frames = [packed[o:o + n] for o, n in table]
expect = [min(chunk, size - i * chunk) for i in range(count)]
headers = [(struct.unpack_from('<8sIIQQ', f) if len(f) > 32 else None) for f in frames]
check(all(hd and hd[0] == BROTLI_MAGIC and hd[1] == e == hd[3] and 0 < hd[4] <= BROTLI_SCRATCH_LIMIT
          for hd, e in zip(headers, expect)),
      f'all {count} chunks are Brotli frames: magic, decoded length (frame and BrotliCompress header), scratch <= 8 MiB')
check(all(hd and hd[2] == zlib.crc32(payload_img[i * chunk:i * chunk + e]) for i, (hd, e) in enumerate(zip(headers, expect))),
      'every frame CRC32 = CRC32 of its payload.img chunk')
with tempfile.TemporaryDirectory(dir=OUT_ROOT) as scratch:
    src, dst = Path(scratch) / 'packed', Path(scratch) / 'decoded'
    src.write_bytes(packed[:mbox_size])
    codec.decode(src, dst, UNIXNU)
    check(dst.read_bytes() == payload_img, 'decoding all chunks (BaseTools BrotliCompress, CRC32) reproduces payload.img byte for byte')
    tool = codec.basetool('BrotliCompress', UNIXNU)
    print(f'NOTE BaseTools decoder {tool} (sha256 {sha(tool.read_bytes())[:16]})')
    # The driver's decoder itself (BrotliChunk.c and the firmware's brotli sources) on every final chunk. Mandatory:
    # it is the only check that each frame's recorded scratch is enough for the driver's arena.
    driver_dir = UNIXNU / 'package/UniXNUPkg/Driver/UniXNURamDiskDxe'
    cc = shutil.which('cc') or shutil.which('gcc') or shutil.which('clang')
    lib = brotli_trees[1] / 'c'
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    sanitizers = False
    if cc:
        probe_src = Path(scratch) / 'probe.c'
        probe_src.write_text('int main(void) { return 0; }\n')
        probe = subprocess.run([cc, *sanitize, str(probe_src), '-o', f'{scratch}/probe'], capture_output=True, text=True)
        sanitizers = probe.returncode == 0 and subprocess.run([f'{scratch}/probe']).returncode == 0
    print(f'NOTE driver-decoder test: compiler {cc}, ' + ('ASan + UBSan, no recovery' if sanitizers else 'NO sanitizers available'))
    build_test = subprocess.run(
        [cc, '-O1', '-g', *(sanitize if sanitizers else []), '-DUNIXNU_RAMDISK_BROTLI', f'-I{driver_dir}/Test/include',
         f'-I{driver_dir}', f'-I{lib}/include', str(driver_dir / 'BrotliChunk.c'), str(driver_dir / 'Test/brotli-chunk-test.c'),
         *map(str, sorted(lib.glob('common/*.c')) + sorted(lib.glob('dec/*.c'))), '-o', f'{scratch}/brotli-chunk-test'],
        capture_output=True, text=True) if cc and revisions else None
    check(build_test is not None and build_test.returncode == 0,
          'driver-decoder test builds (BrotliChunk.c + MdeModulePkg brotli sources)'
          + (f': {build_test.stderr[-400:]}' if build_test is not None and build_test.returncode else ''))
    test_env = dict(os.environ, ASAN_OPTIONS='detect_leaks=0:exitcode=99', UBSAN_OPTIONS='halt_on_error=1:exitcode=98')
    (Path(scratch) / 'payload.img').write_bytes(payload_img)
    if build_test is not None and build_test.returncode == 0:
        run = subprocess.run([f'{scratch}/brotli-chunk-test', str(src), f'{scratch}/payload.img', '400'],
                             capture_output=True, text=True, env=test_env)
        for line in run.stdout.strip().splitlines():
            print(f'NOTE   {line}')
        check(run.returncode == 0,
              f'driver decoder decodes every chunk = payload.img with its frame\'s scratch, rejects/survives 400 corrupt frames'
              + (f' (rc {run.returncode}: {run.stderr[-400:]})' if run.returncode else ''))
        # Negative case: a frame whose stream and CRC32 are intact but whose scratch field is too small.
        bad = bytearray(packed[:mbox_size])
        struct.pack_into('<Q', bad, table[0][0] + 24, 1)
        (Path(scratch) / 'bad-scratch').write_bytes(bad)
        neg = subprocess.run([f'{scratch}/brotli-chunk-test', f'{scratch}/bad-scratch', f'{scratch}/payload.img', '0'],
                             capture_output=True, text=True, env=test_env)
        check(neg.returncode == 1 and 'chunk 0: decode or comparison failed' in neg.stderr,
              f'negative case: chunk 0 with scratch field 1 fails the driver-decoder test (rc {neg.returncode})')

# ---------- payload FAT ----------
env = dict(os.environ, MTOOLS_SKIP_CHECK='1')
image = OUT / 'payload/payload.img'
listing = subprocess.run(['mdir', '-/', '-b', '-i', str(image), '::'], capture_output=True, text=True, env=env).stdout.split()
check(sorted(listing) == sorted(['::/EFI/', '::/EFI/UniXNU/', '::/EFI/UniXNU/Payloads/', '::/EFI/UniXNU/unixnu.toml',
                                 '::/EFI/UniXNU/Payloads/kernel.macho', '::/EFI/UniXNU/Payloads/kernel.macho.adt',
                                 '::/EFI/UniXNU/Payloads/kernel.macho.trustcache', '::/EFI/UniXNU/Payloads/kernel.macho.vroot',
                                 '::/EFI/UniXNU/Payloads/kernel.macho.gpuaddon', '::/EFI/UniXNU/Payloads/scratch-data.img']),
      'payload FAT holds the kernel, ADT, config, owner trust, root policies, addon and packed Data')
with tempfile.TemporaryDirectory() as scratch:
    for name in ('unixnu.toml', 'Payloads/kernel.macho', 'Payloads/kernel.macho.adt', 'Payloads/kernel.macho.trustcache', 'Payloads/kernel.macho.vroot',
                 'Payloads/kernel.macho.gpuaddon', 'Payloads/scratch-data.img'):
        subprocess.run(['mcopy', '-n', '-i', str(image), f'::/EFI/UniXNU/{name}', f'{scratch}/{Path(name).name}'], check=True, env=env)
    config = Path(scratch, 'unixnu.toml').read_text()
    kc = Path(scratch, 'kernel.macho').read_bytes()
    adt = Path(scratch, 'kernel.macho.adt').read_bytes()
    tc = Path(scratch, 'kernel.macho.trustcache').read_bytes()
    vroot = Path(scratch, 'kernel.macho.vroot').read_bytes()
    report = json.loads((OUT / 'payload/payload.json').read_text())
    seed = Path(scratch, 'scratch-data.img')
    addon = Path(scratch, 'kernel.macho.gpuaddon')
    for path, original, field in [(seed, 'data.dbr', 'data_ramdisk'), (addon, 'boot-shims.bin', 'gpu_addon'),
                                  (Path(scratch, 'kernel.macho.trustcache'), 'owner-trust.bundle', 'trust_cache')]:
        check(sha(path.read_bytes()) == sha((RUNTIME / original).read_bytes()) == report[field + '_sha256'],
              f'{original} matches the Mac input and payload report')
    with seed.open('rb') as f:
        check(struct.unpack('<8sIIQ', f.read(24)) == (b'DBRDISK1', 1, 4096, 2048 << 20),
              'fallback RAM Data 2048 MiB uses the sparse disk')
        import importlib.util
        spec = importlib.util.spec_from_file_location('packed', UNIXNU / 'drivers/DarwinBoot/Test/packed_ramdisk.py')
        pr = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(pr)
        logical, extents = pr.regions(seed.read_bytes())
        nx = extents[0][1]
        check(logical == 2048 << 20 and logical <= 2 << 30 and extents[0][0] == 0 and
              struct.unpack_from('<4sIQ', nx, 32) == (b'NXSB', 4096, logical // 4096) and
              nx[72:88] == uuid.UUID('00000000-0000-0000-0000-000000000000').bytes and
              sha(seed.read_bytes()) == '7c1c4fd6cbd9e1c3449313b6a82fec59db348ead1f6d99d6c1a29455834e36c4',
              'Data DBR, APFS size, container UUID and fsck-verified packed input')
    identity = seed_uuid(OUT / 'tree', seed)
    check(identity == (RUNTIME / 'data.uuid').read_text().strip() and identity.encode() in kc
          and f'CONFIG_XNU_OWNER_DATA_VOLUME_UUID="{identity}"' in (OUT / '.config').read_text().splitlines()
          and f'#define XNU_OWNER_DATA_VOLUME_UUID "{identity}"' in
              (OUT / 'tree/build/xnu/owner-data-volume.h').read_text().splitlines(),
          'Data UUID matches Mac, compiled configuration, header and kernel')
    check(all(s in kc for s in (b'PONG expected only PackedRAMDisk', b'SourceStorage: Data disk started',
                               b'owner Data: apfs_boot_util shim stage', b'/private/var/ngpu/bootshim')),
          'kernel contains packed Data startup and the owner boot shim mount')
    check(all(s in kc for s in (b'pong-count: v2 t=%u ms', b'pong_health', b'half the pong-wdt span: boot counters',
                                b'10 s before the pong-wdt deadline: boot counters', b'pong-lines: %s matches %u')),
          'kernel contains the measurement-run counters (pong-bootcount.patch) and kern.pong_health')
    scripts = UNIXNU / 'scripts'
    files = runpy.run_path(str(scripts / 'addon-add-dir.py'))['read'](addon)
    check([f[:2] for f in files[:10]] == [('bootshim/apfs_boot_util', 0o755), ('bin/pong-health', 0o755),
                                     ('bin/unixnu-absentd', 0o755), ('GPUBundles/NativeAdrenoMetal.bundle/Contents/Info.plist', 0o644), ('GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/NativeAdrenoMetal', 0o755), ('GPUBundles/NativeAdrenoMetal.bundle/Contents/MacOS/libvulkan_freedreno.dylib', 0o755), ('GPUBundles/NativeAdrenoMetal.bundle/Contents/Resources/gpu-build.json', 0o644), ('GPUBundles/NativeAdrenoMetal.bundle/Contents/_CodeSignature/CodeResources', 0o644), ('GPUBundles/NativeAdrenoMetal.publish', 0o644), ('bin/pong-gpu-oracle', 0o755)],
          'legacy install = 3 boot helpers + signed Metal bundle and oracle only, no LaunchDaemon')
    check([sha(x[2]) for x in files[:10]]==['15eb68734e980b546e90aca3c5a3bcb6acdf4041d2cf592059c8c0213c3a1b96', 'dce5a2c85e92b1ae040c7aaf5b71baa0dc6d90affe828313bbad78b80a0f6814', 'd6b664919cddf836455dfc56d460471c07b55ad127e721b563c618573d0c880d', '9c82e6993248b2beefac06dcc490290b32a332e1c3b4fbbdaf0baf06e83f1298', 'b1f5f7e414037e464fa3b26098066dc4cba883fdce45f995dac5364947327f29', 'e3d38dd74245c90cc316e998515ee78bea6159cd415080ad461378397c9c9848', '448d7972a7ad7e017861b81c77d99dca37d0197e6baf0f59a1ea0bd49beb8c92', '546cf486e55fcdcefc71f54fc7d3de88acbbb3c12003fe338294d81e9c744afa', '4355a46b19d348dc2f57c046f8ef63d4538ebb936000f3c9ee954a27460dd865', 'cf8a7f1bf6afbf8a0e7dafd6828551448df088302765dd33d63a9b830c693e2f'],
          'GPU1 signed Metal diagnostic and 3 unchanged boot helpers')
    blob = addon.read_bytes()
    layout = [[24, 24, 493, 35088, 3554], [3632, 16, 493, 53680, 13749], [17424, 19, 493, 35488, 2408], [19880, 56, 420, 628, 307], [20272, 69, 493, 11851072, 11851988], [11872360, 77, 493, 10713568, 2983560], [14856024, 70, 420, 2645, 1216], [14857336, 74, 420, 2685, 730], [14858176, 37, 420, 2, 10], [14858256, 20, 493, 89824, 25445], [14883752, 58, 420, 633, 310], [14884152, 73, 493, 15834160, 15835381], [30719640, 74, 420, 1228692, 423583], [31143328, 72, 420, 1170, 520], [31143944, 76, 420, 2688, 699]]
    at = 24
    for row, (name, mode, data) in zip(layout, files):
        length, perm, size, packed = struct.unpack_from('<IIQQ',blob,at)
        assert row == [at,length,perm,size,packed] and mode==perm and size==len(data)
        at += 24 + ((length+7)&~7) + ((packed+7)&~7)
    check(len(files)==15 and at==len(blob)==31144752 and layout[10][0]==14883752 and
          [[n,m,len(d),sha(d)] for n,m,d in files[10:]] == [['GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Info.plist', 420, 633, '1d04f289b39f547da99841bc0ff6739e47a72b30f18311994ba05298ac2e98d3'], ['GPUBundles/NativeAdrenoMetalV2.bundle/Contents/MacOS/NativeAdrenoMetalV2', 493, 15834160, 'f07388b18aa55aaad172a50c51e4652ce2bff60fd13b35182ea09d7293e262be'], ['GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Resources/air-cache.nmpack', 420, 1228692, 'c4ff041c5203a7c1605c50dbcbfb7ff88e3aa6246c02c856cdfc748cd40983df'], ['GPUBundles/NativeAdrenoMetalV2.bundle/Contents/Resources/gpu-build.json', 420, 1170, 'bae0e663991e97fc30a09123da6220ba65c258a2e8850e59d85bf41a77636262'], ['GPUBundles/NativeAdrenoMetalV2.bundle/Contents/_CodeSignature/CodeResources', 420, 2688, 'd13eb9a120b31cd86aa09246720faa62cf6afba8822dd79566834529cdb53867']] and
          all(k in kc for k in (b'NativeAdrenoMetalV2',b'NativeAdrenoMetal\0',b'pong_nmetal',
              b'_pong_nmetal_install',b'_pong_nmetal_select',b'ws_pid=%u',b'next discovery',b'pong_gpu_hang',b'pong_gpu_recovery',b'pong-gpu-recover',
              b'not ready, legacy instead',b'_native_adreno_import_clean',b'impclean=%llu boot=%u',b'_sysctl__kern_pong_gpu_guest',b'pong_wc_flushed',b'pong_wc_pages')),
          'nmetal: V2 is the default, ten legacy files first, five V2 records, legacy fallback, uncached page flush, import clean and root selector')
    check(all(x in kc for x in (b'offscreen hold until reset',b'offscreen ABI2 service',b'PongOffscreenUserClient',
             b'NativeAdrenoGpuPublished',b'pong-gpu-oracle',b'DRV2 active TCS',b'IRQ fence readback',
             b'close CP drain',b'close HW retirement',b'held CP fence and IRQ',b'FAIL held GMU interrupt',b'FAIL held IRQ gate',b'offscreen close pid=',
             b'FAIL CX live',b'GPU SMMU actual IDs',b'FAIL GPU SMMU geometry',b'user pid=%d method=',
             b'CP SQE possible opcode BR BV',b'GPU CB0 FSR FAR FSYNR',b'CP IB1_BASE REM',b'CP RB_RPTR WPTR',
             b'CP HW_FAULT INTERRUPT_STATUS',b'FAIL IB header',b'pong-gpu-ib: sample',b'pong-gpu: metal accelerator stage',b'pong-gpu: auto rc=',b'AGXAccelerator',b'NativeAdrenoMetalDevice',
             b'MetalPluginName',b'CP BV IB1_BASE REM',b'CP BV IB2_BASE REM',b'CP ROQ IB1 IB2 BR BV')),
          'GPU1 separate gated offscreen service and cold test')
    check(all(s in files[0][2] for s in (b'apfs_boot_util (owner)', b'/private/var/ngpu/bin/pong-health',
              b'/private/var/ngpu/.pong-health-started', b'pong-health: phase2 spawn rc=%d pid=%d',
              b'_posix_spawnattr_setflags', b'_posix_spawn_file_actions_addopen', b'_getppid', b'_geteuid'))
          and b'_waitpid' not in files[0][2] and b'launchctl' not in files[0][2]
          and all(s in files[1][2] for s in (b'kern.pong_health', b'pong-health: early pid=%d ppid=%d',
                                              b'pid1_age_ms=', b'_proc_pid_rusage')),
          'phase2 owner spawn with per-boot claim and early pong-health clock')
    check(all(s in kc for s in (b'pong_reset_now', b'pong-health probe complete', b'_pong_take_reset_request')),
          'kernel contains kern.pong_reset_now and pong watchdog probe reset')
    import plistlib
    shim_body = files[0][2]
    ua = re.findall(rb'<[?]xml [^\0]*?</plist>', shim_body)
    check(len(ua) == 1 and plistlib.loads(ua[0]) == {'reduceTransparency': True, 'reduceMotion': True}
          and all(s in shim_body for s in (b'com.apple.universalaccess.plist', b'/private/var', b'Preferences',
              b'Library', b'kern.bootsessionuuid', b'_fchmod', b'_fchown', b'_renameatx_np', b'pong-ua: system=')),
          'dev2: phase2 universalaccess defaults, owner and mode operations and per-boot claim')
    check(all(s in shim_body for s in (b'setup\0', b'User Template\0', b'Non_localized\0',
                                       b'pong-ua: setup=%d template=%d')),
          'display2: early Setup and new-user universalaccess paths')
    daemon = files[1][2]
    check(all(s in daemon for s in (b'kern.pong_run', b'/bin/sh', b'pong-run: ready poll=150ms cap=32768',
                                    b'pong-run: begin %u', b'pong-run: out %u', b'pong-run: end %u rc=%d',
                                    b'_posix_spawnattr_setpgroup', b'_pthread_create')),
          'pong-health USB command runner and output framing')
    check(all(s in daemon for s in (b'--metal-devices', b'--ws-query', b'MTLCopyAllDevices count=',
                                    b'CGGetActiveDisplayList status=', b'CGWindowListCopyWindowInfo count=')),
          'metal: fresh Metal enumeration and WS queries')
    check(all(s in daemon for s in (b'pong-probe: begin', b'pong-probe: end', b'/dev/console', b'kern.pong_reset_now',
                                    b'/bin/ps', b'/bin/launchctl', b'/usr/bin/sample', b'/usr/sbin/ioreg', b'/usr/bin/log',
                                    b'system/com.apple.WindowServer', b'system/com.apple.audiomxd', b'SkyLight',
                                    b'/Library/Logs/DiagnosticReports', b'faultingThread', b'usedImages', b'termination')),
          'pong-health v5 probes and WindowServer IPS summary')
    check(all(s in daemon for s in (b'_setpriority', b'_getpriority', b'_pthread_set_qos_class_self_np',
                                    b'sample-WindowServer', b'incident_id', b'crashReporterAnnotations',
                                    b'IOAccelerator', b'IOMobileFramebuffer', b'ioreg lines=',
                                    b'process == "WindowServer" AND (eventMessage CONTAINS[c] "Metal" OR '
                                    b'eventMessage CONTAINS[c] "compositor" OR eventMessage CONTAINS[c] "display")')),
          'pong-health priority, distinct IPS, WindowServer sample, Metal registries and log predicate')
    apple = Path('/work/root-signing/trust/os-26C5035r.bundle')
    check(sha(apple.read_bytes()) == '002db2e6ee9000c891bad43247bfa9c55ad6d3b2ee62e6c0b9e1965e78926da6',
          'original OS+SystemOS+App trust bundle pin')
    cdhash = (RUNTIME / 'shim.cdhash').read_text().strip()
    absent = (RUNTIME / 'absentd.cdhash').read_text().strip()
    health = (RUNTIME / 'health.cdhash').read_text().strip()
    expected = Path(scratch, 'expected.bundle')
    subprocess.run([sys.executable, scripts / 'trust-append-module.py', apple, expected, *sorted([cdhash, absent, health]+['fe85bcb760237b23b684b14d69423e93a5a5f270', '7e30fe6bcec886f85c34f1607758903f69148919', '90e909005a3fdfadbd7c238051b171a840485939']+['4ac6d7500d8e553b978e6493b679b9ba248a2a3f', '12285c3daf42c39daddd1be4edc0ab823b00068d', '1d9d70dbf242aac1e6c3c32b5045b89716438819', 'b1923bda8b71ad21fcd3019d0378788726b7c787', '3fe3cf1cb101d846c3b28a6dc7f0a1fd17c2a686'])],
                   check=True)
    check(all(re.fullmatch('[0-9a-f]{40}', h) for h in (cdhash, absent, health)) and len({cdhash, absent, health}) == 3 and len({cdhash, absent, health, '4ac6d7500d8e553b978e6493b679b9ba248a2a3f', '12285c3daf42c39daddd1be4edc0ab823b00068d','1d9d70dbf242aac1e6c3c32b5045b89716438819','b1923bda8b71ad21fcd3019d0378788726b7c787', '3fe3cf1cb101d846c3b28a6dc7f0a1fd17c2a686'}) == 8
          and len(set(['fe85bcb760237b23b684b14d69423e93a5a5f270', '7e30fe6bcec886f85c34f1607758903f69148919', '90e909005a3fdfadbd7c238051b171a840485939'])) == 3 and struct.unpack_from('<I',tc,struct.unpack_from('<I',tc,16)[0]+20)[0]==11 and tc == expected.read_bytes() and int.from_bytes(tc[:4], 'little') == 4,
          'GPU1 pinned originals plus only the 11 Mac-verified CDHashes including V2 and BT')
    pol = (OUT / 'tree/build/pong-storage/root-policies.bin').read_bytes()
    check(vroot == pol and vroot[:8] == b'VROOTB01' and int.from_bytes(vroot[16:24], 'little') == 3,
          'root policies in the FAT = the build bundle (VROOTB01, 3 owner-signed headers)')
check(kc == (OUT / 'kernel/kernel.macho').read_bytes(), f'kernel.macho in the FAT = the prelinked kernel (sha {sha(kc)[:12]})')
# Round 2 is deliberately a single diagnostic configuration.
expected_args = (
    'exec-log=1 apfs-boot-shim=1 native-source-storage=1 native-ufs-root=1 '
    'data-persist=0 window-auto=0 log=0 -v vc-text=0 cpus=8 smp=1 armcpu-edge=1 armcpu-self-ipi=1 pong-smp-fix=31 '
    'debug=0x144 keepsyms=1 kt_fixed_zones=120 -no_slto_panic use_contiguous_hint=0 validation_disables=0x31f6c '
    'pong-ramoops=0x85200000 pong-wdt=31536000 timebase-hz=24000000 timebase-user=1 pong-panic-reset=8 pong-dload-off=1 '
    'pong-eth=1 -timesync_bringup '
    'pong-data-ufs=1 pong-ufs-depth=32 '
    'offline-mobile-graphics-load=1 offline-legacy-register=1 offline-legacy-gop=1 offline-legacy-unit-scale=1 '
    'offline-legacy-pm=1 offline-legacy-validate=1 offline-legacy-transfer=1 offline-legacy-cpu-present=1 '
    'offline-legacy-phase=4 vsync=60 pong-gpu-ws=1 pong-wifi=1 pong-active=1 platform-sleep=1'
)
check(len(expected_args.encode('ascii')) <= 1000 and
      all(len(a[10:].encode('ascii')) < 256 for a in expected_args.split() if a.startswith('deny-exec=')),
      'SMP command line and deny-exec fit')
check(b'/usr/libexec/wifip2pd,/usr/libexec/ReportMemoryException,/usr/libexec/seputil\0' in kc and b'/usr/libexec/init_data_protection\0' in kc,
      'the kernel refuses the programs that cannot work here, but not the step of the start that one of them is')
expected_menu = {
    'version': 1, 'boot': {'timeout': 1, 'default': 'nmetal'}, 'kits': {'autoload': False},
    'entry': [
        {'id': 'nmetal', 'type': 'xnu', 'title': 'NativeMetal V2 (FD725, UFS Data)', 'path': 'Payloads/kernel.macho',
         'initrd': 'Payloads/scratch-data.img', 'args': expected_args.replace('vsync=60','vsync=60 pong-metal=2')},
        {'id': 'xnu', 'type': 'xnu', 'title': 'macOS 27.3', 'path': 'Payloads/kernel.macho',
         'initrd': 'Payloads/scratch-data.img', 'args': expected_args},
        *[{'id': 'smp' + str(mask), 'type': 'xnu', 'title': title, 'path': 'Payloads/kernel.macho',
           'initrd': 'Payloads/scratch-data.img', 'args': expected_args.replace('pong-smp-fix=31', 'pong-smp-fix=' + str(mask))}
          for mask, title in [(0, 'SMP trace only'), (29, 'SMP skip table clean'), (3, 'SMP clean only')]],
        *[{'id': tag, 'type': 'xnu', 'title': label, 'path': 'Payloads/kernel.macho',
           'initrd': 'Payloads/scratch-data.img', 'args': expected_args.replace(key, value)}
          for tag,label,key,value in [('four', 'Four CPUs', 'cpus=8', 'cpus=4'), ('acm', 'ACM only - local en0', 'pong-eth=1', 'pong-eth=2'), ('noclock', 'Immediate display - no timer', 'vsync=60', 'vsync=60 pong-vsync=0'), ('nom', 'Metal observer off', 'vsync=60', 'vsync=60 pong-metal=0'), ('trace', 'Trace preemption timeouts', 'vsync=60', 'vsync=60 sched_preemption_disable_debug_mode=1')]],
        {'id': 'reset', 'type': 'action', 'title': 'Restart', 'action': 'reset'},
        {'id': 'shutdown', 'type': 'action', 'title': 'Power off', 'action': 'shutdown'},
    ],
}
check(tomllib.loads(config) == expected_menu and report['kernel_args'] == expected_args,
      'round2 exact menu and arguments')
boot_lines = [x['args'].split() for x in expected_menu['entry'] if x['type']=='xnu']
check(all([arg for arg in line if arg.startswith('pong-dbg')]==[] for line in boot_lines)
      and all(x in kc for x in (b'pong_dbg\0', b'pong-dbg: armed silent preroll', b'pong-dbg: refused', b'_pong_dbg_execute',
                                b'_pong_dbg_hfi',b'_pong_dbg_ufs',b'_PongAdrenoHfiDebugPoll')),
      'dbg1: one boot enable per XNU entry and linked debug transports')
check(len(boot_lines) == 10 and ['pong-metal=2' in l for l in boot_lines]==[True]+[False]*9 and all(len(' '.join(l).encode('ascii'))<=1000 and
      l.count('pong-data-ufs=1') == int('pong-data-ufs=1' in expected_args) and
      [x for x in l if x.startswith('pong-ufs-depth')] == ['pong-ufs-depth=32'] and
      l.count('data-persist=0')==1 and 'data-reset' not in l and
      not any(x.startswith('pong-fb-test') for x in l) for l in boot_lines),
      'dev4r: ten exact menu entries preserve storage policy')
check(all(s in kc for s in (b'_pong_panic_record', b'_pong_report_work', b'_pong_latency_save',
      b'pong-report: thread flags=', b'pong-slow: cpu=', b'bt=%lx/%lx/%lx',
      b'PongUSB: ACM only, no NCM endpoints', b'pong-vsync: timer disabled by boot',
      b'pong-vsync\0', b'pong-metal\0', b'sched_preemption_disable_debug_mode')),
      'dev4r: panic record, latency frames, thread reports and bisection switches')
# Reviewed volatile input sets: manifest sha256 -> the pong-health CDHash it carries (dev only).
MANIFESTS = {
    '1e25e786ff207a12ebffd2019b0b259af8a8194679318284bfca291db3aca953': '0bec0d4c16777b995c93564df48d229a442c489c',  # dev2 (Data A re-grown natively by diskutil 2026-12-21: offline grow.py output was rejected by kernel APFS), Data A + phase 2 preferences + graphics clients
}
manifest = (RUNTIME / 'inputs.sha256').read_bytes()
if sha(manifest) not in MANIFESTS:
    sys.exit('unexpected measurement-run manifest')
check(identity == '00000000-0000-0000-0000-000000000000' and
      cdhash == 'e0f9b47688f5cb294f140c3a65cbc1012bf829ea' and absent == 'ca12baa01c16ae6602c543a862c0f1ce718368dd'
      and health == MANIFESTS[sha(manifest)],
      f'round2 Data UUID and shim identity (+ round 6 stand-in, + measurement-run pong-health, manifest {sha(manifest)[:8]})')
for line in manifest.decode('ascii').splitlines():
    digest, filename = line.split()
    if filename not in ('data.dbr', 'boot-shims.bin', 'owner-trust.bundle', 'data.uuid', 'shim.cdhash', 'absentd.cdhash',
                        'health.cdhash'):
        sys.exit('unknown input')
    check(sha((RUNTIME / filename).read_bytes()) == digest, f'round2 digest of {filename}')
boot_report = json.loads((OUT / 'boot/boot.json').read_text())
check(not (OUT / 'payload/.build-pending').exists() and
      len(payload_img) == report['payload_bytes'] == boot_report['ramdisk_decoded_bytes'] == 208 << 20 and
      sha(payload_img) == report['payload_sha256'] and sha(adt) == report['adt_sha256'] and
      sha(kc) == report['kernel_sha256'] == report['payload_kernel_sha256'],
      'round2 completed payload and kernel report')
check(boot_report['image_sha256'] == sha(boot) and boot_report['image_bytes'] == len(boot) and
      boot_report['fd_sha256'] == sha(fd) and boot_report['dtb_sha256'] == sha(dtb) and
      boot_report['header_version'] == 4 and boot_report['ramdisk_encoding'] == 'brotli-chunks' and
      boot_report['ramdisk_bytes'] == h['ramdisk_size'] == 0, 'round2 boot report and empty Android ramdisk')
check(all(s in kc for s in (b'exec: pid %d', b'exit: pid %d', b'PONG requires data-persist=0',
                            b'PONG owner root accepted, OS read-only')), 'round2 diagnostics and root guards present')
check(all(s in kc for s in (b'_pong_ramlog_init', b'_pong_panic_reset', b'pong-ramoops', b'pong-panic-reset', b'pong-dload-off',
                           b'pong-quiet', b'SYSTEM_RESET2 warm',
                           b'pong AES registered IOAESAccelerator', b'NativeAES',
                           b'image4 kernel v2 complete', b'PONG step %u GCC before MMIO', b'PONG wake: power %x -> %x',
                           b'PONG signed %s %s', b'no media published', b'UniXNUBlockStorageDevice')) and
      # pong-dyld-flags-commpage.patch is gone: nothing publishes the boot argument dyld_flags for dyld, so no entry may count on it
      b'published in the commpage' not in kc and not any(x.startswith('dyld_flags') for l in boot_lines for x in l),
      'kernel built with pong-ramlog.patch r8+ (symbols and boot-arg names present), no use of dyld_flags')
check(all(s in kc for s in (b'_pong_ethernet_probe', b'pong-eth: en0 controller up, mode %u', b'pong-eth-name',
                           b'pong-eth: t=%llus timesync mgr=%d', b'IONetworkStackUserCommand', b'PongEthernet')),
      'kernel built with PongEthernet (en0 for the TimeSync clock: probe, monitor, kernel naming fallback)')
check(all(s in kc for s in (b'_pong_smp_line', b'pong-smp cpu%u', b'CPU_ON=%s', b'firstTick=%llu firstIPI=%llu',
                            b'pong-smp seq=%u', b'mat=%llu pct=%llu vct=%llu', b'tick/ipi/idle', b'armcpu-edge')),
      'SMP reporter, secondary startup, clocks and IRQ/idle counters')
check(all(s in kc for s in (b'_pong_ramlog_snapshot', b'_pong_ramlog_drops', b'ipiSent=%llu',
                            b'PongUSB: PNG2 copy=%u retries=%u resyncs=%u misses=%u drops=%u')),
      'SMP RAM log snapshot, retry and drop counters')
check(all(s in kc for s in (b'pong-touch: SPI4 votes=', b'pong-touch: GENI fw=', b'pong-touch: Berlin ROM=',
                            b'pong-touch: touch16 handoff', b'pong-touch: worker finished', b'_pong_touch_request',
                            b'_pong_touch_state', b'pong_touch\0')) and
      not any(s in kc for s in (b'pong-touch-clk\0', b'pong-touch-reset\0', b'pong-touch\0', b'pong-touch: HID first report accepted',
                                b'pong-touch: reset-high=',
                                b'pong-touch: FIFO selected', b'pong-touch: read-only poll'))
      and 'pong-touch' not in expected_args, 'dev: SPI4 GPI touch, no FIFO, desktop and manual HID')
check(all(s in kc for s in (b'GPI-only handoff required', b'FIFO interface changed', b'confirmation timed out',
                            b'paused state=', b'READ-ONLY SID 5b6', b'S1 route check', b'S1 table changed',
                            b'TRE or request changed', b'RX changed before post')),
      'touch16: timed manual read-only checkpoint before any doorbell')
check(all(s in kc for s in (b'pong-touch: AP survey OK, no commands or SMMU',
                            b'pong-touch: %s %s word=', b'GPI context or owner',
                            b'pong-touch: EV0 proof OK EE=1 release acknowledged masks restored, no DMA or SMMU')),
      'touch16: AP survey and isolated GPII1 EV0 proof')
check(all(s in kc for s in (b'pong-touch: interlock %s, no more MMIO this boot',
                            b'wrapper or DFS changed', b'SE4 clock lost', b'GPI mismatch')),
      'touch16: live clock checks and terminal interlock')
touch = Path(__file__).resolve().parent.parent / 'package/Touch'
src = ''.join(p.read_text() for p in sorted(touch.glob('*.h')))
check(all(s in kc for s in (b'pong-touch: SID 5b6 plan', b'S1 enabled, no doorbells', b'no free readable S1 bank',
                            b'SMMU mismatch', b'overlapping SID', b'USB context unconfirmed', b'next=201',
                            b'release begin allocated=', b'SID %x withdrawn slot=', b'disabled TLBIASID=',
                            b'attempt stopped, release complete', b'release incomplete allocated=',
                            b'S1 fault CB', b'S1 FAR=', b'S1 TLB sync timeout', b'S1 context mismatch',
                            b'TX/RX/EV released SID withdrawn slot restored SE and masks restored')) and
      b'shared VA64 CB73' not in kc, 'touch16: exact SID lifetime on dedicated S1 context')
check(all(('_pong_touch_'+op+width+suffix).encode() in kc
          for op,suffix in [('ld',''),('st',''),('ldr','_insn'),('str','_insn')] for width in ('32','64')) and
      all(s in kc for s in (b'SEA read32', b'SMMU store denied', b'SMMU write64 abort', b'SMMU read64 abort')),
      'touch16: guarded SMMU instruction labels and abort paths')
check(all(s in kc for s in (b'GPII1 started TX0/RX1/EV0', b'GPI DMA probe OK bytes=36',
                            b'invalid transfer event', b'ring cursor', b'RX unchanged', b'RX guard',
                            b'GPI DMA timeout', b'DMA version invalid')),
      'touch16: 36-byte version read with completion, cursor and guard checks')
check(all(s in kc for s in (b'SCRATCH_0 off=', b'GPI channel binding', b'TRE %s raw=',
                            b'TX0[0] CONFIG0', b'TX0[1] GO', b'TX0[2] DMA', b'RX1[0] DMA',
                            b'TRE posted RX1=1 TX0=3', b'TRE cursors TX=', b'event %u ch=',
                            b'Berlin version bytes=28 raw=', b'_console_write_unbuffered',
                            b'IRQ 3080=', b'unverified RX[8..35]', b'quiescent stopped=',
                            b'stale EV0', b'channel IRQ mask changed', b'SE pending off=')) and
      all(s in src for s in ('binding == 0x001f00f7', '(raw & binding) == scratch0(ch)',
                             'set(r+0x60,scratch0(ch))', 'expect(0,cr0)', '(cr0 & PongSmmu::ControlMask) != PongSmmu::Handoff')) and
      all(x in (touch.parent/'PongSmmu.h').read_text() for x in
          ('ControlMask = ~(0xfu << 16)', 'Handoff = 0x200406u')) and
      'expect(0,PongSmmu::Handoff,PongSmmu::ControlMask)' in (touch.parent/'Wifi/drivers/PongWifi/Route.h').read_text() and
      not any(s in kc for s in (b'pong-touch: touch11 handoff', b'no stores, next=200')),
      'touch16: running channel binding, TRE, event and version diagnostics')
usb_source = (touch.parent/'Usb/PongUsb.cpp').read_text()
check(all(x in src for x in ('PayloadSid = 0x5a3', 'payload && i<2', 'Allocation = 3*PageBytes',
                              'Stream::payload.survey(&Stream::rings)', 'Stream::payload.install()',
                              'waitFor(PlanPayload,AwaitMap,MapPayload)', 'waitFor(MapPayload,AwaitPost,DmaVersion)',
                              'rings.bank!=payload.bank && rings.slot!=payload.slot', 'payload.withdraw() && rings.withdraw()'))
      and all(x in kc for x in (b'SID 5a3 plan',b'READ-ONLY SID 5a3',b'leaves=2 TX-ro RX-rw',b'SID 5a3 retained'))
      and 'DmaVersion=203' not in src, 'touch16: independent QUP0 payload S1 context and staged release')
check(all(x in kc for x in (b'CDC before RX1 TX0',b'CDC EV0[%u] raw=%08x/%08x/%08x/%08x',b'CDC delivery unconfirmed',
                             b'RAM EV0[%u] raw=',b'UNEXP_ERR')) and
      all(x in usb_source for x in ('TouchRecord::finish(true)','TouchRecord::finish(false)','TouchRecord::take(bytes(kTxData),packet)'))
      and src.index('usbRecord(line,false)') < src.index('unsigned ch = e.flags>>24'),
      'touch16: priority CDC raw event before decode and bounded acknowledgment')
check(all(x in kc for x in (b'issue %s %s off=',b'issue SE4 %s off=',b'error IRQ type=',b'error TX/RX/EV',
                             b'SE4 error status=',b'ERROR -> RESET acknowledged',b'SE recovery W1C',
                             b'SE4 inherited serial=',b'SE4 M/S/CFG',b'SE4 active after abort')) and
      all(x in src for x in ('!recoverSources()', 'bool quietSE = recoverSE()', 'dataPosted && !complete && (!ownedState(EvCh,1) || !command(EvCh,Reset))',
                            'ownedState(ch,15)', '!ownedState(TxCh,1) || !ownedState(RxCh,1)', 'if (loop&3)')),
      'touch16: paired drain, ERROR reset, conditional SE recovery and EV reset')
check(set(p.name for p in touch.glob('*.h')) == {'Berlin.h','PongTouch.h','Spi4.h','Gpi.h','GpiMemory.h','GpiRead.h','GpiRecovery.h','TouchPower.h','BerlinPoll.h','TouchReports.h','Inject.h','Keyboard.h'} and
      not any(s in src for s in ('configureUfsSmmu', '0x1120', '0x15000000', '0xc8000', '0x1920',
                                 'set(db[', 'expect(1,db[', 'get(1,db[', 'r == db[i]+4', 'write(db[ch]+4,0)')) and
      all(s in src for s in ('Prepare=201, CheckLive=202, PlanPayload=204, MapPayload=205, DmaVersion=206', 'waitFor(Prepare,AwaitCheck,CheckLive)', 'waitFor(CheckLive,AwaitPlan,PlanPayload)', 'write(db[ch]+4,hi)', 'command(EvCh,Deallocate)',
                             'bool released = !halted && shutdown()', 'Stream::withdraw()', 'restoreMasks()')) and
      all(s in src for s in ('stopData(RxCh) || !resetData(RxCh) || !freeData(RxCh)',
                             'stopData(TxCh) || !resetData(TxCh) || !freeData(TxCh)',
                             '(stoppedMask|errorMask)!=3', 'return Stream::withdraw()', 'console_write_unbuffered(*s++)',
                             '__builtin_arm_dsb(15)', 'rawRx(version)', 'cursor(EvCh,producer,endEv)')) and
      src.count('se.r(') == src.count('se.w(') == src.count('ap.r(') == src.count('ap.w(') == 1 and
      not any(s in src for s in ('smmu.w(', 'smmu.r(', 'gpio.', 'releaseReset', 'return pa+ring')) and
      all(x in src for x in ('Excluded = 72', 'Usb = 73, Root = 74', 'Sid = 0x5b6', 'WireBytes = 36',
                             'off!=bar(Excluded)', '(off>>12)!=Pages+Excluded', 'i>0 && i<Excluded',
                             'Iova = 0x100000', 'return Iova+ring', 'Iova+txOffset', 'Iova+rxOffset','txOffset=TxData+offset', 'rxOffset=RxData+offset',
                             'Bar = 0x1f300', 'Enable = 0x1027', 'Tcr2 = 0x38011', 'Tcr = 0x809c351c',
                             'if (activated || s)', 'if (tablesWritten)', 'put(route(slot),bank)', 'put(smr(slot),match())', 'put(smr(slot),0)',
                             'put(route(slot),Fault)', 'put(cb(0x610),sid)', 'put(cb(0x7f0),~0u)',
                              '0xf1,0,1,0,0x14,255,255,255','0x03000004,0,5,0x220001','3,0,0,0x200801')) and
      not any(s in kc for s in (b'pong-touch: GPI bank=', b'fallback=%u dma=', b'pong-touch: touch8 handoff')),
      'touch16: confined S1 mapping, bounded reads and no forced FIFO')
check(all(x in src for x in ('statusBits!=0 && !(code==2 && statusBits==3)', 'seen & (1u<<ch)',
                             'address(Channel(ch),ch==TxCh ? packet*3+2 : packet)', '(e.len&0xffffff)!=wire',
                             'seLevel[] = {0x08000000,0x08000080,0,0}', 'seDone[] = {1,1,3,3}',
                             'mask=~seLevel[i], edges=raw&mask', 'acknowledgeSE(true) && quiet()',
                             'expect(Irq,0,postedSE ? ~seLevel[1] : ~0u)', 'expect(SecondaryIrq,0,postedSE ? ~seLevel[0] : ~0u)',
                             'Spi4::write(clear[i],edges)', 'Spi4::expect(irq[i],0,mask)',
                             '0x03003e3e|seDone[0]', 'Errors|0x00c00040|seDone[1]', 'edges & ~(recovery ? seClearMask[i] : seDone[i])')) and
      all(x in kc for x in (b'event %u ch=',b'SE completion clear unconfirmed',b'SE recovery W1C')),
      'touch16: channel and pointer match in either order, edge-only GENI completion and recovery clears')
power = (touch/'TouchPower.h').read_text()
check(all(x in power for x in ('db.open(0x80860000,DbSize)', 'rsc.open(0x17a20000,0x10000)',
                               '0x0c0330db','0x636f646c','id!=0x3231 && id!=0x33','0xffff000f)!=0x40000',
                               'ldoc12",1800,1980','ldoc3",2700,3544','v.mv<=rail.maxMV','rail.minMV,7,1',
                               'writing && v.on ? 1 : 0','ver!=0x20700','None=3','i<None','0x2a0*i',
                               'progress ||','saved[i][j]','selectSlot()==slot','!v.on || v.mode!=7 || v.mv<floor')) and
      'db.w(' not in power and all(x in kc for x in (b'cmd-db ldoc12=',b'DRV2 active TCS=',b'VRM %s ready',
                      b'DRV2 completion uncertain',b'DRV2 mask restore',b'ldoc12',b'ldoc3')),
      'touch16: PM8350C cmd-db DRV2 active slots, stock mV, shared rail and verified mode')
check(all(x in power for x in ('pins.open(0x0f114000,0x4000)', 'ResetCfg=0, ResetIo=4, IntCfg=0x1000, IntIo=0x1004',
                              'drive(ResetIo,0)', 'drive(ResetCfg,0x2c3)', 'vote(io,3)', 'drive(IntCfg,0xc3)',
                              'vote(av,15)', 'drive(ResetIo,2)', 'nowMs()-startMs<104')) and
      src.count('pins.w(')==src.count('pins.r(')==1 and 'drive(IntIo' not in src and
      src.index('TouchPower::plan(false)') < src.index('waitFor(MapPayload,AwaitPost,DmaVersion)') <
      src.index('TouchPower::start()') < src.index('arm() && submit(version)') and
      all(x in kc for x in (b'GPIO20 reset low',b'GPIO20 reset released',b'GPIO21=%u falls=',b'reset high check')),
      'touch16: GPIO20 reset and GPIO21 input, first votes and pin changes at 206, 207 or 208')
check(all(x in src for x in ('Info = 0x10070','n>=Berlin::MaxInfo','addr <= 0x20000-EventBytes',
                             'addr >= Info+n','!checksum(p, n)','!Berlin::versionValid(version)',
                             'nextPacket(Berlin::Info,2,info)','nextPacket(Berlin::Info,n,info)',
                             'Berlin::parseInfo(info,n,panel)','le32(m+44)','Berlin::reportWindow(panel,n)',
                             'memcmp(version+10,"9916R",5)','report=panel.address')) and
      all(x in kc for x in (b'version checksum OK',b'checksum=%04x OK',b'IC_INFO length=',b'IC_INFO size=',
                             b'panel drv=',b'Berlin identity or report window')),
      'touch16: checksum-gated IC_INFO independent of IRQ, panel and report layout')
check(all(x in src for x in ('PacketLimit = 24000','(16*index)%bytes[ch]', 'delta>=bytes[ch]', 'step>max-index',
                             'mem+txIndex(i)','packet*16)%bytes[RxCh]', 'index %= bytes[EvCh]/16',
                             'packet+1>=PacketLimit', 'consumed!=2*(packet+1)', 'producer!=consumed',
                             'packet ? seen==3','wire=count ? 8+count : 6','8+Berlin::EventBytes+2*Guard<=256')) and
      all(x in kc for x in (b'packet failed index=',b'TX TRE changed',b'Berlin transaction bounds')),
      'touch16: bounded duplex ring reuse after EOT, wrapped chains and cursors')
check(all(x in src for x in ('TouchPower::irqSample()', 'stats.ticks%3 ? 8 : 9',
                             'nextPacket(report,26,h)','nextPacket(report+26,extra,h+26)',
                             'Berlin::decode(h,size,contacts)', 'if (!h[0]) return true;',
                             'nextPacket(report,0,nullptr)', 'bool ack=report && reg==report && !n && !out;',
                             'message[0]=0xf0; message[5]=0;', 'sender->submit(contacts)')) and
      src.count('message[0]=0xf0')==1 and
      all(x in kc for x in (b'IRQ GPIO21=',b'IRQ poll GPIO21 falling/low',b'IRQ header raw=',b'IRQ final',b'IRQ status clear addr=')),
      'touch16: GPIO21 120 Hz target, 26-byte prefix, contact tail and F0 status byte only')
digitizer=(touch/'PongDigitizer.cpp').read_text()
check(all(x in src for x in ('HidInput=207','step==HidInput','request==DmaVersion && (value==HidInput || value==Continuous)',
                             '__atomic_load_n(&state,__ATOMIC_ACQUIRE)==HidInput','requested && !cancelled() && startInput()',
                             'pong_hid_ready()', 'uint8_t report[62] = {3}', 'sender.release()',
                             'Berlin::Width==PongMode::PanelW && Berlin::Height==PongMode::PanelH')) and
      all(x in digitizer for x in ('IOHIDDevice::start(provider)', 'device->handleReport(report, kIOHIDReportTypeInput, 0)',
                                   'serviceMatching("PongDigitizer")', 'serviceMatching("NativeLegacyDisplay")',
                                   'gIOCatalogue->addDrivers(list, false)', 'copyProperty("IOMFBUUID")',
                                   'expected->isEqualTo(id)', '0x30,0x26,0x37,0x04', '0x31,0x26,0x6b,0x09')) and
      all(x in kc for x in (b'choose 206 diagnostic or 207 HID',b'HID report=%u contacts=%u entries=%u',b'HID unavailable')),
      'touch16: IOHIDDevice, panel UUID, ten portrait contacts with lifts and delivery count')
check(all(x in power for x in ('pads.open(0x0f110000,0x4000)','padOffset[]={0,0x1000,0x2000,0x3000}',
                               'cfg&~0x1c3u','native ? inherited[i] : 0x84','sample(ResetIo)!=0',
                               'pad(i)!=inherited[i]', 'pad(i)!=want', 'previewPads(confirm)')) and
      src.count('pads.r(')==src.count('pads.w(')==1 and 'TouchPower::checkPads(false)' in src and
      all(x in kc for x in (b'SPI4 GPIO16..19 cfg=',b'SPI4 QUP4 mux verified',b'SPI4 pad ownership',b'SPI4 mux readback')),
      'touch16: SPI4 QUP4 pad handoff, only idle GPIO16-19 inputs switch under asserted reset')
hid = OUT / 'tree/build/pong-hid'
hid_check = json.loads((hid / 'checked.json').read_text())
check(hid_check['slots'] == 334 and len(hid_check['bindings']) == 77 and
      hid_check['fixture'] == '76c1f93423c8ca38dbdf30570de2ad602ba0e6c542852717404927ce230e3abe' and
      hid_check['archive'] == sha((hid / 'libPongHid.a').read_bytes()) and
      hid_check['source_sha256'] == sha((OUT / 'tree/kits/pong/Touch/PongDigitizer.cpp').read_bytes()) and
      'com.apple.iokit.IOHIDFamily' in json.loads((OUT / 'kernel/kernel.json').read_text())['closure'] and
      all(s in kc for s in (b'_pong_hid_start', b'_pong_hid_ready', b'_pong_hid_submit', b'Pong GT9916 Touch Screen',
                            b'DigitizerCollectionDispatch', b'displayUUID', b'kUSBContainerID',
                            b'IOParentMatch', b'IOHIDEventDriver', b'pong-touch: HID displayUUID=%u scopedMatch=%u',
                            b'pong-touch: HID event service=', b'pong-touch: HID report=')),
      'touch16: IOHIDDevice 334 slots, 77 bindings, event service and display pairing')
check(all(x in src for x in ('Continuous=208','DesktopWait=210','advance(DesktopWait,Inspect)',
                             'nowMs()-since>=1000','stage==Inspected ? Survey : stage==Idle ? RouteCheck : Prepare',
                             'waiting==AwaitPost ? Continuous : request','if (continuous()) return true;',
                             '__atomic_load_n(&native_legacy_stage','__atomic_load_n(&pong_display_copies',
                             '__atomic_load_n(&pong_display_transfers','__atomic_load_n(&pong_metal_pid')) and
      'PongTouch::bootWorker();' in usb_source and
      all(x in kc for x in (b'NativeLegacyDisplay ready WindowServer=',b'auto start WindowServer=',b'auto check=',
                            b'_native_legacy_stage',b'_pong_metal_pid',b'_pong_display_copies',b'_pong_display_transfers')),
      'touch16: single desktop worker, stable WindowServer and scanout, manually claimable')
check(all(x in src for x in ('while (!cancelled() && (forever || nowMs()-start<duration))','forever=forever && live',
                             'forever && TouchPower::level ? IdleMs','IdleMs=32','now-lastRead>=250',
                             'summary=nowMs()+60000','pong_smp_line(line)','sender.quiet=forever','if (!quiet) IOLog')) and
      all(x in kc for x in (b'IRQ continuous GPIO21 low=120Hz',b'IRQ minute ms=',b'downs=%u lifts=%u active=%u stale=')),
      'touch16: adaptive GPIO21 polling, one minute counters, no high-rate HID log')
check(all(x in src for x in ('if (packet+1>=PacketLimit)','(shift*48)%bytes[TxCh]==0','(shift*16)%bytes[RxCh]==0',
                             '(shift*32)%bytes[EvCh]==0','shift%8==0','packet-=shift','consumed-=2*shift','producer-=2*shift',
                             'if (!initialPointers()) return false;','packet>=PacketLimit || !complete || seen!=3')),
      'touch16: verified paired EOT before whole ring index reduction')
check(all(x in src for x in ('get_system_inshutdown()', 'if (live && !sender.release())',
                             'if (shuttingDown()) return EBUSY;', '__atomic_store_n(&resetting,true,__ATOMIC_RELEASE)')) and
      'PongTouch::beforeReset();' in usb_source and b'_get_system_inshutdown' in kc,
      'touch16: cancel, BSD shutdown, bounded USB reset drain, lifts and retirement')
check('pong-fb-test' not in expected_args and not any(s in kc for s in
      (b'pong-fb-test', b'pong-display: pattern', b'pong_display_pattern_', b'bars white yellow cyan')),
      'dev4: no boot pattern argument or renderer')
check(all(s in kc for s in (b'pong_metal\0', b'pong_smp_report\0', b'_pong_smp_report', b'_pong_smp_line')),
      'dev: live Metal and SMP diagnostic switches')
cache = OUT / 'tree/.cache/xnu-work'
check(all(sha((cache/path).read_bytes()) == h for path,h in {'bsd/kern/kern_exit.c': '42c885ba2992cb3130d0c04e204bd77dfa098e4746b7c52d0767cbcb6b842115', 'bsd/kern/kern_exec.c': '2ce4c48ff313bce8cc0c81fc9e6cc9f8f0fcd411a5cfec2ae5bcf526a24f5878', 'bsd/vfs/vfs_syscalls.c': '54818dd8189563fe3ec569c9fe699bdb2a3a05d073bfe9940ca647125b69ed02'}.items()) and
      'apfs-boot-shim=1' in expected_args.split() and 'boot-payload-release=1' not in expected_args.split() and
      not any(x.startswith(('gpu-addon=', 'gpu-bundle-system=')) for x in expected_args.split()) and
      b'/Library/GPUBundles/' in kc and b'/private/var/ngpu/%s' in kc,
      'gpuws: pinned Data installer, boot shim, bundle and oracle destinations')
check(sha((cache/'osfmk/arm64/sleh.c').read_bytes()) == 'c0fdf1cb018d42eae25bfbc5c9b020954565356d5da4738dd39df2279d2f9857' and
      all(('_pong_gpu_'+op+'_insn').encode() in kc for op in ('ldr32','ldr64','str32','str64','str8')) and
      b'_pong_gpu_auto_probe' in kc and b'WindowServer' in kc and
      expected_args.split().count('pong-gpu-ws=1') == 1 and
      not Path('/work/UniXNU-pong-root/package/Gpu/PongFbsnapControl.c').exists(),
      'gpuws: touch and GPU abort handlers, auto probe, WS on and no second snapshot provider')
check(all(x in kc for x in (b'_pong_smp_preflight', b'_pong_smp_vector', b'_pong_smp_park',
      b'_pong_smp_timeout', b'_pong_smp_outcome', b'_pong_smp_offline_mask', b'P3 c%u a%u rc=%d',
      b' #%04x', b'offline', b'online-slow')), 'SMP3: PSCI attempt CRC, vector and secondary diagnostics')
check(all(x in kc for x in (b'_pong_early_vectors', b'_pong_trampoline', b'fix=%u ex=%u',
      b'vec=%x esr=%llx elr=%llx far=%llx spsr=%llx', b'root=%llx/%llx/%llx')),
      'SMP4: PA and VA vectors, root diagnostics and exception syndrome')
asm4 = (cache / 'osfmk/arm64/start.s').read_text()
check(b'pong-smp-fix\0' in kc and b'_pong_smp_clean' in kc and
      'tlbi\tvmalle1\n\tdsb\tnsh\n\tic\tiallu\n\tdsb\tnsh\n\tisb' in asm4 and
      all(f'PONG_STEP {n}' in asm4 for n in (*range(4,18),20,21,22)),
      'SMP4: gated PoC, local TLBI and I-cache sequence, four cpus=8 choices')
check(all(x in kc for x in (b'_pong_run_writer', b'_pong_run_record', b'_cnwrite')) and
      'pong_log_byte_locked(line[i], i + 1 == len)' in (cache / 'osfmk/console/serial_console.c').read_text(),
      'SMP4: serialized USB runner records before tty splitting')
p3 = (cache / 'osfmk/kern/processor.c').read_text()
s3 = (cache / 'osfmk/kern/sched_prim.c').read_text()
check(all(x in p3 for x in ('first ? 3 : boot_timeout_extended', 'attempt++ == 3', 'pong_smp_retire(processor)',
      'pset_update_processor_state(pset, p, PROCESSOR_OFF_LINE)')) and
      'system_required_cores & pcs.pcs_managed_cores' in s3 and
      s3.index('pong_smp_late();') < s3.index('sched_processor_change_mode_locked(processor, PCM_ONLINE, true)'),
      'SMP3: three bounded waits, late entry interlock and sparse online mask')
pmap = (cache / 'osfmk/arm/pmap/pmap.c').read_text()
check('if (is_dram_addr(pa) || pa_valid(pa)) {' in pmap and
      'ARM_PTE_ATTRINDX(CACHE_ATTRINDX_WRITECOMB)' in pmap.split('if (is_dram_addr(pa) || pa_valid(pa)) {', 1)[1][:128],
      'dev: managed WC uses Normal-NC in audited XNU source')
controls = (cache / 'bsd/kern/kern_exit.c').read_text().split('/* Dev controls.',1)[1].split('static uint32_t pong_reset_pending;',1)[0]
controls, clock_controls = controls.split('/* The reader takes an atomic counter snapshot', 1)
check(clock_controls.count('!kauth_cred_issuser(kauth_cred_get())') == 1 and
      clock_controls.count('SYSCTL_PROC(') == 2 and 'CTLFLAG_ANYBODY' not in clock_controls and
      'pong_vsync, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,' in clock_controls and
      '&pong_vsync_enabled, 0, sysctl_pong_report,' in clock_controls and
      'pong_vsync_stats, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,' in clock_controls and
      'NULL, 0, sysctl_pong_vsync_stats,' in clock_controls,
      'vsync: root switch and read-only stats')
check(controls.count('!kauth_cred_issuser(kauth_cred_get())') == 2 and
      'os_atomic_load(&pong_dtr, acquire) || !pong_usb_active()' in controls and
      controls.count('CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED') == 3 and 'CTLFLAG_ANYBODY' not in controls,
      'dev: root controls, active USB required for manual touch start')
# pong-usb session: the USB debug console is linked in and reachable from the probe entry.
check(all(s in kc for s in (b'_pong_usb_probe', b'PongUSB: mode %u: state dump', b'PongUSB: GCC usb bcr=%x gdsc=%x',
                            b'PongUSB: DWC31 version=%x', b'PongUSB: boot dump again at +%u s', b'PongUSB: SMMU plan SID %x slot=%u', b'Pong XNU console', b'PONG-SM8475',
                            b'PongUSB commands: help | status | replay | reset now')),
      'kernel built with PongUsb (state dump, SMMU plan, CDC console, commands)')
check(all(s in kc for s in (b'PongUSB: decision=%s', b'requires device role in both GCTL and GSTS',
                            b'firmware event buffer armed or pending', b'invalid contiguous DMA span',
                            b'requires GHWPARAMS0.AWIDTH=64', b'PongUSB: event DMA readback=',
                            b'PongUSB: SID 0 exact slot=%u bank=%u VA64=1 UFS unchanged',
                            b'UFS mapping missing, invalid or shared with USB', b'missing EPCmdCmplt'))
      and all(s not in kc for s in (b'switched the port from host to device', b'no contiguous low DMA allocation', b'lowdma=')),
      'PongUSB guarded takeover, 64-bit DMA, UFS isolation and late decision')
check(all(s in kc for s in (b'PongUSB: XNU physbase=', b'PongUSB: read-only handoff=', b'fnv1a=%08x clipped=',
                            b'PongUSB: UTMI gated=', b'PongUSB: ring %u hi=', b'PongUSB: role prtcap=',
                            b'PongUSB: eUSB2 utmi=', b'PongUSB: NXP rev=', b'PongUSB: preflight ramlog=')),
      'PongUSB 1b+ UTMI, rings, role, PHY, repeater, dry run and checksum')
check(all(s in kc for s in (b'USB 1b+ replay complete', b'_pong_usb_dump_done', b'USB mode 2 no attach',
                            b'no SET_CONFIGURATION by +255 s', b'PongUSB: CDC attached (SET_CONFIGURATION 1 complete)',
                            b'NXP state unconfirmed, retaining firmware settings')),
      'PongUSB diagnostic and failed mode-2 replay watchdog reset hook, attach and inherited repeater')
check(b'reboot to fastboot requested over USB' in kc and b'SDAM2 type %02x/%02x reboot reason' in kc and
      b'is not supported; use' in kc and b'PongBootCapture' not in kc,
      'USB reboot fastboot: SDAM2 reboot reason only, other reboot targets refused, no IMEM path')
check(all(s in kc for s in (b'_pong_run_session', b'_pong_run_offer', b'pong-run: queued %u timeout=%u',
                            b'PongUSB: keepalive 120 s', b'pong USB console: take one command',
                            b'root debug commands enabled on this USB port', b'pong-run')),
      'USB host commands, read-only queue and keepalive')
# The ACM pair stays first and NCM has its own CDC union, data alternate and MAC.
check(all(s in kc for s in (b'PongNet', b'02504F4E4731', b'outNTB=%u badNTB=%u',
                            bytes.fromhex('09 02 a0 00 04 01 00 c0 32 08 0b 00 02 02 02 01 00'),
                            bytes.fromhex('08 0b 02 02 02 0d 00 04 09 04 02 00 01 02 0d 00 04'),
                            bytes.fromhex('09 04 03 00 00 0a 00 01 04 09 04 03 01 02 0a 00 01 04'))),
      'net: composite ACM and NCM, Ethernet counters and host MAC')
# IIG dispatch: every generated _Dispatch must authenticate with the discriminator it signed with (r5 panicked in
# IOService::_Dispatch: signed IA 0xa2a5 as a member-function pointer, authenticated 0xbcad as a C function pointer).
import subprocess
iig = subprocess.run([sys.executable, str(Path(__file__).with_name('check-iig-dispatch.py')), str(OUT / 'kernel/kernel.macho')],
                     capture_output=True, text=True)
check(iig.returncode == 0 and 'mismatches 0' in iig.stdout,
      'IIG dispatch: 0 PAC discriminator mismatches in kernel.macho (' + ' '.join(iig.stdout.split()[-12:]) + ')')
# Display (build-pong-display.py): the owned Legacy subclass, pong's probe and the console handoff are linked, and the
# archive the kernel linked is the qualified one (build-xnu-4k-baseline.sh checked its sources before linking).
check(all(x in kc for x in (b'pong_panel_state', b'pong_brightness', b'pong_powerkey',
      b'pong_volkeys', b'PongSpeakerClient', b'pong-audio: PCM engaged zeros=', b'pong-vol: PPID=18d',
      b'PongPowerButton', b'PongPanelDisplay', b'PongBacklight', b'_pong_panel_skip',
      b'pong-panel: UI failed step=', b'NativeDisplayEDID', b'_pong_panel_activity',
      b'pong-key: short', b'pong_panel_activity_errors', b'pong_panel_key_blank',
      b'pong-panel: DSI0 ver=', b'pong-key: PPID=013', b'pong-panel: sleep 28/10',
      b'pong-panel: wake 11/29', b'pong-panel: quarantine', b'pong-key: Consumer 0c/30',
      b'pong_powerkey_press', b'pong_powerkey_waketaps', b'pong_touch_ignored', b'panel-only sleep, session not locked',
      bytes.fromhex('050c0901a101050719e029e11500250175019502810209e595018102050c093009e909ea9503810295028103c0'))) and
      '((keys&8) && (keys&3)!=3)' in (touch.parent/'Panel/PongPowerButton.cpp').read_text() and
      'if (!ignoring && pong_panel_blank())' in src,
      'panel: opt-in DSI, backlight, sleep, observer and HID')
display_report = json.loads((OUT / 'tree/build/native-legacy-display/build-report.json').read_text())
check(all(display_report['source_sha256'].get('kits/pong/'+n)==h for n,h in {'PongDpu.h': 'c811a8ab1bcbdf5728304dac901127cd082bed1094356e71b425a6e7968c7663', 'PongDpuPlan.h': '6e5f3ec387811e244b7fe5bf8655be2eb64c80617a582d0f471d6d9a61ab3636', 'PongVsync.inc': 'dc405c2953058d7da9e12fe94870fdbc5a07fb0d53a20afa0fa717f8efb7b3bd'}.items()) and
      sha(Path('/work/UniXNU-pong-root/package/Gpu/PongDpuControl.c').read_bytes())=='9eca33489f81aeb7479108a82bdf31feaf5e9a48a8adbb25f7e087dc7e841f95' and
      sha(Path('/work/UniXNU-pong-root/package/Gpu/PanelControl.c').read_bytes())=='0f9b88f7bc2682cb659c69b5402d07e2adbfd15d9429410a65bb13452ad1a713' and
      sha(Path('/work/UniXNU-pong-root/package/Panel/Panel.h').read_bytes())=='93668b4c0101d7a82673e08f15b62a66330631337f72d6b0c030783a98074c9d' and
      all(s in (OUT/'tree/build/native-legacy-display/NativeLegacyDisplay.cpp').read_text() for s in
          ('PongDpu::device.blanked(bootMapping);','PongDpu::device.copied(ws>0 && !gpuBypass','PongDpu::device.copied(false);')) and
      not b'_pong_display_changing' in kc and
      all(s in kc for s in (b'_pong_dpu_request',b'_pong_dpu_format',b'_sysctl_pong_dpu_stats',
          b'_pong_dpu_hold',b'_sysctl_pong_dpu_auto',b'pong-dpu-auto',b'pong_panel_hold_ms',
          b'climbs=%u drops=%u resumes=%u repeats=%u',b'zero-copy still busy after',
          b'_pong_panel_begin_dcs',b'_pong_panel_end_dcs',b'pong-dpu: latch=%s off=%x want=%x got=%x',
          b'latchPhase=%u latchUndo=%u latchUs=%u',b'liveAuto=%x',b'dpuWait=%u dcs=%u dcsError=%u',
          b'pong-dpu: wire=%u check=%s',b'wireCheck=%s wireOff=%x',b'mapped slot=%u prePage=%x',
          b'cbWhy=%u cbOp=%u cbOff=%x',b'cbUndo=%u cbEnable=%x',b'mdsscb3',b'rearmed',
          b'pong-dpu: sampleUs=',b'eligible=%u',b'tsTicks=%u ts_mHz=%u',b'intfMask=%x txn=%u phase=%u',b'unconfirmed GOP, pins held',b'first flip')) and
      expected_args.split().count('vsync=60')==1,
      'dpu: pinned opt-in display, controls, measurement and rollback')
check(all(s in kc for s in (b'NativeLegacyDisplay', b'_native_legacy_display_probe', b'_native_legacy_display_late_probe',
                           b'_pong_display_console_handoff', b'pong-display: console handed off', b'pong-display: published',
                           b'NativeGOPFramebuffer', b'pong-display: summary mode',
                           b'pong-display: summary WS attempts', b'pong-display: summary at',
                           b'pong-display: summary clients', b'pong-display: summary transfers'))
      and display_report['virtual_entries'] == 483 and display_report['fixture_sha256'].startswith('8a11d93a')
      and not display_report['weak_cxx_definitions'] and len(display_report['owned_entries']) == 37 and {259, 261, 309, 391, 465, 470, 471} <= set(display_report['owned_entries'])
      and sha((OUT / 'tree/build/native-legacy-display/libNativeLegacyDisplay.late.a').read_bytes()) ==
          display_report['archive_sha256'],
      f'display: NativeLegacyDisplay + pong probe linked (archive {display_report["archive_sha256"][:12]}, '
      f'{len(display_report["owned_entries"])} owned slots)')

check(all(s in kc for s in (b'_pong_vsync_method', b'_pong_vsync_format', b'pong_vsync_stats',
                           b'_pong_vsync_enabled', b'pong-vsync: first vblank sent',
                           b'pong-vsync: first submitted', b'pong-vsync: first completed',
                           b'pong-vsync: first frameinfo', b'pong-vsync: first release',
                           b'pong-vsync: PM state=', b'pong-vsync: PM join=', b'pmCaps=0x%x',
                           b'pong-vsync: GOP initial=', b'pong-vsync: clock %s'))
      and all(slot in display_report['owned_entries'] for slot in (318, 320, 391, 411, 417, 428, 429, 461, 462))
      and 416 not in display_report['owned_entries']
      and all(int(display_report['bindings'][n], 16) == va + 0x1f000000000 for n, va in (
          ('_pong_vsync_note_vbl', 0xfffffe000ac2e59c), ('_pong_vsync_mark_state', 0xfffffe000ac26990),
          ('_native_legacy_vsync_notify', 0xfffffe000ac2e678), ('_native_legacy_swap_info_dispatch', 0xfffffe000ac2e8a0),
          ('_native_legacy_relbufinfo_notify_dispatch', 0xfffffe000ac2e780)))
      and expected_args.split().count('vsync=60') == 1,
      'vsync: clock, gate, reports and controls')
check(all(s in kc for s in (b'pong-vsync: PM initial domain=', b'pong-vsync: PM makeUsable retry',
                           b'pmRoot=%u pmDom=0x%x pmMaps=%u pmRetry=%u', b'hw=%u ctrl=%u panel=%u type1=%u')),
      'dev3: real PM domain callback, root sampling and one-shot device request')
check(all(s in kc for s in (b'pong-display2: render %ux%u -> GOP %ux%u', b'ms=%u timed=%u queueUs=%u',
                            b'workUs=%u blitUs=%u maxUs=%u'))
      and b'%s%u=%u,%u->%u,%u' not in kc
      and all(display_report['source_sha256'].get('kits/pong/'+name)==digest for name,digest in (
          ('PongMode.h','eaea9be8ccd4fb69e593117c9183e43879ca2917403b4ae9a5b809f97645cad6'),
          ('PongScanout.h','500ac26a7c9b66ba9f163db28745f80b3624fd3bd24b60faeb99e3418e851e6d'),
          ('PongScale.patch','27a1dccdbfb8d61804b789b65d4d8467378b507ddb85365e85d71fa029efdbd1')))
      and all(any(p.endswith('/' + name) for p in display_report['source_sha256'])
              for name in ('PongScale.patch', 'PongScanout.h', 'PongMode.h'))
      and expected_args.split().count('offline-legacy-unit-scale=1') == 1,
      'display2: pinned scale and scanout, phase timings, no touch coordinate reporting')

check(all(x in kc for x in (b'PongPanelCornerReport', b'_pong_touch_corner_fixture',
                            b'IOMFBSupportsRotation', b'SupportsRotation')) and
      all(('setProperty("' + key + '",kOSBooleanFalse)') in
          (OUT/'tree/build/native-legacy-display/NativeLegacyDisplay.cpp').read_text()
          for key in ('IOMFBSupportsRotation', 'SupportsRotation')) and
      'pong_touch_corner_fixture(corners)' in digitizer and
      'pong_hid_submit(corners' not in digitizer and 'unsigned x = p.x, y = p.y;' in src,
      'rotate1: WS composition, panel-axis HID and synthetic corner report')

inject = (touch.parent/'Gpu/PongInject.c').read_text()
check(all([arg for arg in line if arg.startswith('pong-inject')]==[] for line in boot_lines)
      and '!kauth_cred_issuser(kauth_cred_get()) || !pong_inject_enabled()' in inject
      and inject.count('CTLTYPE_STRING | CTLFLAG_WR | CTLFLAG_LOCKED')==2 and 'CTLFLAG_ANYBODY' not in inject
      and 'if (pong_inject_enabled())' in digitizer and 'if (!pong_touch_input_ready())' in src
      and all(x in kc for x in (b'pong-inject=1',b'pong_kbd_inject',b'pong_touch_inject',b'_pong_keyboard_inject',
          b'Pong Development Keyboard',b'PongKeyboard',b'pong-inject: keyboard started=',
          b'no valid first report',b'auto failed step=',b'HID service timeout'))
      and 'PongDpu::device.snapshot(pongPresented)' in (OUT/'tree/build/native-legacy-display/NativeLegacyDisplay.cpp').read_text(),
      'devscreen: exact boot gate, root-only HID writes, touchfix and DPU readback')
slpi = touch.parent/'Slpi'
check(all(sha((slpi/name).read_bytes()) == digest for name, digest in (
          ('Slpi.cpp','1d0c2b9ae9d6db479ffa6a14f8cc219e9b6e4dcc5616c6bf34d02a8de65e1971'),
          ('SlpiControl.c','edcd4cd77f1298e37164cc7f3933a262a3a9023db32c6bf7e848fe06209721f3'),
          ('SlpiLink.h','61ccf2a9beed89855369dd79aa3b7f4a1b8b62f03389518dc640c052c1bdbc27'),
          ('SlpiPin.h','40e9dc0b9576ff8aab57b03349fa98ee552008f10eb38314af008bc273c88594'),
          ('SlpiRing.h','9895e4f3f6f1814e754b2aa3c8c8ce2b214bcbff1629dc39e9fe08581e847fdf'),
          ('SlpiRoute.h','c37a040d90d85881c41a46f833c601b028a9ddc557d601ad91fe15970c7a0588'),
          ('SlpiShim.h','953e53e9e4f250a0eebd9155ddb9d572d14747b657596f4361ac739b4f6ed21d'),
      ))
      and sorted(p.name for p in touch.parent.rglob('*.c*') if 'slpi_launch(' in p.read_text(errors='ignore'))==['Slpi.cpp','SlpiControl.c']
      and sha((touch.parent/'Wifi/drivers/PongWifi/Route.h').read_bytes())=='5dc1a395c1200b8a632a2da486004b3ae6313981486f2a0aa412272822863812'
      and b'pong-sensord' not in kc and not any('pong_slpi' in arg or 'pong_sensors' in arg for line in boot_lines for arg in line)
      and all(x in kc for x in (b'pongsnsmem',b'pong-slpi: PAS12 cmd=%u',b'QMP load_state slpi',b'Pong SLPI link status',
          b'Pong sensors 1 list 2 accel 4 rotate 8 light 16 proximity 32 brightness')),
      'sensors: pinned SLPI link and Wi-Fi route, no automatic start, root-only controls')
light = touch.parent/'Light'
check(all(sha((light/name).read_bytes()) == digest for name, digest in (
          ('ShengAlsHidService.cpp','92450c08d3a886b455028da348fb9409c028a40c3405378a24dd072045309f91'), ('ShengAlsHidCore.h','9734911df4ce94550675cf8a93423113014f448bac417647f432c23ef142edf0')))
      and display_report['source_sha256'].get('kits/pong/Light/ShengAlsHidService.cpp') == sha((light/'ShengAlsHidService.cpp').read_bytes())
      and all(x in kc for x in (b'_pong_als_report', b'ShengAlsHidService', b'pong-panel: light sensor attached=%u started=%u')),
      "light: UniXNU-sheng's sensor service unchanged, started by the first reading only")
check('volfs_root_union_twin(ndp->ni_vp, volfs_vp)' in (OUT/'tree/.cache/xnu-work/bsd/vfs/vfs_lookup.c').read_text(),
      'file numbers: a directory of both layers of the root has a path')
snap = (cache / 'bsd/kern/kern_exit.c').read_text().split('sysctl_pong_fbsnap SYSCTL_HANDLER_ARGS', 1)[1].split('void\npong_count_summary', 1)[0]
check(all(x in snap for x in ('!kauth_cred_issuser(kauth_cred_get())', 'if (!req->oldptr)',
          'pong_fbsnap_take(&frame, req->oldlen, &reason)', 'SYSCTL_OUT(req, frame, req->oldlen)', 'pong_fbsnap_done();',
          'PFBERR errno=%d reason=%s', 'SYSCTL_OUT(req, msg, (size_t)len)',
          'pong_fbsnap, CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_MASKED,'))
      and 'CTLFLAG_ANYBODY' not in snap and all(x in kc for x in
          (b'_pong_fbsnap_take', b'_pong_fbsnap_done', b'_pong_fbsnap_tag', b'PFB1 540x1206 BGRX', b'panelCRC=%08x',
           b'PFBERR errno=%d reason=%s', b'blank-mismatch', b'replica-mismatch', b'gate-busy'))
      and all('kits/pong/' + p in display_report['source_sha256'] for p in ('PongSnap.patch','PongSnap.h')),
      'fbsnap: root-only explicit binary read, gated idle GOP, checked fill, full-panel CRC and short errors')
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
        if key in props:
            sys.exit('duplicate ADT property')
        props[key] = data[off + 36:off + 36 + length]
        off += 36 + ((length + 3) & ~3)
    kids = []
    for _ in range(nchild):
        kid, off = adt_parse(data, off)
        kids.append(kid)
    return (props, kids), off


root, end = adt_parse(adt)
def panel_keys(tree):
    yield from tree[0]
    for child in tree[1]:
        yield from panel_keys(child)
check(set(panel_keys(root)).isdisjoint({'artwork-device-subtype', 'has-round-cornered-mac-display',
                                        'partially-occluded-display'}),
      'fullscreen: all three notch properties absent throughout the packaged ADT')
check(end == len(adt), f'ADT parses completely ({len(adt)} bytes)')


def node(tree, path):
    for part in path.strip('/').split('/'):
        tree, = (k for k in tree[1] if k[0].get('name', b'').split(b'\0')[0].decode() == part)
    return tree[0]


chosen = node(root, 'chosen')
check(node(root, 'chosen/machine-timeouts').get('debug-ack') == bytes(8), 'a stack recording waits for a core that TrustZone holds (debug-ack 0)')
# Signed SystemOS header #2 is the exact image checked by build1/check-cache.py
# (main 8b1e17c6, subcache .01 7c9b5fa1, SkyLight 331822b1). The in-memory
# facility itself consumes filename, file offset and a 16-byte context.
system_off, system_size = struct.unpack_from('<QQ', vroot, 48)
system_sha = '14330ed990fe7022114b10718f4defe3049d49b6e5d52fd3ac71a487541cd1f3'
profile = tomllib.loads((UNIXNU / 'profiles/os/macos-27.3-26C5035r/profile.toml').read_text())
check(system_size == 544 and system_off == 624 and len(vroot) == 1712
      and vroot[system_off+56:system_off+88].hex() == profile['root']['systemos_image_sha256'] == system_sha
      and sha(vroot) == '081d604406712f06ed958a162a3f8c5bbe6898951b1f75b588f8f95af4714735',
      'metal: root2n signed SystemOS pin for 26C5035r')
check(chosen.get('text-fixups') == (b'dyld_shared_cache_arm64e.01,24dfe68,750200b528008052c946349028e11839,950000b528008052c946349028e11839\0'
                                    b'dyld_shared_cache_arm64e.03,5de5c20,e50304aae40303aae30302aae20301aa,e50304aae40303aae30302aa22008052\0'
                                    b'dyld_shared_cache_arm64e.03,5b6cd98,3f010071e9079f1a0801090a69d42f90,69020034090440f9290200b4294d5639\0'
                                    b'dyld_shared_cache_arm64e.03,5b6cda8,293d5439290100520801090ae87f00b9,0811490a69d42f90293d54390901290a\0'
                                    b'dyld_shared_cache_arm64e.03,5b6cdc0,480100b4081140f9084d40f9e80000b4,e80000b4081140f9084d40f9880000b4\0'
                                    b'dyld_shared_cache_arm64e.03,5b6cdd8,e8179f1ae97f40b90901090ae97f00b9,29019f1a290100121f2003d5e97f00b9\0'
                                    b'dyld_shared_cache_arm64e.03,5d978c8,0001679e0021601ec0000054fd7b43a9,0801669e1fcd40f2c0000054fd7b43a9\0'
                                    b'dyld_shared_cache_arm64e.03,5b20454,20020054e10300aaf00240f9f10317aa,60030054fa0300aa31a28794f90300aa\0'
                                    b'dyld_shared_cache_arm64e.03,5b20464,71e8e1f2301ac1da088e4bf800102e1e,e00316aae10317aae2031aaa03008152\0'
                                    b'dyld_shared_cache_arm64e.03,5b20474,e00317aa0200905203008052040080d2,04008052050080d2060080d2070080d2\0'
                                    b'dyld_shared_cache_arm64e.03,5b20484,050080d2060080d23054f9f210093fd7,00102e1e26090b9480000036c0ae40f9\0'
                                    b'dyld_shared_cache_arm64e.03,5b20494,6001003768bb2ed0082541f91f0500b1,000040f919ba0594e00319aa1ca28794\0'
                                    b'dyld_shared_cache_arm64e.03,5b204a4,41040054,07000014\0'
                                    b'dyld_shared_cache_arm64e.03,5ca8a34,22028052,a2028052\0'
                                    b'dyld_shared_cache_arm64e.01,24e9040,9cb5f997e003003457b6f997a00300b4,20000014e00315aaa2165e95e00314aa\0'
                                    b'dyld_shared_cache_arm64e.01,24e9050,55b6f997f60300aae00315aa415c5e95,a0165e957a000014e00315aa9d165e95\0'
                                    b'dyld_shared_cache_arm64e.01,24e9060,0800639ee00315aa7a465e950000639e,e00314aa9b165e95600a40f98e000014\0'
                                    b'dyld_shared_cache_arm64e.01,24e917c,550900b4340900b4,f5f6ffb4d4f6ffb4\0'
                                    b'dyld_shared_cache_arm64e.01,24e91e4,16000014,98ffff17\0'
                                    b'dyld_shared_cache_arm64e.11,7389ac4,cbce2794,7bd32294\0'
                                    b'appstoreagent,6d3388,412a009021801f91,c12a009021803391\0'
                                    b'dyld_shared_cache_arm64e.40,6d0ffd8,e20314aae40315aa25008052e7223d94,e20314aae40315aa05008052e7223d94\0'
                                    b'dyld_shared_cache_arm64e.40,6d10070,e20315aae40314aa25008052c1223d94,e20315aae40314aa05008052c1223d94\0'
                                    b'dyld_shared_cache_arm64e.17,162dcac,e00314aa14599895a8624db91fc90071,e00314aa1f2003d5a8624db91fc90071\0'
                                    b'Language Chooser,8270,e4720094e0000034e00314aae2031aaa,e472009407000014e00314aae2031aaa\0'
                                    b'Language Chooser,50144,c7700094e0000034e00314aae2031aaa,c770009407000014e00314aae2031aaa\0'),
      'metal: exact SkyLight timeout, QuartzCore BGRA and ROI culling guard fixups in /chosen')
check(chosen.get('text-fixups', b'').count(b'Language Chooser,') == 2,
      'display2: both pinned Language Chooser background selections')
check(all(s in kc for s in (b'_pong_metal_mode', b'pong_metal\0', b'pong-metal\0')),
      'metal: the choice of the Metal driver, kern.pong_metal and pong-metal=')
check(all(s in kc for s in (b'_pong_metal_page', b'_pong_metal_pid')),
      'metal: page attributes and the PID of WindowServer for the drivers')
check(b'_cs_text_fixup_page' in kc, 'metal: the text fixups are applied to code pages')
mm = node(root, 'chosen/memory-map')
check(all(mm.get(n) == bytes(16) for n in ('TrustCache', 'RootPolicies', 'PackedRAMDisk', 'GpuAddon'))
      and 'RAMDisk' not in mm and 'ephemeral-storage' not in chosen,
      'four required handoffs, no ephemeral claim, no dense RAM disk')
defaults = node(root, 'defaults')
check(defaults.get('kern.maxvnodes') == struct.pack('<I', 32768) and defaults.get('vmm-present') == struct.pack('<I', 1),
      '/defaults kern.maxvnodes 32768 (bcm2837 config caps the computed size at 1024) and vmm-present 1')
os_id = b'84581E99-85BE-4957-AC53-2947E887B3E4'
check(os_id in chosen['root-matching'] and all(chosen[k].rstrip(bytes(1)) == os_id
      for k in ('boot-uuid', 'apfs-preboot-uuid')), 'OS UUID remains the root and Preboot identity')
u64 = lambda v: struct.unpack('<Q', v)[0]  # noqa: E731
check(struct.unpack('<I', chosen['chip-id'])[0] == 0x6050, 'chosen/chip-id 0x6050')
check(len(chosen['unique-chip-id']) == 8 and any(chosen['unique-chip-id']), 'chosen/unique-chip-id present and nonzero (value not printed)')
check(u64(chosen['dram-base']) == 0x80000000 and u64(chosen['dram-size']) == 0x80000000, 'dram-base 0x80000000, dram-size 2 GiB (sheng layout)')
check(u64(chosen['darwinboot-memory-size']) == 0x280000000 and
      u64(chosen['darwinboot-memory-floor']) == 0x800000000 and
      chosen['darwinboot-memory-excluded'] == bytes(16 * 128) and
      'darwinboot-memory-outside' not in chosen and 'darwinboot-loader-inputs' not in chosen and
      'hw.memsize' not in defaults and 'maxmem=' not in expected_args,
      '10 GiB high span, 128 final EFI exclusions, no outside adoption or memory limit')
hyp = struct.pack('<32sQQ', b'HYP Reserved', 0x830000000, 0x10000000)
check(fd.count(hyp) == 1 and sha(fd) == 'b509370d31bc052149b785dbd8c7c576080463f3706b7aa93e21efbdc6e4a2bc' and
      all(s in fvmain for s in (b'darwinboot-memory-floor', b'darwinboot-memory-excluded', b'window-auto=0')) and
      all(s in kc for s in (b'excluded memory at 0x', b'darwinboot-memory-excluded', b'PONG memory base=')),
      'pinned FD with HYP reserved, DarwinBoot and XNU exclusion support and memory report')
check([a for a in expected_args.split() if a.startswith('pong-data-ufs')] == ['pong-data-ufs=1'] and
      [a for a in expected_args.split() if a.startswith('pong-run')] == [] and
      expected_args.split().count('data-persist=0') == 1 and 'data-reset' not in expected_args and
      all(s in kc for s in (b'PONG Data: RAM fallback', b'PONG Data: verified root, FUA only',
                            b'PONG Data: marker + APFS valid', b'PONG Data: I/O failure')),
      'dev2: guarded persistent Data with exactly one opt-in and USB shell')
check(all(s in kc for s in (b'PONG Data: verified root, FUA only [24983552,60864512)',
                            b'PONG Data: marker + APFS valid, 136.875 GiB',
                            b'PONG denied %s type=', b'DMA packet changed',
                            b'owner Data: /System/Volumes/VM -> /private/var/vm: %d',
                            b'PONG SHNGROOT v2 pinned')) and
      b'FUA only [23410688,40187904)' not in kc,
      'pmos: exact persistent window, DMA and root guards, VM firmlink')
cpus = node(root, 'cpus')
cpu_nodes = [node(root, f'cpus/cpu{i}') for i in range(8)]
check([struct.unpack('<I', c['reg'])[0] for c in cpu_nodes] == [i << 8 for i in range(8)], 'cpu0-cpu7 reg = MPIDR 0x000-0x700')
check([c['state'].rstrip(b'\0') for c in cpu_nodes] == [b'running'] + [b'waiting'] * 7, 'cpu0 running, cpu1-7 waiting')
check([int.from_bytes(c['cluster-type'], 'little') for c in cpu_nodes] == list(b'EEEEPPPP') and
      all(int.from_bytes(c['timebase-frequency'], 'little') == 19200000 for c in cpu_nodes) and
      node(root, 'psci')['method'].rstrip(b'\0') == b'smc', 'SMP topology EEEEPPPP, 19.2 MHz, PSCI SMC')
bt = node(root, 'arm-io/bluetooth')
check(bt['transport-encoding']==struct.pack('<I',1) and bt['transport-speed']==struct.pack('<I',3200000)
      and all(x in kc for x in (b'cu.BLTH',b'qbt_power_on',b'pong_bt_stats',b'PongBT: H4 ready',
      b'/private/var/root/.pong-bt/bt3-042edd97/lib',b'/private/var/root/.pong-bt/bt3-042edd97/sbin')),
      'BT2: H4 ADT, driver, serial node, counters and isolated overlay paths')
check(sha((cache/'bsd/kern/kern_exit.c').read_bytes()) == '42c885ba2992cb3130d0c04e204bd77dfa098e4746b7c52d0767cbcb6b842115' and
      b'pong_bt_launch' in kc and b'openTimeouts=' in kc and
      all(bytes.fromhex(h) in kc for h in ['31d86d499de134106bd26fbf551d76616fc9d7b1ec4c7b03f72a7dc4dc08c268', '042edd97e842c906664a32b14fed0543616e020d6a57dee42bfc248833295c06', '4b104cff1445c6db59b85d1d81358b4b071f83c38b78d440ff3530d0572f905b']) and
      'no-lc' not in expected_args, 'BT3: verified executable digests, launch telemetry and unchanged enforcement arguments')
intc = node(root, 'arm-io/intc')
check(struct.unpack('<4Q', intc['reg']) == (0x100000, 0x10000, 0x180000, 0x200000) and
      int.from_bytes(intc['redistributor-stride'], 'little') == 0x40000 and
      struct.unpack('<3Q', node(root, 'arm-io')['ranges']) == (0, 0x17000000, 0x1000000),
      'GICv3: distributor 0x17100000, redistributors 0x17180000 + 8 x 0x40000')

print(f'boot.img sha256 {sha(boot)}')
print('RESULT', 'PASS' if not failures else f'FAIL ({len(failures)} checks)')
sys.exit(1 if failures else 0)
