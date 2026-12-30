// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real sequence (PongMicCore.c), the real worker part (Mic.h in Audio.h, with the real GLINK on both ends), the real page table
// code (AudioDma.h) and the real sound code, against mic-model.h. Two threads take turns in one virtual time, so every run is the same.
#define MIC_TEST
#include "speaker-model.cpp"
#include "mic-model.h"
#include <pthread.h>
#include <cmath>

// ---- Virtual time ----
static pthread_mutex_t turn=PTHREAD_MUTEX_INITIALIZER;
struct Task {pthread_cond_t bell=PTHREAD_COND_INITIALIZER;uint64_t wake=0;bool done=true;};
static Task task[2];
static thread_local int self;
static int running;
static void hand(){
    int next=-1;
    for(int i=0;i<2;i++)if(!task[i].done&&(next<0||task[i].wake<task[next].wake))next=i;
    if(next<0)return;
    if(ticks<task[next].wake)ticks=task[next].wake;
    running=next;
    pthread_cond_signal(&task[next].bell);
}
static void pass(unsigned us){
    task[self].wake=ticks+us;
    hand();
    while(running!=self)pthread_cond_wait(&task[self].bell,&turn);
}

static Model *model;
static mic_state mic;
static mic_server server;
static bool workerStop;
static void (*workerExtra)();
static std::vector<string> said;
extern "C" {
bool mic_hw_open(void){return true;}
int mic_hw_read(unsigned w,uint32_t o,uint32_t *v){return model->access(w,o,v,false);}
int mic_hw_write(unsigned w,uint32_t o,uint32_t v){return model->access(w,o,&v,true);}
void mic_hw_us(unsigned us){IODelay(us);}
void mic_hw_ms(unsigned n){IODelay((n+1)*1000);}
uint64_t mic_hw_ns(void){return ticks*1000;}
const char *mic_hw_stop(void){return int(model->looks++)==model->fault.stopAt?"test says stop":nullptr;}
bool mic_hw_lease(void){if(model->fault.leaseTaken)return false;MUST(!model->leased);return model->leased=true;}
void mic_hw_unlease(void){MUST(model->leased);model->leased=false;}
void mic_hw_say(const char *what){said.push_back(what);}
}
// As monitor() and the end of worker() in Adsp.cpp.
static void *worker(void *){
    self=1;
    pthread_mutex_lock(&turn);
    while(running!=1)pthread_cond_wait(&task[1].bell,&turn);
    while(!workerStop&&ticks<model->fault.dieAt){
        assert(pump());
        Audio::Mic::online(true);
        Audio::Mic::tick(Audio::channel);
        if(workerExtra)workerExtra();
        restFor(Audio::Mic::hot()?2:100,Audio::Mic::waiting?2:Audio::Mic::hot()?10:1000);
    }
    model->workerDead=true;
    Endpoint::offline();Audio::offline();
    task[1].done=true;hand();
    pthread_mutex_unlock(&turn);
    return nullptr;
}
static uint8_t stage[20*512];
static void setUp(Model &m){
    static uint32_t ah,at,bh,bt;
    static uint8_t a[16384],b[16384],batrx[4096],battx[4096];
    static bool first=true;
    if(first){
        first=false;
        scenario="ok";s1();amp[0]=ear[0]=0x4201;amp[3]=0xb73;amp[0x23]=1;
        QcomGlinkFifo x={&ah,&at,a,sizeof a},y={&bh,&bt,b,sizeof b};
        qcom_glink_init(&link,x,y,nullptr,nullptr);
        qcom_glink_init(&peer,y,x,nullptr,nullptr);
        const QcomGlinkClient battcb={nullptr,batteryPacket};
        battery=qcom_glink_channel(&link,"PMIC_RTR_ADSP_APPS",1024,4,batrx,&battcb,nullptr,0);
        batteryPeer=qcom_glink_channel(&peer,"PMIC_RTR_ADSP_APPS",1024,4,battx,&battcb,nullptr,1);
        Audio::listen();
        const QcomGlinkClient cb={nullptr,incoming};
        remote=qcom_glink_channel(&peer,"adsp_apps",512,20,stage,&cb,nullptr,0);
        for(unsigned i=0;i<4;++i)pump();
        // The model of the speaker expects the table in the first page and its sound in the next 15.
        assert(Audio::Dma::page(0,Audio::Dma::tablePa));
        for(unsigned i=0;i<15;i++)assert(Audio::Dma::page(i+1,Audio::Dma::physical[i]));
    }
    model=&m;
    otherPeer=[](const uint8_t *p,uint32_t n){return model->incoming(p,n);};
    otherPump=[]{model->pump();};
    otherRings=[]{return model->rings();};     // when a buffer or an answer is due
    sleeper=pass;
    self=0;running=0;workerStop=false;
    task[0].done=task[1].done=false;
    task[0].wake=task[1].wake=ticks;
    said.clear();
}
static pthread_t thread;
static void begin(){
    pthread_mutex_lock(&turn);
    pthread_create(&thread,nullptr,worker,nullptr);
    IOSleep(150);
}
static void end(){
    workerStop=true;
    task[0].done=true;hand();
    pthread_mutex_unlock(&turn);
    pthread_join(thread,nullptr);
    sleeper=nullptr;otherPeer=nullptr;otherPump=nullptr;
}
static unsigned tests;
static char text[4096];
static const char *status(){mic_summary(&mic,text,sizeof text);return text;}
#define CHECK(x) do {if(!(x)){printf("FAILED %s:%d %s\n%s\n",__FILE__,__LINE__,#x,status());fflush(stdout);abort();}} while(0)

