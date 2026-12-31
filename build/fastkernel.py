"""Build host: make a track build its image from a finished firmware pack, with the kernel section uncompressed.

  make.py calls apply() on the new track before it writes the pins. By hand:  fastkernel.py TRACK_DIR UNIXNU_DIR CHAIN PACK

Every replacement must fit exactly once. Changes: the firmware (a copy inside the track, listed in scripts/uefi.sha256), bootimg.py
of the track's UniXNU, the gate and the chain.
"""
import hashlib
import json
from pathlib import Path
import re
import shutil
import struct
import sys

OLD_FD = 'b509370d31bc052149b785dbd8c7c576080463f3706b7aa93e21efbdc6e4a2bc'
FAST_FD = '0a0c4e25da481828dc343a49cc5d695785189a8ccd990439f6a09e3a1e10895b'  # the firmware of the image that works
FD = 'Build/pongPkg/DEBUG_CLANGPDB/FV/SILICIUM_UEFI.fd'
GATE = 'scripts/verify-pong-root-image.py'
TEXT_OFFSET = 0x80000
# Firmware switches the gate must find exactly as the pack was built. None: a pack without the switch is fine too.
SWITCHES = {'PONG_BOOT_LOG': None, 'PONG_FAST_TEXT': '1', 'PONG_NO_HOTKEY_WAIT': '1', 'PONG_FAST_SEC': None, 'PONG_NO_FILL': None,
            'PONG_FAST_DECODE': None, 'PONG_READ_AHEAD': None, 'PONG_FLUSH_TOUCHED': None}


def swap(text, *pairs):
    for old, new in pairs:
        assert text.count(old) == 1, (text.count(old), old[:90])
        text = text.replace(old, new)
    return text


def sha(data):
    return hashlib.sha256(data if isinstance(data, bytes) else Path(data).read_bytes()).hexdigest()


def bootimg(text):
    """scripts/unixnu/bootimg.py: a text offset for the shim, and an uncompressed kernel that ABL can start (whole pages)."""
    return swap(
        text,
        ('def compile_shim(uefi, base, size, requires_header, scratch):\n',
         'def compile_shim(uefi, base, size, requires_header, scratch, text_offset=None):\n'
         '    """text_offset: the ARM64 header\'s, for a bootloader that starts the kernel uncompressed (default: the firmware\'s address)."""\n'),
        ("f'-DREQUIRES_KERNEL_HEADER={int(requires_header)}', source, '-o', obj], capture=True)",
         "f'-DREQUIRES_KERNEL_HEADER={int(requires_header)}',\n"
         "         *([] if text_offset is None else [f'-DKERNEL_TEXT_OFFSET={text_offset:#x}']), source, '-o', obj], capture=True)"),
        ("struct.unpack_from('<QQ', shim, 8) != (base, len(shim) + size)):",
         "struct.unpack_from('<QQ', shim, 8) != (\n            base if text_offset is None else text_offset, len(shim) + size)):"),
        ("        raise Error('the ARM64 image header does not describe the shim plus the firmware volume')\n",
         "        raise Error('the ARM64 image header does not describe the text offset and the shim plus the firmware volume')\n"),
        ("            shim = compile_shim(uefi, base, size, requires_header, scratch)\n",
         "            shim = compile_shim(uefi, base, size, requires_header, scratch, image.get('kernel_text_offset'))\n"),
        ("        kernel = (gzip.compress(combined, mtime=0) if compression == 'gzip' else combined) + tree\n",
         "        if compression == 'none':\n"
         "            # The bootloader sees a plain ARM64 Image, copies the whole section to its kernel base + text offset and looks for the\n"
         "            # device tree behind image_size. In whole pages, so that the copy ends where the section does.\n"
         "            if not requires_header or image.get('kernel_text_offset') is None:\n"
         "                raise Error('an uncompressed kernel needs an ARM64 header and [boot_image] kernel_text_offset')\n"
         "            if len(combined) % 8 or struct.unpack_from('<Q', combined, 0x10)[0] != len(combined):\n"
         "                raise Error('image_size does not lead to an aligned device tree')\n"
         "            kernel = combined + tree\n"
         "            kernel += bytes(-len(kernel) % image['pagesize'])\n"
         "        else:\n"
         "            kernel = gzip.compress(combined, mtime=0) + tree\n"),
        ("        report.update(ramdisk_encoding=encoding, ramdisk_decoded_bytes=decoded_size)\n",
         "        report.update(ramdisk_encoding=encoding, ramdisk_decoded_bytes=decoded_size, kernel_compression=compression,\n"
         "                      kernel_text_offset=image.get('kernel_text_offset'))\n"),
        ("    elif kernel != combined + tree:\n",
         "    elif (kernel[:len(combined)] != combined or kernel[len(combined):len(combined) + len(tree)] != tree or\n"
         "          kernel[len(combined) + len(tree):] != bytes(-len(combined + tree) % page)):\n"))


