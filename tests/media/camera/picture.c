// SPDX-License-Identifier: BSD-2-Clause-Patent
// Included by model.c: PLL0, CSIPHY2, 5 and 1, CSID-lite0, the write engine, the SMMU and the sensor's registers and frames.
// The engine writes through the modelled SMMU, with a walk of the tables as they are in modelled memory, into modelled
// memory. The processor's cache is modelled too: it sees what the engine wrote only after a flush, and the other way round.
#define PERIOD 33333333ull          // a frame
#define ACTIVE 24000000ull          // from its start to its last line

// ---- Memory ----
struct block {uint64_t pa; uint8_t *cpu,*ram,*clean; size_t bytes;};
static struct block tables_of[2],frames_of[CamSensors][CAM_SLOTS];
#define page_tables tables_of[cam==CamMain]
static void block_new(struct block *b,uint64_t pa,size_t bytes)
{
    if (!b->cpu) {b->cpu=aligned_alloc(16384,bytes);b->ram=aligned_alloc(16384,bytes);b->clean=aligned_alloc(16384,bytes);}
    b->pa=pa;b->bytes=bytes;
}
// Frames are scattered: neighbours in a slot are not neighbours in memory.
enum {BackPages=239, FrontPages=619, MainPages=960};
static unsigned pages_of(unsigned sensor) {return sensor==CamMain ? MainPages : sensor ? FrontPages : BackPages;}
static uint64_t scattered(unsigned sensor,unsigned slot,unsigned page)
{
    return 0x880000000ull+sensor*0x80000000ull+((uint64_t)(CAM_SLOTS*pages_of(sensor)-1-(page*CAM_SLOTS+slot))*2)*CAM_CPU_PAGE;
}
static unsigned reserved[CamSensors];
bool cam_hw_reserve(unsigned sensor,unsigned slots)
{
    CHECK(sensor==cam && slots && slots<=CAM_SLOTS,"slots %u",slots);
    if (hit(NoMemory)) return false;
    if (!page_tables.cpu) block_new(&page_tables,cam==CamMain ? 0xa10000000ull : 0x8f0000000ull,CAM_TABLE_MEMORY(cam));
    const size_t bytes=pages_of(sensor)*CAM_CPU_PAGE;
    for (;reserved[sensor]<slots;reserved[sensor]++) {
        struct block *b=&frames_of[sensor][reserved[sensor]];
        block_new(b,0,bytes);
        memset(b->cpu,0xee,bytes);memset(b->clean,0,bytes);memset(b->ram,0,bytes);
    }
    return true;
}
void *cam_hw_frame(unsigned sensor,unsigned slot) {CHECK(sensor<CamSensors && slot<reserved[sensor],"slot %u was not reserved",slot);return frames_of[sensor][slot].cpu;}
uint64_t cam_hw_frame_page(unsigned sensor,unsigned slot,unsigned page)
{
    if (sensor>=CamSensors || slot>=reserved[sensor] || page>=pages_of(sensor)) return 0;
    if (m.fault==BadMemory && page==m.at%pages_of(sensor)) return m.at&1 ? page_tables.pa : 0;
    return scattered(sensor,slot,page);
}
uint64_t *cam_hw_tables(unsigned sensor,uint64_t *physical) {CHECK(sensor==cam,"tables of camera %u",sensor);*physical=page_tables.pa;return (uint64_t *)page_tables.cpu;}
static void flush_lines(struct block *b,size_t from,size_t to)
{
    enum {Big=4096};
    for (size_t at=from&~63ul;at<to;) {
        const size_t n=!(at%Big) && to-at>=Big ? Big : 64;
        // A line that the processor changed goes to memory. The others are dropped.
        if (memcmp(b->cpu+at,b->clean+at,n)) {
            if (n==Big) {
                for (size_t i=at;i<at+Big;i+=64) if (memcmp(b->cpu+i,b->clean+i,64)) memcpy(b->ram+i,b->cpu+i,64); else memcpy(b->cpu+i,b->ram+i,64);
                memcpy(b->clean+at,b->cpu+at,Big);
            } else {memcpy(b->ram+at,b->cpu+at,64);memcpy(b->clean+at,b->cpu+at,64);}
        } else if (memcmp(b->cpu+at,b->ram+at,n)) {memcpy(b->cpu+at,b->ram+at,n);memcpy(b->clean+at,b->ram+at,n);}
        at+=n;
    }
}
static struct block *block_at(const uint8_t *p,size_t bytes)
{
    for (unsigned i=0;i<CamSensors*CAM_SLOTS+2;i++) {
        struct block *b=i<CamSensors*CAM_SLOTS ? &frames_of[i/CAM_SLOTS][i%CAM_SLOTS] : &tables_of[i%2];
        if (b->cpu && p>=b->cpu && p+bytes<=b->cpu+b->bytes) return b;
    }
    CHECK(false,"flush of unknown memory");
    return NULL;
}
void cam_hw_flush_each(const void *data,size_t bytes,size_t step)
{
    struct block *b=block_at(data,bytes);
    const size_t from=(size_t)((const uint8_t *)data-b->cpu);
    for (size_t at=from;at<from+bytes;at+=step) flush_lines(b,at&~63ul,(at&~63ul)+64);
}
void cam_hw_flush(const void *data,size_t bytes)
{
    const uint8_t *p=data;
    struct block *b=block_at(p,bytes);
    flush_lines(b,(size_t)(p-b->cpu),(size_t)(p-b->cpu)+bytes);
    if (tick && bytes==P->stride*P->height) {between=true;tick();between=false;}               // a reader may come between the choice of the next slot and the new frame
}
static uint8_t *ram(uint64_t pa,size_t bytes,bool write)
{
    if (!write && pa>=page_tables.pa && pa+bytes<=page_tables.pa+page_tables.bytes) return page_tables.ram+(pa-page_tables.pa);
    // Only the frames of the camera that runs.
    const unsigned pages=pages_of(cam);
    const uint64_t base=scattered(cam,CAM_SLOTS-1,pages-1),n=(pa-base)/(2*CAM_CPU_PAGE),k=CAM_SLOTS*pages-1-n;
    if (pa>=base && n<CAM_SLOTS*pages && k%CAM_SLOTS<reserved[cam] && (pa-base)%(2*CAM_CPU_PAGE)+bytes<=CAM_CPU_PAGE)
        return frames_of[cam][k%CAM_SLOTS].ram+k/CAM_SLOTS*CAM_CPU_PAGE+(pa-base)%(2*CAM_CPU_PAGE);
    CHECK(false,"THE CAMERA REACHED FOREIGN MEMORY at %llx",(unsigned long long)pa);
    return NULL;
}

