// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included after Adsp.cpp's pump(). Only the existing worker mutates this
// channel, its intents, APM transactions, DMA state and amplifier.
extern "C" bool pong_run_record(const char *,size_t);
namespace Audio {
#include "Tone.h"
static unsigned state,command,cancel,done,fault,ampWord,clockWord,where;
static unsigned load(unsigned &x){return __atomic_load_n(&x,__ATOMIC_ACQUIRE);}
static void save(unsigned &x,unsigned v){__atomic_store_n(&x,v,__ATOMIC_RELEASE);}
static unsigned session;
static bool continuous(){return load(command)==3;}
static bool interrupted(){
    return load(cancel)||!load(Endpoint::awake)||
        (continuous() && session!=load(Endpoint::epoch));
}
static bool aborting(){return interrupted()||!environment();}
static bool issue(unsigned code) {
    if(!load(fault))save(fault,code);
    return false;
}
#include "AudioDma.h"

#include "Mic.h"

static QcomGlinkChannel *channel;
static uint8_t storage[512*20],tx[512];
static bool lost,running,cleanup,confirmed,uncertain;
static unsigned serial,expectedOp,expectedSrc,expectedDst,handle,submitted;
// Single worker owns submitted and slotPeak. Publish copies for sysctl.
// What macOS plays is cut finer than the test tone: 20 ms, four under way, in the same memory.
constexpr unsigned SliceFrames=960,SliceBytes=SliceFrames*8,SliceMs=SliceFrames/48,Slices=Bytes/SliceBytes,SliceLead=24;
constexpr unsigned Loud=4; // slices after which the amplifier has to show that it switches
static unsigned lead(){return continuous()?SliceLead:Lead;}
static unsigned periodMs(){return continuous()?SliceMs:PeriodMs;}
static unsigned written,nonzero,completed,peak,slotPeak[Slices],slotBottom[Slices],lastDonePeak;
static unsigned closeStep,recordDrops,loudDone,speakerTurn;
static int64_t began; // microseconds: when the first slice began to sound, had all followed without a hole
static unsigned firstSlot; // after the last hole
static_assert(Window<MappedPeriods && Window<Slices && Slices>=MappedPeriods);
static uint64_t deadline,requestedAt,progress;
constexpr unsigned Host=0x2001;
static unsigned WriteToken=0x40000000;
static uint64_t addressOf(unsigned index){
    return continuous()?Dsp+(index%Slices)*SliceBytes:pcmAddress(index);
}
static int64_t us(){
    uint64_t ns=0;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return int64_t(ns/1000);
}
static unsigned least(unsigned a,unsigned b){return a<b?a:b;}
static int64_t sliceBegins(unsigned slot){return began+int64_t(slot)*SliceMs*1000;}
static void finished(unsigned slot){
    // The end of a slice is seen late, never early: the earliest of all counts. 1 us per slice lets it follow a slower clock.
    const int64_t at=us()-int64_t(slot+1)*SliceMs*1000;
    began=slot!=firstSlot && began+1<at?began+1:at;
}
static void starved(unsigned slot){firstSlot=slot;began=us()-int64_t(slot)*SliceMs*1000;}
static unsigned patience(){return continuous()?1000:250;} // for a completion, in ms
static void channelState(void *,QcomGlinkChannel *,int up) {
    if(!up && running)lost=true;
    if(!up)Mic::closed();
}
static void receive(void *,QcomGlinkChannel *,const uint8_t *p,uint32_t n){
    if(Mic::receive(p,n))return;
    if(!running){DbgLink::receive(p,n);return;}
    GprPacket g={};
    if(gpr_decode(p,n,&g)!=GprOk || g.size!=n || g.header_bytes!=24 ||
       g.src_domain!=GPR_DOMAIN_ADSP || g.dst_domain!=GPR_DOMAIN_APPS)return;
    ArAnswer a={};
    const int type=ar_parse(p,n,&a);
    if(type==ArBad){uncertain=true;issue(10);return;}
    if(a.opcode==AR_OP_WRITE_DONE){
        unsigned slot=load(done);
        if(g.dst_port!=Host || a.src_port!=AR_IID_PLAY_SHMEM || g.payload_bytes<32 ||
           slot>=submitted || a.token!=WriteToken+slot || a.address!=addressOf(slot) ||
           !handle || a.handle!=handle || a.status){uncertain=true;issue(11);return;}
        // A late but valid completion still returns ownership. Preserve
        // the live stall fault and give shutdown its own drain budget.
        uint64_t now=ms();
        if(!cleanup && now-progress>patience())issue(20);
        progress=now;
        lastDonePeak=slotPeak[slot%Slices];
        finished(slot);
        // The amplifier reports switching only near the 1/512 test tone or
        // above. A quiet sound (1/24000) plays without it.
        loudDone=slotBottom[slot%Slices]>=Peak/2?loudDone+1:0;
        if(lastDonePeak)save(completed,load(completed)+1);
        save(done,slot+1);
        if(!slot)IOLog("pong-audio: first WRITE_DONE\n");
        if(lastDonePeak && load(completed)==1)
            IOLog("pong-audio: signal WRITE_DONE index=%u peak=%u\n",slot,lastDonePeak);
        return;
    }
    if(!expectedOp||a.token!=serial || g.dst_port!=expectedDst || a.src_port!=expectedSrc)return;
    if(type==ArBasicResult && a.result_opcode==expectedOp){
        if(a.status){
            IOLog("pong-audio: op=%x DSP result=%x\n",expectedOp,a.status);
            issue(12);expectedOp=0;return;
        }
        if(expectedOp==AR_OP_MEM_MAP||expectedOp==GPR_OP_APM_GET_SPF_STATE||
           expectedOp==AR_OP_PRM_REQUEST||expectedOp==AR_OP_PRM_RELEASE)return;
    }else if(type==ArMapped&&expectedOp==AR_OP_MEM_MAP){
        if(!a.handle){issue(13);expectedOp=0;return;}
        handle=a.handle;
    }else if(type==ArFrameworkState&&expectedOp==GPR_OP_APM_GET_SPF_STATE){
        if(a.status!=1){issue(14);expectedOp=0;return;}
    }else if(type==ArPrmDone && ((expectedOp==AR_OP_PRM_REQUEST&&a.opcode==AR_OP_PRM_REQUEST_DONE)||
                                  (expectedOp==AR_OP_PRM_RELEASE&&a.opcode==AR_OP_PRM_RELEASE_DONE))){
        if(g.payload_bytes<8||a.status){issue(15);expectedOp=0;return;}
    }else return;
    confirmed=true;
    expectedOp=0;
}
static void listen(){
    const QcomGlinkClient cb={channelState,receive};
    channel=qcom_glink_channel(&link,"adsp_apps",512,20,storage,&cb,nullptr,0);
}
static bool poll(){
    if(lost||ms()>=deadline||(!cleanup&&(aborting()||load(fault))))return false;
    if(!pump()||lost){lost=true;return issue(16);}
    Mic::tick(channel);
    if(cleanup && uncertain)return false;
    return cleanup||(!aborting()&&!load(fault));
}
static bool playbackOK(){
    if(ms()-progress>patience())return issue(20);
    if(submitted && !continuous() && submitted<Periods && load(done)==submitted)return issue(21);
    return Dma::healthy();
}
static bool send(unsigned n,uint64_t until,bool pcm=false){
    if(!n||n>sizeof tx)return issue(17);
    while(ms()<until && poll()){
        if(pcm && (!playbackOK() || ms()>=until))return false;
        int r=qcom_glink_send(&link,channel,tx,n);
        if(!r)return true;
        if(r!=QcomGlinkAgain)return issue(18);
        IOSleep(1);
    }
    return false;
}
static bool writePeriod(uint64_t until,unsigned blockPeak=0,unsigned bottomPeak=0){
    unsigned n=ar_write(tx,sizeof tx,Host,WriteToken+submitted,addressOf(submitted),handle,continuous()?SliceBytes:Period);
    uint64_t limit=ms()+35;
    if(!send(n,limit<until?limit:until,true))return false;
    // send() may pump earlier replies, but cannot receive this one
    // until the worker polls again. Count only accepted GLINK sends.
    slotPeak[submitted%Slices]=blockPeak;
    slotBottom[submitted%Slices]=bottomPeak;
    if(blockPeak){
        if(blockPeak>load(peak))save(peak,blockPeak);
        save(nonzero,load(nonzero)+1);
    }
    save(written,++submitted);
    return true;
}
#include "Speaker.h"
#include "Stream.h"
static bool transact(unsigned n) {
    GprPacket g={};
    if(!n||gpr_decode(tx,n,&g)!=GprOk)return issue(19);
    confirmed=false;
    expectedSrc=g.dst_port;expectedDst=g.src_port;
    uint64_t until=ms()+(cleanup?350:1100);
    if(!send(n,until))return false;
    expectedOp=g.opcode;
    while(expectedOp && ms()<until && poll())if(expectedOp)IOSleep(1);
    if(expectedOp){
        IOLog("pong-audio: interrupted op=%x token=%x\n",expectedOp,serial);
        uncertain=true;expectedOp=0;return false;
    }
    return confirmed;
}
static bool graph(unsigned op,unsigned sg){
    return transact(ar_graph_command(tx,sizeof tx,Host,++serial,op,sg));
}
static bool clockVote(bool on){
    return transact(ar_prm_clock(tx,sizeof tx,AR_PRM_IID,++serial,0x104,on?3072000:0));
}
static bool device,stream,clocked,devStart,playStart,installed;
static bool setup(bool silent) {
    save(where,1);
    if(!channel)return false;
    if(channel->open_sent==2)channel->open_sent=0;
    uint64_t until=ms()+2000;
    while(!channel->up && ms()<until && poll())if(!channel->up)IOSleep(2);
    if(!channel->up || !poll())return false;
    GprPacket p={};
    p.src_domain=GPR_DOMAIN_APPS;p.dst_domain=GPR_DOMAIN_ADSP;
    p.src_port=Host;p.dst_port=AR_APM_IID;p.opcode=GPR_OP_APM_GET_SPF_STATE;p.token=++serial;
    save(where,2);
    // As q6apm_get_apm_state, send a zero-length APM command header.
    const uint32_t empty[4]={};
    p.src_port=AR_APM_IID;
    if(!transact(gpr_encode(tx,sizeof tx,&p,empty,sizeof empty)))return false;
    IOLog("pong-audio: adsp_apps SPF ready\n");
    save(where,3);
    if(!poll()||!Dma::setup(silent||continuous()))return false;
    installed=true;
    save(where,4);
    if(!poll()||!Speaker::setup(silent))return false;
    save(where,5);
    if(!clockVote(true))return false;
    clocked=true;
    IOLog("pong-audio: PRM 104 3072000 Hz\n");
    const ArFormat f={48000,32,2};
    save(where,6);
    if(!transact(ar_open_speaker_device(tx,sizeof tx,Host,++serial)))return false;
    device=true;
    if(!transact(ar_config_speaker_device(tx,sizeof tx,Host,++serial,&f)))return false;
    save(where,7);
    if(!transact(ar_open_playback_stream(tx,sizeof tx,Host,++serial)))return false;
    stream=true;
    if(!transact(ar_config_playback_stream(tx,sizeof tx,Host,++serial,&f))||
       !transact(ar_config_playback_shmem(tx,sizeof tx,Host,++serial,&f)))return false;
    save(where,8);
    if(!transact(ar_map(tx,sizeof tx,Host,++serial,Dsp,Bytes))||!handle||!Dma::healthy())return false;
    IOLog("pong-audio: open 4006+4001 mapped %u bytes\n",Bytes);
    save(where,9);
    if(!graph(AR_OP_GRAPH_PREPARE,AR_SG_SPEAKER)||!graph(AR_OP_GRAPH_PREPARE,AR_SG_PLAY))return false;
    if(!graph(AR_OP_GRAPH_START,AR_SG_SPEAKER))return false;
    devStart=true;
    if(!graph(AR_OP_GRAPH_START,AR_SG_PLAY))return false;
    playStart=true;
    return true;
}
static bool play(bool silent,uint64_t workerStart){
    save(where,10);save(state,3);
    uint64_t began=ms(),until=began+1150;
    progress=began;
    bool enabled=false,checked=false,tailChecked=false;
    while(load(done)<Periods){
        if(!poll()||!playbackOK())return false;
        if(ms()>=until)return issue(20);
        unsigned last=load(done);
        // Demand one real completion from the initial four zero periods
        // before waking B0. Only zero refills until the state is proven.
        if(!enabled && last){
            if(silent && !Bridge::preroll())return issue(22);
            if(!Speaker::enable(silent))return aborting()?false:issue(22);
            enabled=true;
            if(!silent)IOLog("pong-audio: bottom enabled 1000 Hz cap=1/512\n");
            continue; // enable pumps completions. Refresh last before any refill.
        }
        // Sample both modes during the burst, and silent mode once more
        // at the tail while the graph still has zeros queued.
        if(enabled && ((!checked && last>=Lead+2) ||
                       (silent && !tailChecked && last>=Periods-Tail))){
            unsigned v=0;
            if(!Speaker::status(silent,v))return issue(23);
            if(!silent){
                save(ampWord,v);
                IOLog("pong-audio: amp status11=%x\n",v);
                if((v&0x6000)!=0x6000)return issue(24);
            }
            checked=true;
            if(last>=Periods-Tail)tailChecked=true;
        }
        while(submitted<Periods && submitted-last<Window){
            if(submitted>=Lead&&!enabled)break;
            if(!writePeriod(until,!silent && submitted>=Lead && submitted<Periods-Tail ? Peak : 0))return false;
            if(submitted==1){
                uint64_t now=ms();
                IOLog("pong-audio: first PCM worker_ms=%u lead_ms=%u tone_ms=%u request_ms=%u\n",
                      unsigned(now-workerStart),Lead*PeriodMs,silent?0u:(Periods-Lead-Tail)*PeriodMs,
                      unsigned(now-requestedAt));
            }
        }
        IOSleep(1);
    }
    if(!enabled||!checked||(silent&&!tailChecked))return issue(25);
    while(ms()<began+Periods*PeriodMs+20){if(!poll())return false;IOSleep(1);}
    return Dma::healthy();
}
// pong_run_record publishes the LF and cursor synchronously to the PNG2
// Device mappings. Fence that record before starting the named operation.
// This runs in thread context, outside the audio route and endpoint locks.
static void mark(unsigned step,const char *name,const char *edge){
    save(closeStep,step);
    char line[240];
    int n=snprintf(line,sizeof line,
        "A6 close=%u %s %s mode=%u ms=%llu written=%u done=%u nz=%u ack=%u peak=%u err=%u lost=%u uncertain=%u slave=%x cb=%u\n",
        step,name,edge,load(command),(unsigned long long)ms(),submitted,load(done),
        load(nonzero),load(completed),load(peak),load(fault),lost,uncertain,slave,Dma::bank);
    bool recorded=false;
    if(n>0 && size_t(n)<sizeof line){
        for(unsigned i=0;i<3&&!recorded;++i)recorded=pong_run_record(line,size_t(n));
        __asm__ volatile("dsb sy":::"memory");
    }
    if(!recorded)save(recordDrops,load(recordDrops)+1);
    IOLog("pong-audio: record=%u %s",recorded,line);
}
static bool drain(){
    const uint64_t until=ms()+450;
    while(load(done)<submitted && ms()<until && poll()){
        if(load(done)<submitted)IOSleep(1);
    }
    if(load(done)!=submitted)return issue(27);
    if(lost||uncertain)return false;
    // Keep pumping after the final return, as in the finite tone tail.
    if(continuous() && submitted){
        uint64_t end=ms()+20;
        while(ms()<end){
            if(!poll())return false;
            IOSleep(1);
        }
    }
    return !installed || Dma::healthy();
}
static bool close(){
    cleanup=true;deadline=ms()+3100;
    mark(1,"mute","begin");
    bool muted=Speaker::mute();
    save(state,4);
    mark(1,"mute",muted?"ok":"failed");
    // A playback fault or cancellation still needs valid WRITE_DONEs.
    // Any ambiguous ownership or failed teardown transaction quarantines
    // the remaining resources for the rest of the boot. No retries.
    auto step=[](unsigned id,const char *name,auto action){
        mark(id,name,"begin");
        bool ok=action() && !lost && !uncertain && submitted==load(done);
        mark(id,name,ok?"ok":"failed");
        return ok;
    };
    bool ok=step(2,"drain",drain);
    if(ok && playStart)ok=step(3,"stop-play",[]{return graph(AR_OP_GRAPH_STOP,AR_SG_PLAY);});
    if(ok && devStart)ok=step(4,"stop-speaker",[]{return graph(AR_OP_GRAPH_STOP,AR_SG_SPEAKER);});
    if(ok && stream)ok=step(5,"close-play",[]{return graph(AR_OP_GRAPH_CLOSE,AR_SG_PLAY);});
    if(ok && device)ok=step(6,"close-speaker",[]{return graph(AR_OP_GRAPH_CLOSE,AR_SG_SPEAKER);});
    if(ok && handle)ok=step(7,"unmap",[]{
        return Dma::healthy() && transact(ar_unmap(tx,sizeof tx,Host,++serial,handle));
    });
    if(ok && clocked)ok=step(8,"release-prm",[]{return clockVote(false);});
    if(ok)ok=step(9,"restore",Speaker::restore);
    ok=ok && muted && !((Dma::users&Dma::ForSpeaker) && !installed);
    if(ok && installed)ok=step(10,"detach",[]{return Dma::healthy() && Dma::detach();});
    if(!ok)issue(26);
    mark(11,ok?"complete":"quarantine",ok?"ok":"failed");
    return ok;
}
static void service(){
    if(load(state)!=1)return;
    save(state,2);running=true;
    // Keep transaction serial and advance the write token base across
    // sessions, including aborted windows. No stale completion can match.
    WriteToken+=submitted;
    submitted=expectedOp=handle=0;
    lost=cleanup=confirmed=uncertain=false;
    device=stream=clocked=devStart=playStart=installed=false;
    Speaker::fresh();firstSlot=0;
    save(written,0);save(nonzero,0);save(completed,0);save(peak,0);
    save(PCM::inputPeak,0);save(PCM::switched,0);save(closeStep,0);
    lastDonePeak=loudDone=0;
    save(done,0);save(ampWord,0);save(clockWord,0);save(where,0);
    bool silent=load(command)==2;
    uint64_t workerStart=ms();
    deadline=workerStart+7000;
    IOLog("pong-audio: begin mode=%u\n",load(command));
    bool ok=!aborting()&&setup(silent)&&(continuous()?PCM::play():play(silent,workerStart));
    // Without the desktop or the USB console nothing plays, but only a refused access is a fault: the next sound waits for both.
    bool stopped=interrupted()||(!denied&&!environment());
    if(!ok&&!stopped)issue(30+load(where));
    bool closed=close();
    running=false;
    unsigned end=load(fault)?7:stopped?6:ok?5:7;
    IOLog("pong-audio: end state=%u phase=%u error=%u done=%u clean=%u\n",
          end,load(where),load(fault),load(done),closed);
    if(end==7 || load(cancel))Endpoint::offline();
    save(state,end);
}
static void dispatch(){
    unsigned s=load(state);
    if((s!=0 && s!=5 && s!=6)||!load(Endpoint::available)||load(cancel))return;
    unsigned gen;
    auto buffer=Endpoint::acquire(gen);
    if(!buffer)return;
    PCM::ring=static_cast<PongPCM *>(buffer->getBytesNoCopy());
    PCM::generation=gen;
    if(PCM::previousGeneration!=gen){
        PCM::previousGeneration=gen;
        PCM::tail=load(Endpoint::origin);
        PCM::consume(0);
    }
    // Same gate as kern.pong_dbg and the one-shot sysctl. Never wait for a
    // possibly blocked debug caller, nor hold its gate across playback.
    if(pong_pcm_take()){
        bool run=load(state)==s && !load(cancel) && environment() && PCM::pending();
        if(run){
            session=gen;
            save(command,3);save(state,1);
            save(PCM::starts,load(PCM::starts)+1);
        }
        pong_pcm_drop();
        if(run)service();
    }
    PCM::ring=nullptr;
    buffer->release();
}
static void offline(){
    Mic::online(false);
    unsigned s=load(state);
    while(s<=1&&!__atomic_compare_exchange_n(&state,&s,7u,false,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE)){}
}
}
