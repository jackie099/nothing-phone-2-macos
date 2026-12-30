// The GPU's part of the SM8475 as far as a park touches it: registers with their power and clocks, the GMU's processor and mailbox, the RSC,
// the SMMU's routes and the voting slots of the CPU. The rule of the test: a register without power, or without its clocks, resets the
// phone, and so does this model.
#pragma once
#include "kernel.h"
#include "PongAdrenoGmu.h"
#include "PongAdrenoClocks.h"
#include "PongAdrenoRegisters.h"
#include <cstdarg>
#include <mutex>
#include <string>
#include <vector>

enum Trouble {
    NoTrouble,
    // On the way down
    LockBusy,GovernorBusy,GateBusy,CpBusy,GmuBusy,HaltStuck,StaysUp,VotesBusy,RscNoSleep,GxStaysOn,CxStaysOn,
    // Either way
    SlotsTaken,ArcStuck,Silent,Refuses,
    // On the way up
    CxStaysOff,BranchStuck,RootStuck,TlbStuck,RouteStuck,NoBoot,NoHfi,NoOob,RscNoWake,CpFails,
    BusError,       // one access is refused by the bus
};
enum Remains {Keeps,Loses,LosesAll};     // CX's registers without power: as they were; junk, but for the RSC's program; all junk

uint32_t *mailbox();            // of the HFI, and the first table of the GMU's bank: the driver's own memory
uint64_t firstTable();

struct Phone {
    static constexpr uint32_t Base=0x03d00000,End=0x03de0000,Junk=0x5a5a5a5b;
    std::recursive_mutex lock;
    std::vector<uint32_t> gpu=std::vector<uint32_t>((End-Base)/4),gcc=std::vector<uint32_t>(0x1f4200/4),
        rsc=std::vector<uint32_t>(0x10000/4),db;
    // What runs
    bool cx=false,gx=false,running=false,pll=false,oob=false,napping=false,rscLoaded=false,rscAwake=true,gmuVotes=false,told=false,irq=false;
    uint32_t mx=0x38,cxVote=0x38,floor=0x38,needed=0;       // the ARC votes of the CPU's side, corners
    const uint32_t *firmware=nullptr;                       // what has to be in the ITCM at a boot
    Remains memory=Keeps;
    bool noIfpc=false;                                      // a firmware that refuses FEATURE_CTRL
    // One trouble at a time, for as long as over() says no. `id`: which message or bit; for BusError the number of the access.
    Trouble trouble=NoTrouble;
    unsigned id=0;
    bool (*over)()=nullptr;
    unsigned hits=0;
    // What the tests look at
    unsigned accesses=0,starts=0,collapses=0,oobs=0;
    std::vector<uint64_t> *trace=nullptr;
    std::string log;

    [[noreturn]] void die(const char *why,uint64_t a=0)
    {
        fprintf(stderr,"%s\nTHE PHONE RESET: %s %llx\n",log.c_str(),why,(unsigned long long)a);
        fflush(stderr);
        _exit(99);
    }
    bool fails(Trouble t,unsigned which=0)
    {
        if(t!=trouble || which!=id || (over && over()))return false;
        ++hits;
        return true;
    }
    bool dead(uint32_t root) {return (cc(root+4)&0x700)==0x100 && !pll;}       // its source does not run
    uint32_t &reg(uint32_t word) {return gpu[word];}                    // by the vendor's word offset from the GPU's base
    uint32_t &cc(uint32_t at) {return gpu[(0x90000+at)/4];}             // of the clock controller
    uint32_t &mmu(uint32_t at) {return gpu[(0xa0000+at)/4];}
    static constexpr uint32_t bank(unsigned n) {return (32+n)*4096;}

