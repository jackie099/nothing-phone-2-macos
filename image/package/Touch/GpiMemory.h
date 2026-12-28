// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside Spi4::Gpi. The descriptor owns all rings and both data buffers.
// Three contiguous XNU pages, one CPU mapping. Only the first 16 KiB
// can be translated for the device. The other two hold independent GPI and QUP walk tables.
constexpr unsigned PageBytes = 16384, EvRing = 0, TxRing = 4096, RxRing = 5120;
constexpr unsigned TxData = 8192, RxData = 12288, Guard = 64, WireBytes = 36;
constexpr unsigned Allocation = 3*PageBytes, Iova = 0x100000;
static_assert(Iova+PageBytes <= 0x200000);
static IOBufferMemoryDescriptor *owner;
static uint8_t *mem;
static uint64_t pa;
static void cache(unsigned offset, unsigned size, bool invalidate = false) {
  // No dirty CPU lines in device-written regions after posting.
  uintptr_t begin = uintptr_t(mem + offset);
  __asm__ volatile("dsb sy" ::: "memory");
  for (uintptr_t p = begin & ~uintptr_t(63); p < begin + size; p += 64) {
    if (invalidate) __asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
    else __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
  }
  __asm__ volatile("dsb sy" ::: "memory");
}

static bool allocate() {
  owner = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
      IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous) |
      IOOptionBits(kIOMemoryMapperNone), Allocation, PageBytes);
  if (!owner) return false;
  IOByteCount length = 0;
  pa = owner->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
  mem = static_cast<uint8_t *>(owner->getBytesNoCopy());
  note("pong-touch: GPI phys=%llx span=%llu\n", (unsigned long long)pa, (unsigned long long)length);
  if (!mem || !pa || length < Allocation || (pa & (PageBytes - 1)) ||
      (uintptr_t(mem) & 63) || pa > (1ull << 36) - Allocation) return false;
  memset(mem, 0, Allocation);
  return true;
}

// SMMUv2, 36-bit VA/PA and 4 KiB granules. L1[0] -> L2[0] ->
// L3[256:259]. No blocks or other valid descriptors. nG, AF, IS,
// AttrIndx 1 (MAIR=ff), unprivileged access, PXN/UXN. The TRE and
// transmit pages are read-only. EV and RX receive device writes.
constexpr unsigned Granule = 4096, Entries = Granule/8;
static_assert(Iova==256*Granule && PageBytes==4*Granule && TxRing==Granule &&
              RxRing<2*Granule && TxData==2*Granule && RxData==3*Granule);
static uint64_t descriptor(unsigned index, bool payload) {
  uint64_t tables = pa+(payload ? 2 : 1)*PageBytes;
  if (index==0) return (tables+Granule)|3;
  if (index==Entries) return (tables+2*Granule)|3;
  unsigned i = index-(2*Entries+Iova/Granule);
  if (i>=4 || (payload && i<2)) return 0;
  return (pa+i*Granule) | (3ull<<53) | 0xf47 | ((i==1 || i==2) ? 0x80 : 0);
}
static void buildTables() {
  auto table = reinterpret_cast<uint64_t *>(mem+PageBytes);
  // The SE data master must never see EV, either TRE ring or the tables.
  for (unsigned n=0; n<PageBytes/8; ++n) {
    table[n] = descriptor(n,false);
    table[PageBytes/8+n] = descriptor(n,true);
  }
  cache(PageBytes,2*PageBytes);
}
static bool verifyTables() {
  auto table = reinterpret_cast<volatile const uint64_t *>(mem+PageBytes);
  for (unsigned n=0; n<PageBytes/8; ++n)
    if (table[n]!=descriptor(n,false) || table[PageBytes/8+n]!=descriptor(n,true)) return block("S1 table changed");
  return true;
}

