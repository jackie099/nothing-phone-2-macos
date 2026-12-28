# Our kernel changes against UniXNU's

State of 2026-12-29. Read in the code, not in descriptions. Nothing in the column "verdict" has run on the phone yet unless it says so.

| Short name | Repository | Commit |
|---|---|---|
| base | UniXNU/UniXNU, what this kernel is built from (cannot be changed from `image/`) | 185d7ba, 2026-12-19 |
| U | UniXNU/UniXNU | 45d3308, 2026-12-28 |
| A | UniXNU/Adreno740 | 9bf9160 |
| CPU | UniXNU/ArmCpu | eac4e92 (we build 1e2da726) |
| C | Chengdong-Yu/UniXNU-pong, the same phone | 93c2abb |
| S | UniXNU-sheng, SM8550 tablet | 10ff217 |

## Taken now

| What | From | Commit here |
|---|---|---|
| GPU driver core, 15 files of `package/Gpu/Native`: IFPC off before a context switch (#43), a wait for the panel is never given up early (#48), UBW0 (#44) | A 9bf9160, before 0bd6c5e | 7000037 |
| Restart and shutdown: the missing reference of the root vnode | U `patches/xnu-12377/rootvnode-union-refcount.patch` 4a9aab7 | 20d520d |
| A page that cannot be decrypted ends the program, no endless fault | U `patches/xnu-12377/vm-apple-protect-decrypt-err.patch` e1a0c0b | 20d520d |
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
- Why it is off: with power management alive macOS can sleep the whole system, and `arm64_prepare_for_sleep` has no way back here. S has a hook for
  that (`sheng-platform-sleep.patch`, C carries it too), we do not. Test it alone, with `pmset -a disablesleep 1` set before.

## Kernel sources in `image/xnu`

| File | What it does | Upstream | Verdict |
|---|---|---|---|
| `bsd/kern/ubc_subr.c` | text fixups with a right code hash | U `profiles/os/macos-27.3-26C5035r/patches/xnu-12377/cshash-timebase-fixup-revalidation.patch` a722990 | same already, plus 2 lines for the Metal switch; goes with a new base |
| `bsd/kern/kern_event.c` | work loops | U `kqueue-wl-discover-only.patch` 4a9aab7 | branch uni-display |
| `bsd/kern/hvg_sysctl.c` (now only in pong-reset.patch) | which programs see a virtual machine | U `macos-vmm-present-proc-filter.patch` cf924b2 | keep: a boot argument cannot hold "AirPlay Receiver" (space), and only 51 of 1000 bytes are free |
| `bsd/kern/sys_sched.c`, `osfmk/kern/sched_clutch.*`, `thread_group.c`, `BCM2837.h` | Edge scheduler for 4+3+1, X2 for WindowServer | S `zzyf-sheng-amp` 4177b21, `zzzzzzzzzzz-sheng-edge-matrix` 875bfbd, `sheng-edge-prime-cpu` 4839727; C `macos-sm8475-prime-core` | keep: measured here (104-108 fps while dragging). S fits 3+4+1 and game threads, C has no Edge scheduler |
| `bsd/sys/spawn_internal.h` | posix_spawn attributes of macOS 27 | S `zzzz-sheng-ipados27-bringup` b4e949d (`psa_from_darwin26`); U has only `macos-kqworkloop-limits` | keep: same result in 21 lines |
| `bsd/skywalk/os_sysctls_private.h` | version of the statistics | nothing | keep |
| `pexpert/pexpert/GearImage.h` | pictures in read-only data | U `native-rodata-segment.patch` 2f32611 | goes with a new base (needs a newer XnuPrelink) |
| `osfmk/kern/assert.h`, `lock_rw.h`, `sched_hygiene.h` | debug checks off when compiled | U `kperf-static-if-builtin-args.patch` 8b3aae6, S boot arguments in the kernel | keep: no kernel text is rewritten at boot |
| `osfmk/kern/debug.c`, `osfmk/console/serial_console.c` | panic record, RAM log, watchdog, USB console | U `native-dt-panic-region.patch` 4ed86f6; C panic-recovery, startup-checkpoints, serial-reboot | keep: ours outlives a reset and is the live console |
| `osfmk/vm/vm_pageout.c` (now only in pong-reset.patch) | memory compressor not bound to the A510 cores | nothing; Apple's boot argument `vmcomp_ecluster=0` does the same | keep the 3 lines |
| `osfmk/arm64/machine_routines.c` | virtual timer only, cores that are off, clock without a system call | C `macos-virtual-timer-only.patch` has the first | keep |

## Patches in `image/patches/xnu-12377`

| Patch | Upstream | Verdict |
|---|---|---|
| kernel-stack-shift | S ipados27-bringup | same already |
| pong-no-cntp-ctl | C macos-virtual-timer-only | same already |
| pong-userland-sysctls | S lockdown_mode.c | same already |
| pong-aes | C macos-software-aes-start | same idea, other names: no benefit |
| pong-root | S, C `native_source_storage_start` | keep our guard "expected verified read-only OS"; also holds the fixes above |
| pong-managed-wc | S has the same rule for managed pages, but cleans the cache before the TLB is flushed | keep: black-piece fix, measured |
| pong-bt-overlay | C macos-bluetooth-runtime | branch uni-parts |
| pong-dyld-flags-commpage | nothing | does nothing without `dyld_flags`; the number of patches is pinned, so it goes with a new base |
| pong-smp, -smp-first, -smp4 | CPU, C ArmCpu | keep: start of the cores as this phone needs it (retry of CPU_ON) |
| stage2-rootless-wait, pong-touch-abort, pong-gpu-abort, pong-ramlog*, pong-systrace, pong-bootcount, pong-probe, pong-usb-console, pong-metal-observe, pong-dev-controls, pong-vsync, pong-reset, pong-fbsnap, pong-nmetal | nothing that does the same | keep |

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
| `PongCoreOff.c`, `package/Smp` | CPU #14, #15, #18: PSCI idle, 64 interrupt slots, defaults | keep: CPU #14 needs kernel hooks of S. #16 is with uni-display |
| Power key, panel sleep | C `macos-physical-buttons-start`, `PongPower` | keep, compared in outline only |

## The next base

Moving the base from 185d7ba to 45d3308 is the largest "take theirs" that is left. It has to be done on the build host. It removes
`ubc_subr.c`, the change in `GearImage.h`, pong-dyld-flags-commpage and the three fixes in pong-root.patch, and brings `jetsam-thread-wake-guard`,
`prelinked-corecrypto-start`, `shared-region-size`, `macos-addon-sbin`, `macos-materialize-library-apple` and the prelink roots of 11f8d60.
Whole files in `image/xnu` silently undo what a newer UniXNU changes in them: look at each of the 14 again then.

## Open decisions

- `no-lc` / `zzyc-owner-skip-launch-constraints`, U `csops-entitlements-teamid` e1a0c0b, C `stock-system-policy` and `macos-kernel-text-policy`: they loosen
  protections of macOS.
- C `macos-lse-atomics` with `sm8475-machine-flags` (atomic instructions instead of loops, whole kernel) and S `HAS_16BIT_ASID` (fewer TLB flushes with
  more than 255 programs): real gains are possible, both need a measurement.
- U, macOS side: no SecureToken for a password change (3f02e34, 68ce043), PowerLog restart after unlocking (44ed3bf), Spotlight off (f56bff4).

No kernel patch taken so far is GPL-2.0-only.
