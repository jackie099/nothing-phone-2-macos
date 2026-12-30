// What the simulation sees of the display gate (real PongDpu.h).
#pragma once
struct Gate {
    bool automatic=true;      // boot argument
    // WindowServer
    bool idle=false;          // presents one frame in 40
    bool busy=false;          // the next frame is always ready: early flips back to back
    unsigned set=0;
    unsigned frames=0,skipped=0,copies=0,flips=0,blanks=0,ticks=0,earlyFlips=0,edges=0,clientStops=0;
    uint64_t longestTick=0;   // ms between two clock ticks
    // injected trouble
    bool clientStop=false;    // another thread enters the gate during a flight
    unsigned naps() const;
    // Sleep/PongDispCold.cpp: the registers have no power. failUps: how many rebuilds fail.
    bool cold=false;
    unsigned failUps=0,ups=0;
    bool powerOff();
    unsigned badAccesses() const;
    bool breakFlip=false,breakRollback=false,touchLost=false;
    void reset();
    unsigned level() const, ready() const, resumes() const, drops() const, tries() const, falls() const, climbs() const;
    bool quarantined() const, clean() const, held() const, blocked() const;
    const char *phase() const;
    void print(const char *) const;
    void why() const;
};
extern Gate gate;
extern bool displayOff;
void gateThread();
void clientThread();
int panelState();
bool panelSkips();
bool simStopped();
extern "C" int pong_dpu_request(unsigned);
extern "C" int pong_dpu_auto(int);
