// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pong PAS12: the sensor DSP (SLPI). Based on Adsp/Adsp.cpp. This file boots it once, on request, and moves
// whole GLINK packets for two channels. It knows nothing about sensors: that lives in the root daemon.
#include "SlpiShim.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOMapper.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <vm/memory_types.h>
#include <sys/errno.h>
#include <string.h>
#include "SlpiPin.h"
#include "SlpiLink.h"
#include "../Adsp/QcomGlink.h"
#include "../Adsp/QcomMdt.h"
#include "../Adsp/QcomQmp.h"
#include "../Adsp/QcomSmem.h"
#include "../Adsp/QcomSmp2p.h"
#include "../Adsp/Shared.h"
#include "../Adsp/PongIpcc.h"
extern "C" {
extern unsigned long gPhysBase,gPhysSize;
boolean_t pmap_valid_page(ppnum_t);
int pong_gpu_ld32(uintptr_t,uint32_t *);
int pong_gpu_st32(uintptr_t,uint32_t);
int pong_gpu_st8(uintptr_t,unsigned);
int pong_touch_ld32(uintptr_t,uint32_t *);
int pong_touch_ld64(uintptr_t,uint64_t *);
int pong_touch_st32(uintptr_t,uint32_t);
int pong_touch_st64(uintptr_t,uint64_t);
int pong_pas12(unsigned,uint64_t,uint64_t);
unsigned pong_gpu_state(void), pong_touch_state(void);
bool pong_adsp_take_tcs(void);
void pong_adsp_drop_tcs(void);
bool pong_audio_route_lock(void);
void pong_audio_route_unlock(void);
unsigned pong_audio_route_slot(void);
int get_system_inshutdown(void);
}

// Only the SLPI worker uses these, so its faults stay its own.
static bool denied;
static bool failure() {return denied;}
extern "C" uint32_t slpiRead(const volatile uint32_t *p) {
    uint32_t result=0;
    if (!denied && pong_gpu_ld32((uintptr_t)p,&result)) denied=true;
    return result;
}
extern "C" void slpiWrite(volatile uint32_t *p,uint32_t value) {
    if (!denied && pong_gpu_st32((uintptr_t)p,value)) denied=true;
}
extern "C" void slpiByte(volatile uint8_t *p,uint8_t value) {
    if (!denied && pong_gpu_st8((uintptr_t)p,value)) denied=true;
}
namespace {
// The one helper Power.h borrows from the battery client.
struct Query {
    static uint32_t get(const uint8_t *p) {
        return p[0]|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;
    }
};
}
// Power.h logs with the ADSP's name. Mark its lines as this DSP's.
#define IOLog(format,...) IOLog("[slpi] " format,##__VA_ARGS__)
#include "../Adsp/Power.h"
#undef IOLog

