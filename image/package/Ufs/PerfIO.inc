// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after PongDataIO. Order: the turn for a write to Data, disk gate, the turn at the flash (gHost.turn). No control or root
// path may request the disk gate in its turn.
extern "C" unsigned pong_ufs_depth(void) {
  return __atomic_load_n(&readDepth,__ATOMIC_ACQUIRE);
}

extern "C" bool pong_memvote_disk(void);
extern "C" void pong_memvote_ufs_done(void);
namespace {
static uint64_t finalCopyTicks;
// Less urgent work takes a turn for each 256 KiB, so that an important read never waits for a whole MiB of it.
static unsigned readTurn(unsigned urgency) { return urgency==PongTurn::Urgent ? kDataMax : kDataMax/4; }
static void turnForRead(unsigned urgency) {
  uint64_t t=mach_absolute_time();
  gHost.turn.take(urgency);
  ioTime.locks+=mach_absolute_time()-t;
}

// Called with the private window snapshot reserved. The DMA copy here is
// necessary: verified-table misses can issue nested transfers during verify.
static IOReturn windowRead(uint64_t lba,uint32_t blocks,void *out,unsigned urgency) {
  if (!out || !pmos::readRange(0,lba,blocks)) return kIOReturnBadArgument;
  pong_memvote_disk(); // fast DRAM, see PongFastMemory in PongDisk.h. Before the memory service runs this only counts. It may wait: no lock held
  IOReturn status=kIOReturnSuccess;
  for (unsigned at=0; at<blocks && status==kIOReturnSuccess;) {
    turnForRead(urgency);
    const unsigned depth=pong_ufs_depth(), most=(depth ? readTurn(urgency) : kLegacyMax)/4096;
    const unsigned n=blocks-at<most ? blocks-at : most;
    status=depth ? readBatch(lba+at,n,depth) : hostRead4kLocked(0,lba+at,n);
    if (status==kIOReturnSuccess) {
      uint64_t t=mach_absolute_time();
      memcpy(static_cast<uint8_t *>(out)+at*4096,gHost.virt+(depth?kPayload:kDataOffset),n*4096);
      ioTime.copy+=mach_absolute_time()-t;
      at+=n;
    } else if (!depth) ++ioTime.errors;
    gHost.turn.give();
  }
  pong_memvote_ufs_done();
  return status;
}
static unsigned long long elapsedNs(uint64_t ticks) {
  uint64_t ns;
  absolutetime_to_nanoseconds(ticks,&ns);
  return ns;
}
}

extern "C" void pong_ufs_copy_time(uint64_t ticks) {
  __atomic_fetch_add(&finalCopyTicks,ticks,__ATOMIC_RELAXED);
}

// The I/O descriptor is prepared. Several may read at once, also beside a write: what they share belongs to gHost.turn.
// No direct DMA to client pages. Mode 0 keeps the sector-at-a-time baseline.
// A concurrent downshift can only reduce the size on the next chunk.
extern "C" uint64_t pong_data_read(IOMemoryDescriptor *buf,uint64_t pos,uint64_t len,unsigned urgency) {
  if (!buf || buf->getDirection()!=kIODirectionIn || buf->getLength()<len ||
      !gHost.turn.lock || !pmos::inside(pos,len,0,pmos::dataBytes)) return 0;
  uint64_t done=0;
  while (done<len) {
    const uint64_t at=pos+done;
    const unsigned skip=at%pmos::sector;
    const uint64_t lba=pmos::dataFirst+at/pmos::sector;
    turnForRead(urgency);
    const unsigned depth=pong_ufs_depth();
    const unsigned limit=depth?readTurn(urgency):pmos::sector;
    unsigned take=limit-skip;
    if (take>len-done) take=unsigned(len-done);
    const unsigned blocks=(skip+take+pmos::sector-1)/pmos::sector;
    bool ok=pongDataSelected && pongDataHealthy() &&
            pmos::inside(lba,blocks,pmos::dataFirst,pmos::dataEnd);
    if (ok) ok=(depth ? readBatch(lba,blocks,depth) :
                       hostRead4kLocked(0,lba,1))==kIOReturnSuccess;
    if (ok) {
      const uint64_t t=mach_absolute_time();
      const uint8_t *p=gHost.virt+(depth?kPayload:kDataOffset);
      ok=buf->writeBytes(done,p+skip,take)==take;
      __atomic_fetch_add(&finalCopyTicks,mach_absolute_time()-t,__ATOMIC_RELAXED);
    }
    if (!ok) { pongDataFailed=true; ++ioTime.errors; }
    gHost.turn.give();
    if (!ok) break;
    done+=take;
  }
  return done;
}