// ---- SMMU ----
enum {OurFsr=0x402};
static const struct {uint8_t group; uint32_t smr,bank;} owners[]={{0,0x80000000,73},{112,0x800000e0,74},{111,0x800005b6,6},{110,0x800005a3,7},
    {109,0x80001801,71},{108,0x80001c01,70},{107,0x80000541,69},{3,0x84022800,3}};
static void smmu_on(void)
{
    m.cr0=0x200406|0xa0000;                             // bits 19:16 are different in every boot
    for (unsigned i=0;i<113;i++) m.s2cr[i]=0x20000;
    for (unsigned i=0;i<sizeof owners/sizeof *owners;i++) {
        m.smr[owners[i].group]=owners[i].smr;m.s2cr[owners[i].group]=owners[i].bank;
        m.cbar[owners[i].bank]=0x1f300;m.sctlr[owners[i].bank]=0x1027;
    }
}
static uint64_t translate(uint32_t stream,uint64_t iova,bool *ok)
{
    *ok=false;
    unsigned bank=~0u;
    for (unsigned i=0;i<113;i++) if ((m.smr[i]>>31) && !((m.smr[i]^stream)&0xffff&~(m.smr[i]>>16&0x7fff))) {
        CHECK(bank==~0u,"stream %x matches two groups",stream);
        CHECK(!(m.s2cr[i]&0x30000),"stream %x leads to type %x",stream,m.s2cr[i]);
        bank=m.s2cr[i]&255;
    }
    CHECK(bank!=~0u,"the camera writes without a route: global fault, the display would stop");
    CHECK(bank==m.our_bank && m.cbar[bank]==0x1f300 && m.cba2r[bank]==1 && (m.sctlr[bank]&1),"the camera's bank %u is not complete",bank);
    CHECK(m.tcr[bank]==0x809c351c && (m.tcr2[bank]&~0x60u)==0x38011 && (m.mair[bank][0]&255)==0x44,"translation regime");
    if (m.fsr[bank]) return 0;
    uint64_t at=m.ttbr[bank][0]&0xffffffff0000ull;
    CHECK((m.ttbr[bank][0]>>48)==0x800 && (m.ttbr[bank][1]>>48)==0x800,"address space number");
    for (int shift=30;shift>=12;shift-=9) {
        uint64_t d=0;
        if (iova>>36) break;
        memcpy(&d,ram(at+8*(iova>>shift&511),8,false),8);
        if ((d&3)!=3) break;
        at=d&0xfffffffff000ull;
        if (shift==12) {
            CHECK((d&0xfff)==0xf43 && (d>>53)==3,"page attributes %llx",(unsigned long long)d);
            *ok=true;
            return at|(iova&4095);
        }
    }
    m.fsr[bank]=OurFsr;
    m.far[bank]=(uint32_t)iova;
    return 0;
}
static uint32_t *context(uint32_t reg,unsigned *bank)
{
    *bank=reg/4096-128;
    switch (reg%4096) {
    case CbSctlr: return &m.sctlr[*bank];
    case CbTcr2: return &m.tcr2[*bank];
    case CbTcr: return &m.tcr[*bank];
    case CbMair0: return &m.mair[*bank][0];
    case CbMair1: return &m.mair[*bank][1];
    case CbFsr: return &m.fsr[*bank];
    case CbFar: return &m.far[*bank];
    }
    return NULL;
}
static bool foreign(unsigned bank)
{
    for (unsigned i=0;i<113;i++) if (i!=claim.slot && (m.smr[i]>>31) && !(m.s2cr[i]&0x30000) && (m.s2cr[i]&255)==bank) return true;
    return false;
}
static uint32_t smmu_block(uint32_t reg,bool write,uint32_t v)
{
    if (write && reg%4096!=CbFsr) CHECK(m.route_leased,"SMMU written without the lease");
    if (reg==0) return m.cr0;
    if (reg==0x20) return 0x4c017e71;
    if (reg==0x24) return 0x6000004b;
    if (reg==0x28) return 0x5111;
    if (reg==0x48) return m.gfsr;
    if (reg>=0x800 && reg<0x800+4*113) {
        const unsigned i=(reg-0x800)/4;
        if (write) {
            CHECK(!m.smr[i] || m.smr[i]==SMR_CAMERA,"group %u of another driver was written",i);
            CHECK(!v || v==0x84600800,"stream match %x",v);
            if (v) {
                const unsigned b=m.s2cr[i]&255;
                CHECK(!(m.s2cr[i]&0x30000) && (m.sctlr[b]&1) && (m.ttbr[b][0]&0xffffffff0000ull)==page_tables.pa,"streams enabled before their bank is complete");
                m.our_bank=b;
                event("route+");
            } else if (m.smr[i]) {
                CHECK(!domain(),"route removed while the camera has power");
                event("route-");
            }
            m.smr[i]=v;
        }
        return m.smr[i];
    }
    if (reg>=0xc00 && reg<0xc00+4*113) {
        const unsigned i=(reg-0xc00)/4;
        if (write) {CHECK(!m.smr[i] && (v==0x20000 || (v>=8 && v<72)),"group %u: %x while live",i,v);m.s2cr[i]=v;}
        return m.s2cr[i];
    }
    if (reg>=0x1000 && reg<0x1200) {if (write) {CHECK(!foreign((reg-0x1000)/4),"bank of another driver");m.cbar[(reg-0x1000)/4]=v;}return m.cbar[(reg-0x1000)/4];}
    if (reg>=0x1800 && reg<0x1a00) {if (write) {CHECK(!foreign((reg-0x1800)/4),"bank of another driver");m.cba2r[(reg-0x1800)/4]=v;}return m.cba2r[(reg-0x1800)/4];}
    unsigned bank=0;
    uint32_t *word=context(reg,&bank);
    CHECK(bank>=8 && bank<72,"context %u",bank);
    if (write) {
        CHECK(!foreign(bank),"bank %u of another driver was written",bank);
        if (reg%4096==CbTlbiAsid) {CHECK(v==0x800,"tag");m.tlb_asked=true;return 0;}
        if (reg%4096==CbTlbSync) {m.tlb_busy=4;return 0;}
        CHECK(word,"smmu register %x",reg);
        if (reg%4096==CbFsr) {*word&=~v;return 0;}
        if (reg%4096==CbSctlr && (v&1)) {
            CHECK(v==0x1027,"control %x",v);
            CHECK(m.tlb_synced,"bank switched on with old translations");
        }
        CHECK(reg%4096==CbSctlr || !(m.sctlr[bank]&1),"live bank changed, reg=%x",reg);
        if (reg%4096==CbSctlr && !(v&1) && (*word&1)) m.tlb_asked=m.tlb_synced=false;
        *word=v;
    }
    if (reg%4096==CbTlbStatus) {
        if (m.fault==SmmuBusy && m.tlb_busy) return 1;
        if (m.tlb_busy && --m.tlb_busy) return 1;
        m.tlb_synced=m.tlb_asked;
        return 0;
    }
    CHECK(word,"smmu register %x",reg);
    // Bits that read differently on this phone, as the other drivers found out.
    return reg%4096==CbSctlr ? *word&~0x1006u : reg%4096==CbTcr2 && *word ? *word|0x60 : *word;
}
int cam_hw_read_wide(unsigned window,uint32_t offset,uint64_t *v)
{
    m.accesses++;m.ns+=100;
    CHECK(window==CamSmmu && cam_allowed_wide(window,offset),"wide access outside the list");
    if (hit(Access)) return 1;
    *v=m.ttbr[offset/4096-128][(offset%4096-CbTtbr0)/8];
    return 0;
}
int cam_hw_write_wide(unsigned window,uint32_t offset,uint64_t v)
{
    m.accesses++;m.ns+=100;
    CHECK(window==CamSmmu && cam_allowed_wide(window,offset) && m.route_leased,"wide access outside the list or the lease");
    if (hit(Access)) return 1;
    const unsigned bank=offset/4096-128;
    CHECK(!foreign(bank) && !(m.sctlr[bank]&1),"table base of a live or foreign bank");
    if (offset%4096==CbTtbr0 && !v) CHECK(m.tlb_synced,"tables taken away while translations may be left");
    m.ttbr[bank][(offset%4096-CbTtbr0)/8]=v;
    m.tlb_asked=m.tlb_synced=false;
    return 0;
}
bool cam_hw_route_lease(void) {CHECK(!m.route_leased,"lease taken twice");if (hit(RouteLeaseGone)) return false;return m.route_leased=true;}
void cam_hw_route_unlease(void) {CHECK(m.route_leased,"lease dropped twice");m.route_leased=false;}
unsigned cam_hw_route_skip(void) {return 105;}
uint64_t cam_hw_ns(void) {return m.ns;}

