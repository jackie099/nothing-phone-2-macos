// SPDX-License-Identifier: BSD-2-Clause-Patent
// In Audio, only the GLINK worker consumes samples. put, samples and all
// other mapped bytes can be changed by the client at any time. No mapped
// value supplies an address, a DMA descriptor or a hardware setting.
namespace PCM {
static PongPCM *ring;
static unsigned generation,tail,previousGeneration,starts,under,queued,inputPeak,volume,muted,over,callbacks,put;
static unsigned switched;
static constexpr unsigned CapDivisor=4;
static constexpr int Cap=int((1ll<<31)/CapDivisor);
static int32_t previous;
static unsigned ramp;
static int64_t dc;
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
// Forget digital silence without powering a graph. Keep the beginning of
// short alerts, even when StartIO and StopIO both precede worker dispatch.
static bool pending(){
    stats();
    if(!live())return false;
    unsigned n=availableFrames();
    if(n>PongFrames)return live()?bad():false;
    unsigned i=0;
    while(i<n){
        int32_t v=PCM_GET(ring->mono[(tail+i)&(PongFrames-1)]);
        if(v>32768||v< -32768)break;
        ++i;
    }
    if(i)consume(i);
    save(queued,n-i);
    return i<n;
}
// Generate 40 ms of right-slot Q31. Copy into the next free DMA slot
// only, split at 16K page boundaries. DMA slots and pages are 64B aligned.
static bool fill(unsigned slot,bool &signal,unsigned &blockPeak){
    unsigned n=availableFrames();
    if(n>PongFrames)return live()?issue(50):false;
    stats();save(queued,n);
    bool draining=!load(Endpoint::playing);
    unsigned count=n<Frames?n:Frames;
    // Absorb slow clock drift in the steady state, at most one frame
    // per period, by interpolating across the entire block.
    if(load(Endpoint::playing) && n>=Frames){
        if(n>Frames*7)count=Frames+1;
        else if(n<Frames*2)count=Frames-1;
    }
    if(n<Frames && load(Endpoint::playing))save(under,load(under)+1);
    unsigned base=(slot%MappedPeriods)*Period,max=0,input=0;
    int32_t last=previous;
    signal=false;
    for(unsigned i=0;i<Frames;++i){
        unsigned offset=base+i*8,within=offset%Dma::CpuPage;
        auto page=(int32_t *)Dma::held[1+offset/Dma::CpuPage]->getBytesNoCopy();
        int32_t v=0;
        if(n>=Frames || i<count){
            unsigned pos=n>=Frames?i*count:i*Frames;
            unsigned j=pos/Frames,f=pos%Frames;
            int64_t a=PCM_GET(ring->mono[(tail+j)&(PongFrames-1)]);
            if(f && j+1<count){
                int64_t b=PCM_GET(ring->mono[(tail+j+1)&(PongFrames-1)]);
                a+=(b-a)*f/Frames;
            }
            if(a>32768||a< -32768)signal=true;
            unsigned magnitude=unsigned(a<0?-a:a);
            if(magnitude>input)input=magnitude;
            // Block DC and ramp the initial 20 ms. Last line of defense:
            // enforce the cap even with a malformed writer. 1/4 of full
            // scale without boost is about 1 V peak, under 0.1 W here.
            dc+=(a-dc)/384;
            int64_t y=(a-dc)/int(CapDivisor);
            if(ramp<960)y=y*(++ramp)/960;
            if(draining && n-i<=480)y=y*(n-i-1)/480;
            v=y>Cap?Cap:y< -Cap?-Cap:int32_t(y);
            last=v;
        }else{
            unsigned missing=i-count;
            if(missing<240)v=int32_t(int64_t(last)*(239-missing)/240);
            dc=0;ramp=0;
        }
        page[within/4]=0;
        page[within/4+1]=v;
        unsigned abs=v<0?-v:v;
        if(abs>max)max=abs;
        previous=v;
        if((within&63)==56){
            uintptr_t line=(uintptr_t)page+(within&~63u);
            __asm__ volatile("dc cvac,%0"::"r"(line):"memory");
        }
    }
    __asm__ volatile("dsb sy":::"memory");
    consume(count);
    if(input>load(inputPeak))save(inputPeak,input);
    blockPeak=max;
    return true;
}
static bool play(){
    save(where,11);save(state,3);
    progress=ms();
    previous=0;ramp=0;dc=0;
    bool enabled=false;
    unsigned lastSignal=0,checkAt=0,missed=0;
    save(switched,0);
    while(true){
        const Look look;
        if(!poll()||!playbackOK())return false;
        unsigned last=load(done);
        if(!enabled && last){
            if(!Speaker::enable(false))return aborting()?false:issue(22);
            enabled=true;
            checkAt=submitted+2;
            IOLog("pong-audio: PCM engaged zeros=%u cap=1/%u\n",submitted,CapDivisor);
            continue;
        }
        if(enabled && (last>=checkAt || (!missed && !load(switched) && loudDone>=2))){
            unsigned v=0;
            if(!Speaker::status(false,v))return issue(23);
            save(ampWord,v);
            // As for the tone, wait for two completed signal blocks.
            // Queued audio can be four periods ahead of the device.
            bool active=(v&Speaker::Switching)==Speaker::Switching;
            IOLog("pong-audio: PCM done=%u written=%u peak=%u last=%u loud=%u switched=%u\n",
                  last,submitted,load(peak),lastDonePeak,loudDone,active);
            if(active)save(switched,1);
            if(loudDone>=2 && !active){
                if(++missed>=4)return issue(24);
                checkAt=last+2;
            }else{
                missed=0;
                checkAt=last+25;
            }
            continue;
        }
        while(submitted-last<Window){
            unsigned blockPeak=0;
            if(!enabled && submitted>=Lead)break;
            if(enabled){
                bool signal;
                if(!PCM::fill(submitted,signal,blockPeak))return false;
                if(signal)lastSignal=submitted;
                // More than three seconds of submitted silence including
                // a full window of queued zeros before the graceful mute.
                else if(submitted-lastSignal>=80)return Dma::healthy();
            }
            if(!writePeriod(ms()+35,blockPeak))return false;
            if(submitted>=0x3fffffffu)return issue(51);
        }
        if(!batteryTick())return issue(52);
        // Per-completion stall guard is independent of this rolling bound.
        deadline=ms()+1000;
        // The DSP rings when it is through with a period, every 40 ms, and four of them are under way. The limit is for everything
        // that does not ring, and for a client that stops or goes away.
        look.rest(2,Mic::waiting?2:Mic::hot()?10:20);
    }
}
}
