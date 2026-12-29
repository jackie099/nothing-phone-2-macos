// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included between ReadBatch.h and PerfIO.inc. Large writes to Data (kern.pong_ufs_write), on once the read comparison at the start has passed.
// Same shape as a batched read: one run of sectors, cut into parts, one command per part, one doorbell write, and the run is done
// only when every command has retired with a plain GOOD answer. Every command has FUA, so done still means on the medium and
// doSynchronizeCache still has nothing left to flush. Nothing is sent twice: any failure or timeout stops the host for good.
// Reads go on beside a run. There is one run of writes at a time, because the write payload is one.
namespace {
constexpr unsigned kWriteSlots=8; // CAP offers 32 slots but lets only 4 commands ask for their data at a time (NORTT)
constexpr unsigned kWriteStep=16; // 64 KiB. Each FUA command pays for its own flash program, so a small run stays in one
static unsigned writeSlots;       // 0 = one sector per command (pong_data_sector)
static bool writing;              // who has the write payload
struct UfsWriteTiming { uint64_t batches, bytes, longest; };
static UfsWriteTiming writeTime;

static uint64_t writePayload(const ReadExtent &e,unsigned i) {
  return gHost.phys+kWritePayload+e.start(i)*pmos::sector;
}
static void buildWrite(const ReadExtent &e,unsigned i) {
  uint8_t *u=gHost.virt+e.table(i);
  bzero(u,kPrdtOffset+16);
  u[0]=1;
  u[1]=0x20;
  u[3]=uint8_t(e.slot(i));
  putBe32(u+12,e.size(i));
  u[16]=0x2a;
  u[17]=8;
  putBe32(u+18,e.first+e.start(i));
  u[23]=uint8_t(e.count(i)>>8);
  u[24]=uint8_t(e.count(i));
  buildEntry(e,i,kWriteEntry,writePayload(e,i));
}
// The whole run first, then what the controller will really read, on BOTH passes. The parts must follow each other without a gap or
// an overlap and end where the run ends, counted here from the requests in memory and not from the builder's arithmetic.
// nomerge here and in validateReads: check-pmos.py counts the calls in the linked kernel.
static __attribute__((noinline)) void validateWrites(const ReadExtent &e) {
  const uint8_t *base=gHost.virt+kTables;
  if (gHost.writeLba || gHost.blocks!=pmos::capacity || !pongDataSelected || !pongDataArmed || native_owner_root_accepted!=1 ||
      !pmos::writeExtent(0,e.first,e.blocks) || e.step<kWriteStep || e.step>kWriteMost || (e.at&1) || e.slots()>kWriteSlots ||
      e.at+e.slots()>kSlots || e.at+e.slots()>(gRootDiagnostic.cap&31)+1)
    [[clang::nomerge]] denyPacket("write extent",base);
  uint32_t next=0; // sectors of the run seen so far
  for (unsigned i=0;i<e.slots();++i) {
    const uint8_t *u=gHost.virt+e.table(i);
    const volatile uint8_t *dma=u;
    uint8_t request[32];
    for (unsigned j=0;j<32;++j) request[j]=dma[j];
    const uint32_t count=(unsigned(request[23])<<8)|request[24];
    if (count>e.blocks-next || count!=e.count(i) || !pmos::batchWriteOK(request,e.slot(i),uint64_t(e.first)+next,count))
      [[clang::nomerge]] denyPacket("write packet",u);
    if (!entryOK(e,i,kWriteEntry)) [[clang::nomerge]] denyPacket("write UTRD",u);
    // The payload lies in the order of the run, so its place follows from the same sum.
    if (!payloadOK(e,i,gHost.phys+kWritePayload+uint64_t(next)*pmos::sector)) [[clang::nomerge]] denyPacket("write PRDT",u);
    next+=count;
  }
  if (next!=e.blocks) [[clang::nomerge]] denyPacket("write parts",base);
  if (!doorbellOK(e)) [[clang::nomerge]] denyPacket("write doorbell",base);
}
// Sectors for each command: as few commands as a small run needs, all of them for a large one.
static unsigned writeStep(unsigned blocks,unsigned slots) {
  return blocks<=slots*kWriteStep ? kWriteStep : (blocks+slots-1)/slots;
}
// The caller has the grant and the write payload, with the data in it.
static __attribute__((noinline)) IOReturn writeBatch(const PongSlots::Grant &g,uint64_t lba,unsigned blocks,unsigned limit) {
  const uint64_t start=mach_absolute_time();
  const ReadExtent e={uint32_t(lba),blocks,writeStep(blocks,limit),2*g.first};
  if (!pmos::writeExtent(0,lba,blocks) || !limit || limit>kWriteSlots || limit>g.slots || blocks>limit*kWriteMost ||
      gHost.blocks!=pmos::capacity || gHost.writeLba || !gHost.ready || !hostIdle(e.mask())) return kIOReturnNotReady;
  for (unsigned i=0;i<e.slots();++i) buildWrite(e,i);
  validateWrites(e);
  const uint64_t clean=mach_absolute_time();
  cleanRun(e);
  cacheCivac(gHost.virt+kWritePayload,blocks*pmos::sector);
  const uint64_t cleaned=mach_absolute_time();
  uint64_t deadline;
  clock_interval_to_deadline(kBatchUs,kMicrosecondScale,&deadline);
  Drain d;
  const uint32_t mask=e.mask();
  if (pongDataFailed || !hostIdle(mask)) return kIOReturnNotReady;
  validateWrites(e);
  hostWrite(0x58,mask);
  const uint64_t ring=mach_absolute_time();
  IOReturn rc=drainReads(e,0x2a,deadline,d);
  const uint64_t retired=mach_absolute_time();
  if (rc==kIOReturnSuccess) rc=answersOK(e,0x2a);
  if (rc!=kIOReturnSuccess) return rc;
  const uint64_t end=mach_absolute_time();
  IOLockLock(gHost.slots.lock);
  ioTime.writes+=e.slots();
  ioTime.writePolls+=d.polls;
  ioTime.writeWait+=retired-ring;
  ioTime.writeCache+=cleaned-clean+end-retired;
  ioTime.writePrep+=clean-start+ring-cleaned;
  ++writeTime.batches;
  writeTime.bytes+=blocks*pmos::sector;
  if (retired-ring>writeTime.longest) writeTime.longest=retired-ring;
  IOLockUnlock(gHost.slots.lock);
  return kIOReturnSuccess;
}
}

