// SPDX-License-Identifier: BSD-2-Clause-Patent
// Inside Panel, after PowerKey.h. kern.pong_pmic: what every converter and regulator of the power chips is set to now, one row
// each, in the form of notes/idlepower/android/pmic.sh: chip address, type and subtype, status, millivolts (hex, low byte first),
// mode and enable. The arbiter's observer channels only read, and a denied read is an answer, not a fault. Nothing is written.
struct Pmic {
    Spmi::Window core,config,observer[4];  // 1024 channels of 32 bytes, 16 KB each
    int apid(unsigned ppid) {
        const uint32_t count=core.r(4)&0x7ff;
        int found=-1;
        for(unsigned i=0;i<count && i<0x400;i++) {
            const uint32_t m=core.r(0x2000+4*i);
            if(!m || (m>>8&0xfff)!=ppid)continue;
            const unsigned ee=config.r(4*i)&7;
            if(found<0 || !ee)found=int(i);
        }
        return found;
    }
    int read(unsigned id,unsigned reg) {    // -1 denied or late
        const unsigned page=id>>9;
        if(page>=4 || !observer[page].open(Spmi::kObsrvr+0x4000*page))return -1;
        Spmi::Window &o=observer[page];
        o.off=0x20*(id&0x1ff);
        o.w(0,1u<<27|(reg&0xff)<<4);
        return Spmi::done(o)?-1:int(o.r(0x18)&0xff);
    }
};
static Pmic pmic;
static unsigned pmicBusy;
static int16_t pmicChannel[10][28];    // 0: not looked up yet
extern "C" int pong_pmic_format(char *text,int size) {
    // Core rails first: reading takes some milliseconds of one core, and the memory clock answers to that after about eight.
    static constexpr uint8_t chips[]={7,2,1,4,3,8,9}, regs[]={0x04,0x05,0x08,0x09,0x40,0x41,0x45,0x46};
    if(__atomic_exchange_n(&pmicBusy,1u,__ATOMIC_ACQUIRE))return -1;
    int used=-1;
    if(pmic.core.open(Spmi::kCore) && pmic.config.open(Spmi::kCnfg) &&
       pmic.core.r(0)>>28==7) {
        used=0;
        for(const unsigned chip:chips)for(unsigned n=0;n<28 && used<size-64;n++) {
            const unsigned block=n<12?0x9b+3*n:0xc1+n-12;
            int16_t &known=pmicChannel[chip][n];
            if(!known)known=int16_t(pmic.apid(chip<<8|block)+2);
            const int id=known-2;   // -1: this chip has no such block
            if(id<0)continue;
            int v[sizeof regs];
            for(unsigned i=0;i<sizeof regs;i++)v[i]=pmic.read(unsigned(id),regs[i]);
            if(v[0]<=0)continue;
            used+=snprintf(text+used,size_t(size-used),"pm%02x %x00",chip,block);
            for(unsigned i=0;i<sizeof regs && used<size-8;i++)
                used+=v[i]<0?snprintf(text+used,size_t(size-used),"%s XX",i==2||i==4?" |":""):
                    snprintf(text+used,size_t(size-used),"%s %02x",i==2||i==4?" |":"",unsigned(v[i]));
            used+=snprintf(text+used,size_t(size-used),"\n");
        }
    }
    __atomic_store_n(&pmicBusy,0u,__ATOMIC_RELEASE);
    return used;
}
