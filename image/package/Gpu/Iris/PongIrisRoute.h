// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by PongIrisCore.c. A private window of the apps SMMU for the video block's two streams (stock tree and Linux: 0x2180 and
// 0x2187, mask 0x400), and the memory that is mapped in it. Whatever is not one of our buffers faults.
// Same regime, survey and order of writes as the camera's route (PongCameraRoute.h), with two groups that lead to one bank.
#include "QcomIrisIova.h"
enum {SmrBase=0x800, S2crBase=0xc00, CbarBase=0x1000, Cba2rBase=0x1800, SmmuGroups=113, FirstBank=8, EndBank=72,
      CbSctlr=0, CbTcr2=0x10, CbTtbr0=0x20, CbTtbr1=0x28, CbTcr=0x30, CbMair0=0x38, CbMair1=0x3c, CbFsr=0x58, CbFar=0x60,
      CbTlbiAsid=0x610, CbTlbSync=0x7f0, CbTlbStatus=0x7f4, SmmuCr0=0, SmmuFaults=0x48};
#define IRIS_TAG 0x2180u            // the address space number: the first stream's number, as in the other routes
#define IRIS_STREAM_MASK 0x400u
#define SMR_LIVE (1u<<31)
static const uint32_t route_ids[2]={0x2180,0x2187};
#define SMR_IRIS(n) (SMR_LIVE|IRIS_STREAM_MASK<<16|route_ids[n])
#define S2CR_FAULT 0x20000u
#define CB_STAGE1 0x1f300u          // CBAR: stage 1 only
#define CB_FAULT 0xc00001feu
#define ROUTE_TAG ((uint64_t)IRIS_TAG<<48)
#define SMR(i) (SmrBase+4u*(i))
#define S2CR(i) (S2crBase+4u*(i))
#define CBAR(i) (CbarBase+4u*(i))
#define CBA2R(i) (Cba2rBase+4u*(i))
#define CB(i) ((128u+(i))*4096u)