namespace {
// Both callers have gHost.turn. Keep the intermediate boot rows private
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
      // Compare a whole MiB of immutable OS.vroot with eight original commands.
      // The reference DMA buffer is disjoint. No persistent writes or
      // arbitrary addresses can be requested via this control.
      constexpr uint64_t base=pmos::first+16657ULL*256; // pinned RootLayout
      static_assert(base+256<=pmos::first+pmos::imageBytes/4096,"sample in OS table");
      if (readBatch(base,256,next)!=kIOReturnSuccess) rc=EIO;
      for (unsigned i=0; i<8 && !rc; ++i) {
        if (hostRead4kLocked(0,base+i*32,32)!=kIOReturnSuccess ||
            memcmp(gHost.virt+kDataOffset,gHost.virt+kPayload+i*kLegacyMax,kLegacyMax))
          rc=EIO;
      }
      if (rc) {
        ++ioTime.errors;
        __atomic_store_n(&readDepth,0U,__ATOMIC_RELEASE);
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
  __atomic_store_n(&readDepth,active,__ATOMIC_RELEASE);
  IOLog("PONG_UFS boot target=%u passed=%u depth=%u rc=%d\n",target,passed,active,rc);
}
}

extern "C" int pong_ufs_select(unsigned next) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY; // never EAGAIN: XNU repeats such a sysctl for ever
  pong_memvote_disk();
  gHost.turn.take();
  const int rc=checkDepthLocked(pong_ufs_depth(),next);
  if (!rc) __atomic_store_n(&readDepth,next,__ATOMIC_RELEASE);
  gHost.turn.give();
  pong_memvote_ufs_done();
  return rc;
}

extern "C" int pong_ufs_format(char *out,size_t len) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE))
    return snprintf(out,len,"ready=0");
  gHost.turn.take();
  UfsTiming t=ioTime;
  const UfsWriteTiming w=writeTime;
  const unsigned depth=pong_ufs_depth(), ready=pongDataHealthy(), armed=pongDataArmed;
  const unsigned is=read32(gHost.hc,0x20);
  const unsigned gfsr=read32(gHost.smmu,0x48);
  const unsigned fsr=read32(gHost.cb,0x58)&kSmmuFsrFault;
  gHost.turn.give();
  const uint32_t *v=survey.mib;
  const unsigned n=survey.samples;
  return snprintf(out,len,
    "ready=%u armed=%u depth=%u slots=%u valid=%x dmeErr=%x connected=%u/%u active=%u/%u gear=%u/%u series=%u pwr=%x mode=%s/%s "
    "coreAxiHz=%u uniproHz=%u iceHz=%u cfg=%x/%x/%x sys1us=%u "
    "sweepN=%u meanWaitNs=%llu/%llu/%llu meanSetupNs=%llu/%llu/%llu meanCacheNs=%llu/%llu/%llu meanPolls=%llu/%llu/%llu "
    "reads=%llu bytes=%llu writes=%llu batches=%llu peak=%u mask=%x polls=%llu waitNs=%llu setupNs=%llu cacheNs=%llu bounceNs=%llu clientNs=%llu verifyNs=%llu lockNs=%llu "
    "pacedUs=%llu multi=%llu large=%llu seenPeak=%u writeWaitNs=%llu writeCacheNs=%llu writePrepNs=%llu writePolls=%llu "
    "errors=%u integrity=%u rootFail=%llu is=%x fault=%x smmu=%x/%x "
    "writeSlots=%u rtt=%u writeBatches=%llu writeBytes=%llu writeLongestNs=%llu",
    ready,armed,depth,(gRootDiagnostic.cap&31)+1,survey.valid,survey.error,
    v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],linkMode(v[7]&15),linkMode(v[7]>>4),
    survey.hz[0],survey.hz[1],survey.hz[2],survey.cfg[0],survey.cfg[1],survey.cfg[2],survey.sys1us,
    n,elapsedNs(survey.wait[0])/n,elapsedNs(survey.wait[1])/n,elapsedNs(survey.wait[2])/n,
    elapsedNs(survey.prep[0])/n,elapsedNs(survey.prep[1])/n,elapsedNs(survey.prep[2])/n,
    elapsedNs(survey.cache[0])/n,elapsedNs(survey.cache[1])/n,elapsedNs(survey.cache[2])/n,
    (unsigned long long)(survey.polls[0]/n),(unsigned long long)(survey.polls[1]/n),(unsigned long long)(survey.polls[2]/n),
    (unsigned long long)t.reads,(unsigned long long)t.bytes,(unsigned long long)t.writes,
    (unsigned long long)t.batches,t.peak,t.lastMask,(unsigned long long)t.polls,
    elapsedNs(t.wait),elapsedNs(t.setup),elapsedNs(t.cache),elapsedNs(t.copy),
    elapsedNs(__atomic_load_n(&finalCopyTicks,__ATOMIC_RELAXED)),
    elapsedNs(__atomic_load_n(&native_ufs_verify_ticks,__ATOMIC_RELAXED)),elapsedNs(t.locks),
    (unsigned long long)t.pacedUs,(unsigned long long)t.multi,(unsigned long long)t.large,t.seenPeak,
    elapsedNs(t.writeWait),elapsedNs(t.writeCache),elapsedNs(t.writePrep),(unsigned long long)t.writePolls,
    t.errors,native_ufs_integrity_failures,(unsigned long long)native_ufs_block_failures,is,is&kUfsFatalStatus,gfsr,fsr,
    pong_ufs_write(),((gRootDiagnostic.cap>>8)&255)+1,(unsigned long long)w.batches,(unsigned long long)w.bytes,elapsedNs(w.longest));
}