// ---- PLL0 ----
static bool pll_locked(void) {return m.pll[PllOpmode/4]==1 && (m.pll[0]&4) && m.ns>=m.pll_at+40000 && m.fault!=PllNoLock;}
static bool pll_runs(void) {return pll_locked() && (m.pll[0]&1) && (m.pll[PllUser/4]&7)==7;}
static uint32_t pll_block(uint32_t reg,bool write,uint32_t v)
{
    if (write) {
        const bool ran=pll_runs();
        if (reg>=PllL && reg!=PllUser) CHECK(!m.pll[PllOpmode/4],"PLL0 word %x changed while it runs",reg);
        if (reg==PllOpmode && v==1) {
            CHECK(m.pll[PllL/4]==0x4444003e && m.pll[PllAlpha/4]==0x8000 && !(m.pll[0]&1),"PLL0 started with other settings");
            m.pll_at=m.ns;
        }
        m.pll[reg/4]=reg ? v : v&~PLL_LOCKED;          // the lock bit only reads
        if (ran && !pll_runs()) for (unsigned i=0;i<Rcgs;i++) CHECK(!m.live[i],"PLL0 went off under source %u",i);
    }
    return m.pll[reg/4]|(!reg && pll_locked() ? 1u<<31 : 0);
}
static bool rate(unsigned source,unsigned mhz) {return m.live[source] && m.cfg[source]==rcg_quick[source].cfg && rcg_quick[source].mhz==mhz && pll_runs();}