    static bool branch(bool gccSide,uint32_t at)
    {
        for(const auto &b:PongCxBranches)if((b.window==PongClockGcc)==gccSide && b.offset==at)return true;
        return false;
    }
    uint32_t stuck=0;       // a branch that does not start
    void clocked(uint32_t pa)
    {
        if(!cx)die("a register of CX without power",pa);
        if((gcc[0x62000/4]>>15&3)!=3)die("a register of CX without its GCC votes",pa);
        for(const auto &b:PongCxBranches)
            if(!((b.window==PongClockGcc ? gcc[b.offset/4] : cc(b.offset))&1))die("a register of CX without a clock",uint64_t(b.offset)<<32|pa);
    }
    // The clock controller answers without CX, but not without its own bus clock.
    void powered(uint32_t pa,bool write)
    {
        const uint32_t at=pa-Base;
        if(at>=0x90000 && at<0x9a000) {
            if(!(gcc[0x81004/4]&1))die("the clock controller without its clock",pa);
            return;
        }
        clocked(pa);
        const bool gbif=at>=0x3c00*4 && at<0x3d00*4;
        if(at<0x40000 && !gbif && !gx) {
            if(write && at==0x807*4 && napping)return;                  // the doorbell: the GMU's fence drops it
            die("a register of GX without power",pa);
        }
    }

    // --- power ---
    std::vector<uint32_t> nap=std::vector<uint32_t>(0x40000/4);      // what the firmware saves of GX before it turns that off by itself
    void gxOn()
    {
        if(napping)std::copy(nap.begin(),nap.end(),gpu.begin());
        gx=true;napping=false;
        cc(0x905c)&=~1u;reg(0x1f8ec)=0;
    }
    void gxOff(bool byItself)
    {
        if(gx && byItself)std::copy(gpu.begin(),gpu.begin()+0x40000/4,nap.begin());
        if(gx)++collapses;
        gx=false;napping=byItself;
        for(uint32_t i=0;i<0x40000/4;i++)if(i<0x3c00 || i>=0x3d00)gpu[i]=Junk;
        reg(0x1f8ec)=byItself ? 3 : 15;
    }
    void cxOff()
    {
        if(running)die("CX off under a running GMU");
        if(irq)die("CX off with the GPU's interrupt open");
        gxOff(false);
        cx=pll=oob=false;
        if(memory==Keeps)return;
        for(uint32_t at=0x40000;at<End-Base;at+=4) {
            if(at>=0x90000 && at<0x9a000)continue;
            if(at>=0x50000 && at<0x60000 && memory!=LosesAll)continue;
            gpu[at/4]=Junk;
        }
        for(unsigned i=0;i<24;i++) {mmu(0x800+4*i)=1u<<31|(i*5&15);mmu(0xc00+4*i)=9;}     // the worst junk: live routes, to a bank of nobody
        reg(GEN7_GMU_CM3_SYSRESET)=0;               // the driver may not count on the reset state either
        if(memory==LosesAll) {rscLoaded=false;rscAwake=false;gpu[(0x50000+GEN7_RSCC_SEQ_BUSY_DRV0*4)/4]=0;}
    }
    void cxOn()
    {
        if(mx<needed || cxVote<needed)die("CX on without the votes of its parents",uint64_t(mx)<<32|cxVote);
        cx=true;
    }