// Every fault gets its own process: a DSP that is stuck stays stuck, as on the phone.
#include <sys/wait.h>
extern "C" {pid_t fork(void);int pipe(int *);ssize_t read(int,void *,size_t);ssize_t write(int,const void *,size_t);int close(int);unsigned alarm(unsigned);void _exit(int) __dead2;}  // unistd.h has a link() too
static void apart(const char *name,const std::function<void()> &f){
    fflush(stdout);
    const pid_t p=fork();
    if(!p){alarm(60);f();fflush(stdout);_exit(0);}
    int st=0;
    waitpid(p,&st,0);
    tests++;
    if(st){printf("FAILED %s (%x)\n",name,st);exit(1);}
}
static void fresh(){mic=mic_state{};mic.gain=10;mic.boost=16;mic.ms=500;mic.link=&Audio::Mic::state;}
static bool near(int a,int b,int by=3){return std::abs(a-b)<=by;}

static void ladder(){
    apart("ladder",[]{
        for(unsigned input=0;input<3;input++){
            Model m;fresh();mic.input=input;setUp(m);
            CHECK(strlen(status())>20);                 // readable before anything ran
            begin();
            for(unsigned level=2;level<=6;level++)CHECK(mic_run(&mic,level)==ENXIO&&!m.accesses);
            CHECK(mic_run(&mic,0)==EINVAL&&mic_run(&mic,7)==EINVAL);
            for(unsigned level=1;level<=6;level++){
                CHECK(mic_run(&mic,level)==0&&mic.passed==level&&m.clean());
                CHECK(!Audio::Mic::state.hot&&!mic.odd);
                if(level==1)CHECK(m.cfg==1&&m.commands==0);
                if(level<6)printf("  %s step %u: %u ms\n",mic_inputs[input].name,level,mic.took_ms);
            }
            const int want=input==0?-200:input==1?-320:-260;
            CHECK(near(mic.numbers.peak,want)&&near(mic.numbers.tone[0],want)&&near(mic.numbers.rms,want-30)&&mic.numbers.tone[1]<want-400&&mic.numbers.tone[2]<want-400);
            CHECK(m.overruns==0&&m.cfg==1);
            for(unsigned i=0;i<16384;i++)CHECK(!pages[16].data[i]);  // no sound left
            printf("  %s\n",status());
            mic_detail(&mic,text,sizeof text);
            if(!input)printf("%s",text);
            end();
        }
    });
}
// The same fault at every possible place. The ladder is walked to 5 without it, then step 6 meets it.
static void sweep(const char *name,const std::function<void(Fault &,unsigned)> &put,unsigned count,unsigned stride,const std::function<void(Model &,int,unsigned)> &judge){
    for(unsigned k=0;k<count;k+=stride)apart(name,[&]{
        Model m;fresh();setUp(m);begin();
        mic.passed=5;
        put(m.fault,k);
        const int rc=mic_run(&mic,6);
        CHECK(rc!=EAGAIN);
        judge(m,rc,k);
        // Whatever happened: the codec is in reset, its boost supply is off, and nothing runs hot.
        CHECK(!m.powered()&&!Audio::Mic::state.hot&&!m.leased&&!::held);
        // Again, without the fault: works, or is refused for good without touching anything.
        const bool lost=mic.stuck||mic.blind;
        m.fault=Fault{};
        if(lost){
            const unsigned before=m.accesses,commands=m.commands;
            CHECK(mic_run(&mic,1)==EIO&&m.accesses==before&&m.commands==commands&&strstr(status(),"NEEDS A REBOOT"));
        }else if(!m.workerDead){
            for(unsigned l=1;l<=6;l++)CHECK(mic_run(&mic,l)==0);
            CHECK(m.clean());
        }
        end();
    });
}
static unsigned commandsUp,commandsAll,accessesAll,looksAll;
static uint64_t length;
static void count(){                                    // how long a good run is
    int fd[2];
    assert(!pipe(fd));
    apart("count",[&]{
        Model m;fresh();setUp(m);begin();
        mic.passed=5;
        const uint64_t t=ticks;
        CHECK(!mic_run(&mic,6));
        const uint64_t r[4]={m.commands,m.accesses,m.looks,ticks-t};
        assert(write(fd[1],r,sizeof r)==sizeof r);
        end();
    });
    uint64_t r[4];
    assert(read(fd[0],r,sizeof r)==sizeof r);
    close(fd[0]);close(fd[1]);
    commandsAll=unsigned(r[0]);accessesAll=unsigned(r[1]);looksAll=unsigned(r[2]);length=r[3];
    commandsUp=15;
    printf("a run of step 6: %u commands to the DSP, %u register accesses, %u looks, %llu ms\n",commandsAll,accessesAll,looksAll,(unsigned long long)length/1000);
}
static void faults(unsigned stride){
    count();
    sweep("DSP refuses",[](Fault &f,unsigned k){f.refuse=int(k);},commandsAll,1,[](Model &m,int rc,unsigned k){
        CHECK(rc==EIO);
        if(k<commandsUp)CHECK(mic.first.why&&m.clean()&&!mic.stuck);
        else CHECK(mic.down.why&&mic.up&&mic.stuck==(k<commandsUp+5));  // stop, close and unmap; not the five votes behind them
        if(mic.stuck)CHECK(m.held()&&m.macro&&m.clk312&&Audio::Dma::users);
    });
    sweep("DSP is silent",[](Fault &f,unsigned k){f.silent=int(k);},commandsAll,1,[](Model &m,int rc,unsigned){
        CHECK(rc==EIO&&mic.stuck&&!mic.blind);
        // What the DSP may still use is still there.
        if(m.mapped||m.graph[0x4003]||m.graph[0x4007])CHECK(Audio::Dma::users&Audio::Dma::ForMic&&m.macro&&m.clk312);
        CHECK(mic.took_ms<4000);
    });
    sweep("register abort",[](Fault &f,unsigned k){f.abortAt=int(k);},accessesAll,stride,[](Model &m,int rc,unsigned){
        CHECK(rc==EIO&&(mic.first.why||mic.down.why));
        CHECK(!m.held());
        m.vote[1][1]=0;m.cfg=1;m.pin();                 // an abort of these last writes cannot be repaired by us
    });
    sweep("desktop says stop",[](Fault &f,unsigned k){f.stopAt=int(k);},looksAll,stride,[](Model &m,int rc,unsigned){
        CHECK(rc==EIO&&mic.first.why&&!mic.down.why&&m.clean()&&!mic.stuck);
    });
    const uint64_t start=ticks+150000;
    sweep("the worker ends",[=](Fault &f,unsigned k){f.dieAt=start+k*2000;},unsigned(length/2000),stride,[](Model &m,int rc,unsigned){
        if(rc)CHECK(mic.blind||m.clean());
        CHECK(mic.took_ms<8000);
    });
    sweep("the DSP closes the channel",[=](Fault &f,unsigned k){f.closeAt=start+k*2000;},unsigned(length/2000),stride,[](Model &m,int rc,unsigned){
        if(rc&&!mic.stuck&&!mic.blind)CHECK(m.clean()||(mic.up&&mic.down.why));   // what is left is named, and the next run takes it back
        CHECK(mic.took_ms<8000);
    });
    for(unsigned kind=0;kind<3;kind++)sweep("a bad buffer",[=](Fault &f,unsigned k){(kind==0?f.badRead:kind==1?f.failedRead:f.lostRead)=int(k);},60,7,[=](Model &m,int rc,unsigned){
        CHECK(rc==EIO&&mic.first.why&&!m.held()&&m.lpassBack()&&!mic.stuck);
        if(kind==1)CHECK(m.clean());
        else CHECK(Audio::Dma::users&Audio::Dma::ForMic&&mic.owing);            // the page stays until a run gets all of them back
    });
    sweep("a half full buffer",[](Fault &f,unsigned k){f.shortRead=int(k);},60,7,[](Model &m,int rc,unsigned){CHECK(!rc&&m.clean());});
    sweep("no codec",[](Fault &f,unsigned){f.noCodec=true;},1,1,[](Model &m,int rc,unsigned){CHECK(rc==EIO&&m.clean()&&strstr(status(),"no codec on the bus"));});
    sweep("slots are taken",[](Fault &f,unsigned){f.leaseTaken=true;},1,1,[](Model &m,int rc,unsigned){CHECK(rc==EIO&&m.clean());});
    sweep("votes hang",[](Fault &f,unsigned){f.noTcs=true;},1,1,[](Model &m,int rc,unsigned){CHECK(rc==EIO&&mic.tcs_lost);for(auto i:{0,1,2})m.rsc[0xd00+0x2a0*i+0x18]=1,m.rsc[0xd00+0x2a0*i+0x14]=0,m.rsc[0xd00+0x2a0*i+0x1c]=0;mic.tcs_lost=0;});
    sweep("an old answer of the codec",[](Fault &f,unsigned k){f.staleAnswer=int(k);},100,9,[](Model &m,int rc,unsigned){CHECK(!rc&&m.clean());});
    sweep("no sign of the broadcast",[](Fault &f,unsigned){f.quietBroadcast=true;},1,1,[](Model &m,int rc,unsigned){CHECK(!rc&&m.clean());});
    sweep("a slow DSP",[](Fault &f,unsigned){f.slow=40000;},1,1,[](Model &m,int rc,unsigned){CHECK(!rc&&m.clean());});
}

