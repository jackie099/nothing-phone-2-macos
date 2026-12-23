// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside PongTouch::Spi4. Stock gpi-dma@900000, pmOS sm8450.dtsi,
// drivers/dma/qcom/gpi.c and Qualcomm msm_gpi_mmio.h. No GPII0,
// top-level or inter-EE access. Write only the first dynamic AP instance.
namespace Gpi {
#include "GpiMemory.h"
constexpr unsigned First = 0x900000 - 0x10000 + 0x20000 + 0x4000;
constexpr unsigned Page = 0x4000, ApMask = 0x7e;
enum Channel : unsigned { TxCh, RxCh, EvCh };
constexpr unsigned ctx[] = {0,0x80,0x1000}, db[] = {0x2000,0x2008,0x2100};
constexpr unsigned ring[] = {TxRing,RxRing,EvRing}, bytes[] = {1024,1024,4096};
constexpr const char *names[] = {"TX0","RX1","EV0"};
constexpr unsigned config[] = {0x1000000a,0x10000002,0x10010002};
// CH_k_SCRATCH_0 binds each data channel to its peer, SPI and SE4.
static constexpr unsigned scratch0(Channel ch) {
  return (ch == TxCh ? 1u<<16 : 0u) | (1u<<4) | 4u;
}
enum Op : unsigned { Allocate = 0, Start = 1, Stop = 2, Reset = 9, Deallocate = 10 };
enum : unsigned {
  ChCmd = 0x3008, EvCmd = 0x3010, Type = 0x3080, Mask = 0x3088,
  ChSrc = 0x3090, EvSrc = 0x3094, ChMask = 0x3098, EvMask = 0x309c,
  ChAck = 0x30a0, EvAck = 0x30a4, EndSrc = 0x30b0, EndMask = 0x30b8,
  EndAck = 0x30c0, Global = 0x3100, GlobalAck = 0x3110,
  General = 0x3118, GeneralAck = 0x3128, ErrorLog = 0x3200
};
static PongUsb::Map ap;
static bool exclusive, dma;
// Record completion before comparing the context. A bad software-field
// echo must not hide an acknowledged ALLOCATE or START from shutdown.
// Producer and consumer advance together within a bounded packet window.
// One duplex packet at a time, at most three packets per poll.
constexpr unsigned PacketLimit = 24000;
static unsigned packet, consumed;
static unsigned allocated, running, stoppedMask, errorMask;
static bool draining, pending, dataPosted;
static unsigned baseline[6], mirror[3];
static uint64_t address(Channel ch, unsigned index = 0) { return Iova+ring[ch]+(16*index)%bytes[ch]; }
static bool status(unsigned r) {
  return r == ctx[TxCh] || r == ctx[RxCh] || r == ctx[EvCh] || r == Type || r == Mask ||
         r == ChSrc || r == EvSrc || r == Global || r == General || r == ErrorLog;
}
static bool word(Channel ch, unsigned off) {
  if (off == 4 || off == 8 || off == 12) return true;
  return ch == EvCh ? off == 0x20 || off == 0x28 || off == 0x2c || off == 0x30 || off == 0x34
                    : off == 0x5c || off == 0x60 || off == 0x64 || off == 0x68 || off == 0x6c;
}
static bool local(unsigned r) {
  if (r == EvMask) return true;
  if (!dma) return false;
  if (r == ChMask || r == EndSrc || r == EndMask) return true;
  for (unsigned i=0; i<3; ++i)
    if (r == ctx[i]+0x10 || word(Channel(i),r-ctx[i])) return true;
  return false;
}
static bool get(unsigned id, unsigned r, unsigned &v) {
  if (!admitted || id<1 || id>6 || !(ApMask & (1u<<id)) ||
      !(status(r) || (id == 1 && local(r))) || !powered()) return block("GPI read denied");
  before('g',(id-1)*Page+r);
  v = ap.r((id-1)*Page+r);
  if (v == ~0u) return fault("GPI register unavailable");
  if (id == 1 && unwindable && (r == ctx[TxCh] || r == ctx[RxCh] || r == ctx[EvCh]) &&
      ((v>>20)&15) == 15) {
    note("pong-touch: channel error off=%x word=%08x\n",r,v);
    // For an owned posted pair, preserve this state for RESET.
    if (!dataPosted || pending || r==ctx[EvCh]) return fault("GPI channel error");
  }
  return true;
}
static bool expect(unsigned id, unsigned r, unsigned want) {
  unsigned v;
  if (!get(id,r,v)) return false;
  if (v == want) return true;
  note("pong-touch: GPII%u off=%x want=%x got=%x\n",id,r,want,v);
  if (id == 1 && unwindable && ((r == Global && (v & 1)) || (r == General && (v & 15))))
    return dataPosted && !pending ? block("GPI hardware error") : fault("GPI hardware error");
  block("GPI mismatch");
  // One confirmation load during teardown only. Do not repeat a
  // command, acknowledgement or store on the strength of a bad echo.
  return (draining || (unwindable && pending)) && !halted && get(id,r,v) && v == want;
}
static bool writable(unsigned r, unsigned v) {
  switch (r) {
    case Mask: return !v || v == 0x7f;
    case EvMask: return v<=1;
    case EvCmd: return !v || v == Reset<<24 || v == Deallocate<<24;
    case EvAck: return v == 1;
    case GlobalAck: return draining && dataPosted && !pending && v==1;
    case GeneralAck: return draining && dataPosted && !pending && v==2;
    case ErrorLog: return !v;
    case ChMask: return dma && v<=3;
    case EndMask: return dma && v<=1;
    case EndAck: return dma && v == 1;
    case ChAck: return dma && v && v<=3;
    case ChCmd: {
      unsigned op = v>>24;
      return dma && (v&0xffffff)<=1 &&
             (op == Allocate || op == Start || op == Stop || op == Reset || op == Deallocate);
    }
    default: break;
  }
  for (unsigned i=0; i<3; ++i) {
    Channel ch = Channel(i);
    if (ch != EvCh && !dma) continue;
    if (r == ctx[ch]) return !v || v == config[ch];
    if (!dma || !owner) continue;
    if (r == db[ch]+4) return !draining && v == 0u;
    if (r == db[ch]) {
      if (draining || packet>=PacketLimit) return false;
      if (ch==EvCh) return (!consumed && !packet && v==address(EvCh,255)) ||
                           (consumed && consumed<=2*(packet+1) && v==address(EvCh,consumed-1));
      return v==address(ch,(packet+1)*(ch==TxCh ? 3 : 1));
    }
    unsigned off = r-ctx[ch];
    if (!word(ch,off)) continue;
    if (!v) return true;
    if (off == 4) return v == bytes[ch];
    if (off == 8) return v == unsigned(address(ch));
    if (off == 12) return v == 0u;
    if (ch != EvCh && off == 0x60) return v == scratch0(ch);
    return ch != EvCh && off == 0x5c && v == 1;
  }
  return false;
}
static bool write(unsigned r, unsigned v) {
  if (!exclusive || !admitted || !writable(r,v) || !powered()) return block("GPI store denied");
  before('G',r,v);
  ap.w(r,v);
  return true;
}
static bool set(unsigned r, unsigned v) { return write(r,v) && expect(1,r,v); }
static bool sources(unsigned id) {
  return expect(id,Global,0) && expect(id,General,0) && expect(id,ChSrc,0) &&
         expect(id,EvSrc,0) && expect(id,Type,0);
}
static bool peers(bool capture, unsigned first) {
  for (unsigned id=first; id<=6; ++id) {
    if (preflight && (cancelled() || expired())) return false;
    if (!expect(id,ctx[TxCh],0) || !expect(id,ctx[RxCh],0) || !expect(id,ctx[EvCh],0) ||
        !expect(id,Mask,0x7f) || !sources(id)) return false;
    if (capture) {
      unsigned v;
      if (!get(id,ErrorLog,v)) return false;
      baseline[id-1] = v;
      note("pong-touch: GPII%u idle tx=0 rx=0 ev=0 mask=7f log=%x\n",id,v);
    } else if (!expect(id,ErrorLog,baseline[id-1])) return false;
  }
  return true;
}
static bool survey(bool capture) {
  if (!admitted || !powered()) return block("AP map");
  if (!ap.open(First,6*Page)) return unavailable("AP map");
  return peers(capture,1);
}

// Only write software fields. Compare the entire echo, including reserved
// bits, EE=1, correct EVCHID/CHID, ERIDX=0 and the expected hardware state.
// touch7's 10100010 is an ALLOCATE default, before any CONFIG store.
enum Phase { Allocated, Programmed, Started, Stopping, Stopped, ResetDone, Cleared, Released };
static bool echo(Channel ch, Phase phase) {
  unsigned v;
  if (!get(1,ctx[ch],v)) return false;
  constexpr const char *label[] = {"allocated","configured","started","stopping","stopped","reset","cleared","released"};
  unsigned fields = ch == EvCh ? 0xff01000fu : 0xff07c00fu;
  unsigned id = ch == RxCh ? 1 : 0;
  unsigned identity = 0x10 | (id<<8);
  unsigned st = (v>>20)&15;
  note("pong-touch: %s %s word=%x fields=%x state=%x ee=%x id=%x\n",
        names[ch],label[phase],v,v&fields,st,(v>>4)&15,(v>>8)&255);
  unsigned target = phase == Started ? 2 : phase == Stopped ? 3 : phase == Stopping ? 4 : 1;
  unsigned ro = identity | (target<<20);
  bool valid = false;
  if (phase == Allocated || phase == ResetDone)
    valid = v == ro || v == (ro|0x10000000) || (phase == ResetDone && v == (ro|config[ch]));
  else if (phase == Cleared) valid = v == ro;
  // Linux sees a sticky state after acknowledged DEALLOC. Never reuse it.
  else if (phase == Released) {
    unsigned sw = v & fields, rest = v & ~fields;
    valid = (!sw || sw == 0x10000000 || sw == config[ch] || sw == (mirror[ch] & fields)) &&
            (!rest || rest == identity || rest == ro);
  }
  else valid = v == (ro|config[ch]);
  if (!valid) return block("GPI context or owner");
  mirror[ch] = v;
  return true;
}
static bool contexts() {
  return expect(1,ctx[EvCh],mirror[EvCh]) && expect(1,ctx[TxCh],mirror[TxCh]) &&
         expect(1,ctx[RxCh],mirror[RxCh]);
}
static bool healthy() {
  return expect(1,Mask,0) && expect(1,EvMask,1) &&
         (!dma || (expect(1,ChMask,3) && expect(1,EndMask,1))) &&
         sources(1) && expect(1,ErrorLog,0) && contexts();
}
// During release the old mirror may be precisely what failed. Require
// the local owner, ID and control state independently of software fields.
static bool ownedState(Channel ch, unsigned state) {
  unsigned v;
  if (!get(1,ctx[ch],v)) return false;
  unsigned mask = ch == EvCh ? 0x00f0fff0u : 0x00f01ff0u;
  unsigned want = (state<<20) | (ch == RxCh ? 0x110u : 0x10u);
  if ((v & mask) == want) {
    // Remember the exact verified post-RESET word for sticky DEALLOC.
    if (draining && state == 1) mirror[ch] = v;
    return true;
  }
  note("pong-touch: %s release state=%u word=%x\n",names[ch],state,v);
  block("release owner or state");
  return !halted && get(1,ctx[ch],v) && (v & mask) == want;
}
// Type.IEOB may coincide with command completion even though TYPE
// delivery is disabled. Only a posted pair owns that W1C source.
// Never consume a CH or EV latch while draining IEOB.
static bool drainEnd() {
  unsigned end, type;
  if (!get(1,EndSrc,end) || !get(1,Type,type)) return false;
  if (end>1 || (type&~8u)) {
    block("invalid IRQ at drain");
    if (!get(1,EndSrc,end) || !get(1,Type,type) || end>1 || (type&~8u)) return false;
  }
  if (!end && !type) return true;
  note("pong-touch: late IEOB 3080=%x 30b0=%x\n",type,end);
  return dataPosted && write(EndAck,1) && expect(1,EndSrc,0) && expect(1,Type,0);
}
static bool controls() {
  // No stale completion may be mistaken for a new command. Check
  // both command latches before acknowledging a coalesced IEOB.
  return expect(1,Mask,0) && expect(1,EvMask,1) && expect(1,ChMask,3) && expect(1,EndMask,1) &&
         expect(1,Global,0) && expect(1,General,0) && expect(1,ChSrc,0) &&
         expect(1,EvSrc,0) && drainEnd();
}
static bool command(Channel ch, Op op) {
  bool ev = ch == EvCh;
  unsigned bit = ev ? 1 : 1u<<ch;
  if (pending || !(draining ? controls() : healthy()) || (dma && !draining && !expect(1,EndSrc,0))) return false;
  unsigned value=(unsigned(op)<<24)|(ev ? 0 : unsigned(ch));
  const char *name = op==Allocate ? "ALLOC" : op==Start ? "START" : op==Stop ? "STOP" :
                     op==Reset ? "RESET" : "DEALLOC";
  note("pong-touch: issue %s %s off=%x value=%08x\n",names[ch],name,ev ? EvCmd : ChCmd,value);
  if (!write(ev ? EvCmd : ChCmd,value)) return false;
  pending = true;
  uint64_t start = nowMs();
  for (unsigned i=0; i<4000 && nowMs()-start < 250; ++i) {
    unsigned src;
    if (!expect(1,Global,0) || !expect(1,General,0) || (!draining && !expect(1,ErrorLog,0)) ||
        !expect(1,ev ? ChSrc : EvSrc,0) || !get(1,ev ? EvSrc : ChSrc,src)) return false;
    if (src) {
      if (src != bit) {
        block("unexpected command source");
        if (halted || !get(1,ev ? EvSrc : ChSrc,src) || src != bit) return false;
      }
      if (!write(ev ? EvAck : ChAck,bit)) return false;
      if (op == Stop) {
        unsigned v;
        if (!get(1,ctx[ch],v)) return false;
        // STOP_IN_PROC is transient. Require a fresh STOPPED interrupt.
        if (((v>>20)&15) == 4) continue;
      }
      pending = false;
      unsigned flag = 1u<<ch;
      if (op == Allocate) allocated |= flag;
      if (op == Start) running |= flag;
      if (op == Stop) {
        if (!ownedState(ch,3)) return false;
        running &= ~flag;
        stoppedMask |= flag;
      }
      if (op == Deallocate) allocated &= ~flag;
      Phase phase = op == Allocate ? Allocated : op == Start ? Started :
                    op == Stop ? Stopped : op == Reset ? ResetDone : Released;
      if (!echo(ch,phase)) {
        // RESET or STOP can retain the same unexpected software fields
        // that caused this unwind. Require the fresh completion, EE,
        // channel ID and state before continuing to DEALLOCATE.
        if (halted || !draining) return false;
        if (op == Deallocate) {
          if (!echo(ch,Released)) return false;
        } else if ((op != Reset && op != Stop) || !ownedState(ch,op == Reset ? 1 : 3))
          return false;
      }
      return draining ? controls() : !rejected && healthy();
    }
    IODelay(5);
  }
  note("pong-touch: %s op=%u timeout\n",names[ch],unsigned(op));
  return block("GPI command timeout");
}
static unsigned oldEv, oldCh, oldEnd;
static bool claim(bool transfer) {
  dma = transfer;
  if (initial != GpiOnly || !survey(false) || inspect() != initial ||
      !get(1,EvMask,oldEv) || oldEv>1 ||
      (dma && (!get(1,ChMask,oldCh) || oldCh>3 || !get(1,EndMask,oldEnd) || oldEnd>1 ||
               !expect(1,EndSrc,0))) || !survey(false)) {
    if (preflight && !halted && (cancelled() || timedOut || retryable)) return false;
    return block("GPI preflight");
  }
  if (cancelled()) return false;
  if (preflight && expired()) return false;
  preflight=false; // irreversible boundary, before the very first store
  exclusive = true;
  allocated = running = stoppedMask = errorMask = 0;
  draining = pending = false;
  mirror[0] = mirror[1] = mirror[2] = 0;
  return set(Mask,0) && set(EvMask,1) && (!dma || (set(ChMask,3) && set(EndMask,1))) &&
         sources(1) && expect(1,ErrorLog,baseline[0]) && set(ErrorLog,0) && healthy();
}
static bool configure(Channel ch) {
  return command(ch,Allocate) && write(ctx[ch],config[ch]) && echo(ch,Programmed) && healthy();
}
static bool unmask() {
  if (!healthy() || !peers(false,2) ||
      !set(EvMask,oldEv) || !sources(1) || !set(Mask,0x7f) || !sources(1)) return false;
  exclusive = dma = false;
  return true;
}
static bool prove() {
  if (!claim(false) || !configure(EvCh) || !command(EvCh,Reset) ||
      !write(ctx[EvCh],0) || !echo(EvCh,Cleared) || !command(EvCh,Deallocate) ||
      !unmask()) return false;
  note("pong-touch: EV0 proof OK EE=1 release acknowledged masks restored, no DMA or SMMU\n");
  return true;
}
#include "GpiRead.h"
} // namespace Gpi
