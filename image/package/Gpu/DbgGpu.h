// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included inside the platform namespace. State 5 retains all five maps.
// On merge2 there is no queue producer after the boot worker publishes 5.
// With gpuclk the scaling loop services requests between ordinary votes.
// The caller reads GX through the bare pointer, so it takes the right to GX first (DbgExec.h) and keeps it until it is done.
static unsigned dbgInside;
extern "C" unsigned pong_dbg_gx_enter(){
    const unsigned right=pong_gx_enter(0xffff);
    if(right)__atomic_fetch_add(&dbgInside,1u,__ATOMIC_ACQ_REL);
    return right;
}
extern "C" void pong_dbg_gx_leave(unsigned right){
    if(!right)return;
    __atomic_fetch_sub(&dbgInside,1u,__ATOMIC_ACQ_REL);
    pong_gx_leave(right);
}
extern "C" uintptr_t pong_dbg_gpu_map(unsigned base,unsigned size){
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=5 || failure())return 0;
    if(base==windows[PongGpuCore].pa && ifpc.free() && !__atomic_load_n(&dbgInside,__ATOMIC_ACQUIRE))return 0;
    const Mapping *allowed[]={&windows[PongGpuCore],&windows[PongGpuGmu],
                             &windows[PongGpuClock],&gcc,&rsc};
    for(auto m:allowed)if(m->pa==base && m->bytes>=size)return m->cpu;
    return 0;
}

static int exchangeDbg(const unsigned *p,unsigned words,unsigned *out,unsigned &count,unsigned &level){
    count=0;
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=5 || failure() || !gmu.gpu_held ||
       !gmu.hfi_ready || gmu.poisoned || gmu.hfi.poisoned || gmu.hfi.pending_header)return ENXIO;
    const unsigned skipped=gmu.hfi.skipped;
    uint32_t hdr=0;
    IOLog("pong-dbg: hfi offset=%u old=%u new=%u,%u,%u\n",p[0],level,p[1],p[2],words==4?p[3]:0);
    if(__atomic_load_n(&state,__ATOMIC_ACQUIRE)!=5)return ENXIO;
    if(PongAdrenoHfiSend(&gmu.hfi,p[0],p+1,words-1,&hdr))return EIO;
    const uint64_t end=microseconds()+20000;
    do {
        size_t n=0;
        auto hs=PongAdrenoHfiDebugPoll(&gmu.hfi,out,&n);
        if(hs==PongAdrenoHfiSuccess){
            count=(unsigned)n;
            // Retire MSGQ only (Nothing adreno_hfi.h, HFI_IRQ_MSGQ_MASK).
            if(gmu.io.write32(gmu.io.cookie,PongGpuGmu,GEN7_GMU_GMU2HOST_INTR_CLR*4-0x68000,1) ||
               gmu.io.barrier(gmu.io.cookie) || gmu.hfi.skipped!=skipped)return EIO;
            if(p[0]==30){
                if(out[2])return EIO;
                level=p[2];
            }
            return 0;
        }
        if(hs!=PongAdrenoHfiEmpty)return EIO;
        IODelay(50);
    }while(microseconds()<end);
    // Leave the pending transaction owned by the transport. No blind retry.
    return ETIMEDOUT;
}
#if __has_include("PongGpuFreq.inc")
#include "../Adsp/DbgJob.h"
static DbgJob dbgGpu;
static uint64_t dbgMillis(){return microseconds()/1000;}
extern "C" int pong_dbg_hfi(const unsigned *p,unsigned n,unsigned *v,unsigned *count){
    return dbgGpu.request(p,n,150,v,*count,dbgMillis);
}
extern "C" unsigned pong_gpu_hfi_index(void);
extern "C" unsigned pong_dbg_level(void){return pong_gpu_hfi_index();}
#else
static unsigned dbgIndex=2;
extern "C" int pong_dbg_hfi(const unsigned *p,unsigned n,unsigned *v,unsigned *count){
    int rc=exchangeDbg(p,n,v,*count,dbgIndex);
    if(rc && p[0]==30)dbgIndex=0; // unknown until the next confirmed vote
    return rc;
}
extern "C" unsigned pong_dbg_level(void){return dbgIndex;}
#endif
