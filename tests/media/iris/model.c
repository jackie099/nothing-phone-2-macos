// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host model of the clocks, power switches, votes, SMMU, secure world and firmware that PongIrisCore.c drives, with a cache that
// really has to be flushed and a firmware that only sees memory through the page tables. Every access that would reset the phone or
// disturb another driver is a "violation". Written from the same sources as the driver (Linux 7.3), not from the driver.
#include "model.h"
#include "QcomIrisHfi.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

struct plan plan_now;
struct seen seen;
static bool quiet;
void model_quiet(bool q) {quiet=q;}
#define VIOLATION(...) do {if (seen.violations++<5) {printf("  VIOLATION at step %ld (%s): ",seen.steps,last_phase);printf(__VA_ARGS__);printf("\n");}} while (0)
static const char *last_phase="";
static uint64_t now_us;

// ---- Memory: cpu is what the driver sees, dram what the block sees; for cached memory they meet only in a flush ----
struct block {uint8_t *cpu,*dram,*clean; size_t bytes; bool uncached; uint32_t *frame;};
enum {Blocks=1024, Frames=1<<17};         // 2 GiB
static struct block *blocks[Blocks];
static struct {struct block *b; uint32_t page; unsigned known;} frames[Frames]; static uint32_t frame_next;     // physical page -> block, scattered
#define DRAM 0x800000000ull
static uint64_t frame_pa(uint32_t f) {return DRAM+((uint64_t)((f*7919u)%Frames)<<14);}
static uint32_t frame_inverse(void)     // of 7919 modulo Frames
{
    static uint32_t inverse;
    if (!inverse) for (inverse=1;(inverse*7919u)%Frames!=1;inverse+=2);
    return inverse;
}
static uint8_t *dram(uint64_t pa)
{
    if (pa<DRAM || pa>=DRAM+((uint64_t)Frames<<14)) return NULL;
    const uint32_t slot=(uint32_t)((pa-DRAM)>>14);
    const uint32_t f=(slot*frame_inverse())%Frames;
    if (!frames[f].b) return NULL;
    return frames[f].b->dram+(size_t)frames[f].page*IRIS_CPU_PAGE+(pa&(IRIS_CPU_PAGE-1));
}
uint64_t iris_hw_memory_start(void) {return DRAM;}
// XNU on arm64 maps the memory of all drivers into 1.5 GiB of addresses, and no piece over 96 MiB (IOLib.cpp). A third is left to the others.
void *iris_hw_memory(size_t bytes,enum iris_memory kind,void **handle)
{
    const bool ours=kind!=IrisMemoryBlock;
    *handle=NULL;
    if (++seen.memory==plan_now.memory_at) return NULL;
    if (ours && (bytes>96u<<20 || seen.mapped+bytes>1024u<<20)) return NULL;
    const uint32_t pages=(uint32_t)(bytes/IRIS_CPU_PAGE);
    unsigned slot=0;
    while (slot<Blocks && blocks[slot]) slot++;
    assert(bytes && !(bytes%IRIS_CPU_PAGE) && slot<Blocks);
    struct block *b=calloc(1,sizeof *b);
    b->bytes=bytes;
    b->uncached=kind==IrisMemoryUncached;
    if (ours) {
        b->cpu=aligned_alloc(IRIS_CPU_PAGE,bytes);
        memset(b->cpu,0,bytes);
        seen.mapped+=bytes;
        if (seen.mapped>seen.most_mapped) seen.most_mapped=seen.mapped;
    }
    if (b->uncached) b->dram=b->cpu;
    else {b->dram=calloc(1,bytes);if (ours) b->clean=calloc(1,bytes);}
    b->frame=malloc(pages*sizeof *b->frame);
    for (uint32_t p=0,tries=0;p<pages;frame_next=(frame_next+1)%Frames) {
        assert(++tries<=Frames);
        if (frames[frame_next].b) continue;
        frames[frame_next].b=b;frames[frame_next].page=p;frames[frame_next].known=0;
        b->frame[p++]=frame_next;
    }
    blocks[slot]=b;
    seen.live++;
    seen.bytes+=bytes;
    if (seen.bytes>seen.most_bytes) seen.most_bytes=seen.bytes;
    *handle=b;
    return b->cpu;
}
uint64_t iris_hw_memory_page(void *handle,unsigned page)
{
    struct block *b=handle;
    assert(b && b->frame);
    return page<b->bytes/IRIS_CPU_PAGE ? frame_pa(b->frame[page]) : 0;
}
static bool block_powered(void);
static bool routed(void);
static unsigned tlb_now=1;              // what the SMMU remembers is as old as this, or forgotten
static bool mapped_now(const struct block *b);
static void block_free(struct block *b)
{
    for (size_t p=0;p<b->bytes/IRIS_CPU_PAGE;p++) frames[b->frame[p]].b=NULL;
    for (unsigned i=0;i<Blocks;i++) if (blocks[i]==b) blocks[i]=NULL;
    free(b->cpu);
    if (!b->uncached) {free(b->dram);free(b->clean);}
    free(b->frame);
    free(b);
}
void iris_hw_memory_free(void *handle)
{
    struct block *b=handle;
    assert(b);
    if (block_powered() || routed()) {
        if (mapped_now(b)) VIOLATION("memory given back while the page tables lead to it");
        for (size_t p=0;p<b->bytes/IRIS_CPU_PAGE;p++) if (frames[b->frame[p]].known==tlb_now) {VIOLATION("memory given back while the TLB still knows it");break;}
        seen.while_on++;
    }
    seen.freed++;
    seen.live--;
    seen.bytes-=b->bytes;
    if (b->cpu) seen.mapped-=b->bytes;
    block_free(b);
}
void iris_hw_flush(const void *data,size_t bytes)
{
    const uint8_t *p=data;
    for (unsigned i=0;i<Blocks;i++) {
        struct block *b=blocks[i];
        if (!b || !b->cpu || p<b->cpu || p>=b->cpu+b->bytes) continue;
        assert(p+bytes<=b->cpu+b->bytes);
        if (b->uncached) return;
        size_t from=(size_t)(p-b->cpu)&~63ull,end=((size_t)(p-b->cpu)+bytes+63)&~63ull;
        for (;from<end;from+=64) {
            if (memcmp(b->cpu+from,b->clean+from,64)) memcpy(b->dram+from,b->cpu+from,64);      // dirty: written back
            else memcpy(b->cpu+from,b->dram+from,64);                                           // clean: dropped and read again
            memcpy(b->clean+from,b->cpu+from,64);
        }
        return;
    }
    VIOLATION("flush of memory that is not ours");
}
uint32_t iris_hw_crc32(uint32_t crc,const void *data,size_t bytes) {return (uint32_t)crc32(crc,data,(uInt)bytes);}

// ---- Registers ----
static uint32_t gcc[3];                 // ahb, xo, axi
static uint32_t cc_cbcr[3];             // ahb, xo, sleep
static uint32_t pll[15], rcg_cmd, rcg_cfg, rcg_live, gdsc[2], clk[2]; static int pll_wait, rcg_wait, gdsc_wait[2], clk_wait[2];
static uint32_t vpu[0xf0000/4], vpu_boot_wait;
static uint32_t db[0x20000/4];
struct tcs {uint32_t wait,ctl,idle,enable,cmd[3],done,answer; int busy;};
static struct tcs tcs[3]; static uint32_t rsc_irq, rsc_pending; static int lease_held, route_held;
static uint32_t vote_mxc, vote_mmcx, vote_mm1;
static uint32_t smr[113], s2cr[113], cbar[128], cba2r[128], bank[128][1024], smr0[113], s2cr0[113], cbar0[128]; static uint64_t ttbr[128][2]; static int sync_wait;
static uint32_t smmu_global_fault; static bool tlb_asked,tlb_told;
enum {A_MXC=0x300a0, A_MMCX=0x30080, A_MM1=0x50014};

static bool pll_locked(void) {return pll[0]>>31;}
static bool rcg_runs(void) {return !(rcg_live&0x700) ? true : (rcg_live&0x700)==0x100 && pll_locked() && (pll[0]&1) && (pll[6]&7);}
static bool root_wanted(void) {return (rcg_cmd&2) || (clk[0]&1) || (clk[1]&1);}
static bool gdsc_up(int i) {return gdsc[i]>>31;}
static bool ctl_runs(void) {return gdsc_up(0) && (clk[0]&1) && !(clk[0]>>31) && rcg_runs();}
static bool core_runs(void) {return gdsc_up(1) && (clk[1]&1) && rcg_runs();}
static bool axi_runs(void) {return (gcc[2]&1) && !(gcc[2]&4);}
static bool block_powered(void) {return gdsc_up(0) || gdsc_up(1);}

