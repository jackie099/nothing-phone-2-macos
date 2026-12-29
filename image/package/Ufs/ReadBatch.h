// SPDX-License-Identifier: BSD-2-Clause-Patent
// Several commands for ONE run of sectors, with one write to the doorbell. The run's owner has the commands from PongSlots, with their entries
// in the list, their tables and their part of the read payload, until it gives them back. Other runs are on their way at the same time and touch
// none of these. Two entries share a cache line, therefore commands are owned in pairs, and an entry is only read again when the
// controller has finished ALL commands of the run.
constexpr unsigned kReadStep=kSlotBytes/pmos::sector, kWriteMost=32; // sectors in one command
static_assert(kSlots==2*PongSlots::Pairs && kSlots*32<=kUcdOffset && kTableStride>=kPrdtOffset+16 && !(kTables&127) && !(kPayload&4095) &&
              !(kWritePayload&4095) && kReadBytes>=kDataMax && kWriteMost*pmos::sector<=(256U<<10),
              "UTRL / UCD / PRDT / payload geometry");
struct ReadExtent {
  uint32_t first, blocks, step, at; // step: sectors for each command but the last, at: the run's first command
  uint32_t slots() const { return (blocks+step-1)/step; }
  uint32_t start(unsigned i) const { return i*step; }
  uint32_t count(unsigned i) const { return blocks-start(i)<step ? blocks-start(i) : step; }
  uint32_t size(unsigned i) const { return count(i)*pmos::sector; }
  uint32_t slot(unsigned i) const { return at+i; }
  uint32_t mask() const { return (UINT32_MAX>>(32-slots()))<<at; }
  uint32_t entry(unsigned i) const { return 32*slot(i); }
  uint32_t table(unsigned i) const { return kTables+slot(i)*kTableStride; }
  uint64_t payload(unsigned i) const { return gHost.phys+kPayload+slot(i)*kSlotBytes; }
};
static void buildEntry(const ReadExtent &e,unsigned i,uint32_t kind,uint64_t payload) {
  uint32_t *p=reinterpret_cast<uint32_t *>(gHost.virt+e.table(i)+kPrdtOffset);
  p[0]=uint32_t(payload);
  p[1]=uint32_t(payload>>32);
  p[2]=0;
  p[3]=e.size(i)-1;
  uint32_t *w=reinterpret_cast<uint32_t *>(gHost.virt+e.entry(i));
  const uint64_t pa=gHost.phys+e.table(i);
  w[0]=kind;
  w[1]=0;
  w[2]=15;
  w[3]=0;
  w[4]=uint32_t(pa);
  w[5]=uint32_t(pa>>32);
  w[6]=(512U>>2)|((kRspOffset>>2)<<16);
  w[7]=1|((kPrdtOffset>>2)<<16);
}
static bool entryOK(const ReadExtent &e,unsigned i,uint32_t kind) {
  const volatile uint32_t *w=reinterpret_cast<const volatile uint32_t *>(gHost.virt+e.entry(i));
  return w[0]==kind && !w[1] && w[2]==15 && !w[3] && (uint64_t(w[5])<<32|w[4])==gHost.phys+e.table(i) &&
         w[6]==((512U>>2)|((kRspOffset>>2)<<16)) && w[7]==(1|((kPrdtOffset>>2)<<16));
}
static bool payloadOK(const ReadExtent &e,unsigned i,uint64_t payload) {
  const volatile uint32_t *p=reinterpret_cast<const volatile uint32_t *>(gHost.virt+e.table(i)+kPrdtOffset);
  return (uint64_t(p[1])<<32|p[0])==payload && !p[2] && p[3]==e.size(i)-1;
}
// The list is the one we gave to the controller, it runs, and none of the run's own commands is still on its way. After a fatal error, which another
// request may have at any time, it need not run: then nothing starts, and the wait finds the error.
static bool doorbellOK(const ReadExtent &e) {
  return (uint64_t(read32(gHost.hc,0x54))<<32|read32(gHost.hc,0x50))==gHost.phys && ((read32(gHost.hc,0x60)&1) || (read32(gHost.hc,0x20)&kUfsFatalStatus)) &&
         !read32(gHost.hc,0x78) && !(read32(gHost.hc,0x58)&e.mask());
}
// Type, direction, and bit 24: an interrupt when it is done.
constexpr uint32_t kReadEntry=0x15000000U, kWriteEntry=0x13000000U;
static void buildRead(const ReadExtent &e,unsigned i) {
  uint8_t *u=gHost.virt+e.table(i);
  bzero(u,kPrdtOffset+16);
  u[0]=1;
  u[1]=0x40;
  u[3]=uint8_t(e.slot(i));
  putBe32(u+12,e.size(i));
  u[16]=0x28;
  putBe32(u+18,e.first+e.start(i));
  u[23]=uint8_t(e.count(i)>>8);
  u[24]=uint8_t(e.count(i));
  buildEntry(e,i,kReadEntry,e.payload(i));
}
// Reconstruct the entire expected request from the authorized extent on BOTH passes. Only the checked tag may differ from slot zero.
// What another request may change at any time (gHost.ready, a controller error) is hostIdle's business and no reason for a panic.
static __attribute__((noinline)) void validateReads(const ReadExtent &e) {
  const uint8_t *base=gHost.virt+kTables;
  if (gHost.writeLba || gHost.blocks!=pmos::capacity || !pmos::readRange(0,e.first,e.blocks) || e.step!=kReadStep || (e.at&1) ||
      e.at+e.slots()>kSlots || e.at+e.slots()>(gRootDiagnostic.cap&31)+1)
    [[clang::nomerge]] denyPacket("read extent",base);
  for (unsigned i=0;i<e.slots();++i) {
    const uint8_t *u=gHost.virt+e.table(i);
    const volatile uint8_t *dma=u;
    uint8_t request[32];
    for (unsigned j=0;j<32;++j) request[j]=dma[j];
    if (request[3]!=e.slot(i)) [[clang::nomerge]] denyPacket("read tag",u);
    request[3]=0;
    if (request[0]!=1 || request[16]!=0x28 || pmos::be(request+18)!=e.first+e.start(i) ||
        !pmos::packetOK(request,2,e.size(i),true,0))
      [[clang::nomerge]] denyPacket("read packet",u);
    if (!entryOK(e,i,kReadEntry)) [[clang::nomerge]] denyPacket("read UTRD",u);
    if (!payloadOK(e,i,e.payload(i))) [[clang::nomerge]] denyPacket("read PRDT",u);
  }
  if (!doorbellOK(e)) [[clang::nomerge]] denyPacket("read doorbell",base);
}

