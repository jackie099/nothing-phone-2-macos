// Host tests of PongGpuIfpc.h against model.h. Built twice by run.sh: ASan/UBSan and TSan.
#include "model.h"
#include <cstring>
using namespace std::chrono_literals;

static void one(PongIfpc &p,Model &m,A &reg)
{
    const unsigned right=p.enter(IfpcThread,0x210);
    CHECK(right!=IfpcNone);
    (void)m.gx(reg);
    p.leave(right);
}
template<class F> static bool within(unsigned ms,F f)
{
    for(unsigned i=0;i<ms*10;++i) {if(f())return true;std::this_thread::sleep_for(100us);}
    return f();
}

static void basics()
{
    Model m;PongIfpc p;p.io=m.ops();m.start();
    // Held: nothing is asked of the GMU, and GX stays up
    for(int i=0;i<100;++i)one(p,m,m.rptr);
    CHECK(!p.oobs && !m.off && !p.free());
    CHECK(!p.stay());                                               // Already so
    // Free: GX goes off, and each access wakes it
    m.write(IfpcCounterSelect1,IfpcCountable);
    CHECK(!p.sleep() && p.free() && !p.sleep());
    CHECK(within(1000,[&]{return m.off!=0;}));
    one(p,m,m.rptr);
    CHECK(p.oobs==1 && p.lastReg==0x210 && p.longest);
    CHECK(within(1000,[&]{return m.off!=0;}));
    CHECK(m.collapses>=2);
    // A hold spans accesses, and holds nest
    const unsigned a=p.enter(IfpcThread,1),b=p.enter(IfpcThread,2);
    CHECK(a==IfpcOob && b==IfpcOob && p.oobs==2);
    p.leave(a);
    std::this_thread::sleep_for(5ms);
    (void)m.gx(m.rptr);
    p.leave(b);
    CHECK(within(1000,[&]{return m.off!=0;}));
    // Who cannot wait is refused, and touches nothing
    CHECK(p.enter(IfpcSpinning,7)==IfpcNone && p.refused==1 && p.refusedReg==7);
    CHECK(p.enter(IfpcHandler,8)==IfpcNone && p.refused==2);
    // The doorbell wakes GX without an OOB
    CHECK(p.ring(5) && m.wptr==5 && p.dropped==1 && p.retries && !p.forced && p.oobs==2);
    CHECK(within(1000,[&]{return m.intStatus!=0;}));
    // The handler: GX stays up while it runs
    CHECK(p.enterIrq());
    CHECK(p.enter(IfpcHandler,1)==IfpcIrq);
    CHECK(m.gxClear()==1);
    std::this_thread::sleep_for(5ms);
    (void)m.gx(m.rptr);
    p.leave(IfpcIrq);
    p.leaveIrq();
    CHECK(within(1000,[&]{return m.off!=0;}));
    // A dropped write is no fault now, a watchdog bite is
    CHECK(m.ao&IfpcFenceError);
    CHECK(!p.aoFault(m.ao,true) && !m.ao && p.fenceErrors==1);
    CHECK(p.aoFault(1|IfpcFenceError,true)==1);
    // And back
    CHECK(p.ring(6));
    CHECK(!p.stay() && !p.free() && !m.ao);
    std::this_thread::sleep_for(5ms);
    CHECK(!m.off);
    const uint32_t was=p.oobs;
    // Who saw IfpcFree just before asks for nothing now: the OOB is there, and giving it back must not end it
    CHECK(p.hold() && p.oobs==was);
    p.drop();
    CHECK(m.ours && !p.refs);
    for(int i=0;i<100;++i)one(p,m,m.rptr);
    CHECK(p.oobs==was && p.aoFault(IfpcFenceError,false)==IfpcFenceError);
    CHECK(!p.users && !p.refs && !p.dead);
}
static void barred()
{
    Model m;PongIfpc p;p.io=m.ops();m.start();
    CHECK(!p.stay(true) && !p.free());
    CHECK(!strcmp(p.sleep(),"the GPU is being restarted") && !p.free());
    p.allow();
    CHECK(!p.sleep() && p.free());                                  // It never slept before that restart
    CHECK(!p.stay());
    CHECK(!p.stay(true));
    p.allow();
    const char *why=p.sleep();                                      // Now it had, although the switch was off when the restart came
    CHECK(why && !strncmp(why,"GX slept before a restart",25) && !p.free() && !p.dead);
    for(int i=0;i<100;++i)one(p,m,m.rptr);                          // Work goes on without sleep
}
static void drain()
{
    // An access that began under the permanent hold is waited for, and one that never ends calls it off
    Model m;PongIfpc p;p.io=m.ops();m.start();
    const unsigned right=p.enter(IfpcThread,0);
    CHECK(right==IfpcHold);
    std::atomic<bool> done{false};
    std::thread t([&]{CHECK(!p.sleep());done=true;});
    std::this_thread::sleep_for(20ms);
    CHECK(!done && !m.off);
    (void)m.gx(m.rptr);
    p.leave(right);
    t.join();
    CHECK(p.free());
    CHECK(!p.stay());
    CHECK(p.enter(IfpcThread,0)==IfpcHold);
    CHECK(!strcmp(p.sleep(),"an access to GX does not end"));
    CHECK(!p.free() && !p.dead);
    std::this_thread::sleep_for(5ms);
    (void)m.gx(m.rptr);
    p.leave(IfpcHold);
    CHECK(!p.sleep());
}
static void failures()
{
    {   // No answer: named, once, and nothing of GX is touched after it
        Model m;PongIfpc p;p.io=m.ops();m.start();
        CHECK(!p.sleep());
        CHECK(within(1000,[&]{return m.off!=0;}));
        m.mute=true;
        const auto t=Model::us();
        CHECK(p.enter(IfpcThread,1)==IfpcNone);
        CHECK(Model::us()-t<3*PongIfpc::WaitUs*Model::Slow);
        CHECK(p.dead && !strcmp(p.error,"no answer to OOB_GPU") && !m.oobAsk);
        CHECK(p.enter(IfpcThread,1)==IfpcNone && !p.ring(1));
        CHECK(!strcmp(p.stay(),"no answer to OOB_GPU") && !strcmp(p.sleep(),"no answer to OOB_GPU"));
    }
    {   // An old answer that cannot be cleared must not pass for the new one
        Model m;PongIfpc p;p.io=m.ops();m.start();
        CHECK(!p.sleep());
        m.stuckAck=true;
        CHECK(p.enter(IfpcThread,1)==IfpcNone && !strcmp(p.error,"an old answer to OOB_GPU stays"));
    }
    {   // An answer while the fence stays closed
        Model m;PongIfpc p;p.io=m.ops();m.start();
        CHECK(!p.sleep());
        CHECK(within(1000,[&]{return m.off!=0;}));
        m.closedFence=true;
        // The handler gives up after its 100 us, does not fail, and leaves no keepalive behind
        CHECK(!p.enterIrq() && !p.enterIrq() && p.blocked==2 && p.blockedRow==2 && !p.dead && !m.keepalive);
        CHECK(p.enter(IfpcHandler,3)==IfpcNone);
        CHECK(p.enter(IfpcThread,1)==IfpcNone && !strcmp(p.error,"GX is off after the answer to OOB_GPU"));
    }
    {   // The doorbell is dropped for good: 200 times, then the long way, then an error
        Model m;PongIfpc p;p.io=m.ops();m.start();
        CHECK(!p.sleep());
        CHECK(within(1000,[&]{return m.off!=0;}));
        m.closedFence=true;
        const bool rang=p.ring(1);
        if(rang || !p.dead || p.forced!=1 || m.wptr)   // failed once in some 30 runs on a busy Mac: say how
            printf("ring=%d dead=%d forced=%d wptr=%d error=%s\n",int(rang),int(p.dead),int(p.forced),int(m.wptr),p.error?p.error:"-");
        CHECK(!rang && p.dead && p.forced==1 && !m.wptr);
    }
    {   // A flag that stays until it is cleared (seen elsewhere) is not taken for a second drop
        Model m;PongIfpc p;p.io=m.ops();m.sticky=true;m.start();
        CHECK(!p.sleep());
        CHECK(within(5000,[&]{return m.off!=0;}));      // Else the first doorbell is dropped or not, as the Mac pleases
        for(uint32_t i=1;i<20;++i) {
            CHECK(p.ring(i) && m.wptr==i);
            CHECK(within(5000,[&]{return m.intStatus!=0;}));
            m.intStatus=0;
            CHECK(within(5000,[&]{return m.off!=0;}));
        }
        CHECK(p.dropped==19 && !p.forced && !p.dead);
    }
    for(uint32_t reg : {IfpcOobSet,IfpcOobClear,IfpcOobInfo,IfpcFence,IfpcGxStatus}) {   // The bus refuses a register of the GMU
        Model m;PongIfpc p;p.io=m.ops();m.start();
        CHECK(!p.sleep());
        m.refuse=reg;
        CHECK(p.enter(IfpcThread,1)==IfpcNone && p.dead && !strcmp(p.error,"a register of the GMU was refused"));
    }
}
static void rescue()
{
    // GX goes off with the interrupt still pending. The handler may not touch it, a thread with an OOB calls it again
    Model m;PongIfpc p;p.io=m.ops();m.heedless=true;m.start();
    CHECK(!p.sleep() && p.ring(1));
    CHECK(within(5000,[&]{return m.intStatus && m.off;}));
    CHECK(!p.enterIrq() && p.blockedRow==1 && p.enter(IfpcHandler,0)==IfpcNone);
    const unsigned right=p.enter(IfpcThread,0);
    CHECK(right==IfpcOob && p.enterIrq() && !p.blockedRow);
    CHECK(m.gxClear()==1);
    p.leaveIrq();
    p.leave(right);
    CHECK(within(5000,[&]{return m.off!=0;}));
}
static void look()
{
    Model m;PongIfpc p;p.io=m.ops();m.start();
    p.look();
    CHECK(!p.seen);
    CHECK(!p.sleep());
    CHECK(within(1000,[&]{return m.off!=0;}));
    const uint32_t n=p.oobs;
    for(int i=0;i<20;++i) {p.look();std::this_thread::sleep_for(1ms);}
    CHECK(p.seen && p.off==p.seen && p.oobs==n && m.off);           // Looking does not wake it
}
// Everything at once: submissions, the interrupt handler with its rescue thread, register readers, the governor and health checks, and
// the switch thrown back and forth, now and then by a recovery.
static void storm(unsigned ms,bool eager,bool heedless=false)
{
    Model m;PongIfpc p;p.io=m.ops();m.eager=eager;m.heedless=heedless;m.start();
    m.write(IfpcCounterSelect1,IfpcCountable);
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> jobs{0},irqs{0},rescues{0},switches{0};
    std::vector<std::thread> all;
    all.emplace_back([&]{                                           // The ring: one job after the other, some after a pause
        std::mt19937 dice(2);
        for(uint32_t n=1;!stop;++n) {
            if(p.held()) {                                          // cp_write()
                std::lock_guard<std::mutex> l(m.power);
                CHECK(!m.off && !m.fence);
                m.wptr=n;
                p.leave(IfpcHold);
            } else CHECK(p.ring(n));
            CHECK(within(20000,[&]{return m.rptr==n;}));            // The CP got it: no doorbell is lost
            ++jobs;
            if(dice()%3==0)std::this_thread::sleep_for(std::chrono::microseconds(dice()%500));
        }
    });
    all.emplace_back([&]{                                           // SPI 332, a level: comes again until its cause is cleared
        while(!stop) {
            if(!m.intStatus) {std::this_thread::yield();continue;}
            if(heedless && irqs%2)std::this_thread::sleep_for(1ms);  // Late, and GX is gone meanwhile
            if(p.enterIrq()) {
                CHECK(p.enter(IfpcHandler,1)==IfpcIrq);
                (void)m.gx(m.intStatus);
                m.gxClear();
                p.leaveIrq();
                ++irqs;
            } else {                                                // rescue()
                const unsigned right=p.enter(IfpcThread,2);
                CHECK(right!=IfpcNone);
                CHECK(p.enterIrq());
                (void)m.gxClear();
                p.leaveIrq();
                p.leave(right);
                ++rescues;
            }
        }
    });
    for(int k=0;k<2;++k)all.emplace_back([&,k]{                     // Hang check, debug reads
        std::mt19937 dice(10+k);
        while(!stop) {
            const unsigned right=p.enter(IfpcThread,0x100+k);
            CHECK(right==IfpcHold || right==IfpcOob);
            for(unsigned i=dice()%8;i--;)(void)m.gx(m.rptr);
            p.leave(right);
            std::this_thread::sleep_for(std::chrono::microseconds(dice()%2000));
        }
    });
    all.emplace_back([&]{                                           // Governor and pong_gpu_held_power()
        while(!stop) {
            const bool was=p.free();
            uint32_t ao=0;
            CHECK(!m.read(IfpcAoStatus,&ao));
            CHECK(!p.aoFault(ao,was));
            if(p.held()) {CHECK(!m.off);p.leave(IfpcHold);}
            p.look();
            std::this_thread::sleep_for(200us);
        }
    });
    all.emplace_back([&]{                                           // The switch, and the recovery that needs GX to stay
        std::mt19937 dice(20);
        for(unsigned n=0;!stop;++n) {
            if(n%5==4) {
                CHECK(!p.stay(true));
                CHECK(!p.free());
                for(int i=0;i<20;++i)(void)m.gx(m.wptr);
                p.allow();
                PongIfpc::put(p.spent,0u);                          // The model's GMU survives a restart, the phone's does not
            } else if(n%2) CHECK(!p.stay());
            else {const char *why=p.sleep();if(why)fprintf(stderr,"%s\n",why);CHECK(!why);}
            ++switches;
            std::this_thread::sleep_for(std::chrono::microseconds(dice()%8000));
        }
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    stop=true;
    for(auto &t:all)t.join();
    CHECK(!m.illegal && !p.dead && !p.users && !p.refused);
    CHECK(!p.stay());
    CHECK(!p.refs && !m.keepalive);
    printf("  %s: %u jobs, %u interrupts (%u by the rescue), %u collapses, %u switches, %u OOBs, %u doorbells, %u dropped, %u forced\n",
           heedless?"GX off with an interrupt pending":eager?"GX off at once":"GX off at random",jobs.load(),irqs.load(),rescues.load(),m.collapses.load(),switches.load(),p.oobs,p.bells,p.dropped,p.forced);
    CHECK(jobs>100 && irqs && m.collapses>20 && switches>20 && p.dropped);
}
// The model itself must catch a driver without these rules
static void teeth()
{
    Model m;PongIfpc p;p.io=m.ops();m.start();
    CHECK(!p.sleep());
    CHECK(within(1000,[&]{return m.off!=0;}));
    CHECK(m.off && m.doorbell(9)==0 && m.wptr!=9);                  // A plain doorbell is lost
}
int main(int argc,char **argv)
{
    const unsigned ms=argc>1?unsigned(atoi(argv[1])):3000;
    basics();puts("PASS basics");
    barred();puts("PASS no sleep during a recovery");
    drain();puts("PASS accesses under way are waited for");
    failures();puts("PASS failures are bounded and named");
    rescue();puts("PASS an interrupt of a sleeping GX");
    look();puts("PASS looking does not wake GX");
    teeth();puts("PASS the model drops a plain doorbell");
    storm(ms,true);storm(ms,false);storm(ms,true,true);puts("PASS storm");
}
