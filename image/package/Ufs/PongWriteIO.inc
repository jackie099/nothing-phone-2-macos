// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included between ReadBatch.h and PerfIO.inc. Large writes to Data, off until kern.pong_ufs_write is set.
// Same shape as a batched read: one run of sectors, cut into parts, one command per part, one doorbell write, and the run is done
// only when every command has retired with a plain GOOD answer. Every command has FUA, so done still means on the medium and
// doSynchronizeCache still has nothing left to flush. Nothing is sent twice: any failure or timeout stops the host for good.
namespace {
constexpr unsigned kWriteSlots=8; // CAP offers 32 slots but lets only 4 commands ask for their data at a time (NORTT)
constexpr unsigned kWriteStep=16; // 64 KiB. Each FUA command pays for its own flash program, so a small run stays in one
static unsigned writeSlots;       // 0 = one sector per command (pong_data_sector)
struct UfsWriteTiming { uint64_t batches, bytes, longest; };
static UfsWriteTiming writeTime;

static uint64_t writePayload(const ReadExtent &e,unsigned i) {
  return gHost.phys+kWritePayload+e.start(i)*pmos::sector;
}
static void buildWrite(const ReadExtent &e,unsigned i) {
  const unsigned count=e.size(i)/pmos::sector;
  uint8_t *u=gHost.virt+e.table(i);
  bzero(u,kPrdtOffset+e.entries(i)*16);
  u[0]=1;
  u[1]=0x20;
  u[3]=uint8_t(i);
  putBe32(u+12,e.size(i));
  u[16]=0x2a;
  u[17]=8;
  putBe32(u+18,e.first+e.start(i));
  u[23]=uint8_t(count>>8);
  u[24]=uint8_t(count);
  uint32_t *p=reinterpret_cast<uint32_t *>(u+kPrdtOffset);
  for (unsigned j=0; j<e.entries(i); ++j,p+=4) {
    const uint64_t pa=writePayload(e,i)+j*kPrdBytes;
    p[0]=uint32_t(pa);
    p[1]=uint32_t(pa>>32);
    p[2]=0;
    p[3]=e.chunk(i,j)-1;
  }
  uint32_t *w=reinterpret_cast<uint32_t *>(gHost.virt+32*i);
  const uint64_t pa=gHost.phys+e.table(i);
  w[0]=0x12000000U;
  w[1]=0;
  w[2]=15;
  w[3]=0;
  w[4]=uint32_t(pa);
  w[5]=uint32_t(pa>>32);
  w[6]=(512U>>2)|((kRspOffset>>2)<<16);
  w[7]=e.entries(i)|((kPrdtOffset>>2)<<16);
}
// The whole run first, then what the controller will really read, on BOTH passes. The parts must follow each other without a gap or
// an overlap and end where the run ends, counted here from the requests in memory and not from the builder's arithmetic.
static __attribute__((noinline)) void validateWrites(const ReadExtent &e) {
  const uint8_t *base=gHost.virt+kTables;
  if (!gHost.ready || gHost.poisoned || gHost.writeLba || gHost.blocks!=pmos::capacity ||
      !pongDataSelected || !pongDataArmed || pongDataFailed || native_owner_root_accepted!=1 ||
      !pmos::writeExtent(0,e.first,e.blocks) || !e.slots || e.slots>e.blocks || e.slots>kWriteSlots ||
      e.slots>(gRootDiagnostic.cap&31)+1)
    denyPacket("write extent",base);
  uint32_t next=0; // sectors of the run seen so far
  for (unsigned i=0;i<e.slots;++i) {
    const uint8_t *u=gHost.virt+e.table(i);
    const volatile uint8_t *dma=u;
    uint8_t request[32];
    for (unsigned j=0;j<32;++j) request[j]=dma[j];
    const uint32_t count=(unsigned(request[23])<<8)|request[24];
    if (count>e.blocks-next || count*pmos::sector!=e.size(i) || !pmos::batchWriteOK(request,i,uint64_t(e.first)+next,count))
      denyPacket("write packet",u);
    const volatile uint32_t *w=reinterpret_cast<const volatile uint32_t *>(gHost.virt+32*i);
    if (w[0]!=0x12000000U || w[1] || w[2]!=15 || w[3] ||
        (uint64_t(w[5])<<32|w[4])!=gHost.phys+e.table(i) ||
        w[6]!=((512U>>2)|((kRspOffset>>2)<<16)) ||
        w[7]!=(e.entries(i)|((kPrdtOffset>>2)<<16)))
      denyPacket("write UTRD",u);
    // The payload lies in the order of the run, so its place follows from the same sum.
    const volatile uint32_t *p=reinterpret_cast<const volatile uint32_t *>(u+kPrdtOffset);
    for (unsigned j=0;j<e.entries(i);++j,p+=4)
      if ((uint64_t(p[1])<<32|p[0])!=gHost.phys+kWritePayload+uint64_t(next)*pmos::sector+j*kPrdBytes ||
          p[2] || p[3]!=e.chunk(i,j)-1) denyPacket("write PRDT",u);
    next+=count;
  }
  if (next!=e.blocks) denyPacket("write parts",base);
  if ((uint64_t(read32(gHost.hc,0x54))<<32|read32(gHost.hc,0x50))!=gHost.phys ||
      !(read32(gHost.hc,0x60)&1) || read32(gHost.hc,0x78) ||
      read32(gHost.hc,0x58) || (read32(gHost.hc,0x20)&kUfsFatalStatus))
    denyPacket("write doorbell",base);
}
// The caller has gHost.turn and has put the data into the write payload, on an idle host.
static __attribute__((noinline)) IOReturn writeBatch(uint64_t lba,unsigned blocks,unsigned limit) {
  const uint64_t start=mach_absolute_time();
  if (!pmos::writeExtent(0,lba,blocks) || !limit || limit>kWriteSlots || limit>(gRootDiagnostic.cap&31)+1 ||
      !gHost.ready || gHost.blocks!=pmos::capacity || gHost.writeLba || !hostIdle()) return kIOReturnNotReady;
  const unsigned parts=(blocks+kWriteStep-1)/kWriteStep;
  const ReadExtent e={uint32_t(lba),blocks,parts<limit ? parts : limit};
  gRootDiagnostic.command+=e.slots;
  gRootDiagnostic.type=1;
  gRootDiagnostic.opcode=0x2a;
  gRootDiagnostic.lun=0;
  gRootDiagnostic.lba=lba;
  gRootDiagnostic.scsi=0xffff;
  gRootDiagnostic.protocol=gRootDiagnostic.sense=gRootDiagnostic.residual=0;
  ioTime.lastMask=e.mask();
  for (unsigned i=0;i<e.slots;++i) buildWrite(e,i);
  validateWrites(e);
  const uint64_t clean=mach_absolute_time();
  cacheCivac(gHost.virt,(32*e.slots+63)&~63U);
  for (unsigned i=0;i<e.slots;++i)
    cacheCivac(gHost.virt+e.table(i),kPrdtOffset+e.entries(i)*16);
  cacheCivac(gHost.virt+kWritePayload,blocks*pmos::sector);
  const uint64_t cleaned=mach_absolute_time();
  hostWrite(0x20,1);
  // One second for each command, as for a single sector. The device may serve them one after the other.
  uint64_t deadline;
  clock_interval_to_deadline(1000000*e.slots,kMicrosecondScale,&deadline);
  unsigned polls=0;
  const uint32_t mask=e.mask();
  validateWrites(e);
  hostWrite(0x58,mask);
  const uint64_t ring=mach_absolute_time();
  IOReturn rc=drainReads(e,deadline,polls);
  const uint64_t retired=mach_absolute_time();
  if (rc!=kIOReturnSuccess) return rc;
  for (unsigned i=0;i<e.slots;++i) {
    const uint8_t *r=gHost.virt+e.table(i)+kRspOffset;
    cacheInvalidate(r,512);
    gRootDiagnostic.response=loadBe32(r);
    gRootDiagnostic.scsi=unsigned(r[6])<<8|r[7];
    gRootDiagnostic.residual=loadBe32(r+12);
    // A plain GOOD answer for this tag. No flags, EHS, sense or residual.
    if (r[0]!=0x21 || r[1] || r[2] || r[3]!=i || gRootDiagnostic.scsi ||
        r[8] || r[10] || r[11] || gRootDiagnostic.residual)
      return batchError(kIOReturnIOError,0,i);
  }
  if (!hostIdle() || read32(gHost.smmu,0x48) || (read32(gHost.cb,0x58)&kSmmuFsrFault))
    return batchError(kIOReturnIOError,0,32);
  ioTime.writes+=e.slots;
  ioTime.writePolls+=polls;
  ioTime.writeWait+=retired-ring;
  ioTime.writeCache+=cleaned-clean+mach_absolute_time()-retired;
  ioTime.writePrep+=clean-start+ring-cleaned;
  ++writeTime.batches;
  writeTime.bytes+=blocks*pmos::sector;
  if (retired-ring>writeTime.longest) writeTime.longest=retired-ring;
  gRootDiagnostic.result=gRootDiagnostic.ocs=0;
  return kIOReturnSuccess;
}
}