#include "../PongSmmu.h"
namespace Stream {
using PongUsb::smmu;
extern "C" int pong_touch_ld32(uintptr_t, uint32_t *);
extern "C" int pong_touch_ld64(uintptr_t, uint64_t *);
extern "C" int pong_touch_st32(uintptr_t, uint32_t);
extern "C" int pong_touch_st64(uintptr_t, uint64_t);
constexpr unsigned Sid = 0x5b6, PayloadSid = 0x5a3, Fault = 0x20000;
constexpr unsigned Usb = 73, Root = 74, Groups = 113, Pages = 128, Banks = 75;
constexpr unsigned Excluded = 72;
static_assert(Banks<=78 && Groups<=120 && Excluded+1==Usb && Root+1==Banks);
static unsigned cr0;
static unsigned smr(unsigned i) { return 0x800+4*i; }
static unsigned route(unsigned i) { return 0xc00+4*i; }
static unsigned bar(unsigned i) { return 0x1000+4*i; }
static unsigned attr(unsigned i) { return 0x1800+4*i; }
static unsigned context(unsigned i) { return (Pages+i)*4096; }
static bool candidate(unsigned i) { return i>0 && i<Excluded; }

// Refuse the excluded GR1 words and CB page even if a future caller
// computes one of them by mistake. Never use an S2CR as an MMIO index.
static bool accessible(unsigned off) {
  return !halted && smmu.p && !(off&3) && off<context(Banks) &&
         off!=bar(Excluded) && off!=attr(Excluded) && off!=0x1400+4*Excluded &&
         (off>>12)!=Pages+Excluded;
}
static bool load(unsigned off, unsigned &v, bool probe=false) {
  if (!accessible(off)) return fault("SMMU access denied");
  before('m',off);
  if (!pong_touch_ld32(uintptr_t(smmu.p)+off,&v)) return true;
  note("pong-touch: SEA read32 off=%x probe=%u\n",off,unsigned(probe));
  return probe ? false : fault("SMMU read abort");
}
static bool expect(unsigned off, unsigned value, unsigned mask=~0u) {
  unsigned got;
  if (!load(off,got)) return false;
  if ((got & mask) == value) return true;
  note("pong-touch: SMMU reg=%x want=%x mask=%x got=%x\n",off,value,mask,got);
  if (got==~0u || off==0x48 || mask==PongUsb::kSmmuFsrFault) return fault("SMMU fault");
  return block("SMMU mismatch");
}
constexpr unsigned Bar = 0x1f300, Tcr2 = 0x38011, Tcr = 0x809c351c;
constexpr unsigned Mair = 0xff44, Enable = 0x1027;

// Two fixed clients. Each has an independent bank, nG ASID, table
// and exact stream match. Neither can borrow a foreign mapping.
struct Domain {
  unsigned sid;
  unsigned bank, slot, initialControl;
  bool bankWritten, tablesWritten, activated, routeWritten, matchWritten, reported;
  unsigned match() const { return 0x80000000u | sid; }
  uint64_t tag() const { return uint64_t(sid)<<48; }
  unsigned cb(unsigned reg) const { return context(bank)+reg; }
  bool chosen() const { return (sid==Sid || sid==PayloadSid) && candidate(bank) && slot && slot<Groups-1; }

  bool loadWide(unsigned reg, uint64_t &v) {
    if (!chosen() || (reg!=0x20 && reg!=0x28 && reg!=0x60) || !accessible(cb(reg)))
      return fault("SMMU read64 denied");
    before('q',cb(reg));
    return !pong_touch_ld64(uintptr_t(smmu.p)+cb(reg),&v) || fault("SMMU read64 abort");
  }

