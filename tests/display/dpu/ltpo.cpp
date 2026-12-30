// kern.pong_ltpo on the clock's world (clock.cpp): real PongLtpo.h, PongDpu.h and PongVsync.inc, a model of
// the DSI command FIFO and of a panel that leaves out refreshes of its 120 Hz base.
#define LTPO
#include "clock.cpp"
#include <semaphore>
#include <string>
namespace L=PongLtpo;
// ---- the worker thread, one step at a time
static std::binary_semaphore toWorker(0),toMain(0);
static void park(){
    if(extraAt==Never || extraAt>waitUntil)extraAt=waitUntil;
    toMain.release();toWorker.acquire();
}
static void resume(){extraAt=Never;toWorker.release();toMain.acquire();}
static void (*body)(void *,wait_result_t);
static int spawn(void (*f)(void *,wait_result_t)){
    body=f;std::thread([]{toWorker.acquire();body(nullptr,0);}).detach();
    extra=resume;extraAt=us;return 0;
}
static thread_t display;
static void waitLock(){need(current_thread()!=display);waitUntil=us+200;extraAt=Never;park();}
static void wakeUp(){if(extraAt>us)extraAt=us;}
// ---- the panel
enum Exit{Now,NextSlow,Late,LostOnce,Never2};
static struct {
    unsigned skip,te,div=1,origin,until;          // 6d, 5a; refresh when (base-origin)%div==0; div stays until this base
    bool leaving,follows;                         // 2f 00 received; at 5a 00 TE follows too
    unsigned exit;                                // how it takes 2f 00
    bool refresh(unsigned b){
        if(leaving && b>=until){div=1;leaving=false;}
        return (b-origin)%div==0;
    }
    bool edges(unsigned b){const bool r=refresh(b);return r || (!te && !follows);}
} panel;
static bool teSeen(unsigned b){return panel.edges(b);}
static std::vector<std::string> dcs;static std::vector<uint64_t> dcsAt;
static unsigned failAt,failHow,sent,slowStarts,oddStarts;       // fail the n-th command: 1 error bit, 2 never done, 3 link busy, 4 error bit that stays
static uint64_t doneAt,failUntil;static bool wasXfer;
static std::vector<unsigned> data;
static void command(){
    char t[64];unsigned h=data.at(0),reg,val;
    if(h>>16==0x8015){need(data.size()==2 && !data[1] && r[D+0x4c]==4);reg=h&255;val=h>>8&255;snprintf(t,sizeof t,"15 %02x %02x",reg,val);}
    else {need(h==0xc0390003 && data.size()==2 && r[D+0x4c]==8 && data[1]>>24==0xff);reg=data[1]&255;val=data[1]>>8&255;need(!(data[1]>>16&255));
        snprintf(t,sizeof t,"39 %02x %02x 00",reg,val);}
    dcs.push_back(t);dcsAt.push_back(us);
    const unsigned base=unsigned(us*fps/1000000);
    if(reg==0x6d){need(val==0 || val==7 || val==5);panel.skip=val;}
    else if(reg==0x5a){need(val<2);panel.te=val;}
    else {
        need(reg==0x2f && (val==0 || val==0x30));
        if(val){panel.div=panel.skip==0?2:panel.skip==7?12:120;panel.origin=base;panel.leaving=false;}
        else if(panel.div>1 && !panel.leaving) {
            if(panel.exit==LostOnce){panel.exit=Now;return;}
            if(panel.exit==Never2)return;
            const unsigned next=base+panel.div-(base-panel.origin)%panel.div;
            panel.leaving=true;panel.until=panel.exit==Now?base+1:panel.exit==NextSlow?next:next+panel.div;
        }
    }
}
static void state(){char b[4096]="";PongLtpo::format(b,sizeof b,0);printf("%s\nneeds: returning=%u outstanding=%u pp=%llx st=%llx nextEdge=%llu extraAt=%llu us=%llu activeAt=%llu resend=%u kept=%u div=%u dcs=%zu\n",b,L::returning,device.outstanding,(unsigned long long)r[PP],(unsigned long long)r[D+8],(unsigned long long)device.nextEdge,(unsigned long long)extraAt,(unsigned long long)us,(unsigned long long)L::activeAt,L::resend,L::kept,panel.div,dcs.size());for(size_t i=dcs.size()>12?dcs.size()-12:0;i<dcs.size();i++)printf("  %llu %s\n",(unsigned long long)dcsAt[i],dcs[i].c_str());}
static bool store(uintptr_t a,unsigned v){
    const unsigned reg=unsigned(a-D);
    need(lockOwner && lockOwner==me());                         // only with the link lock
    need(reg==0x110 || reg==0x84 || reg==0x15c || reg==0x17c || reg==0x3c || reg==0x4c || reg==0x90 || reg==0x1ec);
    need(!xfer && !r[GoPort] && !r[FlushPort]);                 // no frame on the link or about to start
    if(reg==0x110){r[a]=(v&0xa222aa02u)|(r[a]&~(failHow==4?v&1:v)&0x01000001u);return true;}
    if(reg==0x17c){data.push_back(v);return true;}
    if(reg==0x1ec){if(!v)data.clear();if(failHow==3 && failAt==sent+1)r[D+8]|=2;return true;}
    if(reg==0x90){
        need(v==1 && r[D+0x15c]==0x30006 && (r[D+0x3c]&0x10000000u) && (r[D+0x84]&7)==4);
        sent++;doneAt=us+60;
        if(failAt==sent && failHow==2){doneAt=0;return true;}
        if(failAt==sent && failHow!=3)r[D+0x110]|=1u<<24;else command();
        return true;
    }
    r[a]=v;return true;
}
static void now(){
    if(getenv("DBG")){static bool dead;if(device.failed && !dead){puts("QUARANTINE");state();show_state();}dead=device.failed;if(getenv("FROM") && us/1000>=strtoull(getenv("FROM"),nullptr,0))simulateLog=true;static bool was;const bool bad=device.live() && panel.div>1 && !panel.leaving && L::hz==120 && !L::returning && panel.follows && dcs.back()!="15 2f 30";if(bad && !was){puts("SLOW BUT NOT RETURNING");state();}was=bad;}
    if(failUntil && us>=failUntil)failAt=failUntil=0;
    if(doneAt && us>=doneAt){doneAt=0;r[D+0x110]|=1;}
    if(failHow==3 && failAt==sent+1 && !doneAt && data.empty())r[D+8]|=2;
    if(xfer && !wasXfer && panel.div>1){if(panel.edges(teBase+1))oddStarts++;else slowStarts++;}
    wasXfer=xfer;
    uint64_t n,p;                                               // what the touch reader is told is always the panel's grid
    if(d && device.live() && timestampRate && pong_display_edge(us,&n,&p))// (right after a lock the period is still the assumed 8683 us)
        need(offEdge(n)<90+(us>device.nextEdge?(us-device.nextEdge)/600:0) && n>us && p>8600 && p<8800);
}
static void fresh(unsigned exit,bool follows){
    seen=nullptr;fifo=nullptr;moment=nullptr;extraAt=Never;lastBase=teCount=teBase=0;
    begin(115);
    r[D]=0x20060000;r[D+4]=0x1f5;r[D+0x3c]=0x14000000;r[D+0x4c]=0x20;r[D+0x84]=0x80000000;r[D+0x110]=0x02000000;r[0xaf08000+0x2c]=r[0xaf08000+0x38]=1;
    panel={};panel.exit=exit;panel.follows=follows;dcs.clear();dcsAt.clear();data.clear();failAt=failHow=sent=slowStarts=oddStarts=0;doneAt=0;
    L::mode=L::fault=L::returning=L::resend=L::wake=L::kept=L::first=L::from=0;L::hz=120;L::activeAt=L::rateAt=0;L::count={};
    for(auto &x:L::proven)x=1;
    if(L::started)extraAt=us;
    seen=teSeen;fifo=store;moment=now;
    climbed("boot");run(300);
    lockWait=waitLock;
}
static std::string list(size_t at=0){std::string s;for(size_t i=at;i<dcs.size();i++)s+=(s.empty()?"":"; ")+dcs[i];return s;}
static void idle(unsigned ms){drag=busy=false;submitAt=Never;run(ms);}
static void climb(const char *what){drag=true;submitAt=us;climbed(what,30000);drag=false;run(300);}
static uint64_t frame(unsigned lead=0,bool touch=false){            // ms from the submit to the completion
    if(touch){pong_ltpo_touch();run(lead);}
    const unsigned f=direct,s=skipped+copies;const uint64_t t=us;submitAt=us;
    run(6000,[&]{return direct>f;});need(direct==f+1 && skipped+copies==s);
    return us-t;
}
static void healthy(){need(!stats.falls.get() && !device.failed && !stats.blocked.get() && !dcsFailed && !linkUnsafe && !slowStarts);}
static const char *exits[]={"at once","at its next slow refresh","one slow refresh late","only when told twice","never"};
int main(){
    setvbuf(stdout,nullptr,_IOLBF,0);
    display=current_thread();startThread=spawn;blockThread=park;wakeThread=wakeUp;
    // Off by default: no command at all, whatever happens.
    fresh(Now,true);
    need(!pong_ltpo_mode() && !pong_ltpo_request(0));idle(6000);frame(5,true);sleep(500);climb("off");
    need(dcs.empty() && !L::started && !stats.falls.get());
    for(int v:{2,59,61,120,200,202,-1})need(pong_ltpo_request(v)==EINVAL);
    std::vector<uint64_t> usual;for(unsigned i=0;i<200;i++){idle(40+pick(30));setTime(us+pick(9000));usual.push_back(frame());}
    uint64_t base=0,most=0;for(auto u:usual){base+=u;most=std::max(most,u);}
    printf("PASS off: no panel command. Without LTPO a frame takes %.1f ms, at most %.1f\n",base/200e3,most/1e3);

    for(bool follows:{true,false})for(unsigned exit:{Now,NextSlow,Late,LostOnce})for(unsigned mode:{260u,210u,201u}) {
        if(!follows && exit!=Now)continue;
        fresh(exit,follows);
        const unsigned locks=pace.locked.get(),div=mode==260?2:mode==210?12:120;
        size_t at=dcs.size();
        need(!pong_ltpo_request(int(mode)));idle(400);
        const std::string want=mode==260?"15 5a 01; 39 6d 00 00; 15 2f 30":mode==210?"15 5a 00; 39 6d 07 00; 15 2f 30":"15 5a 00; 39 6d 05 00; 15 2f 30";
        need(list(at)==want && panel.div==div && L::hz==mode-200);
        // The clock goes on at the panel's own rate while it idles.
        const unsigned v=vblanks;idle(5000);need(vblanks-v>570 && vblanks-v<582);
        need(pace.locked.get()==locks && dcs.size()==at+3 && L::hz==mode-200);
        if(follows || mode==260)need(!L::known() && L::count.gapUs.get()>1000000/115*div-100);
        uint64_t n,p;need(pong_display_edge(us,&n,&p)==(!follows && mode!=260));
        // One frame without any warning, then with a touch 12 ms ahead.
        std::string took;uint64_t worst=0,worstTouch=0,learning=0;
        for(unsigned i=0;i<24;i++) {
            idle(300+pick(1500));setTime(us+pick(9000));if(panel.div!=div)state();need(panel.div==div);
            at=dcs.size();const bool touch=i%2;const uint64_t t=frame(12,touch);
            {uint64_t &w=touch?worstTouch:i<6?learning:worst;w=std::max(w,t);}
            need(dcs.at(at)=="15 2f 00" && (exit!=Now || dcs.size()==at+1) && (exit==Late || exit==NextSlow || (panel.div==1 && t<(exit==LostOnce?460000:32000))));
            if(exit==LostOnce)panel.exit=LostOnce;
            healthy();
        }
        need(pace.locked.get()==locks && L::fault==0);
        printf("PASS %3u, TE %s, 120 Hz %s: frame after idle at most %.1f ms (first three %.1f), after a touch %.1f; edge waits %u, longest %u us, back after %u us, again %u, proven %u\n",
               mode,follows?"follows":"steady",exits[exit],worst/1e3,learning/1e3,worstTouch/1e3,L::count.waits.get(),L::count.waitMax.get(),L::count.backMax.get(),L::count.again.get(),L::proven[L::step(mode-200)]);
        drag=true;d->submit();climbed("drag");rates("drag afterwards",115);healthy();need(panel.div==1);
    }

    // A rate is there only after a good return from the one above it.
    fresh(Now,true);for(auto &x:L::proven)x=0;
    need(pong_ltpo_request(210)==EAGAIN && pong_ltpo_request(201)==EAGAIN && !pong_ltpo_request(1));
    idle(9000);need(panel.div==2 && dcs.size()==3);frame();idle(9000);need(panel.div==12);frame();idle(9000);need(panel.div==120);healthy();
    // And a panel that ignores 2f 00 shows it at 60 Hz, where the frames go on.
    fresh(Never2,true);for(auto &x:L::proven)x=0;
    need(!pong_ltpo_request(1));idle(2000);need(panel.div==2);frame();idle(3000);need(L::fault==30 && !L::mode && panel.div==2);
    slowStarts=0;drag=true;d->submit();run(3000);need(!stats.falls.get() && !device.failed && device.live());drag=false;
    puts("PASS 10 and 1 Hz only after a good return from the rate above. A panel that ignores 2f 00 ends it at 60 Hz, with the display alive");

    // Automatic: each step after its time, not below the floor, back for a brightness command.
    for(unsigned floor:{60u,10u,1u}) {
        fresh(Now,true);need(!pong_ltpo_request(int(floor)));
        frame();idle(400);need(dcs.empty() && panel.div==1);
        idle(250);need(panel.div==2);
        idle(1000);need(panel.div==(floor==60?2:12));
        idle(3000);need(panel.div==(floor==60?2:floor==10?12:120));
        idle(9000);need(panel.div==(floor==60?2:floor==10?12:120) && dcs.size()==(floor==60?3:floor==10?6:9));
        const size_t at=dcs.size();
        need(!pong_panel_begin_dcs());need(dcs.size()==at+1 && dcs.back()=="15 2f 00");pong_panel_end_dcs(true,true);
        idle(100);need(panel.div==1 && L::hz==120 && !L::returning && L::count.up[L::Panel].get()==1);
        idle(1300);need(panel.div==2);
        // Display sleep from a slow panel, and again after the wake.
        idle(5000);need(panel.div>1);sleep(3000);need(panel.div==1 && L::hz==120);climb("wake");
        idle(6000);need(panel.div==(floor==60?2:floor==10?12:120));healthy();
        // Off: 120 Hz, and both registers as stock leaves them.
        need(!pong_ltpo_request(0));const size_t off=dcs.size();idle(20);need(list(off)=="15 2f 00; 15 2f 00; 15 5a 00" && panel.div==1);
        idle(6000);need(dcs.size()==off+3);healthy();
        char b[2304];const int len=pong_dpu_format(b,sizeof b);const char *s=strstr(b," ltpo=");need(s && len==int(strlen(b)));
        printf("PASS floor %u: steps at 0.5, 1.5 and 4 s, brightness, sleep and off return to 120 Hz. %d chars:%s\n",floor,len,s);
    }

    // A system sleep has taken the display's power (Sleep/PongDispCold.cpp) and somebody switches LTPO off: that waits for the power.
    {
        fresh(Now,true);need(!pong_ltpo_request(60));idle(2000);need(panel.div==2);
        need(!pong_dpu_power(false));                                   // the panel is lit
        panelWanted=false;panelDark=true;run(3000,[]{return granted.load();});run(100);need(panel.div==1);
        const size_t at=dcs.size();
        need(pong_dpu_power(false) && pong_panel_begin_dcs()==EBUSY && !pong_ltpo_request(0));run(20000);
        need(dcs.size()==at && L::resend && !stats.mmio.get());
        unsigned v;need(!device.mdss.read(0x1014,v) && !device.dsi.put(4,0) && stats.mmio.get()==2);stats.mmio.set(0);
        need(pong_dpu_power(true));panelWanted=true;panelDark=false;run(3000);need(!L::resend);climb("after a system sleep");healthy();
        puts("PASS no power: no command and no register access, also not for a switch turned in the dark");
    }

    // Commands that fail, at each position. The link stays usable after an error bit; a transfer in doubt ends all panel commands.
    for(unsigned how:{1u,2u,3u,4u})for(unsigned nth=1;nth<=4;nth++) {
        fresh(Now,true);failHow=how;failAt=nth;need(!pong_ltpo_request(201));idle(400);
        if(how==3 && nth==1){need(L::mode && !L::fault && dcs.empty() && L::count.busy.get());healthy();continue;}
        if(nth==4){need(panel.div==120);submitAt=us;if(how==3)failUntil=us+300000;run(1500);}
        idle(3500);failAt=0;idle(300);
        if(!L::fault)state();need(!L::mode && L::fault && pong_ltpo_request(1)==EIO && L::hz==120);
        if(how==2){need(dcsFailed);continue;}
        if(!(panel.div==1 && panel.te==0)){printf("how %u nth %u te %u\n",how,nth,panel.te);simulateLog=true;state();}need(!dcsFailed && panel.div==1 && panel.te==0);healthy();
        const size_t at=dcs.size();idle(9000);need(dcs.size()==at);
        drag=true;d->submit();climbed("after an error");rates("after an error",115);healthy();
    }
    puts("PASS a refused command: 120 Hz, off until reboot, frames go on. A transfer in doubt: panel commands end");

    // The edges never come back: the frame waits 2.5 s at most, then the feature is off.
    fresh(Never2,true);need(!pong_ltpo_request(210));idle(500);need(panel.div==12);
    const uint64_t t=us;submitAt=us;const unsigned f=frames;run(5000,[&]{return frames>f;});
    need(L::fault==30 && !L::mode && L::count.again.get()==2);
    printf("PASS edges that stay away: gave up after %llu ms, fault 30, failed=%u\n",(unsigned long long)(us-t)/1000,device.failed);

    // Driver::landed() waits as long as a frame waits for its edge, but not for ever when a flight is stuck.
    static char other;device.gate=nullptr;device.flyer=&other;L::holding=false;
    uint64_t a=us;need(!device.landed() && us-a<130000);
    device.flyer=&other;L::holding=true;moment=[]{static uint64_t end=us+900000;if(us>=end)device.flyer=nullptr;};
    a=us;need(device.landed() && us-a>800000);L::holding=false;
    puts("PASS a blank during the wait does not call the flight stuck");

    // Anything, any time.
    for(unsigned seed=getenv("SEED")?atoi(getenv("SEED")):1;seed<=8;seed++) {
        rng.seed(seed);fresh(seed&1?Now:NextSlow,seed%4<2);
        static constexpr int modes[]={0,1,10,60,201,210,260};
        for(unsigned i=0;i<500;i++) {
            if(seed>4)panel.exit=pick(panel.follows?4:3); // nobody can see a lost 2f 00 with steady edges
            switch(pick(12)) {
            case 0:{const int m=modes[pick(7)];const int rc=pong_ltpo_request(m);need(!rc || (rc==EAGAIN && m>200));}break;
            case 1:if(!granted && !pong_panel_begin_dcs())pong_panel_end_dcs(true,true);break;
            case 2:case 3:pong_ltpo_touch();break;
            case 4:submitAt=us+pick(20000);break;
            case 5:sleep(1+pick(3000));break;
            case 6:drag=true;d->submit();run(pick(400));drag=false;break;
            case 7:busy=true;submitAt=us;run(pick(300));busy=false;break;
            default:break;
            }
            run(pick(3)?pick(300):pick(6000));
            if(L::fault || device.failed || (seed<5 && stats.falls.get()))state();
            need((seed>4 || !stats.falls.get()) && !device.failed && !dcsFailed && !linkUnsafe && !L::fault);
        }
        L::mode=0;panel.exit=Now;drag=true;submitAt=us;climbed("fuzz",60000);run(500);need(panel.div==1);rates("fuzz",115);
        printf("PASS fuzz %u: %zu commands, down %u/%u/%u, up %u/%u/%u/%u/%u, waits %u (longest %u us), again %u, frames started slow %u, falls %u, locks %u\n",seed,dcs.size(),
               L::count.down[0].get(),L::count.down[1].get(),L::count.down[2].get(),L::count.up[0].get(),L::count.up[1].get(),L::count.up[2].get(),
               L::count.up[3].get(),L::count.up[4].get(),L::count.waits.get(),L::count.waitMax.get(),L::count.again.get(),slowStarts,stats.falls.get(),pace.locked.get());
    }
    puts("ALL PASS");fflush(stdout);_Exit(0);
}
