# Firmware changes for the RAM-only stage-2 image

`uefi-pong-unixnu-ram.patch` applies to Chengdong-Yu/uefi-pong 997ae23d. `scripts/apply-uefi-pong-patch.py` (the
board's `[firmware] preflight`) applies it before every firmware build. It refuses to build when uefi-pong is at
another revision, when a patched file is not exactly HEAD plus the patch (a file the patch adds: exactly the patch), when other tracked files changed (except
`build_uefi.py`, uefi-pong's own build script, which UniXNU does not run), when a submodule the build uses is off its
recorded commit or modified, or when a UniXNU file that the two UniXNU patches below touch is not exactly UniXNU HEAD
plus `unixnu-ramdisk-mailbox-address.patch` and then `unixnu-ramdisk-brotli.patch`.
It stays applied;
`git -C <uefi-pong> apply -R <absolute path>/firmware/uefi-pong-unixnu-ram.patch` undoes it (`git -C` reads a relative patch path from inside uefi-pong).

What it changes:

| Change | Why |
| --- | --- |
| BootShim from UniXNU/uefi-sheng e1c225e, mailbox moved to `FD_BASE + FD_SIZE - 0x1000` (0xA73FF000) | Records the UNXNFAT1 payload embedded after the FD. uefi-sheng's 0xA70FF000 is inside "FD Reserved", which Silicium's SEC scans for live XBL code (`PlatformPeiLib/XblProtocols.c`); the last page of the FD copy is erased FVMAIN_COMPACT free space (its files end near 0x113000 of 0x300000), which FV walkers stop before. |
| MemoryMapLib: `"Kernel"` 0xA8000000 + 256 MiB, Reserv | ABL loads the kernel image there (Android's kernel code starts at 0xA8000000 on this phone). The payload is read in place from that range; without the entry RamManagerDxe would offer it to DXE allocations. |
| `PONG_RAM_ONLY=1` leaves out PartitionDxe, SdccDxe, UFSDxe, UsbMassStorageDxe, UsbMsdDxe and the MassStorage and UFPLoader (FFU) applications | Nothing in the image can reach the phone's storage. PartitionDxe would rewrite a damaged GPT. |
| `PONG_UNIXNU_RAMDISK=1` adds UniXNURamDiskDxe, built with the same mailbox, the Kernel region as the only allowed payload range, embedded-only mode and Brotli chunks (`UNIXNU_RAMDISK_BROTLI`, Mu basecore's BrotliCustomDecompressLib linked into this driver alone, with the DXE ExtractGuidedSectionLib in place of SiliciumPkg's PrePi one, whose constructor builds a HOB) | Publishes the payload as a read-only block device, decompressing 1 MiB chunks on demand and checking each Brotli chunk's CRC32. It refuses a mailbox that points outside 0xA8000000-0xB8000000, and never falls back to ABL's `/chosen` initrd (that would be Android's ramdisk), so a bad mailbox means no RAM disk and the UniXNU menu finds no OS. Embedded-only also means it needs no device tree. |
| `PONG_RAM_ONLY=1` puts `pongPkg/RawFiles/uefipil-ram-only.cfg` in the FD as `uefipil.cfg`: pong's file with an empty `[AUTO]` list | PILDxe loads every `[AUTO]` image when it starts and calls a target panic when one fails. pong lists ABL, read from the abl partition, which this image cannot reach: the first RAM boots (image r3, r4) stopped at "Auto processing of uefipil.cfg failed. Calling target panic" and Qualcomm crash-dump mode (photographed 2026-12-20). nabu, garnet, vayu, cepheus, gta4l and r8q ship an empty list, ten more boards none. The other 14 sections stay, so SPSSDxe and the charger driver still find their entries; their loads fail without storage and they report it (the charger shows "Charger FW Missing" for 5 s). |
| MsBootOptionsLib prints a missing boot application's file GUID with `%g` | With the MassStorage and UFPLoader applications left out, BDS's registration error path printed the 16-byte GUID with `%a` (a C string), reading past it until a zero byte (Astra review 4). |

Without the two defines the patched checkout builds uefi-pong's usual driver set, but keeps the new BootShim and the
Kernel reservation (not tested as a standalone uefi-pong build).

`unixnu-ramdisk-mailbox-address.patch` applies to UniXNU (`package/UniXNUPkg`): it lets a board pass
UniXNURamDiskDxe the mailbox address (`UNIXNU_RAMDISK_MAILBOX`), an allowed payload range
(`UNIXNU_RAMDISK_SOURCE_BASE`/`_LIMIT`, end exclusive) and `UNIXNU_RAMDISK_EMBEDDED_ONLY`. Without them the driver
behaves as before (mailbox 0xA70FF000, any range, `/chosen` fallback), so other boards are unchanged.

`unixnu-ramdisk-brotli.patch` (pong-size, 2026-12-20) applies to UniXNU after the mailbox patch. It adds a second
chunk codec to the same UNXNFAT1 container (BootShim reads only the magic, the chunk count and the last table entry,
so it is unchanged): a chunk is `UNXNBRT1`, UINT32 decoded length, UINT32 CRC32 of the decoded bytes, then exactly
what BaseTools `BrotliCompress -q 11` writes (UINT64 decoded size, UINT64 scratch size, the stream). `ramdisk.py`
packs it (`[bootimg.image] ramdisk_compression = "brotli-chunks"`; chunks in parallel, output independent of the job
count) and round-trips every chunk through the BaseTools decoder. The driver (`BrotliChunk.c`) calls brotli's
streaming decoder directly, not EDK II's BrotliUefiDecompress (which writes in 64 KiB blocks without a destination
bound and ASSERTs when its scratch runs out): one call with the chunk length as the output bound, decoder memory
from a 16-byte aligned bump arena over exactly the scratch that frame records (capped at 8 MiB; a frame never
borrows a larger pool left by an earlier chunk, so success does not depend on read order), then BaseLib's
`CalculateCrc32` (gBS->CalculateCrc32 is unavailable until RuntimeDxe runs; this driver publishes from its entry
point). Linking BrotliCustomDecompressLib also runs its constructor, which registers a Brotli GUIDed-section handler
in this driver's own table and installs a 16-byte configuration table entry under the Brotli section GUID (harmless; a library built from the brotli sources alone would avoid it). Any error, short
stream, longer stream or trailing byte fails the read; the cache index is invalidated before each decode. One codec
per payload, chosen by chunk 0. A driver built without `UNIXNU_RAMDISK_BROTLI` refuses a Brotli payload (no block
device), and an old driver fails it in EFI_DECOMPRESS GetInfo. `Test/brotli-chunk-test.c` compiles BrotliChunk.c on
the host against the same brotli sources; the gate requires it to pass on every chunk of the final image (ASan and
UBSan when the container has them), plus corrupt frames and a too-small scratch field that must fail, and checks
that the driver inside the FD (by FFS GUID) is the checked build product.

Size envelope (pong-size, 2026-12-20):

| Bound | Value | Source |
| --- | --- | --- |
| fastboot download | 805,306,368 (`max-download-size` 0x30000000) | ABL, in every pong-try run log |
| ABL decompressed kernel / image | unknown; accepted up to boot.img 54,628,352, span 56,619,344 | root2e-root2k boots |
| firmware Kernel region | 268,435,456 from 0xA8000000 (span at the 0xA8080000 load: 267,911,168) | MemoryMapLib entry above |
| UniXNURamDiskDxe payload | 256 MiB | driver check |

The board guards are the accepted envelope: `max_image_bytes` 54,628,352, `ramdisk_max_bytes` 53,473,280 (span
56,619,344 minus shim 0x150 and FD 3 MiB), gate span 56,619,344. The same 192 MiB payload FAT packs to 53,473,008
bytes as UEFI chunks and 39,554,392 as Brotli q11 chunks (largest decoder scratch 3,348,561 bytes). First Brotli
image (v3big inputs 22579d28, 2026-12-20, `pong-size.v1Um7mGh`, sha256 27cc1ddd...): boot.img 41,320,448, span
42,701,136, payload region 39,555,072, i.e. 13.3 / 13.9 / 13.9 MB under the three guards. The main baseline root2j
(08129149..., UEFI chunks: data end 53,473,195, 85 B before the page that would break the span guard) repacked with
Brotli: data end 39,553,470, the same span and boot.img sizes, 13,919,810 encoded bytes under the payload guard. RAM boot: ABL decompression 7,631 ms (root2g/root2h 10,287/10,299), ExitBootServices to the
first execs (logd, opendirectoryd, UserEventAgent) 44.15 s mean (root2g/root2h 43.94/43.82): the chunk decode costs
about 0.2-0.3 s (one run; root2g and root2h differ by 0.12 s), against 2.66 s less ABL decompression, so userspace
starts about 2.4 s sooner after `fastboot boot`.

The guards went up twice since, each time with a boot on the phone: by 4,091,904 bytes for the apps' prebuilt shaders
(2026-12-23), and by 1 MiB on 2027-01-01, when boot.img had 58,720,256 bytes, one page more than allowed. Its span was
58.0 MB, far from its own guard: what is unpacked in memory hardly grew.

Left as they are, on purpose:
- TLMMDxe, SPIDxe and the other Qualcomm drivers. The same driver set ran on 2026-12-19 to the UniXNU menu and a
  clean power-off, with no reset (a register access to the TrustZone-owned GPIO 28-31 resets the SoC). That shows no
  access on that path, not that the closed drivers never touch those pins: the firmware maps the whole TLMM block,
  and the device tree's `gpio-reserved-ranges = <28 4>` does not bind them. The failure mode is a reset, not a write.
- CapsuleRuntimeDxe: XNU does not call UpdateCapsule, the capsule library is the null one, and a capsule-on-reset
  would go through the stock boot chain, not this RAM-loaded firmware.
- The `Kernel` entry uses `WRITE_BACK_XN` like 15 other entries in pong's map. Silicium defines that macro as plain
  write-back, so the region stays executable in UEFI's page tables; nothing runs there after BootShim copies the FD,
  and no Silicium board uses the `_XP` attribute, so the patch does not introduce it.
- BootShim does not bound its reads of the payload header against the ARM64 image_size. It runs with the MMU off,
  the reads land a few KiB past the FD inside DRAM, the driver now checks the recorded range itself, and the gate
  checks the exact image offline; the shim stays uefi-sheng's tested code apart from the mailbox address.
