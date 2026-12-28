// SPDX-License-Identifier: BSD-2-Clause-Patent
// The connector manager (UCSI, owner 32779) shares the charger firmware's channel PMIC_RTR_ADSP_APPS with our battery questions.
// Usb/Host/PongUsbUcsi.cpp from Chengdong-Yu/UniXNU-pong talks to it through three functions of their ADSP transport. Here they are for ours:
// only the ADSP worker touches the link, so a message to send waits in a queue and rings for it. Nobody registers without the boot
// argument pong_usb_host=1, and then nothing here does anything.
extern "C" {
struct ShengAdspChannel;
struct ShengAdspClient {
    void (*state)(void *,int);
    void (*receive)(void *,const uint8_t *,uint32_t);
};
void sheng_adsp_probe(void);
ShengAdspChannel *sheng_adsp_channel(const char *,uint32_t,uint32_t,uint32_t,const ShengAdspClient *,void *);
int sheng_adsp_send(ShengAdspChannel *,const void *,uint32_t);
}
namespace UcsiLink {
constexpr uint32_t Owner=32779;
constexpr unsigned Slots=4,Longest=544;                 // QCOM_UCSI_MAX_MESSAGE
static struct {uint32_t bytes; uint8_t data[Longest];} queue[Slots];
static unsigned head,tail;                              // both with the lock
static IOLock *lock;
static ShengAdspClient client;
static void *context;
static bool registered,up;                              // up: the ADSP worker's
static bool live(){return __atomic_load_n(&registered,__ATOMIC_ACQUIRE);}
static bool waiting(){return up && __atomic_load_n(&head,__ATOMIC_RELAXED)!=__atomic_load_n(&tail,__ATOMIC_RELAXED);}
static void tell(bool now){
    if(!live() || up==now)return;
    IOLockLock(lock);
    head=tail=0;
    IOLockUnlock(lock);
    up=now;
    client.state(context,now);
}
static void receive(const uint8_t *p,uint32_t n){
    if(up && n>=12 && Query::get(p)==Owner)client.receive(context,p,n);
}
static void service(){                                  // ADSP worker, channel open
    if(!live())return;
    tell(true);
    IOLockLock(lock);
    while(head!=tail){
        auto &m=queue[head%Slots];
        const int rc=qcom_glink_send(&link,pmic,m.data,m.bytes);
        if(rc==QcomGlinkAgain)break;
        if(rc)IOLog("pong-adsp: UCSI message of %u bytes refused (%d)\n",m.bytes,rc);
        __atomic_store_n(&head,head+1,__ATOMIC_RELAXED);
    }
    IOLockUnlock(lock);
}
}
void sheng_adsp_probe(void){}                           // our ADSP is started by its own switch, kern.pong_adsp
ShengAdspChannel *sheng_adsp_channel(const char *name,uint32_t,uint32_t,uint32_t,const ShengAdspClient *c,void *context){
    if(strcmp(name,"PMIC_RTR_ADSP_APPS") || !c || !c->state || !c->receive || UcsiLink::live())return nullptr;
    if(!(UcsiLink::lock=IOLockAlloc()))return nullptr;
    UcsiLink::client=*c;
    UcsiLink::context=context;
    __atomic_store_n(&UcsiLink::registered,true,__ATOMIC_RELEASE);
    return reinterpret_cast<ShengAdspChannel *>(&UcsiLink::queue);
}
int sheng_adsp_send(ShengAdspChannel *,const void *data,uint32_t n){
    if(!UcsiLink::live() || !data || !n || n>UcsiLink::Longest)return -1;
    IOLockLock(UcsiLink::lock);
    const bool room=UcsiLink::tail-UcsiLink::head<UcsiLink::Slots;
    if(room){
        auto &m=UcsiLink::queue[UcsiLink::tail%UcsiLink::Slots];
        m.bytes=n;
        memcpy(m.data,data,n);
        __atomic_store_n(&UcsiLink::tail,UcsiLink::tail+1,__ATOMIC_RELAXED);
    }
    IOLockUnlock(UcsiLink::lock);
    if(room)knock();
    return room?0:-1;
}