static void model_firmware_gone(void);
static void put_name(uint32_t at,const char *name) {char id[8]={0};memcpy(id,name,strlen(name));memcpy(&db[at/4],id,8);}
void model_reset(void)
{
    for (unsigned i=0;i<Blocks;i++) if (blocks[i]) block_free(blocks[i]);
    frame_next=0;
    tlb_now++;
    tlb_asked=false;
    memset(&seen,0,sizeof seen);
    memset(gcc,0,sizeof gcc);memset(pll,0,sizeof pll);memset(vpu,0,sizeof vpu);memset(db,0,sizeof db);memset(tcs,0,sizeof tcs);
    gcc[0]=gcc[1]=plan_now.gcc_off ? 0x80000000u : 1;
    gcc[2]=0x80000000u;
    cc_cbcr[0]=cc_cbcr[1]=cc_cbcr[2]=plan_now.cc_off ? 0x80000000u : 1;
    pll[6]=1;pll[4]=0x44440000;pll[8]=0x1234;
    rcg_cmd=0x80000000u;rcg_cfg=rcg_live=0;
    gdsc[0]=gdsc[1]=0x0004ff01&~0xff00u;
    clk[0]=clk[1]=0x80000000u;
    pll_wait=rcg_wait=vpu_boot_wait=0;memset(gdsc_wait,0,sizeof gdsc_wait);memset(clk_wait,0,sizeof clk_wait);
    lease_held=route_held=sync_wait=0;
    rsc_irq=0;rsc_pending=0;
    for (int i=0;i<3;i++) tcs[i]=(struct tcs){.idle=1,.wait=0,.cmd={0x11,0x22,0x33}};
    vote_mxc=plan_now.camera ? 2 : 0;vote_mmcx=4;vote_mm1=0;
    // Command database: version, magic, headers, then the entries of an ARC (3) and a BCM (5) block, and their data.
    db[0]=0x10000;db[1]=0x0c0330db;
    db[2]=3|0x100u<<16;db[3]=0x400|3u<<16;             // entries at 0x100, data at 0x400, 3 of them
    db[6]=5|0x200u<<16;db[7]=0x500|2u<<16;
    static const struct {uint32_t at; const char *name; uint32_t address,data;} e[]={
        {0x100,"cx.lvl",0x30000,0x0000|4},{0x118,"mxc.lvl",A_MXC,0x0010u<<16|18},{0x130,"mmcx.lvl",A_MMCX,0x0030u<<16|12},
        {0x200,"SH0",0x50000,8},{0x218,"MM1",A_MM1,0x0010u<<16|8}};
    for (unsigned i=0;i<sizeof e/sizeof *e;i++) {put_name(144+e[i].at,e[i].name);db[(144+e[i].at+16)/4]=e[i].address;db[(144+e[i].at+20)/4]=e[i].data;}
    static const uint16_t mxc[9]={0,16,192,224,256,320,384,416,448},mmcx[6]={0,64,128,192,256,384};
    memcpy((uint8_t *)db+144+0x410,mxc,sizeof mxc);memcpy((uint8_t *)db+144+0x430,mmcx,sizeof mmcx);
    // SMMU as the bootloader and the other drivers leave it
    memset(cbar,0,sizeof cbar);memset(cba2r,0,sizeof cba2r);memset(bank,0,sizeof bank);memset(ttbr,0,sizeof ttbr);
    for (int i=0;i<113;i++) {smr[i]=0;s2cr[i]=0x20000;}
    smr[0]=0x80000000;s2cr[0]=73;smr[112]=0x800000e0;s2cr[112]=74;smr[111]=0x800005b6;s2cr[111]=6;smr[110]=0x800005a3;s2cr[110]=7;
    smr[109]=0x80001c00;s2cr[109]=8;cbar[8]=0x1f300;cba2r[8]=1;bank[8][0]=0x1027;       // Wi-Fi
    smr[108]=0;                         // the group the sound driver comes back to
    memcpy(smr0,smr,sizeof smr);memcpy(s2cr0,s2cr,sizeof s2cr);memcpy(cbar0,cbar,sizeof cbar);
    smmu_global_fault=0;
    model_firmware_gone();
}

// ---- SMMU as the video block sees it ----
static struct {unsigned known; uint64_t page;} tlb[1u<<20];
static bool mapped_now(const struct block *b)
{
    for (int k=0;k<128;k++) {
        if (!(bank[k][0]&1) || ttbr[k][0]>>48!=0x2180) continue;
        const uint8_t *one=dram(ttbr[k][0]&0xffffffff0ull);
        for (int i=0;one && i<4;i++) {
            uint64_t d;
            memcpy(&d,one+8*i,8);
            const uint8_t *two=(d&3)==3 ? dram(d&0xffffff000ull) : NULL;
            for (int j=0;two && j<512;j++) {
                memcpy(&d,two+8*j,8);
                const uint8_t *three=(d&3)==3 ? dram(d&0xffffff000ull) : NULL;
                for (int l=0;three && l<512;l++) {
                    memcpy(&d,three+8*l,8);
                    if (!(d&3)) continue;
                    const uint8_t *to=dram(d&0xfffffc000ull);
                    if (to && to>=b->dram && to<b->dram+b->bytes) return true;
                }
            }
        }
    }
    return false;
}
static bool translate(uint32_t stream,uint32_t iova,bool write,uint8_t **at)
{
    int hit=-1;
    for (int i=0;i<113;i++) if (smr[i]>>31 && !((smr[i]^stream)&0xffff&~(smr[i]>>16&0x7fff))) {
        if (hit>=0) VIOLATION("two groups match stream %x",stream);
        hit=i;
    }
    if (hit<0 || (s2cr[hit]&0x30000)==0x20000) {smmu_global_fault=2;VIOLATION("stream %x without a route",stream);return false;}
    const uint32_t b=s2cr[hit]&255,*r=bank[b];
    if (!(r[0]&1) || cbar[b]!=0x1f300 || cba2r[b]!=1 || r[4]!=0x38011 || r[12]!=0x809c351c || r[14]!=0xff44) {VIOLATION("bank %u is not set up",b);return false;}
    uint64_t table=ttbr[b][0]&0xffffffff0ull,d=0;
    if (ttbr[b][0]>>48!=0x2180) VIOLATION("address space number");
    static const int shift[3]={30,21,12};
    if (tlb[iova>>12].known==tlb_now) {         // remembered, whatever the tables say now
        *at=dram(tlb[iova>>12].page);
        if (!*at) {VIOLATION("an address of the past, %x",iova);return false;}
        *at+=iova&4095;
        return true;
    }
    for (int l=0;l<3;l++) {
        const uint8_t *t=dram(table);
        if (!t) {VIOLATION("page table outside of memory");return false;}
        memcpy(&d,t+8*(iova>>shift[l]&511),8);
        if ((d&3)!=3) {
            seen.smmu_faults++;
            bank[b][0x58/4]|=2;bank[b][0x60/4]=iova;
            return false;
        }
        table=d&0xffffff000ull;
    }
    if ((d&0xfff)!=0xf43 || d>>53!=3) VIOLATION("page attributes %llx",(unsigned long long)d);
    *at=dram(table);
    if (!*at) {VIOLATION("mapped page is not ours, %llx",(unsigned long long)table);return false;}
    *at+=iova&4095;
    (void)write;
    tlb[iova>>12].known=tlb_now;tlb[iova>>12].page=table;
    frames[(((uint32_t)((table-DRAM)>>14))*frame_inverse())&0xffffu].known=tlb_now;
    return true;
}
static bool dma(uint32_t iova,void *data,size_t bytes,bool write)
{
    uint8_t *p=data;
    while (bytes) {
        const size_t n=4096-(iova&4095)<bytes ? 4096-(iova&4095) : bytes;
        uint8_t *at;
        if (!translate(iova&1 ? 0x2180 : (iova&4096) ? 0x2187 : 0x2580,iova,write,&at)) return false;
        if (write) memcpy(at,p,n);
        else memcpy(p,at,n);
        iova+=(uint32_t)n;p+=n;bytes-=n;
    }
    return true;
}
static bool routed(void) {for (int i=0;i<113;i++) if (smr[i]>>31 && ((smr[i]&0xffff)==0x2180 || (smr[i]&0xffff)==0x2187)) return true;return false;}

// ---- Secure world ----
static uint8_t *image; static bool have_image;
static uint8_t carveout[IRIS_CARVEOUT_BYTES], expected[IRIS_CARVEOUT_BYTES], part[IRIS_CARVEOUT_BYTES], metadata[0x151c]; static int pas; static bool carveout_open;
bool model_firmware(const char *path)
{
    FILE *f=fopen(path,"rb");
    if (!f) return false;
    image=malloc(IRIS_FIRMWARE_BYTES);
    have_image=fread(image,1,IRIS_FIRMWARE_BYTES,f)==IRIS_FIRMWARE_BYTES;
    fclose(f);
    if (!have_image) return false;
    uint16_t n;uint32_t phoff;
    memcpy(&n,image+44,2);memcpy(&phoff,image+28,4);
    memcpy(metadata,image,0x2b4);
    for (unsigned i=0;i<n;i++) {        // own small loader, to compare with
        uint32_t h[8];
        memcpy(h,image+phoff+32*i,32);
        if ((h[6]>>24&7)==2) {assert(h[4]==0x1268);memcpy(metadata+0x2b4,image+h[1],h[4]);}
        else if (h[0]==1 && h[5]) {assert(h[3]-0x0f500000u+h[5]<=IRIS_CARVEOUT_BYTES);memcpy(expected+(h[3]-0x0f500000u),image+h[1],h[4]);memset(part+(h[3]-0x0f500000u),1,h[5]);}
    }
    iris_use_firmware(image);
    return true;
}
bool iris_hw_carveout_open(void) {if (pas!=2) VIOLATION("carveout opened in state %d",pas);seen.opened++;return carveout_open=true;}
void iris_hw_carveout_close(void) {carveout_open=false;}
bool iris_hw_carveout_store(uint32_t offset,const uint8_t *data,uint32_t bytes)
{
    if (!carveout_open || pas!=2) VIOLATION("carveout written in state %d",pas);
    assert(offset<=IRIS_CARVEOUT_BYTES && bytes<=IRIS_CARVEOUT_BYTES-offset);
    if (++seen.stores==plan_now.store_at) return false;
    if (data) memcpy(carveout+offset,data,bytes);
    else memset(carveout+offset,0,bytes);
    return true;
}
static bool fw_running, stop_asked; static void fw_power_on(void);
int iris_hw_scm(unsigned call,uint64_t pa,int64_t *answer)
{
    const bool refuse=++seen.scm==plan_now.scm_at;
    if (call==IrisScmStart) stop_asked=false;
    if (call==IrisScmStop) stop_asked=true;
    *answer=0;
    if (refuse && !plan_now.scm_how) return -5;
    switch (call) {
    case IrisScmSupported: *answer=0;return -6;                          // as on the phone
    case IrisScmInit: {
        const uint8_t *m=dram(pa);
        if (!m || memcmp(m,metadata,sizeof metadata)) VIOLATION("metadata is not the image's");
        pas=1;
        memset(carveout,0xaa,sizeof carveout);
        break;
    }
    case IrisScmMemory: if (pas!=1) VIOLATION("PAS order");pas=2;break;
    case IrisScmStart:
        if (pas!=2) VIOLATION("PAS order");
        if (carveout_open) VIOLATION("carveout is still mapped");
        if (!ctl_runs() || !core_runs() || !axi_runs()) VIOLATION("firmware started without power");
        for (uint32_t i=0;i<IRIS_CARVEOUT_BYTES;i++) if (carveout[i]!=(part[i] ? expected[i] : 0xaa)) {VIOLATION("firmware differs at %x",i);break;}
        pas=3;fw_running=true;fw_power_on();seen.started_once=true;
        break;
    case IrisScmProtect: if (pas!=3) VIOLATION("PAS order");break;
    case IrisScmStop: if (pas<2) VIOLATION("PAS order");if (!ctl_runs()) VIOLATION("firmware stopped without power");pas=0;fw_running=false;break;
    default: VIOLATION("unknown secure call");
    }
    return refuse ? -6 : 0;             // done, but the answer says no
}

