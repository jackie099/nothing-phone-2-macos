/*
 * Copyright (c) 2016 Apple Inc. All rights reserved.
 */
/* Changed in December 2026 for the port to the Nothing Phone (2): not the file as Apple published it (XNU 12377.121.6). */

#ifndef _PEXPERT_ARM_BCM2837_H
#define _PEXPERT_ARM_BCM2837_H

#define NO_MONITOR 1
#define NO_ECORE 1
/*
 * pong (SM8475): four Cortex-A510 and four fast cores, so the Edge scheduler with one pset per core type.
 * HAS_CLUSTER and HAS_IPI stay off: MPIDR Aff1 is the core number here, and Apple's IPI and cluster power
 * registers do not exist. Boot-arg pong-edge=0 reports one core type again (ml_parse_cpu_topology()).
 */
#define __ARM_AMP__ 1

#define BCM2837
#define ARM_ARCH_TIMER

#define __ARM_ARCH__              8
#define __ARM_VMSA__              8
#define __ARM_VFP__               4
#define __ARM_COHERENT_CACHE__    1
#define __ARM_DEBUG__             7
#define __ARM64_PMAP_SUBPAGE_L1__ 1

/* Native ARMv8.1+ targets select PAN explicitly; the original A53 target has none. */
#if defined(XNU_NATIVE_PAN) && XNU_NATIVE_PAN
#define __ARM_PAN_AVAILABLE__      1
#endif

/*
 * arm64e on a non-Apple ARMv8.3 CPU: pointer authentication uses the
 * architectural key registers (see HAS_NATIVE_PAC in arm64/pac_asm.h).
 */
#if defined(__arm64e__)
#define HAS_APPLE_PAC             1
#define HAS_NATIVE_PAC            1
#endif

#ifndef ASSEMBLER
#define PLATFORM_PANIC_LOG_DISABLED
/* Apple CPMU registers are implementation defined; counters stay off and
 * this only sizes the per-CPU counter state. */
#define CPMU_PMC_COUNT 10
#endif /* ! ASSEMBLER */

#if defined(XNU_ARM64_16K_PAGES) && XNU_ARM64_16K_PAGES
/* Optional native 16 KiB CPU granule with independent 47-bit user / 39-bit kernel L1. */
#undef __ARM64_PMAP_SUBPAGE_L1__
#define __ARM_16K_PG__                 1
#define HAS_ARM_INDEPENDENT_TNSZ       1
#define __ARM64_PMAP_KERN_SUBPAGE_L1__ 1
#define ARM_PARAMETERIZED_PMAP         1
#endif

#endif /* ! _PEXPERT_ARM_BCM2837_H */