// ---- Core Audio's side: the server and the ring ----
static PongMicPCM ring;
static void serveFor(unsigned howLong){
    const uint64_t until=ticks+howLong*1000ull;
    while(ticks<until){
        const unsigned wait=mic_serve(&mic,&server);
        const uint64_t left=(until>ticks?until-ticks:0)/1000;
        IOSleep(unsigned(std::min<uint64_t>(wait?wait:20,left?left:1)));
    }
}
static uint64_t origin;
static void press(){origin=ticks;mic_sound_start(&Audio::Mic::state.sound,ticks*1000);server.playing=1;server.starts++;}
static void letGo(){mic_sound_stop(&Audio::Mic::state.sound);server.playing=0;}
static void ready(Model &m){
    fresh();mic.passed=6;memset(&ring,0,sizeof ring);ring.online=1;ring.capacity=PongMicFrames;
    server=mic_server{};server.enabled=server.awake=1;
    setUp(m);Audio::Mic::state.sound.ring=&ring;begin();
}
// The client's view: sound without holes, at the place of its time.
static void hear(uint64_t from,uint64_t to){
    CHECK(ring.seed==Audio::Mic::state.sound.seed&&ring.head>=to);
    int last=0;unsigned loud=0,turns=0;
    for(uint64_t n=from;n<to;n++){
        const int v=ring.mono[n%PongMicFrames];
        CHECK(n==from||std::abs(v-last)<=450);          // a 1 kHz sine at -20 dB moves 429 at most per frame
        turns+=n>from&&(v>=0)!=(last>=0);
        loud+=std::abs(v)>3000;last=v;
    }
    CHECK(loud>(to-from)/5&&turns>(to-from)/24-3&&turns<(to-from)/24+3);
}
static void serving(){
    apart("one recording",[]{
        Model m;ready(m);
        serveFor(500);CHECK(!m.accesses&&!m.commands);  // ready, and nothing is on
        press();serveFor(3000);
        CHECK(server.raised&&!server.trouble);
        // What is heard now is not older than 60 ms and never from the future.
        const int64_t now=int64_t((ticks-origin)*48/1000),behind=now-int64_t(ring.head);
        printf("  sound starts after the press and is %lld ms behind; the ring has %llu frames\n",(long long)behind/48,(unsigned long long)ring.head);
        CHECK(behind>=0&&behind<60*48);
        hear(ring.head-60000,ring.head);
        const auto head=ring.head;
        letGo();serveFor(1000);
        CHECK(server.raised&&ring.head<=head+960);      // still warm, but nothing is written any more
        press();serveFor(500);                          // quickly again: no second start of the hardware
        CHECK(server.served==1&&ring.seed==Audio::Mic::state.sound.seed);
        hear(2400,ring.head);
        // It fades in, also when the start lies in the middle of a period.
        for(unsigned i=0;i<48;i++)CHECK(std::abs(ring.mono[i])<=3277*int(i+1)/480+1);
        CHECK(int64_t((ticks-origin)*48/1000)-int64_t(ring.head)<60*48);
        letGo();serveFor(6000);
        CHECK(!server.raised&&m.clean());
        end();
    });
    apart("hammering",[]{
        Model m;ready(m);
        for(unsigned i=0;i<60;i++){press();serveFor(i*7%90);letGo();serveFor(i*13%50);}
        press();serveFor(2000);hear(ring.head-20000,ring.head);
        letGo();serveFor(6000);CHECK(m.clean()&&!server.trouble);
        end();
    });
    apart("sleep and switch off",[]{
        Model m;ready(m);
        press();serveFor(1500);CHECK(server.raised);
        server.awake=0;serveFor(700);CHECK(!server.raised&&m.clean());
        serveFor(2000);CHECK(!server.raised);
        server.awake=1;serveFor(2500);CHECK(server.raised);hear(ring.head-10000,ring.head);
        server.enabled=0;serveFor(700);CHECK(!server.raised&&m.clean());
        end();
    });
    apart("the worker ends while recording",[]{
        Model m;ready(m);
        press();serveFor(1500);
        m.fault.dieAt=ticks;serveFor(5000);
        CHECK(!server.raised&&mic.blind&&!m.powered()&&!ring.online&&server.trouble);
        const unsigned n=m.accesses;press();serveFor(3000);CHECK(m.accesses==n);
        end();
    });
    apart("a buffer is lost while recording",[]{
        Model m;ready(m);
        m.fault.lostRead=150;
        press();serveFor(8000);
        CHECK(server.raised&&server.served==2);         // it went down and came back by itself
        hear(ring.head-20000,ring.head);
        letGo();serveFor(6000);CHECK(!m.powered()&&!m.held()&&m.lpassBack());
        end();
    });
    apart("always broken",[]{
        Model m;ready(m);
        m.fault.noCodec=true;
        press();serveFor(30000);
        CHECK(!server.raised&&server.tries==MIC_TRIES&&m.clean()&&!ring.head);
        const unsigned n=m.accesses;serveFor(5000);CHECK(m.accesses==n);
        m.fault.noCodec=false;press();serveFor(2000);CHECK(server.raised);
        end();
    });
}

