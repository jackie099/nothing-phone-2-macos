// SPDX-License-Identifier: BSD-2-Clause-Patent
// In Audio, only the GLINK worker consumes samples. put, samples and all
// other mapped bytes can be changed by the client at any time. No mapped
// value supplies an address, a DMA descriptor or a hardware setting.
namespace PCM {
static PongPCM *ring;
static unsigned generation,tail,previousGeneration,starts,begun,under,queued,inputPeak,volume,muted,over,callbacks,put;
static unsigned switched;
static int behind;
static constexpr unsigned CapDivisor=4;
static constexpr int Cap=int((1ll<<31)/CapDivisor);
static constexpr int Quiet=32768;      // below it nothing is heard: 1/65536 of full scale
static constexpr unsigned Fade=96;     // 2 ms after a hole, so that what follows does not begin with a step
struct Track {int64_t dc;int32_t last;};
static Track track[2];                 // slot 0 the ear, slot 1 the bottom
static unsigned ramp,slackUs;
static bool ranOut,inStep;             // the ring had less than a slice; what is played has its place on macOS's clock
static int width;                      // of the stereo picture: Fade the ear is left, -Fade it is right, 0 both play both sides
static bool attached(){
    return load(Endpoint::epoch)==generation && load(Endpoint::clients);
}
static bool live(){
    return attached() && load(Endpoint::awake);
}
static unsigned availableFrames(){
    unsigned end=load(Endpoint::playing)?PCM_GET(ring->put):load(Endpoint::stopAt);
    return end-tail;
}
static void consume(unsigned n){
    tail+=n;
    PCM_SET(ring->take,tail);
}
static void stats(){
    save(put,PCM_GET(ring->put));
    save(volume,PCM_GET(ring->levelMilli));save(muted,PCM_GET(ring->muted));
    save(over,PCM_GET(ring->overruns));save(callbacks,PCM_GET(ring->callbacks));
}
static bool bad(){
    issue(50);Endpoint::offline();save(state,7);
    return false;
}
static bool heard(int32_t v){return v>Quiet||v< -Quiet;}
static unsigned silence(unsigned most){       // frames at the tail in which there is nothing
    unsigned i=0;
    for(;i<most;++i){
        const unsigned at=(tail+i)&(PongFrames-1);
        if(heard(PCM_GET(ring->mono[at]))||heard(PCM_GET(ring->side[at])))break;
    }
    return i;
}
// Forget digital silence without powering a graph. Keep the beginning of
// short alerts, even when StartIO and StopIO both precede worker dispatch.
// A plug-in that waits for the amplifiers gets them with its start.
static bool pending(){
    stats();
    if(!live())return false;
    unsigned n=availableFrames();
    if(n>PongFrames)return live()?bad():false;
    const unsigned i=silence(n);
    if(i)consume(i);
    save(queued,n-i);
    return i<n || (PCM_GET(ring->timed) && load(Endpoint::playing) && load(Endpoint::starts)!=begun);
}
// By how many frames the next one of the ring comes too late (or, below zero, too early) in a slice that begins to sound at `at`.
static bool lateness(int64_t at,int &late){
    uint32_t frame;
    uint64_t time,ns=0;
    if(!pongGetMark(ring,&frame,&time))return false;
    absolutetime_to_nanoseconds(time,&ns);
    const int64_t due=int64_t(ns/1000)+(int64_t(int32_t(tail-frame))+PongLatency)*1000/48+slackUs;
    const int64_t d=at-due;
    if(d>1500000||d< -1500000)return false;
    late=int(d*48/1000);
    return true;
}
static int64_t blend(const int32_t *from,unsigned i,unsigned count,unsigned frames,unsigned n){
    // One period can take a few frames more or fewer than it plays: between the first and the last of them.
    const unsigned pos=i*count,j=pos/frames,f=pos%frames;
    int64_t a=PCM_GET(from[(tail+j)&(PongFrames-1)]);
    if(f && j+1<n){
        int64_t b=PCM_GET(from[(tail+j+1)&(PongFrames-1)]);
        a+=(b-a)*f/frames;
    }
    return a;
}
static int32_t level(Track &t,int64_t v,int64_t gain,int64_t of){
    // Block DC. Last line of defense: enforce the cap even with a
    // malformed writer. 1/4 of full scale without boost is about 1 V
    // peak, under 0.1 W here.
    t.dc+=(v-t.dc)/384;
    const int64_t y=(v-t.dc)/int(CapDivisor)*gain/of;
    return t.last=y>Cap?Cap:y< -Cap?-Cap:int32_t(y);
}
// Generate one slice of Q31, slot 0 for the ear and slot 1 for the bottom.
// Copy into the next free DMA slot only, split at 16K page boundaries. DMA
// slots and pages are 64B aligned.
static bool fill(unsigned slot,bool &signal,unsigned &blockPeak,unsigned &bottomPeak){
    unsigned n=availableFrames();
    if(n>PongFrames)return live()?issue(50):false;
    stats();save(queued,n);
    const bool playing=load(Endpoint::playing),timed=playing && PCM_GET(ring->timed);
    unsigned count=SliceFrames,hold=0;
    bool expected=playing;             // of the ring to have a slice ready
    int late=0;
    if(timed && !lateness(sliceBegins(slot),late))expected=false;   // macOS has just begun: only what the last sound left
    else if(timed){
        // After a hole the next frames tell what it was. Too late: the writer needs more time, and gets it from here on. On time or
        // early: macOS had left something out.
        if(ranOut && n){
            if(late>0){slackUs=least(slackUs+unsigned(late)*1000/48,150000);late=0;}
            ranOut=false;
        }
        // Holes and silence take all of the difference at once. Sound itself takes 4 frames in 960, which nobody hears.
        if(late>0){
            const unsigned skip=silence(least(unsigned(late),n));
            consume(skip);n-=skip;late-=int(skip);
        }
        if(late<(inStep?-240:0))hold=least(unsigned(-late),SliceFrames);
        else if(late< -24)count-=4;
        else if(late>24)count+=4;
        if(slackUs)slackUs-=least(slackUs,20);
        if(n)inStep=hold<SliceFrames;
    }else if(playing && n>=SliceFrames){
        // Without a mark: absorb slow clock drift, at most one frame per slice.
        if(n>Frames*7)++count;
        else if(n<Frames*2)--count;
    }
    __atomic_store_n(&behind,late,__ATOMIC_RELAXED);
    const unsigned frames=SliceFrames-hold;
    if(hold)count=frames;
    const bool enough=n>=count;
    if(!enough){
        if(expected){
            save(under,load(under)+1);
            ranOut=true;inStep=false;
        }
        count=n;
    }
    const unsigned turn=load(speakerTurn),base=(slot%Slices)*SliceBytes;
    const int goal=!Speaker::both?0:turn==270?int(Fade):turn==90?-int(Fade):0;
    unsigned max=0,low=0,input=0;
    signal=false;
    for(unsigned i=0;i<SliceFrames;++i){
        unsigned offset=base+i*8,within=offset%Dma::CpuPage;
        auto page=(int32_t *)Dma::held[1+offset/Dma::CpuPage]->getBytesNoCopy();
        int32_t v[2]={0,0};
        width+=(goal>width)-(goal<width);
        if(i>=hold && (enough || i-hold<count)){
            const unsigned k=i-hold;
            const int64_t mono=blend(ring->mono,k,count,enough?frames:count,n),side=blend(ring->side,k,count,enough?frames:count,n);
            if(heard(int32_t(mono))||heard(int32_t(side)))signal=true;
            unsigned magnitude=unsigned(mono<0?-mono:mono);
            if(magnitude>input)input=magnitude;
            int64_t gain=ramp<Fade?++ramp:Fade,of=Fade;
            if(!playing && n-k<=480)gain*=n-k-1,of*=480;           // the end of what is left
            v[0]=level(track[0],mono+side*width/int(Fade),gain,of);
            v[1]=level(track[1],mono-side*width/int(Fade),gain,of);
        }else{
            const unsigned missing=i<hold?i:i-hold-count;
            for(unsigned c=0;c<2;++c){
                if(missing<240)v[c]=int32_t(int64_t(track[c].last)*(239-missing)/240);
                if(missing>=239)track[c].last=0;
                else if(i+1==SliceFrames)track[c].last=v[c];
                track[c].dc=0;
            }
            ramp=0;
        }
        if(!Speaker::both)v[0]=0;
        page[within/4]=v[0];
        page[within/4+1]=v[1];
        for(unsigned c=0;c<2;++c){
            unsigned abs=v[c]<0?-v[c]:v[c];
            if(abs>max)max=abs;
            if(c && abs>low)low=abs;
        }
        if((within&63)==56){
            uintptr_t line=(uintptr_t)page+(within&~63u);
            __asm__ volatile("dc cvac,%0"::"r"(line):"memory");
        }
    }
    __asm__ volatile("dsb sy":::"memory");
    consume(count);
    if(input>load(inputPeak))save(inputPeak,input);
    blockPeak=max;bottomPeak=low;
    return true;
}
static bool run(){
    save(where,11);save(state,3);
    progress=ms();
    track[0]=track[1]=Track{};
    ramp=slackUs=0;width=0;ranOut=inStep=false;
    bool enabled=false,told=false;
    unsigned lastSignal=0,checkAt=0,missed=0;
    save(switched,0);
    while(true){
        const Look look;
        if(!poll()||!playbackOK())return false;
        unsigned last=load(done);
        if(!enabled && last){
            if(!Speaker::enable(false))return aborting()?false:issue(22);
            enabled=true;
            checkAt=submitted+Loud;
            lastSignal=submitted;
            PCM_SET(ring->engaged,1);
            IOLog("pong-audio: PCM engaged zeros=%u cap=1/%u\n",submitted,CapDivisor);
            continue;
        }
        if(enabled && (last>=checkAt || (!missed && !load(switched) && loudDone>=Loud))){
            unsigned v=0;
            if(!Speaker::status(false,v))return issue(23);
            if(!Speaker::statusOfEar())return issue(23);
            save(ampWord,v);
            // As for the tone, wait for completed signal blocks.
            // Queued audio can be four periods ahead of the device.
            bool active=(v&Speaker::Switching)==Speaker::Switching;
            if(active && !told){
                told=true;
                IOLog("pong-audio: PCM switching done=%u written=%u peak=%u\n",last,submitted,load(peak));
            }
            if(active)save(switched,1);
            if(loudDone>=Loud && !active){
                IOLog("pong-audio: PCM not switching done=%u last=%u loud=%u\n",last,lastDonePeak,loudDone);
                if(++missed>=4)return issue(24);
                checkAt=last+Loud;
            }else{
                missed=0;
                checkAt=last+1000/SliceMs;
            }
            continue;
        }
        if(enabled && (last==submitted || sliceBegins(submitted)<us())){
            // This thread was away for longer than what was under way: a hole, and a new beginning of the time line.
            save(under,load(under)+1);
            starved(submitted);
        }
        while(submitted-last<Window){
            unsigned blockPeak=0,bottomPeak=0;
            if(!enabled && submitted>=SliceLead)break;
            if(enabled){
                bool signal;
                if(!PCM::fill(submitted,signal,blockPeak,bottomPeak))return false;
                if(signal)lastSignal=submitted;
                // Seconds of submitted silence including a full window of
                // queued zeros before the graceful mute: 3 after the last
                // sound, 12 while macOS keeps the device running.
                else if(submitted-lastSignal>=(load(Endpoint::playing)?12000u:3200u)/SliceMs)return Dma::healthy();
            }
            if(!writePeriod(ms()+35,blockPeak,bottomPeak))return false;
            if(submitted>=0x3fffffffu)return issue(51);
        }
        if(!batteryTick())return issue(52);
        // Per-completion stall guard is independent of this rolling bound.
        deadline=ms()+1000;
        // The DSP rings when it is through with a period, and four of them are under way. The limit is for everything
        // that does not ring, and for a client that stops or goes away.
        look.rest(2,Mic::waiting?2:Mic::hot()?10:20);
    }
}
static bool play(){
    begun=load(Endpoint::starts);
    const bool ok=run();
    PCM_SET(ring->engaged,0);
    return ok;
}
}
