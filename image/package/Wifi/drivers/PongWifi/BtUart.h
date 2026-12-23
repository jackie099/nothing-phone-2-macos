// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pong QUPv3 wrapper 2, serial engine 5. FIFO only. No DMA route or remote
// wake on this board. BtIrq.h owns the interrupt, for received bytes.
namespace bt {
static unsigned phaseBT, stopBT;
static void publish(unsigned v) { __atomic_store_n(&phaseBT,v,__ATOMIC_RELEASE); }
// Touch and GPU readiness only gates a start (setup). The radio needs neither
// of them to keep running, and a glitch there must not take a keyboard away.
static bool over(unsigned w) { return counter(&stopBT) || cancel() || (w>=9 && w<=11); }
static bool ended() { return over(pong_wifi_state()); }
// While Wi-Fi restarts only the session ends. The thread waits for state 15.
static bool stopped() { unsigned w=pong_wifi_state(); return over(w) || w==Restarting; }

// The existing fault-recoverable accessors return nonzero on a sync abort.
// A failed read cannot supply a value for a subsequent RMW.
struct Reg {
    Window w;
    bool bad=false;
    bool map(uint64_t pa,size_t bytes) { return w.open(pa,bytes); }
    void close() { if (w.map) w.map->release(); }
    unsigned r(unsigned o) {
        unsigned v=0;
        if (bad || o>=w.n || (o&3) || pong_touch_ld32(uintptr_t(w.v)+o,&v)) bad=true;
        __asm__ volatile("dmb oshld":::"memory");
        return v;
    }
    void set(unsigned o,unsigned v) {
        if (bad || o>=w.n || (o&3) || pong_touch_st32(uintptr_t(w.v)+o,v)) bad=true;
        __asm__ volatile("dsb oshst":::"memory");
    }
    void edit(unsigned o,unsigned mask,unsigned v) { set(o,(r(o)&~mask)|(v&mask)); }
    bool ready(unsigned o,unsigned mask,unsigned v) {
        for(unsigned i=0;i<500 && !bad;i++) {
            if ((r(o)&mask)==v && !bad) return true;
            IODelay(4);
        }
        return false;
    }
};

struct Uart {
    Reg g,wrapper,se,pads,enable,xo;
    unsigned tx=0,rx=0,word=0,bytes=0,added=0,step=0,hw=0,detail=0,words=0;
    bool engine=false,claimed=false,raised=false,changed=false;
    unsigned old[4]{};
    static constexpr unsigned vote=0x62010, root=0x2e618, rfr=0x2ac;
    uint64_t time() { return now(); }
    void delay(unsigned ms) { IOSleep(ms); }
    void stage(unsigned n) { step=n; publish(n); }
    void hold(bool off) { se.set(rfr,off?0x80000002u:0); }

    bool clockRate(bool high) {
        // GPLL0 even at 300 MHz. QUP >=2.5 samples at 16x.
        unsigned m=high?64:384,n=high?375:15625;
        g.edit(root+20,1,0);
        if (g.bad || (g.r(root+20)&1)) return false;
        g.edit(root+8,65535,m);
        g.edit(root+12,65535,~(n-m));
        g.edit(root+16,65535,~n);
        g.edit(root+4,0x10371f,0x2601);
        g.edit(root,1,1);
        if (!g.ready(root,1,0) || (g.r(root+4)&0x10371f)!=0x2601) return false;
        unsigned div=high?1:4;
        se.set(0x48,div*16+1); se.set(0x4c,div*16+1); se.set(0x7c,0);
        return !se.bad;
    }
    bool stopEngine(unsigned bit,unsigned ctrl) {
        if (!(se.r(0x40)&bit)) return !se.bad;
        se.set(ctrl,4);
        if (se.ready(0x40,bit,0)) return true;
        se.set(ctrl,2);
        return se.ready(0x40,bit,0);
    }
    bool startRx() {
        word=bytes=0;
        se.set(0x618,~0u); se.set(0x648,~0u);
        se.set(0x630,1u<<27);
        return se.ready(0x40,0x1000,0x1000);
    }
    int fast() {
        if (!stopEngine(0x1000,0x634) || (se.r(0x804)&0x1ffffff)) return EIO;
        if (!clockRate(true) || !startRx()) return EIO;
        return 0;
    }
    // The only output pins are 81 and 204, on distinct mappings. Preserve
    // high TLMM bits and claim EGPIO where PRESENT is set (notably 204).
    static bool drive(Reg &region,unsigned off,bool high,bool latch) {
        unsigned cfg=region.r(off);
        if (region.bad || cfg==~0u) return false;
        if (cfg&0x800) cfg|=0x1000;
        cfg=(cfg&~0x3ffu)|0x200|(latch?(cfg&0x1c3):1u);
        unsigned out=high?2:0;
        region.set(off+4,out); region.set(off,cfg); region.set(off+4,out);
        return (region.r(off+4)&2)==out && (region.r(off)&0x23c)==0x200 && !region.bad;
    }
    bool btEnable(bool high) { return drive(enable,0x1000,high,false); }
    bool pulse(bool high) { return drive(xo,0,high,true); }

