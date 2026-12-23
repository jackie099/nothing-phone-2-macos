// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside Spi4::Gpi. Berlin-D version, IC_INFO, reports and volatile ACK.
// No operator-selected address, transfer length, write or poll API.
struct Element { uint32_t lo, hi, len, flags; };
static_assert(sizeof(Element)==16 && Berlin::Version==0x10014 && WireBytes==8+28);
static_assert(EvRing+4096<=TxRing && TxRing+1024<=RxRing && RxRing+1024<=TxData &&
              TxData+WireBytes<=RxData-Guard && RxData+WireBytes+Guard<=PageBytes);
static constexpr uint8_t request[WireBytes] = {0xf1,0,1,0,0x14,255,255,255};
static void traceTre(const char *label, const Element &e) {
  note("pong-touch: TRE %s raw=%08x/%08x/%08x/%08x\n",label,e.lo,e.hi,e.len,e.flags);
}
// pmOS setup_gsi_xfer + gpi_create_spi_tre. SE4 clock index 0,
// 19.2 MHz / 5. CS0, mode 0, 8-bit words, packed both ways.
static constexpr Element format[] = {
  {0x03000004,0,5,0x220001}, // CONFIG0+CHAIN
  {3,0,0,0x200801},          // DUPLEX+LINK+CHAIN, no fragment
  {Iova+TxData,0,WireBytes,0x100200}
};
// Dedicated version, length and IC_INFO buffers. Rotate eight cache-line
// separated frame buffers. Reuse is permitted only after paired EOT,
// cursor and idle checks. The CPU never writes posted events.
static_assert(512+8+Berlin::MaxInfo+2*Guard<=1792 && 1792+8*256<=4096);
static_assert(8+Berlin::EventBytes+2*Guard<=256);
static unsigned wire, regAddr, txOffset, rxOffset, rxTre;
static Element receive, transmit[3];
static uint8_t message[8+Berlin::MaxInfo];
static unsigned txIndex(unsigned i) {
  return TxRing + (packet*48 + 16*i)%bytes[TxCh];
}
static void preparePage(unsigned reg=Berlin::Version, unsigned count=28) {
  regAddr=reg;
  // Zero count denotes the sole six-byte F0 write, never a zero-byte read.
  wire=count ? 8+count : 6;
  unsigned offset=packet<3 ? 256*packet : 1792+256*((packet-3)%8);
  txOffset=TxData+offset;
  rxOffset=RxData+offset;
  rxTre=RxRing+(packet*16)%bytes[RxCh];
  memcpy(message,request,8);
  for (unsigned i=0;i<4;++i) message[1+i]=uint8_t(reg>>(24-8*i));
  if (count) memset(message+8,0,count);
  else { message[0]=0xf0; message[5]=0; }
  memcpy(transmit,format,sizeof format);
  transmit[2]={Iova+txOffset,0,wire,0x100200};
  receive={Iova+rxOffset,0,wire,0x100000};
  memcpy(mem+txOffset,message,wire);
  memcpy(mem+rxTre,&receive,sizeof receive);
  for (unsigned i=0;i<3;++i) memcpy(mem+txIndex(i),transmit+i,16);
  memset(mem+rxOffset-Guard,0xa5,Guard);
  memset(mem+rxOffset+wire,0x5a,Guard);
  for (unsigned i=0; i<wire; ++i) mem[rxOffset+i]=uint8_t(0x96^i);
  if (!packet) cache(0,PageBytes);
  else {
    for (unsigned i=0;i<3;++i) cache(txIndex(i),16);
    cache(rxTre,16);
    cache(txOffset,wire);
    cache(rxOffset-Guard,wire+2*Guard);
  }
  if (polling) return;
  traceTre("TX0[0] CONFIG0",transmit[0]);
  traceTre("TX0[1] GO",transmit[1]);
  traceTre("TX0[2] DMA",transmit[2]);
  traceTre("RX1[0] DMA",receive);
}
static bool payloadIntact() {
  cache(0,PageBytes,true);
  for (unsigned i=0;i<3;++i)
    if (memcmp(mem+txIndex(i),transmit+i,16)) return block("TX TRE changed");
  if (memcmp(mem+rxTre,&receive,sizeof receive) ||
      memcmp(mem+txOffset,message,wire)) return block("TRE or request changed");
  for (unsigned i=0; i<wire; ++i)
    if (mem[rxOffset+i]!=uint8_t(0x96^i)) return block("RX changed before post");
  return true;
}
static bool txPosted, complete;
static unsigned producer, seen;
static bool rings(Channel ch) {
  // Linux gpi_alloc_ev_chan / gpi_alloc_chan. High DB word is
  // programmed before the low strobe. Both are write-only to this
  // driver. Check the base MSB in CNTXT_3, never the doorbell port.
  unsigned r = ctx[ch], hi = 0u;
  if (!set(r+4,bytes[ch]) || !set(r+8,unsigned(address(ch))) ||
      !set(r+12,hi) || !write(db[ch]+4,hi)) return false;
  if (ch == EvCh) {
    if (!set(r+0x20,0) || !set(r+0x28,0) || !set(r+0x2c,0) ||
        !set(r+0x30,0) || !set(r+0x34,0)) return false;
  } else {
    if (!set(r+0x60,scratch0(ch)) || !set(r+0x64,0) ||
        !set(r+0x68,0) || !set(r+0x6c,0) || !set(r+0x5c,1)) return false;
  }
  if (!healthy()) return false;
  note("pong-touch: %s ring bytes=%u base=%x:%x context stable\n",
        names[ch],bytes[ch],hi,unsigned(address(ch)));
  return true;
}
// Linux v7.3 gpi.c PAIR[20:16], PROTO[7:4], SEID[2:0]. Only the
// running read has a field mask. Setup and RESET clears use exact set().
// TX0 echoed 0x10014 at setup but 0x16010014 after START on touch9.
static bool verifyStartedBinding(Channel ch) {
  constexpr unsigned binding = (31u<<16) | (15u<<4) | 7u;
  static_assert(binding == 0x001f00f7 && scratch0(TxCh) == 0x10014 && scratch0(RxCh) == 0x14);
  if (ch == EvCh || running != 3 || pending) return block("GPI binding state");
  unsigned raw, off = ctx[ch]+0x60;
  if (!get(1,off,raw)) return false;
  if (!polling) note("pong-touch: %s SCRATCH_0 off=%x raw=%08x mask=%08x want=%x\n",
        names[ch],off,raw,binding,scratch0(ch));
  return (raw & binding) == scratch0(ch) || block("GPI channel binding");
}
static bool verifyRing(Channel ch) {
  unsigned r = ctx[ch];
  if (!expect(1,r+4,bytes[ch]) || !expect(1,r+8,unsigned(address(ch))) ||
      !expect(1,r+12,0u)) return false;
  if (ch == EvCh) return expect(1,r+0x20,0) && expect(1,r+0x28,0) && expect(1,r+0x2c,0) &&
                         expect(1,r+0x30,0) && expect(1,r+0x34,0);
  return verifyStartedBinding(ch) && expect(1,r+0x5c,1);
}
static bool initialPointers() {
  return expect(1,ctx[EvCh]+0x10,unsigned(address(EvCh,packet*2))) &&
         expect(1,ctx[TxCh]+0x10,unsigned(address(TxCh,packet*3))) &&
         expect(1,ctx[RxCh]+0x10,unsigned(address(RxCh,packet)));
}
static bool arm() {
  if (!Stream::inspectBoth() || !payloadIntact() || cancelled() || !rings(EvCh) || !verifyRing(EvCh) || !Stream::ready() ||
      !write(db[EvCh],unsigned(address(EvCh,255))) || !healthy() ||
      !configure(TxCh) || !rings(TxCh) || !configure(RxCh) || !rings(RxCh) ||
      !Stream::ready() || !peers(false,2) || !prepareGsi() ||
      !command(TxCh,Start) || !command(RxCh,Start) || !healthy() ||
      !initialPointers() || !Stream::ready()) return false;
  note("pong-touch: GPII1 started TX0/RX1/EV0=2/2/1 SE4 div=5\n");
  return true;
}
static bool cursor(Channel ch, unsigned &index, unsigned max) {
  unsigned v;
  if (!get(1,ctx[ch]+0x10,v)) return false;
  unsigned delta = v-unsigned(address(ch));
  unsigned size=bytes[ch]/16;
  unsigned step=(delta/16 + size - index%size)%size;
  if ((delta&15) || delta>=bytes[ch] || index>max || step>max-index) {
    note("pong-touch: %s RP=%x previous=%u max=%u\n",names[ch],v,index,max);
    return block("ring cursor");
  }
  index += step;
  return true;
}
// Publish through the USB worker, independent of the asynchronous
// RAM-log cursor. A missing EP3 completion rejects this run. Never
// wait for operator input with channels armed.
static bool usbRecord(const char *line, bool probe) {
  // Continuous input is independent of EP3 and DTR. Keep the RAM
  // records and hardware checks. Timed diagnostics still require CDC.
  if (continuous()) return true;
  unsigned n=unsigned(strlen(line));
  if (!PongUsb::TouchRecord::publish(line,n)) return block("CDC record busy");
  uint64_t start=nowMs();
  for (unsigned i=0; i<(probe?100u:250u) && nowMs()-start<(probe?100u:5u); ++i) {
    if (PongUsb::TouchRecord::sent()) return true;
    if (probe) IOSleep(1); else IODelay(20);
  }
  return PongUsb::TouchRecord::sent() || block("CDC delivery unconfirmed");
}
static bool captureEvent(unsigned index, Element &e) {
  index %= bytes[EvCh]/16;
  cache(EvRing+index*16,16,true);
  memcpy(&e,mem+EvRing+index*16,sizeof e);
  if (polling) return true;
  char line[112];
  snprintf(line,sizeof line,"pong-touch: CDC EV0[%u] raw=%08x/%08x/%08x/%08x ms=%llu\n",
           index,e.lo,e.hi,e.len,e.flags,(unsigned long long)nowMs());
  note("pong-touch: RAM EV0[%u] raw=%08x/%08x/%08x/%08x\n",index,e.lo,e.hi,e.len,e.flags);
  return usbRecord(line,false);
}
static bool event(unsigned index, const Element &e, unsigned &seen) {
  unsigned ch = e.flags>>24, type = (e.flags>>16)&255, code = e.len>>24;
  if (!polling) note("pong-touch: event %u ch=%u type=%x code=%x raw=%08x/%08x/%08x/%08x\n",
        index,ch,type,code,e.lo,e.hi,e.len,e.flags);
  if (type==0x22 && code==0x10) return block("UNEXP_ERR");
  unsigned statusBits=e.flags&65535; // 09:34 RX1 and TX0 EOT both carried 0003.
  if (ch>1 || type!=0x22 || (statusBits!=0 && !(code==2 && statusBits==3)) || (code!=1 && code!=2) ||
      (e.len&0xffffff)!=wire || (seen & (1u<<ch)) ||
      ((uint64_t(e.hi)<<32)|e.lo) != address(Channel(ch),ch==TxCh ? packet*3+2 : packet))
    return block("invalid transfer event");
  seen |= 1u<<ch;
  return true;
}
// Bypass the buffered console for event and RX evidence. No further
// peripheral transaction is needed to get these bytes out of the page.
static void rawRx(uint8_t *version) {
  cache(rxOffset-Guard,wire+2*Guard,true);
  if (wire==6) return; // No controller payload in the duplex ACK response.
  if (packet) {
    if (version) memcpy(version,mem+rxOffset+8,wire-8);
    else if (!polling) note("pong-touch: unverified block addr=%x len=%u first=%04x\n",regAddr,wire-8,Berlin::le16(mem+rxOffset+8));
    return;
  }
  char hex[57];
  constexpr char digit[] = "0123456789abcdef";
  for (unsigned i=0; i<28; ++i) {
    uint8_t v = mem[rxOffset+8+i];
    if (version) version[i] = v;
    hex[2*i] = digit[v>>4];
    hex[2*i+1] = digit[v&15];
  }
  hex[56] = 0;
  if (version) note("pong-touch: Berlin version bytes=28 raw=%s\n",hex);
  else note("pong-touch: unverified RX[8..35]=%s\n",hex);
}
static void snapshot() {
  Element e[2];
  cache(EvRing+(packet*32)%bytes[EvCh],sizeof e,true);
  memcpy(e,mem+EvRing+(packet*32)%bytes[EvCh],sizeof e);
  traceTre("EV0[0] unverified",e[0]);
  traceTre("EV0[1] unverified",e[1]);
  rawRx(nullptr);
}
static bool result(uint8_t *version) {
  rawRx(version);
  for (unsigned i=0; i<Guard; ++i)
    if (mem[rxOffset-Guard+i]!=0xa5 || mem[rxOffset+wire+i]!=0x5a) return block("RX guard");
  for (unsigned i=wire==6 ? 0 : 8; i<wire; ++i)
    if (mem[rxOffset+i] != uint8_t(0x96^i)) return true;
  return block("RX unchanged");
}