// ---- Together with the speaker, which runs its own checks in speaker-model.cpp ----
static int play;                                        // 1 asks the worker for one sound
static void speaker(){
    if(play!=1)return;
    play=2;
    amp[0]=ear[0]=0x4201;wakes=reads=afterEnable=clears=engages=observedNZ=maximum=irqs=autoSets=0;
    memset(activeReads,0,sizeof(activeReads));
    previousToken+=sent;
    sent=starts=closes=prepared=stops=releases=unmaps=opens=0;
    produce(4321);
    Endpoint::playing=0;
    Audio::dispatch();
    CHECK(Audio::state==5&&!Audio::fault&&Audio::completed==observedNZ&&observedNZ>1&&stops==2&&closes==2&&releases==1&&unmaps==1&&!Audio::PCM::under);
    CHECK(!(Audio::Dma::users&Audio::Dma::ForSpeaker)&&latch[1]==2&&latch[89]==2);
    play=3;
}
static void together(){
    for(unsigned at=0;at<4200;at+=137)apart("speaker and microphone",[=]{
        Model m;ready(m);
        scenario="pcm_repeat";workerExtra=speaker;
        // The speaker starts at `at`, the microphone runs from 1000 to 3200.
        bool pressed=false,released=false;
        for(unsigned t=0;t<16000;t+=20){
            if(t>=at&&!play)play=1;
            if(t>=1000&&!pressed){pressed=true;press();}
            if(t>=3200&&!released){
                released=true;
                CHECK(server.raised&&!m.overruns&&server.served==1);
                hear(ring.head-70000/2,ring.head);
                letGo();
            }
            serveFor(20);
        }
        CHECK(play==3&&!server.raised&&m.clean()&&!Audio::Dma::liveRoute&&!Audio::Dma::users);
        end();
    });
    apart("the speaker is refused, the microphone goes on",[]{
        Model m;ready(m);
        press();serveFor(1500);
        // A fault of the shared bank: neither may start on it.
        regs[137*1024+0x58/4]=2;
        workerExtra=[]{if(play!=1)return;play=2;scenario="pcm_repeat";produce(4321);Audio::dispatch();play=3;};
        play=1;serveFor(1000);
        CHECK(play==3&&Audio::state==7);
        hear(ring.head-20000,ring.head);
        end();
    });
}
int main(int argc,char **argv){
    const unsigned stride=argc>1?unsigned(atoi(argv[1])):7;
    ladder();faults(stride?stride:1);serving();together();
    printf("%u runs passed\n",tests);
}
