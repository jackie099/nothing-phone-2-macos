// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after PongDataIO. Order: the turn for a write to Data, disk gate, commands of the flash (gHost.slots). Whoever has commands takes none
// of the others.
extern "C" unsigned pong_ufs_depth(void) {
  return __atomic_load_n(&readDepth,__ATOMIC_ACQUIRE);
}

extern "C" bool pong_memvote_disk(void);
extern "C" void pong_memvote_ufs_done(void);
extern "C" IOReturn armcpu_spi_attach(uint32_t,bool,void (*)(void *),void *,uint32_t *,uint64_t *);
constexpr uint32_t kUfsInterrupt=32+265; // pong,ufs-spi in the device tree, checked by pongDT
namespace {
static uint64_t finalCopyTicks, snapshotTicks, waitTicks;
static unsigned long long elapsedNs(uint64_t ticks) {
  uint64_t ns;
  absolutetime_to_nanoseconds(ticks,&ns);
  return ns;
}
// What one step of a read has: commands of its own, or everything while batches are off.
struct ReadTurn {
  PongSlots::Grant g;
  unsigned urgency, blocks; // blocks: how much of the request fits
  __attribute__((always_inline)) ReadTurn(unsigned wanted,unsigned how,unsigned alone) : urgency(how) { // alone: sectors of one original command
    const uint64_t t=mach_absolute_time();
    // Less urgent work takes 256 KiB at a time, so that an important read never has a whole MiB of it before it in the flash.
    const unsigned most=(how==PongTurn::Urgent ? kDataMax : kDataMax/4)/pmos::sector, n=wanted<most ? wanted : most;
    while (pong_ufs_depth() && !(g=gHost.slots.take((n+2*kReadStep-1)/(2*kReadStep),how)).pairs) {}
    if (!g.pairs) gHost.slots.takeAll(how);
    blocks=g.pairs ? g.slots*kReadStep : alone;
    if (blocks>n) blocks=n;
    __atomic_fetch_add(&waitTicks,mach_absolute_time()-t,__ATOMIC_RELAXED);
  }
  __attribute__((always_inline)) IOReturn read(uint64_t lba) const { return g.pairs ? readBatch(g,lba,blocks) : hostRead4kLocked(0,lba,blocks); }
  const uint8_t *data() const { return g.pairs ? readData(g) : gHost.virt+kDataOffset; }
  void end() { if (g.pairs) gHost.slots.give(g,urgency); else gHost.slots.giveAll(); }
};

// Called with the private window snapshot reserved. The copy out of the DMA memory is
// necessary: verified-table misses can issue nested transfers during verify.
static IOReturn windowRead(uint64_t lba,uint32_t blocks,void *out,unsigned urgency) {
  if (!out || !pmos::readRange(0,lba,blocks)) return kIOReturnBadArgument;
  pong_memvote_disk(); // fast DRAM, see PongFastMemory in PongDisk.h. Before the memory service runs this only counts. It may wait: no lock held
  IOReturn status=kIOReturnSuccess;
  for (unsigned at=0; at<blocks && status==kIOReturnSuccess;) {
    ReadTurn turn(blocks-at,urgency,kLegacyMax/pmos::sector);
    status=turn.read(lba+at);
    if (status==kIOReturnSuccess) {
      const uint64_t t=mach_absolute_time();
      memcpy(static_cast<uint8_t *>(out)+at*4096,turn.data(),turn.blocks*4096);
      __atomic_fetch_add(&snapshotTicks,mach_absolute_time()-t,__ATOMIC_RELAXED);
      at+=turn.blocks;
    }
    turn.end();
  }
  pong_memvote_ufs_done();
  return status;
}
}

extern "C" void pong_ufs_copy_time(uint64_t ticks) {
  __atomic_fetch_add(&finalCopyTicks,ticks,__ATOMIC_RELAXED);
}