  // Match Linux arm_smmu_write_context_bank and io-pgtable-arm. No
  // context IRQ handler. CFRE=1, CFIE=CFCFG=HUPCF=0, fault by termination.
  // Use a distinct 16-bit ASID outside the low bank-indexed range.
  uint64_t base() const { return tag() | (pa+(sid==PayloadSid ? 2 : 1)*PageBytes); }
  bool permitted(unsigned off, unsigned v) {
    if (!chosen() || !bankWritten) return false;
    if (off==smr(slot)) return matchWritten && (v==match() || !v);
    if (off==route(slot)) return routeWritten && (v==bank || v==Fault);
    if (off==bar(bank)) return v==Bar;
    if (off==attr(bank)) return v==1;
    if (off<cb(0)) return false;
    switch (off-cb(0)) {
      case 0: return !v || v==Enable;
      case 0x10: return v==Tcr2;
      case 0x30: return v==Tcr;
      case 0x38: return v==Mair;
      case 0x3c: return !v;
      case 0x610: return v==sid;
      case 0x7f0: return v==~0u;
      default: return false;
    }
  }
  bool put(unsigned off, unsigned v) {
    if (!accessible(off) || !permitted(off,v)) return fault("SMMU store denied");
    before('M',off,v);
    return !pong_touch_st32(uintptr_t(smmu.p)+off,v) || fault("SMMU write abort");
  }
  bool putWide(unsigned reg, uint64_t v) {
    if (!chosen() || !bankWritten || !accessible(cb(reg)) ||
        (reg!=0x20 && reg!=0x28) || (v && v!=(reg==0x20 ? base() : tag())))
      return fault("SMMU store64 denied");
    before('Q',cb(reg),v);
    return !pong_touch_st64(uintptr_t(smmu.p)+cb(reg),v) || fault("SMMU write64 abort");
  }
  bool clean(bool print=false) {
    if (!expect(0x48,0) || !expect(context(Usb)+0x58,0,PongUsb::kSmmuFsrFault) ||
        !expect(context(Root)+0x58,0,PongUsb::kSmmuFsrFault)) return false;
    if (!bankWritten) return true;
    unsigned fsr;
    if (!load(cb(0x58),fsr)) return false;
    if (print) note("pong-touch: release SID %x CB%u FSR=%08x\n",sid,bank,fsr);
    if (!(fsr&PongUsb::kSmmuFsrFault)) return true;
    if (fsr==~0u || (fsr&(1u<<30))) return fault("S1 FSR unavailable or stalled");
    if (reported) return true; // cleanup only, never another submission
    reported = true;
    note("pong-touch: S1 fault CB%u FSR=%08x\n",bank,fsr);
    unsigned syn0, syn1;
    uint64_t far;
    if (!load(cb(0x68),syn0) || !load(cb(0x6c),syn1) || !loadWide(0x60,far)) return false;
    note("pong-touch: S1 FAR=%llx FSYNR=%x/%x\n",(unsigned long long)far,syn0,syn1);
    return block("S1 context fault");
  }
  bool anchors() {
    if (halted || !smmu.p || PongUsb::smmuPages!=Pages || PongUsb::smmuSlot!=0 ||
        PongUsb::smmuBank!=Usb) return block("USB context unconfirmed");
    return expect(0x20,0x4c017e71) && expect(0x24,0x6000004b) && expect(0x28,0x5111) &&
           expect(0,cr0) && expect(0x48,0) && expect(smr(0),0x80000000) && expect(route(0),Usb) &&
           expect(smr(112),0x800000e0) && expect(route(112),Root);
  }
  bool identity(unsigned i) {
    if (i==Usb) { // a bypass, or the map of the whole memory that the port needs as a host: see installIdentity()
      for (unsigned n=0; __atomic_load_n(&PongUsb::usbBankMoving,__ATOMIC_SEQ_CST); ++n) {
        if (n==200) return block("USB context is changing");
        IOSleep(1);
      }
      return expect(bar(i),PongUsb::usbBank.bar) && expect(attr(i),1) && expect(context(i),PongUsb::usbBank.control);
    }
    return i==Root && expect(bar(i),0x10000) && expect(attr(i),1) && expect(context(i),0);
  }
  bool covers(unsigned m, unsigned sid) {
    return !((m ^ sid) & 0xffff & ~((m >> 16) & 0x7fff));
  }
  // No writes during discovery. Keep every existing valid SMR (including
  // handoffs 2800 and 402), reserve its translated CB even for a masked
  // mapping, and also leave CB0 alone after USB's handoff migration.
  bool scan(bool discover, bool live, bool *used=nullptr) {
    if (!anchors()) return false;
    if (!discover && (!chosen() || !expect(smr(slot),live ? match() : 0) ||
                      !expect(route(slot),live ? bank : Fault))) return false;
    for (unsigned i=Groups-2; i; --i) {
      if (!discover && i==slot) continue;
      unsigned m, r;
      if (!load(smr(i),m)) return false;
      if (m==~0u) return fault("SMR unavailable");
      if (!(m>>31)) {
        if (discover && !slot && !m) {
          // Only an empty SMR permits skipping an inaccessible S2CR.
          if (!load(route(i),r,true)) { if (halted) return false; continue; }
          if (r==Fault) slot=i;
        }
        continue;
      }
      if (covers(m,sid) || covers(m,0) || covers(m,0xe0)) return block("overlapping SID");
      if (!load(route(i),r)) return false;
      if (r==~0u) return fault("S2CR unavailable");
      if ((r&0x30000)==0x30000) return block("unknown route");
      if (r&0x30000) continue;
      unsigned target = r&255;
      if (target==Usb || target==Root || (!discover && target==bank))
        return block("shared context");
      if (discover && target<Banks) used[target]=true;
    }
    if (!slot) return block("no empty FAULT slot");
    return identity(Usb) && identity(Root) && clean();
  }
  bool audit(bool live) { return scan(false,live); }
  bool unused() {
    return chosen() && expect(bar(bank),0) && expect(attr(bank),0) &&
           expect(cb(0),initialControl) && expect(cb(0x58),0,PongUsb::kSmmuFsrFault);
  }
  bool survey(const Domain *rings = nullptr) {
    if (rings) {
      if (sid!=PayloadSid || !rings->chosen() || !rings->matchWritten || !expect(0,cr0)) return false;
    } else if (sid!=Sid || !load(0,cr0)) return false;
    if ((cr0 & PongSmmu::ControlMask) != PongSmmu::Handoff) {
      char reason[40];
      snprintf(reason,sizeof reason,"SMMU handoff cr0=%x",cr0);
      return block(reason);
    }
    bool used[Banks] = {};
    slot=bank=0;
    if (!scan(true,false,used)) return false;
    if (rings && (slot==rings->slot || !used[rings->bank] ||
                  !expect(smr(rings->slot),rings->match()) || !expect(route(rings->slot),rings->bank)))
      return block("GPI route moved during payload survey");
    for (unsigned i=1; i<Excluded && !halted && !cancelled(); ++i) {
      if (used[i]) continue;
      unsigned a, b, s, f;
      if (!load(bar(i),a,true) || a || !load(attr(i),b,true) || b ||
          !load(context(i),s,true) || (s&0x61) || !load(context(i)+0x58,f,true) ||
          (f&PongUsb::kSmmuFsrFault)) continue;
      bank=i;
      initialControl=s;
      if (!audit(false) || !unused()) return false;
      if (rings)
        note("pong-touch: SID 5a3 plan slot=%u empty CB%u sctlr=%x fsr=%x, no stores, next=205\n",slot,bank,s,f);
      else note("pong-touch: SID 5b6 plan cr0=%x slot=%u empty CB%u cbar=0 cba2r=0 sctlr=%x fsr=%x, no stores, next=201\n",
           cr0,slot,bank,s,f);
      return true;
    }
    return block("no free readable S1 bank");
  }