    // --- the GMU ---
    // Which bank a stream of the GPU's ends in, or -1: refused.
    int route(uint32_t sid)
    {
        const bool on=!(mmu(0)&1);
        for(unsigned i=0;on && i<24;i++) {
            const uint32_t smr=mmu(0x800+4*i),to=mmu(0xc00+4*i);
            if(!(smr>>31) || ((sid^smr)&~(smr>>16)&0x7fff))continue;
            const unsigned n=to&255;
            if(to>>16&3 || !(mmu(bank(n))&1))return -1;
            return int(n);
        }
        return -1;
    }
    void boot()
    {
        ++starts;
        if(reg(0x3c45))die("the GMU starts on a halted bus");
        if(route(5)!=1 || route(0x405)!=1 || (mmu(bank(1)+0x20)&0xfffff000)!=(firstTable()&0xfffff000))die("the GMU starts without its tables");
        if(reg(GEN7_GMU_HFI_CTRL_INIT)&1 || !(reg(GEN7_GMU_GMU2HOST_INTR_INFO)==0))die("the GMU starts with something of the session before");
        for(unsigned i=0;i<4;i++)if(gpu[GEN7_GMU_CM3_ITCM_START+i]!=firmware[4+i])die("the GMU starts without firmware");
        reg(GEN7_GMU_HFI_CTRL_STATUS)=0;
        if(!rscLoaded || !rscAwake || fails(NoBoot))return;
        running=true;told=false;oob=false;
        reg(GEN7_GMU_CM3_FW_INIT_RESULT)=0x100;
        // From here on it runs the clocks: its own hub moves to a PLL that it owns
        pll=true;cc(0x9318+4)=(cc(0x9318+4)&~0x700u)|0x100;
    }
    void message()
    {
        uint32_t *q=mailbox(),*in=q+212;
        while(running && reg(GEN7_GMU_HFI_CTRL_STATUS)&1 && q[16]!=q[17]) {
            const uint32_t at=q[16],header=in[at],what=header&255,words=header>>8&255;
            auto word=[&](unsigned i) {return in[(at+1+i)&1023];};
            uint32_t code=0;
            q[16]=(at+((words+3)&~3u))&1023;
            if(fails(Silent,what))continue;
            if(fails(Refuses,what) || (what==11 && noIfpc))code=1;
            else if(what==11)told=word(0)==9 && word(1)==1;
            else if(what==30) {gxOn();gmuVotes=true;}
            else if(what==10 && !gx)code=2;
            else if(what==33) {
                if(oob)code=3;
                else if(!gx || !fails(GxStaysOn)) {gxOff(false);gmuVotes=false;}
            }
            uint32_t *out=q+212+1024,at2=q[29];
            const uint32_t reply[4]={0x10300,header,code,0};
            for(unsigned i=0;i<4;i++)out[(at2+i)&1023]=reply[i];
            q[29]=(at2+4)&1023;
        }
    }
    void ask(uint32_t v)            // HOST2GMU_INTR_SET
    {
        if(v&1)message();
        if(v&1u<<30) {
            ++oobs;
            if(!running || fails(NoOob))return;
            if(!gx)gxOn();
            oob=true;
            reg(GEN7_GMU_GMU2HOST_INTR_INFO)|=1u<<31;
        }
        if(v&1u<<31) {
            oob=false;
            if(running && told && !fails(StaysUp))gxOff(true);
        }
    }

