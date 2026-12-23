// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongCameraCore.c. A private window of the apps SMMU for the camera's write engine: the eight streams that the
// stock tree gives to the image front ends (0x800, mask 0x460) see the frame buffers and nothing else.
// Same regime, survey and order of writes as the sound, Wi-Fi and sensor DSP routes of this port (Adsp/AudioRoute.h).
enum {SmrBase=0x800, S2crBase=0xc00, CbarBase=0x1000, Cba2rBase=0x1800, SmmuGroups=113, FirstBank=8, EndBank=72,
      CbSctlr=0, CbTcr2=0x10, CbTtbr0=0x20, CbTtbr1=0x28, CbTcr=0x30, CbMair0=0x38, CbMair1=0x3c, CbFsr=0x58, CbFar=0x60,
      CbTlbiAsid=0x610, CbTlbSync=0x7f0, CbTlbStatus=0x7f4, SmmuCr0=0, SmmuFaults=0x48};
#define CAM_STREAMS 0x800u
#define CAM_STREAM_MASK 0x460u
#define SMR_LIVE (1u<<31)
#define SMR_CAMERA (SMR_LIVE|CAM_STREAM_MASK<<16|CAM_STREAMS)
#define S2CR_FAULT 0x20000u
#define CB_STAGE1 0x1f300u          // CBAR: stage 1 only
#define CB_FAULT 0xc00001feu
#define ROUTE_TAG ((uint64_t)CAM_STREAMS<<48)       // the address space number: the stream number, as in the other routes
#define SMR(i) (SmrBase+4u*(i))
#define S2CR(i) (S2crBase+4u*(i))
#define CBAR(i) (CbarBase+4u*(i))
#define CBA2R(i) (Cba2rBase+4u*(i))
#define CB(i) ((128u+(i))*4096u)

// The one group and the one bank that may be written. Both 0 until a survey has found them free.
static struct {unsigned slot,bank;} claim;
static bool claimed_slot(void) {return claim.slot>=1 && claim.slot<=109;}
static bool claimed_bank(void) {return claim.bank>=FirstBank && claim.bank<EndBank;}
static bool smmu_allowed(uint32_t offset,bool write)
{
    if (claimed_slot() && (offset==SMR(claim.slot) || offset==S2CR(claim.slot))) return true;
    if (claimed_bank()) {
        if (offset==CBAR(claim.bank) || offset==CBA2R(claim.bank)) return true;
        if (offset/4096==128+claim.bank) switch (offset%4096) {
        case CbSctlr: case CbTcr2: case CbTcr: case CbMair0: case CbMair1: case CbFsr: return true;
        case CbTlbiAsid: case CbTlbSync: return write;
        case CbFar: case CbTlbStatus: return !write;
        }
    }
    if (write) return false;
    switch (offset) {case SmmuCr0: case 0x20: case 0x24: case 0x28: case SmmuFaults: return true;}
    if (offset>=SMR(0) && offset<SMR(SmmuGroups)) return true;
    if (offset>=S2CR(0) && offset<S2CR(SmmuGroups)) return true;
    if (offset>=CBAR(FirstBank) && offset<CBAR(EndBank)) return true;
    if (offset>=CBA2R(FirstBank) && offset<CBA2R(EndBank)) return true;
    return offset>=CB(FirstBank) && offset<CB(EndBank) && (offset%4096==CbSctlr || offset%4096==CbFsr);
}
bool cam_allowed_wide(unsigned window,uint32_t offset)
{
    return window==CamSmmu && claimed_bank() && (offset==CB(claim.bank)+CbTtbr0 || offset==CB(claim.bank)+CbTtbr1);
}
static bool wide(struct cam_state *c,uint32_t reg,uint64_t v,bool store)
{
    const uint32_t at=CB(claim.bank)+reg;
    uint64_t got=0;
    if (c->bad) return false;
    if (!cam_allowed_wide(CamSmmu,at)) return stop(c,"register is not on the list",CamSmmu,at,0,(uint32_t)v);
    if (store && cam_hw_write_wide(CamSmmu,at,v)) return stop(c,"write fault",CamSmmu,at,0,(uint32_t)v);
    if (cam_hw_read_wide(CamSmmu,at,&got)) return stop(c,"read fault",CamSmmu,at,0,0);
    return got==v || stop(c,"value did not stick",CamSmmu,at,(uint32_t)got,(uint32_t)v);
}
static bool is(struct cam_state *c,uint32_t reg,uint32_t mask,uint32_t want,const char *why) {return poll(c,CamSmmu,reg,mask,want,0,why);}

