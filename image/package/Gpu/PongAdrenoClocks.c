/* SPDX-License-Identifier: GPL-2.0-only */
/* Numbers and orders of steps from Nothing's kernel for this chip.
 * Copyright (c) 2002,2007-2021, The Linux Foundation. All rights reserved.
 * Copyright (c) 2022 Qualcomm Innovation Center, Inc. All rights reserved.
 */
/* Cape clock and GDSC hardware facts from Nothing's gpucc-waipio.c,
 * gcc-waipio.c, gdsc-regulator.c and Pong's live DT. No A642L/A740 offsets.
 */
#include "PongAdrenoClocks.h"
static int rd(const PongClockOps *io,PongClockWindow window,uint32_t at,uint32_t *value)
{
    size_t bytes=window==PongClockGpucc?0xa000:0x1f4200;
    if ((window!=PongClockGpucc && window!=PongClockGcc) || (at&3) || at>bytes-4) return 1;
    return io->read32(io->cookie,window,at,value);
}
static int update(const PongClockOps *io,PongClockWindow window,uint32_t at,
    uint32_t mask,uint32_t value,PongClockResult *r)
{
    uint32_t current;
    if (rd(io,window,at,&current)) return 1;
    uint32_t wanted=(current&~mask)|(value&mask);
    if (wanted==current) return 0;
    r->window=window;r->offset=at;r->value=wanted;++r->writes;
    return io->write32(io->cookie,window,at,wanted) || io->barrier(io->cookie);
}
static PongClockStatus poll(const PongClockOps *io,PongClockWindow window,uint32_t at,
    uint32_t mask,uint32_t wanted,unsigned max_us,PongClockResult *r)
{
    uint64_t begin,last,now;
    if (io->now_us(io->cookie,&begin)) return PongClockIo;
    last=begin;
    for (unsigned i=0;i<max_us;i++) {
        if (io->now_us(io->cookie,&now) || now<last) return PongClockIo;
        last=now;
        if (now-begin>=max_us) return PongClockTimeout;
        uint32_t value;
        if (rd(io,window,at,&value)) return PongClockIo;
        r->window=window;r->offset=at;r->value=value;++r->polls;
        if ((value&mask)==wanted) return PongClockSuccess;
        if (io->wait_us(io->cookie,1)) return PongClockIo;
    }
    return PongClockTimeout;
}
/* Cape GCC and SM8450 GPUCC, in request order. CFG is also needed for
 * the cold GPUCC snapshot. Both HALT types wait for CLK_OFF to clear. */