// A non-command CH source is NOT a transfer completion. Never let it
// satisfy STOP. Take only local W1C bits after proving both channels
// still started, and verify again after ACK (gpi_process_ch_ctrl_irq).
// Type delivery is masked for the whole poll, raw sources stay enabled.
static bool service(bool first) {
  unsigned type, ch, ev, end, mask;
  if (pending || running!=3 || !txPosted) return false;
  for (unsigned sample=0;;++sample) {
    if (!get(1,Type,type) || !get(1,ChSrc,ch) || !get(1,EvSrc,ev) ||
        !get(1,EndSrc,end) || !get(1,ChMask,mask)) return false;
    if (!polling && (first || type || ch || ev || end || mask!=3))
      note("pong-touch: IRQ 3080=%x 3090=%x 3094=%x 3098=%x 30b0=%x\n",type,ch,ev,mask,end);
    if (mask==3 && !(type & ~9u) && ch<=3 && !ev && end<=1) break;
    block(mask!=3 ? "channel IRQ mask changed" : "unexpected GPI source");
    if (!draining || sample) return false;
  }
  if (!expect(1,Global,0) || !expect(1,General,0) || !contexts() ||
      !expect(1,Mask,0) || !expect(1,EvMask,1) || !expect(1,EndMask,1)) return false;
  if (!draining && !expect(1,ErrorLog,0)) return false;
  if ((end || (type&8)) && !write(EndAck,1)) return false;
  if (ch && (!write(ChAck,ch) || !contexts() || !expect(1,ChSrc,0))) return false;
  return true;
}