def switches(effective):
    """The pack's firmware switches. Unknown ones are refused: PONG_LZ4 for one needs a gate that decodes LZ4 chunks."""
    own = {k: v for k, v in effective.items() if k.startswith('PONG_') and k not in ('PONG_RAM_ONLY', 'PONG_UNIXNU_RAMDISK', 'PONG_INITRD_DISK_ENABLED')}
    assert set(own) <= set(SWITCHES) and all(v in ('0', '1') for v in own.values()), own
    assert all(own.get(k) == want for k, want in SWITCHES.items() if want) and 'PONG_BOOT_LOG' in own, own
    return {k: own[k] for k in SWITCHES if k in own}


def brotli_volume(text):
    """The gate of a pack whose firmware volume is packed with Brotli (PONG_FAST_SEC): the same comparison, another unpacker."""
    return swap(
        text,
        ('import lzma\n', ''),
        ("LZMA_GUID = uuid.UUID('EE4E5898-3914-4259-9D6E-DC7BD79403CF').bytes_le\n",
         "BROTLI_FV_GUID = uuid.UUID('3D532050-5CDA-4FD0-879E-0F7F630D5AFB').bytes_le\n\n\n"
         "def brotli_volume(data):\n"
         '    """UINT64 decoded size, UINT64 scratch size, stream; unpacked by the BaseTools decoder, which fails on a damaged stream."""\n'
         "    with tempfile.TemporaryDirectory() as folder:\n"
         "        Path(folder, 'packed').write_bytes(data)\n"
         "        subprocess.run([str(codec.basetool('BrotliCompress', UNIXNU)), '-d', '-o', f'{folder}/plain', f'{folder}/packed'],\n"
         "                       check=True, stdout=subprocess.DEVNULL)\n"
         "        plain = Path(folder, 'plain').read_bytes()\n"
         "    size, scratch = struct.unpack_from('<QQ', data)\n"
         "    if size != len(plain) or not 0 < scratch <= 32 << 20:\n"
         "        raise SystemExit(f'FAIL Brotli volume header: {size} bytes, {scratch} scratch, decoded {len(plain)}')\n"
         "    return plain\n"),
        ('if kind == 0x02 and sec[hdr:hdr + 16] == LZMA_GUID:', 'if kind == 0x02 and sec[hdr:hdr + 16] == BROTLI_FV_GUID:'),
        ('inner = lzma.decompress(sec[data_off:], format=lzma.FORMAT_ALONE)', 'inner = brotli_volume(sec[data_off:])'),
        ("'the LZMA-compressed FV inside the FD", "'the Brotli-compressed FV inside the FD"))