extern "C" unsigned pong_ufs_write(void) {
  return __atomic_load_n(&writeSlots,__ATOMIC_ACQUIRE);
}

// One run of whole sectors, `rel` counted from the start of Data, taken from byte `at` of the request's buffer. The caller holds
// NativeRamBlock::gate for the whole request, so no other Data write can get between its runs; a read may.
extern "C" bool pong_data_extent(IOMemoryDescriptor *buf,uint64_t at,uint64_t rel,unsigned blocks,unsigned slots,unsigned urgency) {
  if (!buf || !gHost.turn.lock || blocks>pmos::maxBlocks || !pmos::inside(rel,blocks,0,pmos::dataBlocks)) return false;
  const uint64_t lba=pmos::dataFirst+rel, bytes=uint64_t(blocks)*pmos::sector;
  gHost.turn.take(urgency);
  // The payload may be touched only on a healthy, idle host: after a timeout the controller can still fetch from it, and other bytes
  // there would go to the old sectors.
  bool ok=pongDataSelected && pongDataArmed && pongDataHealthy() && native_owner_root_accepted==1 && pmos::optedIn(PE_boot_args()) &&
          pmos::writeExtent(0,lba,blocks) && hostIdle();
  if (ok) ok=buf->readBytes(at,gHost.virt+kWritePayload,bytes)==bytes && writeBatch(lba,blocks,slots)==kIOReturnSuccess;
  if (!ok) {
    pongDataFailed=true;
    ++ioTime.errors;
    IOLog("PONG_UFS write failed lba=%llu blocks=%u slots=%u\n",(unsigned long long)lba,blocks,slots);
  }
  gHost.turn.give();
  return ok;
}

// 0 always works and holds from the next request on. More commands than the read depth are refused: the read comparison at that depth
// (checkDepthLocked) is what has shown on this boot that this many tagged slots work.
extern "C" int pong_ufs_write_select(unsigned next) {
  if (next>kWriteSlots) return EINVAL;
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
  gHost.turn.take();
  int rc=0;
  if (next) {
    if (!pongDataHealthy() || !pongDataArmed || native_owner_root_accepted!=1 || survey.valid!=255 ||
        ioTime.errors || native_ufs_integrity_failures || next>(gRootDiagnostic.cap&31)+1) rc=EIO;
    else if (next>pong_ufs_depth()) rc=EINVAL;
  }
  if (!rc) __atomic_store_n(&writeSlots,next,__ATOMIC_RELEASE);
  gHost.turn.give();
  return rc;
}