// SE_GENI_*_IRQ_CLEAR and SE_DMA_*_IRQ_CLR are W1C. The handoff
// was quiet. Don't write the GENI mode, event route or DMA FSMs.
// Only acknowledge allowed completion bits once idle.
static bool seIdle(bool &idle) {
  unsigned st, dbg;
  if (!Spi4::expect(Irq,0,Errors) || !Spi4::expect(SecondaryIrq,0,0x03003e3e) ||
      !Spi4::expect(TxDmaIrq,0,~3u) || !Spi4::expect(RxDmaIrq,0,~3u) ||
      !Spi4::get(Status,st) || !Spi4::get(DmaDebug,dbg)) return false;
  idle = !(st&0x1003) && !(dbg&0xff3);
  return true;
}
static bool gsiRoute() {
  return gsiOwned && Spi4::expect(IrqOut,0) && Spi4::expect(Gsi,15) && Spi4::expect(DmaMode,1);
}
// An edge that changes between samples or survives W1C is a failure.
// Ignore only the named level sources, including during recovery.
static bool acknowledgeSE(bool recovery) {
  constexpr Reg irq[] = {SecondaryIrq,Irq,TxDmaIrq,RxDmaIrq};
  constexpr Reg clear[] = {SecondaryClear,Clear,TxDmaClear,RxDmaClear};
  for (unsigned i=0; i<4; ++i) {
    unsigned raw;
    if (!Spi4::get(irq[i],raw)) return false;
    if (!raw) continue;
    unsigned mask=~seLevel[i], edges=raw&mask;
    if (!polling) note("pong-touch: SE pending off=%x raw=%x level=%x edges=%x\n",
                       unsigned(irq[i]),raw,raw&seLevel[i],edges);
    if (!edges) continue;
    if (edges & ~(recovery ? seClearMask[i] : seDone[i])) return block("unexpected SE IRQ");
    if (recovery) note("pong-touch: SE recovery W1C off=%x observed=%x\n",unsigned(clear[i]),edges);
    if (!Spi4::expect(irq[i],edges,mask) || !Spi4::write(clear[i],edges) ||
        !Spi4::expect(irq[i],0,mask)) return block("SE completion clear unconfirmed");
  }
  return true;
}
static bool clearDone() {
  return (gsiRoute() || (draining && !halted && gsiRoute())) && acknowledgeSE(false);
}

