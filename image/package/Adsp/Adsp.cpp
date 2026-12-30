// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pong PAS1: the audio DSP, based on the board-specific UniXNU PongPower transport. It is started once and never restarted.
#include <IOKit/IOLib.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include <mach/mach_time.h>
#include <sys/errno.h>
#include <string.h>
#include "Pin.h"
#include "Battery.h"
#include "QcomGlink.h"
#include "QcomMdt.h"
#include "QcomQmp.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "Shared.h"
#include "AudioPrelude.h"
#include "Endpoint.h"
#include "PongMicLink.h"
#include "PongIpcc.h"
#include "PongUsbRole.h"
#include "../PongDispGate.h"
extern "C" bool pong_pcm_take(void);
extern "C" void pong_pcm_drop(void);
#include "DbgPlan.h"
extern "C" {
extern unsigned long gPhysBase,gPhysSize;
int pong_gpu_ld32(uintptr_t,uint32_t *);
int pong_gpu_st32(uintptr_t,uint32_t);
int pong_gpu_st8(uintptr_t,unsigned);
int pong_pas1(unsigned,uint64_t,uint64_t);
unsigned pong_gpu_state(void), pong_touch_state(void);
void pong_adsp_state(unsigned);
void pong_adsp_release_image(void);
}

// Only accessed by the one ADSP worker. Use existing guarded access PCs.
static bool denied;
static unsigned tcsHeld;
// GPU and touch have completed their votes at states 5 and 208. Everyone
// else who votes through DRV2 (Wi-Fi, sensors, camera) takes this bounded lease.
extern "C" bool pong_adsp_try_tcs(void) {return !__atomic_exchange_n(&tcsHeld,1,__ATOMIC_ACQUIRE);}
extern "C" bool pong_adsp_take_tcs(void) {
    for (unsigned i=0;i<250;i++) {
        if (pong_adsp_try_tcs()) return true;
        IOSleep(1);
    }
    return false;
}
extern "C" void pong_adsp_drop_tcs(void) {
    __atomic_store_n(&tcsHeld,0,__ATOMIC_RELEASE);
}
static bool failure() {return denied;}
extern "C" uint32_t adspRead(const volatile uint32_t *p) {
    uint32_t result=0;
    if (!denied && pong_gpu_ld32((uintptr_t)p,&result)) denied=true;
    return result;
}
extern "C" void adspWrite(volatile uint32_t *p,uint32_t value) {
    if (!denied && pong_gpu_st32((uintptr_t)p,value)) denied=true;
}
extern "C" void adspByte(volatile uint8_t *p,uint8_t value) {
    if (!denied && pong_gpu_st8((uintptr_t)p,value)) denied=true;
}
#include "Power.h"