// ---- The two groups and the one bank that may be written. 0 until a survey has found them free. ----
static struct {unsigned slot[2],bank;} claim;
static bool claimed_slot(unsigned n) {return claim.slot[n]>=1 && claim.slot[n]<=109;}
static bool claimed_bank(void) {return claim.bank>=FirstBank && claim.bank<EndBank;}
static bool smmu_allowed(uint32_t offset,bool write)
{
    for (unsigned n=0;n<2;n++) if (claimed_slot(n) && (offset==SMR(claim.slot[n]) || offset==S2CR(claim.slot[n]))) return true;
    if (claimed_bank()) {
        if (offset==CBAR(claim.bank) || offset==CBA2R(claim.bank)) return true;
        if (offset/4096==128+claim.bank) switch (offset%4096) {
        case CbSctlr: case CbTcr2: case CbTcr: case CbMair0: case CbMair1: case CbFsr: return true;
        case CbTlbiAsid: case CbTlbSync: return write;
        case CbFar: case CbTlbStatus: return !write;
        default: return false;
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
bool iris_allowed_wide(unsigned window,uint32_t offset)
{
    return window==IrisSmmu && claimed_bank() && (offset==CB(claim.bank)+CbTtbr0 || offset==CB(claim.bank)+CbTtbr1);
}
static bool wide(struct iris_state *c,uint32_t reg,uint64_t v,bool store)
{
    const uint32_t at=CB(claim.bank)+reg;
    uint64_t got=0;
    if (c->bad) return false;
    if (!iris_allowed_wide(IrisSmmu,at)) return stop(c,"register is not on the list",IrisSmmu,at,0,(uint32_t)v);
    if (store && iris_hw_write_wide(IrisSmmu,at,v)) return stop(c,"write fault",IrisSmmu,at,0,(uint32_t)v);
    if (iris_hw_read_wide(IrisSmmu,at,&got)) return stop(c,"read fault",IrisSmmu,at,0,0);
    return got==v || stop(c,"value did not stick",IrisSmmu,at,(uint32_t)got,(uint32_t)v);
}
static bool is(struct iris_state *c,uint32_t reg,uint32_t mask,uint32_t want,const char *why) {return poll(c,IrisSmmu,reg,mask,want,0,why);}

// ---- Memory and page tables: 36-bit input, 4 KiB pages. Table 0 is level 1, tables 1 to 4 are level 2 for the four GiB that a
// 32-bit address reaches, the others are given out for 2 MiB each and stay where they are. The addresses in use are as many as the
// tables can map, so tables never run out. An operation unmaps nothing before the block is without power. A stream's memory goes
// while the firmware runs: its entries are cleared, our bank's TLB is emptied, and only when the SMMU says that this is done the
// memory is given back. ----
enum {BufferFree, BufferMapped, BufferLeaving};
struct buffer {void *cpu,*handle; uint32_t iova,bytes,state;};
static struct {
    uint64_t *tables; void *handle;
    struct qcom_iris_iova space;
    struct buffer list[IRIS_MOST_BUFFERS]; unsigned count;
    uint16_t leaf_table[2048]; unsigned tables_used;
    uint64_t now; unsigned leaving;     // bytes taken, and buffers that wait for the TLB
} memory;
enum {LeafTables=5, MostTables=IRIS_TABLE_MEMORY/IRIS_LEAF};
static uint64_t table_page(unsigned table)
{
    return iris_hw_memory_page(memory.handle,table/(IRIS_CPU_PAGE/IRIS_LEAF))+table%(IRIS_CPU_PAGE/IRIS_LEAF)*IRIS_LEAF;
}
static bool usable(uint64_t pa) {return pa>=iris_hw_memory_start() && !(pa&(IRIS_CPU_PAGE-1)) && pa<=(1ull<<36)-IRIS_CPU_PAGE;}
static bool memory_open(struct iris_state *c)
{
    memset(&memory,0,sizeof memory);
    qcom_iris_iova_init(&memory.space,QCOM_IRIS_IOVA_BASE,QCOM_IRIS_IOVA_BASE+((MostTables-LeafTables)<<21));
    memory.tables=iris_hw_memory(IRIS_TABLE_MEMORY,IrisMemoryCached,&memory.handle);
    if (!memory.tables) return stop(c,"no memory for page tables",IrisWindows,0,0,0);
    for (unsigned p=0;p<IRIS_TABLE_MEMORY/IRIS_CPU_PAGE;p++)
        if (!usable(iris_hw_memory_page(memory.handle,p))) return stop(c,"page table memory is not usable",IrisWindows,0,p,0);
    for (unsigned g=0;g<4;g++) memory.tables[g]=table_page(1+g)|3;
    memory.tables_used=LeafTables;
    iris_hw_flush(memory.tables,IRIS_TABLE_MEMORY);
    return true;
}
static bool map(struct iris_state *c,uint32_t iova,uint64_t pa)       // one page of 16 KiB: four entries of one table
{
    if (!usable(pa) || (iova&(IRIS_CPU_PAGE-1))) return stop(c,"memory is not usable",IrisWindows,0,iova,0);
    uint16_t *t=&memory.leaf_table[iova>>21];
    if (!*t) {
        if (memory.tables_used>=MostTables) return stop(c,"no page table left",IrisWindows,0,iova,0);
        *t=(uint16_t)memory.tables_used++;
        uint64_t *up=&memory.tables[512*(1+(iova>>30))+(iova>>21&511)];
        *up=table_page(*t)|3;
        iris_hw_flush(up,8);
    }
    uint64_t *leaf=&memory.tables[512u**t+(iova>>12&511)];
    for (unsigned i=0;i<IRIS_CPU_PAGE/IRIS_LEAF;i++) {
        if (leaf[i]) return stop(c,"address is mapped twice",IrisWindows,0,iova+i*IRIS_LEAF,0);
        // Normal non-cacheable, inner shareable, accessed, not global, read and write, never executable.
        leaf[i]=(pa+i*IRIS_LEAF)|3ull<<53|0xf43;
    }
    iris_hw_flush(leaf,IRIS_CPU_PAGE/IRIS_LEAF*8);
    return true;
}
// The same walk that the SMMU makes. 0 if the address faults.
static uint64_t walk(uint32_t iova)
{
    const uint64_t *t=memory.tables;
    if ((t[iova>>30]&3)!=3) return 0;
    const uint64_t mid=t[512*(1+(iova>>30))+(iova>>21&511)];
    const unsigned leaf=memory.leaf_table[iova>>21];
    if ((mid&3)!=3 || !leaf || (mid&0xffffff000ull)!=table_page(leaf)) return 0;
    const uint64_t d=t[512*leaf+(iova>>12&511)];
    return (d&3)==3 ? (d&0xffffff000ull)|(iova&(IRIS_LEAF-1)) : 0;
}
// From here on the block finds nothing at these addresses, apart from what its TLB still remembers.
static void buffer_drop(struct buffer *b)
{
    if (b->state!=BufferMapped) return;
    for (uint32_t at=0;at<b->bytes;at+=IRIS_CPU_PAGE) {
        const unsigned table=memory.leaf_table[(b->iova+at)>>21];
        if (!table) continue;
        uint64_t *leaf=&memory.tables[512u*table+((b->iova+at)>>12&511)];
        for (unsigned i=0;i<IRIS_CPU_PAGE/IRIS_LEAF;i++) leaf[i]=0;
        iris_hw_flush(leaf,IRIS_CPU_PAGE/IRIS_LEAF*8);
    }
    b->state=BufferLeaving;
    memory.leaving++;
}
static bool route_sync(struct iris_state *c);
// Gives back what was dropped. If the SMMU does not answer, nothing is given back and everything stops.
static void buffer_sweep(struct iris_state *c)
{
    if (!memory.leaving || c->bad) return;
    const uint64_t from=iris_hw_ns();
    if (c->routed && !route_sync(c)) return;
    const uint32_t us=(uint32_t)((iris_hw_ns()-from)/1000);
    if (us>c->sync_us) c->sync_us=us;
    c->unmaps++;
    for (unsigned i=0;i<memory.count;i++) {
        struct buffer *b=&memory.list[i];
        if (b->state!=BufferLeaving) continue;
        iris_hw_memory_free(b->handle);
        qcom_iris_iova_free(&memory.space,b->iova,b->bytes);
        memory.now-=b->bytes;
        *b=(struct buffer){0};
    }
    while (memory.count && memory.list[memory.count-1].state==BufferFree) memory.count--;
    memory.leaving=0;
}
// NULL with a reason: there is no more, and nothing has changed. NULL without one: something is wrong, c->bad is set.
static struct buffer *buffer_try(struct iris_state *c,uint32_t bytes,uint32_t align,enum iris_memory kind,const char **why)
{
    unsigned n=0;
    *why=NULL;
    if (c->bad) return NULL;
    while (n<memory.count && memory.list[n].state!=BufferFree) n++;
    if (!bytes || bytes>(256u<<20) || n>=IRIS_MOST_BUFFERS) {*why="too many buffers, or one too large";return NULL;}
    const uint32_t whole=(bytes+IRIS_CPU_PAGE-1)&~(IRIS_CPU_PAGE-1);
    if (memory.now+whole>IRIS_MOST_MEMORY) {*why="more memory than video may take";return NULL;}
    const uint32_t iova=qcom_iris_iova_alloc(&memory.space,whole,align<IRIS_CPU_PAGE ? IRIS_CPU_PAGE : align);
    if (!iova) {*why="no video address space left";return NULL;}
    void *handle=NULL,*cpu=iris_hw_memory(whole,kind,&handle);
    if (!handle) {
        qcom_iris_iova_free(&memory.space,iova,whole);
        *why="no memory";
        return NULL;
    }
    struct buffer *b=&memory.list[n];
    *b=(struct buffer){cpu,handle,iova,whole,BufferMapped};
    if (n==memory.count) memory.count++;
    memory.now+=whole;
    if (memory.now>c->mapped) c->mapped=memory.now;
    if (memory.count>c->buffers) c->buffers=memory.count;
    for (uint32_t at=0;at<whole;at+=IRIS_CPU_PAGE) {
        const uint64_t pa=iris_hw_memory_page(handle,at/IRIS_CPU_PAGE);
        if (!map(c,iova+at,pa)) return NULL;
        if (walk(iova+at)!=pa || walk(iova+at+IRIS_CPU_PAGE-1)!=pa+IRIS_CPU_PAGE-1) {stop(c,"page tables are wrong",IrisWindows,0,iova+at,0);return NULL;}
    }
    if (kind==IrisMemoryCached) iris_hw_flush(cpu,whole);
    return b;
}
static struct buffer *buffer_new(struct iris_state *c,uint32_t bytes,uint32_t align,enum iris_memory kind)       // here, less is a failure
{
    const char *why;
    struct buffer *b=buffer_try(c,bytes,align,kind,&why);
    if (!b && why) stop(c,why,IrisWindows,0,bytes,memory.count);
    return b;
}
// At the very end. If something is not known to be back, the memory stays taken: the block could still write to it.
static void memory_done(struct iris_state *c,bool clean)
{
    if (!memory.handle) return;
    if (clean) {
        for (unsigned i=0;i<memory.count;i++) if (memory.list[i].state!=BufferFree) iris_hw_memory_free(memory.list[i].handle);
        iris_hw_memory_free(memory.handle);
    }
    memset(&memory,0,sizeof memory);
}

// ---- Finding and holding the bank ----
static bool route_anchors(struct iris_state *c)
{
    static const struct {uint32_t reg,want;} fixed[]={{0x20,0x4c017e71},{0x24,0x6000004b},{0x28,0x5111},{SmmuFaults,0},
        {SMR(0),0x80000000},{S2CR(0),73},{SMR(112),0x800000e0},{S2CR(112),74},{SMR(111),0x800005b6},{S2CR(111),6},{SMR(110),0x800005a3},{S2CR(110),7}};
    is(c,SmmuCr0,IRIS_SMMU_CR0_MASK,IRIS_SMMU_CR0,"SMMU control is not as at the handoff");
    for (unsigned i=0;i<COUNT(fixed);i++) is(c,fixed[i].reg,~0u,fixed[i].want,"SMMU is not as the other drivers know it");
    return !c->bad;
}
// Every group once. Finds two free groups (only if we have none), checks that no other group covers one of our streams, and that no
// group but ours leads to our bank.
static bool route_survey(struct iris_state *c,bool live)
{
    bool used[256]={false};
    const unsigned skip=iris_hw_route_skip();
    unsigned found[2]={0},count=0;
    if (!route_anchors(c)) return false;
    for (unsigned i=109;i;i--) {
        const uint32_t m=rd(c,IrisSmmu,SMR(i)),r=rd(c,IrisSmmu,S2CR(i));
        if (c->bad) return false;
        if (m==~0u || (r&0x30000)==0x30000) return stop(c,"SMMU group is unreadable",IrisSmmu,SMR(i),m,r);
        const unsigned mine=i==claim.slot[0] ? 0 : i==claim.slot[1] ? 1 : 2;
        if (live && mine<2) {
            if (m!=SMR_IRIS(mine) || r!=claim.bank) return stop(c,"our SMMU group changed",IrisSmmu,SMR(i),m,SMR_IRIS(mine));
        } else if (m&SMR_LIVE) {
            for (unsigned n=0;n<2;n++)
                if (!((m^route_ids[n])&0xffff&~((m>>16&0x7fff)|IRIS_STREAM_MASK))) return stop(c,"a video stream is already routed",IrisSmmu,SMR(i),m,0);
            if (!(r&0x30000)) used[r&255]=true;
        } else if (count<2 && i!=skip && !m && r==S2CR_FAULT) found[count++]=i;
    }
    if (live) return !used[claim.bank] || stop(c,"another stream leads to our bank",IrisSmmu,CBAR(claim.bank),claim.bank,0);
    if (count<2) return stop(c,"no two free SMMU groups",IrisSmmu,SMR(0),count,2);
    claim.slot[0]=claim.slot[1]=0;
    if (c->parked && claimed_bank()) {                  // ours from an earlier run, switched off
        const unsigned cb=CB(claim.bank);
        if (used[claim.bank]) return stop(c,"another stream leads to our bank",IrisSmmu,CBAR(claim.bank),claim.bank,0);
        is(c,CBAR(claim.bank),~0u,CB_STAGE1,"our SMMU bank changed");
        is(c,CBA2R(claim.bank),~0u,1,"our SMMU bank changed");
        is(c,cb+CbSctlr,~0u,0,"our SMMU bank changed");
        is(c,cb+CbFsr,CB_FAULT,0,"our SMMU bank has a fault");
    } else {
        claim.bank=0;
        for (unsigned b=FirstBank;b<EndBank && !claim.bank && !c->bad;b++)
            if (!used[b] && !rd(c,IrisSmmu,CBAR(b)) && !rd(c,IrisSmmu,CBA2R(b)) && !(rd(c,IrisSmmu,CB(b)+CbSctlr)&0x61) &&
                !(rd(c,IrisSmmu,CB(b)+CbFsr)&CB_FAULT)) claim.bank=b;
        if (!c->bad && !claim.bank) return stop(c,"no free SMMU bank",IrisSmmu,CBAR(FirstBank),0,0);
    }
    if (c->bad) return false;
    for (unsigned n=0;n<2;n++) c->slot[n]=claim.slot[n]=found[n];
    c->bank=claim.bank;
    return true;
}
#define TCR2_VALUE 0x38011u         // 36-bit output, 16-bit ASID
#define TCR_VALUE 0x809c351cu       // 36-bit input, 4 KiB pages, second table base off
#define MAIR_VALUE 0xff44u          // attribute 0: normal, not cached
#define SCTLR_VALUE 0x1027u         // on, and a bad access is refused at once and recorded, without an interrupt
#define SCTLR_MASK (~0x1006u)
static bool route_image(struct iris_state *c,bool on)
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
    return wide(c,CbTtbr0,table_page(0)|ROUTE_TAG,false) && wide(c,CbTtbr1,ROUTE_TAG,false);
}
static bool route_sync(struct iris_state *c)
{
    wr(c,IrisSmmu,CB(claim.bank)+CbTlbiAsid,IRIS_TAG);
    wr(c,IrisSmmu,CB(claim.bank)+CbTlbSync,~0u);
    return poll(c,IrisSmmu,CB(claim.bank)+CbTlbStatus,~0u,0,20000,"SMMU did not finish");
}
static void route_note(struct iris_state *c)            // groups that are free again look alike, whichever they are
{
    struct iris_item_state *s=&c->item[IrisItemRoute];
    s->now[0]=rd(c,IrisSmmu,SMR(c->slot[0]));
    s->now[1]=rd(c,IrisSmmu,SMR(c->slot[1]));
    s->now[2]=rd(c,IrisSmmu,S2CR(c->slot[0]))<<8^rd(c,IrisSmmu,S2CR(c->slot[1]));
    s->now[3]=rd(c,IrisSmmu,CB(c->bank)+CbSctlr);
}
static bool route_install(struct iris_state *c)
{
    if (!route_survey(c,false)) return false;
    struct iris_item_state *s=&c->item[IrisItemRoute];
    const uint32_t cb=CB(claim.bank);
    route_note(c);
    memcpy(s->before,s->now,sizeof s->before);
    s->before[3]=0;
    s->known=true;
    begin(c,IrisItemRoute);
    c->routed=true;
    set(c,IrisSmmu,cb+CbSctlr,0,~0u);
    set(c,IrisSmmu,CBA2R(claim.bank),1,~0u);
    set(c,IrisSmmu,CBAR(claim.bank),CB_STAGE1,~0u);
    set(c,IrisSmmu,cb+CbTcr2,TCR2_VALUE,~0x60u);
    set(c,IrisSmmu,cb+CbTcr,TCR_VALUE,~0u);
    wide(c,CbTtbr0,table_page(0)|ROUTE_TAG,true);
    wide(c,CbTtbr1,ROUTE_TAG,true);
    set(c,IrisSmmu,cb+CbMair0,MAIR_VALUE,~0u);
    set(c,IrisSmmu,cb+CbMair1,0,~0u);
    if (!route_image(c,false) || !route_sync(c) || !route_image(c,false)) return false;
    set(c,IrisSmmu,cb+CbSctlr,SCTLR_VALUE,SCTLR_MASK);
    if (!route_image(c,true) || !route_anchors(c)) return false;
    // The groups last: from here on the video streams lead into the bank, which is already complete.
    for (unsigned n=0;n<2;n++) {
        is(c,SMR(claim.slot[n]),~0u,0,"SMMU group was taken");
        set(c,IrisSmmu,S2CR(claim.slot[n]),claim.bank,~0u);
        set(c,IrisSmmu,SMR(claim.slot[n]),SMR_IRIS(n),~0u);
    }
    route_note(c);
    return route_survey(c,true) && route_image(c,true);
}
static bool route_look(struct iris_state *c)
{
    const bool ok=route_survey(c,false);
    claim.slot[0]=claim.slot[1]=0;
    if (!c->parked) claim.bank=0;
    return ok;
}
// Only after the block's power is off. An unfinished install is taken back the same way.
static bool route_withdraw(struct iris_state *c)
{
    if (!claimed_slot(0) || !claimed_slot(1) || !claimed_bank()) return stop(c,"no SMMU group is ours",IrisSmmu,0,claim.slot[0],claim.bank);
    const uint32_t cb=CB(claim.bank);
    for (unsigned n=0;n<2;n++) {
        const uint32_t m=rd(c,IrisSmmu,SMR(claim.slot[n])),r=rd(c,IrisSmmu,S2CR(claim.slot[n]));
        if (c->bad) return false;
        if ((m && m!=SMR_IRIS(n)) || (r!=claim.bank && r!=S2CR_FAULT)) return stop(c,"our SMMU group changed",IrisSmmu,SMR(claim.slot[n]),m,SMR_IRIS(n));
        if (m) set(c,IrisSmmu,SMR(claim.slot[n]),0,~0u);
        if (r!=S2CR_FAULT) set(c,IrisSmmu,S2CR(claim.slot[n]),S2CR_FAULT,~0u);
    }
    set(c,IrisSmmu,cb+CbSctlr,0,~0u);
    route_sync(c);
    wide(c,CbTtbr0,0,true);
    wide(c,CbTtbr1,0,true);
    if (c->bad) return false;
    // The bank keeps its type, as the sound driver does it, and is used again next time.
    c->parked=rd(c,IrisSmmu,CBAR(claim.bank))==CB_STAGE1 && rd(c,IrisSmmu,CBA2R(claim.bank))==1;
    if (c->bad) return false;
    claim.slot[0]=claim.slot[1]=0;
    c->routed=false;
    return true;
}
// The other drivers that take groups and banks hold the same lease meanwhile.
static bool route(struct iris_state *c,bool (*what)(struct iris_state *))
{
    if (c->bad) return false;
    if (!iris_hw_route_lease()) return stop(c,"the SMMU is held by another driver",IrisSmmu,0,0,0);
    const bool ok=what(c);
    iris_hw_route_unlease();
    return ok;
}
// An access outside our buffers was refused. Its address is kept and the operation ends.
static bool route_healthy(struct iris_state *c)
{
    if (c->bad || !c->routed) return !c->bad;
    const uint32_t f=rd(c,IrisSmmu,CB(claim.bank)+CbFsr)&CB_FAULT,g=rd(c,IrisSmmu,SmmuFaults);
    if (c->bad) return false;
    if (g) {c->global_fault=g;return stop(c,"the SMMU refused a stream without an owner",IrisSmmu,SmmuFaults,g,0);}
    if (!f) return true;
    c->fault_status=f;
    c->fault_address=rd(c,IrisSmmu,CB(claim.bank)+CbFar);
    wr(c,IrisSmmu,CB(claim.bank)+CbFsr,f);
    return stop(c,"the video block left its buffers (got: the address)",IrisWindows,0,c->fault_address,0);
}
