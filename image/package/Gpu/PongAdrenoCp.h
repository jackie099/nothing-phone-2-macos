/* SPDX-License-Identifier: MIT */
#pragma once
#include "PongAdrenoGmu.h"
#include "NativeAdrenoUserClient.h"
struct PongCpOps {
    NativeAdrenoRingIo registers;
    ArmSmmu4KIo smmu;
    void (*record)(const char *,unsigned,uint64_t,uint64_t);
};
/* prepare is called while GX and the CM3 are still stopped; nothing published.
 * start requires the actual GMU power ACK, GX OOB and START ACK. */
IOReturn PongAdrenoCpPrepare(const PongCpOps *);
IOReturn PongAdrenoCpStart(PongGpuGmuDevice *);
bool PongAdrenoCpQuiesce();
bool PongAdrenoCpStopContext();
/* For a while without power (PongGpuPark.inc). Park: nothing runs, no interrupt handler is inside or comes; Unpark takes that back with
 * the power still on. PassIrq: the GPU's interrupt at the controller. Translate: the GPU's bank of the SMMU anew, with CX up and before
 * the GMU's next start. Resume: after it, everything of the CP; the ring's memory, the microcode and the ZAP authorization are still
 * there. True: done. */
bool PongAdrenoCpPark();
bool PongAdrenoCpUnpark();
void PongAdrenoCpPassIrq(bool on);
bool PongAdrenoCpTranslate();
bool PongAdrenoCpResume(PongGpuGmuDevice *);

IOReturn PongAdrenoCpPublishOffscreen();