#include "GpiRecovery.h"

static bool pollEvents(uint8_t *version) {
  unsigned tx=packet*3, rx=packet, repeated=0;
  unsigned endTx=tx+3, endRx=rx+1, endEv=packet*2+2;
  uint64_t start = nowMs();
  for (unsigned i=0; i<4000 && nowMs()-start < 250; ++i) {
    // Read the actual producer before imposing any quiet-IRQ condition.
    if (!cursor(EvCh,producer,endEv)) return false;
    unsigned batch = consumed, prior = seen;
    // Snapshot the whole published batch, including a possible second
    // event after a bad first one, before interpreting either status.
    Element entries[2];
    for (unsigned j=batch; j<producer; ++j)
      if (!captureEvent(j,entries[j-batch])) return false;
    while (consumed<producer) {
      if (!event(consumed,entries[consumed-batch],seen)) return false;
      ++consumed;
    }
    if (!i && !Stream::clean()) return false;
    // Save even a provisional reply before another peripheral load
    // or any IRQ acknowledgement. Take a fresh guarded copy at idle.
    if (!(prior&1) && (seen&1)) rawRx(nullptr);
    if (!cursor(TxCh,tx,endTx) || !cursor(RxCh,rx,endRx)) return false;
    bool idle;
    if (!Stream::ready() || !service(!i) || !seIdle(idle)) return false;
    bool done = (packet ? seen==3 : (seen&1)!=0) && tx==endTx && rx==endRx && idle;
    if (done) {
      if (!polling) note("pong-touch: TRE cursors TX=%u RX=%u EV=%u seen=%x\n",tx,rx,producer,seen);
      if (!result(version)) return false;
    }
    // gpi_process_events: advance WP for just the verified entries,
    // clear IEOB and resample RP. A second batch is possible here.
    if (batch!=consumed &&
        (!write(db[EvCh],unsigned(address(EvCh,consumed-1))) || !write(EndAck,1))) return false;
    if (!cursor(EvCh,producer,endEv)) return false;
    if (producer!=consumed) continue;
    if (done) {
      unsigned end;
      if (!get(1,EndSrc,end)) return false;
      if (end==1) {
        if (++repeated>2) return block("IEOB still pending");
        continue;
      }
      if (end || !clearDone() || inspect()!=GpiOnly || !healthy() || !Stream::ready() ||
          !cursor(EvCh,producer,endEv)) return false;
      if (producer!=consumed) continue;
      if (!packet) note("pong-touch: GPI DMA probe OK bytes=36 events=%x canary=ok\n",seen);
      complete = true;
      return true;
    }
    IODelay(5);
  }
  note("pong-touch: timeout TX=%u RX=%u EV=%u seen=%x\n",tx,rx,producer,seen);
  return block("GPI DMA timeout");
}
// The other instances, all 112 stream routes, both context images and both tables: 500 reads. They guard against somebody else's change
// of what never changes in normal use, so while input runs once a second is enough. Each packet still proves its own two routes, contexts
// and faults (Stream::ready), rings, pointers, controller state and buffers.
static uint64_t surveyed;
static bool submit(uint8_t *version) {
  const uint64_t now=nowMs();
  const bool full=!polling || !surveyed || now-surveyed>=1000;
  if (full && (!peers(false,2) || !Stream::rings.audit(true))) return false;
  if (inspect() != GpiOnly || !healthy() ||
      !verifyRing(EvCh) || !verifyRing(TxCh) || !verifyRing(RxCh) ||
      !initialPointers() || !expect(1,EndSrc,0) || (full && !Stream::inspectBoth()) || !payloadIntact()) return false;
  if (full) surveyed=now;
  if (cancelled()) return false;
  if (!TouchPower::checkPads(false) || (!polling && !usbRecord("pong-touch: CDC before RX1 TX0\n",true)) || !Stream::ready() ||
      !healthy() || !initialPointers() || cancelled()) return false;
  if (!write(db[RxCh],unsigned(address(RxCh,packet+1)))) return false;
  complete=txPosted=false;
  seen=0;
  postedSE = dataPosted = true;
  if (!polling) syncText("!rx+ ");
  if (!Stream::ready() || !healthy() || !Stream::ready() ||
      !write(db[TxCh],unsigned(address(TxCh,(packet+1)*3)))) return false;
  txPosted = true;
  if (!polling) syncText("!tx+ ");
  if (!packet) note("pong-touch: TRE posted RX1=1 TX0=3 Berlin read=%x bytes=%u\n",Berlin::Version,WireBytes);
  return pollEvents(version);
}