// ---- The sensor's registers ----
static void sensor_off(void) {m.streaming=false;memset(m.sensor,0,sizeof m.sensor);m.step=0;memset(m.front,0,sizeof m.front);m.front_writes=0;}
static unsigned front16(unsigned reg) {return (unsigned)m.front[reg]<<8|m.front[reg+1];}
static unsigned pattern_now(void) {return cam ? front16(0x600) : m.sensor[0x600/2];}
static void sony_gets(uint16_t reg,const uint8_t *data,unsigned n)     // the front and the main one
{
    // Two bytes at once only where the sensor takes them together. The tables come byte by byte, before the first of those.
    CHECK(n==1 || (n==2 && (reg==0x0202 || reg==0x0204 || reg==0x0600)),"sensor register %04x written with %u bytes",reg,n);
    for (unsigned i=0;i<n;i++) m.front[reg+i]=data[i];
    m.front_writes++;
    if (reg!=0x0100) {
        CHECK(!m.streaming || reg==0x0202 || reg==0x0204 || reg==0x0600,"sensor register %04x written while it streams",reg);
        return;
    }
    if (data[0]) {
        CHECK(front16(0x136)==0x1333,"sensor clock %x",front16(0x136));                                     // 19.2 MHz
        const bool big=cam==CamMain;                    // three wires (mode 3) on three lanes, or two on four
        CHECK(front16(0x34c)==P->width && front16(0x34e)==P->height && front16(0x340)==(big ? 3812 : 7606) && front16(0x342)==(big ? 15616 : 3768) &&
              front16(0x112)==0x0a0a && m.front[0x114]==(big ? 2 : 3) && m.front[0x111]==(big ? 3 : 2),"mode");
        CHECK(m.front_writes==(big ? 724+166 : 238+72)+1+3+1 && m.front[0x101]==3 && front16(0x202)>=8 && front16(0x202)<=(big ? 3764 : 7558) &&
              front16(0x204)<=(big ? 16128 : 960),"sensor setup: %u writes",m.front_writes);
        if (big) CHECK(m.trios_at && m.ns-m.said-m.trios_at>=3048000,"the trios did not get their 3 ms");
        m.stream_at=m.ns+8000000;
        m.begun=m.ended=0;
    }
    event(data[0] ? "stream+" : "stream-");
    m.streaming=data[0];
    if (!data[0]) {memcpy(m.front_last,m.front,sizeof m.front);m.last_gain=front16(0x204);m.last_exposure=front16(0x202);}
}
static void sensor_gets(uint16_t reg,const uint8_t *data,unsigned n)
{
    if (cam) {sony_gets(reg,data,n);return;}
    const uint16_t v=n==2 ? (uint16_t)(data[0]<<8|data[1]) : data[0];
    CHECK((n==1)==(reg==0x0100 || reg==0x0101 || reg==0x0106),"sensor register %04x written with %u bytes",reg,n);
    CHECK(m.ns>=m.power_wait,"sensor register %04x written too early",reg);
    if (reg==0x6010) {CHECK(m.step==0 && v==1,"sensor start");m.step=1;m.power_wait=m.ns+5000000;return;}
    if (reg==0x6226 && !v && m.step==2) return;         // the end of the mode table
    if (reg==0x6226) {CHECK(m.step==1 && v==1,"sensor start: step %u value %x",m.step,v);m.step=2;m.power_wait=m.ns+10000000;return;}
    if (reg==0 || reg==0x001e || reg==0x6028 || reg==0x602a) return;
    CHECK(m.step==2,"sensor register %04x before its start",reg);
    if (reg==0x6f12) {m.indirect++;return;}
    if (reg==0x0100) {
        if (v) {
            CHECK(m.sensor[0x34c/2]==2032 && m.sensor[0x34e/2]==1536 && m.sensor[0x340/2]==4152 && m.sensor[0x342/2]==4784,"mode");
            CHECK(m.indirect>150 && m.sensor[0x101/2]==3 && m.sensor[0x202/2]>=4 && m.sensor[0x202/2]<=4130,"sensor setup");
            m.stream_at=m.ns+8000000;
            m.begun=m.ended=0;
        }
        event(v ? "stream+" : "stream-");
        m.streaming=v;
        if (!v) {m.last_gain=m.sensor[0x204/2];m.last_exposure=m.sensor[0x202/2];}
        return;
    }
    if (reg<0x2000) m.sensor[reg/2]=v;
}
static uint16_t sensor_says(uint16_t reg)
{
    if (cam) {
        if (reg==0x16) return (m.fault==WrongId)==(cam==CamMain) ? 0x0615 : 0x0890;     // both answer to 0x10, on different buses
        if (reg==4) return m.streaming ? (uint16_t)(m.begun&255) : 255;
        return (uint16_t)front16(reg);
    }
    if (reg==0) return m.fault==WrongId ? 0x12e1 : 0x38e1;
    if (reg==4) return m.streaming ? (uint16_t)(m.begun&255) : 255;
    if (reg==6) return m.sensor[0x101/2]<<8|0x40;
    CHECK(reg<0x2000,"sensor register %04x read",reg);
    return m.sensor[reg/2];
}

