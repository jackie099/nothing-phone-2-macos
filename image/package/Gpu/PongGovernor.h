/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef PONG_GOVERNOR_H
#define PONG_GOVERNOR_H
#include "PongGpuFreq.h"

struct PongSample {
    uint64_t us;
    uint32_t busy,limit[3],cycles,signals;
    bool cyclesValid;
};

struct PongGovernor {
    PongSample prev;
    uint64_t coolUntil;
    unsigned below; // Highest level that a window needed since the last peak (fast rule).
    unsigned low,slow;
    unsigned fast;  // kern.pong_gpu_rule: how full the GPU may be, in percent, with the 8 ms rule below. 0: 32 ms samples, two or four levels at a time.
    uint64_t peakAt;// When the load last needed the present clock.
    unsigned floor; // Lowest level while a finger is down. Throttling and a pin still win.

    // 19.2 MHz XOCLK0 measures busy time across frequency changes. With
    // a 1 s bound even the 900 MHz low counter wraps at most once.
    unsigned next(PongSample s,PongFreqStatus &r)
    {
        const auto old=prev;
        prev=s;
        const uint64_t dt=s.us-old.us;
        // Keep the fresh pair's endpoint as the baseline even on rejection.
        if(dt<1000 || dt>1000000) {
            r.lastSampleCheck="interval_us";
            r.lastSampleValue=dt;
            return 0;
        }
        const uint64_t ticks=s.busy-old.busy;
        if(ticks*10>dt*202) { // Allow 5% sample skew.
            r.lastSampleCheck="busy_ticks";
            r.lastSampleValue=ticks;
            return 0;
        }
        unsigned pct=unsigned((ticks*1000)/(dt*192));
        r.busy=pct>100?100:pct;
        r.measured=0;
        if(s.cyclesValid && old.cyclesValid) {
            unsigned mhz=unsigned(((s.cycles-old.cycles)+dt/2)/dt);
            if(mhz<=950)r.measured=mhz;
        }
        ++r.samples;
        unsigned why=s.signals;
        for(unsigned i=0;i<3;i++)if(s.limit[i]!=old.limit[i])why|=1u<<i;
        // Detect a sustained effective-clock shortfall with a saturated
        // engine. Gated/idle samples alone cannot establish throttling.
        const unsigned mhz=PongAdrenoPowerLevels[13-r.level].hz/1000000;
        if(r.busy>=90 && r.measured && r.measured*100<mhz*80) {
            if(++slow>=(fast?8u:2u))why|=32; // 64 ms either way
        } else slow=0;
        if(why) {
            coolUntil=s.us+2000000;
            r.reason=why;
            ++r.throttles;
        }
        r.hold_ms=s.us<coolUntil?unsigned((coolUntil-s.us+999)/1000):0;
        if(r.hold_ms) {low=0;return 1;}
        if(r.pin>0) {low=0;return unsigned(r.pin);}
        if(fast) {
            // A picture has 8.7 ms on this panel. Pick the lowest clock at which the measured work fills at most this share of the time,
            // at once. A nearly full window says nothing about how much work waits behind it: go to the top.
            // Come down only when no window of the last 200 ms needed the present clock, then to what the newest ones need.
            unsigned to=13;
            if(r.busy<85) for(to=1;to<13 && PongAdrenoPowerLevels[13-to].hz/1000000*fast<mhz*r.busy;)to++;
            if(to<floor)to=floor>13?13:floor;
            if(to>=r.level) {peakAt=s.us;below=0;return to;}
            if(to>below)below=to;
            if(s.us-peakAt<200000)return r.level;
            to=below;below=0;peakAt=s.us;
            return to;
        }
        if(r.busy>=30) {
            low=0;
            unsigned to=r.level+(r.busy>=75?4:2);
            if(to<floor)to=floor;
            return to>13?13:to;
        }
        if(r.level<floor) {low=0;return floor>13?13:floor;}
        if(r.busy>12 || r.level==floor)low=0;
        else if(++low>=4) {
            low=0;
            unsigned to=r.level>2?r.level-2:1;
            return to<floor?floor:to;
        }
        return r.level;
    }
};
#endif
