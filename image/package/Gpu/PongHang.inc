// SPDX-License-Identifier: MIT
// Single writer under the submit lock. A reader takes a nonblocking lease
// on the capture during SYSCTL_OUT. Never hold up recovery for copyout.
struct PongHang {
    uint32_t magic,version,sequence,bytes;
    uint32_t rptr,bvRptr,wptr,status;
    uint64_t ringVa,ib1,ib2;
    uint32_t ringWords,words1,words2,rem1,rem2,requested1;
    uint32_t data[8192+65536+16384];
};
static_assert(__builtin_offsetof(PongHang,data)==80);
static PongHang hang;
static unsigned hangBusy;
extern "C" int pong_hang_read(const void **bytes,size_t *length)
{
    if(__atomic_exchange_n(&hangBusy,1u,__ATOMIC_ACQUIRE))return EBUSY;
    *bytes=&hang;
    *length=hang.bytes;
    return 0;
}
extern "C" void pong_hang_done() {__atomic_store_n(&hangBusy,0u,__ATOMIC_RELEASE);}

static uint32_t pongCopyIb(NativeAdrenoVm *vm,uint64_t va,uint32_t count,uint32_t *dst)
{
    if(!vm || !va || (va&3) || !count)return 0;
    const uint64_t handle=vm->handleAt(va);
    uint64_t base=0;
    size_t size=0;
    unsigned perm=0;
    if(!handle || vm->describe(handle,&base,&size,&perm) || va<base || va-base>=size)return 0;
    const size_t available=(size-(va-base))/4;
    if(available<count)count=uint32_t(available);
    if(!count || vm->headWords(handle,va,dst,count))return 0;
    return count;
}

static void pongSnapshot(uint32_t rptr,uint32_t bvRptr,uint32_t wptr,uint32_t status,
                         uint64_t ib1,uint64_t ib2,uint32_t rem1,uint32_t rem2,uint32_t count)
{
    if(!gpu->submit || __atomic_exchange_n(&hangBusy,1u,__ATOMIC_ACQUIRE))return;
    auto &h=hang;
    h.magic=0x32484750; h.version=1; h.sequence++;
    h.rptr=rptr; h.bvRptr=bvRptr; h.wptr=wptr; h.status=status;
    const unsigned b=gpu->submit->loadedRing()?9:1;             // the registers are the ring's that the CP runs
    h.ringVa=gpu->gpu_buffers[b].iova; h.ib1=ib1; h.ib2=ib2;
    h.rem1=rem1; h.rem2=rem2; h.requested1=count;
    h.ringWords=uint32_t(gpu->gpu_buffers[b].bytes/4);
    if(h.ringWords>8192)h.ringWords=8192;
    const auto *ring=reinterpret_cast<const volatile uint32_t *>(gpu->gpu_cpu[b]);
    for(uint32_t i=0;i<h.ringWords;i++)h.data[i]=ring[i];
    auto *vm=gpu->submit->pongActiveVm();
    h.words1=pongCopyIb(vm,ib1,count && count<65536?count:65536,h.data+h.ringWords);
    // IB2 REM is a remaining count, never a total. Capture the mapped
    // prefix even when REM is zero and the base could be stale.
    h.words2=pongCopyIb(vm,ib2,16384,h.data+h.ringWords+h.words1);
    h.bytes=80+4*(h.ringWords+h.words1+h.words2);
    pong_hang_done();
}