// The I/O descriptor is prepared. Several may read at once, also beside a write: each has commands and a buffer of its own.
// No direct DMA to client pages. Mode 0 keeps the sector-at-a-time baseline.
extern "C" uint64_t pong_data_read(IOMemoryDescriptor *buf,uint64_t pos,uint64_t len,unsigned urgency) {
  if (!buf || buf->getDirection()!=kIODirectionIn || buf->getLength()<len ||
      !gHost.slots.lock || !pmos::inside(pos,len,0,pmos::dataBytes)) return 0;
  uint64_t done=0;
  while (done<len) {
    const uint64_t at=pos+done, lba=pmos::dataFirst+at/pmos::sector, left=len-done;
    const unsigned skip=at%pmos::sector;
    const uint64_t blocks=(skip+left+pmos::sector-1)/pmos::sector;
    ReadTurn turn(blocks<pmos::maxBlocks ? unsigned(blocks) : pmos::maxBlocks,urgency,1);
    unsigned take=turn.blocks*pmos::sector-skip;
    if (take>left) take=unsigned(left);
    bool ok=pongDataSelected && pongDataHealthy() && pmos::inside(lba,turn.blocks,pmos::dataFirst,pmos::dataEnd) &&
            turn.read(lba)==kIOReturnSuccess;
    if (ok) {
      const uint64_t t=mach_absolute_time();
      ok=buf->writeBytes(done,turn.data()+skip,take)==take;
      __atomic_fetch_add(&finalCopyTicks,mach_absolute_time()-t,__ATOMIC_RELAXED);
    }
    if (!ok) dataFailed();
    turn.end();
    if (!ok) break;
    done+=take;
  }
  return done;
}

namespace {
static void setDepthLocked(unsigned next) {
  gHost.slots.deepen(next);
  __atomic_store_n(&readDepth,next,__ATOMIC_RELEASE);
}
// Both callers have everything (gHost.slots). Keep the intermediate boot rows private
// until all comparisons succeed, including for lock-free depth readers.
static __attribute__((noinline)) int checkDepthLocked(unsigned old,unsigned next) {
  int rc=0;
  if (!next) return 0;
  if (!pongDataHealthy() || !pongDataArmed || native_owner_root_accepted!=1 ||
           survey.valid!=255 || ioTime.errors || native_ufs_integrity_failures ||
           next>(gRootDiagnostic.cap&31)+1) rc=EIO;
  else if (old!=next) {
    if (!((old==0 && next==1) || (old==1 && next==8) || (old==8 && next==32) ||
          (old==32 && next==8) || (old>=8 && next==1))) rc=EINVAL;
    else {
      // Compare immutable sectors of OS.vroot, read with every command and buffer that this depth allows, with the original path. All of
      // them first, then the comparison, so that a command that wrote into the buffer of another one is found too.
      // The reference DMA buffer is disjoint. No persistent writes or arbitrary addresses can be requested via this control.
      constexpr uint64_t base=pmos::first+16657ULL*256; // pinned RootLayout
      constexpr unsigned part=kLegacyMax/pmos::sector;
      static_assert(base+kSlots*kReadStep<=pmos::first+pmos::imageBytes/4096,"sample in OS table");
      const unsigned blocks=next*kReadStep;
      for (unsigned at=0; at<blocks && !rc; at+=pmos::maxBlocks) {
        const unsigned n=blocks-at<pmos::maxBlocks ? blocks-at : pmos::maxBlocks, slots=n/kReadStep;
        if (readBatch({at/kReadStep/2,(slots+1)/2,slots},base+at,n)!=kIOReturnSuccess) rc=EIO;
      }
      for (unsigned at=0; at<blocks && !rc; at+=part) {
        const unsigned n=blocks-at<part ? blocks-at : part;
        if (hostRead4kLocked(0,base+at,n)!=kIOReturnSuccess ||
            memcmp(gHost.virt+kDataOffset,gHost.virt+kPayload+at*pmos::sector,n*pmos::sector)) rc=EIO;
      }
      if (rc) {
        countError(); // the original path stays, for reads and writes
        setDepthLocked(0);
        __atomic_store_n(&writeSlots,0U,__ATOMIC_RELEASE);
        IOLog("PONG_UFS read comparison failed depth=%u, fast reads disabled\n",next);
      }
    }
  }
  return rc;
}

// Match whole decimal tokens only. Missing, duplicate, malformed or
// unterminated command lines all retain the original read path.
static unsigned bootDepth(const char *args) {
  if (!args) return 0;
  constexpr char name[]="pong-ufs-depth";
  unsigned depth=0;
  for (unsigned i=0; i<1024;) {
    if (!args[i]) return depth;
    if (args[i]==' ' || args[i]=='\t') { ++i; continue; }
    const unsigned start=i;
    while (i<1024 && args[i] && args[i]!=' ' && args[i]!='\t') ++i;
    const unsigned n=i-start;
    if (n<sizeof(name)-1 || memcmp(args+start,name,sizeof(name)-1)) continue;
    const char *v=args+start+sizeof(name)-1;
    if (depth) return 0;
    if (n==sizeof(name)+1 && !memcmp(v,"=1",2)) depth=1;
    else if (n==sizeof(name)+1 && !memcmp(v,"=8",2)) depth=8;
    else if (n==sizeof(name)+2 && !memcmp(v,"=32",3)) depth=32;
    else return 0; // includes explicit =0
  }
  return 0;
}

static void applyBootDepthLocked() {
  const unsigned target=bootDepth(PE_boot_args());
  if (!target) return;
  const unsigned rows[]={1,8,32};
  unsigned passed=0;
  int rc=EAGAIN;
  if (__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) {
    for (unsigned next : rows) {
      rc=checkDepthLocked(passed,next);
      if (rc) break;
      passed=next;
      if (passed==target) break;
    }
  }
  const unsigned active=(!rc && passed==target) ? target : 0;
  setDepthLocked(active);
  // Everything is with us, so this is the moment for the interrupt too. Without it the waits ask again and again, as before.
  if (active && !interruptOn && armcpu_spi_attach(kUfsInterrupt,false,hostInterrupt,nullptr,nullptr,nullptr)==kIOReturnSuccess) {
    hostWrite(0x20,1);
    hostWrite(0x24,1); // only "a command is done"
    __atomic_store_n(&interruptOn,true,__ATOMIC_RELEASE);
  }
  const int writes=writeSelectLocked(kWriteSlots,active);
  IOLog("PONG_UFS boot target=%u passed=%u depth=%u rc=%d interrupt=%u writes=%d\n",target,passed,active,rc,interruptOn,writes);
}
}