namespace {
constexpr uint64_t carveout=0x88000000,span=0x1900000;
constexpr unsigned peer=3, smemBytes=0x200000;
constexpr unsigned Segments=24, HashSegment=23, MetadataBytes=5724;
constexpr unsigned OutItem=430, InItem=481, CrashItem=424;
static const uint8_t *firmwareData;
static bool cancelled,starting,disconnected,started,ready;
static char summary[384]="off";
static unsigned summaryLock,slave;
static const char *phase;
static QcomMdtImage plan;
static QcomSmem smem;
static QcomSmemPartition part;
static QcomSmp2p p2p;
static QcomGlink link;
static QcomGlinkChannel *channels[SlpiChannels];
static QcomQmp qmp;
static volatile uint32_t *mutex,*send,*aoss;
static uintptr_t dbVA,rscVA;
static IOMemoryMap *carveoutMap;

static uint64_t ms() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000000;
}
static bool stop() {return get_system_inshutdown() || __atomic_load_n(&cancelled,__ATOMIC_ACQUIRE);}
static bool desktopReady() {return pong_gpu_state()==5 && pong_touch_state()==208;}
static bool environment() {return !denied && !stop() && desktopReady();}
static void report(const char *detail) {
    if (!__atomic_exchange_n(&summaryLock,1,__ATOMIC_ACQUIRE)) {
        strlcpy(summary,detail,sizeof(summary));
        __atomic_store_n(&summaryLock,0,__ATOMIC_RELEASE);
    }
}
static void step(const char *s) {
    phase=s;
    report(s);
    IOLog("pong-slpi: %s\n",s);
}
// Fixed, kernel-only maps, kept for the single boot attempt.
static uintptr_t map(uint64_t pa,size_t bytes,unsigned cache=kIOMapInhibitCache) {
    size_t off=pa&16383,n=(bytes+off+16383)&~size_t(16383);
    IOMemoryDescriptor *md=IOMemoryDescriptor::withPhysicalAddress(pa-off,n,kIODirectionInOut);
    if (!md) return 0;
    IOMemoryMap *m=md->map(kIOMapAnywhere|cache);
    md->release();
    if (!m || m->getLength()!=n || !m->getVirtualAddress()) return 0;
    if (pa==carveout) carveoutMap=m;
    return m->getVirtualAddress()+off;
}
namespace Arena {
#include "SlpiRoute.h"
}
static int readFile(void *,uint64_t off,void *to,size_t bytes) {
    if (off>SLPI_BYTES || bytes>SLPI_BYTES-off) return -1;
    memcpy(to,firmwareData+off,bytes);
    return 0;
}
static bool layout() {
    if (!firmwareData || gPhysBase<0x800000000ULL || !gPhysSize || gPhysBase+gPhysSize<gPhysBase ||
        qcom_mdt_parse(&plan,SLPI_BYTES,readFile,nullptr) || plan.count!=Segments ||
        plan.hash!=(int)HashSegment || !plan.relocatable || plan.min_address!=carveout ||
        qcom_mdt_metadata_size(&plan)!=MetadataBytes || qcom_mdt_span(&plan)!=span) return false;
    uint64_t end=0;
    for (unsigned i=1;i<HashSegment;i++) {
        const auto &s=plan.segment[i];
        uint64_t at=0;
        if (qcom_mdt_place(&plan,i,carveout,span,&at) || at<end || !(s.flags&QCOM_MDT_RELOCATABLE)) return false;
        end=at+s.memory_size;
    }
    return end==span;
}
static volatile uint8_t *item(unsigned id,unsigned min,unsigned *length=nullptr) {
    unsigned off=0,n=0;
    int rc=qcom_smem_find(&smem,&part,id,&off,&n);
    if (rc==QcomSmemMissing) return nullptr;
    if (rc || n<min || (off&3) || off>=smemBytes || n>smemBytes-off) {
        denied=true;
        return nullptr;
    }
    if (length) *length=n;
    return smem.base+off;
}
// The DSP must not have run since power-on: nothing here can restart it.
static bool cold() {
    if (qcom_smem_partition(&smem,0,peer,&part)) return false;
    auto in=(volatile uint32_t *)item(InItem,QCOM_SMP2P_ITEM_BYTES);
    if (in && slpiRead(in)) {
        if (qcom_smp2p_check_in(in,0,peer)) return false;
        QcomSmp2p temp={};
        temp.in=in;
        int idx=qcom_smp2p_find_in(&temp,"slave-kernel");
        if (idx<0 || (slave=qcom_smp2p_in_value(&temp,idx))!=0) return false;
    }
    return !denied;
}
static bool survey() {
    step("verify firmware and XNU window");
    if (!layout() || !environment()) return false;
    step("survey SMEM and AOSS");
    smem={(volatile uint8_t *)map(0x80900000,smemBytes),smemBytes};
    mutex=(volatile uint32_t *)map(0x1f43000,4);
    send=(volatile uint32_t *)map(0xed1800c,4);
    aoss=(volatile uint32_t *)map(0xc300000,0x400);
    if (!smem.base || !mutex || !send || !aoss || !cold() ||
        slpiRead(aoss)!=0x4d41494c || slpiRead(aoss+1)!=1) return false;
    step("survey stock ARC resources");
    dbVA=map(0x80860000,0x20000);
    rscVA=map(0x17a20000,0x10000);
    if (!dbVA || !rscVA || !Proxy::survey(dbVA,rscVA) || !environment()) return false;
    step("armed PAS12 cold");
    return true;
}
// IPCC client 4 is the SLPI: signal 2 SMP2P, signal 0 GLINK. Client 0 is the AOP.
static void kickSmp() {slpiWrite(send,0x40002);}
static void kickAop(void *) {slpiWrite(send,0);}
static void kickLink(void *) {slpiWrite(send,0x40000);}
static bool alloc(unsigned id,unsigned n) {
    for (unsigned i=0;i<1000 && !denied && !stop();++i) {
        slpiWrite(mutex,1);
        if (slpiRead(mutex)==1) {
            int rc=qcom_smem_alloc(&smem,&part,id,n);
            if (pong_gpu_st32((uintptr_t)mutex,0)) denied=true; // release even after a failed access
            return !denied && (!rc || rc==QcomSmemExists);
        }
        IODelay(10);
    }
    return false;
}
static bool waitQmp() {
    uint64_t limit=ms()+1500;
    while (ms()<limit && environment()) {
        int st=qcom_qmp_step(&qmp);
        if (st<0) break;
        if (st==QcomQmpOpen) return !denied;
        IOSleep(2);
    }
    return false;
}
static bool prepare() {
    step("master-kernel");
    if (!environment() || !cold() || !alloc(OutItem,QCOM_SMP2P_ITEM_BYTES)) return false;
    auto out=(volatile uint32_t *)item(OutItem,QCOM_SMP2P_ITEM_BYTES);
    if (!out) return false;
    qcom_smp2p_init_out(&p2p,out,0,peer);
    if (qcom_smp2p_add_entry(&p2p,"master-kernel")!=0) return false;
    kickSmp();
    step("QMP load_state slpi");
    qcom_qmp_init(&qmp,aoss,0x400,kickAop,nullptr);
    if (!waitQmp() || qcom_qmp_send(&qmp,"{class: image, res: load_state, name: slpi, val: on}")!=QcomQmpSending ||
        !waitQmp()) return false;
    step("LMX LCX proxy");
    return environment() && Proxy::start();
}
static bool boot() {
    step("allocate PAS12 metadata");
    auto buf=IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        IOOptionBits(kIODirectionInOut)|IOOptionBits(kIOMemoryPhysicallyContiguous)|IOOptionBits(kIOMemoryMapperNone),
        16384,16384);
    if (!buf) return false;
    IOByteCount len=0;
    uint64_t pa=buf->getPhysicalSegment(0,&len,kIOMemoryMapperNone);
    auto va=(uint8_t *)buf->getBytesNoCopy();
    if (!va || pa<gPhysBase || (pa&16383) || len<16384 || pa>(1ULL<<36)-16384) return false;
    bzero(va,16384);
    if (qcom_mdt_metadata(&plan,readFile,nullptr,va,16384)) return false;
    Arena::clean(va,16384);
    auto target=map(carveout,span,kIOMapWriteCombineCache);
    if (!target || !prepare() || !environment()) return false;
    step("PAS12 init");
    if (pong_pas12(1,pa,0) || !environment()) return false;
    step("PAS12 memory");
    if (pong_pas12(2,carveout,span) || !environment()) return false;
    step("PAS12 segments");
    uint64_t limit=ms()+8000;
    for (unsigned i=1;i<HashSegment;i++) {
        const auto &s=plan.segment[i];
        uintptr_t dest=target+(s.address-plan.min_address);
        for (unsigned j=0;j<s.memory_size;++j) {
            if (!(j&0xffff) && (!environment() || ms()>=limit)) return false;
            if (!(j&0xfffff) && j) IOSleep(1);          // 25 MiB in all: let sound and the desktop in between
            if (pong_gpu_st8(dest+j,j<s.file_size ? firmwareData[s.file_offset+j] : 0)) {denied=true;return false;}
        }
    }
    __asm__ volatile("dsb sy":::"memory");
    carveoutMap->release();
    carveoutMap=nullptr;
    step("PAS12 auth");
    if (!environment() || pong_pas12(5,0,0)) return false;
    started=true;
    buf->release();
    return true;
}
static bool smp() {
    if (stop() || denied) return false;
    if (!p2p.in) p2p.in=(volatile uint32_t *)item(InItem,QCOM_SMP2P_ITEM_BYTES);
    if (!p2p.in) return !denied && !ready;
    if (ready && p2p.ssr_ack_enabled && (slpiRead(p2p.in+4)&1u)!=p2p.ssr_acked) return false;
    uint32_t changed=0;
    if (qcom_smp2p_service(&p2p,"slave-kernel",&slave,&changed)) kickSmp();
    if (changed) IOLog("pong-slpi: slave-kernel=0x%x\n",slave);
    if (denied || (slave&1) || (ready && !(slave&2))) return false;
    if (slave&2) ready=true;
    if ((slave&4) && Proxy::voted) {
        if (!Proxy::handover()) return false;
        IOLog("pong-slpi: handover restored proxy votes\n");
    }
    return true;
}
static void crash(char *text,unsigned size) {
    QcomSmemPartition global;
    uint32_t at,n;
    text[0]=0;
    if (denied || !smem.base ||
        qcom_smem_partition(&smem,QCOM_SMEM_HOST_GLOBAL,QCOM_SMEM_HOST_GLOBAL,&global) ||
        qcom_smem_find(&smem,&global,CrashItem,&at,&n) || !n || at>=smemBytes || n>smemBytes-at) return;
    unsigned i=0;
    for (;i<size-1 && i<n;++i) {
        auto c=readByte(smem.base+at+i);
        if (!c) break;
        text[i]=(c>=32 && c<127) ? c : '.';
    }
    text[i]=0;
    if (*text) IOLog("pong-slpi: SMEM 424 (may be stale) %s\n",text);
}
static void state(void *context,QcomGlinkChannel *,int up) {
    IOLog("pong-slpi: channel %u %s\n",(unsigned)(uintptr_t)context,up?"up":"down");
    if (!up) disconnected=true;
}
static void receive(void *context,QcomGlinkChannel *,const uint8_t *p,uint32_t n) {
    slpi_received((unsigned)(uintptr_t)context,p,n);
}
static bool pump() {
    if (!smp()) return false;
    if (!link.rx.data) {
        unsigned len=0;
        if (auto fifo=item(480,64,&len)) {
            if (len%8 || len>65536) return false;
            qcom_glink_set_rx(&link,fifo,len);
        }
    }
    if (denied || disconnected) return false;
    for (unsigned i=0;i<2;i++) {
        auto f=i?&link.rx:&link.tx;
        if (!f->data) continue;
        unsigned head=slpiRead(f->head),tail=slpiRead(f->tail);
        if ((head|tail)&7 || head>=f->length || tail>=f->length) return false;
    }
    return qcom_glink_poll(&link)>=0 && !denied && !disconnected;
}
static bool connect() {
    step("SMP2P wait ready");
    auto limit=ms()+5000;
    while (!ready && ms()<limit) {
        if (!smp() || !environment()) return false;
        if (!ready) IOSleep(2);
    }
    if (!ready) return false;
    step("ready GLINK");
    if (!alloc(478,32) || !alloc(479,16384)) return false;
    unsigned descBytes=0,n=0;
    auto desc=(volatile uint32_t *)item(478,32,&descBytes);
    auto tx=item(479,16384,&n);
    if (!desc || descBytes!=32 || !tx || n!=16384) return false;
    qcom_glink_init(&link,{desc+1,desc,tx,n},{desc+3,desc+2,nullptr,0},kickLink,nullptr);
    const QcomGlinkClient callbacks={state,receive};
    channels[SlpiRouter]=qcom_glink_channel(&link,"IPCRTR",SLPI_RX_MAX,SLPI_ROUTER_INTENTS,
        slpi_intents(SlpiRouter),&callbacks,(void *)(uintptr_t)SlpiRouter,0);
    channels[SlpiRpc]=qcom_glink_channel(&link,"fastrpcglink-apps-dsp",SLPI_RPC_INTENT,SLPI_RPC_INTENTS,
        slpi_intents(SlpiRpc),&callbacks,(void *)(uintptr_t)SlpiRpc,0);
    return channels[SlpiRouter] && channels[SlpiRpc];
}
static void monitor() {
    static uint8_t frame[SlpiChannels][SLPI_TX_MAX];
    uint32_t length[SlpiChannels]={};
    bool held[SlpiChannels]={};
    unsigned sent=0;
    uint64_t busy=0,next=0;
    phase="live";
    pong_ipcc_open(PongIpccSlpi);
    for (;;) {
        const unsigned seen=pong_ipcc_seen(PongIpccSlpi);
        unsigned before=link.rx_messages;
        if (!pump()) return;
        const bool found=link.rx_messages!=before;
        bool pushed=false,stuck=false;
        for (unsigned c=0;c<SlpiChannels;c++) {
            if (!channels[c]->up) continue;
            if (!held[c]) held[c]=slpi_next(c,frame[c],&length[c]);
            if (!held[c]) continue;
            int rc=qcom_glink_send(&link,channels[c],frame[c],length[c]);
            if (rc==QcomGlinkAgain) {stuck=true;continue;}   // no room or no intent yet, keep it
            if (rc) return;
            held[c]=false;
            pushed=true;
            sent++;
        }
        uint64_t now=ms();
        if (found || pushed) busy=now;
        if (now>=next) {
            next=now+1000;
            unsigned waiting,dropped;
            slpi_queue_counts(&waiting,&dropped);
            pong_ipcc_count bell;
            pong_ipcc_counts(PongIpccSlpi,&bell);
            char line[384];
            snprintf(line,sizeof line,"slave=0x%x votes=%s ipcrtr=%s fastrpc=%s arena=%s fsr=0x%x far=0x%x "
                "rx=%u tx=%u waiting=%u dropped=%u/%u bells=%u/%s late=%u unserved=%s",
                slave,Proxy::voted?"held":"released",channels[SlpiRouter]->up?"up":"down",
                channels[SlpiRpc]->up?"up":"down",Arena::liveRoute?"ready":"off",Arena::faults(),
                Arena::faultAddress(),link.rx_data,sent,waiting,dropped,link.dropped,
                bell.heard,bell.trusted?"sleeps":"polls",bell.late,
                *link.unknown_names?link.unknown_names:"-");
            report(line);
        }
        // It sleeps until the DSP or the daemon has something, at the latest until the next status line. What waits for room in the
        // link, a frame of ours or an answer to a message still in the ring, is tried again soon, and the queue is emptied first.
        const unsigned due=pushed ? 0 : qcom_glink_rx_avail(&link.rx) ? 1 : stuck ? 2 : unsigned(next-now);
        // Without the doorbell: a DSP that talks is polled fast, an open client at 100 Hz, an idle link at 20 Hz.
        pong_ipcc_rest(PongIpccSlpi,seen,found,now-busy<200 ? 1 : slpi_client() ? 10 : 50,due);
    }
}
static void worker(void *,wait_result_t) {
    if (!starting && survey() && !stop()) {
        slpi_state(SlpiArmed);
    } else {
        bool ok=starting && boot();
        slpi_release_image();
        firmwareData=nullptr;
        if (ok && connect()) {
            // Without the arena the link still shows the DSP's services, so go live either way.
            if (!Arena::setup()) IOLog("pong-slpi: no DMA arena, FastRPC unavailable\n");
            slpi_state(SlpiLive);
            step("live");
            monitor();
        }
        bool stopped=stop();
        // Give the rails back when the DSP never ran or reported a fatal error. Otherwise it may still need them.
        if (Proxy::voted && !denied && (!started || (slave&1)) && !Proxy::handover())
            IOLog("pong-slpi: proxy votes kept\n");
        char why[96]={0};
        if (!stopped) crash(why,sizeof why);
        char end[384];
        snprintf(end,sizeof end,"%s phase=%s pas_started=%u denied=%u slave=0x%x closed=%u rx=%u tx=%u unserved=%s fsr=0x%x crash=%s",
            stopped?"stopped":"failed",phase?phase:"start",started,denied,slave,disconnected,
            link.rx_messages,link.tx_messages,*link.unknown_names?link.unknown_names:"-",Arena::faults(),*why?why:"-");
        IOLog("pong-slpi: %s\n",end);
        report(end);
        slpi_state(stopped?SlpiStopped:SlpiFailed);
    }
    thread_terminate(current_thread());
}
}
extern "C" int slpi_summary(char *out,unsigned size) {
    if (__atomic_exchange_n(&summaryLock,1,__ATOMIC_ACQUIRE)) return EAGAIN;
    strlcpy(out,summary,size);
    __atomic_store_n(&summaryLock,0,__ATOMIC_RELEASE);
    return 0;
}
// Which of the audio (1) and the sensor processor (2) are at work. What cannot be read counts as at work. Takes no lock: the last core before a deep
// sleep asks too.
extern "C" unsigned slpi_dsps_awake(void) {
    unsigned awake=3;
    for (unsigned k=0;smem.base && k<2;k++) {
        QcomSmemPartition p;
        const uint16_t host=k?3:2,item=k?608:606;
        unsigned off=0,n=0,v[6];
        if (qcom_smem_partition(&smem,QCOM_SMEM_HOST_APPS,host,&p) || qcom_smem_find(&smem,&p,item,&off,&n) || n<sizeof v || (off&3) ||
            off>=smemBytes || n>smemBytes-off) continue;
        for (unsigned i=0;i<6;i++) v[i]=slpiRead((volatile uint32_t *)(smem.base+off)+i);
        if ((v[2]|(uint64_t)v[3]<<32)>(v[4]|(uint64_t)v[5]<<32)) awake&=~(1u<<k);
    }
    return awake;
}
// How often and how long each processor has slept, kept by the power controller in shared memory (Linux: qcom_stats.c). Reads only.
extern "C" int slpi_sleep_stats(char *out,unsigned size) {
    static const struct {const char *name;uint16_t host,item;} who[]={{"adsp",2,606},{"adsp-island",2,613},{"slpi",3,608},{"slpi-island",3,613},{"cdsp",5,607},{"modem",1,605},{"processor",QCOM_SMEM_HOST_GLOBAL,631}};
    if (!smem.base) return ENXIO;
    uint64_t now=mach_absolute_time();
    unsigned at=(unsigned)snprintf(out,size,"now=%llums",now/19200);
    for (auto &w:who) {
        QcomSmemPartition p;
        unsigned off=0,n=0,v[8];
        if (at>=size || qcom_smem_partition(&smem,w.host==QCOM_SMEM_HOST_GLOBAL?w.host:QCOM_SMEM_HOST_APPS,w.host,&p) || qcom_smem_find(&smem,&p,w.item,&off,&n) ||
            n<sizeof v || (off&3) || off>=smemBytes || n>smemBytes-off) continue;
        for (unsigned i=0;i<8;i++) v[i]=slpiRead((volatile uint32_t *)(smem.base+off)+i);
        uint64_t in=v[2]|(uint64_t)v[3]<<32,back=v[4]|(uint64_t)v[5]<<32,sum=v[6]|(uint64_t)v[7]<<32;
        at+=(unsigned)snprintf(out+at,size-at,"\n%s times=%u slept=%llums last-in=%llums last-out=%llums%s",w.name,v[1],sum/19200,in/19200,back/19200,in>back?" asleep":"");
    }
    return 0;
}
// A message to the power controller, once both DSPs run and nobody else has one for it (Sleep/PongSoc.c, one at a time).
extern "C" int slpi_qmp(const char *text) {
    if (slpi_current()!=SlpiLive || qmp.state!=QcomQmpOpen) return EBUSY;
    if (qcom_qmp_send(&qmp,text)!=QcomQmpSending) return EINVAL;
    for (unsigned i=0;i<500;++i) {
        IOSleep(2);
        if (qcom_qmp_step(&qmp)==QcomQmpOpen) return denied ? EIO : 0;
    }
    return ETIMEDOUT;
}
extern "C" void slpi_cancel(void) {
    __atomic_store_n(&cancelled,true,__ATOMIC_RELEASE);
    pong_ipcc_ring(PongIpccSlpi);
}
extern "C" bool slpi_channel_up(unsigned c) {return c<SlpiChannels && channels[c] && channels[c]->up;}
extern "C" uint8_t *slpi_arena(unsigned page) {
    return Arena::liveRoute && page<SLPI_ARENA_PAGES ? Arena::cpu[page] : nullptr;
}
extern "C" void slpi_arena_sync(const uint8_t *at,unsigned length) {Arena::clean(at,length);}
extern "C" int slpi_launch(const uint8_t *data,bool start) {
    firmwareData=data;
    starting=start;
    thread_t t=nullptr;
    if (kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS) return ENOMEM;
    thread_deallocate(t);
    return 0;
}
