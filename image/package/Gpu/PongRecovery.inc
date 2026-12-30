// SPDX-License-Identifier: MIT
// Called with the service lock, retirement drained; the CP starts with the first ring again. GMU OOB held:
// pong_gx_stay() takes it back for good, and GX sleeps again only when
// kern.pong_gpu_ifpc is set again after the restart.
// The governor owns HFI. Exclude samples/votes during the GX restart.
extern "C" bool pong_reset_enter();
extern "C" void pong_reset_leave();
extern "C" void native_adreno_set_restart(NativeAdrenoRestart,void *);

static bool pongHalt(uint32_t reg,uint32_t ack,uint32_t value)
{
    if(!wr(reg,value))return false;
    const uint64_t start=now(nullptr);
    do {
        if((rd(ack)&1u)==value && !gpu->poisoned)return true;
        IODelay(5);
    } while(!gpu->poisoned && now(nullptr)-start<100000);
    return false;
}

// The CP on a core that forgot everything: after a reset (below), and when it had no power (PongAdrenoCpResume). The ring starts empty
// after the fence `completed`. Lets interrupts in again at the end.
static IOReturn pongStartCp(NativeAdrenoRing *ring,uint32_t completed)
{
    if(!hardware_init() || rd(GEN7_CP_PROTECT_CNTL)!=11 || rd(GEN7_CP_RB_RPTR)!=0 ||
       rd(GEN7_CP_RB_WPTR)!=0 || faulted())return cp_error("reset hw init");
    // Firmware came from the pinned board input and passed the cold size checks.
    for(size_t i=4;i<PongAdrenoSqeFirmwareBytes;i++)
        gpu->gpu_cpu[0][i-4]=PongAdrenoSqeFirmware[i];
    __asm__ volatile("dsb sy" ::: "memory");
    if(ring->restart(completed) ||
       !wr64(GEN7_CP_BV_RB_RPTR_ADDR_LO,gpu->gpu_buffers[2].iova+8) ||
       !wr64(GEN7_CP_SQE_INSTR_BASE_LO,gpu->gpu_buffers[0].iova) ||
       !wr(GEN7_CP_SQE_CNTL,1))return cp_error("reset SQE");
    NativeAdrenoCpInit fresh;
    NativeAdrenoCpInitConfig config={gpu->gpu_buffers[0].iova,gpu->gpu_buffers[3].iova,1};
    uint32_t unused=0;
    if(fresh.run(&gpu->ops.registers,ring,&config,&unused,false) ||
       !wait_bootstrap(ring->writePointer(),"reset ME_INIT"))return cp_error("reset ME");
    // The cold ZAP session is still authorized. No duplicate PAS load.
    // Prove nonsecure execution by a polled scratch write without consuming
    // a user fence. The scheduler still owns the queued fence numbers.
    auto *scratch=reinterpret_cast<volatile uint32_t *>(gpu->gpu_cpu[4]);
    scratch[0]=0;
    const uint64_t addr=gpu->gpu_buffers[4].iova;
    uint32_t cmd[]={0,0,0,uint32_t(addr),uint32_t(addr>>32),0x7250abcd,0,0};
    if(AdrenoPM4Type7(0x66,1,cmd)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x3d,3,cmd+2)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x12,0,cmd+6)!=AdrenoPM4Success ||
       AdrenoPM4Type7(0x26,0,cmd+7)!=AdrenoPM4Success ||
       ring->submitUnfenced(cmd,8) ||
       !wait_bootstrap(ring->writePointer(),"reset nonsecure"))return cp_error("reset test");
    __asm__ volatile("dsb sy" ::: "memory");
    if(scratch[0]!=cmd[5] || faulted() || !wr(GEN7_RBBM_INT_CLEAR_CMD,rd(GEN7_RBBM_INT_0_STATUS)) ||
       gpu->poisoned || !pong_gpu_held_power())return cp_error("reset scratch");
    __atomic_fetch_and(&gpu->irq_gate,0x7fffffffu,__ATOMIC_SEQ_CST);
    if(gpu->irq.programMask(nullptr) || faulted())return cp_error("reset unmask");
    note("reset GX ready",0,completed);
    return kIOReturnSuccess;
}

static IOReturn pongRestartLocked(NativeAdrenoRing *ring,uint32_t completed)
{
    if(!gpu || ring!=&gpu->ring || !gpu->started || !gpu->irq_attached ||
       !pong_gpu_held_power() || faulted())return kIOReturnNotReady;
    if(!wr(GEN7_RBBM_INT_0_MASK,0) || rd(GEN7_RBBM_INT_0_MASK))return cp_error("reset mask");
    __atomic_fetch_or(&gpu->irq_gate,0x80000000u,__ATOMIC_SEQ_CST);
    const uint64_t start=now(nullptr);
    while(__atomic_load_n(&gpu->irq_gate,__ATOMIC_SEQ_CST)!=0x80000000u) {
        if(now(nullptr)-start>=100000)return cp_error("reset IRQ drain");
        IOSleep(1);
    }
    // gen7_gmu_pwrctrl_suspend's AHB fence and GX halt. Keep the live
    // CM3/HFI and CX fabric up. Do not power-cycle under a CPU-switched VM.
    const uint32_t fenceCtrl=rd(GEN7_GMU_AO_AHB_FENCE_CTRL);
    if(faulted() || !wr(GEN7_GMU_AHB_FENCE_STATUS_CLR,7) ||
       !wr(GEN7_GMU_AO_AHB_FENCE_CTRL,0) ||
       gpu->ops.registers.barrier(gpu->ops.registers.cookie) ||
       !pongHalt(GEN7_RBBM_GBIF_HALT,GEN7_RBBM_GBIF_HALT_ACK,1))
        return cp_error("reset GX halt");
    if(!wr(GEN7_RBBM_SW_RESET_CMD,1))return cp_error("reset assert");
    (void)rd(GEN7_RBBM_SW_RESET_CMD);
    IODelay(100);
    // Reads as 0xdeafbead whatever was written, so it says nothing. The read only orders the write.
    if(gpu->poisoned || !wr(GEN7_RBBM_SW_RESET_CMD,0) || ((void)rd(GEN7_RBBM_SW_RESET_CMD),gpu->poisoned) ||
       !pongHalt(GEN7_RBBM_GBIF_HALT,GEN7_RBBM_GBIF_HALT_ACK,0) ||
       !wr(GEN7_GMU_AO_AHB_FENCE_CTRL,fenceCtrl) || !pong_gpu_held_power())
        return cp_error("reset release");
    return pongStartCp(ring,completed);
}

static IOReturn pongRestart(void *,NativeAdrenoRing *ring,uint32_t completed)
{
    if(const char *why=pong_gx_stay())return cp_error(why,kIOReturnNotReady);
    if(!pong_reset_enter()) {
        pong_gx_allow();
        return kIOReturnBusy;
    }
    const auto rc=pongRestartLocked(ring,completed);
    if(rc)gpu->poisoned=true;
    pong_reset_leave();
    pong_gx_allow();
    return rc;
}