extern "C" unsigned pong_ufs_write(void) {
  return __atomic_load_n(&writeSlots,__ATOMIC_ACQUIRE);
}

// A piece of one run of whole sectors, `rel` counted from the start of Data, taken from byte `at` of the request's buffer. Returns how many
// sectors it has written: as many as the free commands allowed, 0 after a failure. The caller holds NativeRamBlock::gate for the whole
// request, so no other Data write can get between its pieces; a read may.
extern "C" unsigned pong_data_extent(IOMemoryDescriptor *buf,uint64_t at,uint64_t rel,unsigned blocks,unsigned slots,unsigned urgency) {
  if (!buf || !gHost.slots.lock || !slots || slots>kWriteSlots || blocks>pmos::maxBlocks || !pmos::inside(rel,blocks,0,pmos::dataBlocks)) return 0;
  const uint64_t lba=pmos::dataFirst+rel;
  if (__atomic_exchange_n(&writing,true,__ATOMIC_ACQUIRE)) return 0; // two callers without the gate: no way to know whose data is in the payload
  const unsigned want=(blocks+kWriteStep-1)/kWriteStep;
  PongSlots::Grant g=gHost.slots.take(((want<slots ? want : slots)+1)/2,urgency);
  const bool all=!g.pairs; // reads one by one: everything
  if (all) { gHost.slots.takeAll(urgency); g={0,kWriteSlots/2,kWriteSlots}; }
  if (slots>g.slots) slots=g.slots;
  const unsigned n=blocks<slots*kWriteMost ? blocks : slots*kWriteMost;
  const uint64_t bytes=uint64_t(n)*pmos::sector;
  // The payload may be touched only on a healthy host: after a timeout the controller can still fetch from it, and other bytes
  // there would go to the old sectors.
  bool ok=pongDataSelected && pongDataArmed && pongDataHealthy() && native_owner_root_accepted==1 && pmos::optedIn(PE_boot_args()) &&
          pmos::writeExtent(0,lba,n) && hostIdle(g.mask());
  if (ok) ok=buf->readBytes(at,gHost.virt+kWritePayload,bytes)==bytes && writeBatch(g,lba,n,slots)==kIOReturnSuccess;
  if (!ok) {
    dataFailed();
    IOLog("PONG_UFS write failed lba=%llu blocks=%u slots=%u\n",(unsigned long long)lba,n,slots);
  }
  if (all) gHost.slots.giveAll(); else gHost.slots.give(g,urgency);
  __atomic_store_n(&writing,false,__ATOMIC_RELEASE);
  return ok ? n : 0;
}

// More commands than the read depth are refused: the read comparison at that depth (checkDepthLocked) is what has shown on this boot that
// this many tagged slots work. The caller has everything.
static int writeSelectLocked(unsigned next,unsigned depth) {
  if (next) {
    if (!pongDataHealthy() || !pongDataArmed || native_owner_root_accepted!=1 || survey.valid!=255 ||
        ioTime.errors || native_ufs_integrity_failures || next>(gRootDiagnostic.cap&31)+1) return EIO;
    if (next>depth) return EINVAL;
  }
  __atomic_store_n(&writeSlots,next,__ATOMIC_RELEASE);
  return 0;
}
// 0 always works and holds from the next request on.
extern "C" int pong_ufs_write_select(unsigned next) {
  if (next>kWriteSlots) return EINVAL;
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
  gHost.slots.takeAll();
  const int rc=writeSelectLocked(next,pong_ufs_depth());
  gHost.slots.giveAll();
  return rc;
}