const PongCxBranch PongCxBranches[PongCxBranchCount]={
    {PongClockGcc,   0x81004,PongHaltVoted}, /* CFG_AHB */
    {PongClockGcc,   0x81010,PongHaltVoted}, /* MEMNOC_GFX */
    {PongClockGcc,   0x81018,PongHaltDelay}, /* SNOC_DVM_GFX */
    {PongClockGpucc, 0x9004, PongHaltVoted}, /* CXO_AON */
    {PongClockGpucc, 0x9144, PongHalt},      /* CXO */
    {PongClockGpucc, 0x93e8, PongHalt},      /* HUB_AON */
    {PongClockGpucc, 0x913c, PongHalt},      /* CX_GMU */
    {PongClockGpucc, 0x9148, PongHalt},      /* HUB_CX_INT */
    {PongClockGpucc, 0x911c, PongHaltDelay}, /* AHB */
    {PongClockGpucc, 0x7000, PongHaltVoted}, /* HLOS1_GPU_SMMU */
};
PongClockStatus PongAdrenoWaitCxBranch(const PongClockOps *io,unsigned index,PongClockResult *r)
{
    if (!io || !io->read32 || !io->wait_us || !io->now_us || !r || index>=PongCxBranchCount)
        return PongClockArgument;
    const PongCxBranch *b=&PongCxBranches[index];
    if (b->halt==PongHaltDelay)
        return io->wait_us(io->cookie,10)?PongClockIo:PongClockSuccess;
    /* clk_branch_wait uses 200 attempts with 1 us between samples.
     * Start the elapsed-time guard only on a miss to keep IRQ checks cheap. */
    uint64_t begin=0,last=0;
    for (unsigned i=0;i<200;i++) {
        if (i) {
            uint64_t now;
            if (io->now_us(io->cookie,&now) || now<last) return PongClockIo;
            if (now-begin>=200) return PongClockTimeout;
            last=now;
        }
        uint32_t value;
        if (rd(io,b->window,b->offset,&value)) return PongClockIo;
        r->window=b->window;r->offset=b->offset;r->value=value;++r->polls;
        if (!(value&0x80000000u)) return PongClockSuccess;
        if (!i) {
            if (io->now_us(io->cookie,&begin)) return PongClockIo;
            last=begin;
        }
        if (io->wait_us(io->cookie,1)) return PongClockIo;
    }
    return PongClockTimeout;
}
static PongClockStatus branch(const PongClockOps *io,unsigned index,
    PongClockState *state,PongClockResult *r)
{
    const PongCxBranch *b=&PongCxBranches[index];
    uint32_t before;
    if (rd(io,b->window,b->offset,&before)) return PongClockIo;
    state->before[index]=before;
    if (!(before&1)) {
        r->window=b->window;r->offset=b->offset;r->value=before|1;++r->writes;
        if (io->write32(io->cookie,b->window,b->offset,r->value) || io->barrier(io->cookie))
            return PongClockIo;
    }
    PongClockStatus status=PongAdrenoWaitCxBranch(io,index,r);
    /* Bit 0 is only evidence for undoing a request. DELAY has no such
     * evidence, even if r->value still contains the intended write. */
    if (!status && b->halt!=PongHaltDelay && !(before&1) && (r->value&1))
        state->changed|=1u<<index;
    return status;
}
static PongClockStatus source(const PongClockOps *io,uint32_t cmd,uint32_t cfg,PongClockResult *r)
{
    uint32_t value;
    if (rd(io,PongClockGpucc,cmd,&value)) return PongClockIo;
    if (value&1) return PongClockBusy;
    /* Force the existing root on while changing only its SRC/DIV/MODE/HW
     * fields, update, then release the temporary force after active branches
     * are enabled by the caller below. All masters remain stopped.
     */
    if (update(io,PongClockGpucc,cmd,2,2,r)) return PongClockIo;
    PongClockStatus s=poll(io,PongClockGpucc,cmd,0x80000000,0,500,r);
    if (s) return s;
    if (update(io,PongClockGpucc,cmd+4,0x10371f,cfg,r) ||
        update(io,PongClockGpucc,cmd,1,1,r)) return PongClockIo;
    return poll(io,PongClockGpucc,cmd,1,0,500,r);
}
/* gpu_cc_cape_fixup + clk_lucid_evo_pll_configure, with the LUCID_OLE
 * register layout used by the actual qcom,cape-gpucc DT node. GPLL0 can
 * clock the GMU while both GPU PLLs are unconfigured; a working HFI then
 * says nothing about the CP's GX clock. Initialize the PLLs before handing
 * rate control to the GMU. As in the vendor driver, preserve a running PLL.
 */