  bool syncAsid() {
    // nG leaves. Invalidate this ASID, never issue a global invalidate.
    if (!put(cb(0x610),sid) || !put(cb(0x7f0),~0u)) return false;
    uint64_t start = nowMs();
    for (unsigned n=0; n<4000 && nowMs()-start<250; ++n) {
      unsigned status;
      if (!load(cb(0x7f4),status)) return false;
      if (!status) { __builtin_arm_dsb(15); return true; }
      if (status!=1) return fault("S1 TLB status");
      IODelay(5);
    }
    return fault("S1 TLB sync timeout");
  }
  bool image(bool enabled, bool print) {
    unsigned a,b,s,t,u,m,h,f;
    uint64_t lo,hi;
    if (!chosen() || !load(bar(bank),a) || !load(attr(bank),b) || !load(cb(0),s) ||
        !load(cb(0x30),t) || !load(cb(0x10),u) || !loadWide(0x20,lo) || !loadWide(0x28,hi) ||
        !load(cb(0x38),m) || !load(cb(0x3c),h) || !load(cb(0x58),f)) return false;
    // ASIDPNE is an optional hint. AFE/TRE are effectively set for
    // AArch64. TBI cannot change a zero-extended 36-bit upstream VA.
    bool ok = a==Bar && b==1 && (enabled ? ((s^Enable)&~0x1006u)==0 : !s) &&
              t==Tcr && (u&~0x60u)==Tcr2 && lo==base() && hi==tag() && m==Mair && !h;
    if ((print && !polling) || !ok) {
      note("pong-touch: S1 CB%u cbar=%x cba2r=%x sctlr=%x tcr=%x tcr2=%x mair=%x/%x fsr=%x\n",
           bank,a,b,s,t,u,m,h,f);
      note("pong-touch: S1 TTBR0=%016llx TTBR1=%016llx IOVA=%x..103fff PA=%llx\n",
           (unsigned long long)lo,(unsigned long long)hi,sid==Sid?Iova:Iova+TxData,(unsigned long long)pa);
    }
    if (!ok) return block("S1 context mismatch");
    if ((f&PongUsb::kSmmuFsrFault) && !reported) {
      if (!clean()) return false;
      return block("S1 transient FSR");
    }
    return true;
  }
  bool ready() {
    return chosen() && expect(smr(slot),match()) && expect(route(slot),bank) &&
           expect(cb(0),Enable&~0x1006u,~0x1006u) && clean();
  }
  // No peripheral stores or translation requests. Read both sides of the
  // match again and check every descriptor before accepting the route.
  bool inspectRoute() {
    unsigned m,r;
    if (!bankWritten || !routeWritten || !matchWritten || !audit(true) || !image(true,true) ||
        !verifyTables() || !load(smr(slot),m) || !load(route(slot),r) ||
        m!=match() || r!=bank || !ready() || reported) return block("S1 route check");
    if (polling) return true;
    if (sid==PayloadSid)
      note("pong-touch: READ-ONLY SID 5a3 slot=%u smr=%08x s2cr=%x -> CB%u S1 OK leaves=2 TX-ro RX-rw\n",
           slot,m,r,bank);
    else note("pong-touch: READ-ONLY SID 5b6 slot=%u smr=%08x s2cr=%x -> CB%u S1 OK leaves=4 rw/ro/ro/rw\n",
         slot,m,r,bank);
    return true;
  }
  bool install() {
    if (!audit(false) || !unused() || !verifyTables() || cancelled()) return false;
    bankWritten = true;
    // Never expose a route until the disabled image, TLB synchronization
    // and enabled image have each been verified. No S2-type CBAR restore.
    if ((initialControl && !put(cb(0),0)) || !expect(cb(0),0) ||
        !put(attr(bank),1) || !expect(attr(bank),1) || !put(bar(bank),Bar) || !expect(bar(bank),Bar) ||
        !put(cb(0x10),Tcr2) || !expect(cb(0x10),Tcr2,~0x60u) ||
        !put(cb(0x30),Tcr) || !expect(cb(0x30),Tcr)) return false;
    tablesWritten=true;
    if (!putWide(0x20,base()) || !putWide(0x28,tag()) || !put(cb(0x38),Mair) || !put(cb(0x3c),0) ||
        !image(false,false) || !syncAsid() || !audit(false) || !image(false,false) ||
        !put(cb(0),Enable) || !image(true,false)) return false;
    activated=true;
    if (!audit(false) || cancelled() || !expect(smr(slot),0) || !expect(route(slot),Fault)) return false;
    routeWritten=true;
    if (!put(route(slot),bank) || !expect(route(slot),bank) || !expect(smr(slot),0) ||
        !anchors() || !image(true,false) || !clean() || cancelled() ||
        !expect(route(slot),bank) || !expect(smr(slot),0)) return false;
    matchWritten=true;
    if (!put(smr(slot),match()) || !audit(true) || !ready()) return false;
    note("pong-touch: SID %x exact slot=%u -> CB%u S1 enabled, no doorbells\n",sid,slot,bank);
    return true;
  }
  bool readSlot(unsigned off, unsigned &value) {
    if (!load(off,value)) return false;
    if (value==~0u) return fault("SMMU register unavailable");
    if (expect(off,value)) return true;
    if (!load(off,value)) return false;
    return value!=~0u && expect(off,value);
  }
  bool verifySlot(unsigned off, unsigned want) {
    return expect(off,want) || (!halted && expect(off,want));
  }
  bool withdraw() {
    if (!bankWritten) return true;
    if (!chosen() || !clean()) return false;
    // After confirmed quiescence. Never retry a store or disable an
    // unrecognized or newly shared bank. Pin on ambiguous ownership.
    if (routeWritten) {
      unsigned m,r;
      if (!readSlot(smr(slot),m) || !readSlot(route(slot),r)) return false;
      if (m) {
        if (!matchWritten || m!=match() || r!=bank) return block("slot ownership changed");
        if (!put(smr(slot),0) || !verifySlot(smr(slot),0)) return false;
      }
      matchWritten=false;
      if (r!=Fault && (!verifySlot(route(slot),bank) || !verifySlot(smr(slot),0) ||
          !put(route(slot),Fault) || !verifySlot(route(slot),Fault))) return false;
      routeWritten=false;
      note("pong-touch: SID %x withdrawn slot=%u smr=0 s2cr=20000\n",sid,slot);
    }
    if (!audit(false) && (halted || !audit(false))) return false;
    unsigned s;
    if (!readSlot(cb(0),s)) return false;
    // A previously verified live bank that is now disabled could have
    // been reassigned during the waits. Require the full owned image.
    if (activated || s) {
      if (!image(true,false) && (halted || !image(true,false))) return false;
      if (!put(cb(0),0)) return false;
      activated=false;
    }
    // A partial install with unknown attributes must not be followed by
    // an invalidation in the wrong translation regime.
    if (!verifySlot(cb(0),0) || !verifySlot(bar(bank),Bar) || !verifySlot(attr(bank),1) ||
        (!expect(cb(0x10),Tcr2,~0x60u) && (halted || !expect(cb(0x10),Tcr2,~0x60u)))) return false;
    if (!syncAsid()) return false;
    if (tablesWritten) {
      uint64_t lo,hi;
      if (!putWide(0x20,0) || !putWide(0x28,0) || !loadWide(0x20,lo) || !loadWide(0x28,hi) ||
          lo || hi) return false;
      tablesWritten=false;
      note("pong-touch: CB%u disabled TLBIASID=%x sync OK TTBRs cleared\n",bank,sid);
    }
    if (!verifySlot(cb(0),0) || (!audit(false) && (halted || !audit(false)))) return false;
    bankWritten=false;
    return true;
  }
};
static Domain rings = {Sid,0,0,0,false,false,false,false,false,false};
static Domain payload = {PayloadSid,0,0,0,false,false,false,false,false,false};

static bool inspectBoth() {
  return rings.bank!=payload.bank && rings.slot!=payload.slot &&
         rings.inspectRoute() && payload.inspectRoute() && rings.ready();
}
static bool ready() { return rings.ready() && payload.ready(); }
static bool clean() {
  return rings.clean() && (!payload.bankWritten || payload.clean());
}
static bool cleanForRelease() {
  // Both domains may have reported a terminating fault on the same
  // transfer. Record each independently. Never clear the syndromes.
  Domain *domains[] = {&rings,&payload};
  for (Domain *d : domains) {
    if (!d->bankWritten && d==&payload) continue;
    if (!d->clean(true) && (halted || !d->reported || !d->clean())) return false;
  }
  return true;
}
static bool withdraw() {
  return payload.withdraw() && rings.withdraw();
}
} // namespace Stream
