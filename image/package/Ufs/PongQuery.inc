// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after PerfIO.inc. The chip's WriteBooster: read its state, and switch it on or off, both only when a root sysctl asks.
// Same rules as Linux (ufshcd.c: ufshcd_wb_probe, ufshcd_configure_wb, ufshcd_wb_force_disable) for a chip on Qualcomm's controller.
// One query at a time, in slot 0 on an idle host by whoever has everything (gHost.slots), so never beside a read or write. Nothing is sent twice.
#include "PmosQuery.h"
namespace {
// A command table of its own in the unused rest of the page of the first one. Tag 1 in slot 0, like the queries of the start.
constexpr uint32_t kQueryTable=kUcdOffset+kTableStride;
static_assert(!(kQueryTable&127) && kUcdOffset+kPrdtOffset+16<=kQueryTable && kQueryTable+kPrdtOffset<=kDataOffset,"query table");
// Linux waits 1.5 s and asks up to three times. We cannot ask again, because a late answer would meet the next command, so we wait as long
// as all three.
constexpr unsigned kQueryUs=4500000;
static bool flagSwitching; // only inside pong_ufs_wb_set, by whoever has everything

constexpr uint32_t kQueryEntry=0x11000000U; // with an interrupt at the end, like the batches
static void buildQuery(pmos::Query q) {
  uint8_t *u=gHost.virt+kQueryTable;
  bzero(u,kPrdtOffset);
  u[0]=0x16;
  u[3]=1;
  u[5]=pmos::queryChanges(q) ? 0x81 : 1;
  u[12]=q.opcode;
  u[13]=q.idn;
  if (q.opcode==pmos::readDescriptor) u[19]=255; // always whole, some chips refuse a part
  uint32_t *w=reinterpret_cast<uint32_t *>(gHost.virt);
  const uint64_t pa=gHost.phys+kQueryTable;
  w[0]=kQueryEntry;
  w[1]=0;
  w[2]=15;
  w[3]=0;
  w[4]=uint32_t(pa);
  w[5]=uint32_t(pa>>32);
  w[6]=(512U>>2)|((kRspOffset>>2)<<16);
  w[7]=(kPrdtOffset>>2)<<16;
}
// nomerge: check-pmos.py counts the three calls in the linked kernel.
static __attribute__((noinline)) void validateQuery(pmos::Query q) {
  const uint8_t *u=gHost.virt+kQueryTable;
  const volatile uint8_t *dma=u;
  uint8_t request[32];
  for (unsigned j=0;j<32;++j) request[j]=dma[j];
  if (!gHost.ready || gHost.poisoned || gHost.writeLba || gHost.blocks!=pmos::capacity || pongDataFailed ||
      !pmos::queryOK(request,q,flagSwitching))
    [[clang::nomerge]] denyPacket("query packet",u);
  const volatile uint32_t *w=reinterpret_cast<const volatile uint32_t *>(gHost.virt);
  if (w[0]!=kQueryEntry || w[1] || w[2]!=15 || w[3] || (uint64_t(w[5])<<32|w[4])!=gHost.phys+kQueryTable ||
      w[6]!=((512U>>2)|((kRspOffset>>2)<<16)) || w[7]!=(kPrdtOffset>>2)<<16)
    [[clang::nomerge]] denyPacket("query UTRD",u);
  if ((uint64_t(read32(gHost.hc,0x54))<<32|read32(gHost.hc,0x50))!=gHost.phys ||
      !(read32(gHost.hc,0x60)&1) || read32(gHost.hc,0x78) ||
      read32(gHost.hc,0x58) || (read32(gHost.hc,0x20)&kUfsFatalStatus))
    [[clang::nomerge]] denyPacket("query doorbell",u);
}
// What came back, when the exchange itself was in order: 0 is a plain GOOD, 0xf6 to 0xff the device's own refusal codes. The last two are
// ours. After all of these the disk goes on.
enum : unsigned { kQueryGood=0, kQueryOdd=0x100, kQueryNotAsked=0x200 };
struct QueryAnswer { unsigned code; uint32_t value, length; const uint8_t *data; };

// The caller has everything. Success means a clean answer, which may be a refusal. In any other case nothing was sent (NotReady), or it is
// unclear what the device did or still does, and the host stops as after a failed transfer (batchError).
static __attribute__((noinline)) IOReturn sendQuery(pmos::Query q,QueryAnswer &a) {
  a={kQueryNotAsked,0,0,nullptr};
  if (!pmos::queryKnown(q) || !pongDataHealthy() || gHost.writeLba || !hostIdle(~0U)) return kIOReturnNotReady;
  const ReadExtent slot={0,1,1,0}; // drainReads: slot 0 alone
  ++gRootDiagnostic.command;
  gRootDiagnostic.type=0x16;
  gRootDiagnostic.opcode=q.opcode;
  gRootDiagnostic.lun=0;
  gRootDiagnostic.scsi=0xffff;
  gRootDiagnostic.protocol=gRootDiagnostic.sense=gRootDiagnostic.residual=0;
  buildQuery(q);
  validateQuery(q);
  cacheCivac(gHost.virt,64);
  cacheCivac(gHost.virt+kQueryTable,kPrdtOffset);
  hostWrite(0x20,1);
  uint64_t deadline;
  clock_interval_to_deadline(kQueryUs,kMicrosecondScale,&deadline);
  Drain d;
  uint32_t mask=slot.mask();
  __asm__("" : "+r"(mask)); // in a register by now: between the last check and the doorbell there is room for nothing
  validateQuery(q);
  hostWrite(0x58,mask);
  const IOReturn rc=drainReads(slot,q.opcode,deadline,d);
  if (rc!=kIOReturnSuccess) return rc;
  const uint8_t *r=gHost.virt+kQueryTable+kRspOffset;
  cacheInvalidate(r,512);
  gRootDiagnostic.response=loadBe32(r);
  const unsigned code=r[6], length=unsigned(r[10])<<8|r[11];
  const bool echo=r[12]==q.opcode && r[13]==q.idn && !r[14] && !r[15];
  // The answer to this request and nothing else. Only a refusal may leave out which request it means.
  if (r[0]!=0x36 || r[2] || r[3]!=1 || r[8] || length>(q.opcode==pmos::readDescriptor ? 255U : 0U) ||
      (code ? code<0xf6 || !(echo || pmos::zeros(r+12,4)) : !echo))
    return batchError(kIOReturnIOError,0,0);
  if (!hostIdle(~0U) || read32(gHost.smmu,0x48) || (read32(gHost.cb,0x58)&kSmmuFsrFault))
    return batchError(kIOReturnIOError,0,32);
  a={code,loadBe32(r+20),length,r+32};
  if (!code && (r[1] || r[7])) a.code=kQueryOdd; // flags or a status that no query answer should have
  gRootDiagnostic.result=gRootDiagnostic.ocs=0;
  return kIOReturnSuccess;
}

// Everything the sysctl prints, in the order it is asked.
enum { kDevice, kUnit, kGeometry, kBooster, kFlush, kFlushAsleep, kAvailable, kCurrent, kLife, kAsked };
constexpr pmos::Query kAsk[kAsked]={{1,0},{1,2},{1,7},{5,pmos::flagBooster},{5,pmos::flagFlush},{5,pmos::flagFlushAsleep},{3,0x1d},{3,0x1f},{3,0x1e}};
struct BoosterState {
  unsigned code[kAsked];
  uint32_t value[kAsked];
  uint32_t length, version, features, featuresOld, preserve, type, sharedUnits, unitUnits; // device and unit descriptor
  uint32_t segment, allocation, maxUnits, maxLuns, factor, reductions, types;              // geometry descriptor
};
// A field that a shorter descriptor does not have reads as 0, which means "not supported" for all of these. Linux does the same.
static uint32_t field(const QueryAnswer &a,unsigned at,unsigned size) {
  uint32_t v=0;
  if (at+size<=a.data[0]) for (unsigned i=0;i<size;++i) v=v<<8|a.data[at+i];
  return v;
}
static IOReturn askLocked(BoosterState &s,unsigned k) {
  QueryAnswer a;
  const pmos::Query q=kAsk[k];
  const IOReturn rc=sendQuery(q,a);
  s.code[k]=a.code;
  s.value[k]=a.value;
  if (rc!=kIOReturnSuccess || a.code!=kQueryGood) return rc;
  if (q.opcode==pmos::readFlag ? a.value>1 : k==kAvailable ? a.value>10 : k==kLife ? a.value>11 : false) s.code[k]=kQueryOdd;
  if (q.opcode!=pmos::readDescriptor) return rc;
  if (a.length<2 || a.data[0]<2 || a.data[0]>a.length || a.data[1]!=q.idn) { s.code[k]=kQueryOdd; return rc; }
  if (k==kDevice) {
    s.length=a.data[0];
    s.version=field(a,0x10,2);
    s.featuresOld=field(a,0x1f,1);
    s.features=field(a,0x4f,4);
    s.preserve=field(a,0x53,1);
    s.type=field(a,0x54,1);
    s.sharedUnits=field(a,0x55,4);
  } else if (k==kUnit) s.unitUnits=field(a,0x29,4);
  else {
    s.segment=field(a,0x0d,4);
    s.allocation=field(a,0x11,1);
    s.maxUnits=field(a,0x4f,4);
    s.maxLuns=field(a,0x53,1);
    s.factor=field(a,0x54,1);
    s.reductions=field(a,0x55,1);
    s.types=field(a,0x56,1);
  }
  return rc;
}
static IOReturn askAllLocked(BoosterState &s) {
  s=BoosterState{};
  for (unsigned k=0;k<kAsked;++k) s.code[k]=kQueryNotAsked;
  for (unsigned k=0;k<kAsked;++k) {
    const IOReturn rc=askLocked(s,k);
    if (rc!=kIOReturnSuccess) return rc;
  }
  return kIOReturnSuccess;
}

// The units that serve LUN 0. A dedicated buffer of another LUN is of no use to Data, and only index 0 can be asked anyway.
static uint32_t boosterUnits(const BoosterState &s) { return s.type==1 ? s.sharedUnits : s.type==0 ? s.unitUnits : 0; }
// Why it must not be switched on, or 0. The conditions of ufshcd_wb_probe, and every answer has to be a plain GOOD.
enum { kFine, kNever, kBadAnswer, kNoBuffer, kWorn, kNotTaken, kNotUndone, kStopped };
static const char *const kReason[]={"none","not switched","answer not GOOD","no buffer","life time used up","flag did not change","not undone, see flags","host not ready"};
static unsigned boosterRefusal(const BoosterState &s) {
  if (s.code[kDevice]!=kQueryGood || s.code[kUnit]!=kQueryGood) return kBadAnswer;
  if ((s.version<0x310 && s.version!=0x220) || !(s.features&0x100) || !boosterUnits(s)) return kNoBuffer; // it may refuse the rest
  for (unsigned k=0;k<kAsked;++k) if (s.code[k]!=kQueryGood) return kBadAnswer;
  return s.value[kLife]>=11 ? kWorn : kFine;
}

static int boosterSet=-1;             // the last switch that worked, -1 before the first: the flags are as the boot firmware left them
static unsigned boosterReason=kNever; // how its last call ended

// Brings the three flags to `on`, in Linux's order, and reads each one back. Only a flag that differs is sent.
static unsigned moveFlagsLocked(BoosterState &s,const bool (&on)[3],bool backwards) {
  const unsigned order[]={kBooster,kFlushAsleep,kFlush};
  unsigned result=kFine;
  for (unsigned i=0;i<3;++i) {
    const unsigned k=order[backwards ? 2-i : i];
    const bool want=on[k-kBooster];
    if (s.code[k]==kQueryGood && s.value[k]==want) continue;
    QueryAnswer a;
    if (sendQuery({want ? pmos::setFlag : pmos::clearFlag,kAsk[k].idn},a)!=kIOReturnSuccess) return kStopped;
    const unsigned code=a.code;
    if (askLocked(s,k)!=kIOReturnSuccess) return kStopped;
    if (code!=kQueryGood || s.code[k]!=kQueryGood) result=kBadAnswer;
    else if (s.value[k]!=want) result=kNotTaken;
    else continue;
    if (!backwards) return result; // the way back tries all three
  }
  return result;
}
}

