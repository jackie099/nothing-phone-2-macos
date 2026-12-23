// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the pads of I2C13, TFA reset and tertiary MI2S. No QUP DMA,
// interrupt, GCC vote, PMIC or peripheral firmware changes.
namespace Speaker {
enum {Ear=1, Data=48, Clock=49, Bottom=89, Sck=121, Sd0=122, Ws=123, Sd1=124};
constexpr unsigned ids[]={Ear,Data,Clock,Bottom,Sck,Sd0,Ws,Sd1};
constexpr unsigned OE=1<<9;
struct Pad {uintptr_t base; unsigned prior,out,plain;};
static Pad pads[sizeof(ids)/sizeof(*ids)];
static bool changed,accessError,busOK,identified,powering;
static Pad &pad(unsigned p) {
    for(unsigned i=0;i<sizeof(ids)/sizeof(*ids);++i)if(ids[i]==p)return pads[i];
    accessError=true;
    return pads[0];
}
static bool rd(unsigned p,unsigned off,unsigned &v) {
    auto a=pad(p).base;
    if(!a || pong_gpu_ld32(a+off,&v) || v==~0u){accessError=true;return false;}
    return true;
}
static bool wr(unsigned p,unsigned off,unsigned v) {
    auto a=pad(p).base;
    if(!a || pong_gpu_st32(a+off,v)){accessError=true;return false;}
    return true;
}
static bool config(unsigned p,unsigned value) {
    unsigned v;
    return wr(p,0,value) && rd(p,0,v) && v==value;
}
static bool reset(unsigned p,bool high) {
    unsigned v;
    return wr(p,4,high?2:0) && config(p,pad(p).plain|OE) &&
           rd(p,4,v) && (v&2)==(high?2u:0u);
}
static bool inputs(){
    for(unsigned i=0;i<sizeof(ids)/sizeof(*ids);++i){
        const unsigned p=ids[i];
        Pad &x=pads[i];
        if(!x.base)x.base=map(0xf100000+p*4096,8);
        if(!x.base||!rd(p,0,x.prior)||!rd(p,4,x.out))return false;
        unsigned fn=(x.prior>>2)&15;
        // Do not divert an active GPIO output, other mux or remote-owned pad.
        bool rst=p==Ear||p==Bottom;
        if((x.prior&~0x1bffu) || ((x.prior&0x800)&&!(x.prior&0x1000)) ||
           fn>(rst?0u:1u) || (!rst && !fn && (x.prior&OE))){
            IOLog("pong-audio: gpio%u ownership cfg=%x refused\n",p,x.prior);
            return false;
        }
        x.plain=x.prior&~0x3ffu;
    }
    changed=true;
    if(!reset(Ear,true)||!reset(Bottom,true))return false;
    IOSleep(10);
    // Open drain at <= 70 kHz. Latch low once. Only OE switches.
    for(unsigned p=Data;p<=Clock;++p)
        if(!config(p,pad(p).plain|3)||!wr(p,4,0))return false;
    return true;
}
static bool line(unsigned p,bool release) {
    return wr(p,0,pad(p).plain|3|(release?0:OE));
}
static bool level(unsigned p,bool &bit) {
    unsigned v;
    if(!rd(p,4,v))return false;
    bit=v&1;return true;
}
static bool rise(){
    if(!line(Clock,true))return false;
    for(unsigned i=0;i<50;++i){
        bool b;
        IODelay(3);
        if(!level(Clock,b))return false;
        if(b){IODelay(3);return true;}
    }
    return false;
}
static bool start(){
    bool b;
    if(!line(Data,true))return false;
    IODelay(5);
    if(!rise()||!level(Data,b)||!b||!line(Data,false))return false;
    IODelay(5);
    return line(Clock,false);
}
static bool cycle(bool out,bool &in) {
    IODelay(2);
    if(!line(Data,out))return false;
    IODelay(5);
    if(!rise()||!level(Data,in))return false;
    return line(Clock,false);
}
// Only a high SDA on the slave's ACK clock is a NAK. The master's
// deliberate NACK of the last byte in receiveByte is unrelated.
static bool nak;
static bool sendByte(unsigned value) {
    bool seen;
    for(unsigned mask=128;mask;mask>>=1)
        if(!cycle(value&mask,seen) || seen!=bool(value&mask))return false;
    if(!cycle(true,seen))return false;
    nak=seen;
    return !nak;
}
static bool receiveByte(unsigned &value,bool last){
    bool b;
    value=0;
    for(unsigned i=0;i<8;++i){
        if(!cycle(true,b))return false;
        value=(value<<1)|b;
    }
    return cycle(last,b);
}
static bool end(bool ok){
    bool b;
    bool stopClock=line(Clock,false)&&line(Data,false);
    IODelay(5);
    stopClock=rise()&&stopClock;
    bool released=line(Data,true);
    IODelay(6);
    // A clean STOP after a NAK permits a new read or a cleanup attempt.
    // Other faults latch the bus off until hardware reset.
    busOK=(ok||nak)&&stopClock&&released&&level(Data,b)&&b&&!accessError;
    return ok&&busOK;
}
constexpr unsigned Invalid=0x10000; // outside the 16-bit register range
static bool readReg(unsigned reg,unsigned &value){
    unsigned hi=0,lo=0;
    value=Invalid;
    nak=false;
    if(!busOK||!end(start()&&sendByte(0x6a)&&sendByte(reg)&&start()&&sendByte(0x6b)&&
                     receiveByte(hi,false)&&receiveByte(lo,true))){
        IOLog("pong-audio: TFA read failed reg=%x nak=%u busOK=%u\n",reg,nak,busOK);
        return false;
    }
    value=(hi<<8)|lo;return true;
}
constexpr unsigned Pwdn=1, Ampe=8, Dca=16, PowerMask=Pwdn|Ampe|Dca;
struct Change {
    unsigned reg,mask,old,next;
    bool matches(unsigned seen,bool ok) const {
        if(ok && !((seen^next)&mask))return true;
        IOLog("pong-audio: TFA readback failed reg=%x mask=%x old=%x next=%x seen=%x valid=%u nak=%u busOK=%u\n",
              reg,mask,old,next,seen,ok,nak,busOK);
        return false;
    }
    bool verify(unsigned &seen) const {
        bool ok=readReg(reg,seen);
        return matches(seen,ok);
    }
};
static Change power,source,sink;
static unsigned controlBase;
static bool program(Change &c,unsigned reg,unsigned mask,unsigned value){
    if(!identified||(value&~mask))return false;
    // Whitelist the registers whose writable fields are used below.
    if(reg>4&&reg!=0x20&&reg!=0x21&&reg!=0x22&&reg!=0x23&&reg!=0x26)return false;
    if(reg==3)return false;
    if(!readReg(reg,c.old))return false;
    c.reg=reg;
    c.mask=mask;
    c.next=(c.old&~mask)|value;
    if(reg==0){
        if(c.next&(Dca|2))return false; // no boost, no soft reset
        // Do not echo damaged non-power fields, even during teardown.
        if(!powering)controlBase=c.old&~PowerMask;
        if((c.old&~PowerMask)!=controlBase){
            IOLog("pong-audio: TFA control drift old=%x base=%x\n",c.old,controlBase);
            return false;
        }
        unsigned prior=c.old&PowerMask;
        // AMPE may rise between the last sample and this RMW. In that
        // case the tone request is already satisfied and no write occurs.
        bool safe=value==Ampe ? (prior==0 || prior==Ampe) : prior==Pwdn;
        if(mask==PowerMask && value!=Pwdn && (!safe||aborting())){
            IOLog("pong-audio: TFA transition refused old=%x next=%x\n",c.old,c.next);
            return false;
        }
    }
    // Even a stale PWDN=1 read during teardown must not elide shutdown.
    bool shutdown=powering&&reg==0&&mask==PowerMask&&value==Pwdn;
    if((shutdown||c.next!=c.old)&&
       !end(start()&&sendByte(0x6a)&&sendByte(reg)&&sendByte(c.next>>8)&&sendByte(c.next))){
        IOLog("pong-audio: TFA write failed reg=%x old=%x next=%x nak=%u busOK=%u\n",
              reg,c.old,c.next,nak,busOK);
        return false;
    }
    return true;
}
static bool update(unsigned reg,unsigned mask,unsigned value){
    Change c;
    unsigned seen;
    return program(c,reg,mask,value)&&c.verify(seen);
}
static bool setup(bool silent){
    if(!inputs()||!reset(Bottom,false))return false;
    IOSleep(10);
    busOK=true;
    unsigned rev=0;
    if(!readReg(3,rev)||rev!=0x0b73){
        IOLog("pong-audio: TFA35 revision check failed rev=%x\n",rev);return false;
    }
    identified=true;
    // Only ordinary volatile controls. Keep AMPE=0, PWDN=1, DCA=0.
    // No hidden-register unlock, MTP, overcurrent or boost settings.
    // INPLEV attenuated. Stereo I2S, no sense transmitters, bottom slot 1.
    // Keep TDME for clocks but disconnect both audio sinks before a
    // silent wake, even if B0 subsequently asserts AMPE itself.
    unsigned seen;
    if(!update(0,0x19,1)||!update(4,0x100,0)||!update(2,0x1f,0x18)||
       !update(0x20,1,0)||!update(0x20,0xf01e,0x2002)||
       !update(0x21,0x1f0,0x1f0)||!update(0x22,0x7c,0x7c)||
       !program(sink,0x23,0x1b,silent?0:1)||!sink.verify(seen)||
       !update(0x26,15,1)||!update(0x20,1,1)||
       !update(1,7,0))return false; // input 0, defer MANSCONF until BCLK
    for(unsigned p=Sck;p<=Sd1;++p)if(!config(p,pad(p).plain|0xc4))return false;
    IOLog("pong-audio: TFA35 B0 slot=1 boost=off muted sink=%u\n",!silent);
    return true;
}
// B0 I2C v16, tfa9873_tfafieldnames_B0.h. The 9873 has no local
// CoolFlux startup handshake. MANSCONF releases the source-settings wait.
constexpr unsigned Alarm=0x20, Clks=0x40, NoClk=0x100, TdmErr=0x400;
constexpr unsigned Plls=0x40, LutErr=0x100, OutOfRange=0x1000,
                   Switching=0x6000, Arefs=0x8000;
struct Sample {
    unsigned ctl=Invalid,src=Invalid,a=Invalid,b=Invalid,flags=Invalid,state=Invalid;
    unsigned tdm=Invalid;
    unsigned manager() const {return state==Invalid?Invalid:(state>>3)&15;}
    void log(const char *phase) const {
        IOLog("pong-audio: TFA %s ctl=%x src=%x s10=%x s11=%x s13=%x s14=%x MANSTATE=%u tdm23=%x\n",
              phase,ctl,src,a,b,flags,state,manager(),tdm);
    }
    bool read(bool waking){
        // AMPE is a request, SWS/AMPS are status. Collect the B0 status
        // words even on a 4200 -> 4208 readback. Never accept boost.
        if(!readReg(0,ctl))return power.matches(ctl,false);
        if(!readReg(0x10,a)||!readReg(0x11,b))return false;
        save(clockWord,(a<<16)|b);
        if(!readReg(0x13,flags)||!readReg(0x14,state))return false;
        if((a&Alarm)||b==0xffff||flags==0xffff||state==0xffff||
           (ctl&~PowerMask)!=controlBase)return false;
        unsigned p=ctl&PowerMask;
        if(!(waking && (p==Pwdn || p==Ampe)) && !power.matches(ctl,true))return false;
        return source.verify(src)&&sink.verify(tdm);
    }
    bool locked() const {
        // NOCLK is sticky and cleared by the read. Demand a fresh clear
        // sample after any pre-roll latch. MANWAIT1 must be clear.
        unsigned m=manager();
        return !(ctl&Pwdn) && !(flags&0x5000) && // neither MANWAIT1 nor MANMUTE
               (m==6||m==7||m==9) &&
               (a&(Clks|TdmErr|NoClk))==Clks &&
               (b&(Arefs|Plls|LutErr|OutOfRange))==(Arefs|Plls);
    }
    bool operating() const {return (ctl&Ampe) && manager()==9 && (flags&0x8000);}
    bool quiet() const {return !(ctl&Ampe) && !(b&Switching);}
};
static bool preroll(uint64_t until){
    if(ms()>=until || !poll() || !playbackOK())return false;
    // Service the same four-deep window while doing I2C. No tone here,
    // even if every check passes on the next sample.
    unsigned last=load(done);
    while(submitted<Lead && submitted-last<Window)
        if(!writePeriod(until))return false;
    return load(done)<Lead && ms()<until;
}
constexpr unsigned EnableMs=(Lead-1)*PeriodMs;
static bool settle(bool silent,uint64_t began){
    uint64_t until=began+EnableMs;
    bool waking=true;
    unsigned quiet=0,engaged=0;
    Sample s;
    for(unsigned i=0;i<16 && preroll(until);++i){
        IOSleep(2);
        if(!preroll(until))break;
        s=Sample{};
        uint64_t start=ms();
        bool valid=s.read(waking);
        uint64_t now=ms();
        IOLog("pong-audio: TFA sample i=%u ms=%u read_ms=%u ctl=%x s11=%x MANSTATE=%u\n",
              i,unsigned(now-began),unsigned(now-start),s.ctl,s.b,s.manager());
        if(now>=until)break;
        if(!valid){
            s.log("sample failed");
            if(!waking||!nak||!busOK||(s.a&Alarm)||(s.b&Switching)||
               (s.ctl!=Invalid && s.ctl!=controlBase && s.ctl!=(controlBase|Pwdn)))return false;
            quiet=engaged=0;
            continue; // clean read NAK during zero pre-roll only
        }
        if(silent && (s.ctl&Ampe)){
            // Probus mute_stream: clear AMPE once. Both TDM sinks are
            // disabled. Require independent evidence of shutdown below.
            s.log("wake mute");
            if(!preroll(until)||!update(0,Ampe|Dca,0))return false;
            waking=false;
            quiet=0;
            continue;
        }
        if(!i || i==7)s.log("wake");
        if(!(s.ctl&Ampe) && (s.b&Switching) && !(silent&&!waking)){
            s.log("unexpected switching");
            return false;
        }
        bool locked=s.locked();
        quiet=locked&&s.quiet()?quiet+1:0;
        // main 2026-12-22: B0 keeps SWS/AMPS clear while the zero pre-roll is idle (live merge3b:
        // ctl 4208, MANSTATE 9, s13 810f, s11 8044 for 13 samples). Accept locked+operating here and
        // log whether switching appears once tone samples flow (stream checks still require operating).
        engaged=locked&&s.operating()?engaged+1:0;
        if((silent && quiet==2)||(!silent && engaged==2)){
            s.log(silent?"locked muted":"engaged");
            return preroll(until);
        }
        if(!silent && quiet==2){
            // No early AMPE. Request it only after stable muted clocks.
            s.log("locked");
            if(!preroll(until)||!program(power,0,PowerMask,Ampe))return false;
            waking=false;
        }
    }
    s.log("last");
    IOLog("pong-audio: TFA settle stopped silent=%u done=%u ms=%u budget_ms=%u\n",
          silent,load(done),unsigned(ms()-began),EnableMs);
    return false;
}
static bool enable(bool silent){
    // PRM, both graph starts and at least one completed 40 ms zero
    // period precede this call. Share one budget across both transitions.
    uint64_t began=ms(),until=began+EnableMs;
    if(!preroll(until))return false;
    powering=true;
    // tfa_dev_set_state(INIT_CF), then the Probus OPERATING path.
    // One write per edge. Poll readback, never replay an uncertain write.
    unsigned seen;
    if(!program(source,1,7,4)||!source.verify(seen)||!sink.verify(seen)||!preroll(until)||
       !program(power,0,PowerMask,0)||!settle(silent,began))return false;
    // From here require the exact selected state, including AMPE.
    if(!silent)power.next|=Ampe;
    IOLog("pong-audio: TFA clocks locked\n");
    return true;
}
static bool status(bool silent,unsigned &v){
    Sample s;
    bool ok=s.read(false)&&s.locked()&&(silent?s.quiet():s.operating());
    s.log(ok?"stream":"stream failed");
    v=s.b;
    return ok;
}
static bool mute(){
    if(!changed)return true;
    // Hardware reset remains available even with a stuck I2C bus.
    bool graceful=true;
    if(powering){
        graceful=update(0,0x18,0)&&update(0,0x19,1);
        if(graceful){
            graceful=false;
            for(unsigned i=0;i<20;++i){
                unsigned v,m;
                if(!readReg(0x11,v)||!readReg(0x14,m))break;
                if(!(v&Switching)&&((m>>3)&15)<4){graceful=true;break;}
                if(i==19)IOLog("pong-audio: TFA mute timeout s11=%x s14=%x\n",v,m);
                IOSleep(2);
            }
        }
    }
    bool held=reset(Bottom,true);
    bool top=reset(Ear,true);
    IOLog("pong-audio: mute graceful=%u reset=%u\n",graceful,held&&top);
    return graceful&&held&&top;
}
static bool restore(){
    if(!changed)return true;
    bool ok=true;
    for(unsigned p:ids) {
        if(p==Ear||p==Bottom)continue; // both held in reset until reboot
        auto &x=pad(p);
        if(p==Clock||p==Data) {
            if(!line(p,true)||!wr(p,4,x.out&2))ok=false;
        }
        if(!config(p,x.prior))ok=false;
    }
    return ok&&!accessError;
}
}