// ---- Receiver ----
static bool receiving(void)
{
    static const uint32_t at[]={0,0x400,0x800,0xc00,0xe00};
    const uint32_t *const phy=m.phy[cam];
    if (!domain() || !m.streaming || m.fault==SensorSilent) return false;
    for (unsigned i=4;i<11;i++) if (!clocked(P->clk[i])) return false;
    if (!rate(MRx,400) || !rate(P->rcg[5],400) || !rate(MLite,400) || !rate(MCsid,400)) return false;
    if (cam==CamMain) {
        for (unsigned t=0;t<3;t++) {
            const uint32_t *const w=phy+0x100*t;
            if (w[0x20c/4]<P->settle_low || w[0x20c/4]>P->settle_high || w[0x208/4] || w[0x260/4]!=0xa8 || w[0x268/4]!=0xf1 || w[0x2f0/4]!=0xef ||
                w[0x274/4]!=(t ? 7 : 3) || w[0x278/4]!=0x45 || w[0x214/4]!=9 || w[0x290/4]!=2) return false;
        }
        return phy[0x1014/4]==0x2a && phy[0x1018/4]==1 && phy[0x101c/4]==0x7a && phy[0x1000/4]==0x0e && !phy[0x1084/4] && !phy[0x108c/4] &&
            m.csid[CsidRxCfg0/4]==P->phy_select && m.csid[CsidRxCfg1/4]==1;
    }
    for (unsigned i=0;i<5;i++) if (phy[(at[i]+8)/4]<P->settle_low || phy[(at[i]+8)/4]>P->settle_high || phy[(at[i]+0x10)/4]!=0x52) return false;
    return (phy[0x1014/4]&0xff)==0xd5 && phy[0x1018/4]==1 && phy[0x101c/4]==0x7a && !(phy[0x1000/4]&1) &&
        m.csid[CsidRxCfg0/4]==P->phy_select && m.csid[CsidRxCfg1/4]==1;
}
static bool engine_enabled(void) {return m.ife[WmCfg/4]&1;}
static bool path_open(void) {return m.csid[Rdi0Cfg0/4]==0x802bf000 && m.csid[Rdi0Ctrl/4]==1 && m.csid[Rdi0Cfg1/4]==0x8000;}
static void write_out(uint64_t iova,const uint8_t *data,size_t bytes)
{
    while (bytes) {
        const size_t n=4096-iova%4096<bytes ? 4096-iova%4096 : bytes;
        bool ok;
        const uint64_t pa=translate(0x860,iova,&ok);    // the other seven streams are in the same group
        if (ok) memcpy(ram(pa,n,true),data,n);
        iova+=n;data+=n;bytes-=n;
    }
}
static uint16_t pixel(unsigned pattern,unsigned x,unsigned y,uint64_t frame)
{
    static const uint16_t bar[8][3]={{1023,1023,1023},{1023,1023,0},{0,1023,1023},{0,1023,0},{1023,0,1023},{1023,0,0},{0,0,1023},{64,64,64}};
    if (pattern==2 && cam) return bar[x/(cam==CamMain ? 512 : 410)][y&1 ? (x&1 ? 0 : 1) : (x&1 ? 1 : 2)];     // B G over G R
    if (pattern==2) return bar[x/254][y&1 ? (x&1 ? 1 : 0) : (x&1 ? 2 : 1)];     // G B over R G
    return (uint16_t)((x*5+y*3+frame*17)&1023);
}
static void one_frame(void)
{
    static uint8_t lines[CamSensors][3080][5120];
    static unsigned made[CamSensors]={~0u,~0u,~0u};
    uint8_t (*const line)[5120]=lines[cam];
    const unsigned pattern=pattern_now(),rows=m.fault==HalfFrame ? P->height/2+32 : m.fault==EngineWild ? P->height+4 : P->height;
    const unsigned key=pattern==2 ? 2 : 1000+(unsigned)m.begun;
    if (key!=made[cam]) for (unsigned y=0;y<P->height+8;y++) {
        if (y>1 && pattern==2) {memcpy(line[y],line[y-2],P->stride);continue;}
        memset(line[y],0,P->stride);
        for (unsigned x=0;x<P->width;x++) {
            const uint16_t v=pixel(pattern,x,y,m.begun);
            line[y][x/4*5+x%4]=(uint8_t)(v>>2);
            line[y][x/4*5+4]|=(uint8_t)((v&3)<<x%4*2);
        }
    }
    made[cam]=key;
    if (!(m.ife[WmCfg/4]>>16)) CHECK(m.ife[WmImage0/4]==(P->height<<16|P->stride/16) && m.ife[WmImage2/4]==P->stride,"line mode");
    else CHECK(m.ife[WmImage0/4]==0xffff && m.ife[WmImage2/4]==0xffff,"frame mode");
    CHECK(!m.ife[WmImage1/4] && !m.ife[WmPacker/4] && !m.ife[WmPrefetch/4] && !m.ife[WmIncrement/4] && m.ife[WmDropPattern/4]==1 && !m.ife[WmDropPeriod/4],"engine setup");
    m.seen_rx=m.csid[CsidRxCfg0/4];m.seen_rdi=m.csid[Rdi0Cfg0/4];m.seen_rdi1=m.csid[Rdi0Cfg1/4];
    m.seen_wm[0]=m.ife[WmImage0/4];m.seen_wm[1]=m.ife[WmImage2/4];m.seen_wm[2]=m.ife[WmCfg/4];
    const uint64_t to=m.active-(m.fault==EngineBefore ? 64 : 0);
    const unsigned apart=m.fault==NoPadding && m.ife[WmCfg/4]>>16 ? P->line : P->stride;
    for (unsigned y=0;y<rows;y++) write_out(to+y*apart,line[y],apart);
}
static void frame_begins(void)
{
    m.writing=false;
    if (!receiving() || !engine_enabled() || !path_open()) return;
    CHECK(rate(MNoc,300) && clocked(0),"frames without the fast camera NoC");
    if (!m.has_next || m.fault==EngineIdle) {m.dropped++;return;}
    m.active=m.next_address;
    m.has_next=false;
    const unsigned slot=(m.active-0x10000000)/P->iova_step;
    CHECK(slot<CAM_SLOTS && !((m.active-0x10000000)%P->iova_step),"address %x",m.active);
    CHECK(rings[cam].latest!=slot+1 && !rings[cam].held[slot],"slot %u is overwritten while someone may read it",slot);
    m.writing=true;
}
static void frame_ends(void)
{
    if (!receiving()) return;
    m.rx_events|=0x3ff;
    m.csid[CsidPackets/4]+=m.fault==FewPackets ? 100 : P->height;
    if (m.fault==Crc) m.csid[CsidCrc/4]+=3;
    const uint32_t header=m.fault==ShortLines ? 0x2b09c0 : m.fault==NoHeader ? 0 : 0x2b0000|P->line;
    m.csid[CsidLongPacket/4]=cam==CamMain ? 0 : header; // which of the two has it with C-PHY is not known
    if (cam==CamMain) m.csid[CsidCphyHeader/4]=header;
    if (m.fault==TooSlow) m.rx_events|=1u<<15;
    m.csid[CsidShortPacket/4]=(uint32_t)m.begun&0xffff;
    if (!m.writing) return;
    one_frame();
    m.writing=false;
    m.engine_frames++;
    m.path_events|=0x1008;
    if (m.fault!=NoDone) m.done_events|=2;
}
static void advance(void)
{
    if (m.streaming && !sensor_answers()) m.streaming=false;
    while (m.streaming) {
        if (m.begun==m.ended && m.ns>=m.stream_at+m.begun*PERIOD) {frame_begins();m.begun++;}
        else if (m.begun>m.ended && m.ns>=m.stream_at+m.ended*PERIOD+ACTIVE) {frame_ends();m.ended++;}
        else break;
    }
}
static void before_titan_off(void)
{
    if (m.fault!=None) return;
    CHECK(!m.writing && !engine_enabled(),"power off under a live write engine");
    CHECK(!m.streaming && !(m.phy[cam][0x1014/4]),"power off while the sensor streams");
}
static uint32_t lanes(unsigned which,uint32_t reg,bool write,uint32_t v)
{
    uint32_t *const phy=m.phy[which];
    CHECK(which==cam,"another camera's lanes were touched");
    CHECK(domain() && clocked(1) && clocked(P->clk[9]) && clocked(P->clk[10]),"receiver lanes touched without power or clocks, reg=%x",reg);
    if (write) phy[reg/4]=v;
    if (which==CamMain) {
        const uint64_t now=m.ns-m.said;
        if (m.lane_writes && m.lane_writes<=256 && write) m.lane_log[m.lane_writes-1].us=(unsigned)((now-m.lane_at)/1000);
        if (write && m.lane_writes<256) {m.lane_log[m.lane_writes].reg=(uint16_t)reg;m.lane_log[m.lane_writes].value=(uint16_t)v;m.lane_writes++;}
        m.lane_at=now;
        if (write && reg==0x1000) m.trios_at=v==0x0e ? now : 0;
        if (reg==0x358 || reg==0x758 || reg==0xb58) return 0x11;
    }
    if (reg>=PHY_STATUS(12) && reg<=PHY_STATUS(15)) return phy[PHY(6)/4]&2 ? 0x21+(reg-PHY_STATUS(12))/4 : 0;
    return phy[reg/4];
}
static uint32_t receiver(uint32_t reg,bool write,uint32_t v)
{
    CHECK(domain() && clocked(4) && clocked(6) && clocked(7),"receiver touched without power or clocks, reg=%x",reg);
    if (write) m.csid[reg/4]=v;
    switch (reg) {
    case CsidVersion: return m.fault==ReceiverDead ? 0 : m.fault==ReceiverOther ? 0x60080000 : 0x30000000;
    case CsidResetCmd:
        if (!write) break;
        CHECK(v==2 && m.csid[CsidResetCfg/4]==0x11,"reset %x",v);
        CHECK(m.fault!=None || !m.writing,"receiver reset in the middle of a frame");
        memset(m.csid+0x20,0,sizeof m.csid-0x80);
        memset(m.ife,0,sizeof m.ife);
        m.rx_events=m.done_events=m.path_events=0;
        m.writing=m.has_next=false;
        m.reset_done=!hit(ReceiverNoReset);
        break;
    case CsidIrqCmd:
        if (!write) break;
        m.rx_events&=~m.csid[CsidRxClear/4];m.done_events&=~m.csid[CsidDoneClear/4];m.path_events&=~m.csid[Rdi0Clear/4];
        if (m.csid[CsidTopClear/4]&1) m.reset_done=false;
        m.csid[CsidRxClear/4]=m.csid[CsidDoneClear/4]=m.csid[Rdi0Clear/4]=m.csid[CsidTopClear/4]=0;
        break;
    case CsidUpdate:
        if (!write) break;
        CHECK(v==0x100010,"update %x",v);
        m.next_address=m.ife[WmAddress/4];
        m.has_next=true;
        break;
    case CsidTopIrq: return m.reset_done;
    case CsidRxIrq: return m.rx_events;
    case CsidDoneIrq: return m.done_events;
    case Rdi0Irq: return m.path_events;
    case Rdi0Cfg0:
        if (write && (v>>31)) CHECK(engine_enabled(),"path open before the write engine is on");
        break;
    }
    return m.csid[reg/4];
}
static uint32_t engine(uint32_t reg,bool write,uint32_t v)
{
    CHECK(domain() && clocked(0) && clocked(4) && clocked(6),"write engine touched without power or clocks, reg=%x",reg);
    if (write) {
        if (m.fault==RouteEdited && m.our_bank && reg==WmPacker) m.tcr[m.our_bank]^=0x100;      // someone else, in the meantime
        if (reg==WmCfg && (v&1)) {
            CHECK(m.our_bank && m.tcr[m.our_bank]==0x809c351c,"write engine on with a changed bank");
            CHECK(m.our_bank && m.smr[claim.slot]==0x84600800 && (m.sctlr[m.our_bank]&1),"write engine on without its route");
            CHECK(m.ife[WmAddress/4]>=0x10000000,"write engine on without an address");
            event("engine+");
        }
        if (reg==WmCfg && !(v&1) && engine_enabled()) {
            CHECK((m.fault!=None && m.fault!=Stop) || !m.writing,"write engine off in the middle of a frame");
            event("engine-");
        }
        m.ife[reg/4]=v;
    }
    if (reg==IfeVersion) return m.fault==EngineDead ? 0 : 0x20000000;
    if (reg>=WmIrqPeriod && reg<=WmDropPattern) return 0;   // write only, as on the phone
    if (reg==WmAt) return m.active+(m.fault==EngineMoving ? (uint32_t)(m.ns/1000) : 0);
    return m.ife[reg/4];
}