extern "C" int pong_ufs_select(unsigned next) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
  pong_memvote_disk();
  gHost.slots.takeAll();
  const int rc=checkDepthLocked(pong_ufs_depth(),next);
  if (!rc) setDepthLocked(next);
  gHost.slots.giveAll();
  pong_memvote_ufs_done();
  return rc;
}

// How long a wait asks without a pause before it sleeps until the interrupt, in microseconds.
extern "C" unsigned pong_ufs_spin(void) { return __atomic_load_n(&spinUs,__ATOMIC_RELAXED); }
extern "C" int pong_ufs_spin_select(unsigned us) {
  if (us>1000) return EINVAL;
  __atomic_store_n(&spinUs,us,__ATOMIC_RELAXED);
  return 0;
}

extern "C" int pong_ufs_format(char *out,size_t len) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE))
    return snprintf(out,len,"ready=0");
  IOLockLock(gHost.slots.lock);
  UfsTiming t=ioTime;
  const UfsWriteTiming w=writeTime;
  const unsigned depth=pong_ufs_depth(), ready=pongDataHealthy(), armed=pongDataArmed;
  const unsigned is=read32(gHost.hc,0x20);
  const unsigned gfsr=read32(gHost.smmu,0x48);
  const unsigned fsr=read32(gHost.cb,0x58)&kSmmuFsrFault;
  const unsigned mostPairs=gHost.slots.most;
  const uint64_t noneFree=gHost.slots.waits;
  IOLockUnlock(gHost.slots.lock);
  const uint32_t *v=survey.mib;
  const unsigned n=survey.samples;
  return snprintf(out,len,
    "ready=%u armed=%u depth=%u slots=%u valid=%x dmeErr=%x connected=%u/%u active=%u/%u gear=%u/%u series=%u pwr=%x mode=%s/%s "
    "coreAxiHz=%u uniproHz=%u iceHz=%u cfg=%x/%x/%x sys1us=%u "
    "sweepN=%u meanWaitNs=%llu/%llu/%llu meanSetupNs=%llu/%llu/%llu meanCacheNs=%llu/%llu/%llu meanPolls=%llu/%llu/%llu "
    "reads=%llu bytes=%llu writes=%llu batches=%llu peak=%u mask=%x polls=%llu waitNs=%llu setupNs=%llu cacheNs=%llu bounceNs=%llu clientNs=%llu verifyNs=%llu lockNs=%llu "
    "pacedUs=%llu multi=%llu large=%llu seenPeak=%u writeWaitNs=%llu writeCacheNs=%llu writePrepNs=%llu writePolls=%llu "
    "errors=%u integrity=%u rootFail=%llu is=%x fault=%x smmu=%x/%x "
    "writeSlots=%u rtt=%u writeBatches=%llu writeBytes=%llu writeLongestNs=%llu "
    "interrupt=%u interrupts=%llu sleeps=%llu late=%llu pairs=%u noneFree=%llu",
    ready,armed,depth,(gRootDiagnostic.cap&31)+1,survey.valid,survey.error,
    v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],linkMode(v[7]&15),linkMode(v[7]>>4),
    survey.hz[0],survey.hz[1],survey.hz[2],survey.cfg[0],survey.cfg[1],survey.cfg[2],survey.sys1us,
    n,elapsedNs(survey.wait[0])/n,elapsedNs(survey.wait[1])/n,elapsedNs(survey.wait[2])/n,
    elapsedNs(survey.prep[0])/n,elapsedNs(survey.prep[1])/n,elapsedNs(survey.prep[2])/n,
    elapsedNs(survey.cache[0])/n,elapsedNs(survey.cache[1])/n,elapsedNs(survey.cache[2])/n,
    (unsigned long long)(survey.polls[0]/n),(unsigned long long)(survey.polls[1]/n),(unsigned long long)(survey.polls[2]/n),
    (unsigned long long)t.reads,(unsigned long long)t.bytes,(unsigned long long)t.writes,
    (unsigned long long)t.batches,t.peak,t.lastMask,(unsigned long long)t.polls,
    elapsedNs(t.wait),elapsedNs(t.setup),elapsedNs(t.cache),elapsedNs(__atomic_load_n(&snapshotTicks,__ATOMIC_RELAXED)),
    elapsedNs(__atomic_load_n(&finalCopyTicks,__ATOMIC_RELAXED)),
    elapsedNs(__atomic_load_n(&native_ufs_verify_ticks,__ATOMIC_RELAXED)),elapsedNs(__atomic_load_n(&waitTicks,__ATOMIC_RELAXED)),
    (unsigned long long)t.pacedUs,(unsigned long long)t.multi,(unsigned long long)t.large,t.seenPeak,
    elapsedNs(t.writeWait),elapsedNs(t.writeCache),elapsedNs(t.writePrep),(unsigned long long)t.writePolls,
    t.errors,native_ufs_integrity_failures,(unsigned long long)native_ufs_block_failures,is,is&kUfsFatalStatus,gfsr,fsr,
    pong_ufs_write(),((gRootDiagnostic.cap>>8)&255)+1,(unsigned long long)w.batches,(unsigned long long)w.bytes,elapsedNs(w.longest),
    unsigned(__atomic_load_n(&interruptOn,__ATOMIC_ACQUIRE)),(unsigned long long)__atomic_load_n(&waitTime.interrupts,__ATOMIC_RELAXED),
    (unsigned long long)__atomic_load_n(&waitTime.sleeps,__ATOMIC_RELAXED),(unsigned long long)__atomic_load_n(&waitTime.late,__ATOMIC_RELAXED),
    mostPairs,(unsigned long long)noneFree);
}