    // --- registers of the GPU ---
    uint32_t load(uint32_t pa)
    {
        const uint32_t at=pa-Base,w=at/4;
        powered(pa,false);
        if(at>=0x90000 && at<0x9a000) {
            const uint32_t c=at-0x90000,v=gpu[w];
            if(c==0x953c)return (v&0x7fffffff)|(cx ? 1u<<31 : 0);
            if(c==0x905c)return (v&0x7fffffff)|(gx ? 1u<<31 : 0);
            if(branch(false,c))return (v&0x7fffffff)|(!(v&1) || !cx || stuck==c ? 1u<<31 : 0);
            if(c==0x9318 || c==0x93ec || c==0x9010) {
                if((v&1) && !dead(c) && !fails(RootStuck))gpu[w]&=~1u;      // it has switched
                return (gpu[w]&0x7fffffff)|(dead(c) || !(v&2) ? 1u<<31 : 0);
            }
            return v;
        }
        if(at>=0xa0000) {
            const uint32_t s=at-0xa0000;
            if(s==0x20)return 24|15u<<9|3u<<27|1u<<30;
            if(s==0x24)return 21|4u<<28;
            if(s==0x28)return 1u<<12|5u<<8|5u<<4|5;
            if(s>=bank(0) && (s&4095)==0x7f4)return fails(TlbStuck) ? 1 : 0;
            return gpu[w];
        }
        if(at>=0x50000 && at<0x60000) {
            const uint32_t r=w-0x14000;
            if(r==0x346 || r==0x3ee || r==0x496 || r==0x53e)return fails(VotesBusy) ? 0 : 1;
            return gpu[w];
        }
        if(w==0x1f8d0)return gx ? 0 : 3;
        if(w==0x23b0c)return fails(GmuBusy) ? 1u<<23 : 0;
        if(w==0x3c46 || w==0x17) {
            const uint32_t asked=gpu[w-1];
            return asked && fails(HaltStuck,asked) ? 0 : asked;
        }
        return gpu[w];
    }
    void store(uint32_t pa,uint32_t v)
    {
        const uint32_t at=pa-Base,w=at/4;
        powered(pa,true);
        if(at>=0x90000 && at<0x9a000) {
            const uint32_t c=at-0x90000;
            if(branch(false,c)) {
                // It is asked with every TLBI of the CPUs unless PTM is set
                if(c==0x7000 && !(v&1) && !(mmu(0)&0x1000))die("the SMMU cannot answer the CPUs any more",mmu(0));
                if(!(v&1) && (gpu[w]&1) && (c==0x913c || c==0x93e8 || c==0x9148))die("a clock that Linux never turns off",c);
                if((v&1) && !(gpu[w]&1) && fails(BranchStuck))stuck=c;
                if(!(v&1) && stuck==c)stuck=0;
            }
            gpu[w]=v;
            if(c==0x9108) {
                if((v&1) && cx && !fails(CxStaysOn))cxOff();
                if(!(v&1) && !cx && !fails(CxStaysOff))cxOn();
            }
            if(c==0x905c && (v&1)) {
                if(running)die("GX turned off under a running GMU");
                if(!fails(GxStaysOn))gxOff(false);
            }
            return;
        }
        if(at>=0xa0000) {
            const uint32_t s=at-0xa0000;
            if(s==0x48 || (s>=bank(0) && (s&4095)==0x58)) {gpu[w]&=~v;return;}         // written back to clear
            if(s>=0xc00 && s<0xc00+24*4 && !(v>>16&3) && fails(RouteStuck))return;
            gpu[w]=v;
            // The SMMU comes on: until then whatever is left in the routes leads nowhere, from then on it may not either.
            if(!s && !(v&1))for(unsigned i=0;i<24;i++)
                if(mmu(0x800+4*i)>>31 && !(mmu(0xc00+4*i)>>16&3) && (mmu(0xc00+4*i)&255)>1)die("the SMMU comes on with a strange route",i);
            return;
        }
        if(at>=0x50000 && at<0x60000) {
            const uint32_t r=w-0x14000;
            gpu[w]=v;
            if(r==GEN7_RSCC_SEQ_MEM_0_DRV0+4)rscLoaded=rscAwake=true;
            return;
        }
        if(w==GEN7_GMU_GMU2HOST_INTR_CLR) {reg(GEN7_GMU_GMU2HOST_INTR_INFO)&=~v;return;}
        if(w==GEN7_GMU_HOST2GMU_INTR_SET) {ask(v);return;}
        if(w==0x23b14) {reg(0x23b13)&=~v;return;}
        if(w==0x23b04) {reg(0x23b05)&=~v;return;}
        if(w==0x807 && !gx) {reg(0x23b13)|=1;reg(0x23b05)|=8;gxOn();return;}
        const uint32_t before=gpu[w];
        gpu[w]=v;
        if(w==GEN7_GMU_CM3_SYSRESET) {
            if(v&1)running=false;
            else if(before&1)boot();
        }
        if(w==GEN7_GMU_HFI_CTRL_INIT && (v&1) && running && !fails(NoHfi))reg(GEN7_GMU_HFI_CTRL_STATUS)|=1;
        if(w==0x23b07) {            // GMU_RSCC_CONTROL_REQ
            uint32_t &status=gpu[(0x50000+GEN7_GPU_RSCC_RSC_STATUS0_DRV0*4)/4];
            if(v&1) {
                if(running)die("the RSC sent to sleep under a running GMU");
                if(rscLoaded && !fails(RscNoSleep)) {rscAwake=false;gmuVotes=false;status|=1u<<16;}
            }
            if(v&2 && !fails(RscNoWake) && rscLoaded) {rscAwake=true;status&=~(1u<<16);reg(0x23b08)|=2;}
            if(!v)reg(0x23b08)=0;
        }
    }