// 1: the flags Linux sets for this chip at start, 0: all three cleared, as when Linux gives up on the buffer. Not remembered by the chip.
extern "C" int pong_ufs_wb_set(int next) {
  if (next!=0 && next!=1) return EINVAL;
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return EBUSY;
  pong_memvote_disk(); // a query's frames need fast DRAM too, see PongFastMemory in PongDisk.h
  gHost.slots.takeAll();
  unsigned reason=kStopped;
  BoosterState s;
  // On needs what the fast writes need. Off only needs a host that answers.
  const bool ready=pongDataHealthy() && (!next || (pongDataArmed && native_owner_root_accepted==1 && survey.valid==255 &&
                                                   !ioTime.errors && !native_ufs_integrity_failures));
  if (ready && askAllLocked(s)==kIOReturnSuccess) {
    const bool all[3]={next==1,next==1,next==1};
    const bool was[3]={s.value[kBooster]==1,s.value[kFlush]==1,s.value[kFlushAsleep]==1};
    // Off needs only the flags. It must work when the life time is used up, that is what it is for.
    reason=next ? boosterRefusal(s) :
           s.code[kBooster] || s.code[kFlush] || s.code[kFlushAsleep] ? unsigned(kBadAnswer) : unsigned(kFine);
    if (reason==kFine) {
      flagSwitching=true;
      reason=moveFlagsLocked(s,all,!next);
      if (next && reason==kFine) {
        // Both may read 0 while the buffer is off. Now they count.
        if (askLocked(s,kCurrent)!=kIOReturnSuccess || askLocked(s,kLife)!=kIOReturnSuccess) reason=kStopped;
        else if (s.code[kCurrent] || s.code[kLife]) reason=kBadAnswer;
        else reason=s.value[kLife]>=11 ? kWorn : !s.value[kCurrent] ? kNoBuffer : kFine;
      }
      if (next && reason!=kFine && reason!=kStopped) {
        const unsigned back=moveFlagsLocked(s,was,true);
        if (back!=kFine) reason=back==kStopped ? kStopped : kNotUndone; // every other reason promises the flags of before
      }
      flagSwitching=false;
      if (reason==kFine) __atomic_store_n(&boosterSet,next,__ATOMIC_RELEASE);
    }
  }
  boosterReason=reason;
  gHost.slots.giveAll();
  pong_memvote_ufs_done();
  IOLog("PONG_UFS WriteBooster %s: %s\n",next ? "on" : "off",kReason[reason]);
  return reason==kFine ? 0 : reason==kNoBuffer ? ENOTSUP : reason==kWorn ? EDQUOT : EIO;
}
extern "C" int pong_ufs_wb(void) { return __atomic_load_n(&boosterSet,__ATOMIC_ACQUIRE); }