// ---- Firmware: older generation 2 behaviour (notes/pmos-setup.md), several sessions ----
struct out {uint64_t due; uint32_t bytes; uint8_t data[1024];};
enum {Outs=8192, Sessions=16};
// What a picture holds, as this firmware's log of op 10 shows it (logs/op10-h264-720p.txt): each needs a picture buffer of the program
// ("raw"), one of the driver's for the reference (DPB), and motion vectors ("colmv"). The program's comes back with the picture. The
// other two stay with it until three newer pictures, or a key frame, have replaced it: also over a drain.
// The firmware forgets its references without letting go of them when the stream side begins again while the picture side goes on:
// RESUME after a drain, or STOP and START (notes/pmos-setup.md, Firefox' loops). Those DPBs never come back; with the picture side
// stopped as well all of them do.
enum {References=3, Colmv=9, Ahead=8};          // units that are taken before their pictures can begin
enum dpb {Free, Held, Forgotten};
struct unit {uint32_t magic,frame,frames,width,height,ten,bytes,codec;};
enum phase {Run, Asked, Flushing, Ended};       // settings change sent; input resumed: the old pictures go; last one gone: waits for the raw port
struct session {
    bool used,failed,streaming[3],paused,told,handled,draining,by_decoding; unsigned number; enum phase phase;
    uint32_t id,codec,stride,lines,fourcc,subscribed[3],size;           // size: width and height of the stream, as announced or as found
    struct {bool ours; struct qcom_iris_hfi_buffer b;} raw[32]; unsigned raws;
    struct qcom_iris_hfi_buffer in[64]; unsigned ins,in_done;
    struct qcom_iris_hfi_buffer internal[64],going[16]; unsigned internals,goings;      // going: asked back, and not given yet
    struct {enum dpb state; struct qcom_iris_hfi_buffer b;} dpb[64]; unsigned dpbs, reference[References],references; bool starved;
    unsigned decoded,next;
    struct {bool full,corrupt; unsigned number; struct unit u; uint64_t stamp;} order[Ahead];      // number: in the order of decoding
};
static struct fw {
    bool up,initialised,dead; uint32_t queue,header; unsigned opened;
    struct out *out; unsigned outs,taken;
    struct session s[Sessions];
} fw;
static void fw_power_on(void) {free(fw.out);memset(&fw,0,sizeof fw);fw.out=calloc(Outs,sizeof *fw.out);}
static void model_firmware_gone(void) {free(fw.out);memset(&fw,0,sizeof fw);pas=0;fw_running=stop_asked=carveout_open=false;}
unsigned model_sessions(void) {unsigned n=0;for (unsigned i=0;i<Sessions;i++) n+=fw.s[i].used;return n;}
static struct session *session_of(uint32_t id) {for (unsigned i=0;i<Sessions;i++) if (fw.s[i].used && fw.s[i].id==id) return &fw.s[i];return NULL;}
static uint8_t pixel(uint32_t frame,uint32_t x,uint32_t y,bool chroma) {return (uint8_t)(frame*37+x*3+y*5+(chroma ? 101 : 0)+(x*y>>5));}
void model_row(uint8_t *to,uint32_t frame,uint32_t y,uint32_t width,bool ten,bool chroma)
{
    for (uint32_t x=0;x<width;x++) {
        if (!ten) to[x]=pixel(frame,x,y,chroma);
        else {const uint16_t v=(uint16_t)((pixel(frame,x,y,chroma)*4+(x&3))<<6);memcpy(to+2*x,&v,2);}
    }
}
static struct out *fw_new(uint32_t session)
{
    assert(fw.outs-fw.taken<Outs);
    struct out *o=&fw.out[fw.outs++%Outs];
    o->due=now_us+300;
    const struct qcom_iris_hfi_header h={.size=sizeof h,.session_id=session,.header_id=++fw.header};
    memcpy(o->data,&h,sizeof h);
    o->bytes=sizeof h;
    return o;
}
static void fw_add(struct out *o,uint32_t type,uint32_t flags,uint32_t info,uint32_t port,const void *payload,uint32_t bytes)
{
    const struct qcom_iris_hfi_packet p={.size=(uint32_t)sizeof p+bytes,.type=type,.flags=flags,.payload_info=info,.port=port};
    assert(o->bytes+p.size<=sizeof o->data);
    memcpy(o->data+o->bytes,&p,sizeof p);
    if (bytes) memcpy(o->data+o->bytes+sizeof p,payload,bytes);
    o->bytes+=p.size;
    struct qcom_iris_hfi_header *h=(struct qcom_iris_hfi_header *)o->data;
    h->size=o->bytes;h->num_packets++;
}
static void fw_reply(const struct session *s,uint32_t type,uint32_t port) {fw_add(fw_new(s->id),type,HFI_FW_FLAGS_SUCCESS,HFI_PAYLOAD_NONE,port,NULL,0);}
static void fw_error(struct session *s,const char *why,uint32_t code)
{
    if (!quiet) printf("  firmware: session error %x, %s\n",code,why);
    s->failed=true;
    seen.session_errors++;
    fw_add(fw_new(s->id),code,HFI_FW_FLAGS_SESSION_ERROR,HFI_PAYLOAD_NONE,HFI_PORT_NONE,NULL,0);
}
static void fw_say(const char *text)
{
    uint8_t m[160]={0};
    struct hfi_debug_header h={.size=(uint32_t)(sizeof h+1+strlen(text)+1+3)&~3u};
    memcpy(m,&h,sizeof h);memcpy(m+sizeof h+1,text,strlen(text));
    struct qcom_iris_queue_header q;
    const uint32_t at=fw.queue+(uint32_t)offsetof(struct qcom_iris_queue_table,q_hdr)+QcomIrisDbgQ*(uint32_t)sizeof q;
    if (!dma(at,&q,sizeof q,false)) return;
    if (q.write_idx*4+h.size>=q.q_size*4) return;
    dma(q.start_addr+q.write_idx*4,m,h.size,true);
    q.write_idx+=h.size/4;
    dma(at+(uint32_t)offsetof(struct qcom_iris_queue_header,write_idx),&q.write_idx,4,true);
}
static void fw_deliver(void)
{
    while (fw.up && !fw.dead && fw.taken<fw.outs && fw.out[fw.taken%Outs].due<=now_us) {
        const struct out *o=&fw.out[fw.taken%Outs];
        struct qcom_iris_queue_header q;
        const uint32_t at=fw.queue+(uint32_t)offsetof(struct qcom_iris_queue_table,q_hdr)+QcomIrisMsgQ*(uint32_t)sizeof q;
        if (!dma(at,&q,sizeof q,false)) return;
        uint32_t w=q.write_idx*4;
        const uint32_t room=q.q_size*4,filled=(w+room-q.read_idx*4)%room;
        if (filled+o->bytes>=room) return;      // later
        fw.taken++;
        for (uint32_t i=0;i<o->bytes;i+=4) {dma(q.start_addr+w,(void *)(o->data+i),4,true);w=(w+4)%room;}
        w/=4;
        dma(at+(uint32_t)offsetof(struct qcom_iris_queue_header,write_idx),&w,4,true);
        vpu[0xb000c/4]|=4;
        seen.sent++;
    }
}
static void give(const struct session *s,uint32_t port,struct qcom_iris_hfi_buffer *b,uint32_t flags,uint32_t picture,bool corrupt)
{
    struct out *o=fw_new(s->id);
    b->flags=flags;
    if (corrupt) fw_add(o,HFI_INFO_DATA_CORRUPT,HFI_FW_FLAGS_INFORMATION,HFI_PAYLOAD_NONE,port,NULL,0);
    if (picture) fw_add(o,HFI_PROP_PICTURE_TYPE,0,HFI_PAYLOAD_U32,port,&picture,4);
    fw_add(o,HFI_CMD_BUFFER,HFI_FW_FLAGS_SUCCESS,HFI_PAYLOAD_STRUCTURE,port,b,sizeof *b);
}
static int free_raw(const struct session *s) {for (unsigned i=0;i<s->raws;i++) if (s->raw[i].ours) return (int)i;return -1;}
static int free_dpb(const struct session *s) {for (unsigned i=0;i<s->dpbs;i++) if (s->dpb[i].state==Free) return (int)i;return -1;}
static void forget(struct session *s,enum dpb what)
{
    for (unsigned i=0;i<s->references;i++) s->dpb[s->reference[i]].state=what;
    if (what==Forgotten) seen.forgotten+=s->references;
    s->references=0;
}
// The firmware reckons the work memory from that size, when the units' side starts and when it goes on, and takes none that is smaller
// ("Attach fail reason %d, insufficient memory"). For all codecs it is the driver's formula without anything to spare; below 1280x736 it
// does not depend on the size. The others are not checked here: 720p shows that they may be a little smaller.
static bool work_fits(struct session *s)
{
    const uint32_t w=((s->size>>16)+15)&~15u,h=((s->size&0xffff)+15)&~15u,need=6*(w*h>1280*736 ? w*h : 1280*736);
    for (unsigned k=0;k<s->internals;k++) if (s->internal[k].type==HFI_BUFFER_BIN && s->internal[k].buffer_size<need) {
        fw_error(s,"work memory is too small",HFI_ERROR_INSUFFICIENT_RESOURCES);
        return false;
    }
    return true;
}
static void settings(struct session *s,const struct unit *u,uint32_t width)
{
    struct out *o=fw_new(s->id);
    const uint32_t a=u->codec==0 ? 16 : 8,cw=(width+a-1)/a*a,ch=(u->height+a-1)/a*a,in=HFI_PORT_BITSTREAM;      // 2160 lines are 2160 (logs/vt3-op10.txt)
    uint32_t v[2]={cw<<16|ch,0};
    fw_add(o,HFI_PROP_BITSTREAM_RESOLUTION,0,HFI_PAYLOAD_U32,in,v,4);
    v[0]=0;v[1]=(cw-width)<<16|(ch-u->height);
    fw_add(o,HFI_PROP_CROP_OFFSETS,0,HFI_PAYLOAD_64_PACKED,in,v,8);
    v[0]=u->ten ? 10<<16|10 : 8<<16|8;fw_add(o,HFI_PROP_LUMA_CHROMA_BIT_DEPTH,0,HFI_PAYLOAD_U32,in,v,4);
    v[0]=1;fw_add(o,HFI_PROP_CODED_FRAMES,0,HFI_PAYLOAD_U32,in,v,4);
    v[0]=plan_now.many ? 40 : plan_now.pictures ? (uint32_t)plan_now.pictures : u->codec==0 ? 6 : u->codec==1 ? 7 : 9;fw_add(o,HFI_PROP_BUFFER_FW_MIN_OUTPUT_COUNT,0,HFI_PAYLOAD_U32,in,v,4);
    fw_add(o,HFI_CMD_SETTINGS_CHANGE,0,HFI_PAYLOAD_NONE,in,NULL,0);
    s->paused=true;
    s->size=cw<<16|ch;
}
static bool draw(struct session *s,const struct unit *u,const struct qcom_iris_hfi_buffer *b,bool corrupt)
{
    static uint8_t line[16384];
    const uint32_t deep=u->ten ? 2 : 1,stride=s->stride*deep,lines=plan_now.packed==1 ? u->height : plan_now.packed==2 ? (u->height+15)/16*16 : s->lines;
    if (s->fourcc!=(u->ten ? HFI_COLOR_FMT_P010 : HFI_COLOR_FMT_NV12)) {fw_error(s,"output format",HFI_ERROR_FATAL);return false;}
    if (stride<u->width*deep || (uint64_t)stride*s->lines*3/2>b->buffer_size) {fw_error(s,"output size",HFI_ERROR_FATAL);return false;}
    for (uint32_t y=0;y<u->height*3/2;y++) {
        const bool chroma=y>=u->height;
        model_row(line,u->frame,chroma ? y-u->height : y,u->width,u->ten,chroma);
        if (((int)u->frame+1==plan_now.wrong_picture || corrupt) && y==7) line[9]^=1;
        const uint32_t at=chroma ? stride*lines+(y-u->height)*stride : y*stride;
        if (!dma((uint32_t)b->base_address+at,line,u->width*deep,true)) {fw.dead=true;return false;}
    }
    return true;
}
// "actual releasing is delayed" (logs/op10-hevc-4k-two.txt): the work memory that a new one replaces goes at the next picture.
static void let_go(struct session *s)
{
    while (s->goings) give(s,HFI_PORT_BITSTREAM,&s->going[--s->goings],HFI_BUF_FW_FLAG_RELEASE_DONE,0,false);
}
static bool victim(const struct session *s) {return !plan_now.victim || plan_now.victim==(int)s->number;}
static void fw_picture(struct session *s,unsigned k)
{
    let_go(s);
    const int i=free_raw(s),d=free_dpb(s);
    const struct unit *u=&s->order[k].u;
    assert(i>=0 && d>=0);
    s->order[k].full=false;
    if (!u->frame) forget(s,Free);              // a key frame
    if (s->references==References) {s->dpb[s->reference[0]].state=Free;memmove(s->reference,s->reference+1,--s->references*sizeof *s->reference);}
    s->dpb[d].state=Held;
    s->reference[s->references++]=(unsigned)d;
    uint8_t x=0xa5;                             // first and last byte: is it mapped?
    if (!dma((uint32_t)s->dpb[d].b.base_address,&x,1,true) || !dma((uint32_t)s->dpb[d].b.base_address+s->dpb[d].b.buffer_size-1,&x,1,true)) {fw.dead=true;return;}
    s->next=u->frame+1;
    s->raw[i].ours=false;
    if ((int)u->frame+1==plan_now.lost_picture && victim(s)) return;    // never comes back
    if (!draw(s,u,&s->raw[i].b,s->order[k].corrupt)) return;
    struct qcom_iris_hfi_buffer b=s->raw[i].b;
    b.data_size=(s->stride<<u->ten)*s->lines*3/2;b.timestamp=s->order[k].stamp;
    give(s,HFI_PORT_RAW,&b,0,u->frame ? HFI_GEN2_PICTURE_P : HFI_GEN2_PICTURE_IDR,s->order[k].corrupt);
    seen.frames++;
}
static bool fw_held(const struct session *s,unsigned *lowest,unsigned *count)       // lowest: the one that leaves next
{
    *count=0;
    for (unsigned k=0;k<Ahead;k++) if (s->order[k].full && (!(*count)++ || (s->by_decoding ? s->order[k].number<s->order[*lowest].number :
        s->order[k].u.frame<s->order[*lowest].u.frame))) *lowest=k;
    return *count!=0;
}
static void fw_last(struct session *s)          // an empty buffer that says: that was all
{
    const int i=free_raw(s);
    s->raw[i].ours=false;
    struct qcom_iris_hfi_buffer b=s->raw[i].b;
    b.data_size=0;
    give(s,HFI_PORT_RAW,&b,HFI_BUF_FW_FLAG_LAST,0,false);
    s->phase=Ended;
}
static bool fw_step(struct session *s)          // true: something was done, and more may follow
{
    unsigned low=0,count;
    if (!fw.up || fw.dead || !s->used || s->failed) return false;
    const bool raw=s->streaming[HFI_PORT_RAW] && s->phase!=Ended && s->phase!=Asked && free_raw(s)>=0;
    const bool all_in=s->in_done==s->ins,held=fw_held(s,&low,&count);
    if (raw && held && (s->by_decoding || s->order[low].u.frame==s->next || count==Ahead || s->phase==Flushing || (s->draining && all_in))) {
        if (free_dpb(s)>=0) {fw_picture(s,low);return true;}
        if (!s->starved) {
            char say[80];
            snprintf(say,sizeof say,"no DPB for picture %u: %u queued, %u references",s->order[low].number,s->dpbs,s->references);
            fw_say(say);
            s->starved=true;
        }
    }
    if (raw && !held && s->phase==Flushing) {fw_last(s);return false;}
    if (raw && !held && s->draining && all_in && !s->paused) {fw_last(s);s->paused=true;fw_reply(s,HFI_CMD_DRAIN,HFI_PORT_BITSTREAM);return false;}
    if (!s->streaming[HFI_PORT_BITSTREAM] || s->paused || s->phase!=Run || all_in) return false;

    struct qcom_iris_hfi_buffer *b=&s->in[s->in_done%64];
    struct unit u;
    static uint8_t body[1<<16];
    // The clip's units start with it; those that programs send have parameter sets and headers in front.
    uint32_t front=0;
    uint8_t head[1024]={0};
    if (!dma((uint32_t)b->base_address+b->data_offset,head,b->data_size<sizeof head ? b->data_size : sizeof head,false)) {fw.dead=true;return false;}
    while (front<sizeof head-sizeof u && memcmp(head+front,"UNIT",4)) front++;
    memcpy(&u,head+front,sizeof u);
    if (u.magic!=0x54494e55 || b->data_size<front+sizeof u || u.bytes>sizeof body) {fw_error(s,"not a bitstream",HFI_ERROR_STREAM_UNSUPPORTED);return false;}
    u.ten&=1;                                   // the header may be damaged as well
    if (u.codec!=(s->codec==HFI_CODEC_DECODE_AVC ? 0u : s->codec==HFI_CODEC_DECODE_HEVC ? 1u : 2u)) {fw_error(s,"other codec",HFI_ERROR_STREAM_UNSUPPORTED);return false;}
    if (!s->told) {s->told=s->handled=true;settings(s,&u,u.width);return false;}
    if (!s->streaming[HFI_PORT_RAW]) return false;
    if (!u.frame && s->decoded && !s->handled) {s->handled=true;s->phase=Asked;seen.changes++;settings(s,&u,u.width);return false;}      // a keyframe: the same again, or another size
    const int now=(int)s->decoded+1;
    if (victim(s)) {
        if (now==plan_now.second_change && !s->handled) {s->handled=true;s->phase=Asked;settings(s,&u,u.width*2);return false;}
        if (now==plan_now.crash_at) {
            const char *why="assert at line 42";const uint32_t sfr=vpu[0xa005c/4]-1;
            dma(sfr+4,(void *)why,strlen(why)+1,true);
            fw_say("about to fail");
            fw_add(fw_new(0),0x05000002,HFI_FW_FLAGS_SYSTEM_ERROR,HFI_PAYLOAD_NONE,HFI_PORT_NONE,NULL,0);
            for (unsigned i=0;i<Sessions;i++) fw.s[i].failed=true;
            return false;
        }
        if (now==plan_now.error_at) {fw_error(s,"asked for",HFI_ERROR_FATAL);return false;}
        if (now==plan_now.watchdog_at) {vpu[0xb000c/4]|=8;fw.dead=true;return false;}
        if (now==plan_now.stray_at) {uint32_t x;dma(0xd0000000u,&x,4,false);fw.dead=true;return false;}
    }
    if (count==Ahead || s->references+count>=Colmv) return false;       // waits for picture buffers, or for motion vectors
    // VP9: a hidden picture in front of some, which takes a buffer and brings it back empty.
    if (u.codec==2 && u.frame%10==7) {
        const int i=free_raw(s);
        if (i<0) return false;
        s->raw[i].ours=false;
        struct qcom_iris_hfi_buffer e=s->raw[i].b;
        e.data_size=0;e.timestamp=b->timestamp;
        give(s,HFI_PORT_RAW,&e,0,HFI_GEN2_PICTURE_P,false);
    }
    // The internal buffers are written, first and last byte, so a wrong mapping or size shows.
    for (unsigned k=0;k<s->internals;k++) {
        uint8_t x=0x5a;
        if (!dma((uint32_t)s->internal[k].base_address,&x,1,true) || !dma((uint32_t)s->internal[k].base_address+s->internal[k].buffer_size-1,&x,1,true)) {fw.dead=true;return false;}
    }
    bool corrupt=b->data_size-front<u.bytes;
    if (front && u.codec<2 && memcmp(head,"\0\0\0\1",4)) VIOLATION("a unit without a start code");
    if (front && u.codec<2 && !u.frame && !memmem(head,front,"SETS",4)) VIOLATION("a key frame without its parameter sets");
    if (!corrupt) {
        if (!dma((uint32_t)b->base_address+b->data_offset+front,body,u.bytes,false)) {fw.dead=true;return false;}
        for (uint32_t i=sizeof u;i<u.bytes;i++) corrupt|=body[i]!=0;
    }
    struct qcom_iris_hfi_buffer back=*b;
    s->in_done++;s->decoded++;s->handled=false;
    if (corrupt && plan_now.strict) {fw_error(s,"damaged",HFI_ERROR_FATAL);return false;}
    give(s,HFI_PORT_BITSTREAM,&back,0,0,false);
    if (corrupt) seen.damaged++;
    if (corrupt && u.frame%3==1) return true;   // no picture at all from this one
    if (!u.frame) s->next=0;
    unsigned k=0;
    while (s->order[k].full) k++;
    s->order[k].full=true;s->order[k].corrupt=corrupt;s->order[k].number=s->decoded;s->order[k].u=u;s->order[k].stamp=back.timestamp;
    return true;
}
static void fw_decode(void) {for (unsigned i=0;i<Sessions;i++) while (fw_step(&fw.s[i])) {}}
static void fw_command(const uint8_t *m)
{
    const struct qcom_iris_hfi_header *h=(const struct qcom_iris_hfi_header *)m;
    const uint8_t *at=m+sizeof *h;
    struct session *s=h->session_id ? session_of(h->session_id) : NULL;
    for (uint32_t i=0;i<h->num_packets;i++) {
        struct qcom_iris_hfi_packet p;
        memcpy(&p,at,sizeof p);
        const uint8_t *payload=at+sizeof p;
        const uint32_t bytes=p.size-(uint32_t)sizeof p;
        uint32_t v=0;
        if (bytes>=4) memcpy(&v,payload,4);
        at+=p.size;
        if (h->session_id && !s) {fw_add(fw_new(h->session_id),HFI_ERROR_UNKNOWN_SESSION,HFI_FW_FLAGS_SESSION_ERROR,HFI_PAYLOAD_NONE,HFI_PORT_NONE,NULL,0);return;}
        if (p.type!=HFI_CMD_INIT && !fw.initialised && !h->session_id && (p.type&0xff000000)==HFI_CMD_BEGIN) {VIOLATION("command %x before init",p.type);return;}
        if (s && s->failed && p.type!=HFI_CMD_CLOSE) continue;
        switch (p.type) {
        case HFI_CMD_INIT: {
            fw.initialised=true;
            if (plan_now.silent) {fw.dead=true;return;}
            fw_add(fw_new(0),HFI_CMD_INIT,plan_now.bad_init ? 0 : HFI_FW_FLAGS_SUCCESS,HFI_PAYLOAD_NONE,HFI_PORT_NONE,NULL,0);
            fw_say("hello from the model");
            continue;
        }
        case HFI_PROP_IMAGE_VERSION: {
            char text[128]={0};
            strcpy(text,"video-firmware.2.4-model");
            fw_add(fw_new(0),HFI_PROP_IMAGE_VERSION,HFI_FW_FLAGS_SUCCESS,HFI_PAYLOAD_STRING,HFI_PORT_NONE,text,128);
            continue;
        }
        case HFI_CMD_OPEN: {
            unsigned n=0;
            if (session_of(v)) VIOLATION("session %x opened twice",v);
            while (n<Sessions && fw.s[n].used) n++;
            assert(n<Sessions);
            fw.s[n]=(struct session){.used=true,.id=v,.number=++fw.opened};
            seen.sessions++;
            fw_reply(&fw.s[n],HFI_CMD_OPEN,HFI_PORT_NONE);
            continue;
        }
        }
        if (!s) continue;               // system properties
        switch (p.type) {
        case HFI_PROP_CODEC:
            if (v!=HFI_CODEC_DECODE_AVC && v!=HFI_CODEC_DECODE_HEVC && v!=HFI_CODEC_DECODE_VP9) VIOLATION("codec %u: the phone would reset",v);
            s->codec=v;
            break;
        case HFI_PROP_DECODE_ORDER_OUTPUT: s->by_decoding=v && !plan_now.by_display;break;
        case HFI_PROP_LINEAR_STRIDE_SCANLINE: s->stride=v>>16;s->lines=v&0xffff;break;
        case HFI_PROP_COLOR_FORMAT: s->fourcc=v;break;
        case HFI_PROP_BITSTREAM_RESOLUTION: if (p.port==HFI_PORT_BITSTREAM) s->size=v;break;
        case HFI_CMD_SUBSCRIBE_MODE: s->subscribed[p.port]|=v;break;
        case HFI_CMD_BUFFER: {
            struct qcom_iris_hfi_buffer b;
            if (bytes!=sizeof b) {VIOLATION("buffer packet");return;}
            memcpy(&b,payload,sizeof b);
            if (b.base_address<0x25800000 || b.base_address+b.buffer_size>0xe0000000ull) VIOLATION("buffer at %llx",(unsigned long long)b.base_address);
            if (b.type==HFI_BUFFER_DPB) {
                unsigned k=0;
                while (k<s->dpbs && s->dpb[k].b.base_address!=b.base_address) k++;
                if (!(b.flags&HFI_BUF_HOST_FLAG_RELEASE)) {
                    if (!(s->streaming[1] && s->streaming[2])) fw_error(s,"DPB too early",HFI_ERROR_INVALID_STATE);
                    if (k<s->dpbs) VIOLATION("DPB queued twice");
                    assert(s->dpbs<64);
                    s->dpb[s->dpbs].state=Free;s->dpb[s->dpbs++].b=b;
                } else if (k<s->dpbs && s->dpb[k].state==Free && !s->references) {      // the others when they are free
                    struct qcom_iris_hfi_buffer back=s->dpb[k].b;
                    s->dpb[k]=s->dpb[--s->dpbs];
                    give(s,p.port,&back,HFI_BUF_FW_FLAG_RELEASE_DONE,0,false);
                }
            } else if (b.flags&HFI_BUF_HOST_FLAG_RELEASE) {
                for (unsigned k=0;k<s->internals;k++) if (s->internal[k].base_address==b.base_address) {
                    assert(s->goings<16);
                    s->going[s->goings++]=s->internal[k];
                    s->internal[k]=s->internal[--s->internals];
                    break;
                }
            } else if (b.type==HFI_BUFFER_BITSTREAM) {
                if (!s->streaming[HFI_PORT_BITSTREAM]) {fw_error(s,"input without a stream",HFI_ERROR_INVALID_STATE);return;}
                if (s->ins-s->in_done>=64) VIOLATION("too much input");
                if (s->draining) VIOLATION("input behind a drain");
                s->in[s->ins++%64]=b;
            } else if (b.type==HFI_BUFFER_RAW) {
                if (b.index>=32) {VIOLATION("raw index");return;}
                if (b.index>=s->raws) s->raws=b.index+1;
                if (s->raw[b.index].ours) VIOLATION("picture buffer %u queued twice",b.index);
                s->raw[b.index].ours=true;s->raw[b.index].b=b;
            } else {
                if (b.type==HFI_BUFFER_ARP || b.type==HFI_BUFFER_VPSS) VIOLATION("an encoder's buffer");
                assert(s->internals<64);
                s->internal[s->internals++]=b;
            }
            break;
        }
        case HFI_CMD_START:
            if (p.port==HFI_PORT_BITSTREAM) {
                unsigned have=0;
                for (unsigned k=0;k<s->internals;k++) have|=1u<<s->internal[k].type;
                const unsigned need=1u<<HFI_BUFFER_PERSIST|1u<<HFI_BUFFER_BIN|1u<<HFI_BUFFER_LINE|(s->codec==HFI_CODEC_DECODE_VP9 ? 0 : 1u<<HFI_BUFFER_COMV|1u<<HFI_BUFFER_NON_COMV);
                if ((have&need)!=need) {fw_error(s,"internal buffers are missing",HFI_ERROR_BUFFER_NOT_SET);return;}
                if (!work_fits(s)) return;
                if (s->streaming[HFI_PORT_RAW]) forget(s,Forgotten);
            } else {
                if (s->paused) {fw_error(s,"raw port started while the input waits",HFI_ERROR_INVALID_STATE);return;}
                s->phase=Run;
            }
            s->streaming[p.port]=true;
            fw_reply(s,HFI_CMD_START,p.port);
            break;
        case HFI_CMD_RESUME:
            if (p.payload_info!=HFI_PAYLOAD_NONE || bytes) {fw_error(s,"RESUME with a payload",HFI_ERROR_FATAL);return;}
            if (p.port==HFI_PORT_BITSTREAM) {
                if (!work_fits(s)) return;
                s->paused=false;
                if (s->phase==Asked) s->phase=Flushing;
                else {
                    if (s->draining && s->streaming[HFI_PORT_RAW]) forget(s,Forgotten);
                    s->draining=false;
                }
            } else if (s->phase==Ended) s->phase=Run;
            fw_reply(s,HFI_CMD_RESUME,p.port);
            break;
        case HFI_CMD_PAUSE: s->paused=true;fw_reply(s,HFI_CMD_PAUSE,p.port);break;
        case HFI_CMD_DRAIN: s->draining=true;break;
        case HFI_CMD_STOP:
            if (p.port==HFI_PORT_RAW) {
                for (unsigned k=0;k<s->raws;k++) if (s->raw[k].ours) {s->raw[k].ours=false;struct qcom_iris_hfi_buffer b=s->raw[k].b;b.data_size=0;give(s,HFI_PORT_RAW,&b,0,0,false);}
                for (unsigned k=0;k<Ahead;k++) s->order[k].full=false;
                s->raws=0;
                forget(s,Free);
                unsigned left=0;                // forgotten ones stay
                for (unsigned k=0;k<s->dpbs;k++) {
                    if (s->dpb[k].state==Forgotten) {s->dpb[left++]=s->dpb[k];continue;}
                    struct qcom_iris_hfi_buffer b=s->dpb[k].b;
                    give(s,HFI_PORT_RAW,&b,HFI_BUF_FW_FLAG_RELEASE_DONE,0,false);
                }
                s->dpbs=left;
            }
            if (p.port==HFI_PORT_BITSTREAM) s->draining=s->paused=false;
            if (p.port==HFI_PORT_BITSTREAM) while (s->in_done<s->ins) {struct qcom_iris_hfi_buffer b=s->in[s->in_done++%64];give(s,HFI_PORT_BITSTREAM,&b,0,0,false);}
            s->streaming[p.port]=false;
            fw_reply(s,HFI_CMD_STOP,p.port);
            break;
        case HFI_CMD_CLOSE:
            if (plan_now.deaf_close && victim(s)) {s->failed=true;break;}
            fw_reply(s,HFI_CMD_CLOSE,HFI_PORT_NONE);
            s->used=false;
            return;
        default: break;                 // other properties
        }
    }
}
static void fw_ring(void)
{
    if (!fw.up || fw.dead) return;
    struct qcom_iris_queue_header q;
    const uint32_t at=fw.queue+(uint32_t)offsetof(struct qcom_iris_queue_table,q_hdr);
    if (!dma(at,&q,sizeof q,false)) return;
    static uint8_t m[4096] __attribute__((aligned(8)));
    while (q.read_idx!=q.write_idx && !fw.dead) {
        uint32_t size=0,r=q.read_idx*4;
        const uint32_t room=q.q_size*4;
        dma(q.start_addr+r,&size,4,false);
        if (!size || size>sizeof m || (size&3)) {VIOLATION("command queue, size %u",size);return;}
        for (uint32_t i=0;i<size;i+=4) {dma(q.start_addr+r,m+i,4,false);r=(r+4)%room;}
        q.read_idx=r/4;
        fw_command(m);
    }
    dma(at+(uint32_t)offsetof(struct qcom_iris_queue_header,read_idx),&q.read_idx,4,true);
    fw_decode();
}
static void fw_boot(void)
{
    if (!fw_running || plan_now.no_boot) return;
    struct qcom_iris_queue_table t;
    if (!ctl_runs() || !core_runs()) VIOLATION("firmware boots without power");
    fw.queue=vpu[0xa0054/4];
    if (vpu[0xa0050/4]!=1 || vpu[0xa0064/4]!=fw.queue || (fw.queue&0xfffff) || vpu[0xa0068/4]!=4u<<20 || !(vpu[0xa005c/4]&1)) if ((int)plan_now.fail_how!=Dropped) VIOLATION("boot registers");
    if (!dma(fw.queue,&t,sizeof t,false)) return;
    if (t.num_q!=3 || t.qhdr_size!=56 || t.qhdr0_offset!=offsetof(struct qcom_iris_queue_table,q_hdr)) if ((int)plan_now.fail_how!=Dropped) VIOLATION("queue table");
    uint32_t bytes=0;
    if (!dma(vpu[0xa005c/4]-1,&bytes,4,false) || bytes!=4096) if ((int)plan_now.fail_how!=Dropped) VIOLATION("last-words buffer");
    vpu_boot_wait=4;
}