    // --- the CPU's slots at the RPMh ---
    static constexpr uint32_t Arc=0x30000;      // gfx, mx, cx: 4 bytes apart
    static uint32_t corner(uint32_t index) {static const uint16_t levels[]={0,0x30,0x38,0x40,0x50,0x60,0x80,0x90,0xc0,0xe0,0x100,0x140,0x180,0x1a0};
        return index<14 ? levels[index] : 0;}
    static uint32_t index(uint32_t level) {for(uint32_t i=0;i<14;i++)if(corner(i)==level)return i;return 15;}
    uint32_t loadRsc(uint32_t at)
    {
        if(!at)return 2u<<16;
        if(at==0xc)return 8u<<12|2u<<27;
        for(unsigned i=0;i<3;i++)if(at==0xd00+i*0x2a0+0x18)return rsc[at/4]==2 ? 0 : 1;       // idle
        return rsc[at/4];
    }
    void storeRsc(uint32_t at,uint32_t v)
    {
        rsc[at/4]=v;
        if(at==0xd08) {rsc[0xd04/4]&=~v;return;}
        for(unsigned i=0;i<3;i++) {
            const uint32_t tcs=0xd00+i*0x2a0;
            if(at!=tcs+0x14 || !(v&1u<<24))continue;
            if(fails(ArcStuck)) {rsc[(tcs+0x18)/4]=2;return;}
            for(unsigned n=0;n<2;n++) {
                uint32_t *c=&rsc[(tcs+0x30+20*n)/4];
                uint32_t &vote=c[1]==Arc+4 ? mx : cxVote;
                if(c[1]!=Arc+4 && c[1]!=Arc+8)die("a vote for something else",c[1]);
                if(c[0]&0x10000)vote=corner(c[2]);
                else c[4]=index(vote);
                c[3]=0x10100;
            }
            if(cx && (mx<needed || cxVote<needed))die("the votes of a running CX given back");
            rsc[0xd04/4]|=1u<<i;
        }
    }

    // --- every access of the driver ---
    int access(uint64_t mapped,uint32_t *v,bool write)
    {
        std::lock_guard<std::recursive_mutex> hold(lock);
        const uint64_t pa=mapped-ParkMapped;
        if(mapped<ParkMapped || pa&3)die("an address that is not a register's",mapped);
        const bool mine=pa>=Base && pa<End;
        if(mine) {
            ++accesses;
            if(trace)trace->push_back(pa<<1|write);
            if(fails(BusError,accesses))return 1;
            if(write)store(uint32_t(pa),*v);
            else *v=load(uint32_t(pa));
        } else if(pa>=0x100000 && pa<0x2f4200) {
            const uint32_t at=uint32_t(pa)-0x100000;
            if(!write && at==0)*v=1u<<31;
            else if(!write && at==0x10)*v=31;
            else if(!write && at==0x14)*v=0x4000;
            else if(!write && branch(true,at))*v=(gcc[at/4]&0x7fffffff)|(gcc[at/4]&1 ? 0 : 1u<<31);
            else if(write) {
                if(at==0x62000 && (~*v&gcc[at/4]&3u<<15) && cc(0x93e8)&1 && cc(0x93f0)&0x700)die("the clock controller's own hub loses GPLL0",cc(0x93f0));
                gcc[at/4]=*v;
            }
            else *v=gcc[at/4];
        } else if(pa>=0x17a20000 && pa<0x17a30000) {
            if(write)storeRsc(uint32_t(pa)-0x17a20000,*v);
            else *v=loadRsc(uint32_t(pa)-0x17a20000);
        } else if(pa>=0x80860000 && pa<0x80880000 && !write)*v=db[(pa-0x80860000)/4];
        else if((pa<0x0b290000 || pa>=0x0b2a0000) && (pa<0x17100000 || pa>=0x17101000))die("a register that is none of ours",pa);
        else if(!write)*v=0;
        return 0;
    }
};
extern Phone phone;