static PongClockStatus cape_pll(const PongClockOps *io,uint32_t base,
    uint32_t l,uint32_t alpha,PongClockResult *r)
{
    uint32_t mode,opmode;
    if(rd(io,PongClockGpucc,base,&mode) || rd(io,PongClockGpucc,base+4,&opmode))return PongClockIo;
    if((mode&1) && (opmode&1))return PongClockSuccess;
    const uint32_t offsets[]={0x10,0x14,0x20,0x24,0x28,0x1c,0x30,0x34,0x38};
    const uint32_t values[]={0x44440000u|l,alpha,0x20485699,0x00182261,0x82aa299c,5,3,0x9000,0x34};
    for(unsigned i=0;i<sizeof(offsets)/sizeof(offsets[0]);i++)
        if(update(io,PongClockGpucc,base+offsets[i],~0u,values[i],r))return PongClockIo;
    /* Vendor skips zero USER_CTL/TEST_CTL values; retain their reset and
     * firmware-owned bits. Leave output disabled in STANDBY with RESET_N
     * asserted. GMU firmware owns enabling/rate changes after HFI START.
     */
    if(update(io,PongClockGpucc,base,1,0,r) ||
       update(io,PongClockGpucc,base+4,~0u,0,r) ||
       update(io,PongClockGpucc,base,4,4,r))return PongClockIo;
    return PongClockSuccess;
}
/* GMU 300 MHz/1.5, HUB 300 MHz/2, TCXO/1 */
static const struct {uint32_t cmd,cfg;} roots[]={{0x9318,0x100602},{0x93ec,0x100603},{0x9010,0x100001}};
PongClockStatus PongAdrenoEnableCxClocks(const PongClockOps *io,
    PongClockState *state,PongClockResult *r)
{
    if (!r) return PongClockArgument;
    *r=(PongClockResult){0};r->resources_must_retain=1;
    if (!io || !state || !io->read32 || !io->write32 || !io->barrier ||
        !io->now_us || !io->wait_us || !io->prerequisites) return PongClockArgument;
    if (state->poisoned) return PongClockPoisoned;
    if (state->attempted || state->ready) return PongClockBusy;
    if (io->prerequisites(io->cookie)) return PongClockPrerequisite;
    uint32_t cx;
    if (rd(io,PongClockGpucc,0x9108,&cx)) return PongClockIo;
    if (cx&2) return PongClockBusy; /* existing hardware power owner */
    state->attempted=1;r->phase=1;
    PongClockStatus status=PongClockIo;
    /* DT CLK_DIS_WAIT=8, retain-regs, software controlled CX. The actual
     * power status belongs to separate HW_CTRL0x953c, not GDSCR bit31.
     */
    if (update(io,PongClockGpucc,0x9108,0xf007,0x8000,r) ||
        io->wait_us(io->cookie,1)) goto failed;
    status=poll(io,PongClockGpucc,0x953c,0x80000000,0x80000000,1000,r);
    if (status) goto failed;
    status=PongClockIo;
    if (update(io,PongClockGpucc,0x9108,0x800,0x800,r) ||
        io->wait_us(io->cookie,2)) goto failed;
    r->phase=2;
    if (update(io,PongClockGcc,0x62000,(1u<<15)|(1u<<16),(1u<<15)|(1u<<16),r) ||
        io->wait_us(io->cookie,10)) goto failed;
    for (unsigned i=0;i<PongCxFirstGpucc;i++) {
        status=branch(io,i,state,r);
        if (status) goto failed;
    }
    r->phase=3;
    status=cape_pll(io,0,0x1d,0xb000,r);if(status)goto failed;
    status=cape_pll(io,0x1000,0x34,0x1555,r);if(status)goto failed;
    /* Final Cape GPUCC probe write, before any GMU/GX rate requests. */
    if(update(io,PongClockGpucc,0x9534,~0u,0,r)){status=PongClockIo;goto failed;}
    for (unsigned i=0;i<3;i++) {
        status=source(io,roots[i].cmd,roots[i].cfg,r);
        if (status) goto failed;
    }
    r->phase=4;
    for (unsigned i=PongCxFirstGpucc;i<PongCxBranchCount;i++) {
        status=branch(io,i,state,r);
        if (status) goto failed;
    }
    r->phase=5;status=PongClockIo;
    for (unsigned i=0;i<3;i++) if (update(io,PongClockGpucc,roots[i].cmd,2,0,r)) goto failed;
    if (io->prerequisites(io->cookie)) {status=PongClockPrerequisite;goto failed;}
    state->ready=1;r->phase=6;return PongClockSuccess;
failed:
    state->poisoned=1;return status;
}
/* CX_GMU, HUB_AON and HUB_CX_INT: clk_branch2_aon_ops, which has no way to turn a clock off. Without HUB_AON the next read of the GPUCC
 * itself never ended (on the phone: the watchdog after 32 s). */
static int stays(unsigned i)
{
    return PongCxBranches[i].window==PongClockGpucc && (PongCxBranches[i].offset==0x913c || PongCxBranches[i].offset==0x93e8 ||
        PongCxBranches[i].offset==0x9148);
}
/* clk_bulk_disable_unprepare() and then the GDSC, as in gen7_gmu_power_off(). The GDSC's other bits stay, its RETAIN_FF among them. */
PongClockStatus PongAdrenoDisableCxClocks(const PongClockOps *io,PongClockState *state,PongClockResult *r)
{
    if (!r) return PongClockArgument;
    *r=(PongClockResult){0};r->resources_must_retain=1;
    if (!io || !state || !io->read32 || !io->write32 || !io->barrier || !io->now_us || !io->wait_us)
        return PongClockArgument;
    state->ready=0;r->phase=1;
    uint32_t cx;
    if (rd(io,PongClockGpucc,0x953c,&cx)) return PongClockIo;
    if (cx&0x80000000u) {
        for (unsigned i=PongCxBranchCount;i>PongCxCfg+1;i--)
            if (!stays(i-1) && update(io,PongCxBranches[i-1].window,PongCxBranches[i-1].offset,1,0,r)) return PongClockIo;
        r->phase=2;
        /* clk_rcg2_shared_disable(): the clocks that stay on run from the crystal before GPLL0 goes, and the next start finds roots that can
         * switch. The GMU's may have lost its source with the GMU, and nobody needs it now; without the hub's nothing here would answer. */
        for (unsigned i=0;i<2;i++) {
            const PongClockStatus status=source(io,roots[i].cmd,0,r);
            if (status==PongClockIo || update(io,PongClockGpucc,roots[i].cmd,2,0,r)) return PongClockIo;
            if (status && i) return status;
        }
    }
    r->phase=3;
    if (update(io,PongClockGcc,0x62000,(1u<<15)|(1u<<16),0,r) ||
        update(io,PongClockGpucc,0x9108,1,1,r)) return PongClockIo;
    const PongClockStatus status=poll(io,PongClockGpucc,0x953c,0x80000000,0,10000,r);
    if (!status) r->phase=4;
    return status;
}