    int prepare() {
        stage(2); hw=1;
        if (!g.map(0x100000,0xa0000) || !wrapper.map(0x8c0000,0x4000) ||
            !se.map(0x894000,0x4000) || !pads.map(0xf14c000,0x4000) ||
            !enable.map(0xf150000,0x4000) || !xo.map(0xf1cc000,0x4000)) return ENOMEM;
        // The GPU requires lock but does not guarantee an APSS vote.
        // Retain GPLL0 through reboot like Wi-Fi. Preserve all peer votes.
        if (g.r(0x62018)==~0u || g.bad) return ENXIO;
        g.edit(0x62018,1,1);
        if (!(g.r(0x62018)&1) || !g.ready(0,0x80000000,0x80000000)) return ENXIO;
        hw=2;
        unsigned votes=g.r(vote);
        if (g.bad || votes==~0u || (votes&0x200)) return EBUSY;
        added=0x20f&~votes;
        g.edit(vote,added,added);
        if ((g.r(vote)&0x20f)!=0x20f || !g.ready(0x2e610,1u<<31,0)) return EIO;
        hw=3;
        unsigned ver=wrapper.r(4), proto=(se.r(0x68)>>8)&255;
        unsigned a=se.r(0xe24),b=se.r(0xe28);
        tx=(a>>16)&255; rx=(b>>16)&255;
        IOLog("PongBT: wrapper=%x protocol=%u fifo=%u/%u\n",ver,proto,tx,rx);
        if (wrapper.bad || ver<0x20050000 || ver==~0u || proto!=2 ||
            tx<4 || rx<4 || tx>64 || rx>64 || (a>>24&63)!=32 || (b>>24&63)!=32 ||
            (se.r(0x64)&1) || se.bad) return ENOTSUP;
        if ((se.r(0x40)&0x1001) || (se.r(0xe40)&3) || (se.r(0x800)&0xfffffff) ||
            (se.r(0x804)&0x1ffffff) || se.bad) return EBUSY;
        hw=4;
        // Refuse a live controller, inherited XO pulse or armed RX GPIO IRQ.
        if ((enable.r(0x1004)&3) || (xo.r(4)&2) || (pads.r(0x3008)&1) ||
            pads.bad || enable.bad || xo.bad) return EBUSY;
        for (unsigned i=0;i<4;i++) {
            old[i]=pads.r(i<<12);
            if (pads.bad || old[i]==~0u || (old[i]&0x3c)>4) return EBUSY;
        }
        hw=5; claimed=true;
        if (!btEnable(false)) return EIO;
        changed=true;
        for (unsigned i=0;i<4;i++) pads.edit(i<<12,0x3ff,i==2?3:1);
        IOSleep(100);
        if (stopped() || pads.bad) return ECANCELED;
        hw=6; engine=true;
        se.set(0xe1c,0); se.set(0xe18,0); se.set(0x614,0); se.set(0x644,0);
        se.edit(0x28,127,127); se.set(0x24,127); se.set(0x20,1);
        se.set(0x258,0);
        se.set(0x260,0x4380e); se.set(0x264,0xc3e0e);
        se.set(0x284,0x4380e); se.set(0x288,0xc3e0e); se.set(0x254,0);
        se.set(0x268,8); se.set(0x28c,8); se.set(0x26c,0);
        se.set(0x2a4,0); se.set(0x2a8,0); se.set(0x25c,0); se.set(0x280,0);
        se.set(0x22c,0); se.set(0x294,160); se.set(0x810,2); se.set(0x814,rx-2);
        hold(true);
        if (!clockRate(false) || (se.r(0x258)&1) || se.bad) return EIO;
        if (stopped()) return ECANCELED;
        hw=7; raised=true;
        if (!pulse(true)) return EIO;
        IODelay(180);
        if (!btEnable(true)) return EIO;
        IOSleep(3);
        if (!pulse(false)) return EIO;
        raised=false;
        IOSleep(60);
        hw=8;
        constexpr unsigned mux[4]={4,5,7,5};
        for (unsigned i=0;i<4;i++) {
            pads.edit(i<<12,0x3ff,mux[i]);
            if ((pads.r(i<<12)&0x3ff)!=mux[i] || pads.bad) return EIO;
        }
        IOLog("PongBT: BT_EN=1 XO=0 SW_CTRL=%u\n",enable.r(0x2004)&1);
        hw=9;
        if (enable.bad || !startRx()) return EIO;
        hold(false);
        IOSleep(10);
        return se.bad?EIO:0;
    }
    bool close() {
        bool ok=true;
        // A fault on e.g. SW_CTRL must not suppress the best-effort
        // BT_EN clear. The latch was configured before ever going high.
        if (raised && !pulse(false)) {
            ok=false;
            (void)pong_touch_st32(uintptr_t(xo.w.v)+4,0);
        }
        if (claimed && !btEnable(false)) {
            ok=false;
            (void)pong_touch_st32(uintptr_t(enable.w.v)+0x1004,0);
        }
        if (engine) {
            hold(true);
            if (!stopEngine(1,0x604)) ok=false;
            if (!stopEngine(0x1000,0x634)) ok=false;
            // No active S command, controller disabled. Discard at most
            // one FIFO left from the outgoing session before clock removal.
            if (!se.bad && !(se.r(0x40)&0x1000)) {
                for (unsigned i=0;i<rx && (se.r(0x804)&0x1ffffff);i++) (void)se.r(0x780);
                if (se.r(0x804)&0x1ffffff) ok=false;
            }
            se.set(0x618,~0u); se.set(0x648,~0u);
        }
        if (changed) for(unsigned i=0;i<4;i++) pads.set(i<<12,old[i]);
        if (added && !g.bad && (!engine || (!(se.r(0x40)&0x1001) && !se.bad))) {
            g.edit(vote,added,0);
            if (g.r(vote)&added) ok=false;
        }
        se.close(); wrapper.close(); g.close(); enable.close(); xo.close(); pads.close();
        return ok && !g.bad && !se.bad && !enable.bad && !xo.bad && !pads.bad;
    }
    bool pending() { return bytes || (se.r(0x804)&0x1ffffff); }
    // S_IRQ bits 26 and 27: the FIFO is half full, or the line was quiet for
    // ten characters after the last one. They are cleared here, so look at
    // pending() afterwards. close() and prepare() want everything off.
    static constexpr unsigned received=0xc000000;
    bool ringing() { return listening && (se.r(0x640)&received); }
    void listen(bool on) {
        if (on!=listening) {
            se.set(0x810,on?rx/2:2);
            se.set(0x644,on?received:0);
            se.set(0xe1c,on?8:0);       // GENI_S_IRQ_EN
            listening=on;
        }
        if (on) se.set(0x648,received);
    }
    bool listening=false;
    int byte(uint8_t &out,uint64_t until) {
        unsigned spins=0;
        while (!bytes) {
            if (stopped()) return ECANCELED;
            if (time()>=until) return ETIMEDOUT;
            unsigned flags=se.r(0x640);
            unsigned f=se.r(0x804), count=f&0x1ffffff;
            if (se.bad || count>rx || (flags&0x03001e0e)) { detail=flags; return EIO; }
            if (count) {
                unsigned tail=(f>>28)&7;
                bytes=count==1 && (f>>31) && tail?tail:4;
                if (bytes>4) return EILSEQ;
                word=se.r(0x780); ++words;
                se.set(0x648,flags&0xc000000);
                if (se.bad) return EIO;
            } else if (++spins<16) IODelay(5);
            else IOSleep(1);
        }
        out=uint8_t(word); word>>=8; --bytes;
        return 0;
    }
    int send(const uint8_t *p,unsigned n) {
        if (stopped()) return ECANCELED;
        if ((se.r(0x40)&1) || se.bad) return EBUSY;
        se.set(0x618,~0u); se.set(0x270,n); se.set(0x600,1u<<27);
        // The controller may hold CTS while its firmware is busy. A frame
        // that gives up ends the whole session, so allow it a second.
        uint64_t until=time()+1000;
        unsigned idlePolls=0;
        while (time()<until) {
            unsigned irq=se.r(0x610);
            if (se.bad || (irq&0x3000000e)) { detail=irq; return EIO; }
            if (irq&1) return n?EIO:0;
            if (stopped()) return ECANCELED;
            unsigned used=se.r(0x800)&0xfffffff;
            if (used>tx || se.bad) return EIO;
            bool stalled=!n || used==tx;
            if (!stalled) idlePolls=0;
            for (;used<tx && n;used++) {
                unsigned v=0;
                for(unsigned j=0;j<4 && n;j++,n--) v|=unsigned(*p++)<<(8*j);
                se.set(0x700,v);
            }
            // Bound spinning if the controller leaves CTS deasserted.
            if (stalled && ++idlePolls>=128) { IOSleep(1); idlePolls=0; }
            else IODelay(4);
        }
        detail=se.r(0x610);
        return ETIMEDOUT;
    }
};
}
