// SPDX-License-Identifier: BSD-2-Clause-Patent
namespace Bridge {
using namespace Dbg;
extern "C" uintptr_t pong_dbg_ufs(void);
extern "C" uintptr_t pong_dbg_gpu_map(unsigned,unsigned);
extern "C" unsigned pong_dbg_gx_enter(bool core);
extern "C" void pong_dbg_gx_leave(unsigned);
extern "C" int pong_dbg_hfi(const unsigned *,unsigned,unsigned *,unsigned *);
extern "C" unsigned pong_dbg_level(void);
#include "DbgBus.h"
static uint64_t micros(){
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000;
}
static uintptr_t mapped(unsigned dev){
    static uintptr_t va[Devices];
    const Window &w=windows[dev];
    if(dev<=RPMH)return pong_dbg_gpu_map(w.base,w.size);
    if(dev==UFS)return pong_dbg_ufs();
    if(dev==AOSS)return (uintptr_t)aoss;
    if(!va[dev])va[dev]=map(w.base,w.size);
    return va[dev];
}
// The GPU's core may be asleep (kern.pong_gpu_ifpc): awake for the whole step. All of the GPU may be without power (kern.pong_gpu_park):
// then the step is refused. A step for another device has nothing to do with it.
struct GpuAwake {
    const bool wanted;
    unsigned right=0;
    explicit GpuAwake(unsigned dev):wanted(dev==GPU || dev==GMU || dev==GPUCC){if(wanted)right=pong_dbg_gx_enter(dev==GPU);}
    ~GpuAwake(){pong_dbg_gx_leave(right);}
};
static int memoryOp(const Step &s,unsigned *v,unsigned &n){
    const GpuAwake awake(s.dev);
    if(awake.wanted && !awake.right)return ENXIO;
    if(s.dev==MDSS_CB3) {
        // Never follow a changed stream to a different bank. Verify the
        // Cape route before every CB3 read, including sequence steps.
        uintptr_t gr=mapped(SMMU);
        unsigned smr,s2cr,bar,attr;
        if(!gr)return ENXIO;
        if(pong_gpu_ld32(gr+0x80c,&smr) || pong_gpu_ld32(gr+0xc0c,&s2cr) ||
           pong_gpu_ld32(gr+0x100c,&bar) || pong_gpu_ld32(gr+0x180c,&attr))return EIO;
        if(smr!=0x84022800 || s2cr!=3 || bar!=0x1f000 || attr!=1)return ENXIO;
    }
    uintptr_t va=mapped(s.dev);
    if(!va)return ENXIO;
    va+=s.at;
    uint64_t until=micros()+s.us;
    for(unsigned i=0;i<s.words;++i){
        if(pong_gpu_ld32(va+4*i,v+i))return EIO;
        ++n;
    }
    if(s.kind==Write){
        IOLog("pong-dbg: %s offset=%x old=%x new=%x\n",windows[s.dev].name,s.at,*v,s.value);
        if(pong_gpu_state()!=5 || pong_gpu_st32(va,s.value))return EIO;
        __asm__ volatile("dsb sy":::"memory");
    }
    if(s.kind==Poll){
        while((*v&s.mask)!=s.value){
            if(micros()>=until)return ETIMEDOUT;
            IODelay(1);
            if(pong_gpu_ld32(va,v))return EIO;
        }
    }
    return 0;
}
static int run(const Plan &p,const Step &s,unsigned *v,unsigned &n){
    if(p.gpu && pong_gpu_state()!=5)return ENXIO;
    int rc;
    switch(s.kind){
    case Delay:
        if(s.us>=2000)IOSleep(s.us/1000);
        if(s.us<2000 || s.us%1000)IODelay(s.us>=2000?s.us%1000:s.us);
        return 0;
    case Get:case Set:rc=padOp(s,*v);break;
    case Spmi:
        rc=observe(s,*v);
        if(rc)IOLog("pong-dbg: spmi0 offset=%x read errno=%d\n",s.at,rc);
        break;
    case I2cRead:case I2cWrite:
        if(p.preroll){
            if(!S::bottom.identified || !S::busOK || Audio::aborting())return EBUSY;
            if(s.kind==I2cWrite)S::bottom.powering=true; // cleanup owns mute/reset
            rc=xfer(s,*v);
        }else rc=bus(s,*v);
        break;
    case Hfi:return pong_dbg_hfi(p.packet,p.n,v,&n);
    case Adsp:return DbgLink::job.request(p.packet,p.n,s.us,v,n,ms);
    case Freq:{
        unsigned level=pong_dbg_level();
        if(!level || level>PongAdrenoPowerLevelCount)return ENXIO;
        auto &row=PongAdrenoPowerLevels[PongAdrenoPowerLevelCount-level];
        v[0]=level;v[1]=row.hz;v[2]=row.bus;n=3;
        return 0;
    }
    default:
        if(s.dev==MDSS || s.dev==DSI) {
            const PongDispGate::Use display(pong_display_gate); // the display's power may be off
            return display.ok?memoryOp(s,v,n):ENXIO;
        }
        return memoryOp(s,v,n);
    }
    if(!rc)n=1;
    return rc;
}
static void execute(const Plan &plan,DbgReply *r){
    r->magic=DBG_MAGIC;
    uint64_t start=micros();
    for(unsigned i=0;i<plan.count;++i){
        auto &step=r->step[i];
        step.start_us=unsigned(micros()-start);
        step.first=r->used;
        step.error=step.start_us>250000?ETIMEDOUT:run(plan,plan.steps[i],r->data+r->used,step.words);
        step.end_us=unsigned(micros()-start);
        r->used+=step.words;
        ++r->steps;
        if(step.error){
            IOLog("pong-dbg: stopped step=%u errno=%u\n",i,step.error);
            r->error=step.error;
            break;
        }
    }
}
// Arm a sequence before the operator independently starts silent audio.
// Do not launch audio or touch DMA from this interface. A timed-out caller
// cannot release worker storage. No second queued request can replace it.
static DbgJob arm;
static Plan armed;
static DbgReply result;
static bool preroll(){
    if(!arm.claim())return true;
    if(ms()>=arm.until){arm.finish(ETIMEDOUT);return true;}
    execute(armed,&result);
    bool ok=!result.error;
    arm.finish(0);
    return ok;
}
extern "C" int pong_dbg_wait(DbgReply *r){
    uint64_t until=arm.until+100;
    while(arm.get()!=DbgJob::Done){
        if(ms()>=until){
            if(arm.change(DbgJob::Queued,DbgJob::Idle) ||
               arm.change(DbgJob::Running,DbgJob::Abandoned))return ETIMEDOUT;
            continue;
        }
        IOSleep(2);
    }
    int rc=arm.error;
    if(!rc)*r=result;
    arm.put(DbgJob::Idle);
    return rc;
}
extern "C" int pong_dbg_execute(char *buf,unsigned bytes,bool live,unsigned audio,DbgReply *r){
    static Plan plan;
    int rc=parse(buf,bytes,plan);
    if(!rc)rc=Dbg::ready(plan,pong_gpu_state(),live,audio);
    if(rc){
        IOLog("pong-dbg: refused step=%u errno=%d\n",plan.count,rc);
        return rc;
    }
    if(plan.preroll){
        if(arm.get()!=DbgJob::Idle)return EBUSY;
        armed=plan;
        memset(&result,0,sizeof result);
        arm.until=ms()+5000;
        arm.put(DbgJob::Queued);
        IOLog("pong-dbg: armed silent preroll steps=%u\n",plan.count);
        return EINPROGRESS;
    }
    execute(plan,r);
    return 0;
}
}