// ---- Page tables: 36-bit input, 4 KiB pages. What is not listed here faults. ----
static uint32_t frame_iova(const struct cam_state *c,unsigned slot) {return CAM_IOVA+slot*c->shape.step;}
static uint64_t descriptor(const struct cam_state *c,unsigned i,uint64_t base,unsigned slots)
{
    const struct cam_shape *g=&c->shape;
    if (i==CAM_IOVA>>30) return (base+CAM_LEAF)|3;
    for (unsigned s=0;s<slots;s++) {
        const unsigned first=512+(frame_iova(c,s)>>21&511);
        if (i>=first && i<first+g->tables) return (base+CAM_LEAF*(2+g->tables*s+i-first))|3;
    }
    if (i<1024) return 0;
    const unsigned slot=(i-1024)/(512*g->tables),leaf=(i-1024)%(512*g->tables);
    if (slot>=slots || leaf>=g->pieces) return 0;
    // Normal non-cacheable, inner shareable, accessed, not global, read and write, never executable.
    return (cam_hw_frame_page(c->sensor,slot,leaf/4)+CAM_LEAF*(leaf%4))|3ull<<53|0xf43;
}
CAM_ASSERT((CAM_IOVA>>30)==0 && (CAM_IOVA>>21&511)+CAM_SLOTS*8<=512,"all frames share the first two tables");
// The same walk that the SMMU makes. 0 if the address faults.
static uint64_t walk(const uint64_t *t,uint64_t base,unsigned bytes,uint64_t iova)
{
    if (iova>>36) return 0;
    uint64_t at=base;
    for (unsigned shift=30;;shift-=9) {
        if (at<base || at-base>=bytes) return 0;
        const uint64_t d=t[(at-base)/8+(iova>>shift&(shift==30 ? 63 : 511))];
        if ((d&3)!=3) return 0;
        at=d&0xffffff000ull;
        if (shift==12) return at|(iova&4095);
    }
}
static bool route_tables(struct cam_state *c,unsigned slots)
{
    uint64_t base=0;
    uint64_t *t=cam_hw_tables(c->sensor,&base);
    const struct cam_shape *g=&c->shape;
    const unsigned bytes=CAM_TABLE_MEMORY(c->sensor);
    if (!t || !base || (base&(CAM_CPU_PAGE-1)) || base>(1ull<<36)-bytes || !slots || slots>CAM_SLOTS)
        return stop(c,"no page tables",CamWindows,0,0,0);
    for (unsigned s=0;s<slots;s++) for (unsigned p=0;p<g->pages;p++) {
        const uint64_t pa=cam_hw_frame_page(c->sensor,s,p);
        if (!pa || (pa&(CAM_CPU_PAGE-1)) || pa>(1ull<<36)-CAM_CPU_PAGE || (pa+CAM_CPU_PAGE>base && pa<base+bytes))
            return stop(c,"frame memory is not usable",CamWindows,0,p,s);
    }
    for (unsigned i=0;i<bytes/8;i++) t[i]=i<CAM_TABLES(c->sensor)*512 ? descriptor(c,i,base,slots) : 0;
    cam_hw_flush(t,bytes);
    // Look at the result the way the hardware does: the frame's first and last byte, and the piece of 4 KiB on either side.
    for (unsigned s=0;s<CAM_SLOTS;s++) {
        const uint64_t v=frame_iova(c,s),end=v+g->frame-1;
        const bool used=s<slots;
        if (walk(t,base,bytes,v)!=(used ? cam_hw_frame_page(c->sensor,s,0) : 0) || walk(t,base,bytes,v-1) || walk(t,base,bytes,v+g->pieces*CAM_LEAF) ||
            walk(t,base,bytes,end)!=(used ? cam_hw_frame_page(c->sensor,s,(g->frame-1)/CAM_CPU_PAGE)+(g->frame-1)%CAM_CPU_PAGE : 0))
            return stop(c,"page tables are wrong",CamWindows,0,s,0);
    }
    c->pipe.tables=base;
    return true;
}