// ---- Time ----
static void tick(uint64_t us) {__atomic_fetch_add(&now_us,us,__ATOMIC_RELAXED);fw_decode();fw_deliver();}
void iris_hw_us(unsigned us) {__atomic_fetch_add(&now_us,us,__ATOMIC_RELAXED);}
void iris_hw_ms(unsigned ms) {tick(1000ull*ms);}
uint64_t iris_hw_ns(void) {return __atomic_load_n(&now_us,__ATOMIC_RELAXED)*1000;}
const char *iris_hw_leave(bool begin) {(void)begin;return ++seen.says==plan_now.stop_at ? "the model says stop" : NULL;}
const char *iris_hw_stop(void) {return ++seen.says==plan_now.stop_at ? "the model says stop" : NULL;}
void iris_hw_say(const char *phase,bool drain) {(void)drain;last_phase=phase;if (!quiet) printf("  [%s]\n",phase);}
bool iris_hw_lease(void) {if (lease_held) VIOLATION("lease twice");if (++seen.leases==plan_now.lease_at) return false;lease_held=1;return true;}
void iris_hw_unlease(void) {if (!lease_held) VIOLATION("unlease");lease_held=0;}
bool iris_hw_route_lease(void) {if (route_held) VIOLATION("route lease twice");if (++seen.route_leases==plan_now.route_lease_at) return false;route_held=1;return true;}
void iris_hw_route_unlease(void) {if (!route_held) VIOLATION("route unlease");route_held=0;}
unsigned iris_hw_route_skip(void) {return 108;}
bool iris_hw_open(void) {return true;}