// ---- Beginnings ----
static void picture_power_on(void)
{
    smmu_on();
    for (unsigned i=4;i<CAM_PLL_WORDS;i++) m.pll[i]=0x1000+i;
    m.pll[PllUser/4]=0x100;
    m.active=0x7f000000;
    claim.slot=claim.bank=0;
    memset(rings,0,sizeof rings);
    memset(&shared,0,sizeof shared);
    for (unsigned s=0;s<CamSensors;s++) {
        for (unsigned o=0;o<CamOptions;o++) CHECK(cam_set(s,o,cam_choice(s,o).normal),"normal value of %u",o);
        cam_set(s,CamFrames,5);
    }
}
static void picture_fault(enum fault f,unsigned at)
{
    if (f==PllWasOn) {m.pll[0]=5;m.pll[1]=1;}
    if (f==SmmuTaken) {static const uint32_t s[]={0x80000820,0x80000c00,0x84600800,0x80400c20};m.smr[20+at]=s[at%4];m.s2cr[20+at]=at&1 ? 0x10000 : 40;}
    if (f==SmmuFull) for (unsigned i=1;i<110;i++) if (!m.smr[i]) {m.smr[i]=0x80002000+i;m.s2cr[i]=0x20000;}
    if (f==SmmuNoBank) for (unsigned i=8;i<72;i++) m.cbar[i]=0x1f300;
    if (f==SmmuGlobal) m.gfsr=2;
    if (f==SmmuOther) m.cr0|=1;
}
