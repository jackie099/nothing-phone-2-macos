// A model of the GMU, the core domain (GX) and the command processor for PongGpuIfpc.h: the GMU runs as a thread of its own and turns
// GX off as soon as nothing forbids it, so at every point where the real one might. What the driver may not do ends the test.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#include "PongGpuIfpc.h"

#define CHECK(x) do {if(!(x)) {fprintf(stderr,"FAIL %s:%d %s\n",__FILE__,__LINE__,#x);abort();}} while(0)
using A=std::atomic<uint32_t>;

struct Model {
    // CX: the GMU's registers
    A oobAsk{0},oobGive{0},oobAck{0},keepalive{0},fence{0},status{0},ao{0},off{0},select{0},collapses{0};
    // GX and the CP
    A wptr{0},rptr{0},intStatus{0};
    std::atomic<bool> oob{true},stop{false},wakeCall{false};
    std::atomic<bool> ours{true};       // as the driver must see it: asked for and not given back
    // Switches for the bad cases
    std::atomic<bool> mute{false},stuckAck{false},closedFence{false},eager{true},sticky{false},heedless{false};
    std::atomic<uint32_t> refuse{~0u};
    A illegal{0},drops{0},reads{0};
    std::mutex power;                   // GX goes off and a register access happens one after the other, as on a bus
    std::thread gmu;

    static constexpr unsigned Slow=10;
    static uint64_t us() {
        return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    static void pause(unsigned n) {const auto end=us()+n;while(us()<end)std::this_thread::yield();}

    // heedless: a pending interrupt does not keep GX up (KGSL expects that it does, nobody says so)
    bool busy() const {return rptr!=wptr || (intStatus && !heedless);}
    bool wanted() const {return oob || oobAsk || keepalive || busy() || wakeCall;}
    void up() {
        if(!off)return;
        pause(20);
        off=0;
        if(!closedFence)fence=0;
    }
    void run() {
        uint64_t awakeUntil=0;
        std::mt19937 dice(1);
        while(!stop) {
            if(oobGive.exchange(0)) {CHECK(oob);oob=false;}
            if(oobAsk && !mute) {
                up();
                oob=true;
                oobAsk=0;
                oobAck=1;
            }
            // A dropped doorbell wakes GX for a while only (the real hysteresis is 300 us, the doorbell comes again after 10)
            if(wakeCall) {up();wakeCall=false;awakeUntil=us()+50*Slow;}
            if(!off && rptr!=wptr && dice()%4==0) {
                // The CP works and raises the fence interrupt
                rptr=wptr.load();
                intStatus=1;
            }
            if(!off && !wanted() && us()>=awakeUntil && (eager || dice()%64==0)) {
                fence=3;
                std::this_thread::yield();
                if(wanted()) {if(!closedFence)fence=0;}         // Something came in the last moment: stay up
                else {
                    std::lock_guard<std::mutex> l(power);
                    if(wanted())fence=0;
                    else {off=3;if(select==IfpcCountable)++collapses;}
                }
            }
            std::this_thread::yield();
        }
    }
    void start() {gmu=std::thread([this]{run();});}
    ~Model() {stop=true;if(gmu.joinable())gmu.join();}

    int read(uint32_t reg,uint32_t *v) {
        if(reg==refuse)return 1;
        ++reads;
        switch(reg) {
        case IfpcOobInfo: *v=oobAck || stuckAck?1u<<31:0;break;
        case IfpcGxStatus: *v=off;break;
        case IfpcFence: *v=fence;break;
        case IfpcFenceStatus: *v=status;break;
        case IfpcAoStatus: *v=ao;break;
        case IfpcCounterSelect1: *v=select;break;
        case IfpcCounterLow: *v=collapses;break;
        case IfpcPowerState: *v=off?3:0;break;
        default: CHECK(!"read of an unknown CX register");
        }
        return 0;
    }
    int write(uint32_t reg,uint32_t v) {
        if(reg==refuse)return 1;
        switch(reg) {
        case IfpcOobSet:
            if(v==1u<<30) {CHECK(!oobAsk);CHECK(!ours.exchange(true));oobAsk=1;}
            else {CHECK(v==1u<<31);CHECK(ours.exchange(false));oobAsk=0;if(oob)oobGive=1;}
            break;
        case IfpcOobClear: CHECK(v==1u<<31);oobAck=0;break;
        case IfpcKeepalive: keepalive=v;break;
        case IfpcFenceClear: CHECK(v==7);status=0;break;
        case IfpcAoClear: ao&=~v;break;
        case IfpcCounterSelect1: select=v&255;break;
        default: CHECK(!"write to an unknown CX register");
        }
        return 0;
    }
    // CP_RB_WPTR: fenced. Never illegal, but lost while GX is not ready
    int doorbell(uint32_t v) {
        std::lock_guard<std::mutex> l(power);
        if(off || fence) {status=1;ao|=IfpcFenceError;++drops;wakeCall=true;}
        else {if(!sticky)status=0;wptr=v;}
        return 0;
    }
    // Any other register of GX
    uint32_t gx(A &reg) {
        std::lock_guard<std::mutex> l(power);
        if(off)++illegal;
        CHECK(!off);
        return reg;
    }
    uint32_t gxClear() {
        std::lock_guard<std::mutex> l(power);
        CHECK(!off);
        return intStatus.exchange(0);
    }
    std::mutex sleeping;
    PongIfpcOps ops() {
        return {this,
            [](void *m,uint32_t r,uint32_t *v) {return ((Model *)m)->read(r,v);},
            [](void *m,uint32_t r,uint32_t v) {return ((Model *)m)->write(r,v);},
            [](void *m,uint32_t v) {return ((Model *)m)->doorbell(v);},
            [](void *) {std::atomic_thread_fence(std::memory_order_seq_cst);},
            // The driver's clock runs ten times as slowly, so that a busy host does not look like a slow GMU
            [](void *) {return us()/Slow;},
            [](void *,unsigned n) {pause(n*Slow);},
            [](void *,unsigned n) {std::this_thread::sleep_for(std::chrono::microseconds(n*1000));},
            [](void *m) {((Model *)m)->sleeping.lock();},
            [](void *m) {((Model *)m)->sleeping.unlock();}};
    }
};
