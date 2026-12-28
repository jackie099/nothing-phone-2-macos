# UniXNU-pong (macOS 27.3)

UniXNU device repository for the **Nothing Phone (2)** (codename `pong`, Qualcomm SM8475 / Snapdragon 8+ Gen 1,
12 GB RAM), targeting the `macos-27.3-26C5035r` profile (xnu-12377.121.6, arm64e, Mac17,11).

Local repository of one owner's bring-up; not published.

## Whole-pmos development image (2026-12-21)

**This board enables UFS Data writes and an unauthenticated USB root shell.**
The owner authorized sda14 for macOS. The kernel may write only the provisioned
[24983552,60864512) window in 4096-byte LUN0 sectors. See
`notes/astra-pmos/answer.md` for the build, storage checks and rollback.
The original stage-2 notes and porting record below are historical.

## Original stage-2 RAM image (2026-12-20)

- The kernel holds only the platform expert (ArmDTPlatform), GIC/timer (ArmCpu), corecrypto, pthread and the board
  archive (`package/PongBoardStubs.c`). Device patches: no EL1 physical-timer write (`pong-no-cntp-ctl.patch`) and no
  NVRAM recovery reboot while waiting for a root volume (`stage2-rootless-wait.patch`). It builds and prelinks on
  Linux: `kernel.macho` 142,032,896 bytes, 0 unresolved references, 0 stubbed functions.
- The UEFI is `uefi-pong` with the current DarwinBoot and `firmware/uefi-pong-unixnu-ram.patch` (see
  `firmware/README.md`): no partition, SD/UFS or USB mass-storage drivers, no FFU or mass-storage apps, ABL's kernel
  region reserved, and UniXNURamDiskDxe reading a compressed payload embedded after the FD.
- The boot image (`fastboot boot` only) carries BootShim + FD + the 192 MiB payload FAT as 1 MiB UEFI-compressed
  chunks: 41,267,200 bytes. `scripts/verify-pong-image.py` (51 checks) passes. Expected on screen: UEFI, then the
  UniXNU menu, then XNU's verbose console ending at `pong: no root device yet; recovery boot disabled, still waiting`.
- **The historical stage-2 build had no storage driver.** There is no `[userdata]` range, and
  `[os_overrides]` removes the profile's `[userdata]` windows: the phone has no macOS partition, and its
  `userdata` (Android) and `pmos` (postmarketOS) partitions must not be touched.

## Inputs

| Input | Source |
| --- | --- |
| UniXNU | `../UniXNU` (UniXNU/UniXNU 185d7bab plus local Linux-toolchain changes and `firmware/unixnu-ramdisk-mailbox-address.patch`) |
| SoC layer | Emilelu/UniXNU-sm8475-common @85c4ea4 (`feeds.toml`) |
| UEFI | Chengdong-Yu/uefi-pong 997ae23d (Mu-Silicium `pongPkg`) |
| IPSW | `UniversalMac_27.3_26C5035r_Restore.ipsw` (profile URL) |

Hardware facts (memory map, CPU IDs, framebuffer) were read from our phone; see the comment at the top of
`dts/pong.dts`.

## Build (Linux, in the `unixnu-xnu-toolchain:4` container)

```sh
cd ../UniXNU
./unixnu defconfig pong_macos_defconfig -D ../UniXNU-pong
./unixnu fetch -D ../UniXNU-pong
./unixnu status --json -D ../UniXNU-pong --os macos-27
./unixnu build kernel -D ../UniXNU-pong --os macos-27 --ipsw <ipsw> -j 60
```

Firmware, in a container with `iasl`, `nasm` and LLVM 18 (`pong-uefi-builder:1` here):

```sh
./unixnu build firmware -D ../UniXNU-pong --uefi <uefi-pong checkout> --clang-bin /usr/lib/llvm-18/bin -j 60
```

Payload and boot image (`unixnu-xnu-toolchain:4`, Mu BaseTools on `PATH` for TianoCompress). The unique-chip-id
seed is private: keep it in a file outside any repository.

```sh
export UNIXNU_UNIQUE_CHIP_ID="$(cat <private seed file>)" UNIXNU_DTB=<uefi-pong>/Resources/DTBs/pong.dtb
./unixnu build payload -D ../UniXNU-pong
./unixnu bootimg -D ../UniXNU-pong --uefi <uefi-pong checkout>
python3 ../UniXNU-pong/scripts/verify-pong-image.py   # paths inside assume the /work mount; exits 1 on any failure
```

## USB port as a host (2026-12-29, not tried on the phone yet)

`package/Usb/Host` is Chengdong-Yu/UniXNU-pong's host mode (93c2abb, `drivers/PongUsb`) beside our device mode. It is off twice: without the boot
arguments `pong_usb_host=1` and `pong-active=1` nothing of it runs, and with them only `sysctl kern.pong_usb_host` (`package/Adsp/PongUsbRole.c`) turns it on. What it
touches, who switches the 5 V and the first test: `docs/upstream-parts.md`.

`PongUsbHost.cpp` (only its log lines mended), `PongUsbUcsi.*`, `QcomUcsi.h`, `PongUsbIdentityDma.h`, `GeniI2c.*` and
`scripts/usb-xhci-26C5035r.json` are theirs unchanged, `PongHostPhy.h` and `PongHostRole.h` theirs with the changes named at the top of each,
`scripts/build-pong-usb-host.py` comes from their two build scripts.

## Licences to watch

GPL-2.0-only is fine for this private image but limits what of it may be given to others:

- `package/Usb/Host/PongHostPhy.h` and `PongHostRole.h` (since 2026-12-29), compiled into `PongUsb.o`. Everything else in `package/Usb` is
  BSD-2-Clause-Patent.
- The files of `package/Gpu` that say so in their first lines: the video decoder's (`Iris`) and `PongAdrenoCpProfile.h`.

## Guides

- [Port a device](https://unixnu.com/porting/steps), [macOS profile](https://unixnu.com/porting/macos)
- [Device repository](https://unixnu.com/porting/device-repository), [Device tree](https://unixnu.com/porting/device-tree)
- Porting record: `porting.toml`