// Only the length word and complete IC_INFO may use the large buffer.
// Bind event reads and the single-byte clear to the validated window.
static unsigned report;
static bool transact(unsigned reg,unsigned n,uint8_t *out) {
  if (cancelled() || packet>=PacketLimit || !complete || seen!=3 || consumed!=2*(packet+1) ||
      producer!=consumed || !healthy() || !Stream::ready() || inspect()!=GpiOnly) return false;
  bool info=reg==Berlin::Info && ((packet==0 && n==2) || (packet==1 && n>=91 && n<Berlin::MaxInfo));
  bool header=report && reg==report && n==26;
  bool tail=report && reg==report+26 && n>=8 && n<=64 && !(n%8);
  bool ack=report && reg==report && !n && !out;
  if (!(ack || (out && (info || header || tail)))) return block("Berlin transaction bounds");
  // At paired EOT, producer == consumer and no packet is outstanding.
  // Drop only whole cycles of all three rings and the eight buffers.
  // Never return to the version/IC_INFO slots. Verify all three live
  // RPs against the new indices before touching any descriptor.
  if (packet+1>=PacketLimit) {
    constexpr unsigned shift=(PacketLimit-4)/128*128;
    static_assert(shift && (shift*48)%bytes[TxCh]==0 && (shift*16)%bytes[RxCh]==0 &&
                  (shift*32)%bytes[EvCh]==0 && shift%8==0 && PacketLimit-shift>=4);
    if (!continuous() || !report) return false;
    packet-=shift;
    consumed-=2*shift;
    producer-=2*shift;
  }
  ++packet;
  if (!initialPointers()) return false;
  preparePage(reg,n);
  if (submit(out)) return true;
  note("pong-touch: packet failed index=%u addr=%x wire=%u seen=%x producer=%u consumed=%u\n",
       packet,reg,wire,seen,producer,consumed);
  return false;
}
static bool nextPacket(unsigned reg,unsigned n,uint8_t *out) {
  vouched=false;
  vouched=polling && powered();
  bool ok=transact(reg,n,out);
  vouched=false;
  return ok;
}
#include "BerlinPoll.h"