def gate(text, fd, own):
    """verify-pong-root-image.py: the same span, device tree, sizes and addresses, found in an uncompressed kernel section."""
    if own.get('PONG_FAST_SEC') == '1':
        text = brotli_volume(text)
    return swap(
        text,
        ('gzip span + appended DTB;', 'uncompressed ARM64 Image (the span) + appended DTB;'),
        ("DEFINES = {'PONG_RAM_ONLY': '1', 'PONG_UNIXNU_RAMDISK': '1', 'PONG_INITRD_DISK_ENABLED': '0'}\n",
         "DEFINES = {'PONG_RAM_ONLY': '1', 'PONG_UNIXNU_RAMDISK': '1', 'PONG_INITRD_DISK_ENABLED': '0',\n"
         "           " + ', '.join(f"'{k}': '{v}'" for k, v in own.items()) + "}\n"
         f"TEXT_OFFSET = {TEXT_OFFSET:#x}  # ABL copies an uncompressed ARM64 Image to its kernel base + text_offset; gzip kernels always went to + 0x80000\n"),
        ("stream = zlib.decompressobj(16 + zlib.MAX_WBITS)\n"
         "span = stream.decompress(boot[4096:4096 + h['kernel_size']])\n"
         "check(stream.eof and stream.unused_data == dtb, f'kernel = gzip(span) + Resources/DTBs/pong.dtb (sha {sha(dtb)[:12]})')\n",
         "kernel = boot[4096:4096 + h['kernel_size']]\n"
         "dtb_at = kernel.rfind(dtb)\n"
         "span, tail = kernel[:max(dtb_at, 0)], kernel[dtb_at + len(dtb):]  # the span's length comes from here, never from its own header\n"
         "check(dtb_at > 0 and dtb_at % 8 == 0 and kernel.count(dtb) == 1 and h['kernel_size'] % 4096 == 0 and len(tail) < 4096 and not any(tail),\n"
         "      f'kernel = span + Resources/DTBs/pong.dtb (sha {sha(dtb)[:12]}) + zeros to a whole page')\n"
         "check(kernel[:2] != b'\\x1f\\x8b' and kernel[:16] != b'UNCOMPRESSED_IMG' and kernel[56:60] == b'ARM\\x64' and len(boot) >= 4096 + len(kernel) == 4096 + h['kernel_size'],\n"
         "      'ABL sees an uncompressed ARM64 Image: no gzip and no patched-kernel mark, nothing to inflate')\n"),
        ("    shim = compile_shim(UEFI, FD_BASE, FD_SIZE, True, Path(scratch))\n",
         "    shim = compile_shim(UEFI, FD_BASE, FD_SIZE, True, Path(scratch), TEXT_OFFSET)\n"),
        ("check({0x315441464E584E55, 0x314B44524E584E55, FD_BASE} <= literals, 'shim holds the UNXNFAT1/UNXNRDK1 magics and FD_BASE')\n",
         "# \"ldr x5, =FD_BASE\" is assembled to this movz, once for the copy and once for the branch. (The FD_BASE literal that this check found\n"
         "# before was the header's text offset.)\n"
         "to_fd = struct.pack('<I', 0xD2A00000 | FD_BASE >> 16 << 5 | 5)\n"
         "check({0x315441464E584E55, 0x314B44524E584E55} <= literals and FD_BASE & 0xFFFF == 0 and shim.count(to_fd) == 2,\n"
         "      'shim holds the UNXNFAT1/UNXNRDK1 magics, copies to FD_BASE and branches there')\n"),
        ("check(span[56:60] == b'ARM\\x64' and text_offset == FD_BASE, f'ARM64 header, text_offset {text_offset:#x} = FD_BASE')\n",
         "check(span[56:60] == b'ARM\\x64' and text_offset == TEXT_OFFSET == LOADS[1] - LOADS[0],\n"
         "      f'ARM64 header, text_offset {text_offset:#x}: ABL loads it at {LOADS[1]:#x}, as a gzip kernel')\n"),
        ("check(image_size <= MAX_SPAN, f'runtime span {image_size} <= guard {MAX_SPAN}')\n",
         "check(image_size <= MAX_SPAN, f'runtime span {image_size} <= guard {MAX_SPAN}')\n"
         "# ABL's reference source puts its device tree 2 MiB and two pages below the end of the region and refuses a larger image.\n"
         "check(LOADS[1] + h['kernel_size'] <= KERNEL_REGION[1] - (2 << 20) - 2 * 4096, f'the copied section ends at {LOADS[1] + h[\"kernel_size\"]:#x}, below the device tree area')\n"),
        ("boot_report['header_version'] == 4 and boot_report['ramdisk_encoding']",
         "boot_report['kernel_compression'] == 'none' and boot_report['kernel_text_offset'] == TEXT_OFFSET and\n"
         "      boot_report['header_version'] == 4 and boot_report['ramdisk_encoding']"),
        (OLD_FD, fd))


