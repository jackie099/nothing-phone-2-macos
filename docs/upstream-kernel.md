# Our kernel changes against UniXNU's

State of 2026-12-29. Read in the code, not in descriptions. The kernel on 45d3308 ran on the phone that day: `pong-desk45d-dev7-pmos.u4TJvzxg`, 8 cores, work loops and
locks right, 109 fps while dragging, Bluetooth, sleep and power key.

| Short name | Repository | Commit |
|---|---|---|
| U | UniXNU/UniXNU, what this kernel is built from, see "The base" (185d7ba of 19 December up to the tag `works-2026-12-29b`) | 45d3308, 2026-12-28 |
| A | UniXNU/Adreno740 | 9bf9160 |
| CPU | UniXNU/ArmCpu | eac4e92 (we build 3c8744f) |
| C | Chengdong-Yu/UniXNU-pong, the same phone | 93c2abb |
| S | UniXNU-sheng, SM8550 tablet | 10ff217 |

## Taken now

The three from U below came with the base later that day; our copies in `pong-root.patch` are gone.

| What | From | Commit here |
|---|---|---|
| GPU driver core, 15 files of `package/Gpu/Native`: IFPC off before a context switch (#43), a wait for the panel is never given up early (#48), UBW0 (#44) | A 9bf9160, before 0bd6c5e | 7000037 |
| Restart and shutdown: the missing reference of the root vnode | U `patches/xnu-12377/rootvnode-union-refcount.patch` 4a9aab7 | 20d520d |
| A page that cannot be decrypted ends the program, no endless fault | U `patches/xnu-12377/vm-apple-protect-decrypt-err.patch` e1a0c0b | 20d520d |
| The end of a shutdown and restart: which firmware call for which request | S `package/BootPower.h` 9c92108, unchanged; `Sleep/PongPower.c` installs it | 11bea4f |
| Battery levels for macOS: warning at 10 %, critical at 2 %, only without a cable | S `package/ShengBattmgr.c` 1bed824 | 11bea4f |
| Priority for reading swap back, also with `native-ufs-root=1` | U `patches/xnu-12377/swapin-io-priority.patch` ffab0a3 | 20d520d |
| Event sources that never ran (see below), off without `pong-active=1` | C `patches/xnu-macos27/pong/macos-usb-host-port-callbacks.patch` 2a4103b | bddeeae |

### Event sources that never run: I/O Kit's power management is dead on our phone

`IOWorkLoop::eventSourcePerformsWork()` compares two member functions. Our compiler has no `__builtin_load_member_function_pointer`, both sides are
the same jump (`IOEventSource::checkForWork_vfpthunk_`, seen in our `IOWorkLoop.cpo`), so every source without `kActive` is passive and its
`checkForWork()` is not called by the loop. The base excepts only `IOInterruptEventSource` and `AppleUSBRequestCompleter`.
- Seen on the phone: `pmRoot=0 pmState=0 pmCaps=0x0 pmCalls=0` in the saved `kern.pong_vsync_stats`, `IOPowerManagement = {CapabilityFlags=0,
  CurrentPowerState=0}` for the display. The requests stay in `IOPMRequestQueue`. `PongVsync` works around it.
- In our kernel the same holds for `IOCommandQueue`, `IOPMPowerStateQueue`, `IO80211EventSource`, `IOWorkQueue` (Bluetooth),
  `IOHIDAsyncReportQueue`, `IOSkywalk*Queue`, `IOUserNetwork*Queue`, `IOAVIISAudioDMAEventSource`. Whether one of them explains a problem we have
  (Bluetooth nudge, Wi-Fi rejoin) is not known.
- With power management alive macOS can sleep the whole system. Since 30 December the way back exists: S's hook (`sheng-platform-sleep.patch`) and
  our wake sources (`image/package/Sleep`): the power key, by its interrupt through PDC and arbiter and by a look at it once a second, and macOS's
  planned wake-ups (alarms, housekeeping), for which S has no driver at all. `kern.pong_sleep=1` arms them;
  macOS is still told not to sleep (`pmset -a disablesleep 1`) until a real press of the key has been seen to wake the phone.
- Three things S does not have, all needed here: `IOService::PMinit` asks the same compiler question about `powerChangeDone`, so the root domain
  never heard that its own change was done and hung half asleep (`fPCDFunctionOverride`); `PSCI CPU_ON` for a core that went off by itself; the
  clock over a sleep, which comes from the counter (`osfmk/kern/clock.c`), not from an RTC read.
- The same compiler question in `IOPMrootDomain.cpp` keeps drivers' own `systemWillShutdown` from being called at a shutdown. Not changed.

## Kernel sources in `image/xnu`

| File | What it does | Upstream | Verdict |
|---|---|---|---|
| `bsd/kern/ubc_subr.c` | text fixups with a right code hash | U `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/cshash-timebase-fixup-revalidation.patch` a722990 | came with the base, ours is gone; `tests/system/ref/ubc_subr.c` has the piece that the test runs |
| `bsd/kern/kern_event.c` | work loops | U `kqueue-wl-discover-only.patch` 4a9aab7 | theirs, but for one condition (end of "The base") |
| `bsd/kern/hvg_sysctl.c` (now only in pong-reset.patch) | which programs see a virtual machine | U `macos-vmm-present-proc-filter.patch` cf924b2 | keep: a boot argument cannot hold "AirPlay Receiver" (space), and only 51 of 1000 bytes are free |
| `bsd/kern/sys_sched.c`, `osfmk/kern/sched_clutch.*`, `thread_group.c`, `BCM2837.h` | Edge scheduler for 4+3+1, X2 for WindowServer | S `zzyf-sheng-amp` 4177b21, `zzzzzzzzzzz-sheng-edge-matrix` 875bfbd, `sheng-edge-prime-cpu` 4839727; C `macos-sm8475-prime-core` | keep: measured here (104-108 fps while dragging). S fits 3+4+1 and game threads, C has no Edge scheduler |
| `bsd/sys/spawn_internal.h` | posix_spawn attributes of macOS 27 | S `zzzz-sheng-ipados27-bringup` b4e949d (`psa_from_darwin26`); U has only `macos-kqworkloop-limits` | keep: same result in 21 lines |
| `bsd/skywalk/os_sysctls_private.h` | version of the statistics | nothing | keep |
| `pexpert/pexpert/GearImage.h` | pictures in read-only data | U `native-rodata-segment.patch` 2f32611 | came with the base, ours is gone |
| `osfmk/kern/assert.h`, `lock_rw.h`, `sched_hygiene.h` | debug checks off when compiled | U `kperf-static-if-builtin-args.patch` 8b3aae6, S boot arguments in the kernel | keep: no kernel text is rewritten at boot |
| `config/MASTER.arm64.bcm2837` (in `pong-root.patch`) | the size of the kernel's tables: Apple's `medium msgb_large` for Macs | U `bcm2837-machine-config.patch`: `xsmall msgb_small`, what Apple has for watches and phones; O, S and C raise only the number of files kept known (32768), O offers 131072 (#229) | keep, and offer to U: it is the cause of what the others raise one by one |
| `osfmk/kern/debug.c`, `osfmk/console/serial_console.c` | panic record, RAM log, watchdog, USB console | U `native-dt-panic-region.patch` 4ed86f6; C panic-recovery, startup-checkpoints, serial-reboot | keep: ours outlives a reset and is the live console |
| `osfmk/vm/vm_pageout.c` (now only in pong-reset.patch) | memory compressor not bound to the A510 cores | nothing; Apple's boot argument `vmcomp_ecluster=0` does the same | keep the 3 lines |
| `osfmk/vm/vm_compressor.c` (only in pong-root.patch) | how many pages may be compressed: twice the memory for 8 to 32 GB, as on other Macs, not once | nothing; Apple's boot argument `kern.compressor_pool_multiplier=2` does the same, but the boot line has no room | keep the one line |
| `osfmk/arm64/machine_routines.c` | virtual timer only, cores that are off, clock without a system call | C `macos-virtual-timer-only.patch` has the first | keep |

## Patches in `image/patches/xnu-12377`

| Patch | Upstream | Verdict |
|---|---|---|
| kernel-stack-shift | S ipados27-bringup | same already |
| pong-no-cntp-ctl | C macos-virtual-timer-only | same already |
| pong-userland-sysctls | S lockdown_mode.c | same already |
| pong-aes | C macos-software-aes-start | same idea, other names: no benefit |
| pong-root | S, C `native_source_storage_start` | keep our guard "expected verified read-only OS"; also holds C's fix for the event sources and the size of the compressor |
| pong-managed-wc | S has the same rule for managed pages, but cleans the cache before the TLB is flushed | keep: black-piece fix, measured |
| pong-bt-overlay | C macos-bluetooth-runtime | keep, see `upstream-parts.md` |
| pong-dyld-flags-commpage | nothing | gone with the base: nothing passes `dyld_flags`, and the gate refuses a boot entry that would |
| pong-smp, -smp-first, -smp4 | CPU, C ArmCpu | keep: start of the cores as this phone needs it (retry of CPU_ON) |
| stage2-rootless-wait, pong-touch-abort, pong-gpu-abort, pong-ramlog*, pong-bootcount, pong-probe, pong-usb-console, pong-page-attributes, pong-dev-controls, pong-vsync, pong-reset, pong-fbsnap, pong-nmetal | nothing that does the same | keep |

## GPU kernel driver, clocks, heat, sleep

| Part | Upstream | Verdict |
|---|---|---|
| `Native/*` | A | taken; what still differs: GPU start through our own hook, own user client, A730 offsets, page table switch by the CP, memory that is not coherent, error codes for the Metal driver |
| `PongAdrenoGmu.c`, `Hfi.c`, `Power.c`, `Zap.c`, `Smmu.*` | C, same origin | keep: ours adds IFPC, a way back to the boot level after a refused vote, a check of the whole voltage table. C adds overclock and the highest corner: never |
| `PongAdrenoClocks.c` | C | keep: ours keeps what was on before, so that a restart can undo it |
| `PongAdrenoCp.cpp`, `PongAdrenoPlatform.cpp` | C | keep, compared in outline only: ours restarts the GPU after a hang through A's `native_adreno_set_restart` hook; C marks it dead |
| `PongAdrenoCpProfile.h` | C and Nothing's kernel: `RBBM_CLOCK_CNTL3_TP0` 0x22222222; ours and Linux (a730): 0x22220222 | open question, a register value: left as it runs. C also saves 4 GMEM range registers |
| `PongGovernor.h`, `PongGpuFreq.*` | C `PongAdrenoDcvs.h` | keep: C holds the top level while anything draws and stops for good after one failed vote |
| `PongCpuPolicy.h`, `PongCpuFreq.c` | C `drivers/ArmCpu/PongCpuPolicy.h`, S CpuFreqProbe | keep: C writes the L3 block 0x17d90000, which resets this phone, and uses the turbo rows |
| `PongHeat*`, `PongTemps*` | C nothing, S ThermalProbe for another chip | keep |
| `PongCoreOff.c`, `package/Smp` | CPU #14, #15, #18: PSCI idle, 64 interrupt slots, defaults | keep: CPU #14 needs kernel hooks of S. #16 (an interrupt that never ends) came with 3c8744f |
| Power key, panel sleep | C `macos-physical-buttons-start`, `PongPower` | keep, compared in outline only |

## The base: 45d3308

Since 2026-12-29 the kernel is built from UniXNU of 28 December. Its tracks have a root of their own on the build host, `~/pong-uefi-work/unibase2-home`, which looks like
the home directory to all scripts: base45d (the starting point), src45d (the workspace of build.py) and desk45d (the finished track). build.py has its name (`HOME`), and
`tools/pong-loop` knows it from the name of the track (`ROOTS`), where check.py takes it from. Both must say the same, or pong-loop looks for the image in another root.

| Root | Patches | For |
|---|---|---|
| `unibase2-home` | 203: without pong-systrace and pong-metal-observe, with pong-page-attributes | this source |
| `unibase-home` | 204 | the tag `works-2026-12-29c` |
| the home directory | 197, on 185d7ba (merge7p, merge8p) | the tag `works-2026-12-29b` |

The number and the names of the patches are pinned in the base, so a patch that comes or goes needs a new one: change `start.patch` and the numbers and lists
at the top of `start.py`, give the root another name there and here, copy the folder `build/45d3308` and the old root's `docker-limits` into it, and run
`HOME=~/pong-uefi-work/NEW nice python3 -IB start.py checkout copy warm pins chain` (7 minutes). Then renew the two lists below, `HOME` in build.py, and in the gate in
`image/scripts` the digests of the kernel files that `pins` prints. Two roots can build tracks of the same name at the same time: the names of the chain's
containers end with the root's name, and build.py waits until no other quick build (`loop.py build`) runs.

| | |
|---|---|
| `build/45d3308/unixnu.patch` | our changes to UniXNU's own scripts for the Linux build host |
| `build/45d3308/start.py`, `start.patch` | made the starting point base45d from merge7p, step by step: `start.py checkout copy warm pins chain`. The kit (`loop/kit`) comes from `unibase-home`; one line in it is new: a whole board from build.py may bring folders that the base has not |
| `build/programs.py` | part of the kit there (`loop/kit/programs.py`), called when the gate was edited: when the gate names another digest for one of our own programs, the trust list and everything that names it follow |
| `build/expect.py` | part of the kit there (`loop/kit/expect.py`): a check that counts what is ours counts one more when the board has one more, each with its name |
| `build/base.sha256` | the files of base45d (its `scripts/board-pmos.sha256`). `pong-nmetal.patch` has the digest of ours, so that it is not sent: the kit writes the driver's sizes into its own |
| `build/xnu.sha256` | the kernel file that each whole file in `image/xnu` was made from. make.py refuses when the base has another one |

The next move can go the same way: another folder beside `build/45d3308`, new names for the three tracks, and both images side by side until the phone has run the new one.
With the first start of this kernel `/Library/Apple` became a real folder on the phone's Data (6ee8c56 below); images on 185d7ba still start with that.

### What UniXNU did in the nine days between the two

| Commits | For us |
|---|---|
| a722990 time base in corrected pages | replaces our `ubc_subr.c`: byte for byte the same after our patches |
| 2f32611, c0748a3, efe5ea3 `__NATIVE_RODATA` | replaces our `GearImage.h`: read-only data that does not fit the hole of the kernel collection gets a segment of its own, not writable |
| ffab0a3 swapped pages first | replaces our copy in pong-root.patch |
| 4a9aab7 eight kernel patches | the root vnode replaces ours; new: jetsam wakes a thread only when it is there, corecrypto starts from the collection, memory statistics for the host, wired memory. `kqueue-wl-discover-only` replaces ours but for one condition (below) |
| e1a0c0b | the page that cannot be decrypted replaces ours; new: size of the shared region. **Not taken:** `csops-entitlements-teamid`, it loosens a protection |
| 6ee8c56 | new: `/Library/Apple` becomes a real folder on Data, once, before launchd (boot argument `materialize-library-apple=0` leaves it) |
| 44ed3bf | new: System and Data are one volume group with file numbers that do not collide. Its PowerLog job is not in our image |
| 11f8d60 | new: Apple's smbfs, Compression and triggers are in the kernel, so SMB shares can be mounted |
| 2521bdf Touch ID | only the folder `/usr/libexec` in `macos-addon-sbin`; the daemon is not in our image |
| 8ae7372 ArmCpu 3c8744f | #16 (an interrupt that never ends) replaces ours; #15 off here: interrupts between cores through SPIs 1004 and up, `armcpu-spi-ipi=1` turns it on |
| 24d4779 ArmDTPlatform, 6a8a363, 0531d41 | come along: power of USB hosts, device hooks, nodes of a board. Our device tree is the same byte for byte |
| 0c125dc, 05f072f, afbbc2c, 45d3308 GopFramebuffer | **not taken**, stays at 8bb92fc: 4000 lines for several layers that our PongVsync, PongScale and PongSnap patches do not fit |
| NativeMetal, Adreno740, AppleKeyStoreState | ours are repositories of their own, NativeMetal 19d7e70 and Adreno740 9bf9160 are in already |
| 3f02e34, 68ce043, f56bff4, 484b8a6, 07ff703, fd2836f | jobs of macOS itself, not in our image; see "Open decisions" |
| 378599e Ath12k, 1c3b641, 5533147, 5bb9d48 music, 988d8af, d87c345, deffe51, ccd2dc1, 191a210, f897a13, ef97191, fed8ee0, "device records" | nothing for this phone |

What stays ours in `kern_event.c`, one condition: UniXNU makes the thread that `dispatch_sync` names the tentative owner of the work loop. It holds an inner
queue and not the loop, and an owner stops the workers; `tests/system/workloop.c` shows calls that then wait for ever. We accept the question and note no owner.

## Looked at and not needed

- C `macos-lse-atomics` with `sm8475-machine-flags` (atomic instructions instead of loops): our kernel is built for arm64e and has them already. Counted in
  the kernel of 31 December: 7,645 `ldadd`/`swp` and 779 `cas` against 105 `ldxr`, part of which wait for an event on purpose.
- S `HAS_16BIT_ASID` (fewer TLB flushes with more than 255 programs): `vm.pmap_asid_flushes` rises by 25 a second at rest and by 231 while three
  programs start, with 560 programs running. That is far below a thousandth of the processor.

## Open decisions

- `no-lc` / `zzyc-owner-skip-launch-constraints`, U `csops-entitlements-teamid` e1a0c0b, C `stock-system-policy` and `macos-kernel-text-policy`: they loosen
  protections of macOS.
- U, macOS side: no SecureToken for a password change (3f02e34, 68ce043), PowerLog restart after unlocking (44ed3bf), Spotlight off (f56bff4).

No kernel patch taken so far is GPL-2.0-only.