namespace {
constexpr uint64_t carveout=0x85700000,span=0x2800000;
constexpr unsigned peer=2, smemBytes=0x200000;
static const uint8_t *firmwareData;
static bool cancelled, starting;
static char summary[320]="off";
static unsigned summaryLock;
static const char *phase;
static unsigned slave;
static QcomMdtImage plan;
static QcomSmem smem;
static QcomSmemPartition part;
static QcomSmp2p p2p;
static QcomGlink link;
static QcomGlinkChannel *pmic;
static QcomQmp qmp;
static uint8_t intents[4*1024];
static volatile uint32_t *mutex,*send,*aoss;
static uintptr_t dbVA,rscVA;
static Sample sample;
static Query query;
static bool disconnected,started,ready;
static uint64_t ms() {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time(),&ns);
    return ns/1000000;
}
extern "C" int get_system_inshutdown(void);
static bool stop() {return get_system_inshutdown() || __atomic_load_n(&cancelled,__ATOMIC_ACQUIRE);}
static bool environment() {
    return !denied && !stop() && pong_gpu_state()==5 && pong_touch_state()==208;
}
static void report(const char *detail) {
    if (!__atomic_exchange_n(&summaryLock,1,__ATOMIC_ACQUIRE)) {
        strlcpy(summary,detail,sizeof(summary));
        __atomic_store_n(&summaryLock,0,__ATOMIC_RELEASE);
    }
}
static void step(const char *s) {
    phase=s;
    report(s);
    IOLog("pong-adsp: %s\n",s);
}
// These fixed, kernel-only maps are retained for a single boot attempt.
static IOMemoryMap *carveoutMap;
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
static int readFile(void *,uint64_t off,void *to,size_t bytes) {
    if (off>ADSP_BYTES || bytes>ADSP_BYTES-off) return -1;
    memcpy(to,firmwareData+off,bytes);
    return 0;
}
static bool layout() {
    if (!firmwareData || gPhysBase<0x800000000ULL || !gPhysSize || gPhysBase+gPhysSize<gPhysBase ||
        qcom_mdt_parse(&plan,ADSP_BYTES,readFile,nullptr) || plan.count!=26 ||
        plan.hash!=25 || !plan.relocatable || plan.min_address!=0x86300000 ||
        qcom_mdt_metadata_size(&plan)!=5884 || qcom_mdt_span(&plan)!=span) return false;
    uint64_t end=0;
    for (unsigned i=1;i<25;i++) {
        const auto &s=plan.segment[i];
        uint64_t at=0;
        if (qcom_mdt_place(&plan,i,carveout,span,&at) || at<end ||
            !(s.flags&QCOM_MDT_RELOCATABLE)) return false;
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
static bool cold() {
    if (qcom_smem_partition(&smem,0,peer,&part)) return false;
    auto in=(volatile uint32_t *)item(443,QCOM_SMP2P_ITEM_BYTES);
    if (in && adspRead(in)) {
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
    IOLog("pong-adsp: 24 segments span=0x2800000 XNU=%lx+%lx\n",gPhysBase,gPhysSize);
    step("survey SMEM and AOSS");
    smem={(volatile uint8_t *)map(0x80900000,smemBytes),smemBytes};
    mutex=(volatile uint32_t *)map(0x1f43000,4);
    send=(volatile uint32_t *)map(0xed1800c,4);
    aoss=(volatile uint32_t *)map(0xc300000,0x400);
    if (!smem.base || !mutex || !send || !aoss || !cold() ||
        adspRead(aoss)!=0x4d41494c || adspRead(aoss+1)!=1) return false;
    step("survey stock ARC resources");
    dbVA=map(0x80860000,0x20000);
    rscVA=map(0x17a20000,0x10000);
    if (!dbVA || !rscVA || !Proxy::survey(dbVA,rscVA) || !environment()) return false;
    step("armed PAS1 cold");
    return true;
}
static void kickSmp() {adspWrite(send,0x30002);}
static void kickAop(void *) {adspWrite(send,0);}
static void kickLink(void *) {adspWrite(send,0x30000);}
static bool alloc(unsigned id,unsigned n) {
    for (unsigned i=0;i<1000 && !denied && !stop();++i) {
        adspWrite(mutex,1);
        if (adspRead(mutex)==1) {
            int rc=qcom_smem_alloc(&smem,&part,id,n);
            // Release our lock even if the SMEM access failed.
            if (pong_gpu_st32((uintptr_t)mutex,0)) denied=true;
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
    if (!environment() || !cold() || !alloc(429,QCOM_SMP2P_ITEM_BYTES)) return false;
    auto out=(volatile uint32_t *)item(429,QCOM_SMP2P_ITEM_BYTES);
    if (!out) return false;
    qcom_smp2p_init_out(&p2p,out,0,peer);
    if (qcom_smp2p_add_entry(&p2p,"master-kernel")!=0) return false;
    kickSmp();
    step("QMP load_state adsp");
    qcom_qmp_init(&qmp,aoss,0x400,kickAop,nullptr);
    if (!waitQmp() || qcom_qmp_send(&qmp,"{class: image, res: load_state, name: adsp, val: on}")!=QcomQmpSending ||
        !waitQmp()) return false;
    step("LMX LCX proxy");
    return environment() && Proxy::start();
}
static bool boot() {
    step("allocate PAS1 metadata");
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
    for (uintptr_t a=(uintptr_t)va;a<(uintptr_t)va+16384;a+=64)
        __asm__ volatile("dc civac, %0"::"r"(a):"memory");
    __asm__ volatile("dsb sy":::"memory");
    auto target=map(carveout,span,kIOMapWriteCombineCache);
    if (!target || !prepare() || !environment()) return false;
    step("PAS1 init");
    if (pong_pas1(1,pa,0) || !environment()) return false;
    step("PAS1 memory");
    if (pong_pas1(2,carveout,span) || !environment()) return false;
    step("PAS1 segments");
    uint64_t limit=ms()+8000;
    for (unsigned i=1;i<25;i++) {
        const auto &s=plan.segment[i];
        uintptr_t dest=target+(s.address-plan.min_address);
        for (unsigned j=0;j<s.memory_size;++j) {
            if (!(j&0xffff) && (!environment() || ms()>=limit)) return false;
            if (pong_gpu_st8(dest+j,j<s.file_size ? firmwareData[s.file_offset+j] : 0)) {denied=true;return false;}
        }
    }
    __asm__ volatile("dsb sy":::"memory");
    carveoutMap->release();
    carveoutMap=nullptr;
    step("PAS1 auth");
    if (!environment() || pong_pas1(5,0,0)) return false;
    started=true;
    buf->release();
    return true;
}
static bool smp() {
    if (stop() || denied) return false;
    if (!p2p.in) p2p.in=(volatile uint32_t *)item(443,QCOM_SMP2P_ITEM_BYTES);
    if (!p2p.in) return !denied && !ready;
    if (ready && p2p.ssr_ack_enabled && (adspRead(p2p.in+4)&1u)!=p2p.ssr_acked) return false;
    uint32_t changed=0;
    if (qcom_smp2p_service(&p2p,"slave-kernel",&slave,&changed)) kickSmp();
    if (changed) IOLog("pong-adsp: slave-kernel=0x%x\n",slave);
    if (denied || (slave&1) || (ready && !(slave&2))) return false;
    if (slave&2) ready=true;
    if ((slave&4) && Proxy::voted) {
        if (!Proxy::handover()) return false;
        IOLog("pong-adsp: handover restored proxy votes\n");
    }
    return true;
}
static void crash() {
    QcomSmemPartition global;
    uint32_t at,n;
    if (denied || !smem.base ||
        qcom_smem_partition(&smem,QCOM_SMEM_HOST_GLOBAL,QCOM_SMEM_HOST_GLOBAL,&global) ||
        qcom_smem_find(&smem,&global,423,&at,&n) || !n || at>=smemBytes || n>smemBytes-at) return;
    char text[96]={0};
    for (unsigned i=0;i<sizeof(text)-1 && i<n;++i) {
        auto c=readByte(smem.base+at+i);
        if (!c) break;
        text[i]=(c>=32 && c<127) ? c : '.';
    }
    if (*text) IOLog("pong-adsp: SMEM 423 (may be stale) %s\n",text);
}
static void state(void *,QcomGlinkChannel *,int up) {
    if (!up) disconnected=true;
}
static void knock(){pong_ipcc_ring(PongIpccAdsp);}
#include "UcsiLink.h"
static void receive(void *,QcomGlinkChannel *,const uint8_t *p,uint32_t n) {
    query.receive(sample,p,n);
    UcsiLink::receive(p,n);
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
    if (denied || disconnected || (link.rx.data && link.rx.length<64)) return false;
    for (unsigned i=0;i<2;i++) {
        auto f=i?&link.rx:&link.tx;
        if (!f->data) continue;
        unsigned head=adspRead(f->head),tail=adspRead(f->tail);
        if ((head|tail)&7 || head>=f->length || tail>=f->length) return false;
    }
    return qcom_glink_poll(&link)>=0 && !denied && !disconnected;
}
// One look of the worker at everything it serves, and the sleep after it. See PongBell.h: what is left for it later than this rings.
struct Look {
    const unsigned seen=pong_ipcc_seen(PongIpccAdsp),before=link.rx_messages;
    void rest(unsigned poll,unsigned nap) const {
        // A message can only stay in the ring when the answer to it had no room.
        if(nap && qcom_glink_rx_avail(&link.rx))nap=1;
        pong_ipcc_rest(PongIpccAdsp,seen,link.rx_messages!=before,poll,nap);
    }
};
#include "DbgLink.h"
static bool batteryTick();
#include "Audio.h"
#include "DbgExec.h"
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
    unsigned descBytes=0;
    auto desc=(volatile uint32_t *)item(478,32,&descBytes);
    unsigned n=0;
    auto tx=item(479,16384,&n);
    if (!desc || descBytes!=32 || !tx || n!=16384) return false;
    qcom_glink_init(&link,{desc+1,desc,tx,n},{desc+3,desc+2,nullptr,0},kickLink,nullptr);
    const QcomGlinkClient callbacks={state,receive};
    pmic=qcom_glink_channel(&link,"PMIC_RTR_ADSP_APPS",1024,4,intents,&callbacks,nullptr,0);
    if (!pmic) return false;
    Audio::listen();
    limit=ms()+10000;
    while (!pmic->up && ms()<limit) {
        if (!pump() || !environment()) return false;
        if (!pmic->up) IOSleep(3);
    }
    if (!pmic->up) return false;
    step("PMIC_RTR_ADSP_APPS up");
    return true;
}
// A single owner still pumps both channels. Advance at most one battery
// step at a time, including while WRITE_DONE drives the stream.
static unsigned seq,field;
static uint64_t nextBattery,batteryLimit;
static Round batteryRound;
static Report batteryReport;
static Pause batteryPause;
static Hold batteryHold;
static volatile unsigned pauseSeconds=~0u;  // kern.pong_battery_pause; ~0: nothing new
static volatile unsigned limitWish[2];      // see pong_battery_wish()
static bool batteryTick(){
    if(!pmic->up || stop())return false;
    if(ms()<nextBattery)return true;
    if(!batteryLimit){
        const unsigned seconds=__atomic_exchange_n(&pauseSeconds,~0u,__ATOMIC_ACQ_REL);
        if(seconds!=~0u)batteryPause.until=seconds?ms()+seconds*1000ull:0;
        batteryRound.measuring=batteryPause.paused;
        batteryHold.percent=lowerLimit(__atomic_load_n(limitWish,__ATOMIC_ACQUIRE),__atomic_load_n(limitWish+1,__ATOMIC_ACQUIRE));
        if(!field && batteryPause.due(ms(),batteryHold.drains(sample,batteryPause.paused)))query.supply(batteryPause.paused);
        else if(!field && batteryHold.due(sample,ms()))query.rate(batteryHold.rate(sample));
        else{
            if(!field)batteryRound.begin(sample);
            query.prepare(field);
        }
        batteryLimit=ms()+1500;
    }
    if(!query.answered && ms()<batteryLimit){
        if(!query.pending){
            int rc=qcom_glink_send(&link,pmic,query.words,sizeof(query.words));
            if(!rc)query.pending=true;
            else if(rc!=QcomGlinkAgain)return false;
        }
        return true;
    }
    batteryLimit=0;
    if(query.rates()){
        const bool was=batteryHold.held;
        batteryHold.done((int32_t)query.words[5],query.answered && query.agreed,ms());
        if(was!=batteryHold.held || batteryHold.refused)IOLog("pong-battery: %s at %d%%%s\n",batteryHold.held?"no more charge":"charges",sample.percent(),batteryHold.refused?", refused":"");
        if(!query.answered)nextBattery=ms()+5000;
        return true;
    }
    if(query.field==All){
        batteryPause.done(!query.words[5],query.answered && query.agreed);
        IOLog("pong-battery: supply from the cable %s\n",batteryPause.paused?"paused":"on");
        if(!query.answered)nextBattery=ms()+5000;
        return true;
    }
    if(!query.answered && field<Temperature)return false;
    if(field==Usb)batteryRound.known(sample);
    do ++field; while(field<All && !batteryRound.asks(field));
    if(field<All)return true;
    field=0;
    if (!sample.complete() || !smp() || stop() || (batteryReport.due(sample,ms(),batteryHold.held) && !publishBattery(sample,batteryHold.held))) return false;
    pong_usb_cable(sample.cable());
    char line[320],temp[20]="unavailable",input[48]="",charge[48]="",hold[64]="";
    if (sample.temp()) snprintf(temp,sizeof temp,"%d",sample.value[Temperature]);
    if (sample.input()) snprintf(input,sizeof input," usb_mV=%d usb_mA=%d",sample.value[UsbVoltage]/1000,sample.value[UsbCurrent]/1000);
    if (batteryPause.paused || batteryPause.refused) snprintf(charge,sizeof charge," paused=%d/%u charge_uAh=%d",batteryPause.paused,batteryPause.refused,sample.value[Charge]);
    if (batteryHold.percent || batteryHold.held) snprintf(hold,sizeof hold," limit=%u%% held=%d/%u rate_mA=%d/%d",batteryHold.percent,batteryHold.held,batteryHold.refused,
        sample.has(Rate)?sample.value[Rate]:-1,sample.has(RateMost)?sample.value[RateMost]/1000:-1);
    snprintf(line,sizeof line,"seq=%u capacity=%d%% voltage=%dmV current=%dmA temp_centiC=%s status=%s usb_online=%d slave=0x%x raw_uA=%d%s%s%s",
        ++seq,sample.percent(),sample.mv(),sample.ma(),temp,sample.state(),sample.value[Usb],slave,sample.value[Current],input,charge,hold);
    report(line);
    if (seq==1) {
        IOLog("pong-adsp: %s\n",line);
        pong_adsp_state(5);
        if(!Endpoint::publish())IOLog("pong-audio: service registration failed\n");
    }
    nextBattery=ms()+5000;
    return true;
}
// Until the battery wants something: an answer rings, all the rest is time.
static unsigned batteryNap(){
    const uint64_t now=ms(),until=batteryLimit?batteryLimit:field?0:nextBattery;
    if(batteryLimit && !query.pending)return 2; // no room on the link for the question
    return (batteryLimit && query.answered) || until<=now ? 0 : unsigned(until-now);
}
static unsigned least(unsigned a,unsigned b){return a<b?a:b;}
static bool monitor(){
    phase="battmgr";
    pong_ipcc_open(PongIpccAdsp);
    DbgLink::job.ring=knock;
    for(;;){
        const Look look;
        if(!pump()||!batteryTick())return false;
        UcsiLink::service();
        if(seq){
            DbgLink::service(Audio::channel);
            Audio::Mic::online(true);
            Audio::Mic::tick(Audio::channel);
            Audio::service();
            Audio::dispatch();
        }
        // Core Audio writes sound into a ring that nobody announces, so an open and running client keeps its 10 ms.
        const bool client=Audio::load(Endpoint::clients),playing=client && Audio::load(Endpoint::playing);
        const unsigned poll=Audio::Mic::hot()?2:batteryLimit || (!field && ms()>=nextBattery)?3:playing?10:client?40:100;
        look.rest(UcsiLink::waiting()?least(poll,3):poll,least(UcsiLink::waiting()?2:batteryNap(),Audio::Mic::waiting?2:playing || Audio::Mic::hot()?10:client?250:1000));
    }
}
static void worker(void *,wait_result_t) {
    if (!starting && survey() && !stop()) {
        pong_adsp_state(3);
    } else {
        bool ok=starting && boot();
        pong_adsp_release_image();
        firmwareData=nullptr;
        if (ok && connect()) monitor();
        UcsiLink::tell(false);
        Endpoint::offline();
        Audio::offline();
        bool stopped=stop();
        if (!stopped && smem.base) crash();
        char end[240];
        snprintf(end,sizeof end,"%s phase=%s pas_started=%u denied=%u slave=0x%x rx=%u tx=%u opens_ignored=%u field=%u valid=0x%x",
            stopped?"stopped":"failed",phase?phase:"start",started,denied,slave,
            link.rx_messages,link.tx_messages,link.unknown_opens,query.field,sample.valid);
        IOLog("pong-adsp: %s\n",end);
        pong_usb_cable(-1);
        staleBattery();
        report(end);
        pong_adsp_state(stopped?6:7);
    }
    thread_terminate(current_thread());
}
}
#include "AudioExports.h"
extern "C" mic_link *pong_mic_link(void){return &Audio::Mic::state;}
extern "C" void pong_battery_pause(unsigned seconds) {__atomic_store_n(&pauseSeconds,seconds,__ATOMIC_RELEASE);}
void pong_battery_wish(unsigned who,unsigned percent) {__atomic_store_n(limitWish+(who&1),percent,__ATOMIC_RELEASE);}
extern "C" void pong_battery_limit(unsigned percent) {pong_battery_wish(0,percent);}
extern "C" unsigned pong_battery_limited(void) {return __atomic_load_n(limitWish,__ATOMIC_ACQUIRE);}
extern "C" int pong_adsp_summary(char *out,unsigned size) {
    if (__atomic_exchange_n(&summaryLock,1,__ATOMIC_ACQUIRE)) return EAGAIN;
    strlcpy(out,summary,size);
    __atomic_store_n(&summaryLock,0,__ATOMIC_RELEASE);
    return 0;
}
extern "C" void pong_adsp_cancel(void) {
    __atomic_store_n(&cancelled,true,__ATOMIC_RELEASE);
    pong_ipcc_ring(PongIpccAdsp);
}
extern "C" int pong_adsp_launch(const uint8_t *data,bool start) {
    firmwareData=data;
    starting=start;
    thread_t t=nullptr;
    if (kernel_thread_start(worker,nullptr,&t)!=KERN_SUCCESS) return ENOMEM;
    thread_deallocate(t);
    return 0;
}

extern "C" void pong_adsp_sleep(void) {IOSleep(1000);}
extern "C" void pong_adsp_nap(void) {IOSleep(50);}
extern "C" void pong_adsp_auto_check(void);
extern "C" void pong_adsp_auto_done(void);
static void checkAuto(void *,wait_result_t) {
    pong_adsp_auto_check();
    pong_adsp_auto_done();
    thread_terminate(current_thread());
}
extern "C" void pong_adsp_auto_probe(void) {
    thread_t t=nullptr;
    if (kernel_thread_start(checkAuto,nullptr,&t)==KERN_SUCCESS) thread_deallocate(t);
    else pong_adsp_auto_done();
}
