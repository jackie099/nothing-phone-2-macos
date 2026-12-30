// The display gate: real PongDpu.h on the register model of dpu/test.cpp,
// with the call order of the generated NativeLegacyDisplay.cpp.
#define JOINED
#define main regression
#include "../dpu/test.cpp"
#undef main
#include "gate.h"
Gate gate;
extern "C" {unsigned kdebug_enable;void kernel_debug(uint32_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t,uintptr_t){}}
extern "C" bool pong_panel_dark();
bool quietNow() {const int s=panelState();return s==3 || s==4;}
void Gate::reset() {
    handoff();bootAuto=automatic?2:0;
    ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;
}
unsigned Gate::level() const {return stats.level.get();}
unsigned Gate::ready() const {return stats.ready.get();}
unsigned Gate::resumes() const {return stats.resumes.get();}
unsigned Gate::drops() const {return stats.drops.get();}
unsigned Gate::tries() const {return stats.tries.get();}
unsigned Gate::falls() const {return stats.falls.get();}
unsigned Gate::climbs() const {return stats.climbs.get();}
bool Gate::quarantined() const {return device.failed;}
bool Gate::held() const {return stats.hold.get();}
bool Gate::blocked() const {return stats.blocked.get();}
const char *Gate::phase() const {return phaseName(stats.phase.get());}
bool Gate::clean() const {
    return activeAddress==Gop && !device.bankDirty && !device.pipeDirty && !device.shown && !linkUnsafe &&
        r[P]==Full && r[P+0x14]==Gop && r[P+0x24]==4320 && r[AutoPort]==0x80000001 && r[TePort]==0x180042 && !xfer;
}
// Its own test is in cold/. Here only who comes to the registers meanwhile, and who asks for them back.
static IOLock coldLock;
bool Gate::powerOff() {
    IOLockLock(&coldLock);
    cold=panelState()==3 && pong_dpu_power(false);
    if(cold)simSleep(3);
    const bool off=cold;
    IOLockUnlock(&coldLock);
    return off;
}
extern "C" int pong_dispcold_restore(void) {
    IOLockLock(&coldLock);
    int rc=0;
    if(gate.cold) {
        simSleep(3);
        rc=gate.failUps?(gate.failUps--,-1):1;
        if(rc>0){gate.cold=false;gate.ups++;pong_dpu_power(true);}
    }
    IOLockUnlock(&coldLock);
    return rc;
}
unsigned Gate::badAccesses() const {return stats.mmio.get();}
void Gate::print(const char *what) const {
    char b[512];pong_dpu_climb(b,sizeof b);printf("     %s: %s\n",what,b);
}
void Gate::why() const {static char b[4096];pong_dpu_format(b,sizeof b);puts(b);}
static IOWorkLoop loop;
unsigned Gate::naps() const {return loop.naps;}
static uint64_t next;
static void napped(void *who) {
    // pongNapped(): the clock goes on during a flight.
    assert(who==&gate && loop.inGate());
    if(simNow()/1000<next)return;
    next+=16;gate.edges++;
}
// Another gate client: a snapshot, a power request, at worst a stop.
void clientThread() {
    while(!simStopped()) {
        simSleep(3);
        loop.closeGate();
        if(gate.clientStop && device.flyer) {
            gate.clientStop=false;gate.clientStops++;
            assert(linkLock && !linkLock->try_lock()); // the flight holds the link
            device.stop(&boot);
            assert(!device.flyer && (device.failed || (activeAddress==Gop && !device.shown)));
        }
        loop.openGate();
    }
}
void gateThread() {
    unsigned turn=0;bool wasOff=false;
    next=simNow()/1000;
    uint64_t last=next;
    device.gate=&loop;device.napper=&gate;device.onNap=napped;
    while(!simStopped()) {
        loop.closeGate();
        gate.ticks++;gate.longestTick=std::max(gate.longestTick,simNow()/1000-last);last=simNow()/1000;
        if(simNow()>us)setTime(simNow());
        touchState=gate.touchLost?207:208;
        ::stuck=gate.breakRollback && device.shown;
        device.tick(&boot,vsyncOn);
        auto copyPath=[&]{
            if(device.shown)device.stop(&boot);
            if(device.quarantine())return;
            assert(activeAddress==Gop && r[P+0x14]==Gop);
            if(device.level)stats.copies.add();
            device.copied(true);gate.copies++;
        };
        if(displayOff!=wasOff) {
            wasOff=displayOff;
            if(displayOff) {                     // WindowServer's blank swap
                gate.blanks++;
                if(panelSkips())device.copied(false);
                else device.blanked(&boot);
            }
        } else if(!displayOff && (!gate.idle || !(turn%40))) for(;;) {
            bool flown=false;
            gate.frames++;
            const unsigned k=(gate.set*3+turn%3)%Surfaces;
            if(panelSkips()) {device.copied(false);gate.skipped++;}
            else {
                bool done=false;
                if(device.live()) {
                    if(gate.breakFlip && device.level==4){inject=P+0x24;gate.breakFlip=false;}
                    done=flown=show(k);inject=0; // never let it hit the rollback
                    if(done){gate.flips++;assert(activeAddress!=Gop);}
                }
                if(!done)copyPath();
            }
            // vsyncTick()/pongFlipReady(): the next frame may go at once.
            if(!flown || !gate.busy || !early() || !vsyncOn || !device.live() || device.due() ||
               displayOff!=wasOff || simStopped() || simNow()/1000>=next+17)break;
            turn++;gate.earlyFlips++;
        }
        loop.openGate();
        turn++;
        next+=turn%3?17:16;
        const uint64_t now=simNow()/1000;
        if(next<now)next=now+1;
        simSleep(unsigned(next-now));
    }
}
