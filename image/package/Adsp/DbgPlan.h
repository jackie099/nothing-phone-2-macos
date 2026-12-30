// SPDX-License-Identifier: BSD-2-Clause-Patent
// Portable policy. No hardware or mapping calls. Also built by tests.
#include "DbgWire.h"
#include "ShengGpr.h"
#include "ShengAudioReach.h"
#include "../Gpu/PongAdrenoPower.h"
namespace Dbg {
enum Device { GPU, GMU, GPUCC, GCC, RPMH, AOSS, UFS, MDSS, DSI, QUP, LPASS, SMMU, MDSS_CB3, Devices };
struct Window { const char *name,*owner; unsigned base,size; bool writable; };
// stock-cape.dts reg tuples, narrowed below. GMU excludes overlapping GPUCC,
// RSCC and TCM. UFS exposes only the host, never ICE/HWKM or key slots.
static const Window windows[Devices]={
    {"gpu","PongAdreno",0x03d00000,0x40000,true},
    {"gmu","PongAdreno",0x03d68000,0x28000,false},
    {"gpucc","PongAdreno",0x03d90000,0xa000,false},
    {"gcc","PongAdreno",0x00100000,0x1f4200,false},
    {"rpmh","PongAdreno",0x17a20000,0x10000,false},
    {"aoss","Adsp",0x0c300000,0x400,false},
    {"ufshc","NativeUfs",0x01d84000,0x100,false},
    {"mdss","PongDpu",0x0ae00000,0x3c000,false},
    {"dsi0","PongPanel",0x0ae94000,0x400,false},
    {"qup13","Speaker",0x00a94000,0x4000,false},
    {"lpass","Adsp",0x03000000,0x10000,false},
    {"smmu","PongDpu",0x15000000,0x192c,false},
    {"mdsscb3","PongDpu",0x15083000,0x1000,false}
};
// ID0/ID1 of the Cape handoff expose 113 groups and 75 banks.
// Check both ends of each transfer. Never include gaps or the DT overrides.
static bool smmuArray(unsigned start,unsigned end){
    return (start>=0x800 && end<=0x800+113*4) || (start>=0xc00 && end<=0xc00+113*4) ||
           (start>=0x1000 && end<=0x1000+75*4) || (start>=0x1800 && end<=0x1800+75*4);
}
// Display engine (0xae00000, the MDP itself at +0x1000). Only the blocks that Linux's dpu_8_1_sm8450.h names and its snapshot reads:
// a read between two blocks (+0x30000) never came back and took the whole SoC down.
struct Span { unsigned at,size; };
static const Span mdssBlocks[]={
    {0,0x200},{0x1000,0x380},{0x13a8,0xec},                                // subsystem, top without what Linux leaves out (DPU 8)
    {0x5000,0x32c},{0x7000,0x32c},{0x9000,0x32c},{0xb000,0x32c},          // VIG pipes
    {0x5a00,0x100},{0x7a00,0x100},{0x9a00,0x100},{0xba00,0x100},          // and their scalers
    {0x16000,0x204},{0x17000,0x204},{0x18000,0x204},{0x19000,0x204},{0x1a000,0x204},{0x1b000,0x204}, // CTL
    {0x25000,0x32c},{0x27000,0x32c},{0x29000,0x32c},{0x2b000,0x32c},      // DMA pipes
    {0x35000,0x280},{0x36000,0x300},{0x37000,0x300},{0x38000,0x280}       // INTF
};
static bool mdssBlock(unsigned start,unsigned end){
    for(const Span &b:mdssBlocks)if(start>=b.at && end<=b.at+b.size)return true;
    return false;
}
// INTF_1's signature unit (dpu_hw_setup_misr): a checksum of every frame sent to the panel. Off, clear, or on over one frame.
static bool mdssMisr(unsigned at,unsigned value){
    return at==0x36180 && (!value || value==0x400 || value==0x81000101);
}
enum Kind { Read, Write, Poll, Delay, I2cRead, I2cWrite, Spmi, Get, Set, Adsp, Hfi, Freq };
struct Step {
    Kind kind;
    unsigned dev,at,value,mask,us,words;
};
struct Plan {
    Step steps[DBG_STEPS];
    unsigned count,words,budget,xfers,packet[128],n;
    bool audio,gpu,live,preroll;
};
struct Tokens {
    char *p;
    void space(){while(*p==' ' || *p=='\t')++p;}
    bool end(){space();return !*p;}
    bool eat(const char *s){
        space();
        char *q=p;
        while(*s && *s==*q){++s;++q;}
        if(*s || (*q && *q!=' ' && *q!='\t'))return false;
        p=q;
        return true;
    }
    bool number(unsigned &out){
        space();
        unsigned base=10,x=0;
        if(p[0]=='0' && (p[1]=='x'||p[1]=='X')){p+=2;base=16;}
        char *start=p;
        while(*p && *p!=' ' && *p!='\t'){
            char c=*p++;
            unsigned d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;
            if(d>=base || x>(~0u-d)/base)return false;
            x=x*base+d;
        }
        out=x;
        return p!=start;
    }
};
static bool gpio(unsigned pin,bool output){
    if(pin>=28 && pin<=31)return false;
    if(pin==1 || pin==89)return true;
    return !output && (pin==48 || pin==49 || (pin>=121 && pin<=124));
}
static unsigned tfaMask(unsigned r){
    switch(r){
    case 0:return 0x09; // no soft reset, boost or hidden unlocks
    case 1:return 7;
    case 2:return 0x1f;
    case 4:return 0x100;
    case 0x20:return 0xf01f;
    case 0x21:return 0x1f0;
    case 0x22:return 0x7c;
    case 0x23:return 0x1b;
    case 0x26:return 15;
    default:return 0;
    }
}
static bool spmi(unsigned sid,unsigned addr){
    // PMK8350 identity, VADC and GPIO1 type/subtype/real-time status.
    if(sid)return false;
    return (addr>=0x101 && addr<=0x105) ||
        ((addr>>8==0x31 || addr>>8==0xb0) &&
         ((addr&255)==4 || (addr&255)==5 || (addr&255)==0x10));
}
static bool hfiOK(const unsigned *p,unsigned n){
    // adreno_hfi.h GET_VALUE, no address or log-stream queries.
    if(n==3 && p[0]==12)return p[1]>=104 && p[1]<=110 && p[2]==0;
    if(n!=4 || p[0]!=30 || p[1]!=1 || !p[2] || p[2]>PongAdrenoPowerLevelCount)return false;
    return p[3]==PongAdrenoPowerLevels[PongAdrenoPowerLevelCount-p[2]].bus;
}
static bool gprOK(const unsigned *p,unsigned n){
    if(n<6 || n>128 || p[0]!=(n*1024+0x60) || p[1]!=0x302 || !p[4])return false;
    const unsigned src=p[2],dst=p[3],token=p[4],op=p[5];
    // Accept wire images of the board's in-band graph operations only.
    // No OOB payloads, DMA/memory commands, other services or raw PRM votes.
    uint8_t b[512];
    const ArFormat f={48000,32,2};
    auto matches=[&](unsigned bytes){return bytes==n*4 && !memcmp(p,b,bytes);};
    if(dst==AR_PRM_IID && src==AR_PRM_IID)
        return matches(ar_prm_clock(b,sizeof b,src,token,0x104,3072000)) ||
               matches(ar_prm_clock(b,sizeof b,src,token,0x104,0));
    if(src!=1 && src!=0x2001)return false;
    if(dst==AR_IID_PLAY_SHMEM)return matches(ar_config_playback_shmem(b,sizeof b,src,token,&f));
    if(dst!=AR_APM_IID)return false;
    if(op==GPR_OP_APM_GET_SPF_STATE)
        return n==6 || (n==10 && !(p[6]|p[7]|p[8]|p[9]));
    if(op>=AR_OP_GRAPH_PREPARE && op<=AR_OP_GRAPH_CLOSE)
        return matches(ar_graph_command(b,sizeof b,src,token,op,AR_SG_SPEAKER)) ||
               matches(ar_graph_command(b,sizeof b,src,token,op,AR_SG_PLAY));
    if(op==AR_OP_GRAPH_OPEN)
        return matches(ar_open_speaker_device(b,sizeof b,src,token)) ||
               matches(ar_open_playback_stream(b,sizeof b,src,token));
    return op==AR_OP_SET_CFG && (matches(ar_config_speaker_device(b,sizeof b,src,token,&f)) ||
           matches(ar_config_playback_stream(b,sizeof b,src,token,&f)));
}
static bool memory(Tokens &t,Plan &p,Step &s,bool seq){
    if(t.eat("read") || t.eat("read32"))s.kind=Read;
    else if(t.eat("write") || t.eat("write32"))s.kind=Write;
    else if(seq && t.eat("poll"))s.kind=Poll;
    else return false;
    while(s.dev<Devices && !t.eat(windows[s.dev].name))++s.dev;
    if(s.dev>=Devices || !t.number(s.at) || (s.at&3))return false;
    const Window &w=windows[s.dev];
    if(s.dev<=RPMH)p.gpu=true;
    if(s.dev==AOSS || s.dev==LPASS)p.live=true;
    if(s.dev==QUP)p.audio=true;
    if(s.dev==GMU && s.at<0x16000)return false;
    unsigned bytes=4;
    if(s.kind==Read && !t.end() && !t.number(bytes))return false;
    if(!bytes || bytes>4096 || (bytes&3) || bytes>w.size || s.at>w.size-bytes)return false;
    s.words=bytes/4;
    if(s.dev==SMMU || s.dev==MDSS_CB3)
        return s.kind==Read && (s.dev==MDSS_CB3 || smmuArray(s.at,s.at+bytes));
    if(s.dev==MDSS && !mdssBlock(s.at,s.at+bytes))return false;
    if(s.dev==MDSS && s.kind==Write)return t.number(s.value) && mdssMisr(s.at,s.value);
    if(s.kind==Write){
        // Nothing gen7_reg.h CP_PERFCTR_CP_SEL_0..13. Never CP queues,
        // GPU address translation, command submission or clock/rail controls.
        return w.writable && s.dev==GPU && s.at>=0x8d0*4 && s.at<=0x8dd*4 &&
               t.number(s.value) && s.value<=255;
    }
    if(s.kind==Poll && (!t.number(s.mask)||!s.mask||!t.number(s.value)||(s.value&~s.mask)||
                       !t.number(s.us)||!s.us||s.us>50000))return false;
    return true;
}
static bool line(Tokens &t,Plan &p,Step &s,bool seq){
    s.words=1;
    if(t.eat("mmio"))return memory(t,p,s,seq);
    if(seq && t.eat("delay_us")){
        s.kind=Delay;
        s.words=0;
        return t.number(s.us) && s.us && s.us<=50000;
    }
    if(t.eat("i2c")){
        p.audio=true;
        if(++p.xfers>8 || !t.eat("13") || !t.number(s.dev) || (s.dev!=0x34 && s.dev!=0x35))return false;
        if(t.eat("read")){
            s.kind=I2cRead;
            return t.number(s.at) && (s.at<=4 || (s.at>=0x10 && s.at<=0x17) || tfaMask(s.at));
        }
        s.kind=I2cWrite;
        return t.eat("write") && t.number(s.at) && t.number(s.mask) && s.mask &&
               !(s.mask&~tfaMask(s.at)) && t.number(s.value) && !(s.value&~s.mask);
    }
    if(seq)return false;
    if(t.eat("gpio")){
        p.audio=true;
        if(t.eat("get"))s.kind=Get;
        else if(t.eat("set"))s.kind=Set;
        else return false;
        return t.number(s.at) && gpio(s.at,s.kind==Set) &&
               (s.kind==Get || (t.number(s.value) && s.value<=1));
    }
    if(t.eat("spmi")){
        s.kind=Spmi;
        return t.eat("read") && t.number(s.dev) && t.number(s.at) && spmi(s.dev,s.at);
    }
    if(t.eat("freq")){p.gpu=true;s.kind=Freq;s.words=3;return true;}
    if(t.eat("adsp")){
        s.kind=Adsp;p.audio=p.live=true;
        if(!t.number(s.us) || !s.us || s.us>2000)return false; // milliseconds
    }else if(t.eat("hfi")){s.kind=Hfi;p.gpu=true;}
    else return false;
    while(!t.end()){
        if(p.n==128 || !t.number(p.packet[p.n]))return false;
        ++p.n;
    }
    s.words=DBG_WORDS;
    return s.kind==Adsp?gprOK(p.packet,p.n):hfiOK(p.packet,p.n);
}
static int parse(char *buf,unsigned n,Plan &p){
    if(!n || n>DBG_BYTES)return EINVAL;
    memset(&p,0,sizeof p);
    buf[n]=0;
    for(unsigned i=0;i<n;++i)
        if((buf[i]<' ' || buf[i]>'~') && buf[i]!='\n' && buf[i]!='\t')return EINVAL;
    bool seq=n>=4 && !memcmp(buf,"seq\n",4);
    char *cursor=buf+(seq?4:0);
    while(*cursor){
        char *begin=cursor;
        while(*cursor && *cursor!='\n')++cursor;
        if(*cursor)*cursor++=0;
        Tokens t={begin};
        if(t.end())continue;
        if(seq && !p.count && !p.preroll && t.eat("preroll") && t.end()){
            p.preroll=p.live=p.audio=true;
            continue;
        }
        if(p.count>=DBG_STEPS || (!seq && p.count))return E2BIG;
        Step &s=p.steps[p.count];
        if(!line(t,p,s,seq) || !t.end())return EINVAL;
        p.words+=s.words;
        if(p.words>DBG_WORDS || (p.budget+=s.us)>100000)return E2BIG;
        // One-shot worker hook. Only B0 status and PWDN, no unmute,
        // no MMIO or pad remux, with headroom for GLINK completions.
        if(p.preroll && (p.xfers>4 || p.budget>10000 ||
           (s.kind!=Delay && (s.dev!=0x35 ||
             (s.kind!=I2cRead && !(s.kind==I2cWrite && !s.at && s.mask==1))))))return EPERM;
        ++p.count;
    }
    return p.count?0:EINVAL;
}
static int ready(const Plan &p,unsigned gpu,bool live,unsigned audio){
    if((p.gpu && gpu!=5) || (p.live && !live))return ENXIO;
    if(p.preroll && audio)return EBUSY;
    if(p.audio && ((audio>=1 && audio<=4)||audio==7))return EBUSY;
    return 0;
}
}
