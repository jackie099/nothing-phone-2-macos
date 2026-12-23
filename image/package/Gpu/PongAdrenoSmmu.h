/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_ADRENO_SMMU_H
#define PONG_ADRENO_SMMU_H
#include "ArmSmmu4KAudit.h"
#include "ArmSmmu4KStreams.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Stock Cape's num-context-banks-override limits bank indices we can
 * lease. ID1.NUMCB counts implemented banks (22 on Pong). */
enum {PongAdrenoDtContextBanks=21,PongAdrenoStreamSlots=24};

/* ID1 gives the context array base in register pages. The array must
 * fit both its half of the SMMU and Pong's 0x40000-byte, 4K-page window.
 * M1 needs two banks and six independent stream matches. */
static inline int PongAdrenoSmmuFits(unsigned pages,unsigned hw_banks,unsigned hw_groups)
{
    return hw_banks>=2 && hw_banks<=pages && pages+hw_banks<=64 &&
        hw_groups>=6 && hw_groups<=PongAdrenoStreamSlots;
}

typedef enum {PongAdrenoSmmuGpu,PongAdrenoSmmuGmu} PongAdrenoSmmuRole;
typedef struct {
    unsigned attempted,ready,poisoned;
    PongAdrenoSmmuRole role;
    ArmSmmu4KContextConfig context;
    ArmSmmu4KAuditConfig tables;
    ArmSmmu4KStreamState streams;
} PongAdrenoSmmuSession;
typedef struct {
    unsigned phase,must_retain_resources;
    ArmSmmu4KProgramResult context;
    ArmSmmu4KStreamResult streams;
    ArmSmmu4KAuditResult tables;
    ArmSmmu4KStatus cleanup;
} PongAdrenoSmmuResult;

/* Actual Pong GPU SMMU only: physical 0x03da0000/0x40000. It is separate
 * from the applications SMMU used by the working UFS/display drivers.
 * DT mask 0x400 expands to TWO exact SIDs for each role: GPU 0/0x400,
 * GMU 5/0x405. The caller supplies two actually leased slots (not SID=slot)
 * and a leased bank/ASID. Secure and LPAC streams are never taken here.
 *
 * Before calling, platform must establish real power/clocks, stopped masters,
 * exclusive global configuration ownership, context/global fault handlers,
 * Pong ACTLR/SCM setup, and published physical native4KiB table/backing
 * ownership. This module does not establish any of those prerequisites.
 * This API's GPU role requires upper TTBR1. M1 only uses its GMU role
 * (bank 1, TTBR0). NativeAdrenoGpuContext sets up bank 0 separately
 * with TTBR0 and the four GPU/LPAC routes.
 * No bypass or masked route is installed. Unrelated live routes are preserved.
 * All config/table/result/session storage is disjoint and retained. Normal
 * completion and failure BOTH retain resources: a TLB sync is not a DMA drain.
 */
ArmSmmu4KStatus PongAdrenoSmmuStart(const ArmSmmu4KIo *,uint64_t physical,
    PongAdrenoSmmuRole,unsigned bank,const unsigned slots[2],
    const ArmSmmu4KContextConfig *,const ArmSmmu4KAuditConfig *,unsigned budget,
    PongAdrenoSmmuSession *,PongAdrenoSmmuResult *);
ArmSmmu4KStatus PongAdrenoSmmuObserve(const ArmSmmu4KIo *,uint64_t physical,
    const PongAdrenoSmmuSession *,PongAdrenoSmmuResult *);
/* Caller must first prove actual masters stopped. Fault both exact streams
 * before disabling their owned bank. Never releases DMA memory or a lease.
 */
ArmSmmu4KStatus PongAdrenoSmmuStop(const ArmSmmu4KIo *,uint64_t physical,
    unsigned budget,PongAdrenoSmmuSession *,PongAdrenoSmmuResult *);
#ifdef __cplusplus
}
#endif
#endif