// ---- Register accesses ----
static uint32_t cc_read(uint32_t o)
{
    if (o<0x3c) {
        if (!o && pll_wait && !--pll_wait && !plan_now.no_lock) {
            pll[0]|=1u<<31;
            seen.mhz=19.2*((pll[4]&0xff)+(pll[5]&0xffff)/65536.0)/3;
            static const uint32_t want[15]={[7]=5,[8]=0x20485699,[9]=0x00182261,[10]=0x82aa299c,[11]=0,[12]=3,[13]=0x9000,[14]=0x34};
            for (int i=7;i<15;i++) if (pll[i]!=want[i]) seen.pll_words++;
            if (pll[4]>>16!=0x4444) VIOLATION("PLL0 calibration");
        }
        return pll[o/4];
    }
    switch (o) {
    case 0x8000: if (rcg_wait && !--rcg_wait) {rcg_cmd&=~1u;rcg_live=rcg_cfg;}
        return (rcg_cmd&~(1u<<31))|(root_wanted() ? 0 : 1u<<31)|(rcg_cfg!=rcg_live ? 0x10 : 0);
    case 0x8004: return rcg_cfg;
    case 0x804c: case 0x809c: {const int i=o==0x809c;if (gdsc_wait[i] && !--gdsc_wait[i]) gdsc[i]=(gdsc[i]&~(1u<<31))|(gdsc[i]&1 ? 0 : 1u<<31);return gdsc[i];}
    case 0x8064: case 0x80b0: {const int i=o==0x80b0;if (clk_wait[i] && !--clk_wait[i]) clk[i]=(clk[i]&~(1u<<31))|(clk[i]&1 ? 0 : 1u<<31);return clk[i];}
    case 0x806c: return 1;
    case 0x80b8: return 2;
    // cc_mute: as on the phone, a register that takes its word and always reads 0
    case 0x80e4: return plan_now.cc_mute ? 0 : cc_cbcr[0];
    case 0x8114: return plan_now.cc_mute ? 0 : cc_cbcr[1];
    case 0x8130: return plan_now.cc_mute ? 0 : cc_cbcr[2];
    }
    VIOLATION("read of videocc+%x",o);
    return 0;
}
static void cc_write(uint32_t o,uint32_t v)
{
    if (o<0x3c) {
        const int i=(int)o/4;
        const bool used=(rcg_live&0x700)==0x100 && root_wanted();
        if (i==2 || i==3) {VIOLATION("PLL0 status written");return;}
        if (used && i!=0 && i!=6 && pll[i]!=v) VIOLATION("PLL0 changed under a running clock");
        if (used && i==0 && (v&5)!=5) VIOLATION("PLL0 stopped under a running clock");
        if (used && i==6 && !(v&7)) VIOLATION("PLL0 outputs stopped under a running clock");
        if (pll_locked() && (i==4 || i==5 || (i>=7 && i!=1)) && pll[i]!=v) VIOLATION("PLL0 word %d changed while it runs",i);
        if (!i) pll[0]=(pll[0]&(1u<<31))|(v&~(1u<<31));
        else pll[i]=v;
        if ((pll[0]&4) && (pll[1]&7)==1) {if (!pll_locked() && !pll_wait) pll_wait=5;}
        else {pll_wait=0;pll[0]&=~(1u<<31);}
        return;
    }
    switch (o) {
    case 0x8000:
        rcg_cmd=v&~(1u<<31);
        if (v&1) {
            if (!root_wanted()) VIOLATION("clock source changed while its root is off");
            if ((rcg_cfg&0x700)==0x100 && !(pll_locked() && (pll[0]&1) && (pll[6]&7))) VIOLATION("clock source switched to a stopped PLL");
            if ((rcg_live&0x700)==0x100 && !(pll_locked() && (pll[0]&1))) VIOLATION("clock source switched away from a stopped PLL");
            rcg_wait=2;
        }
        return;
    case 0x8004: if (v&~0x101u) VIOLATION("clock source %x",v);rcg_cfg=v;return;
    case 0x804c: case 0x809c: {
        const int i=o==0x809c;
        const bool was=gdsc[i]&1;
        if (!was && (v&1)) {
            if (i==0 && (gdsc_up(1) || !(gdsc[1]&1))) VIOLATION("MVS0C switched off below MVS0");
            if (i==0 && (clk[0]&1)) VIOLATION("MVS0C switched off with its clock running");
            if (i==1 && (gdsc[1]&2)) VIOLATION("MVS0 switched off while the firmware has it");
            if (i==0 && fw_running && !stop_asked) VIOLATION("power taken from a running firmware");
            if (!i) {fw_running=false;pas=0;}
        }
        if (was && !(v&1)) {
            if (vote_mxc<2) VIOLATION("power switch without its voltage");
            if (i==1 && !gdsc_up(0)) VIOLATION("MVS0 before MVS0C");
            if ((v&0xfff000)!=0x226000) VIOLATION("power switch waits %x",v);
        }
        if (was!=(v&1)) gdsc_wait[i]=3;
        if (!was && (v&1) && !i) {memset(vpu,0,sizeof vpu);vpu_boot_wait=0;}
        if ((v&2) && (v&1)) VIOLATION("firmware control of a power switch that is off");
        gdsc[i]=(gdsc[i]&(1u<<31))|(v&~(1u<<31));
        return;
    }
    case 0x8064: case 0x80b0: {
        const int i=o==0x80b0;
        if ((v&1) && !gdsc_up(i)) VIOLATION("clock %d on without power",i);
        if ((v&1) && !rcg_runs()) VIOLATION("clock %d on without a source",i);
        if ((v&1)!=(clk[i]&1)) clk_wait[i]=2;
        clk[i]=(clk[i]&(1u<<31))|(v&~(1u<<31));
        return;
    }
    case 0x80e4: if (!(v&1)) VIOLATION("standing clock off");cc_cbcr[0]=v&~(1u<<31);return;
    case 0x8114: if (!(v&1)) VIOLATION("standing clock off");cc_cbcr[1]=v&~(1u<<31);return;
    case 0x8130: if (!(v&1)) VIOLATION("standing clock off");cc_cbcr[2]=v&~(1u<<31);return;
    }
    VIOLATION("write of videocc+%x",o);
}
static uint32_t rsc_read(uint32_t o)
{
    if (!o) return 0x20700;
    if (o==0xc) return 3u<<27|16u<<12;
    if (o==0xd00) return rsc_irq;
    if (o==0xd04) return rsc_pending;
    if (o==0xd08) return 0;
    const unsigned i=(o-0xd00)/0x2a0,r=(o-0xd00)%0x2a0;
    if (i>2) {VIOLATION("read of a sleep slot");return 0;}
    struct tcs *t=&tcs[i];
    if (t->busy && !--t->busy) {t->idle=1;t->done|=0x10100;rsc_pending|=1u<<i;}
    switch (r) {
    case 0x10: return t->wait;
    case 0x14: return t->ctl;
    case 0x18: return t->idle;
    case 0x1c: return t->enable;
    case 0x30: case 0x34: case 0x38: return t->cmd[(r-0x30)/4];
    case 0x3c: return t->done;
    case 0x40: return t->answer;
    }
    VIOLATION("read of rsc+%x",o);
    return 0;
}
static void rsc_write(uint32_t o,uint32_t v)
{
    if (!lease_held) VIOLATION("voting block written without the lease");
    if (o==0xd00) {rsc_irq=v;return;}
    if (o==0xd08) {rsc_pending&=~v;return;}
    const unsigned i=(o-0xd00)/0x2a0,r=(o-0xd00)%0x2a0;
    if (i>2) {VIOLATION("write to a sleep slot");return;}
    struct tcs *t=&tcs[i];
    if (!t->idle) VIOLATION("slot written while it is busy");
    switch (r) {
    case 0x10: t->wait=v;return;
    case 0x14:
        t->ctl=v;
        if ((v&(1u<<24))) {
            if (!(v&(1u<<16)) || t->enable!=1) VIOLATION("slot fired without arming");
            const uint32_t a=t->cmd[1],d=t->cmd[2];
            t->idle=0;t->done=0;t->busy=plan_now.tcs_stuck ? 1<<30 : 3;
            if (t->cmd[0]==0x108) {
                if (a!=A_MXC && a!=A_MMCX) VIOLATION("vote %x is read",a);
                t->answer=a==A_MXC ? vote_mxc : vote_mmcx;
            } else if (t->cmd[0]==0x10108) {
                if (a==A_MXC && d==2 && vote_mxc<=2) {vote_mxc=d;seen.mxc_votes++;}
                else if (a==A_MM1 && d==0x60000001) {vote_mm1=d;seen.mm1_votes++;}
                else VIOLATION("vote %x=%x",a,d);
            } else VIOLATION("vote message %x",t->cmd[0]);
        }
        return;
    case 0x1c: t->enable=v;return;
    case 0x30: case 0x34: case 0x38: t->cmd[(r-0x30)/4]=v;return;
    }
    VIOLATION("write of rsc+%x",o);
}
static bool ours_group(uint32_t i) {return smr0[i]==0 && s2cr0[i]==0x20000 && i!=108 && i && i<110;}
static bool ours_bank(uint32_t b) {return b>8 && b<72 && !cbar0[b];}
static uint32_t smmu_read(uint32_t o)
{
    switch (o) {case 0: return IRIS_SMMU_CR0;case 0x20: return 0x4c017e71;case 0x24: return 0x6000004b;case 0x28: return 0x5111;case 0x48: return smmu_global_fault;}
    if (o>=0x800 && o<0x800+113*4) return smr[(o-0x800)/4];
    if (o>=0xc00 && o<0xc00+113*4) return s2cr[(o-0xc00)/4];
    if (o>=0x1000 && o<0x1000+128*4) return cbar[(o-0x1000)/4];
    if (o>=0x1800 && o<0x1800+128*4) return cba2r[(o-0x1800)/4];
    if (o>=0x80000) {
        const uint32_t b=(o-0x80000)/4096,r=o%4096;
        if (r==0x7f4) {
            if (sync_wait && !plan_now.sync_stuck) sync_wait--;
            if (!sync_wait && tlb_asked) {tlb_now+=tlb_told;tlb_asked=tlb_told=false;}
            return sync_wait ? 1 : 0;
        }
        if (r==0x610 || r==0x7f0) VIOLATION("read of a TLB command");
        return bank[b][r/4];
    }
    VIOLATION("read of smmu+%x",o);
    return 0;
}
static void smmu_write(uint32_t o,uint32_t v)
{
    if (o>=0x800 && o<0x800+113*4) {
        const uint32_t i=(o-0x800)/4;
        if (!route_held || !ours_group(i)) VIOLATION("group %u written",i);
        if (v>>31 && (s2cr[i]>>16 || !(bank[s2cr[i]&255][0]&1))) VIOLATION("stream opened into a bank that is not ready");
        if (v && v!=0x84002180u && v!=0x84002187u) VIOLATION("stream match %x",v);
        if (!v && smr[i] && block_powered()) VIOLATION("route taken from a powered block");
        smr[i]=v;
        return;
    }
    if (o>=0xc00 && o<0xc00+113*4) {
        const uint32_t i=(o-0xc00)/4;
        if (!route_held || !ours_group(i) || smr[i]>>31) VIOLATION("group %u redirected",i);
        if (v!=0x20000 && !ours_bank(v)) VIOLATION("group leads to %x",v);
        s2cr[i]=v;
        return;
    }
    if (o>=0x1000 && o<0x1000+128*4) {if (!route_held || !ours_bank((o-0x1000)/4)) VIOLATION("CBAR");cbar[(o-0x1000)/4]=v;return;}
    if (o>=0x1800 && o<0x1800+128*4) {if (!route_held || !ours_bank((o-0x1800)/4)) VIOLATION("CBA2R");cba2r[(o-0x1800)/4]=v;return;}
    if (o>=0x80000) {
        const uint32_t b=(o-0x80000)/4096,r=o%4096;
        if (!ours_bank(b)) VIOLATION("bank %u written",b);
        if (r==0x610) {if (v!=0x2180) VIOLATION("TLB command");seen.tlb++;tlb_told=true;return;}
        if (r==0x7f0) {sync_wait=3;tlb_asked=true;return;}
        if (r==0x58) {bank[b][r/4]&=~v;return;}
        if (r==0 && !(v&1) && (bank[b][0]&1)) for (int i=0;i<113;i++) if (smr[i]>>31 && (s2cr[i]&0x300ff)==b) VIOLATION("bank off below a stream");
        if ((bank[b][0]&1) && r && bank[b][r/4]!=v) VIOLATION("bank register %x changed while on",r);
        bank[b][r/4]=v;
        return;
    }
    VIOLATION("write of smmu+%x",o);
}
static bool vpu_reachable(uint32_t o,const char *what)
{
    if (ctl_runs() && axi_runs()) return true;
    VIOLATION("%s of vpu+%x without power, clock or bus: the phone resets",what,o);
    return false;
}
static uint32_t vpu_read(uint32_t o)
{
    if (!vpu_reachable(o,"read")) return 0;
    if (o==0xa004c && vpu_boot_wait && !--vpu_boot_wait) {vpu[o/4]=1;fw.up=true;}
    if (o==0xe0004) return plan_now.bridge_stuck ? 0 : vpu[0xe0000/4]&1;
    if (o==0xb0060) return vpu[0xb005c/4]&1;
    if (o==0xb0058) return vpu[0xb0054/4];
    if (o==0xb000c) fw_deliver();
    return vpu[o/4];
}
static void vpu_write(uint32_t o,uint32_t v)
{
    if (!vpu_reachable(o,"write")) return;
    if (o==0xa001c) {vpu[0xb000c/4]&=~4u;return;}
    if (o==0xa0150) {fw_ring();return;}
    vpu[o/4]=v;
    if (o==0xa0048 && v==1) fw_boot();
}
static bool misbehaves(int how) {return seen.steps==plan_now.fail_at && (int)plan_now.fail_how==how;}
static void check(unsigned window,uint32_t offset,bool write)
{
    ++seen.steps;
    if (window>=IrisWindows || !iris_allowed(window,offset,write)) VIOLATION("%s of window %u+%x is not on the list",write ? "write" : "read",window,offset);
    if (window==IrisVpu && offset>=0xb2000 && offset<0xb3000) VIOLATION("TrustZone's registers");
    if (window==IrisCc && (gcc[0]&0x80000001u)!=1) VIOLATION("videocc without its bus clock");
}
int iris_hw_read(unsigned window,uint32_t offset,uint32_t *value)
{
    check(window,offset,false);
    if (misbehaves(Fault)) return 1;
    switch (window) {
    case IrisGcc: *value=gcc[offset==0x42004 ? 0 : offset==0x42028 ? 1 : 2];break;
    case IrisCc: *value=cc_read(offset);break;
    case IrisVpu: *value=vpu_read(offset);break;
    case IrisRsc: *value=rsc_read(offset);break;
    case IrisDb: *value=db[offset/4];break;
    case IrisSmmu: *value=smmu_read(offset);break;
    }
    if (misbehaves(Ones)) *value=~0u;
    return 0;
}
int iris_hw_write(unsigned window,uint32_t offset,uint32_t value)
{
    check(window,offset,true);
    if (misbehaves(Fault)) return 1;
    if (misbehaves(Dropped)) {
        // Nobody can see that one of these two got lost: no register tells. The model lets it pass.
        if (window==IrisSmmu && offset>=0x80000 && (offset%4096==0x610 || offset%4096==0x7f0)) tlb_now++;
        return 0;
    }
    switch (window) {
    case IrisGcc: {
        const int i=offset==0x42004 ? 0 : offset==0x42028 ? 1 : 2;
        if (i<2 && !(value&1)) VIOLATION("bus clock off");
        if (i==2 && (gcc[2]&1) && !(value&1) && ctl_runs()) VIOLATION("bus off below a running block");
        if (i==2 && (value&4) && ctl_runs()) VIOLATION("bus reset below a running block");
        if (i==2 && (value&4) && !gdsc_up(0)) VIOLATION("bus reset without power");
        gcc[i]=(value&~(1u<<31))|(value&1 ? 0 : 1u<<31);
        break;
    }
    case IrisCc: cc_write(offset,value);break;
    case IrisVpu: vpu_write(offset,value);break;
    case IrisRsc: rsc_write(offset,value);break;
    case IrisSmmu: smmu_write(offset,value);break;
    default: VIOLATION("write to window %u",window);
    }
    return 0;
}
int iris_hw_read_wide(unsigned window,uint32_t offset,uint64_t *value)
{
    ++seen.steps;
    if (!iris_allowed_wide(window,offset)) VIOLATION("wide read of %x",offset);
    if (misbehaves(Fault)) return 1;
    *value=ttbr[(offset-0x80000)/4096][offset%4096==0x28];
    if (misbehaves(Ones)) *value=~0ull;
    return 0;
}
int iris_hw_write_wide(unsigned window,uint32_t offset,uint64_t value)
{
    ++seen.steps;
    const uint32_t b=(offset-0x80000)/4096;
    if (!iris_allowed_wide(window,offset) || !ours_bank(b)) VIOLATION("wide write of %x",offset);
    if (misbehaves(Fault)) return 1;
    if (misbehaves(Dropped)) return 0;
    if (bank[b][0]&1) VIOLATION("table base changed while on");
    ttbr[b][offset%4096==0x28]=value;
    return 0;
}

