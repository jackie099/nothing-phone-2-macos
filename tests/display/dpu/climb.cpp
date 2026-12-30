// The climb policy alone, on the register model of test.cpp: automatic climb,
// refusals and pauses, manual levels, hold, and a real two-thread interlock.
#define main regression
#include "test.cpp"
#undef main
static void spin(unsigned n) {volatile unsigned i=0;while(i<n)i=i+1;}
static unsigned turn;           // WindowServer's next surface
static unsigned sets=0;         // surface set in use
static bool dropped;            // WindowServer submits nothing
// One 60 Hz period of the display gate: tick, then one swap.
static void period(bool tagged=true) {
    setTime(us+16667);
    device.tick(&boot,vsyncOn);
    if(dropped)return;
    if(device.live()) {
        const unsigned k=(sets*3+turn++%3)%Surfaces;
        if(show(k))return;
    }
    if(!device.level || device.level<4)device.copied(tagged);
}
static void run(unsigned ms) {for(uint64_t end=us+ms*1000ull;us<end;)period();}
static bool reach(unsigned ms,auto done) {
    for(uint64_t end=us+ms*1000ull;us<end;){if(done())return true;period();}
    return done();
}
static Phase now() {return Phase(stats.phase.get());}
static void start(unsigned automaticArg) {
    handoff();bootAuto=automaticArg;turn=sets=0;dropped=false;
    ignoreHint=ignoreTbi=true;r[C+0x10]=0x60;wc=0x344;
}
static void line(const char *what) {
    char b[512];int n=pong_dpu_climb(b,sizeof b);
    assert(n>0 && n<int(sizeof b));printf("     %s: %s\n",what,b);
}
static void wantLevel(unsigned n,unsigned ms) {
    if(!reach(ms,[&]{return stats.ready.get()==n && (n==4?stats.flips.get()>3:true);})) {line("stuck");assert(false);}
}
static void autoClimb() {
    start(2);touchState=100;gpuState=3;
    run(5000);assert(now()==Phase::Prereq && writes.empty() && !pong_dpu_busy());
    touchState=208;run(3000);assert(now()==Phase::Prereq);
    gpuState=5;uint64_t t=us;
    run(1000);assert(now()==Phase::Rest && stats.waitMs.get() && writes.empty());
    unsigned seen=0;
    assert(reach(8000,[&]{seen|=1u<<stats.ready.get();return stats.ready.get()==4 && stats.flips.get()>10;}));
    assert(seen==31 && now()==Phase::Running && pong_dpu_level()==4 && stats.climbs.get()==1);
    printf("PASS climb by itself through every level, first flips %llu ms after touch 208, GPU 5 and steady frames\n",(us-t)/1000);
    line("running");
    // The live stop: WindowServer shows its front again.
    assert(show(0));unsigned flips=stats.flips.get();assert(show(0) && show(0));
    assert(stats.flips.get()==flips+2 && stats.repeats.get()==2 && now()==Phase::Running);
    run(70000);
    assert(!stats.blocked.get() && stats.copies.get()==stats.copies.get());
    puts("PASS front shown again is one more kick, zero-copy keeps running");

    start(2);
    for(int i=0;i<400;i++)period(i%50!=0); // a frame that isn't WindowServer's
    assert(now()==Phase::Frames && !stats.climbs.get() && writes.empty());
    dropped=true;run(5000);assert(now()==Phase::Frames);
    dropped=false;wantLevel(4,8000);
    puts("PASS no climb on unsteady, foreign or missing frames");

    start(0);run(20000);
    assert(now()==Phase::Off && !stats.goal.get() && writes.empty() && !pong_dpu_auto(-1));
    assert(!pong_dpu_auto(1) && pong_dpu_auto(2)==EINVAL);wantLevel(4,8000);assert(pong_dpu_auto(-1)==1);
    assert(!pong_dpu_auto(0));run(2000);assert(stats.level.get()==4 && now()==Phase::Running && !pong_dpu_auto(-1));
    step(0);back();run(90000);assert(now()==Phase::Off && !stats.level.get());
    puts("PASS boot argument 0 keeps it off, sysctl turns it on and freezes it again, explicit zero stays off");
}
static void refusals() {
    // The same refusal every time: three pauses, then copies for good.
    start(2);
    std::vector<unsigned> gaps;uint64_t last=0;
    for(unsigned n=1;n<=4;n++) {
        assert(reach(200000,[&]{return stats.level.get()==3 && stats.ready.get()==3;}));
        inject=P+0x24;                     // the first flip reads back wrong
        assert(reach(4000,[&]{return stats.blocked.get()==1;}));
        back();assert(stats.error.get()==Latch && stats.restore.get()==1);
        if(last)gaps.push_back(unsigned((us-last)/1000000));
        last=us;run(100);assert(stats.tries.get()==n && stats.falls.get()==n && stats.lastFault.get()==Latch);
        assert(now()==(n<4?Phase::Rest:Phase::GaveUp));
    }
    line("gave up");
    assert(gaps[0]>=10 && gaps[0]<16 && gaps[1]>=30 && gaps[1]<36 && gaps[2]>=90 && gaps[2]<96);
    auto n=writes.size();run(600000);
    assert(now()==Phase::GaveUp && writes.size()==n && stats.climbs.get()==4 && !pong_dpu_busy());
    printf("PASS refusal: copied path, retries after %u, %u and %u s, then no more\n",gaps[0],gaps[1],gaps[2]);
    assert(!pong_dpu_auto(1));wantLevel(4,8000);assert(!stats.tries.get() && !stats.blocked.get());
    // One refusal is forgiven after a good minute.
    inject=P+0x14;assert(reach(1000,[&]{return stats.blocked.get()==1;}));run(100);assert(stats.tries.get()==1);
    wantLevel(4,20000);assert(stats.tries.get()==1);run(61000);assert(!stats.tries.get() && now()==Phase::Running);
    puts("PASS pong_dpu_auto=1 re-arms, one good minute forgives");

    // A third surface set fills the slots. Normal, no try used.
    for(sets=1;sets<8;sets++) {
        assert(reach(20000,[&]{return stats.ready.get()==4 && !stats.blocked.get();}));
        run(14000);
    }
    assert(!stats.tries.get() && stats.falls.get()>=3 && stats.lastWire.get()==Capacity);
    line("surface sets");
    for(unsigned n=0;stats.tries.get()<4;n++) {
        assert(n<20);sets++;
        assert(reach(95000,[&]{return stats.ready.get()==4 && !stats.blocked.get();}));run(1000);
    }
    run(1000);assert(now()==Phase::GaveUp);
    sets=0;assert(!pong_dpu_auto(1));wantLevel(4,20000);
    puts("PASS a new surface set after a good run rebuilds the slots, fast changes use up the tries");

    gpuState=4;run(1000);back();assert(now()==Phase::Prereq && stats.blocked.get());
    run(200000);assert(now()==Phase::Prereq);gpuState=5;wantLevel(4,16000);assert(!stats.tries.get());
    touchState=5;run(200);back();touchState=208;wantLevel(4,16000);assert(!stats.tries.get());
    puts("PASS USB and touch loss wait, then climb again");

    // Quarantine and a dead DCS link are final.
    unwireRC=3;panelDark=false;assert(!pong_dpu_request(0));run(100);
    assert(device.failed && now()==Phase::Quarantine && pong_dpu_auto(1)==EIO && !pong_dpu_hold(true));
    pong_dpu_hold(false);run(200000);assert(now()==Phase::Quarantine && pong_dpu_request(1)==EBUSY);
    for(auto &d:mem){d.refs=1;d.wired=0;}
    start(2);wantLevel(4,8000);dropped=true;
    assert(!pong_panel_begin_dcs());pong_panel_end_dcs(false,true);
    run(100);assert(device.failed);
    for(auto &d:mem){d.refs=1;d.wired=0;}
    puts("PASS quarantine is never retried");
}
static void sleeping() {
    // Every level: hold gives the copied path back in time, resumes to it.
    for(unsigned level=1;level<=4;level++)for(unsigned mode=0;mode<2;mode++) {
        start(mode?2:0);
        if(!mode)for(unsigned n=1;n<=level;n++){assert(!pong_dpu_request(n));assert(reach(2000,[&]{return stats.ready.get()==n;}));}
        else assert(reach(8000,[&]{return stats.level.get()==level;}));
        run(level==4?500:mode?20:500);
        const uint64_t t=us;const unsigned flips=stats.flips.get();
        assert(!pong_dpu_hold(true));
        while(!pong_dpu_hold(true)){assert(us-t<250000);period();}
        const unsigned ms=unsigned((us-t)/1000);
        back();granted=true;panelDark=true;assert(!stats.blocked.get() && stats.drops.get()==1);
        const auto n=writes.size();dropped=true;run(60000);assert(writes.size()==n && now()==Phase::Held);
        assert(!pong_dpu_busy());
        granted=false;panelDark=false;pong_dpu_hold(false);run(3000);
        assert(now()==Phase::Frames && !stats.climbs.get()==!mode && writes.size()==n);
        dropped=false;const uint64_t w=us;
        wantLevel(mode?4:level,8000);const uint64_t up=us;run(200);
        assert(stats.resumes.get()==1 && !stats.tries.get() && now()==Phase::Running);
        if(!mode){run(5000);assert(stats.level.get()==level);}
        printf("PASS hold at level %u %s: copied path after %u ms, back at %u %llu ms after the first good frame (flips %u)\n",
               level,mode?"while climbing":"set by hand",ms,mode?4:level,(up-w)/1000,flips);
        step(0);back();
    }
    // A level asked for in the dark is kept for the wake, zero cancels it.
    start(0);run(100);assert(pong_dpu_hold(true));run(100);
    assert(!pong_dpu_request(4) && !pong_dpu_busy() && pong_dpu_request(5)==EINVAL);run(1000);
    assert(stats.goal.get()==4 && writes.empty());pong_dpu_hold(false);wantLevel(4,8000);
    pong_dpu_hold(true);run(300);assert(!pong_dpu_request(0));run(100);pong_dpu_hold(false);run(20000);
    assert(!stats.level.get() && now()==Phase::Off);
    puts("PASS level requested in the dark is climbed after the wake, zero in the dark cancels");
    // WindowServer blanks first (idle timer), hold comes later.
    start(2);wantLevel(4,8000);
    device.blanked(&boot);back();panelDark=true;dropped=true;run(130);assert(now()==Phase::Prereq);
    assert(pong_dpu_hold(true));run(5000);panelDark=false;pong_dpu_hold(false);dropped=false;
    wantLevel(4,8000);run(100);assert(stats.resumes.get()==1 && !stats.falls.get());
    puts("PASS WindowServer's own blank keeps the goal too");
    // Rollback fails while the panel wants to sleep: never granted.
    start(2);wantLevel(4,8000);stuck=true;
    for(unsigned i=0;i<200;i++){assert(!pong_dpu_hold(true));period();}
    assert(device.failed && now()==Phase::Quarantine);
    for(auto &d:mem){d.refs=1;d.wired=0;}
    puts("PASS failed rollback never grants the panel to sleep");
}
// The worst cut, made exact: the worker takes the display after tick() has
// read hold and before the climb stores its level.
static bool cut;
static void between() {
    start(2);cut=false;
    assert(reach(8000,[&]{
        if(stats.waitMs.get() && stats.waitMs.get()<17)midTick=[]{cut=pong_dpu_hold(true);granted=cut;if(!cut)pong_dpu_hold(false);};
        return cut;
    }));
    midTick=nullptr;
    // Another thread's flight: this tick reads nothing and changes nothing.
    {int other;device.flyer=&other;const uint64_t t=device.ticked;setTime(us+60000);device.tick(&boot,true);
     assert(device.ticked==t && device.due() && writes.empty());device.flyer=nullptr;}
    for(int i=0;i<100;i++){period();assert(!stats.level.get());}
    assert(now()==Phase::Held && writes.empty());granted=false;pong_dpu_hold(false);wantLevel(4,8000);
    puts("PASS worker takes the display in the middle of the tick that starts a climb, no tick during a foreign flight");
}
// Real threads. The gate may not touch one register while the worker owns
// the panel, whatever the interleaving at the start of a climb.
static void interlock() {
    start(0);
    std::atomic<bool> end=false;unsigned grants=0,polls=0;
    std::thread worker([&]{
        while(!end) {
            while(!pong_dpu_hold(true)){polls++;if(end)break;}
            if(end)break;
            granted=true;spin(300);granted=false;
            grants++;pong_dpu_hold(false);
            spin(grants*7%900);
        }
        pong_dpu_hold(false);
    });
    unsigned climbs=0;
    for(unsigned i=0;i<300000;i++) {
        if(!stats.requested.get() && !stats.level.get())pong_dpu_request(1);
        setTime(us+20000);device.tick(&boot,true);
        if(stats.ready.get()==1){climbs++;if(climbs%3==0)pong_dpu_request(0);}
    }
    end=true;worker.join();pong_dpu_hold(false);
    printf("PASS %u grants against %u finished surveys and %u drops, no register access while granted, %u polls\n",
           grants,climbs,stats.drops.get(),polls);
    assert(grants>1000 && stats.drops.get()>100);
}
int main() {
    setbuf(stdout,nullptr);
    autoClimb();refusals();sleeping();between();interlock();
    memset(&stats,255,sizeof stats);char b[512];int n=pong_dpu_climb(b,sizeof b);
    printf("PASS longest pong_dpu_climb line %d bytes\nALL PASS\n",n);assert(n>0 && n<480);
}