// During shutdown no event can ever be delivered to another client.
// As with gpi_mark_stale_events, check the producer while EV is live.
// Preserve stale data for diagnostics, never requeue it. On a completed
// transfer, an advancing producer invalidates the previous result.
static bool settleEvents(unsigned *sample = nullptr) {
  if (!dataPosted) return true;
  unsigned rp;
  if (!drainEnd() || !get(1,ctx[EvCh]+0x10,rp)) return false;
  if (sample) *sample = rp;
  if (rp!=unsigned(address(EvCh,consumed))) {
    note("pong-touch: stale EV0 rp=%x consumed=%u\n",rp,consumed);
    if (complete) {
      block("late event");
      complete = false;
      snapshot();
    }
  }
  return true;
}
static bool stopData(Channel ch) {
  unsigned flag = 1u<<ch;
  if (!(running & flag)) return true;
  if (errorMask&flag) return !pending && ownedState(ch,15);
  return !pending && ownedState(ch,2) && command(ch,Stop) && !pending &&
         !(running & flag) && (stoppedMask & flag) && ownedState(ch,3);
}
static bool resetData(Channel ch) {
  unsigned flag = 1u<<ch;
  if (!(allocated & flag)) return true;
  if (errorMask&flag) {
    if (pending || !(running&flag) || !ownedState(ch,15) || !command(ch,Reset) ||
        !ownedState(ch,1)) return false;
    running &= ~flag;
    note("pong-touch: %s ERROR -> RESET acknowledged\n",names[ch]);
    return true;
  }
  return !pending && !(running & flag) && ownedState(ch,(stoppedMask & flag) ? 3 : 1) &&
         command(ch,Reset) && ownedState(ch,1);
}
static bool freeData(Channel ch) {
  if (!(allocated & (1u<<ch))) return true;
  return !pending && ownedState(ch,1) && command(ch,Deallocate) && settleEvents();
}
static bool restoreMasks() {
  if (allocated || pending || running || !expect(1,Mask,0) ||
      !expect(1,EndSrc,0) || !sources(1) ||
      !set(EndMask,oldEnd) || !set(ChMask,oldCh) || !set(EvMask,oldEv) ||
      !expect(1,EndSrc,0) || !sources(1) || !set(Mask,0x7f) ||
      !sources(1) || !expect(1,EndSrc,0)) return false;
  exclusive = dma = false;
  return true;
}
static bool quiesce() {
  if (pending || !Stream::cleanForRelease()) return false;
  if (dataPosted) {
    if ((!Stream::ready() && (halted || !Stream::ready())) ||
        (complete ? !service(false) : !recoverSources()) || !settleEvents()) return false;
  }
  if (complete) {
    // spi_geni_release_dma_chan -> gpi_free_chan_resources. RX first.
    // Leave all ring contexts and doorbells intact up to DEALLOC.
    if (!stopData(RxCh) || !resetData(RxCh) || !freeData(RxCh) ||
        !stopData(TxCh) || !resetData(TxCh) || !freeData(TxCh)) return false;
  } else {
    // gpi_terminate_all groups non-UART STOPs before RESETs. No
    // restart here: there is no second submission on this boot.
    if (!stopData(TxCh) || !stopData(RxCh) ||
        !resetData(TxCh) || !resetData(RxCh)) return false;
    if (dataPosted) {
      recoveringSE = true;
      bool quietSE = recoverSE();
      recoveringSE = false;
      if (!quietSE) return false;
    }
    if (!freeData(RxCh) || !freeData(TxCh)) return false;
  }
  if (running || pending || allocated!=4 || (dataPosted && (stoppedMask|errorMask)!=3)) return false;
  if (dataPosted) {
    // No consumer remains. Require a stable event producer across an
    // IRQ drain and a clean stream check before retiring EV itself.
    unsigned rp, next;
    if (!get(1,ctx[EvCh]+0x10,rp)) return false;
    for (unsigned i=0;;++i) {
      if (!Stream::clean() || !settleEvents(&next)) return false;
      if (rp==next) break;
      block("EV producer changed after STOP");
      if (i>=2) return false;
      rp = next;
    }
  }
  if (dataPosted && !complete && (!ownedState(EvCh,1) || !command(EvCh,Reset))) return false;
  if (!ownedState(EvCh,1) || !command(EvCh,Deallocate) ||
      allocated || pending || !expect(1,EndSrc,0)) return false;
  if (dataPosted) {
    bool idle = false;
    uint64_t start = nowMs();
    for (unsigned i=0; i<4000 && nowMs()-start<250; ++i) {
      if (!seIdle(idle)) return false;
      if (idle) break;
      IODelay(5);
    }
    if (!idle || !clearDone()) return false;
  }
  // STOPPED and command completion precede this quiet interval.
  IODelay(50);
  if (!sources(1) || !expect(1,EndSrc,0) || !restoreGsi() ||
      !peers(false,2) || !verifyGsi() || !restoreMasks()) return false;
  note("pong-touch: quiescent stopped=%x reset-from-error=%x pending=0 SE and masks restored\n",stoppedMask,errorMask);
  // Last device teardown. The page and SE4 vote still belong to us.
  return Stream::withdraw();
}
static bool shutdown() {
  draining = true;
  note("pong-touch: release begin allocated=%x running=%x posted=%u pending=%u\n",
       allocated,running,unsigned(dataPosted),unsigned(pending));
  if (!quiesce()) {
    note("pong-touch: release incomplete allocated=%x running=%x pending=%u slot-dirty=%u\n",
         allocated,running,unsigned(pending),unsigned(Stream::rings.routeWritten));
    return fault("release incomplete");
  }
  if (rejected || cancelled()) note("pong-touch: attempt stopped, release complete SE and masks restored\n");
  else note("pong-touch: TX/RX/EV released SID withdrawn slot restored SE and masks restored\n");
  return true;
}
static bool plan() {
  return survey(false) && inspect()==GpiOnly && Stream::rings.survey() && survey(false) &&
         Stream::rings.audit(false) && Stream::rings.unused();
}
static bool once(uint8_t *version) {
  if (!survey(false) || !Stream::rings.audit(false) || !Stream::rings.unused() || cancelled()) return false;
  if (!allocate()) {
    if (owner) owner->release();
    owner = nullptr;
    mem = nullptr;
    return unavailable("DMA allocation");
  }
  txPosted = dataPosted = complete = false;
  packet = producer = consumed = seen = 0;
  report=0;
  preparePage();
  buildTables();
  if (!claim(true)) {
    if (preflight && !exclusive) dma=false;
    if (!halted) { owner->release(); owner=nullptr; mem=nullptr; }
    return false;
  }
  // No mapping or ring addresses until EV configuration readback.
  if (!configure(EvCh)) return false;
  // Enter before the very first route store, including failed readbacks.
  unwindable = true;
  bool ok = !cancelled() && peers(false,2) && Stream::rings.install() &&
            waitFor(Prepare,AwaitCheck,CheckLive) &&
            // Step 202. No register stores between the two waits.
            !cancelled() && Stream::rings.inspectRoute() && payloadIntact() && healthy() && peers(false,2) &&
            waitFor(CheckLive,AwaitPlan,PlanPayload) &&
            // 204 surveys only. Disallow the old single-SID post (203).
            !cancelled() && Stream::rings.inspectRoute() && healthy() && peers(false,2) &&
            Stream::payload.survey(&Stream::rings) && Stream::rings.ready() &&
            waitFor(PlanPayload,AwaitMap,MapPayload) &&
            !cancelled() && Stream::rings.inspectRoute() && healthy() && peers(false,2) &&
            inspect()==GpiOnly && payloadIntact() && Stream::payload.install() &&
            Stream::inspectBoth() && healthy() && TouchPower::plan(false) &&
            waitFor(MapPayload,AwaitPost,DmaVersion) &&
            !cancelled() && peers(false,2) && inspect()==GpiOnly && healthy() &&
            Stream::inspectBoth() && payloadIntact() && TouchPower::start() &&
            arm() && submit(version) && controller(version);
  polling=false;
  if (txPosted && !complete) snapshot();
  if (!ok && !halted && !rejected && !cancelled()) block("transfer refused");
  // Leave the read-only phase before entering cleanup, including on
  // verification failure. The only concurrent transition is cancel.
  unsigned old = __atomic_load_n(&state,__ATOMIC_ACQUIRE);
  if (old!=Cancelling)
    __atomic_compare_exchange_n(&state,&old,unsigned(Retiring),false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
  bool released = !halted && shutdown();
  unwindable = false;
  if (!released) {
    // Software bookkeeping only. Never probe hardware after a fault.
    note("pong-touch: SID 5a3 retained bank-dirty=%u slot-dirty=%u match-unconfirmed=%u\n",
         unsigned(Stream::payload.bankWritten),unsigned(Stream::payload.routeWritten),unsigned(Stream::payload.matchWritten));
    note("pong-touch: DMA and S1 pages pinned, bank-dirty=%u slot-dirty=%u match-unconfirmed=%u\n",
          unsigned(Stream::rings.bankWritten),unsigned(Stream::rings.routeWritten),unsigned(Stream::rings.matchWritten));
    return false;
  }
  owner->release();
  owner = nullptr;
  mem = nullptr;
  return ok && complete && !rejected && !cancelled();
}