bool model_is_off(const char **what)
{
    *what=NULL;
    if (gdsc_up(0) || gdsc_up(1) || !(gdsc[0]&1) || !(gdsc[1]&1)) *what="a power switch is on";
    else if (clk[0]&1 || clk[1]&1) *what="a clock is on";
    else if (pll_locked() || pll[0]&5 || pll[1]&7) *what="PLL0 is on";
    else if (rcg_live&0x700 || rcg_cfg&0x700) *what="the clock source is still PLL0";
    else if (gcc[2]&5) *what="the bus clock is on";
    else if (memcmp(smr,smr0,sizeof smr) || memcmp(s2cr,s2cr0,sizeof s2cr)) *what="a route is left";
    else if (fw_running) *what="the firmware runs";
    else if (lease_held || route_held) *what="a lease is held";
    else if (tcs[0].enable|tcs[1].enable|tcs[2].enable|tcs[0].ctl|tcs[1].ctl|tcs[2].ctl) *what="a voting slot is in use";
    return !*what;
}
unsigned model_order(unsigned i,unsigned count)          // which picture the unit i holds: I P B B P B B
{
    const unsigned group=i ? (i-1)/3 : 0;
    return !i || 3*group+3>count-1 ? i : i%3==1 ? i+2 : i-1;
}
uint32_t model_unit(uint8_t *to,uint32_t bytes,unsigned codec,unsigned width,unsigned height,bool ten,unsigned frame)
{
    const struct unit data={0x54494e55,frame,0,width,height,ten,bytes,codec};
    memset(to,0,bytes);
    memcpy(to,&data,sizeof data);
    return bytes;
}
uint32_t model_crc(unsigned width,unsigned height,bool ten,unsigned frame)
{
    uint8_t *line=malloc(width*2);
    uint32_t sum=0;
    for (unsigned y=0;y<height*3/2;y++) {model_row(line,frame,y>=height ? y-height : y,width,ten,y>=height);sum=(uint32_t)crc32(sum,line,width<<ten);}
    free(line);
    return sum;
}
uint8_t *model_clip(unsigned codec,unsigned width,unsigned height,bool ten,unsigned count,uint32_t *bytes)
{
    const uint32_t each=4096,first=(uint32_t)sizeof(struct iris_clip)+12*count,all=((first+63)&~63u)+each*count;
    uint8_t *c=aligned_alloc(64,(all+63)&~63u);
    memset(c,0,all);
    const struct iris_clip h={IRIS_CLIP_MAGIC,all,codec,width,height,ten,count,count};
    memcpy(c,&h,sizeof h);
    struct iris_unit *u=(struct iris_unit *)(c+sizeof h);
    uint32_t *crc=(uint32_t *)(u+count);
    for (unsigned i=0;i<count;i++) {
        u[i]=(struct iris_unit){((first+63)&~63u)+each*i,1000+i*7%2000};
        model_unit(c+u[i].offset,u[i].bytes,codec,width,height,ten,model_order(i,count));
        crc[i]=model_crc(width,height,ten,i);
    }
    *bytes=all;
    return c;
}