// ---- Finding and holding the bank ----
static bool route_anchors(struct cam_state *c)
{
    static const struct {uint32_t reg,want;} fixed[]={{0x20,0x4c017e71},{0x24,0x6000004b},{0x28,0x5111},{SmmuFaults,0},
        {SMR(0),0x80000000},{S2CR(0),73},{SMR(112),0x800000e0},{S2CR(112),74},{SMR(111),0x800005b6},{S2CR(111),6},{SMR(110),0x800005a3},{S2CR(110),7}};
    is(c,SmmuCr0,CAM_SMMU_CR0_MASK,CAM_SMMU_CR0,"SMMU control is not as at the handoff");
    for (unsigned i=0;i<sizeof fixed/sizeof *fixed;i++) is(c,fixed[i].reg,~0u,fixed[i].want,"SMMU is not as the other drivers know it");
    return !c->bad;
}
// Every group once. Finds a free group (only if we have none), checks that no other group covers a camera stream, and
// that no group but ours leads to our bank.
static bool route_survey(struct cam_state *c,bool live)
{
    bool used[256]={false};
    const unsigned skip=cam_hw_route_skip();
    unsigned free=0;
    if (!route_anchors(c)) return false;
    for (unsigned i=109;i;i--) {
        const uint32_t m=rd(c,CamSmmu,SMR(i)),r=rd(c,CamSmmu,S2CR(i));
        if (c->bad) return false;
        if (m==~0u || (r&0x30000)==0x30000) return stop(c,"SMMU group is unreadable",CamSmmu,SMR(i),m,r);
        if (live && i==claim.slot) {
            if (m!=SMR_CAMERA || r!=claim.bank) return stop(c,"our SMMU group changed",CamSmmu,SMR(i),m,SMR_CAMERA);
        } else if (m&SMR_LIVE) {
            if (!((m^CAM_STREAMS)&0xffff&~((m>>16&0x7fff)|CAM_STREAM_MASK))) return stop(c,"a camera stream is already routed",CamSmmu,SMR(i),m,0);
            if (!(r&0x30000)) used[r&255]=true;
        } else if (!free && i!=skip && !m && r==S2CR_FAULT) free=i;
    }
    if (live) return !used[claim.bank] || stop(c,"another stream leads to our bank",CamSmmu,CBAR(claim.bank),claim.bank,0);
    if (!free) return stop(c,"no free SMMU group",CamSmmu,SMR(0),0,0);
    claim.slot=0;
    if (c->pipe.parked && claimed_bank()) {             // ours from an earlier run, switched off
        const unsigned cb=CB(claim.bank);
        if (used[claim.bank]) return stop(c,"another stream leads to our bank",CamSmmu,CBAR(claim.bank),claim.bank,0);
        is(c,CBAR(claim.bank),~0u,CB_STAGE1,"our SMMU bank changed");
        is(c,CBA2R(claim.bank),~0u,1,"our SMMU bank changed");
        is(c,cb+CbSctlr,~0u,0,"our SMMU bank changed");
        is(c,cb+CbFsr,CB_FAULT,0,"our SMMU bank has a fault");
    } else {
        claim.bank=0;
        for (unsigned b=FirstBank;b<EndBank && !claim.bank && !c->bad;b++)
            if (!used[b] && !rd(c,CamSmmu,CBAR(b)) && !rd(c,CamSmmu,CBA2R(b)) && !(rd(c,CamSmmu,CB(b)+CbSctlr)&0x61) &&
                !(rd(c,CamSmmu,CB(b)+CbFsr)&CB_FAULT)) claim.bank=b;
        if (!c->bad && !claim.bank) return stop(c,"no free SMMU bank",CamSmmu,CBAR(FirstBank),0,0);
    }
    if (c->bad) return false;
    claim.slot=free;
    c->pipe.slot=claim.slot;
    c->pipe.bank=claim.bank;
    return true;
}
#define TCR2_VALUE 0x38011u         // 36-bit output, 16-bit ASID
#define TCR_VALUE 0x809c351cu       // 36-bit input, 4 KiB pages, second table base off
#define MAIR_VALUE 0xff44u          // attribute 0: normal, not cached
#define SCTLR_VALUE 0x1027u         // on, and a bad access is refused at once and recorded, without an interrupt
#define SCTLR_MASK (~0x1006u)
static bool route_image(struct cam_state *c,bool on)
{
    const uint32_t cb=CB(claim.bank);
    static const char *const why="SMMU bank does not hold our settings";
    is(c,CBAR(claim.bank),~0u,CB_STAGE1,why);
    is(c,CBA2R(claim.bank),~0u,1,why);
    is(c,cb+CbTcr2,~0x60u,TCR2_VALUE,why);
    is(c,cb+CbTcr,~0u,TCR_VALUE,why);
    is(c,cb+CbMair0,~0u,MAIR_VALUE,why);
    is(c,cb+CbMair1,~0u,0,why);
    is(c,cb+CbFsr,CB_FAULT,0,"our SMMU bank has a fault");
    is(c,cb+CbSctlr,on ? SCTLR_MASK : ~0u,on ? SCTLR_VALUE&SCTLR_MASK : 0,why);
    return wide(c,CbTtbr0,c->pipe.tables|ROUTE_TAG,false) && wide(c,CbTtbr1,ROUTE_TAG,false);
}
static bool route_sync(struct cam_state *c)
{
    wr(c,CamSmmu,CB(claim.bank)+CbTlbiAsid,CAM_STREAMS);
    wr(c,CamSmmu,CB(claim.bank)+CbTlbSync,~0u);
    return poll(c,CamSmmu,CB(claim.bank)+CbTlbStatus,~0u,0,20000,"SMMU did not finish");
}
static void route_note(struct cam_state *c)
{
    struct cam_item_state *s=&c->item[CamItemRoute];
    s->now[0]=rd(c,CamSmmu,SMR(c->pipe.slot));
    s->now[1]=rd(c,CamSmmu,S2CR(c->pipe.slot));
    s->now[2]=rd(c,CamSmmu,CB(c->pipe.bank)+CbSctlr);
}
static bool route_install(struct cam_state *c)
{
    if (!route_survey(c,false)) return false;
    struct cam_item_state *s=&c->item[CamItemRoute];
    const uint32_t cb=CB(claim.bank);
    s->before[0]=0;s->before[1]=S2CR_FAULT;s->before[2]=0;
    s->known=s->touched=true;
    set(c,CamSmmu,cb+CbSctlr,0,~0u);
    set(c,CamSmmu,CBA2R(claim.bank),1,~0u);
    set(c,CamSmmu,CBAR(claim.bank),CB_STAGE1,~0u);
    set(c,CamSmmu,cb+CbTcr2,TCR2_VALUE,~0x60u);
    set(c,CamSmmu,cb+CbTcr,TCR_VALUE,~0u);
    wide(c,CbTtbr0,c->pipe.tables|ROUTE_TAG,true);
    wide(c,CbTtbr1,ROUTE_TAG,true);
    set(c,CamSmmu,cb+CbMair0,MAIR_VALUE,~0u);
    set(c,CamSmmu,cb+CbMair1,0,~0u);
    if (!route_image(c,false) || !route_sync(c) || !route_image(c,false)) return false;
    set(c,CamSmmu,cb+CbSctlr,SCTLR_VALUE,SCTLR_MASK);
    if (!route_image(c,true) || !route_anchors(c)) return false;
    // The group last: from here on the camera's streams lead into the bank, which is already complete.
    is(c,SMR(claim.slot),~0u,0,"SMMU group was taken");
    set(c,CamSmmu,S2CR(claim.slot),claim.bank,~0u);
    set(c,CamSmmu,SMR(claim.slot),SMR_CAMERA,~0u);
    route_note(c);
    return route_survey(c,true) && route_image(c,true);
}
// Complete once more, right before the write engine is switched on.
static bool route_check(struct cam_state *c) {return route_survey(c,true) && route_image(c,true);}
static bool route_look(struct cam_state *c)
{
    const bool ok=route_survey(c,false);
    claim.slot=0;
    if (!c->pipe.parked) claim.bank=0;
    return ok;
}
// Only after the camera's power is off. An unfinished install is taken back the same way.
static bool route_withdraw(struct cam_state *c)
{
    if (!claimed_slot() || !claimed_bank()) return stop(c,"no SMMU group is ours",CamSmmu,0,claim.slot,claim.bank);
    const uint32_t cb=CB(claim.bank),m=rd(c,CamSmmu,SMR(claim.slot)),r=rd(c,CamSmmu,S2CR(claim.slot));
    if (c->bad) return false;
    if ((m && m!=SMR_CAMERA) || (r!=claim.bank && r!=S2CR_FAULT)) return stop(c,"our SMMU group changed",CamSmmu,SMR(claim.slot),m,SMR_CAMERA);
    if (m) set(c,CamSmmu,SMR(claim.slot),0,~0u);
    if (r!=S2CR_FAULT) set(c,CamSmmu,S2CR(claim.slot),S2CR_FAULT,~0u);
    set(c,CamSmmu,cb+CbSctlr,0,~0u);
    route_sync(c);
    wide(c,CbTtbr0,0,true);
    wide(c,CbTtbr1,0,true);
    if (c->bad) return false;
    // The bank keeps its type, as the sound driver does it, and is used again next time.
    c->pipe.parked=rd(c,CamSmmu,CBAR(claim.bank))==CB_STAGE1 && rd(c,CamSmmu,CBA2R(claim.bank))==1;
    if (!c->bad) claim.slot=0;
    return !c->bad;
}
// The other drivers that take groups and banks hold the same lease meanwhile.
static bool route(struct cam_state *c,bool (*what)(struct cam_state *))
{
    if (c->bad) return false;
    if (!cam_hw_route_lease()) return stop(c,"the SMMU is held by another driver",CamSmmu,0,0,0);
    const bool ok=what(c);
    cam_hw_route_unlease();
    return ok;
}
// An access outside the frame was refused. It is counted, its address kept, and the operation ends.
static bool route_healthy(struct cam_state *c)
{
    struct cam_pipe *p=&c->pipe;
    if (c->bad || !c->item[CamItemRoute].touched) return !c->bad;
    const uint32_t f=rd(c,CamSmmu,CB(claim.bank)+CbFsr)&CB_FAULT,g=rd(c,CamSmmu,SmmuFaults);
    if (c->bad) return false;
    if (g) {p->global_fault=g;return stop(c,"the SMMU refused a stream without an owner",CamSmmu,SmmuFaults,g,0);}
    if (!f) return true;
    p->faults++;
    p->fault_status=f;
    p->fault_address=rd(c,CamSmmu,CB(claim.bank)+CbFar);
    wr(c,CamSmmu,CB(claim.bank)+CbFsr,f);
    return stop(c,"the write engine left its frame",CamSmmu,p->fault_address,f,0);
}
