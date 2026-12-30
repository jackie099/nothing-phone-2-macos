// SPDX-License-Identifier: BSD-2-Clause-Patent
// Only the pads of I2C13, TFA reset and tertiary MI2S. No QUP DMA,
// interrupt, GCC vote, PMIC or peripheral firmware changes.
// Two amplifiers, as the maker's list has them: the bottom loudspeaker at 0x35 takes slot 1 and always plays; the earpiece at 0x34
// takes slot 0 and joins it in PCM. An earpiece that does not answer or stops is held in reset, and the bottom plays both sides.
namespace Speaker {
enum {Ear=1, Data=48, Clock=49, Bottom=89, Sck=121, Sd0=122, Ws=123, Sd1=124};
constexpr unsigned ids[]={Ear,Data,Clock,Bottom,Sck,Sd0,Ws,Sd1};
constexpr unsigned OE=1<<9;
struct Pad {uintptr_t base; unsigned prior,out,plain;};
static Pad pads[sizeof(ids)/sizeof(*ids)];
static bool changed,accessError,busOK;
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
// IODelay sleeps at least 18 us, with two thread switches. The bus needs 1 to 5, at the 100 kHz of its standard mode at most.
static void pause(unsigned us){
#ifdef PONG_MODEL
    IODelay(us);
#else
    uint64_t span;
    nanoseconds_to_absolutetime(us*1000ull,&span);
    for(const uint64_t from=mach_absolute_time();mach_absolute_time()-from<=span;);
#endif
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
    for(unsigned i=0;i<150;++i){
        bool b;
        pause(1);
        if(!level(Clock,b))return false;
        if(b){pause(4);return true;}
    }
    return false;
}
static bool start(){
    bool b;
    if(!line(Data,true))return false;
    pause(5);
    if(!rise()||!level(Data,b)||!b||!line(Data,false))return false;
    pause(5);
    return line(Clock,false);
}
static bool cycle(bool out,bool &in) {
    pause(1);
    if(!line(Data,out))return false;
    pause(4);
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
    pause(5);
    stopClock=rise()&&stopClock;
    bool released=line(Data,true);
    pause(6);
    // A clean STOP after a NAK permits a new read or a cleanup attempt.
    // Other faults latch the bus off until hardware reset.
    busOK=(ok||nak)&&stopClock&&released&&level(Data,b)&&b&&!accessError;
    return ok&&busOK;
}
constexpr unsigned Invalid=0x10000; // outside the 16-bit register range
constexpr unsigned Pwdn=1, Ampe=8, Dca=16, PowerMask=Pwdn|Ampe|Dca;
struct Change {
    unsigned reg,mask,old,next;
    bool matches(unsigned seen,bool ok) const;
    bool verify(unsigned &seen) const;
};
struct Amp {
    const char *name;
    unsigned address,slot,reset;
    bool identified=false,powering=false;
    Change power={},source={},sink={};
    unsigned controlBase=0;
};
static Amp bottom={"bottom",0x6a,1,Bottom},ear={"ear",0x68,0,Ear},*amp=&bottom; // amp: the one that is being talked to
static bool both; // the ear plays too
static bool readReg(unsigned reg,unsigned &value){
    unsigned hi=0,lo=0;
    value=Invalid;
    nak=false;
    if(!busOK||!end(start()&&sendByte(amp->address)&&sendByte(reg)&&start()&&sendByte(amp->address|1)&&
                     receiveByte(hi,false)&&receiveByte(lo,true))){
        IOLog("pong-audio: %s TFA read failed reg=%x nak=%u busOK=%u\n",amp->name,reg,nak,busOK);
        return false;
    }
    value=(hi<<8)|lo;return true;
}
bool Change::matches(unsigned seen,bool ok) const {
    if(ok && !((seen^next)&mask))return true;
    IOLog("pong-audio: %s TFA readback failed reg=%x mask=%x old=%x next=%x seen=%x valid=%u nak=%u busOK=%u\n",
          amp->name,reg,mask,old,next,seen,ok,nak,busOK);
    return false;
}
bool Change::verify(unsigned &seen) const {
    bool ok=readReg(reg,seen);
    return matches(seen,ok);
}
static bool program(Change &c,unsigned reg,unsigned mask,unsigned value){
    if(!amp->identified||(value&~mask))return false;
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
        if(!amp->powering)amp->controlBase=c.old&~PowerMask;
        if((c.old&~PowerMask)!=amp->controlBase){
            IOLog("pong-audio: TFA control drift old=%x base=%x\n",c.old,amp->controlBase);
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
    bool shutdown=amp->powering&&reg==0&&mask==PowerMask&&value==Pwdn;
    if((shutdown||c.next!=c.old)&&
       !end(start()&&sendByte(amp->address)&&sendByte(reg)&&sendByte(c.next>>8)&&sendByte(c.next))){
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
static void fresh(){
    changed=accessError=busOK=both=false;
    bottom.identified=bottom.powering=ear.identified=ear.powering=false;
    amp=&bottom;
}
// The bottom plays on by itself. False when the bus or a pad is the reason: then nothing can be trusted.
static bool alone(const char *why){
    IOLog("pong-audio: TFA ear %s, the bottom plays both sides\n",why);
    both=ear.powering=false;
    amp=&bottom;
    return reset(Ear,true)&&busOK&&!accessError;
}
static bool configure(bool silent){
    unsigned rev=0;
    if(!readReg(3,rev)||rev!=0x0b73){
        IOLog("pong-audio: %s TFA revision check failed rev=%x\n",amp->name,rev);return false;
    }
    amp->identified=true;
    // Only ordinary volatile controls. Keep AMPE=0, PWDN=1, DCA=0.
    // No hidden-register unlock, MTP, overcurrent or boost settings.
    // INPLEV attenuated. Stereo I2S, no sense transmitters, each its slot.
    // Keep TDME for clocks but disconnect both audio sinks before a
    // silent wake, even if B0 subsequently asserts AMPE itself.
    unsigned seen;
    if(!update(0,0x19,1)||!update(4,0x100,0)||!update(2,0x1f,0x18)||
       !update(0x20,1,0)||!update(0x20,0xf01e,0x2002)||
       !update(0x21,0x1f0,0x1f0)||!update(0x22,0x7c,0x7c)||
       !program(amp->sink,0x23,0x1b,silent?0:1)||!amp->sink.verify(seen)||
       !update(0x26,15,amp->slot)||!update(0x20,1,1)||
       !update(1,7,0))return false; // input 0, defer MANSCONF until BCLK
    return true;
}
static bool setup(bool silent){
    const bool pair=continuous();
    if(!inputs()||!reset(Bottom,false)||(pair&&!reset(Ear,false)))return false;
    IOSleep(10);
    busOK=true;
    if(!configure(silent))return false;
    if(pair){
        amp=&ear;both=configure(silent);amp=&bottom;
        if(!both&&!alone("does not answer"))return false;
    }
    for(unsigned p=Sck;p<=Sd1;++p)if(!config(p,pad(p).plain|0xc4))return false;
    IOLog("pong-audio: TFA B0 boost=off muted sink=%u ear=%u\n",!silent,both);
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
        IOLog("pong-audio: %s TFA %s ctl=%x src=%x s10=%x s11=%x s13=%x s14=%x MANSTATE=%u tdm23=%x\n",
              amp->name,phase,ctl,src,a,b,flags,state,manager(),tdm);
    }
    bool read(bool waking){
        // AMPE is a request, SWS/AMPS are status. Collect the B0 status
        // words even on a 4200 -> 4208 readback. Never accept boost.
        if(!readReg(0,ctl))return amp->power.matches(ctl,false);
        if(!readReg(0x10,a)||!readReg(0x11,b))return false;
        save(clockWord,(a<<16)|b);
        if(!readReg(0x13,flags)||!readReg(0x14,state))return false;
        if((a&Alarm)||b==0xffff||flags==0xffff||state==0xffff||
           (ctl&~PowerMask)!=amp->controlBase)return false;
        unsigned p=ctl&PowerMask;
        if(!(waking && (p==Pwdn || p==Ampe)) && !amp->power.matches(ctl,true))return false;
        return amp->source.verify(src)&&amp->sink.verify(tdm);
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
    while(submitted<lead() && submitted-last<Window)
        if(!writePeriod(until))return false;
    return load(done)<lead() && ms()<until;
}
static unsigned enableMs(){return (lead()-1)*periodMs();}
static bool settle(bool silent,uint64_t began){
    uint64_t until=began+enableMs();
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
        if(!i)IOLog("pong-audio: %s TFA sample i=%u ms=%u read_ms=%u ctl=%x s11=%x MANSTATE=%u\n",
                    amp->name,i,unsigned(now-began),unsigned(now-start),s.ctl,s.b,s.manager());
        if(now>=until)break;
        if(!valid){
            s.log("sample failed");
            if(!waking||!nak||!busOK||(s.a&Alarm)||(s.b&Switching)||
               (s.ctl!=Invalid && s.ctl!=amp->controlBase && s.ctl!=(amp->controlBase|Pwdn)))return false;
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
        // Amplifier B0 keeps SWS/AMPS clear while the zero pre-roll is idle (seen on the phone:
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
            if(!preroll(until)||!program(amp->power,0,PowerMask,Ampe))return false;
            waking=false;
        }
    }
    s.log("last");
    IOLog("pong-audio: TFA settle stopped silent=%u done=%u ms=%u budget_ms=%u\n",
          silent,load(done),unsigned(ms()-began),enableMs());
    return false;
}
static bool wake(uint64_t until){
    // tfa_dev_set_state(INIT_CF), then the Probus OPERATING path.
    // One write per edge. Poll readback, never replay an uncertain write.
    unsigned seen;
    amp->powering=true;
    return program(amp->source,1,7,4)&&amp->source.verify(seen)&&amp->sink.verify(seen)&&preroll(until)&&
           program(amp->power,0,PowerMask,0);
}
static bool enable(bool silent){
    // PRM, both graph starts and at least one completed zero period
    // precede this call. Share one budget across all transitions.
    uint64_t began=ms(),until=began+enableMs();
    if(!preroll(until)||!wake(until))return false;
    if(both){
        amp=&ear;const bool up=wake(until);amp=&bottom;
        if(!up&&!alone("does not wake"))return false;
    }
    if(!settle(silent,began))return false;
    if(both){
        amp=&ear;const bool up=settle(silent,began);amp=&bottom;
        if(!up&&!alone("does not start"))return false;
    }
    // From here require the exact selected state, including AMPE.
    if(!silent)bottom.power.next|=Ampe,ear.power.next|=Ampe;
    IOLog("pong-audio: TFA clocks locked ms=%u ear=%u\n",unsigned(ms()-began),both);
    return true;
}
static bool status(bool silent,unsigned &v){
    Sample s;
    bool ok=s.read(false)&&s.locked()&&(silent?s.quiet():s.operating());
    if(!ok||!continuous())s.log(ok?"stream":"stream failed"); // PCM asks every second
    v=s.b;
    return ok;
}
static bool statusOfEar(){
    unsigned v;
    if(!both)return true;
    amp=&ear;const bool ok=status(false,v);amp=&bottom;
    return ok||alone("stopped");
}
static bool down(){
    if(!update(0,0x18,0)||!update(0,0x19,1))return false;
    for(unsigned i=0;i<20;++i){
        unsigned v,m;
        if(!readReg(0x11,v)||!readReg(0x14,m))return false;
        if(!(v&Switching)&&((m>>3)&15)<4)return true;
        if(i==19)IOLog("pong-audio: %s TFA mute timeout s11=%x s14=%x\n",amp->name,v,m);
        IOSleep(2);
    }
    return false;
}
static bool mute(){
    if(!changed)return true;
    // Hardware reset remains available even with a stuck I2C bus.
    bool graceful=true;
    if(both&&ear.powering){amp=&ear;(void)down();amp=&bottom;}
    if(bottom.powering)graceful=down();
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