def chain(text, track, listing, count, fd, bootimg_sha, more):
    """The track's chain script: firmware and packer pinned like the other inputs, the pack mounted, the number of checks."""
    passes = re.findall(r'''test "\$\(grep -c '\^PASS ' "\$logs/image\.log"\)" = (\d+)\n''', text)
    assert len(passes) == 1
    old = f'''test "$(grep -c '^PASS ' "$logs/image.log")" = {passes[0]}\n'''
    return swap(
        text,
        (f'fd=uefi-pong/{FD}\n', f'fd=$track/uefi/{FD}\n'),
        (f'    echo "{OLD_FD}  $fd" | sha256sum -c --strict -\n',
         f'    echo "{fd}  $fd" | sha256sum -c --strict -\n'
         f'    echo "{listing}  $scripts/uefi.sha256" | sha256sum -c --strict -\n'
         '    (cd "$track/uefi" && sha256sum -c --strict --quiet "$scripts/uefi.sha256")\n'
         f'    test "$(find "$track/uefi" -type f | wc -l)" = {count}\n'
         '    test -z "$(find "$track/uefi" ! -type f ! -type d)"\n'
         f'    echo "{bootimg_sha}  $cli/scripts/unixnu/bootimg.py" | sha256sum -c --strict -\n'),
        ('        for path in uefi-pong ref/Mu-pong.img ',
         '        mounts+=(--mount "type=bind,src=$track/uefi,dst=/work/uefi-pong,readonly")\n'
         '        for path in ref/Mu-pong.img '),
        (old, old.replace(passes[0], str(int(passes[0]) + more))))


def apply(track, unixnu, chain_file, pack):
    """Returns the board files that changed, as make.py's storage() does."""
    track, unixnu, chain_file, pack = map(Path, (track, unixnu, chain_file, pack))
    listing = (pack / 'uefi.sha256').read_bytes()
    rows = [line.split('  ./') for line in listing.decode().splitlines()]
    assert not (track / 'uefi').exists() and sorted(n for _, n in rows) == sorted(
        str(p.relative_to(pack / 'files')) for p in (pack / 'files').rglob('*') if not p.is_dir())
    for digest, name in rows:
        target = track / 'uefi' / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(pack / 'files' / name, target)
        assert sha(target) == digest, name
    (track / 'scripts/uefi.sha256').write_bytes(listing)
    fd = sha(track / 'uefi' / FD)
    assert fd == FAST_FD, f'{pack} holds another firmware ({fd}): test it, then change FAST_FD'
    own = switches(json.loads((track / 'uefi/Build/pongPkg/DEBUG_CLANGPDB/.unixnu-defines.json').read_text()))
    packer, board = unixnu / 'scripts/unixnu/bootimg.py', track / 'board-pmos'
    packer.write_text(bootimg(packer.read_text()))
    (board / GATE).write_text(gate((board / GATE).read_text(), fd, own))
    for path in (packer, board / GATE):
        compile(path.read_text(), str(path), 'exec')
    chain_file.write_text(chain(chain_file.read_text(), track, sha(listing), len(rows), fd, sha(packer),
                                len(own) + 6))  # a check for each switch, the plain Image, the device tree area, debug-ack, light, file numbers, refused programs (image/scripts)
    print(f'firmware {fd[:16]} from {pack.name}, {len(rows)} files, kernel section uncompressed, switches: '
          + ' '.join(k[5:].lower() for k, v in own.items() if v == '1'))
    return {f'./{GATE}'}


if __name__ == '__main__':
    print(*apply(*sys.argv[1:]))