// Asks the chip on every call. Sizes in MiB are the buffer as the chip counts it, in units of allocation unit times segment size.
extern "C" int pong_ufs_wb_format(char *out,size_t len) {
  if (!__atomic_load_n(&surveyReady,__ATOMIC_ACQUIRE)) return snprintf(out,len,"ready=0");
  pong_memvote_disk();
  gHost.slots.takeAll();
  BoosterState s;
  const uint64_t t=mach_absolute_time();
  const IOReturn rc=askAllLocked(s);
  const uint64_t took=mach_absolute_time()-t;
  const unsigned healthy=pongDataHealthy();
  const int set=boosterSet;
  const unsigned reason=boosterReason, errors=ioTime.errors;
  gHost.slots.giveAll();
  pong_memvote_ufs_done();
  const uint64_t unitKiB=uint64_t(s.segment)*s.allocation/2;
  const unsigned *c=s.code;
  return snprintf(out,len,
    "ready=%u rc=%x set=%d last=\"%s\" now=\"%s\" "
    "spec=%x ext=%x extOld=%x wb=%u type=%u preserve=%u sharedUnits=%u lunUnits=%u unitKiB=%llu bufferMiB=%llu "
    "en=%u flush=%u flushAsleep=%u avail=%u/10 cur=%u curMiB=%llu life=%u "
    "maxUnits=%u maxLuns=%u factor=%u reductions=%u types=%u deviceLen=%u "
    "codes=%x/%x/%x/%x/%x/%x/%x/%x/%x us=%llu errors=%u",
    healthy,unsigned(rc),set,kReason[reason],kReason[rc==kIOReturnSuccess ? boosterRefusal(s) : unsigned(kStopped)],
    s.version,s.features,s.featuresOld,s.features>>8&1,s.type,s.preserve,s.sharedUnits,s.unitUnits,
    (unsigned long long)unitKiB,(unsigned long long)(boosterUnits(s)*unitKiB>>10),
    s.value[kBooster],s.value[kFlush],s.value[kFlushAsleep],s.value[kAvailable],s.value[kCurrent],
    (unsigned long long)(s.value[kCurrent]*unitKiB>>10),s.value[kLife],
    s.maxUnits,s.maxLuns,s.factor,s.reductions,s.types,s.length,
    c[0],c[1],c[2],c[3],c[4],c[5],c[6],c[7],c[8],elapsedNs(took)/1000,errors);
}