// The device may let a run wait for others. If it has not answered after this time, it never will, and the disk is lost until the next start.
constexpr unsigned kBatchUs=5000000;
// ---- waiting for the end of a run. The controller's interrupt wakes its owner. Before, everybody asked again and again with IODelay between,
// and XNU makes of such a delay a sleep on a timer: about 18 us for 1 us, a million times in the first two minutes after a start.
static bool interruptOn;
static uint32_t asleep;                     // bit p: the owner of the run that starts at pair p sleeps, or is about to
static uint32_t awaited[PongSlots::Pairs];  // its commands
static unsigned spinUs;                     // kern.pong_ufs_spin: how long to ask without a pause first
struct UfsWaitTiming { uint64_t sleeps, late, interrupts; };
static UfsWaitTiming waitTime;              // atomic
static void hostInterrupt(void *) {
  // First take note of it, then look at the commands, then at who sleeps: what ends after the look sets the bit again, and whoever lies down
  // after it looks once more by itself.
  if (read32(gHost.hc,0x20)&1) hostWrite(0x20,1);
  const uint32_t out=read32(gHost.hc,0x58);
  __asm__ volatile("dsb sy" ::: "memory");
  __atomic_fetch_add(&waitTime.interrupts,1,__ATOMIC_RELAXED);
  for (uint32_t who=__atomic_load_n(&asleep,__ATOMIC_ACQUIRE); who; who&=who-1) {
    const unsigned p=__builtin_ctz(who);
    if (!(out&__atomic_load_n(&awaited[p],__ATOMIC_RELAXED))) thread_wakeup(event_t(&awaited[p]));
  }
}
// Urgent reads: the time asleep counts as load for the clock of the CPU that goes on with the data, as in Linux (iowait). A reader that sleeps for most
// of its time would otherwise look idle, and its own work between two reads would take twice as long.
extern "C" int cpu_number(void);
extern "C" uint64_t pong_disk_wait[8]; // package/Gpu/PongCpuFreq.c
static void hostSleep(uint32_t mine,bool counts) {
  const unsigned p=__builtin_ctz(mine)/2;
  __atomic_store_n(&awaited[p],mine,__ATOMIC_RELAXED);
  __atomic_fetch_or(&asleep,1U<<p,__ATOMIC_SEQ_CST);
  // At most 1 ms, should an interrupt ever get lost. The caller looks again in any case.
  assert_wait_timeout(event_t(&awaited[p]),THREAD_UNINT,1000,NSEC_PER_USEC);
  __asm__ volatile("dsb sy" ::: "memory");
  if (!(read32(gHost.hc,0x58)&mine)) clear_wait(current_thread(),THREAD_AWAKENED);
  else {
    __atomic_fetch_add(&waitTime.sleeps,1,__ATOMIC_RELAXED);
    const uint64_t since=mach_absolute_time();
    if (thread_block(THREAD_CONTINUE_NULL)==THREAD_TIMED_OUT && !(read32(gHost.hc,0x58)&mine)) __atomic_fetch_add(&waitTime.late,1,__ATOMIC_RELAXED);
    if (counts) __atomic_fetch_add(&pong_disk_wait[cpu_number()&7],mach_absolute_time()-since,__ATOMIC_RELAXED);
  }
  __atomic_fetch_and(&asleep,~(1U<<p),__ATOMIC_SEQ_CST);
}
// Stops the host for good: it is unknown what the controller still does with its memory, so nothing is sent or written there any more.
static IOReturn batchError(IOReturn rc,unsigned ocs,unsigned slot,const ReadExtent *e=nullptr,unsigned opcode=0,unsigned polls=0) {
  gHost.poisoned=true;
  gHost.ready=false;
  IOLockLock(gHost.slots.lock);
  ++ioTime.errors;
  if (e) {
    gRootDiagnostic.type=1;
    gRootDiagnostic.opcode=opcode;
    gRootDiagnostic.lun=0;
    gRootDiagnostic.lba=e->first;
    gRootDiagnostic.polls=polls;
  }
  recordTransport(rc,ocs);
  IOLockUnlock(gHost.slots.lock);
  IOLog("PONG_UFS batch failure rc=%x slot=%u ocs=%x mask=%x\n",unsigned(rc),slot,ocs,e ? e->mask() : 0);
  return rc;
}
struct Drain { unsigned polls=0; uint64_t paced=0; };
static __attribute__((noinline)) IOReturn drainReads(const ReadExtent &e,unsigned opcode,uint64_t deadline,Drain &d) {
  const uint32_t mine=e.mask();
  const uint64_t begun=mach_absolute_time();
  for (;;) {
    const uint64_t now=mach_absolute_time(); // before the look: a thread that was away in between must not take an old look for a timeout
    const uint32_t bits=read32(gHost.hc,0x58)&mine;
    ++d.polls;
    if (read32(gHost.hc,0x20)&kUfsFatalStatus) return batchError(kIOReturnIOError,15,32,&e,opcode,d.polls);
    if (!bits) {
      cacheInvalidate(gHost.virt+e.entry(0),(32*e.slots()+63)&~63U);
      bool retired=true;
      for (unsigned i=0;i<e.slots();++i) {
        const unsigned ocs=*reinterpret_cast<volatile uint32_t *>(gHost.virt+e.entry(i)+8)&255;
        if (ocs==15) retired=false;
        else if (ocs) return batchError(kIOReturnIOError,ocs,e.slot(i),&e,opcode,d.polls);
      }
      if (retired) return kIOReturnSuccess;
    }
    if (d.polls>=1000000 || now>=deadline) return batchError(kIOReturnTimeout,15,32,&e,opcode,d.polls);
    if (bits && __atomic_load_n(&interruptOn,__ATOMIC_ACQUIRE)) {
      uint64_t spin=0;
      const unsigned us=__atomic_load_n(&spinUs,__ATOMIC_RELAXED);
      if (us) nanoseconds_to_absolutetime(us*1000ULL,&spin);
      if (now-begun>=spin) hostSleep(mine,opcode==0x28 && gHost.slots.kind[__builtin_ctz(mine)/2]==PongTurn::Urgent);
    } else if (d.polls>=16) {
      const unsigned us=d.polls<128 ? 1 : d.polls<512 ? 2 : 8;
      d.paced+=us;
      IODelay(us);
    }
  }
}
// A plain GOOD answer for each tag. No flags, EHS, sense or residual.
static IOReturn answersOK(const ReadExtent &e,unsigned opcode) {
  for (unsigned i=0;i<e.slots();++i) {
    const uint8_t *r=gHost.virt+e.table(i)+kRspOffset;
    cacheInvalidate(r,512);
    if (r[0]!=0x21 || r[1] || r[2] || r[3]!=e.slot(i) || r[6] || r[7] || r[8] || r[10] || r[11] || loadBe32(r+12))
      return batchError(kIOReturnIOError,0,e.slot(i),&e,opcode);
  }
  if (!hostIdle(e.mask()) || read32(gHost.smmu,0x48) || (read32(gHost.cb,0x58)&kSmmuFsrFault))
    return batchError(kIOReturnIOError,0,32,&e,opcode);
  return kIOReturnSuccess;
}
static void cleanRun(const ReadExtent &e) {
  cacheCivac(gHost.virt+e.entry(0),(32*e.slots()+63)&~63U);
  for (unsigned i=0;i<e.slots();++i) cacheCivac(gHost.virt+e.table(i),kPrdtOffset+16);
}
// Reads `blocks` sectors into the grant's part of the read payload (readData). The caller has the grant, or everything.
static const uint8_t *readData(const PongSlots::Grant &g) { return gHost.virt+kPayload+2*g.first*kSlotBytes; }
static __attribute__((noinline)) IOReturn readBatch(const PongSlots::Grant &g,uint64_t lba,unsigned blocks) {
  const uint64_t start=mach_absolute_time();
  const ReadExtent e={uint32_t(lba),blocks,kReadStep,2*g.first};
  if (!pmos::readRange(0,lba,blocks) || e.slots()>g.slots || gHost.blocks!=pmos::capacity || gHost.writeLba || !gHost.ready ||
      !hostIdle(e.mask())) return kIOReturnNotReady;
  for (unsigned i=0;i<e.slots();++i) buildRead(e,i);
  validateReads(e);
  const uint64_t clean=mach_absolute_time();
  cleanRun(e);
  // kPayload is CPU-read-only after initial clean. Writes have separate
  // storage. Invalidate after completion, never write back stale data.
  const uint64_t cleaned=mach_absolute_time();
  uint64_t deadline;
  clock_interval_to_deadline(kBatchUs,kMicrosecondScale,&deadline);
  Drain d;
  const uint32_t mask=e.mask();
  if (!hostIdle(mask)) return kIOReturnNotReady;
  validateReads(e);
  hostWrite(0x58,mask);
  const uint64_t ring=mach_absolute_time();
  IOReturn rc=drainReads(e,0x28,deadline,d);
  const uint64_t retired=mach_absolute_time();
  if (rc==kIOReturnSuccess) rc=answersOK(e,0x28);
  if (rc!=kIOReturnSuccess) return rc;
  for (unsigned i=0;i<e.slots();++i) cacheInvalidate(gHost.virt+kPayload+e.slot(i)*kSlotBytes,e.size(i));
  const uint64_t end=mach_absolute_time();
  IOLockLock(gHost.slots.lock);
  accountTransfer(e.slots(),blocks*pmos::sector,d.polls,start,clean,cleaned,ring,retired,end);
  ioTime.pacedUs+=d.paced;
  ioTime.lastMask=mask;
  IOLockUnlock(gHost.slots.lock);
  return kIOReturnSuccess;
}
