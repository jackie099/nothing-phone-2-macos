// SPDX-License-Identifier: BSD-2-Clause-Patent
// Stream 0x0541 (SLPI FastRPC session 1, sm8450.dtsi compute-cb@1) to a 4 MiB arena, and nothing else.
// Same 36-bit stage 1 regime, survey and install order as Adsp/AudioRoute.h. The mapping is never withdrawn:
// the DSP may still hold addresses in it after the link is stopped, so the pages belong to it until reboot.
// The speaker does withdraw its own between sounds, and wants the same slot back. That slot looks free, so skip it.
constexpr unsigned CpuPage=16384, Leaf=4096, Sid=0x0541;
constexpr unsigned Groups=113, Fault=0x20000, FsrMask=0xc00001fe;
constexpr unsigned smr(unsigned i){return 0x800+4*i;}
constexpr unsigned s2cr(unsigned i){return 0xc00+4*i;}
constexpr unsigned cbar(unsigned i){return 0x1000+4*i;}
constexpr unsigned attr(unsigned i){return 0x1800+4*i;}
constexpr unsigned context(unsigned i){return (128+i)*4096;}
static struct {uintptr_t v; unsigned n;} smmu;
static unsigned slot,bank,cbOffset;
static bool liveRoute;
static uint64_t tablePa,physical[SLPI_ARENA_PAGES];
static uint8_t *cpu[SLPI_ARENA_PAGES];
static IOBufferMemoryDescriptor *held[1+SLPI_ARENA_PAGES];
constexpr unsigned Bytes=SLPI_ARENA_PAGES*CpuPage;
static_assert(CpuPage==SLPI_ARENA_PAGE && Bytes==4u<<20 && !(SLPI_ARENA_IOVA&(Bytes-1)));
// One 16 KiB page holds four 4 KiB tables: level 1, level 2 and two level 3. Everything not listed faults.
static uint64_t descriptor(unsigned i,uint64_t base,const uint64_t *pa) {
    constexpr unsigned l1=SLPI_ARENA_IOVA>>30, l2=(SLPI_ARENA_IOVA>>21)&511;
    if (i==l1) return (base+4096)|3;
    if (i==512+l2 || i==512+l2+1) return (base+8192+4096*(i-512-l2))|3;
    if (i<1024) return 0;
    unsigned leaf=i-1024;
    // Normal non-cacheable, inner shareable, AF, nG, read-write, never executable.
    return (pa[leaf/4]+Leaf*(leaf%4))|(3ull<<53)|0xf43;
}
static bool fail(const char *s){IOLog("pong-slpi: %s\n",s);return false;}
static bool allowed(unsigned o,bool writing) {
    if ((o&3)||o>=smmu.n) return false;
    if (!writing&&(o==0||o==0x20||o==0x24||o==0x28||o==0x48||
        (o>=smr(0)&&o<smr(Groups))||(o>=s2cr(0)&&o<s2cr(Groups)))) return true;
    if (!slot||slot>=110||bank<8||bank>=72) return false;
    return o==smr(slot)||o==s2cr(slot)||o==cbar(bank)||o==attr(bank)||o/4096==128+bank;
}
static bool get(unsigned off,unsigned &v) {
    if (!allowed(off,false)||pong_touch_ld32(smmu.v+off,&v)) {
        IOLog("pong-slpi: SMMU read denied +%x\n",off);
        return false;
    }
    return true;
}
static bool expect(unsigned off,unsigned want,unsigned mask=~0u) {
    unsigned v;
    if (!get(off,v)) return false;
    if ((v&mask)==want) return true;
    IOLog("pong-slpi: SMMU +%x want=%x got=%x mask=%x\n",off,want,v,mask);
    return false;
}
static bool put(unsigned o,unsigned v) {return allowed(o,true)&&!pong_touch_st32(smmu.v+o,v);}
static bool wide(unsigned reg,uint64_t v,bool store) {
    unsigned off=context(bank)+reg;
    uint64_t r;
    return (reg==0x20||reg==0x28)&&allowed(off,true)&&
        (!store||!pong_touch_st64(smmu.v+off,v))&&!pong_touch_ld64(smmu.v+off,&r)&&r==v;
}
static bool anchors() {
    return desktopReady()&&expect(0x20,0x4c017e71)&&expect(0x24,0x6000004b)&&expect(0x28,0x5111)&&
        expect(0,0x200406,~0xf0000u)&&expect(0x48,0)&&
        expect(smr(0),0x80000000)&&expect(s2cr(0),73)&&expect(smr(112),0x800000e0)&&expect(s2cr(112),74)&&
        expect(smr(111),0x800005b6)&&expect(s2cr(111),6)&&expect(smr(110),0x800005a3)&&expect(s2cr(110),7);
}
static bool survey(bool discover,bool routed=false) {
    if (!anchors()) return false;
    bool used[72]={};
    if (discover) slot=bank=0;
    const unsigned parked=pong_audio_route_slot();
    for (unsigned i=109;i;i--) {
        unsigned m,r;
        if (!get(smr(i),m)||m==~0u) return false;
        if (!discover&&slot==i) {
            if (m!=(routed?(0x80000000|Sid):0)||!expect(s2cr(i),routed?bank:Fault)) return false;
        } else if (m>>31) {
            if (!((m^Sid)&65535&~(m>>16&32767))) return fail("overlapping SID 541");
            if (!get(s2cr(i),r)||(r&0x30000)==0x30000) return false;
            if (!(r&0x30000)&&(r&255)<72) used[r&255]=true;
        } else if (discover&&!slot&&i!=parked&&!m&&get(s2cr(i),r)&&r==Fault) slot=i;
    }
    if (!slot) return fail("no FAULT slot");
    if (!discover) return !used[bank];
    for (bank=8;bank<72;bank++) {
        unsigned a,b,s,f;
        if (used[bank]||!get(cbar(bank),a)||a||!get(attr(bank),b)||b||
            !get(context(bank),s)||(s&0x61)||!get(context(bank)+0x58,f)||(f&FsrMask)) continue;
        cbOffset=context(bank);
        return true;
    }
    return fail("no empty S1 bank");
}
constexpr uint64_t Tag=uint64_t(Sid)<<48;
static bool image(bool enabled) {
    unsigned cb=context(bank);
    return expect(cbar(bank),0x1f300)&&expect(attr(bank),1)&&expect(cb+0x10,0x38011,~0x60u)&&
        expect(cb+0x30,0x809c351c)&&wide(0x20,tablePa|Tag,false)&&wide(0x28,Tag,false)&&
        expect(cb+0x38,0xff44)&&expect(cb+0x3c,0)&&expect(cb+0x58,0,FsrMask)&&
        expect(cb,enabled?0x21:0,enabled?~0x1006u:~0u);
}
static bool syncAsid() {
    if (!put(cbOffset+0x610,Sid)||!put(cbOffset+0x7f0,~0u)) return false;
    for (unsigned i=0;i<4000;i++) {
        unsigned v;
        if (!get(cbOffset+0x7f4,v)||v>1) return false;
        if (!v) {__asm__ volatile("dsb sy":::"memory");return true;}
        IODelay(5);
    }
    return false;
}
static bool install() {
    unsigned cb=context(bank);
    if (!survey(false)||!expect(cbar(bank),0)||!expect(attr(bank),0)||!expect(cb,0,0x61)||
        !expect(cb+0x58,0,FsrMask)) return false;
    if (!put(cb,0)||!expect(cb,0)||!put(attr(bank),1)||!put(cbar(bank),0x1f300)||
        !put(cb+0x10,0x38011)||!put(cb+0x30,0x809c351c)||!wide(0x20,tablePa|Tag,true)||
        !wide(0x28,Tag,true)||!put(cb+0x38,0xff44)||!put(cb+0x3c,0)||
        !image(false)||!syncAsid()||!image(false)||!survey(false)||!put(cb,0x1027)||!image(true)) return false;
    if (!survey(false)||!put(s2cr(slot),bank)||!expect(s2cr(slot),bank)||!expect(smr(slot),0)||
        !anchors()||!put(smr(slot),0x80000000|Sid)) return false;
    liveRoute=true;
    return survey(false,true)&&image(true);
}
struct Lease {
    bool locked;
    Lease():locked(pong_audio_route_lock()) {}
    ~Lease() {if (locked) pong_audio_route_unlock();}
};
static void *page(unsigned index,uint64_t &pa) {
    auto b=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|
        IOOptionBits(kIOMemoryMapperNone),CpuPage,CpuPage);
    if (!b) return nullptr;
    held[index]=b; // one shot, including every failure
    IOByteCount n=0;
    pa=b->getPhysicalSegment(0,&n,kIOMemoryMapperNone);
    if (n<CpuPage || pa<gPhysBase || (pa&(CpuPage-1)) || pa>(1ull<<36)-CpuPage ||
        !pmap_valid_page(ppnum_t(pa>>14))) return nullptr;
    return b->getBytesNoCopy();
}
static void clean(const void *p,unsigned bytes) {
    for (uintptr_t a=(uintptr_t)p&~uintptr_t(63);a<(uintptr_t)p+bytes;a+=64)
        __asm__ volatile("dc civac,%0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
}
static bool setup() {
    if (IOMapper::gSystem || PAGE_SIZE!=CpuPage || !desktopReady()) return false;
    auto t=(uint64_t *)page(0,tablePa);
    if (!t) return fail("no table page");
    for (unsigned i=0;i<SLPI_ARENA_PAGES;++i) {
        auto p=(uint8_t *)page(i+1,physical[i]);
        if (!p || physical[i]==tablePa) return fail("no arena page");
        for (unsigned j=0;j<i;++j) if (physical[i]==physical[j]) return false;
        bzero(p,CpuPage);
        clean(p,CpuPage);
        cpu[i]=p;
    }
    for (unsigned i=0;i<CpuPage/8;++i) t[i]=descriptor(i,tablePa,physical);
    clean(t,CpuPage);
    for (unsigned i=0;i<CpuPage/8;++i) if (t[i]!=descriptor(i,tablePa,physical)) return false;
    smmu={map(0x15000000,0x100000),0x100000};
    Lease lock;
    if (!smmu.v || !lock.locked || !survey(true) || !install()) return fail("SID 541 not routed");
    IOLog("pong-slpi: SID 541 CB%u slot=%u arena %x+%x ready\n",bank,slot,SLPI_ARENA_IOVA,Bytes);
    return true;
}
// Fault status of our own bank, zero while healthy.
static unsigned faults() {
    unsigned v=0;
    return liveRoute && get(cbOffset+0x58,v) ? v&FsrMask : 0;
}
static unsigned faultAddress() {
    unsigned v=0;
    return liveRoute && get(cbOffset+0x60,v) ? v : 0;
}
