// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included in Bridge. take() excludes speaker starts and other callers.
// Speaker's GPIO helpers may be borrowed only outside states 1..4.
namespace S=Audio::Speaker;
static uintptr_t pads[125];
static uintptr_t pin(unsigned p,bool output){
    // Check even internal users before calculating an address. 28..31
    // occupy an entire, separate aligned 16 KiB translation granule.
    if(!gpio(p,output))return 0;
    if(!pads[p])pads[p]=map(0xf100000+p*4096,8);
    return pads[p];
}
static int padOp(const Step &s,unsigned &v){
    uintptr_t va=pin(s.at,s.kind==Set);
    unsigned cfg;
    if(!va || pong_gpu_ld32(va,&cfg) || pong_gpu_ld32(va+4,&v) ||
       cfg==~0u || v==~0u)return EIO;
    if(s.kind==Get)return 0;
    if((cfg&~0x1bffu) || (cfg&0x3c) || ((cfg&0x800) && !(cfg&0x1000)))return EBUSY;
    unsigned next=(cfg&~0x3ffu)|S::OE;
    IOLog("pong-dbg: gpio%u offset=4 old=%x new=%x offset=0 old=%x new=%x\n",
          s.at,v,s.value*2,cfg,next);
    if(pong_gpu_st32(va+4,s.value*2) || pong_gpu_st32(va,next) ||
       pong_gpu_ld32(va+4,&v) || (v&2)!=s.value*2)return EIO;
    return 0;
}
static bool readTfa(unsigned addr,unsigned reg,unsigned &v){
    unsigned hi=0,lo=0;
    if(!S::end(S::start() && S::sendByte(2*addr) && S::sendByte(reg) && S::start() &&
       S::sendByte(2*addr+1) && S::receiveByte(hi,false) && S::receiveByte(lo,true)))return false;
    v=hi*256+lo;
    IOLog("pong-dbg: i2c13/%x offset=%x old=%x new=%x read\n",addr,reg,v,v);
    return true;
}
static int xfer(const Step &s,unsigned &v){
    if(!readTfa(s.dev,s.at,v))return EIO;
    if(s.kind==I2cRead)return 0;
    unsigned rev;
    if(!readTfa(s.dev,3,rev) || rev!=0xb73)return ENODEV;
    unsigned next=(v&~s.mask)|s.value;
    if(!s.at && ((next&0x12) || (!(s.mask&8) && (next&8))))return EPERM;
    IOLog("pong-dbg: i2c13/%x offset=%x old=%x new=%x\n",s.dev,s.at,v,next);
    if(!S::end(S::start() && S::sendByte(2*s.dev) && S::sendByte(s.at) &&
               S::sendByte(next>>8) && S::sendByte(next)))return EIO;
    v=next;
    return 0;
}
static int bus(const Step &s,unsigned &v){
    S::Pad saved[2],tmp[2]={};
    for(unsigned i=0;i<2;++i){
        unsigned p=S::Data+i;
        saved[i]=S::pad(p);
        auto &x=tmp[i];
        x.base=pin(p,false);
        if(!x.base || pong_gpu_ld32(x.base,&x.prior) || pong_gpu_ld32(x.base+4,&x.out))return EIO;
        unsigned fn=(x.prior>>2)&15;
        if((x.prior&~0x1bffu) || ((x.prior&0x800) && !(x.prior&0x1000)) ||
           fn>1 || (!fn && (x.prior&S::OE)))return EBUSY;
        x.plain=x.prior&~0x3ffu;
    }
    bool fault=S::accessError,wasOK=S::busOK;
    S::accessError=false;
    bool ok=true;
    for(unsigned i=0;i<2;++i){
        unsigned p=S::Data+i;
        S::pad(p)=tmp[i];
        if(!S::config(p,tmp[i].plain|3) || !S::wr(p,4,0))ok=false;
    }
    int rc=ok?xfer(s,v):EIO;
    for(unsigned i=0;i<2;++i){
        unsigned p=S::Data+i;
        if(!S::line(p,true))rc=EIO;
        if(!S::wr(p,4,tmp[i].out&2))rc=EIO;
        if(!S::config(p,tmp[i].prior))rc=EIO;
        S::pad(p)=saved[i];
    }
    S::accessError=fault;
    S::busOK=wasOK;
    if(rc)IOLog("pong-dbg: i2c13/%x offset=%x old=unknown new=%x errno=%d\n",s.dev,s.at,s.value,rc);
    return rc;
}
// Same v7 HLOS observer as PongUsb::PongSpmi. No write-channel mapping.
// These PPIDs are disjoint from the panel key and USB reboot channels.
static int observe(const Step &s,unsigned &v){
    if(!spmi(s.dev,s.at))return EPERM;
    static uintptr_t core,obs;
    if(!core)core=map(0xc400000,0x3000);
    unsigned ver,n;
    if(!core || pong_gpu_ld32(core,&ver) || (ver>>28)!=7 ||
       pong_gpu_ld32(core+4,&n))return EIO;
    unsigned apid=1024;
    for(unsigned i=0;i<(n&0x7ff) && i<1024;++i){
        unsigned entry;
        if(pong_gpu_ld32(core+0x2000+4*i,&entry))return EIO;
        if(((entry>>8)&0xfff)==(s.at>>8)){apid=i;break;}
    }
    if(apid==1024)return ENODEV;
    if(!obs)obs=map(0xc440000,0x8000);
    if(!obs)return EIO;
    uintptr_t a=obs+32*apid;
    if(pong_gpu_st32(a,(1u<<27)|((s.at&255)<<4)))return EIO;
    for(unsigned i=0;i<1000;++i){
        unsigned status;
        if(pong_gpu_ld32(a+8,&status))return EIO;
        if(status&1){
            if((status&14) || pong_gpu_ld32(a+24,&v))return EIO;
            v&=255;
            IOLog("pong-dbg: spmi0 offset=%x old=%x new=%x read\n",s.at,v,v);
            return 0;
        }
        IODelay(1);
    }
    return ETIMEDOUT;
}
