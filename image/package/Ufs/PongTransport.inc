// board/package/Ufs/ common transport for ONE of PongProbe.cpp or NativeUfs.cpp.
// Derived from pong 3b0cf3e. No power driver, other SMMU client, or generic write support.
// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <IOKit/IOService.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <libkern/c++/OSData.h>
#include <kern/debug.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <pexpert/pexpert.h>
#include <vm/vm_kern.h>
#include "PmosGate.h"
#include "PongSlots.h"
namespace {
#include "RootTransportLayout.h"
#include "RootDiagnostics.h"
#include "TransferPoll.h"
#include "SmmuTakeover.h"
static UfsRootDiagnostics gRootDiagnostic;
struct UfsHost {
  OSSharedPtr<IOMemoryMap> hcMap, smmuMap;
  uintptr_t hc = 0, smmu = 0, cb = 0;
  IOBufferMemoryDescriptor *dma = nullptr;
  uint8_t *virt = nullptr;
  uint64_t phys = 0, blocks = 0;
  PongSlots slots;       // who has which commands, with their part of the DMA pages, or everything
  PongFlag ready, poisoned;
  uint64_t writeLba = 0; // one synchronous WRITE(10) in slot 0, by whoever has everything
};
static UfsHost gHost;
static uint32_t read32(uintptr_t base, unsigned offset) {
  return *reinterpret_cast<volatile uint32_t *>(base + offset);
}
static void write32(uintptr_t base, unsigned offset, uint32_t value) {
  __asm__ volatile("dsb sy" ::: "memory");
  // Qualcomm firmware can trap SMMU writes. Its register emulator does
  // not reliably decode a store sourced from WZR/XZR (Linux arm-smmu.c's
  // QCOM_DUMMY_VAL workaround documents this). SCTLR must really receive
  // zero, so move the value into a writable GPR before the actual store.
  // An early-clobber output cannot be allocated to the zero register;
  // retaining the explicit MOV also prevents constant folding to STR WZR.
  uint32_t registerValue;
  __asm__ volatile("mov %w0, %w1\n\tstr %w0, [%2]"
                   : "=&r"(registerValue)
                   : "r"(value), "r"(base + offset)
                   : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static uintptr_t mapPhys(uint64_t base, uint64_t size, OSSharedPtr<IOMemoryMap> &keep) {
  OSSharedPtr<IOMemoryDescriptor> memory(IOMemoryDescriptor::withPhysicalAddress(base, size, kIODirectionInOut), OSNoRetain);
  if (memory) keep = OSSharedPtr<IOMemoryMap>(memory->map(kIOMapAnywhere | kIOMapInhibitCache), OSNoRetain);
  return keep ? keep->getVirtualAddress() : 0;
}
static IOReturn recordTransport(IOReturn result, uint32_t ocs) {
  gRootDiagnostic.result = static_cast<uint32_t>(result); gRootDiagnostic.ocs = ocs;
  gRootDiagnostic.hcs = read32(gHost.hc, 0x30);
  gRootDiagnostic.hce = read32(gHost.hc, 0x34);
  gRootDiagnostic.doorbell = read32(gHost.hc, 0x58);
  gRootDiagnostic.interrupt = read32(gHost.hc, 0x20);
  gRootDiagnostic.list = uint64_t(read32(gHost.hc, 0x50)) | (uint64_t(read32(gHost.hc, 0x54)) << 32);
  gRootDiagnostic.runStop = read32(gHost.hc, 0x60);
  gRootDiagnostic.ahit = read32(gHost.hc, 0x18);
  for (unsigned i = 0; i < 5; ++i) gRootDiagnostic.uic[i] = read32(gHost.hc, 0x38 + i * 4);
  if (gHost.smmu && gHost.cb) {
    gRootDiagnostic.gfsr = read32(gHost.smmu, 0x48);
    gRootDiagnostic.gsyn = read32(gHost.smmu, 0x54);
    gRootDiagnostic.fsr = read32(gHost.cb, 0x58);
    gRootDiagnostic.fsyn = read32(gHost.cb, 0x68);
    gRootDiagnostic.far = uint64_t(read32(gHost.cb, 0x60)) | (uint64_t(read32(gHost.cb, 0x64)) << 32);
  }
  return result;
}
static void cacheCivac(const void *start, size_t size) {
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + size;
  for (uintptr_t at = reinterpret_cast<uintptr_t>(start) & ~uintptr_t(63); at < end; at += 64)
    __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static void cacheInvalidate(const void *start, size_t size) {
  __asm__ volatile("dsb sy" ::: "memory");
  uintptr_t end = reinterpret_cast<uintptr_t>(start) + size;
  for (uintptr_t at = reinterpret_cast<uintptr_t>(start); at < end; at += 64)
    __asm__ volatile("dc ivac, %0" :: "r"(at) : "memory");
  __asm__ volatile("dsb sy" ::: "memory");
}
static void hostWrite(unsigned offset, uint32_t value) { write32(gHost.hc, offset, value); }
// SMMUv2 CBn_FSR fault bits (MULTI, SS, UUT, ASF, TLBLKF, TLBMCF, EF, PF, AFF, TF), as Linux ARM_SMMU_CB_FSR_FAULT and
// the other pong drivers. FORMAT (bits 10:9) is not a fault: it reads 0b10 once CBA2R.VA64 is set (seen: 0 -> 0x400
// after configuration, global FSR 0, NOP IN response written by DMA).
static constexpr uint32_t kSmmuFsrFault = 0xc00001feU;
#include "RootQueue.h"
#include "UfsTiming.h"

static_assert(kDataMax == pmos::sector * pmos::maxBlocks, "wrong DMA geometry");
static void denyPacket(const char *where,const uint8_t *u) {
  panic("PONG denied %s type=%x lun=%u op=%x lba=%u count=%u",where,
        u[0],u[2],u[16],pmos::be(u+18),(unsigned(u[23])<<8)|u[24]);
}
#include "PongCommands.h"

static bool transportFailure(const char *why) {
  gHost.ready = false;
  // No panic, reset, retry or DMA release after a timeout. The controller
  // may still own the allocation. Preserve evidence and let BSD continue.
  char text[2400];
  formatUfsRootDiagnostics(text, sizeof(text), gRootDiagnostic, why, "PONG_UFS TRANSPORT");
  IOLog("%s\nPONG_UFS: no media published; continue boot\n", text);
  return false;
}

// Validate the static DT against constants. Read the DT node, not the platform root provider.
static bool pongDT() {
  IORegistryEntry *node=IORegistryEntry::fromPath("/arm-io/ufshc",gIODTPlane);
  if (!node) return false;
  auto prop = [node](const char *key, const void *v, unsigned len) {
    OSData *p=OSDynamicCast(OSData,node->getProperty(key));
    return p && p->getLength()==len && !memcmp(p->getBytesNoCopy(),v,len);
  };
  auto q=[&](const char *k,uint64_t v){return prop(k,&v,sizeof(v));};
  auto w=[&](const char *k,uint32_t v){return prop(k,&v,sizeof(v));};
  const char name[]="qcom,sm8475-ufshc";
  bool ok=prop("compatible",name,sizeof(name)) &&
    q("pong,ufs-hc-base",0x1d84000) && q("pong,ufs-hc-size",0x3000) &&
    q("pong,gcc-ufs-page",0x187000) && q("pong,smmu-base",0x15000000) &&
    q("pong,smmu-size",0x100000) && w("pong,smmu-stream-id",0xe0) &&
    w("pong,smmu-context-banks",78) && w("pong,smmu-match-groups",120) &&
    w("pong,ufs-spi",265);
  node->release();
  return ok;
}

// 1 passive clocks/host, 2 add passive SMMU plan, 3 quiesce/map/NOP, 4 capacity, 5 reads.
// Return true only for the final stage. No second attempt or DMA release.
static bool hostBringUp(unsigned stage) {
  static bool tried;
  if (stage<1 || stage>5 || __atomic_exchange_n(&tried,true,__ATOMIC_ACQ_REL)) return false;
  if (!pongDT()) return transportFailure("missing/wrong ADT");
  IOLog("PONG step %u GCC before MMIO\n",stage);
  OSSharedPtr<IOMemoryMap> keep;
  uintptr_t base=mapPhys(0x184000,0x4000,keep); // page containing 0x187000 on 16K XNU
  if (!base) return transportFailure("GCC map");
  auto gcc=[base](unsigned off){return read32(base+0x3000,off);};
  uint32_t p=gcc(4),a=gcc(0x18),b=gcc(0x20),c=gcc(0xd4);
  IOLog("PONG gdsc=%x axi=%x ahb=%x aggr=%x tx=%x rx=%x/%x unipro=%x ice=%x aux=%x\n",
        p,a,b,c,gcc(0x24),gcc(0x28),gcc(0xc0),gcc(0x64),gcc(0x6c),gcc(0xa4));
  if (!(p>>31) || !(a&b&c&1) || p==~0U || a==~0U || b==~0U || c==~0U)
    return transportFailure("GCC inactive");
  sampleClocks(gcc);
  gRootDiagnostic.stage = "controller map";
  gHost.hc = mapPhys(0x01d84000, 0x3000, gHost.hcMap);
  if (!gHost.hc) return transportFailure("controller map");
  survey.sys1us=read32(gHost.hc,0xc0);
  gRootDiagnostic.cap = read32(gHost.hc, 0);
  gRootDiagnostic.version = read32(gHost.hc, 8);
  recordTransport(kIOReturnNotReady, 15);
  const auto &r=gRootDiagnostic;
  uint32_t tm=read32(gHost.hc,0x78);
  IOLog("PONG cap=%x ver=%x hce=%x hcs=%x db=%x tm=%x is=%x rsr=%x ahit=%x\n",
        r.cap,r.version,r.hce,r.hcs,r.doorbell,tm,r.interrupt,r.runStop,r.ahit);
  if (!r.version || r.version==~0U || !r.cap || r.cap==~0U || !(r.hce&1) ||
      (r.hcs&15)!=15 || tm || r.doorbell || (r.interrupt&kUfsFatalStatus))
    return transportFailure("controller unavailable");
  if (stage==1) return false;
  gRootDiagnostic.stage = "DMA allocation";
  gHost.dma = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
    IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) | IOOptionBits(kIOMemoryMapperNone), kDmaBytes, 4096);
  if (!gHost.dma || !gHost.slots.make()) return transportFailure("DMA allocation");
  gHost.virt = static_cast<uint8_t *>(gHost.dma->getBytesNoCopy());
  IOByteCount contiguous = 0;
  gHost.phys = gHost.dma->getPhysicalSegment(0, &contiguous, kIOMemoryMapperNone);
  gRootDiagnostic.dma = gHost.phys; gRootDiagnostic.contiguous = contiguous;
  IOLog("PONG DMA phys=%llx contiguous=%llu need=%u\n",(unsigned long long)gHost.phys,
        (unsigned long long)contiguous,unsigned(kDmaBytes));
  if (!gHost.virt || !gHost.phys || (gHost.phys & 4095) || gHost.phys > UINT64_MAX-kDmaBytes || contiguous < kDmaBytes ||
      (!(gRootDiagnostic.cap & 0x01000000) && gHost.phys + kDmaBytes > 0x100000000ULL))
    return transportFailure("DMA address/contiguity");
  bzero(gHost.virt, kDmaBytes); cacheCivac(gHost.virt, kDmaBytes);
  const char *why=nullptr;
  // Assumption for this reduced build: one Apps-SMMU client only.
  IOLog("PONG before Apps SMMU plan\n");
  gRootDiagnostic.stage = "SMMU plan";
  gHost.smmu = mapPhys(0x15000000, 0x100000, gHost.smmuMap);
  if (!gHost.smmu) return transportFailure("SMMU map");
  auto read = [](unsigned offset) { return read32(gHost.smmu, offset); };
  uint32_t id0=read(0x20);
  gRootDiagnostic.smmuId1 = read(0x24); gRootDiagnostic.smmuId2 = read(0x28);
  unsigned rawBanks = gRootDiagnostic.smmuId1 & 255, rawGroups = id0 & 255;
  IOLog("PONG_UFS: SMMU id0=%08x id1=%08x id2=%08x HW banks=%u groups=%u effective banks=%u groups=%u\n",
        id0, gRootDiagnostic.smmuId1, gRootDiagnostic.smmuId2, rawBanks, rawGroups,
        rawBanks < 78 ? rawBanks : 78, rawGroups < 120 ? rawGroups : 120);
  if (rawGroups>120) return transportFailure("cannot audit all stream groups");
  if (stage>=3) {
    gRootDiagnostic.stage="quiesce firmware queue";
    if (!hostStopQueue(&why)) return transportFailure(why);
  }
  UfsSmmuPlan plan = planUfsSmmu(0xe0, gHost.phys, kDmaBytes, read, 78, 120);
  gRootDiagnostic.smmuSlot = plan.slot; gRootDiagnostic.smr = plan.smr; gRootDiagnostic.s2cr = plan.s2cr;
  if (plan.error) return transportFailure(plan.error);
  IOLog("PONG_UFS: SID e0 slot=%u firmware-bank=%u target-bank=%u action=%s\n",
        plan.slot, plan.previousBank, plan.bank,
        plan.migrate ? "migrate exact firmware mapping" : plan.reuse ? "reuse bypass" : "install exact mapping");
  if (stage==2) return false;
  IOLog("PONG queue stopped, before SID migration\n");
  gHost.cb = gHost.smmu + (plan.pages + plan.bank) * 4096;
  gRootDiagnostic.gfsrBefore = read32(gHost.smmu,0x48);
  gRootDiagnostic.fsrBefore = read32(gHost.cb,0x58);
  IOLog("PONG SMMU before gfsr=%x fsr=%x\n",gRootDiagnostic.gfsrBefore,gRootDiagnostic.fsrBefore);
  if (gRootDiagnostic.gfsrBefore || (gRootDiagnostic.fsrBefore & kSmmuFsrFault))
    return transportFailure("prior SMMU fault");
  if (read32(gHost.hc,0x58) || read32(gHost.hc,0x78) || (read32(gHost.hc,0x60)&1))
    return transportFailure("not quiesced before SMMU");
  gRootDiagnostic.stage = "SMMU stream configuration";
  why = configureUfsSmmu(plan, 0xe0, read, [](unsigned offset, uint32_t value) { write32(gHost.smmu, offset, value); });
  gRootDiagnostic.smr = read(0x800 + 4 * plan.slot); gRootDiagnostic.s2cr = read(0xc00 + 4 * plan.slot);
  gRootDiagnostic.cbar = read(0x1000 + 4 * plan.bank); gRootDiagnostic.cba2r = read(0x1800 + 4 * plan.bank);
  gRootDiagnostic.sctlr = read32(gHost.cb, 0);
  if (why) return transportFailure(why);
  IOLog("PONG_UFS: exact SID e0 context ready bank=%u VA64=1; real register readback complete\n", plan.bank);
  gRootDiagnostic.stage = "request list start";
  if (!hostStartQueue(&why)) return transportFailure(why);
  gRootDiagnostic.stage = "NOP OUT";
  if (hostNop() != kIOReturnSuccess) return transportFailure("NOP OUT");
  if (read32(gHost.smmu,0x48) || (read32(gHost.cb,0x58) & kSmmuFsrFault)) {
    recordTransport(kIOReturnIOError,0);
    return transportFailure("SMMU fault after NOP");
  }
  IOLog("PONG NOP OK gfsr=%x fsr=%x\n",read32(gHost.smmu,0x48),read32(gHost.cb,0x58));
  if (stage==3) return false;
  uint32_t power = 0, scsi = 0;
  gRootDiagnostic.stage = "power mode query";
  if (hostQueryRead(3, 2, &power) != kIOReturnSuccess) return transportFailure("power mode query");
  gRootDiagnostic.power = power;
  IOLog("PONG power=%x\n",power);
  if (power!=0x11) {
    // As Linux and the original pong transport: one START STOP UNIT (ACTIVE) to the UFS Device W-LUN. The first
    // LUN0 command afterwards may report UNIT ATTENTION; the TEST UNIT READY loop below absorbs it.
    gRootDiagnostic.stage = "wake device";
    uint8_t ssu[6] = {0x1b, 0, 0, 0, 0x10, 0};
    if (hostScsi(pmos::deviceWlun, ssu, 6, false, 0, 500000, &scsi) != kIOReturnSuccess)
      return transportFailure("START STOP UNIT");
    IOSleep(50);
    uint32_t after = 0;
    gRootDiagnostic.stage = "power mode after wake";
    if (hostQueryRead(3, 2, &after) != kIOReturnSuccess) return transportFailure("power mode query after wake");
    gRootDiagnostic.power = after;
    IOLog("PONG wake: power %x -> %x\n", power, after);
  }
  bool turOk=false;
  gRootDiagnostic.stage = "LUN 0 ready";
  for (unsigned attempt = 0; attempt < 20 && !gHost.poisoned; ++attempt) {
    uint8_t tur[6] = {};
    if (hostScsi(0, tur, 6, false, 0, 200000, &scsi) == kIOReturnSuccess) { turOk = true; break; }
    IOSleep(10);
  }
  if (!turOk) return transportFailure("LUN 0 not ready");
  gRootDiagnostic.stage = "READ CAPACITY";
  uint8_t capacity[10] = {0x25};
  if (hostScsi(0, capacity, 10, true, 8, 200000, &scsi) != kIOReturnSuccess) return transportFailure("READ CAPACITY");
  uint32_t last = loadBe32(gHost.virt + kDataOffset), blockSize = loadBe32(gHost.virt + kDataOffset + 4);
  if (uint64_t(last)+1 != pmos::capacity || blockSize!=pmos::sector)
    return transportFailure("wrong LUN0 capacity");
  IOLog("PONG capacity LUN0 last=%u block=%u\n",last,blockSize);
  if (stage==4) return false;
  gRootDiagnostic.stage="read-only DME survey";
  if (!sampleLink()) {
    gHost.poisoned=true;
    recordTransport(kIOReturnIOError,15);
    return transportFailure("DME_GET did not complete cleanly");
  }
  const uint32_t *v=survey.mib;
  IOLog("PONG UFS valid=%x error=%x connected=%u/%u active=%u/%u gear=%u/%u series=%u pwr=%x TX=%s RX=%s core/axi=%u unipro=%u ice=%u sys1us=%u\n",
        survey.valid,survey.error,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],
        linkMode(v[7]&15),linkMode(v[7]>>4),survey.hz[0],survey.hz[1],survey.hz[2],survey.sys1us);
  gHost.blocks=pmos::capacity;
  gHost.ready=true;
  // Paired size sweep on the immutable OS, before Data can arm. Keep
  // original single-slot pacing. Counter deltas isolate the observable
  // doorbell interval from CPU setup and cache operations.
  gRootDiagnostic.stage="read-only timing";
  for (unsigned n=0; n<9; ++n) {
    for (unsigned j=0; j<3; ++j) {
      const unsigned k=(j+n)%3, sizes[]={1,8,32};
      const UfsTiming before=ioTime;
      if (hostRead4kLocked(0,pmos::first+256+n*32,sizes[k])!=kIOReturnSuccess)
        return transportFailure("timing READ");
      survey.wait[k]+=ioTime.wait-before.wait;
      survey.polls[k]+=ioTime.polls-before.polls;
      survey.cache[k]+=ioTime.cache-before.cache;
      survey.prep[k]+=ioTime.setup-before.setup;
    }
    ++survey.samples;
  }
  __atomic_store_n(&surveyReady,true,__ATOMIC_RELEASE);
  return true;
}
} // namespace
